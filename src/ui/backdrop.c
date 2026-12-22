#include "src/ui/backdrop.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lvgl.h"
#include "src/ui/nighttint.h"
#include "src/ui/thumbs.h"

/* The small image is 48x80, a tenth of the frame each way; the blur runs on it, so it costs nothing next to the
 * upscale. Everything here belongs to the UI thread (the scratch below is static). */
enum { SW = 48, SH = 80, STRIP_SH = 8, FW = 480, FH = 800, SRC = 160, BLUR_R = 3, CHUNK_ROWS = 64 };

/* ---- the pure core ------------------------------------------------------- */

/* Channels in RGB565 units x 64 (6 fraction bits), so three blur passes and the darkening keep their precision. */
static uint16_t plane[3][SW * SH];

/* One box pass (radius BLUR_R, the edge pixel repeated) along a line of n values stride apart. Dividing by 7 is a
 * multiply by 65536 / 7 rounded up, exact for every flat line up to 6553 (the largest value is 63 * 64). */
static void box_line(uint16_t *p, int n, int stride) {
	uint16_t line[SH];
	for (int i = 0; i < n; i++)
		line[i] = p[i * stride];
	uint32_t sum = 0;
	for (int j = -BLUR_R; j <= BLUR_R; j++)
		sum += line[j < 0 ? 0 : j >= n ? n - 1 : j];
	for (int i = 0; i < n; i++) {
		p[i * stride] = (uint16_t)((sum * 9363u + 32768u) >> 16);
		int in = i + BLUR_R + 1, out = i - BLUR_R;
		sum += line[in >= n ? n - 1 : in];
		sum -= line[out < 0 ? 0 : out];
	}
}

/* Planes: each channel in RGB565 units x 64, SW wide and up to SH high. */
typedef uint16_t planes_t[3][SW * SH];

/* One box pass over the planes, oh high: each channel along its rows, then its columns. */
static void blur_pass(planes_t pl, int oh) {
	for (int k = 0; k < 3; k++) {
		for (int y = 0; y < oh; y++)
			box_line(pl[k] + y * SW, SW, 1);
		for (int x = 0; x < SW; x++)
			box_line(pl[k] + x, oh, SW);
	}
}

/* Cover-fit into rows oy0..oy1 of the planes, SW wide and oh high: the centre part of src with the SW:oh shape, each
 * output pixel the mean of its source rectangle. */
static void fit_rows(planes_t pl, const uint16_t *src, int sw, int sh, int oh, int oy0, int oy1) {
	int cw = sw, ch = sh;
	if (sw * oh > sh * SW) cw = sh * SW / oh; /* wider than the shape: crop the sides */
	else ch = sw * oh / SW;					  /* taller: crop top and bottom */
	if (cw < 1) cw = 1;
	if (ch < 1) ch = 1;
	const int x0 = (sw - cw) / 2, y0 = (sh - ch) / 2;
	for (int oy = oy0; oy < oy1; oy++) {
		int ya = y0 + oy * ch / oh, yb = y0 + (oy + 1) * ch / oh;
		if (yb <= ya) yb = ya + 1;
		for (int ox = 0; ox < SW; ox++) {
			int xa = x0 + ox * cw / SW, xb = x0 + (ox + 1) * cw / SW;
			if (xb <= xa) xb = xa + 1;
			uint32_t r = 0, g = 0, b = 0, n = (uint32_t)((xb - xa) * (yb - ya));
			for (int y = ya; y < yb; y++)
				for (int x = xa; x < xb; x++) {
					uint16_t c = src[y * sw + x];
					r += c >> 11;
					g += c >> 5 & 63;
					b += c & 31;
				}
			int i = oy * SW + ox;
			pl[0][i] = (uint16_t)((r * 64 + n / 2) / n);
			pl[1][i] = (uint16_t)((g * 64 + n / 2) / n);
			pl[2][i] = (uint16_t)((b * 64 + n / 2) / n);
		}
	}
}

/* The cover fit, then the box passes. */
static void fit_and_blur(planes_t pl, const uint16_t *src, int sw, int sh, int oh, int passes) {
	fit_rows(pl, src, sw, sh, oh, 0, oh);
	for (int pass = 0; pass < passes; pass++) blur_pass(pl, oh);
}

static double lin(double c);

/* The brightest the frame may be (WCAG luminance; backdrop_set_ceiling). */
static double ceiling = 1;

/* ---- holding the luminance ---------------------------------------------------
 * The small image keeps its 1/64 levels until the upscale's dither: a pixel over a luminance bound is scaled by the
 * exact factor that meets it, so neighbours stay apart by what they were. (Darkening in whole steps of whole levels
 * drew rings around every bright area.) Integers alone: the R1 has no FPU. */

/* Linear light x 65535 of a channel at 1/16 level steps (an x64 value >> 2). */
static uint16_t lin5[31 * 16 + 1], lin6[63 * 16 + 1];

/* WCAG luminance x 65535 x 32768 of a colour in whole levels x 64. */
static uint32_t lum64(const uint32_t c[3]) {
	static bool made;
	if (!made) {
		for (int v = 0; v <= 63 * 16; v++) {
			if (v <= 31 * 16) lin5[v] = (uint16_t)lround(lin(v / (31.0 * 16)) * 65535);
			lin6[v] = (uint16_t)lround(lin(v / (63.0 * 16)) * 65535);
		}
		made = true;
	}
	return 6966u * lin5[c[0] >> 2] + 23436u * lin6[c[1] >> 2] + 2366u * lin5[c[2] >> 2];
}

/* A WCAG luminance as lum64 gives it: 0 for none below, all ones for none above. */
static uint32_t lum_limit(double l) {
	return l <= 0 ? 0 : l >= 1 ? 0xffffffffu : (uint32_t)(l * 65535.0 * 32768.0);
}

/* c (x64) m of 4096 darker: its hue kept. */
static uint32_t lum_scaled(const uint32_t c[3], uint32_t m) {
	const uint32_t t[3] = {c[0] * m >> 12, c[1] * m >> 12, c[2] * m >> 12};
	return lum64(t);
}

/* c m of 4096 of the way to white. */
static uint32_t lum_lifted(const uint32_t c[3], uint32_t m) {
	const uint32_t t[3] = {c[0] + ((31 * 64 - c[0]) * m >> 12), c[1] + ((63 * 64 - c[1]) * m >> 12),
		c[2] + ((31 * 64 - c[2]) * m >> 12)};
	return lum64(t);
}

/* The most m under 4096 whose colour is under limit (0 if none is). lum(c, m) only rises with m, so the answer is one
 * whatever the guess: from a good one the steps out (4, 8, 16, ...) bracket it at once, where a search of the whole
 * range takes twelve looks. */
static uint32_t lum_search(uint32_t (*lum)(const uint32_t c[3], uint32_t m), const uint32_t c[3], uint32_t limit,
	int32_t guess) {
	uint32_t g = guess < 1 ? 1 : guess > 4095 ? 4095 : (uint32_t)guess, a = 0, b = 4096, w = 4;
	if (lum(c, g) <= limit) {
		for (a = g; a + w < 4096; a += w, w *= 2)
			if (lum(c, a + w) > limit) {
				b = a + w;
				break;
			}
	} else {
		for (b = g; b > w; b -= w, w *= 2)
			if (lum(c, b - w) <= limit) {
				a = b - w;
				break;
			}
	}
	while (b - a > 1) {
		uint32_t m = (a + b) / 2;
		if (lum(c, m) <= limit) a = m;
		else b = m;
	}
	return a;
}

/* c (x64) held between the luminances lo and hi: darkened by the largest factor that meets hi, its hue kept; or lifted
 * toward white by the smallest step that meets lo: within 1/4096. The dither may then show a pixel a level past either
 * bound (backdrop_tint allows for it; the page's text has a margin, NP_BLUR_CONTRAST). */
static void hold_lum(uint32_t c[3], uint32_t lo, uint32_t hi) {
	static const uint32_t top[3] = {31 * 64, 63 * 64, 31 * 64};
	/* The last pixel's answers, which the next one's is near (the image is blurred): only where its search starts. */
	static struct {
		int32_t m, lum;
	} dark = {2048, 1 << 13}, lift = {2048, 0};
	uint32_t lum = lum64(c);
	if (lum > hi) {
		/* Luminance goes by about the 2.4th power: part of the change since the last pixel, the other way. */
		const int32_t l = (int32_t)(lum >> 17) + 1;
		uint32_t a = lum_search(lum_scaled, c, hi, dark.m + dark.m * 27 / 64 * (dark.lum - l) / l);
		dark.m = (int32_t)a, dark.lum = l;
		for (int k = 0; k < 3; k++) c[k] = c[k] * a >> 12;
	} else if (lum < lo) {
		uint32_t b = lum_search(lum_lifted, c, lo - 1, lift.m) + 1;
		lift.m = (int32_t)b;
		for (int k = 0; k < 3; k++) c[k] += (top[k] - c[k]) * b >> 12;
	}
}

void backdrop_blur_small(const uint16_t *src, int sw, int sh, backdrop_small_t *dst) {
	fit_and_blur(plane, src, sw, sh, SH, BACKDROP_TUNE_NORMAL_PASSES);
	/* darken x 0.45 (1843 / 4096), then anything over the ceiling darkened, its hue kept */
	const uint32_t hi = lum_limit(ceiling);
	for (int i = 0; i < SW * SH; i++) {
		uint32_t c[3];
		for (int k = 0; k < 3; k++) c[k] = ((uint32_t)plane[k][i] * 1843u + 2048u) >> 12;
		hold_lum(c, 0, hi);
		for (int k = 0; k < 3; k++) dst->c[k][i] = (uint16_t)c[k];
	}
}

/* The 4x4 ordered dither: the fraction of a level (from the small image's 1/64 levels and the interpolation) picks the
 * level up or down, so gradients do not band at RGB565. A whole level (a flat area) is left as it is. */
static const uint8_t bayer[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};

/* Where output position o of n samples from src positions (of s), pixel centres aligned: 8 fraction bits. */
static int32_t sample_at(int32_t o, int32_t s, int32_t n) {
	int32_t fp = (2 * o + 1) * s * 128 / n - 128;
	if (fp < 0) fp = 0;
	if (fp > (s - 1) * 256) fp = (s - 1) * 256;
	return fp;
}

/* A row's first four pixels across the rest of it: a row of one colour dithered is its four-pixel pattern repeated. */
static void repeat4(uint16_t *out) {
	for (int n = 4; n < FW;) {
		int k = n < FW - n ? n : FW - n;
		memcpy(out + n, out, (size_t)k * sizeof *out);
		n += k;
	}
}

/* One source column of a row as the upscale draws it, a channel: the value at it and the step to the next column's, for
 * each of the 256 parts between, in 2^24 a level. */
typedef struct {
	int32_t base[3], step[3];
} ucol_t;

/* A pixel, fx parts past the column c, with the dither d. */
static inline uint16_t ucol_px(const ucol_t *c, int32_t fx, int32_t d) {
	uint32_t r = (uint32_t)(c->base[0] + c->step[0] * fx + d) >> 24;
	uint32_t g = (uint32_t)(c->base[1] + c->step[1] * fx + d) >> 24;
	uint32_t b = (uint32_t)(c->base[2] + c->step[2] * fx + d) >> 24;
	return (uint16_t)(r << 11 | g << 5 | b);
}

static uint8_t cx[FW], cf[FW]; /* each column's left source pixel and its fraction (columns_make) */

static void columns_make(void) {
	static bool made;
	if (made) return;
	for (int x = 0; x < FW; x++) {
		int32_t fp = sample_at(x, SW, FW);
		cx[x] = (uint8_t)(fp >> 8);
		cf[x] = (uint8_t)(fp & 255);
	}
	made = true;
}

/* Rows of a 480 x dh image from 48 x sh planes in 1/64 levels: bilinear, then the dither to whole levels. With f, each
 * row first mixed toward f's colour and its green and blue scaled (backdrop_finish_t), all before the dither: the mix
 * and the scale are straight lines, so they are worked out for the row's 48 columns, not its 480 pixels.
 * flat: every column of the small image is alike (a colour's rows), so each row is worked out for its first four
 * pixels, from the first column, and repeated: the same pixels, as the horizontal blend of equal columns is the
 * column. */
static void upscale_rows_any(const uint16_t p[3][SW * SH], int32_t sh, uint16_t *dst, int32_t dh, int32_t row0,
	int32_t rows, const backdrop_finish_t *f, bool flat) {
	_Static_assert(FW % 4 == 0, "whole groups of four pixels");
	columns_make();
	if (row0 < 0) row0 = 0;
	if (rows > dh - row0) rows = dh - row0;
	const int cols = flat ? 1 : SW;
	for (int32_t y = row0; y < row0 + rows; y++) {
		uint16_t *out = dst + y * FW;
		uint32_t m = f && f->mix ? f->mix[y] : 0; /* of 1024 toward f->to */
		if (m >= 1024) { /* the colour itself, exactly */
			for (int x = 0; x < FW; x++) out[x] = f->solid;
			continue;
		}
		int32_t fp = sample_at(y, sh, dh), sy = fp >> 8, fy = fp & 255, sy1 = sy + 1 < sh ? sy + 1 : sy;
		const bool finish = f && (m != 0 || f->scale[1] != 4096 || f->scale[2] != 4096);
		ucol_t col[SW];
		for (int k = 0; k < 3; k++) {
			const uint16_t *r0 = p[k] + sy * SW, *r1 = p[k] + sy1 * SW;
			/* The row blended down, x64 x 256 (2^14 a level). The colour's mix and scale are one factor (of 2^14) over
			 * its top 2^10 a level (under 2^16) and one term, a convex sum, so under 64 x 2^24. */
			const uint32_t mul = finish ? ((1024 - m) * f->scale[k]) >> 8 : 0;
			const uint32_t add = finish ? (f->to[k] >> 6) * m * f->scale[k] * 4 : 0;
			int32_t line[SW + 1];
			for (int x = 0; x < cols; x++) {
				int32_t v = r0[x] * (256 - fy) + r1[x] * fy;
				line[x] = finish ? (int32_t)(((uint32_t)v >> 4) * mul + add) : v << 10;
			}
			line[cols] = line[cols - 1]; /* past the last column its own value goes on */
			/* Unmixed, line's low ten bits are clear and the step is exact; mixed, it is cut by under 1 / 2^16 of a
			 * level over the 256 parts. */
			for (int x = 0; x < cols; x++) {
				col[x].base[k] = line[x];
				col[x].step[k] = (line[x + 1] - line[x]) >> 8;
			}
		}
		const uint8_t *bay = bayer[y & 3]; /* (bay + 0.5) / 16 of a level */
		const int32_t d0 = (2 * bay[0] + 1) << 19, d1 = (2 * bay[1] + 1) << 19, d2 = (2 * bay[2] + 1) << 19,
					  d3 = (2 * bay[3] + 1) << 19;
		if (flat) {
			out[0] = ucol_px(col, 0, d0);
			out[1] = ucol_px(col, 0, d1);
			out[2] = ucol_px(col, 0, d2);
			out[3] = ucol_px(col, 0, d3);
			repeat4(out);
			continue;
		}
		for (int x = 0; x < FW; x += 4) {
			out[x] = ucol_px(col + cx[x], cf[x], d0);
			out[x + 1] = ucol_px(col + cx[x + 1], cf[x + 1], d1);
			out[x + 2] = ucol_px(col + cx[x + 2], cf[x + 2], d2);
			out[x + 3] = ucol_px(col + cx[x + 3], cf[x + 3], d3);
		}
	}
}

/* upscale_rows for a look still changing: every other row and column worked out and copied to the next, a quarter of
 * the pixels; scale as backdrop_finish_t's. */
static void upscale_draft(const uint16_t p[3][SW * SH], int32_t sh, uint16_t *dst, int32_t dh, const uint32_t scale[3]) {
	columns_make();
	for (int32_t y = 0; y < dh; y += 2) {
		uint16_t *out = dst + y * FW;
		int32_t fp = sample_at(y, sh, dh), sy = fp >> 8, fy = fp & 255, sy1 = sy + 1 < sh ? sy + 1 : sy;
		ucol_t col[SW];
		for (int k = 0; k < 3; k++) {
			const uint16_t *r0 = p[k] + sy * SW, *r1 = p[k] + sy1 * SW;
			int32_t line[SW + 1];
			for (int x = 0; x < SW; x++) line[x] = (int32_t)((uint32_t)(r0[x] * (256 - fy) + r1[x] * fy) / 4 * scale[k]);
			line[SW] = line[SW - 1];
			for (int x = 0; x < SW; x++) {
				col[x].base[k] = line[x];
				col[x].step[k] = (line[x + 1] - line[x]) >> 8;
			}
		}
		const uint8_t *bay = bayer[y / 2 & 3];
		for (int x = 0; x < FW; x += 2)
			out[x] = out[x + 1] = ucol_px(col + cx[x], cf[x], (2 * bay[x / 2 & 3] + 1) << 19);
		if (y + 1 < dh) memcpy(out + FW, out, FW * sizeof *out);
	}
}

static void upscale_rows(const uint16_t p[3][SW * SH], int32_t sh, uint16_t *dst, int32_t dh, int32_t row0, int32_t rows,
	const backdrop_finish_t *f) {
	upscale_rows_any(p, sh, dst, dh, row0, rows, f, false);
}

void backdrop_upscale(const backdrop_small_t *src, uint16_t *dst, int32_t row0, int32_t rows) {
	upscale_rows(src->c, SH, dst, FH, row0, rows, NULL);
}

/* ---- the page's other styles: the cover's colours ------------------------------------------------------ */

/* A colour of the cover: its RGB565 levels x 16, how many samples it took, its hue (sixths of a turn x 256, 0..1535),
 * saturation and value (0..255), its chroma (the most of r, g, b less the least, 0..255), and its place. */
typedef struct {
	int32_t c[3];
	int32_t n;
	int32_t hue, sat, val, chr;
	int32_t x, y; /* where it is on the cover: its samples' mean place, of 256 */
} swatch_t;

enum { SWATCHES = 6 };

/* A colour, not a grey. By chroma as well as saturation: a near black's saturation is noise (0, 4, 1 is "pure green"). */
static bool swatch_vivid(const swatch_t *s) {
	return s->n && s->chr >= 26 && s->sat >= 40;
}

/* r, g, b (0..255) to hue, saturation and value. */
static void to_hsv(int32_t r, int32_t g, int32_t b, int32_t *hue, int32_t *sat, int32_t *val) {
	int32_t mx = r > g ? (r > b ? r : b) : (g > b ? g : b), mn = r < g ? (r < b ? r : b) : (g < b ? g : b), d = mx - mn;
	*val = mx;
	*sat = mx ? d * 255 / mx : 0;
	if (!d) *hue = 0;
	else if (mx == r) *hue = ((g - b) * 256 / d + 1536) % 1536;
	else if (mx == g) *hue = (b - r) * 256 / d + 512;
	else *hue = (r - g) * 256 / d + 1024;
}

/* Hue, saturation and value back to a colour in 1/64 RGB565 levels. */
static void from_hsv(int32_t hue, int32_t sat, int32_t val, uint32_t c[3]) {
	int32_t sector = hue / 256, f = hue % 256, p = val * (255 - sat) / 255, q = val * (255 * 256 - f * sat) / (255 * 256),
			t = val * (255 * 256 - (256 - f) * sat) / (255 * 256), r, g, b;
	switch (sector) {
	case 0: r = val, g = t, b = p; break;
	case 1: r = q, g = val, b = p; break;
	case 2: r = p, g = val, b = t; break;
	case 3: r = p, g = q, b = val; break;
	case 4: r = t, g = p, b = val; break;
	default: r = val, g = p, b = q;
	}
	c[0] = (uint32_t)(r * 31 * 64 / 255), c[1] = (uint32_t)(g * 63 * 64 / 255), c[2] = (uint32_t)(b * 31 * 64 / 255);
}

/* Six colours of the cover: k-means over the cover brought down to SWATCH_N x SWATCH_N, each sample its square's
 * mean, so a cover and its thumb give the same samples, and so the same colours; red and blue weigh twice in the
 * distance (green's range is twice theirs). In parts: the samples and the seeds, the rounds (SWATCH_ROUNDS), the end. */
enum { SWATCH_ROUNDS = 8, SWATCH_N = BACKDROP_SWATCH_N, SEED_GRID = 8 };

/* The samples, n x n (returned: SWATCH_N, or size for a smaller cover). */
static int swatch_sample(const uint16_t *src, int size, uint16_t *samp) {
	const int n = size < SWATCH_N ? size : SWATCH_N;
	for (int j = 0; j < n; j++)
		for (int i = 0; i < n; i++) {
			int x0 = i * size / n, x1 = (i + 1) * size / n, y0 = j * size / n, y1 = (j + 1) * size / n;
			uint32_t r = 0, g = 0, b = 0, c = (uint32_t)((x1 - x0) * (y1 - y0));
			for (int y = y0; y < y1; y++)
				for (int x = x0; x < x1; x++) {
					uint16_t p = src[y * size + x];
					r += p >> 11, g += p >> 5 & 63, b += p & 31;
				}
			samp[j * n + i] = (uint16_t)((r + c / 2) / c << 11 | (g + c / 2) / c << 5 | (b + c / 2) / c);
		}
	return n;
}

static int32_t swatch_dist(const int32_t a[3], const int32_t b[3]) {
	int32_t dr = 2 * (a[0] - b[0]), dg = a[1] - b[1], db = 2 * (a[2] - b[2]);
	return dr * dr + dg * dg + db * db;
}

/* The seeds: the samples in SEED_GRID x SEED_GRID blocks, each its mean (a single sample is noise). The first is the
 * block nearest the whole cover's mean; each next the block furthest from every seed so far, so a colour that fills a
 * block has a seed of its own. (A flat cover's seeds are all one colour: the first takes every sample and the rest
 * stay empty.) */
static void swatch_seed(const uint16_t *samp, int n, int32_t ctr[SWATCHES][3]) {
	enum { B = SEED_GRID * SEED_GRID };
	int32_t blk[B][3] = {{0}}, bn[B] = {0}, mean[3] = {0, 0, 0}, near[B], blocks = 0;
	for (int y = 0; y < n; y++)
		for (int x = 0; x < n; x++) {
			uint16_t p = samp[y * n + x];
			int i = (y * SEED_GRID / n) * SEED_GRID + x * SEED_GRID / n;
			blk[i][0] += (p >> 11) * 16, blk[i][1] += (p >> 5 & 63) * 16, blk[i][2] += (p & 31) * 16;
			bn[i]++;
		}
	for (int i = 0; i < B; i++) {
		if (!bn[i]) continue;
		for (int j = 0; j < 3; j++) blk[i][j] /= bn[i], mean[j] += blk[i][j];
		blocks++;
	}
	for (int j = 0; j < 3; j++) mean[j] /= blocks ? blocks : 1;
	for (int i = 0; i < B; i++) near[i] = bn[i] ? swatch_dist(blk[i], mean) : -1;
	for (int k = 0; k < SWATCHES; k++) {
		int best = -1;
		for (int i = 0; i < B; i++) /* the first: the nearest the mean; then the furthest from the seeds */
			if (near[i] >= 0 && (best < 0 || (k ? near[i] > near[best] : near[i] < near[best]))) best = i;
		for (int j = 0; j < 3; j++) ctr[k][j] = best < 0 ? 0 : blk[best][j];
		for (int i = 0; i < B; i++) {
			if (near[i] < 0) continue;
			int32_t d = swatch_dist(blk[i], ctr[k]);
			if (!k || d < near[i]) near[i] = d;
		}
	}
}

/* The samples' levels x 16, red and blue doubled: the distance's own units (swatch_dist). */
typedef struct {
	int16_t c[3];
} sample_t;

static void swatch_unpack(const uint16_t *samp, int n, sample_t *out) {
	for (int i = 0; i < n * n; i++) {
		uint16_t p = samp[i];
		out[i] = (sample_t){{(int16_t)((p >> 11) * 32), (int16_t)((p >> 5 & 63) * 16), (int16_t)((p & 31) * 32)}};
	}
}

static void swatch_round(const sample_t *samp, int n, int32_t ctr[SWATCHES][3], int32_t cnt[SWATCHES],
	int32_t pos[SWATCHES][2]) {
	int32_t sum[SWATCHES][3] = {{0}}, at[SWATCHES][2] = {{0}}, own[SWATCHES][3];
	memset(cnt, 0, SWATCHES * sizeof *cnt);
	for (int k = 0; k < SWATCHES; k++) own[k][0] = 2 * ctr[k][0], own[k][1] = ctr[k][1], own[k][2] = 2 * ctr[k][2];
	for (int y = 0; y < n; y++)
		for (int x = 0; x < n; x++, samp++) {
			const int32_t r = samp->c[0], g = samp->c[1], b = samp->c[2];
			int32_t best = 0, bd = INT32_MAX;
			for (int k = 0; k < SWATCHES; k++) {
				int32_t dr = r - own[k][0], dg = g - own[k][1], db = b - own[k][2];
				int32_t d = dr * dr + dg * dg + db * db;
				if (d < bd) bd = d, best = k;
			}
			sum[best][0] += r, sum[best][1] += g, sum[best][2] += b;
			at[best][0] += 2 * x + 1, at[best][1] += 2 * y + 1;
			cnt[best]++;
		}
	for (int k = 0; k < SWATCHES; k++) {
		if (!cnt[k]) continue;
		ctr[k][0] = sum[k][0] / 2 / cnt[k], ctr[k][1] = sum[k][1] / cnt[k], ctr[k][2] = sum[k][2] / 2 / cnt[k];
		for (int j = 0; j < 2; j++) pos[k][j] = at[k][j] * 128 / (cnt[k] * n);
	}
}

static void swatch_end(const int32_t ctr[SWATCHES][3], const int32_t cnt[SWATCHES], const int32_t pos[SWATCHES][2],
	swatch_t w[SWATCHES]) {
	for (int k = 0; k < SWATCHES; k++) {
		int32_t r = ctr[k][0] * 255 / (31 * 16), g = ctr[k][1] * 255 / (63 * 16), b = ctr[k][2] * 255 / (31 * 16);
		w[k] = (swatch_t){{ctr[k][0], ctr[k][1], ctr[k][2]}, cnt[k], 0, 0, 0, 0, pos[k][0], pos[k][1]};
		to_hsv(r, g, b, &w[k].hue, &w[k].sat, &w[k].val);
		w[k].chr = w[k].val - (r < g ? (r < b ? r : b) : (g < b ? g : b));
	}
}

static uint32_t isqrt64(uint64_t n) {
	uint64_t r = 0, bit = (uint64_t)1 << 62;
	while (bit > n) bit >>= 2;
	while (bit) {
		if (n >= r + bit) n -= r + bit, r = (r >> 1) + bit;
		else r >>= 1;
		bit >>= 2;
	}
	return (uint32_t)r;
}

static int32_t isqrt(int32_t n) {
	int32_t r = 0;
	while ((r + 1) * (r + 1) <= n) r++;
	return r;
}

/* The mesh: up to four of the cover's colours, each a soft round blob at one of four fixed places (MESH_AT: top left,
 * bottom right, the right side, the left side; the first of them for fewer colours), each colour at the place nearest
 * where it is on the cover; then the box passes. The colours: its most vivid and most unlike each
 * other, saturated by the tune so they stay colours once the page is darkened; with fewer than three of those, the
 * most common of the rest, greys too, as they are (a black cover with one red line is a dark page with red in a
 * corner, not a red page). In parts: the colours picked from the swatches (mesh_pick), the blobs' rows (mesh_rows). */

/* The same colour again, as the page would show it. */
static bool swatch_alike(const swatch_t *a, const swatch_t *b) {
	bool va = swatch_vivid(a), vb = swatch_vivid(b);
	int32_t dv = abs(a->val - b->val), dh = abs(a->hue - b->hue);
	dh = dh < 1536 - dh ? dh : 1536 - dh;
	if (va && vb) return dh < 92 && dv < 64;
	if (!va && !vb) return dv < 56;
	return dv < 40 && abs(a->chr - b->chr) < 24; /* a dull colour beside its grey */
}

static const int32_t MESH_AT[4][2] = {{31, 26}, {225, 230}, {236, 82}, {20, 174}}; /* x, y of 256 */

static int mesh_pick(const swatch_t w[SWATCHES], const backdrop_tune_t *tune, uint32_t col[4][3], int32_t wt[4]) {
	int pick[4], np = 0;
	int32_t total = 0;
	for (int k = 0; k < SWATCHES; k++) total += w[k].n;
	for (int fill = 0; fill < 2; fill++) /* the vivid ones by their score, then the rest by their share */
		while (np < (fill ? 3 : 4)) {
			int best = -1;
			int32_t bs = 0;
			for (int k = 0; k < SWATCHES; k++) {
				bool skip = !w[k].n || (fill ? np && w[k].n * 25 < total : !swatch_vivid(&w[k]));
				for (int j = 0; j < np && !skip; j++) skip = k == pick[j] || swatch_alike(&w[k], &w[pick[j]]);
				int32_t score = fill ? w[k].n : (38 + w[k].sat) * (51 + w[k].val) * isqrt(w[k].n * 1600 / total);
				if (!skip && (best < 0 || score > bs)) best = k, bs = score;
			}
			if (best < 0) break;
			pick[np++] = best;
		}
	/* Each colour to a place: the order with the least distance in all from where the colours are on the cover (by
	 * what order they were picked in, a cover and its thumb would differ, and the page says nothing of the cover). */
	int order[4] = {0, 1, 2, 3}, best[4] = {0, 1, 2, 3};
	int32_t least = INT32_MAX;
	for (int i = 0; i < 24 && np > 1; i++) { /* every order of four: the places past np go unused */
		int o[4] = {0, 1, 2, 3}, r = i;
		for (int j = 0; j < 3; j++) {
			int k = j + r % (4 - j), t = o[k];
			r /= 4 - j, o[k] = o[j], o[j] = t;
		}
		if (o[0] >= np || (np > 1 && o[1] >= np) || (np > 2 && o[2] >= np)) continue;
		int32_t d = 0;
		for (int j = 0; j < np; j++) {
			int32_t dx = w[pick[j]].x - MESH_AT[o[j]][0], dy = (w[pick[j]].y - MESH_AT[o[j]][1]);
			d += dx * dx + dy * dy;
		}
		if (d < least) least = d, memcpy(best, o, sizeof best);
	}
	for (int j = 0; j < np; j++) order[best[j]] = pick[j];
	for (int j = 0; j < np; j++) {
		const swatch_t *s = &w[order[j]];
		bool vivid = swatch_vivid(s);
		/* A grey keeps its chroma, not its saturation: lifted from near black, that would be a colour. */
		int32_t val = vivid ? (s->val > 89 ? s->val : 89) : (s->val > 40 ? s->val : 40);
		int32_t sat = vivid ? s->sat * tune->mesh_sat / 100 : s->chr * 255 / val;
		from_hsv(s->hue, sat > 255 ? 255 : sat, val, col[j]);
		/* Its blob's weight, of 256: all of it from a fifth of the cover up, under a third for a speck, so a small
		 * accent is a glow in its corner, not half the page. */
		int32_t share = s->n * 100 / total;
		wt[j] = 80 + 176 * (share < 20 ? share : 20) / 20;
	}
	return np;
}

/* The mesh's colour at (u, v) (the page's width 256) with its blobs' weights falling to the power power (1, 2 or 4). A
 * blob's weight falls with its distance squared d2 (squared, over 32) as 1 / (d2 + R2) to the power: 1 runs the
 * colours into each other across the page, 4 keeps each to its own part. */
static void mesh_px(int32_t u, int32_t v, int power, const uint32_t col[4][3], const int32_t wt[4], int np, uint32_t out[3]) {
	enum { R2 = 200 };
	uint32_t wk[4], wsum = 0, acc[3] = {0, 0, 0};
	for (int j = 0; j < np; j++) {
		int32_t dx = u - MESH_AT[j][0], dy = (v - MESH_AT[j][1]) * 5 / 3; /* the page is 3:5: round on the screen */
		uint32_t q = ((uint32_t)(dx * dx + dy * dy) >> 5) + R2; /* 200 .. 6600 */
		if (power <= 1) wk[j] = (1u << 24) / q;
		else {
			wk[j] = (1u << 30) / (q * q);				  /* 24 .. 26843 */
			if (power >= 4) wk[j] = wk[j] * wk[j] >> 2; /* under 2^28: four of them fit */
		}
		wsum += wk[j];
	}
	int shift = 0; /* the weights' sum under 2^19: times a colour (under 2^12) it fits */
	while (wsum >> shift >= 1u << 19) shift++;
	wsum = 0;
	for (int j = 0; j < np; j++) {
		wk[j] = (wk[j] >> shift) * (uint32_t)wt[j] >> 8, wsum += wk[j];
		for (int k = 0; k < 3; k++) acc[k] += wk[j] * col[j][k];
	}
	for (int k = 0; k < 3; k++) out[k] = wsum ? acc[k] / wsum : 0;
}

/* mesh_blend (0 tight .. 100 wide) between the powers: 0 the 4th, 50 the square, 100 the 1st, and between them the
 * two neighbours' colours mixed. */
static void mesh_rows(planes_t pl, int oh, const uint32_t col[4][3], const int32_t wt[4], int np,
	const backdrop_tune_t *tune, int oy0, int oy1) {
	const int blend = tune->mesh_blend < 0 ? 0 : tune->mesh_blend > 100 ? 100 : tune->mesh_blend;
	int pa = 1, pb = 1;
	uint32_t t = 0; /* of 256 toward pb */
	if (blend < 50) pa = 4, pb = 2, t = (uint32_t)blend * 256 / 50;
	else if (blend < 100) pa = 2, pb = 1, t = (uint32_t)(blend - 50) * 256 / 50;
	for (int oy = oy0; oy < oy1; oy++)
		for (int ox = 0; ox < SW; ox++) {
			int32_t u = (2 * ox + 1) * 128 / SW, v = (2 * oy + 1) * 128 / oh;
			uint32_t a[3], b[3];
			mesh_px(u, v, pa, col, wt, np, a);
			if (t) mesh_px(u, v, pb, col, wt, np, b);
			for (int k = 0; k < 3; k++)
				pl[k][oy * SW + ox] = (uint16_t)(t ? (a[k] * (256 - t) + b[k] * t + 128) >> 8 : a[k]);
		}
}

/* The duotone: the blur's lightness, stretched to its whole range, laid from a dark end to a bright one. The bright
 * end is the cover's most vivid colour (its lightest when it is all greys), lifted to a least lightness so a dark
 * cover is not a black page; the dark end its darkest colour, dark_pct percent as light, then part of the way to the
 * bright end. The contrast (dark_pct: 60 low, 35, 15 high) moves both: lower, the dark end nearer the bright one and
 * the bright end's least lightness lower. In parts: the two colours from the swatches (duo_ends), the cover's blur,
 * then the lightness range and the colours laid by it (duo_lay). */
static void duo_ends(const swatch_t w[SWATCHES], int dark_pct, uint32_t lo[3], uint32_t hi[3]) {
	static const int32_t top[3] = {31 * 64, 63 * 64, 31 * 64};
	int dark = 0, light = 0, vivid = -1;
	int32_t dl = INT32_MAX, ll = -1, vs = -1, total = 0;
	for (int k = 0; k < SWATCHES; k++) total += w[k].n;
	for (int k = 0; k < SWATCHES; k++) {
		if (!w[k].n) continue;
		int32_t l = (w[k].c[0] * 154 + w[k].c[1] * 150 + w[k].c[2] * 58) >> 8, share = w[k].n * 100 / total;
		int32_t v = w[k].chr * (100 + 16 * (share < 25 ? share : 25)) / 100;
		if (l < dl) dl = l, dark = k;
		if (l > ll) ll = l, light = k;
		if (swatch_vivid(&w[k]) && v > vs) vs = v, vivid = k;
	}
	if (vivid < 0) vivid = light;
	const int32_t least = 128 + 35 - dark_pct, val = w[vivid].val; /* the bright end's least value, 0..255 */
	for (int k = 0; k < 3; k++) {
		int32_t c = w[vivid].c[k] * 4;
		/* A colour lifted keeps its saturation; a grey its chroma (scaled up from near black it would be a colour). */
		if (val < least) c = swatch_vivid(&w[vivid]) ? c * least / val : c + top[k] * (least - val) / 255;
		hi[k] = (uint32_t)(c > top[k] ? top[k] : c);
	}
	const int32_t near = dark_pct > 15 ? (dark_pct - 15) * 4 / 5 : 0; /* percent of the way to the bright end */
	for (int k = 0; k < 3; k++) {
		int32_t c = w[dark].c[k] * 4 * dark_pct / 100;
		lo[k] = (uint32_t)(c + ((int32_t)hi[k] - c) * near / 100);
	}
}

static void duo_lay(planes_t pl, int oh, const uint32_t lo[3], const uint32_t hi[3]) {
	uint32_t ymin = UINT32_MAX, ymax = 0;
	for (int i = 0; i < SW * oh; i++) {
		uint32_t y = (pl[0][i] * 154u + pl[1][i] * 150u + pl[2][i] * 58u) >> 8;
		ymin = y < ymin ? y : ymin;
		ymax = y > ymax ? y : ymax;
	}
	for (int i = 0; i < SW * oh; i++) {
		uint32_t y = (pl[0][i] * 154u + pl[1][i] * 150u + pl[2][i] * 58u) >> 8;
		uint32_t t = ymax > ymin ? (y - ymin) * 4096 / (ymax - ymin) : 2048;
		for (int k = 0; k < 3; k++) pl[k][i] = (uint16_t)(lo[k] + (uint32_t)(((int32_t)hi[k] - (int32_t)lo[k]) * (int32_t)t / 4096));
	}
}

/* The planes' colours pct percent as far from their grey as they were; red and blue are in half green's range. */
static void saturate_planes(planes_t pl, int oh, int pct) {
	for (int i = 0; i < SW * oh; i++) {
		int32_t y = (pl[0][i] * 154 + pl[1][i] * 150 + pl[2][i] * 58) >> 8;
		for (int k = 0; k < 3; k++) {
			int32_t grey = k == 1 ? y : y / 2, top = (k == 1 ? 63 : 31) * 64;
			int32_t c = grey + (pl[k][i] - grey) * pct / 100;
			pl[k][i] = (uint16_t)(c < 0 ? 0 : c > top ? top : c);
		}
	}
}

/* ---- a look's planes, a part at a time ----------------------------------------------- */

/* The parts, in order: the swatches (mesh and duotone: SWATCH_PARTS, two rounds each; the last picks the colours), the
 * cover's fit (blur and duotone) or the blobs (mesh) in FILL_PARTS bands of rows, the box passes one a part, then the
 * duotone's colours laid, or the blur's saturation. */
enum { SWATCH_PARTS = 4, FILL_PARTS = 4 };

static int planes_passes(const backdrop_planes_t *j) {
	return j->kind == BACKDROP_BLUR ? j->tune.passes : BACKDROP_TUNE_NORMAL_PASSES;
}

static int planes_parts(const backdrop_planes_t *j) {
	int tail = j->kind == BACKDROP_DUOTONE || (j->kind == BACKDROP_BLUR && j->tune.sat_pct != 100);
	return (j->kind == BACKDROP_BLUR ? 0 : SWATCH_PARTS) + FILL_PARTS + planes_passes(j) + tail;
}

int backdrop_planes_begin(backdrop_planes_t *j, const uint16_t *src, int size, int sh, backdrop_kind_t kind,
	const backdrop_tune_t *tune) {
	static const backdrop_tune_t normal = BACKDROP_TUNE_NORMAL;
	memset(j, 0, sizeof *j);
	j->src = src;
	j->size = size;
	j->sh = sh;
	j->kind = kind;
	j->tune = tune ? *tune : normal;
	return sh;
}

bool backdrop_planes_step(backdrop_planes_t *j, uint16_t pl[3][BACKDROP_SMALL_W * BACKDROP_SMALL_H]) {
	int part = j->part, oh = j->sh;
	if (part >= planes_parts(j)) return true;
	j->part++;
	if (j->kind != BACKDROP_BLUR) {
		if (part < SWATCH_PARTS) {
			if (part == 0) {
				j->n = swatch_sample(j->src, j->size, j->samp);
				swatch_seed(j->samp, j->n, j->ctr);
			}
			sample_t px[SWATCH_N * SWATCH_N];
			swatch_unpack(j->samp, j->n, px);
			for (int r = 0; r < SWATCH_ROUNDS / SWATCH_PARTS; r++) swatch_round(px, j->n, j->ctr, j->cnt, j->pos);
			if (part == SWATCH_PARTS - 1) {
				swatch_t w[SWATCHES];
				swatch_end(j->ctr, j->cnt, (const int32_t (*)[2])j->pos, w);
				if (j->kind == BACKDROP_MESH) j->np = mesh_pick(w, &j->tune, j->col, j->wt);
				else duo_ends(w, j->tune.dark_pct, j->col[0], j->col[1]);
			}
			return j->part >= planes_parts(j);
		}
		part -= SWATCH_PARTS;
	}
	if (part < FILL_PARTS) {
		int oy0 = part * oh / FILL_PARTS, oy1 = (part + 1) * oh / FILL_PARTS;
		if (j->kind == BACKDROP_MESH) mesh_rows(pl, oh, (const uint32_t (*)[3])j->col, j->wt, j->np, &j->tune, oy0, oy1);
		else fit_rows(pl, j->src, j->size, j->size, oh, oy0, oy1);
		return j->part >= planes_parts(j);
	}
	part -= FILL_PARTS;
	if (part < planes_passes(j)) blur_pass(pl, oh);
	else if (j->kind == BACKDROP_DUOTONE) duo_lay(pl, oh, j->col[0], j->col[1]);
	else saturate_planes(pl, oh, j->tune.sat_pct);
	return j->part >= planes_parts(j);
}

/* The look's planes, sh high, all at once. */
static void make_planes_into(planes_t pl, const uint16_t *src, int size, int sh, backdrop_kind_t kind,
	const backdrop_tune_t *tune) {
	backdrop_planes_t j;
	backdrop_planes_begin(&j, src, size, sh, kind, tune);
	while (!backdrop_planes_step(&j, pl)) {
	}
}

/* ---- the mini player's strip and the page ------------------------------------------ */

/* The planes, SW wide and sh high, of the kind of look from a size x size cover. */
static void make_planes(const uint16_t *src, int size, int sh, backdrop_kind_t kind, const backdrop_tune_t *tune) {
	make_planes_into(plane, src, size, sh, kind, tune);
}

/* The chroma (channel spread, of 1024) at which a colour may go all the way down to min_lum under a grey floor; less,
 * it is held that share of the way from the grey floor down. */
#define GREY_FLOOR_FULL 300u

/* Rows y0..y1 of the planes in, keep_pct of them and the rest toward, held between the luminances min_lum and max_lum
 * (or, above min_lum, the grey floor: backdrop_tune_t) and lifted to the luma min_luma, into out (in may be out's
 * own). */
static void hold_rows(const uint16_t in[3][SW * SH], backdrop_small_t *out, int y0, int y1, int keep_pct, uint16_t toward,
	int min_luma, double min_lum, double max_lum, int grey_floor) {
	const uint32_t to[3] = {(uint32_t)(toward >> 11) * 64, (uint32_t)(toward >> 5 & 63) * 64, (uint32_t)(toward & 31) * 64};
	const uint32_t lo = lum_limit(min_lum), hi = lum_limit(max_lum);
	const uint32_t glo = grey_floor > 0 && grey_floor / 10000.0 > min_lum ? lum_limit(grey_floor / 10000.0) : lo;
	for (int i = y0 * SW; i < y1 * SW; i++) {
		uint32_t c[3];
		for (int k = 0; k < 3; k++)
			c[k] = (in[k][i] * (uint32_t)keep_pct + to[k] * (uint32_t)(100 - keep_pct) + 50) / 100;
		uint32_t least = lo;
		if (glo > lo) {
			/* the cover's chroma here (before toward's tint, which is not the cover's colour): the channels' spread,
			 * each brought to 0..1024 (red and blue have half green's levels) */
			uint32_t r = in[0][i] * 1024u / (31 * 64), g = in[1][i] * 1024u / (63 * 64), b = in[2][i] * 1024u / (31 * 64);
			uint32_t mx = r > g ? (r > b ? r : b) : (g > b ? g : b), mn = r < g ? (r < b ? r : b) : (g < b ? g : b);
			uint32_t f = mx - mn >= GREY_FLOOR_FULL ? 1024 : (mx - mn) * 1024 / GREY_FLOOR_FULL;
			least = glo - (uint32_t)((uint64_t)(glo - lo) * f >> 10);
		}
		hold_lum(c, least, hi);
		/* Luma in green's 0..63 x 64: the weights .299 .587 .114 x 256, with red and blue doubled to green's range. */
		int lift = min_luma * 64 - (int)((c[0] * 154u + c[1] * 150u + c[2] * 58u) >> 8);
		if (lift > 0) {
			c[0] += (uint32_t)(lift + 1) / 2;
			c[1] += (uint32_t)lift;
			c[2] += (uint32_t)(lift + 1) / 2;
			if (c[0] > 31 * 64) c[0] = 31 * 64;
			if (c[1] > 63 * 64) c[1] = 63 * 64;
			if (c[2] > 31 * 64) c[2] = 31 * 64;
		}
		for (int k = 0; k < 3; k++) out->c[k][i] = (uint16_t)c[k];
	}
}

/* backdrop_strip with the small image sh rows high (1..SH): a taller area keeps more of the cover's shape. min_luma is
 * the strip's floor (luma, green's 0..63); min_lum and max_lum the page's (WCAG luminance, 0 and 1 for none), which
 * hold for saturated colours too: a pure red at a grey's luma is far brighter. */
static void blur_rows(const uint16_t *src, int size, uint16_t *dst, int h, int sh, int keep_pct, uint16_t toward, int min_luma,
	double min_lum, double max_lum, backdrop_kind_t kind, const backdrop_tune_t *tune) {
	static backdrop_small_t small;
	make_planes(src, size, sh, kind, tune);
	hold_rows(plane, &small, 0, sh, keep_pct, toward, min_luma, min_lum, max_lum, tune ? tune->grey_floor : 0);
	upscale_rows(small.c, sh, dst, h, 0, h, NULL);
}

void backdrop_strip(const uint16_t *src, int size, uint16_t *dst, int h, int keep_pct, uint16_t toward, int min_luma) {
	blur_rows(src, size, dst, h, STRIP_SH, keep_pct, toward, min_luma, 0, 1, BACKDROP_BLUR, NULL);
}

void backdrop_page(const uint16_t *src, int size, uint16_t *dst, int h, int keep_pct, uint16_t toward, double min_lum,
	double max_lum) {
	backdrop_page_kind(src, size, dst, h, keep_pct, toward, min_lum, max_lum, BACKDROP_BLUR, NULL);
}

static int page_sh(int h) {
	return h / 10 < 1 ? 1 : h / 10 > SH ? SH : h / 10;
}

int backdrop_page_sh(int h) {
	return page_sh(h);
}

void backdrop_page_kind(const uint16_t *src, int size, uint16_t *dst, int h, int keep_pct, uint16_t toward, double min_lum,
	double max_lum, backdrop_kind_t kind, const backdrop_tune_t *tune) {
	blur_rows(src, size, dst, h, page_sh(h), keep_pct, toward, 0, min_lum, max_lum, kind, tune);
}

void backdrop_page_draft(const uint16_t *src, int size, uint16_t *dst, int h, int keep_pct, uint16_t toward, double min_lum,
	double max_lum, backdrop_kind_t kind, const backdrop_tune_t *tune, const uint32_t scale[3]) {
	static backdrop_small_t small;
	const int sh = page_sh(h);
	make_planes(src, size, sh, kind, tune);
	hold_rows(plane, &small, 0, sh, keep_pct, toward, 0, min_lum, max_lum, tune ? tune->grey_floor : 0);
	upscale_draft(small.c, sh, dst, h, scale);
}

void backdrop_page_top(const uint16_t *src, int size, uint16_t *dst, int h, int rows, int keep_pct, uint16_t toward,
	double min_lum, double max_lum, backdrop_kind_t kind, const backdrop_tune_t *tune) {
	static backdrop_small_t small;
	int sh = page_sh(h);
	if (rows <= 0) return;
	if (rows > h) rows = h;
	make_planes(src, size, sh, kind, tune);
	int sy_end = (sample_at(rows - 1, sh, h) >> 8) + 2;
	if (sy_end > sh) sy_end = sh;
	hold_rows(plane, &small, 0, sy_end, keep_pct, toward, 0, min_lum, max_lum, tune ? tune->grey_floor : 0);
	upscale_rows(small.c, sh, dst, h, 0, rows, NULL);
}

int backdrop_page_planes(const uint16_t *src, int size, backdrop_small_t *dst, int h, backdrop_kind_t kind,
	const backdrop_tune_t *tune) {
	make_planes_into(dst->c, src, size, page_sh(h), kind, tune);
	return page_sh(h);
}

void backdrop_page_hold(backdrop_small_t *small, int y0, int y1, int keep_pct, uint16_t toward, double min_lum,
	double max_lum) {
	hold_rows(small->c, small, y0, y1, keep_pct, toward, 0, min_lum, max_lum, 0);
}

void backdrop_page_hold_grey(backdrop_small_t *small, int y0, int y1, int keep_pct, uint16_t toward, double min_lum,
	double max_lum, int grey_floor) {
	hold_rows(small->c, small, y0, y1, keep_pct, toward, 0, min_lum, max_lum, grey_floor);
}

void backdrop_upscale_finish(const backdrop_small_t *src, int sh, uint16_t *dst, int h, int32_t row0, int32_t rows,
	const backdrop_finish_t *f) {
	upscale_rows(src->c, sh, dst, h, row0, rows, f);
}

void backdrop_upscale_flat(const backdrop_small_t *src, int sh, uint16_t *dst, int h, int32_t row0, int32_t rows,
	const backdrop_finish_t *f) {
	upscale_rows_any(src->c, sh, dst, h, row0, rows, f, true);
}
/* ---- the reflection ------------------------------------------------------ */

/* 1 / d of 2^32 (d 2 or more), rounded up: div_by(sum, recip32(d)) is sum / d exactly while sum * d < 2^32 (the excess, under d parts
 * of 2^32 a unit, never reaches the next whole one). A divide is about 36 cycles on the R1, a multiply a few. */
static inline uint32_t recip32(uint32_t d) {
	return 0xffffffffu / d + 1;
}

static inline uint32_t div_by(uint32_t sum, uint32_t recip) {
	return (uint32_t)((uint64_t)sum * recip >> 32);
}

/* 1 / (2r + 1) of 2^16 rounded up for r in 1..4: exact for sum <= 10000 (the reflection planes stay <= 9 x 504),
 * saving a 64-bit multiply on every pixel of the box passes. */
static inline uint32_t box_recip16(int r) {
	static const uint16_t tbl[5] = {0, 21846, 13108, 9363, 7282};
	return r >= 1 && r <= 4 ? tbl[r] : 0;
}

/* One box pass of radius r over n values stride apart, past the ends 0 (the layer fades out beyond them). */
static void box_zero(uint16_t *p, int n, int stride, int r, uint16_t *line) {
	const uint32_t m16 = box_recip16(r);
	const uint32_t recip = m16 ? 0 : recip32((uint32_t)(2 * r + 1)); /* r >= 1; sum is at most 9 x 65535 */
	uint32_t sum = 0;
	for (int i = 0; i < n; i++) line[i] = p[i * stride];
	for (int i = 0; i <= r && i < n; i++) sum += line[i];
	if (m16) {
		for (int i = 0; i < n; i++) {
			p[i * stride] = (uint16_t)((sum * m16) >> 16);
			if (i + r + 1 < n) sum += line[i + r + 1];
			if (i - r >= 0) sum -= line[i - r];
		}
		return;
	}
	for (int i = 0; i < n; i++) {
		p[i * stride] = (uint16_t)div_by(sum, recip);
		if (i + r + 1 < n) sum += line[i + r + 1];
		if (i - r >= 0) sum -= line[i - r];
	}
}

/* Row-major vertical box_zero: sequential memory access keeps the planes in L1 cache instead of striding down
 * columns. Bit-for-bit identical to column-by-column box_zero. */
static void box_zero_vert(uint16_t *p, int hw, int hh, int r, uint16_t *line) {
	const uint32_t m16 = box_recip16(r);
	if (hw > 512 || !m16) {
		for (int x = 0; x < hw; x++) box_zero(p + x, hh, hw, r, line);
		return;
	}
	uint32_t sum[512];
	uint16_t ring[5][512];
	const int mod = r + 1;
	memset(sum, 0, (size_t)hw * sizeof *sum);
	for (int k = 0; k <= r && k < hh; k++) {
		const uint16_t *src = p + (size_t)k * (size_t)hw;
		for (int x = 0; x < hw; x++) sum[x] += src[x];
	}
	for (int k = 0; k < hh; k++) {
		uint16_t *cur = p + (size_t)k * (size_t)hw;
		uint16_t *save = ring[k % mod];
		const uint16_t *add = k + r + 1 < hh ? p + (size_t)(k + r + 1) * (size_t)hw : NULL;
		const uint16_t *sub = k - r >= 0 ? ring[(k - r) % mod] : NULL;
		for (int x = 0; x < hw; x++) {
			uint16_t orig = cur[x];
			cur[x] = (uint16_t)((sum[x] * m16) >> 16);
			if (add) sum[x] += add[x];
			if (sub) sum[x] -= sub[x];
			save[x] = orig;
		}
	}
}

/* How much of pixel (x, y) of a corner square lies inside its arc of radius r (the arc's centre at (r, r)), of 16:
 * 4 x 4 samples. */
static int32_t corner_cover(int x, int y, int r) {
	int32_t in = 0;
	for (int j = 0; j < 4; j++)
		for (int i = 0; i < 4; i++) {
			int32_t dx = (r * 8) - (x * 8 + 2 * i + 1), dy = (r * 8) - (y * 8 + 2 * j + 1);
			in += dx * dx + dy * dy <= r * r * 64;
		}
	return in;
}

/* f (of 65536) to the power p / 100 (100 to 200), of 65536: by square roots (no pow here) at 100, 125, 150 and 200, and
 * in between the two either side mixed. */
static uint32_t fade_pow(uint32_t f, int p) {
	if (p <= 100) return f;
	uint64_t f16 = f;
	if (p >= 200) return (uint32_t)(f16 * f16 >> 16);
	uint32_t half = isqrt64(f16 << 16); /* f^0.5, of 65536 */
	uint32_t p150 = (uint32_t)(f16 * half >> 16);
	if (p >= 150) return (p150 * (uint32_t)(200 - p) + (uint32_t)(f16 * f16 >> 16) * (uint32_t)(p - 150)) / 50;
	uint32_t p125 = (uint32_t)(f16 * isqrt64((uint64_t)half << 16) >> 16);
	if (p >= 125) return (p125 * (uint32_t)(150 - p) + p150 * (uint32_t)(p - 125)) / 25;
	return (f * (uint32_t)(125 - p) + p125 * (uint32_t)(p - 100)) / 25;
}

/* Rows k0..k1 of the half-size layer's four planes, hh rows of hw: the cover from its foot, pad columns clear each side.
 * Colour x 8 times coverage of 256 (premultiplied), and coverage, each 2 x 2 summed. Interior 2 x 2 blocks have full
 * coverage (256) and write each half-size pixel once. */
static void refl_fill_rows(const uint16_t *cover, int size, int radius, int pad, int k0, int k1, uint16_t *pl, int hw,
	int hh) {
#define PL(c, k, x) pl[((size_t)(c) * (size_t)hh + (size_t)(k)) * (size_t)hw + (size_t)(x)]
	bool even_x = (pad & 1) == 0 && (size & 1) == 0;
	int hx0 = pad >> 1, half_s = size >> 1;
	for (int k = k0; k < k1; k++) {
		if (even_x && (k & 1) == 0 && k >= radius && k + 1 < k1) {
			const uint16_t *s0 = cover + (size_t)(size - 1 - k) * (size_t)size;
			const uint16_t *s1 = s0 - size;
			int hk = k >> 1;
			uint16_t *p0 = &PL(0, hk, hx0), *p1 = &PL(1, hk, hx0), *p2 = &PL(2, hk, hx0), *p3 = &PL(3, hk, hx0);
			for (int i = 0; i < half_s; i++) {
				uint32_t a = s0[2 * i], b = s0[2 * i + 1], d = s1[2 * i], e = s1[2 * i + 1];
				p0[i] = (uint16_t)(((a >> 11) + (b >> 11) + (d >> 11) + (e >> 11)) << 1);
				p1[i] = (uint16_t)((((a >> 5) & 63u) + ((b >> 5) & 63u) + ((d >> 5) & 63u) + ((e >> 5) & 63u)) << 1);
				p2[i] = (uint16_t)(((a & 31u) + (b & 31u) + (d & 31u) + (e & 31u)) << 1);
				p3[i] = 256;
			}
			k++;
			continue;
		}
		const uint16_t *s = cover + (size_t)(size - 1 - k) * (size_t)size;
		for (int x = 0; x < size; x++) {
			uint32_t c = 256;
			if (k < radius && (x < radius || x >= size - radius))
				c = (uint32_t)corner_cover(x < radius ? x : size - 1 - x, k, radius) * 16;
			int hx = (pad + x) / 2, hk = k / 2;
			PL(0, hk, hx) += (uint16_t)((s[x] >> 11) * 8 * c >> 10); /* a quarter each */
			PL(1, hk, hx) += (uint16_t)((s[x] >> 5 & 63) * 8 * c >> 10);
			PL(2, hk, hx) += (uint16_t)((s[x] & 31) * 8 * c >> 10);
			PL(3, hk, hx) += (uint16_t)(c >> 2);
		}
	}
#undef PL
}

/* v (the planes here, at their own scale) at a of 256 over the pixel cd, the result then darkened by shade of 256;
 * round of 256 is added before the cut, as a whole RGB565 level lost where a faint shade starts is a line. */
static inline uint16_t refl_over(uint32_t cd, const uint32_t v[4], uint32_t a, uint32_t round, uint32_t shade) {
	uint32_t al = a * v[3] >> 8; /* this pixel's alpha, of 256 */
	uint32_t rr = (((v[0] * a / 8 + (cd >> 11) * (256 - al)) * (256 - shade) >> 8) + round) >> 8;
	uint32_t g = (((v[1] * a / 8 + (cd >> 5 & 63) * (256 - al)) * (256 - shade) >> 8) + round) >> 8;
	uint32_t b = (((v[2] * a / 8 + (cd & 31) * (256 - al)) * (256 - shade) >> 8) + round) >> 8;
	return (uint16_t)((rr > 31 ? 31 : rr) << 11 | (g > 63 ? 63 : g) << 5 | (b > 31 ? 31 : b));
}

/* refl_over with shade == 0 and round == 128, given ia = 256 - (a * v3 >> 8). */
static inline uint16_t refl_over_ia(uint32_t cd, uint32_t v0, uint32_t v1, uint32_t v2, uint32_t a, uint32_t ia) {
	uint32_t rr = (((v0 * a) >> 3) + (cd >> 11) * ia + 128u) >> 8;
	uint32_t g = (((v1 * a) >> 3) + ((cd >> 5) & 63u) * ia + 128u) >> 8;
	uint32_t b = (((v2 * a) >> 3) + (cd & 31u) * ia + 128u) >> 8;
	return (uint16_t)((rr > 31u ? 31u : rr) << 11 | (g > 63u ? 63u : g) << 5 | (b > 31u ? 31u : b));
}

/* refl_over with shade == 0 and round == 128 (the plain reflection's inner loop). */
static inline uint16_t refl_over_plain(uint32_t cd, uint32_t v0, uint32_t v1, uint32_t v2, uint32_t v3, uint32_t a) {
	return refl_over_ia(cd, v0, v1, v2, a, 256u - (a * v3 >> 8));
}

/* Rows k0..k1 of the plain reflection upscaled and composited onto dst. Each pair of output pixels between half-size
 * columns l and l+1 falls at 1/4 and 3/4, so horizontal interpolation uses only shifts and adds. draft: every other row,
 * each pair one pixel (half way), copied to the next. */
static void refl_plain_rows(const uint16_t *pl, int hw, int hh, uint16_t *dst, int lw, int h, int peak, int power,
	int k0_out, int k1_out, int32_t *row, bool draft) {
	enum { IN = 12 };
#define PL(c, k, x) pl[((size_t)(c) * (size_t)hh + (size_t)(k)) * (size_t)hw + (size_t)(x)]
	uint32_t (*rrow)[4] = (uint32_t (*)[4])(void *)row;
	const int pairs = (lw - 1) / 2; /* pairs (2*l + 1, 2*l + 2) that both lie within lw */
	for (int k = k0_out; k < k1_out; k += draft ? 2 : 1) {
		uint32_t a = (uint32_t)peak * fade_pow((uint32_t)((h - k) * 65536 / h), power) >> 16;
		if (k < IN) a = a * (uint32_t)(2 * k + 1) / (2 * IN);
		if (a == 0) continue;
		const uint32_t full_ia = 256u - a;
		int32_t p = k * 128 - 64;
		p = p < 0 ? 0 : p > (hh - 1) * 256 ? (hh - 1) * 256 : p;
		int k0 = p >> 8, k1 = k0 + 1 < hh ? k0 + 1 : k0;
		uint32_t fk = (uint32_t)(p & 255), ifk = 256u - fk;
		const uint16_t *p0a = &PL(0, k0, 0), *p0b = &PL(0, k1, 0);
		const uint16_t *p1a = &PL(1, k0, 0), *p1b = &PL(1, k1, 0);
		const uint16_t *p2a = &PL(2, k0, 0), *p2b = &PL(2, k1, 0);
		const uint16_t *p3a = &PL(3, k0, 0), *p3b = &PL(3, k1, 0);
		for (int x = 0; x < hw; x++) {
			rrow[x][0] = p0a[x] * ifk + p0b[x] * fk;
			rrow[x][1] = p1a[x] * ifk + p1b[x] * fk;
			rrow[x][2] = p2a[x] * ifk + p2b[x] * fk;
			rrow[x][3] = p3a[x] * ifk + p3b[x] * fk;
		}
		uint16_t *d = dst + (size_t)k * (size_t)lw;
		if (draft) { /* (the first and last columns are left: next to nothing is there) */
			for (int l = 0; l < pairs; l++) {
				const uint32_t *L = rrow[l], *R = rrow[l + 1];
				if ((L[3] | R[3]) == 0) continue;
				d[2 * l + 1] = d[2 * l + 2] = refl_over_plain(d[2 * l + 1], (L[0] + R[0]) >> 9, (L[1] + R[1]) >> 9,
					(L[2] + R[2]) >> 9, (L[3] + R[3]) >> 9, a);
			}
			if (k + 1 < k1_out) memcpy(d + lw, d, (size_t)lw * sizeof *d);
			continue;
		}
		if (rrow[0][3])
			d[0] = refl_over_plain(d[0], rrow[0][0] >> 8, rrow[0][1] >> 8, rrow[0][2] >> 8, rrow[0][3] >> 8, a);
		for (int l = 0; l < pairs; l++) {
			const uint32_t *L = rrow[l], *R = rrow[l + 1];
			uint32_t la = L[3], ra = R[3];
			if ((la | ra) == 0) continue;
			int x1 = 2 * l + 1;
			if (la == 65536u && ra == 65536u) {
				d[x1] = refl_over_ia(d[x1], (L[0] * 3 + R[0]) >> 10, (L[1] * 3 + R[1]) >> 10,
					(L[2] * 3 + R[2]) >> 10, a, full_ia);
				d[x1 + 1] = refl_over_ia(d[x1 + 1], (L[0] + R[0] * 3) >> 10, (L[1] + R[1] * 3) >> 10,
					(L[2] + R[2] * 3) >> 10, a, full_ia);
			} else {
				d[x1] = refl_over_plain(d[x1], (L[0] * 3 + R[0]) >> 10, (L[1] * 3 + R[1]) >> 10,
					(L[2] * 3 + R[2]) >> 10, (la * 3 + ra) >> 10, a);
				d[x1 + 1] = refl_over_plain(d[x1 + 1], (L[0] + R[0] * 3) >> 10, (L[1] + R[1] * 3) >> 10,
					(L[2] + R[2] * 3) >> 10, (la + ra * 3) >> 10, a);
			}
		}
		if (2 * pairs + 1 < lw) {
			if (lw == 2 * hw) {
				const uint32_t *E = rrow[hw - 1];
				if (E[3]) d[lw - 1] = refl_over_plain(d[lw - 1], E[0] >> 8, E[1] >> 8, E[2] >> 8, E[3] >> 8, a);
			} else {
				const uint32_t *L = rrow[pairs], *R = rrow[pairs + 1];
				if (L[3] | R[3])
					d[lw - 1] = refl_over_plain(d[lw - 1], (L[0] * 3 + R[0]) >> 10, (L[1] * 3 + R[1]) >> 10,
						(L[2] * 3 + R[2]) >> 10, (L[3] * 3 + R[3]) >> 10, a);
			}
		}
	}
#undef PL
}

/* box_zero, but before the first value its value goes on: the floor's reflection has no fade from nothing at the foot. */
static void box_foot_held(uint16_t *p, int n, int stride, int r, uint16_t *line) {
	const uint32_t recip = recip32((uint32_t)(2 * r + 1)); /* r >= 1; sum is at most 9 x 65535 */
	uint32_t sum = 0;
	for (int i = 0; i < n; i++) line[i] = p[i * stride];
	for (int i = 0; i <= r && i < n; i++) sum += line[i];
	sum += (uint32_t)r * line[0];
	for (int i = 0; i < n; i++) {
		p[i * stride] = (uint16_t)div_by(sum, recip);
		if (i + r + 1 < n) sum += line[i + r + 1];
		sum -= i - r >= 0 ? line[i - r] : line[0];
	}
}

/* Row-major vertical box_foot_held, bit-for-bit identical to column-by-column box_foot_held. */
static void box_foot_held_vert(uint16_t *p, int hw, int hh, int r, uint16_t *line) {
	const uint32_t m16 = box_recip16(r);
	if (hw > 512 || !m16 || hh < 1) {
		for (int x = 0; x < hw; x++) box_foot_held(p + x, hh, hw, r, line);
		return;
	}
	uint32_t sum[512];
	uint16_t first[512], ring[5][512];
	const int mod = r + 1;
	memcpy(first, p, (size_t)hw * sizeof *first);
	for (int x = 0; x < hw; x++) sum[x] = (uint32_t)r * first[x];
	for (int k = 0; k <= r && k < hh; k++) {
		const uint16_t *src = p + (size_t)k * (size_t)hw;
		for (int x = 0; x < hw; x++) sum[x] += src[x];
	}
	for (int k = 0; k < hh; k++) {
		uint16_t *cur = p + (size_t)k * (size_t)hw;
		uint16_t *save = ring[k % mod];
		const uint16_t *add = k + r + 1 < hh ? p + (size_t)(k + r + 1) * (size_t)hw : NULL;
		const uint16_t *sub = k - r >= 0 ? ring[(k - r) % mod] : first;
		for (int x = 0; x < hw; x++) {
			uint16_t orig = cur[x];
			cur[x] = (uint16_t)((sum[x] * m16) >> 16);
			if (add) sum[x] += add[x];
			sum[x] -= sub[x];
			save[x] = orig;
		}
	}
}

/* An ease from a to b, at both ends, with its length's reciprocal. */
typedef struct {
	int32_t a, b;
	uint32_t recip;
} ease_t;

static ease_t ease(int32_t a, int32_t b) {
	return (ease_t){a, b, b > a ? recip32((uint32_t)(b - a)) : 0};
}

/* v between its ends: of 256. */
static inline uint32_t smooth256(int32_t v, const ease_t *e) {
	if (v <= e->a) return 0;
	if (v >= e->b) return 256;
	uint32_t t = div_by((uint32_t)(v - e->a) * 256, e->recip);
	return (t * t >> 8) * (768 - 2 * t) >> 8;
}

/* The shadow where the cover stands, for one row of the floor: a tight line where it touches, starting inside the
 * rounded corners, which do not touch; and a faint pool, reaching past the sides, further with distance, as light gets
 * round them. */
enum { TOUCH = 70, TOUCH_ROWS = 12, POOL = 36, POOL_ROWS = 56 };
typedef struct {
	uint32_t touch, pool; /* each at its full, of 256 */
	ease_t touch_x, pool_x;
} shadow_row_t;

/* The row k out from the cover's foot. */
static shadow_row_t shadow_row(int k, int radius) {
	shadow_row_t r = {0};
	if (k < TOUCH_ROWS) {
		uint32_t t = (uint32_t)(TOUCH_ROWS - k) * 256 / TOUCH_ROWS;
		r.touch = (uint32_t)TOUCH * ((t * t >> 8) * t >> 8) >> 8;
		r.touch_x = ease(radius / 2, radius + 16);
	}
	if (k < POOL_ROWS) {
		uint32_t t = (uint32_t)(POOL_ROWS - k) * 256 / POOL_ROWS;
		r.pool = (uint32_t)POOL * (t * t >> 8) >> 8;
		r.pool_x = ease(-(12 + k), 12 + k);
	}
	return r;
}

/* How dark that row is xe in from the cover's nearer side (negative beyond it), of 256. */
static uint32_t floor_shadow(const shadow_row_t *r, int xe) {
	uint32_t touch = r->touch ? r->touch * smooth256(xe, &r->touch_x) >> 8 : 0;
	uint32_t pool = r->pool ? r->pool * smooth256(xe, &r->pool_x) >> 8 : 0;
	return touch + pool - (touch * pool >> 8);
}

/* A channel of the cover at (l + fx / 256, rows r0 to r1 by fy / 256), its level x 8. */
static uint32_t cover_ch(const uint16_t *r0, const uint16_t *r1, int l, int l2, int fx, int fy, int shift, uint32_t mask) {
	uint32_t a = (r0[l] >> shift & mask) * (uint32_t)(256 - fx) + (r0[l2] >> shift & mask) * (uint32_t)fx;
	uint32_t b = (r1[l] >> shift & mask) * (uint32_t)(256 - fx) + (r1[l2] >> shift & mask) * (uint32_t)fx;
	return (a * (uint32_t)(256 - fy) + b * (uint32_t)fy) >> 13;
}

/* Rows k0..k1 of the floor's. by 2 for a draft: every other row and column, each copied to the next. */
static void refl_floor_rows(const backdrop_refl_t *j, int k0_out, int k1_out, int by) {
	enum { PAD = 36, HORIZON = 700, CONTACT = 24 };
	/* A blur this smooth bands in RGB565 without it: of 256, about 128 on average. */
	static const uint8_t bayer[4][4] = {{8, 136, 40, 168}, {200, 72, 232, 104}, {56, 184, 24, 152}, {248, 120, 216, 88}};
	const int size = j->size, radius = j->radius, w = j->w, rows = j->rows, peak = j->peak, power = j->power;
	const int hw = j->hw, hh = j->hh, qw = j->qw, qh = j->qh;
	const uint16_t *pl = j->pl, *fl = pl + (size_t)4 * (size_t)hh * (size_t)hw;
	int32_t *row = j->row, *far = j->far;
#define NE(c, k, x) pl[((size_t)(c) * (size_t)hh + (size_t)(k)) * (size_t)hw + (size_t)(x)]
#define FA(c, k, x) fl[((size_t)(c) * (size_t)qh + (size_t)(k)) * (size_t)qw + (size_t)(x)]
	for (int k = k0_out; k < k1_out; k += by) {
		uint32_t a = (uint32_t)peak * fade_pow((uint32_t)((rows - k) * 65536 / rows), power) >> 16;
		/* The cover's row here: the floor's rows are closer together further from the viewer, and the last is the
		 * cover's far edge. */
		int32_t t = (int32_t)((int64_t)size * 256 * (HORIZON + rows) * k / ((int64_t)rows * (HORIZON + k)));
		int32_t p = t / 2 - 64, q = t / 4 - 64; /* in each layer, x 256, pixel centres aligned */
		p = p < 0 ? 0 : p > (hh - 1) * 256 ? (hh - 1) * 256 : p;
		q = q < 0 ? 0 : q > (qh - 1) * 256 ? (qh - 1) * 256 : q;
		int k0 = p >> 8, k1 = k0 + 1 < hh ? k0 + 1 : k0, fk = p & 255;
		int q0 = q >> 8, q1 = q0 + 1 < qh ? q0 + 1 : q0, fq = q & 255;
		int m = k * 512 / rows; /* the far planes' share, of 256: all of it half way out */
		if (m > 256) m = 256;
		for (int c = 0; c < 4; c++) {
			const int32_t *fr = far + c * qw;
			for (int x = 0; x < qw; x++) far[c * qw + x] = FA(c, q0, x) * (256 - fq) + FA(c, q1, x) * fq;
			for (int x = 0; x < hw; x++) {
				/* The quarter-size column at x / 2 - 1/4: between two neighbours, 3/4 or 1/4 of the way. */
				int l = x & 1 ? x / 2 : x / 2 - 1, wr = x & 1 ? 1 : 3;
				int32_t fl_v = l < 0 ? fr[0] : l + 1 < qw ? (fr[l] * (4 - wr) + fr[l + 1] * wr) >> 2 : fr[qw - 1];
				int32_t ne = m < 256 ? NE(c, k0, x) * (256 - fk) + NE(c, k1, x) * fk : 0;
				row[c * hw + x] = (ne * (256 - m) + fl_v * m) >> 8;
			}
		}
		/* Wider as it nears the viewer: in proportion to the distance from the horizon. */
		int32_t step = (int32_t)((HORIZON << 16) / (HORIZON + k));
		int32_t lx = (((size / 2 + PAD) << 16) - 32768) + (1 - w) * (step / 2);
		const shadow_row_t shadow = shadow_row(k, radius);
		uint16_t *d = j->dst + (size_t)k * (size_t)w;
		for (int x = 0; x < w; x += by, lx += by * step) {
			int32_t s = (lx >> 9) - 64; /* in the half-size layer, x 256 */
			if (s < 0 || s > (hw - 1) * 256) continue;
			int l = s >> 8, r = l + 1 < hw ? l + 1 : l, f = s & 255;
			uint32_t v[4];
			for (int c = 0; c < 4; c++)
				v[c] = (uint32_t)((row[c * hw + l] * (256 - f) + row[c * hw + r] * f) >> 16);
			if (k < CONTACT) {
				int32_t sx = lx - (PAD << 16);
				int sl = sx >> 16, fx = (sx >> 8) & 255, w8 = (CONTACT - k) * 256 / CONTACT;
				uint32_t sh[4] = {0, 0, 0, 0};
				if (sl >= 0 && sl < size) {
					int kk = t >> 8, fy = t & 255, sr = kk < size ? kk : size - 1, sr2 = sr + 1 < size ? sr + 1 : sr;
					const uint16_t *r0 = j->cover + (size_t)(size - 1 - sr) * (size_t)size;
					const uint16_t *r1 = j->cover + (size_t)(size - 1 - sr2) * (size_t)size;
					int sl2 = sl + 1 < size ? sl + 1 : sl;
					uint32_t cov = 256;
					if (kk < radius && (sl < radius || sl >= size - radius))
						cov = (uint32_t)corner_cover(sl < radius ? sl : size - 1 - sl, kk, radius) * 16;
					sh[0] = cover_ch(r0, r1, sl, sl2, fx, fy, 11, 31) * cov >> 8;
					sh[1] = cover_ch(r0, r1, sl, sl2, fx, fy, 5, 63) * cov >> 8;
					sh[2] = cover_ch(r0, r1, sl, sl2, fx, fy, 0, 31) * cov >> 8;
					sh[3] = cov;
				}
				for (int c = 0; c < 4; c++) v[c] = (v[c] * (uint32_t)(256 - w8) + sh[c] * (uint32_t)w8) >> 8;
			}
			uint32_t shade = 0;
			if (k < POOL_ROWS) {
				const int x0 = (w - size) / 2;
				shade = floor_shadow(&shadow, x - x0 < x0 + size - 1 - x ? x - x0 : x0 + size - 1 - x);
			}
			d[x] = refl_over(d[x], v, a, bayer[k / by & 3][x / by & 3], shade);
			if (by > 1 && x + 1 < w) d[x + 1] = d[x];
		}
		if (by > 1 && k + 1 < k1_out) memcpy(d + w, d, (size_t)w * sizeof *d);
	}
#undef NE
#undef FA
}

enum { REFL_PH_FILL, REFL_PH_BLUR, REFL_PH_ROWS, REFL_PH_DONE };
enum { REFL_FILL_BAND = 128, REFL_PLAIN_BAND = 48, REFL_FLOOR_BAND = 24 };

bool backdrop_refl_begin(backdrop_refl_t *j, bool floor, const uint16_t *cover, int size, int radius, uint16_t *dst,
	int w, int h, int rows, int peak, int power) {
	memset(j, 0, sizeof *j);
	j->floor = floor;
	j->cover = cover;
	j->dst = dst;
	j->size = size;
	j->radius = radius;
	j->w = w;
	j->h = h;
	j->rows = floor ? (rows > h ? h : rows) : (rows > size ? size : rows);
	j->peak = peak;
	j->power = power;
	if (j->rows < 1) {
		j->phase = REFL_PH_DONE;
		return true;
	}
	if (floor) {
		enum { PAD = 36 };
		const int lw = size + 2 * PAD;
		j->hw = (lw + 1) / 2;
		j->hh = (size + 1) / 2;
		j->qw = (j->hw + 1) / 2;
		j->qh = (j->hh + 1) / 2;
		const size_t near_n = (size_t)4 * (size_t)j->hh * (size_t)j->hw;
		const size_t far_n = (size_t)4 * (size_t)j->qh * (size_t)j->qw;
		j->pl = calloc(near_n + far_n + (size_t)(j->hw > j->hh ? j->hw : j->hh), sizeof *j->pl);
		j->row = malloc((size_t)4 * (size_t)j->hw * sizeof *j->row);
		j->far = malloc((size_t)4 * (size_t)j->qw * sizeof *j->far);
		if (!j->pl || !j->row || !j->far) {
			backdrop_refl_end(j);
			return false;
		}
	} else {
		const int lw = size + 2 * BACKDROP_REFL_PAD;
		j->w = lw;
		j->hw = (lw + 1) / 2;
		j->hh = (j->rows + 1) / 2;
		j->pl = calloc((size_t)4 * (size_t)j->hh * (size_t)j->hw + (size_t)(j->hw > j->hh ? j->hw : j->hh), sizeof *j->pl);
		j->row = malloc((size_t)4 * (size_t)j->hw * sizeof *j->row);
		if (!j->pl || !j->row) {
			backdrop_refl_end(j);
			return false;
		}
	}
	j->phase = REFL_PH_FILL;
	j->part = 0;
	return true;
}

bool backdrop_refl_step(backdrop_refl_t *j) {
	if (j->phase == REFL_PH_DONE) return true;
	const int hw = j->hw, hh = j->hh;
	if (!j->floor) {
		uint16_t *line = j->pl + (size_t)4 * (size_t)hh * (size_t)hw;
#define PL(c, k, x) j->pl[((size_t)(c) * (size_t)hh + (size_t)(k)) * (size_t)hw + (size_t)(x)]
		switch (j->phase) {
		case REFL_PH_FILL: {
			int k0 = j->part, k1 = k0 + REFL_FILL_BAND;
			if (k1 > j->rows) k1 = j->rows;
			refl_fill_rows(j->cover, j->size, j->radius, BACKDROP_REFL_PAD, k0, k1, j->pl, hw, hh);
			j->part = k1;
			if (j->part >= j->rows) j->phase = REFL_PH_BLUR, j->part = 0;
			return false;
		}
		case REFL_PH_BLUR: {
			/* Split each plane's blur into horizontal (even part) and vertical (odd part) so no single slice
			 * exceeds ~2 ms on the R1. */
			int c = j->part >> 1, vert = j->part & 1;
			j->part++;
			if (!vert) {
				/* For the coverage plane (c == 3), every full row past the rounded corners is identical, so blur one
				 * horizontal template and copy it across the rest. */
				int same0 = c == 3 ? (j->radius + 1) / 2 : hh;
				int same1 = c == 3 ? j->rows / 2 : hh;
				if (same0 < same1) {
					for (int pass = 0; pass < 3; pass++) {
						for (int k = 0; k <= same0; k++) box_zero(&PL(c, k, 0), hw, 1, 3, line);
						for (int k = same1; k < hh; k++) box_zero(&PL(c, k, 0), hw, 1, 3, line);
					}
					const uint16_t *tmpl = &PL(c, same0, 0);
					for (int k = same0 + 1; k < same1; k++) memcpy(&PL(c, k, 0), tmpl, (size_t)hw * sizeof *tmpl);
				} else {
					for (int pass = 0; pass < 3; pass++)
						for (int k = 0; k < hh; k++) box_zero(&PL(c, k, 0), hw, 1, 3, line);
				}
			} else {
				for (int pass = 0; pass < 2; pass++) box_zero_vert(&PL(c, 0, 0), hw, hh, 1, line);
			}
			if (j->part >= 8) j->phase = REFL_PH_ROWS, j->part = 0;
			return false;
		}
		case REFL_PH_ROWS: {
			int k0 = j->part, k1 = k0 + REFL_PLAIN_BAND;
			if (k1 > j->rows) k1 = j->rows;
			refl_plain_rows(j->pl, hw, hh, j->dst, j->w, j->rows, j->peak, j->power, k0, k1, j->row, false);
			j->part = k1;
			if (j->part >= j->rows) j->phase = REFL_PH_DONE;
			return j->phase == REFL_PH_DONE;
		}
		}
#undef PL
	} else {
		enum { PAD = 36, NEAR_R = 2, FAR_R = 4 };
		const int qw = j->qw, qh = j->qh;
		const size_t near_n = (size_t)4 * (size_t)hh * (size_t)hw;
		const size_t far_n = (size_t)4 * (size_t)qh * (size_t)qw;
		uint16_t *fl = j->pl + near_n, *line = fl + far_n;
#define NE(c, k, x) j->pl[((size_t)(c) * (size_t)hh + (size_t)(k)) * (size_t)hw + (size_t)(x)]
#define FA(c, k, x) fl[((size_t)(c) * (size_t)qh + (size_t)(k)) * (size_t)qw + (size_t)(x)]
		switch (j->phase) {
		case REFL_PH_FILL: {
			int k0 = j->part, k1 = k0 + REFL_FILL_BAND;
			if (k1 > j->size) k1 = j->size;
			refl_fill_rows(j->cover, j->size, j->radius, PAD, k0, k1, j->pl, hw, hh);
			j->part = k1;
			if (j->part >= j->size) j->phase = REFL_PH_BLUR, j->part = 0;
			return false;
		}
		case REFL_PH_BLUR: {
			int c = j->part++;
			for (int k = 0; k < hh; k++)
				for (int x = 0; x < hw; x++) FA(c, k / 2, x / 2) += NE(c, k, x);
			for (size_t i = 0; i < (size_t)qh * (size_t)qw; i++) (&FA(c, 0, 0))[i] = (uint16_t)(((&FA(c, 0, 0))[i] + 2) >> 2);
			for (int pass = 0; pass < 2; pass++) {
				for (int k = 0; k < hh; k++) box_zero(&NE(c, k, 0), hw, 1, NEAR_R, line);
				box_foot_held_vert(&NE(c, 0, 0), hw, hh, NEAR_R, line);
				for (int k = 0; k < qh; k++) box_zero(&FA(c, k, 0), qw, 1, FAR_R, line);
				box_foot_held_vert(&FA(c, 0, 0), qw, qh, FAR_R, line);
			}
			if (j->part >= 4) j->phase = REFL_PH_ROWS, j->part = 0;
			return false;
		}
		case REFL_PH_ROWS: {
			int k0 = j->part, k1 = k0 + REFL_FLOOR_BAND;
			if (k1 > j->rows) k1 = j->rows;
			refl_floor_rows(j, k0, k1, 1);
			j->part = k1;
			if (j->part >= j->rows) j->phase = REFL_PH_DONE;
			return j->phase == REFL_PH_DONE;
		}
		}
#undef NE
#undef FA
	}
	return true;
}

bool backdrop_refl_keep(backdrop_refl_t *j, bool floor, const uint16_t *cover, int size, int radius, int w, int h) {
	if (!backdrop_refl_begin(j, floor, cover, size, radius, NULL, w, h, h, 0, 100)) return false;
	while (j->phase < REFL_PH_ROWS) backdrop_refl_step(j);
	return true;
}

void backdrop_refl_draft(backdrop_refl_t *j, uint16_t *dst, int rows, int peak, int power) {
	const int room = j->floor ? j->h : j->size < j->h ? j->size : j->h;
	if (!j->pl || rows < 1) return;
	j->dst = dst;
	j->rows = rows > room ? room : rows;
	j->peak = peak;
	j->power = power;
	if (j->floor) refl_floor_rows(j, 0, j->rows, 2);
	else refl_plain_rows(j->pl, j->hw, j->hh, dst, j->w, j->rows, peak, power, 0, j->rows, j->row, true);
}

void backdrop_refl_end(backdrop_refl_t *j) {
	free(j->pl);
	free(j->row);
	free(j->far);
	j->pl = NULL;
	j->row = j->far = NULL;
	j->phase = REFL_PH_DONE;
}

/* The layer is made at half size, each way: it is a blur, and a quarter of the pixels made it four times as quick
 * (173 ms on the R1 at full size). */
void backdrop_reflect(const uint16_t *cover, int size, int radius, uint16_t *dst, int h, int peak, int power) {
	backdrop_refl_t j;
	if (!backdrop_refl_begin(&j, false, cover, size, radius, dst, size + 2 * BACKDROP_REFL_PAD, h, h, peak, power)) return;
	while (!backdrop_refl_step(&j)) {
	}
	backdrop_refl_end(&j);
}

/* The near planes are the half-size layer lightly blurred, the far ones the same at quarter size, well blurred: the
 * same softness as half size at r 8, for a quarter of the pixels. Sharp where it touches: the first CONTACT rows take
 * the cover itself, giving way to the blur, as blur cut off by the cover's crisp foot looks as if it went behind it. */
void backdrop_reflect_floor(const uint16_t *cover, int size, int radius, uint16_t *dst, int w, int h, int rows, int peak,
	int power) {
	backdrop_refl_t j;
	if (!backdrop_refl_begin(&j, true, cover, size, radius, dst, w, h, rows, peak, power)) return;
	while (!backdrop_refl_step(&j)) {
	}
	backdrop_refl_end(&j);
}


/* ---- the lock's look ----------------------------------------------------- */

static backdrop_look_t look = BACKDROP_LOOK_NORMAL;

/* The look's rows into the planes, SW wide and oh high: each the colour at its centre's frame row. */
static void rows_planes(int oh) {
	static const int shifts[3] = {16, 8, 0}, maxv[3] = {31, 63, 31};
	int64_t span = look.y1 - look.y0 > 0 ? look.y1 - look.y0 : 1;
	for (int oy = 0; oy < oh; oy++) {
		int64_t y2 = (2 * oy + 1) * (int64_t)FH / oh - 1; /* the centre's frame row x 2 */
		int64_t d = y2 <= 2 * look.y0 ? 0 : y2 >= 2 * look.y1 ? 2 * span : y2 - 2 * look.y0; /* 0 .. 2 span */
		for (int k = 0; k < 3; k++) {
			int64_t a = look.top >> shifts[k] & 0xff, b = look.bottom >> shifts[k] & 0xff;
			int64_t v = ((a * (2 * span - d) + b * d) * maxv[k] * 64 + 255 * span) / (255 * 2 * span);
			for (int ox = 0; ox < SW; ox++) plane[k][oy * SW + ox] = (uint16_t)v;
		}
	}
}

/* The reflection: the cover's part of the small image is square, so the rows under it are its own, from the foot up. */
enum {
	MIRROR_ROW = SW,		 /* the first under the cover */
	MIRROR_SAT = 125,
	MIRROR_KEEP = 2540,		 /* of 4096: 62 percent of the cover's light, less where the ceiling is lower */
	MIRROR_UNDER = 77,		 /* percent of the ceiling it is brought to; over that only its brightest parts go */
	MIRROR_FADE = 1843,		 /* of 4096: how much darker the last row is */
	GREY_TINT = 3277, GREY_CHROMA_FULL = 200 /* a grey goes 80 percent of the way to the tint (of 4096); a colour of this chroma (of 1024), none */
};
_Static_assert(MIRROR_ROW * (FH / SH) == BACKDROP_MIRROR_Y, "the cover's foot is a row of the small image");

/* A box of three along a line, the ends repeated: f of 256 of the way to it. */
static void box3_line(uint16_t *p, int n, int stride, uint32_t f) {
	uint32_t prev = p[0], cur = p[0];
	for (int i = 0; i < n; i++) {
		uint32_t next = i + 1 < n ? p[(i + 1) * stride] : cur;
		p[i * stride] = (uint16_t)((cur * (256 - f) + (prev + cur + next + 1) / 3 * f + 128) >> 8);
		prev = cur, cur = next;
	}
}

/* c (x64) toward the tint t (x64, tl its luma) at c's own lightness, the more the greyer c is: a white cover's reflection,
 * darkened until the text reads on it, is else a grey page. Where the tint cannot be as light and keep its hue, c comes
 * down to the lightest it can be. */
static void tint_grey(uint32_t c[3], const uint32_t t[3], uint32_t tl) {
	static const uint32_t top[3] = {31 * 64, 63 * 64, 31 * 64};
	uint32_t r = c[0] * 1024 / top[0], g = c[1] * 1024 / top[1], b = c[2] * 1024 / top[2];
	uint32_t mx = r > g ? (r > b ? r : b) : (g > b ? g : b), mn = r < g ? (r < b ? r : b) : (g < b ? g : b);
	if (mx - mn >= GREY_CHROMA_FULL || !tl) return;
	uint32_t f = GREY_TINT * (GREY_CHROMA_FULL - (mx - mn)) / GREY_CHROMA_FULL;
	const uint32_t l = (c[0] * 154u + c[1] * 150u + c[2] * 58u) >> 8;
	uint32_t to = l;
	for (int k = 0; k < 3; k++)
		if (t[k] && tl * top[k] / t[k] < to) to = tl * top[k] / t[k];
	for (int k = 0; k < 3 && l; k++) c[k] = (c[k] * to / l * (4096 - f) + t[k] * to / tl * f) >> 12;
}

/* The darkening is one factor a cell, itself blurred: each cell held to the ceiling alone would leave a bright cover's
 * reflection one flat tone, with nothing of its shapes. */
static void mirror_small(const uint16_t *src, int size, backdrop_small_t *dst) {
	static uint16_t dark[SW * SH];
	fit_rows(plane, src, size, size, MIRROR_ROW, 0, MIRROR_ROW);
	for (int k = 0; k < 3; k++) {
		for (int y = MIRROR_ROW; y < SH; y++)
			memcpy(plane[k] + y * SW, plane[k] + (2 * MIRROR_ROW - 1 - y) * SW, SW * sizeof plane[k][0]);
		/* A box pass of three cells adds the same to the blur's square each time, so the passes (of 256, the last in part) go
		 * by the strength's square, and the blur's width by the strength: 3 at 40 (about 15 px: no lettering is left). */
		for (int left = look.blur * look.blur * 48 / 100; left > 0; left -= 256) {
			uint32_t f = left < 256 ? (uint32_t)left : 256;
			for (int y = 0; y < SH; y++) box3_line(plane[k] + y * SW, SW, 1, f);
			for (int x = 0; x < SW; x++) box3_line(plane[k] + x, SH, SW, f);
		}
	}
	saturate_planes(plane, SH, MIRROR_SAT);

	const uint32_t tint[3] = {(look.top >> 16 & 0xff) * 31 * 64 / 255, (look.top >> 8 & 0xff) * 63 * 64 / 255, (look.top & 0xff) * 31 * 64 / 255};
	const uint32_t tint_l = (tint[0] * 154u + tint[1] * 150u + tint[2] * 58u) >> 8;
	const uint32_t hi = lum_limit(ceiling), under = hi / 100 * MIRROR_UNDER;
	for (int i = 0; i < SW * SH; i++) {
		uint32_t c[3] = {plane[0][i], plane[1][i], plane[2][i]};
		tint_grey(c, tint, tint_l);
		for (int k = 0; k < 3; k++) plane[k][i] = (uint16_t)c[k];
		dark[i] = MIRROR_KEEP;
		if (lum_scaled(c, MIRROR_KEEP) > under) dark[i] = (uint16_t)lum_search(lum_scaled, c, under, MIRROR_KEEP / 2);
	}
	for (int pass = 0; pass < 2; pass++) {
		for (int y = 0; y < SH; y++) box_line(dark + y * SW, SW, 1);
		for (int x = 0; x < SW; x++) box_line(dark + x, SH, SW);
	}
	for (int y = MIRROR_ROW; y < SH; y++) {
		uint32_t t = (uint32_t)(y - MIRROR_ROW) * 1024 / (SH - 1 - MIRROR_ROW);
		uint32_t fade = 4096 - (MIRROR_FADE * ((t * t >> 10) * (3 * 1024 - 2 * t) >> 10) >> 10);
		for (int i = y * SW; i < (y + 1) * SW; i++) {
			uint32_t c[3], m = dark[i] * fade >> 12;
			for (int k = 0; k < 3; k++) c[k] = plane[k][i] * m >> 12;
			hold_lum(c, 0, hi);
			for (int k = 0; k < 3; k++) dst->c[k][i] = (uint16_t)c[k];
		}
	}
	/* Behind the cover: its foot's row again, which the first row under it is part of. */
	for (int k = 0; k < 3; k++)
		for (int y = 0; y < MIRROR_ROW; y++) memcpy(dst->c[k] + y * SW, dst->c[k] + MIRROR_ROW * SW, SW * sizeof dst->c[k][0]);
}

/* The small image of the look from a size x size cover (none needed with rows): its colours, keep_pct of them (in
 * 4096ths: 45 is the 1843 the lock always used), held under the ceiling. */
static void look_small(const uint16_t *src, int size, backdrop_small_t *dst) {
	uint32_t keep = 4096;
	if (look.mirror) {
		mirror_small(src, size, dst);
		return;
	}
	if (look.rows) {
		rows_planes(SH);
	} else {
		keep = (uint32_t)(look.keep_pct * 4096 + 50) / 100;
		make_planes(src, size, SH, look.kind, &look.tune);
	}
	const uint32_t hi = lum_limit(ceiling);
	for (int i = 0; i < SW * SH; i++) {
		uint32_t c[3];
		for (int k = 0; k < 3; k++) c[k] = keep == 4096 ? plane[k][i] : ((uint32_t)plane[k][i] * keep + 2048u) >> 12;
		hold_lum(c, 0, hi);
		for (int k = 0; k < 3; k++) dst->c[k][i] = (uint16_t)c[k];
	}
}

/* ---- the cover tint ------------------------------------------------------ */

/* An RGB565 level's WCAG luminance, from tables of each channel's levels in linear light. */
static double level_lum(const uint32_t c[3]) {
	static double t5[32], t6[64];
	static bool made;
	if (!made) {
		for (int v = 0; v < 64; v++) {
			if (v < 32) t5[v] = lin(v / 31.0);
			t6[v] = lin(v / 63.0);
		}
		made = true;
	}
	return 0.2126 * t5[c[0]] + 0.7152 * t6[c[1]] + 0.0722 * t5[c[2]];
}


static double lin(double c) {
	return c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4);
}

static double luminance(double r, double g, double b) { /* WCAG, channels 0..1 */
	return 0.2126 * lin(r) + 0.7152 * lin(g) + 0.0722 * lin(b);
}

static double hue_to(double p, double q, double t) {
	if (t < 0) t += 1;
	if (t > 1) t -= 1;
	if (t < 1.0 / 6) return p + (q - p) * 6 * t;
	if (t < 0.5) return q;
	if (t < 2.0 / 3) return p + (q - p) * (2.0 / 3 - t) * 6;
	return p;
}

static void hsl_to_rgb(double h, double s, double l, double rgb[3]) {
	if (s <= 0) {
		rgb[0] = rgb[1] = rgb[2] = l;
		return;
	}
	double q = l < 0.5 ? l * (1 + s) : l + s - l * s, p = 2 * l - q;
	rgb[0] = hue_to(p, q, h + 1.0 / 3);
	rgb[1] = hue_to(p, q, h);
	rgb[2] = hue_to(p, q, h - 1.0 / 3);
}

/* Pixels under this chroma (max - min, of 255) are grey and vote for no hue. A bucket must hold 1/32 of the
 * samples to count ("well populated"). The target has a margin over 4.5 for the rounding to 8-bit channels. */
enum { GREY_CHROMA = 32, BUCKETS = 12 };
#define TINT_CONTRAST 4.8

uint32_t backdrop_tint_over(const uint16_t *thumb160, double max_lum) {
	double bg = max_lum;
	/* Lighter text over a dark frame, darker over a light one: whichever end (white, black) reads better. One of them
	 * always reaches 4.5:1 (they cross at about 4.58:1). */
	bool lighten = 1.05 / (bg + 0.05) >= (bg + 0.05) / 0.05;

	/* Hue buckets of every other pixel each way, weighted by chroma: saturation x count. */
	uint32_t weight[BUCKETS] = {0}, count[BUCKETS] = {0}, sum[BUCKETS][3] = {{0}};
	uint32_t samples = 0;
	for (int y = 0; y < SRC; y += 2)
		for (int x = 0; x < SRC; x += 2) {
			uint16_t c = thumb160[y * SRC + x];
			int r = (c >> 11) << 3 | (c >> 13), g = (c >> 5 & 63) << 2 | (c >> 9 & 3), b = (c & 31) << 3 | (c >> 2 & 7);
			samples++;
			int hi = r > g ? (r > b ? r : b) : (g > b ? g : b), lo = r < g ? (r < b ? r : b) : (g < b ? g : b);
			int chroma = hi - lo;
			if (chroma < GREY_CHROMA) continue;
			int h; /* degrees, 0..359 (360 c added to keep the numerator positive) */
			if (hi == r) h = (60 * (g - b) + 360 * chroma) / chroma % 360;
			else if (hi == g) h = (60 * (b - r) + 120 * chroma) / chroma;
			else h = (60 * (r - g) + 240 * chroma) / chroma;
			int k = h / (360 / BUCKETS);
			weight[k] += (uint32_t)chroma;
			count[k]++;
			sum[k][0] += (uint32_t)r;
			sum[k][1] += (uint32_t)g;
			sum[k][2] += (uint32_t)b;
		}
	int best = -1;
	for (int k = 0; k < BUCKETS; k++)
		if (count[k] >= samples / 32 && count[k] > 0 && (best < 0 || weight[k] > weight[best])) best = k;
	if (best < 0) return lighten ? 0xFFFFFF : 0x000000; /* a grey cover */

	/* The bucket's mean colour to HSL, then lightened (or darkened) until it reads on the frame. White (l = 1) does
	 * under the lock's ceiling (backdrop_set_ceiling): 10:1 and more. */
	double r = sum[best][0] / (255.0 * count[best]), g = sum[best][1] / (255.0 * count[best]),
		   b = sum[best][2] / (255.0 * count[best]);
	double hi = fmax(r, fmax(g, b)), lo = fmin(r, fmin(g, b)), l = (hi + lo) / 2, h = 0, s = 0;
	if (hi > lo) {
		double d = hi - lo;
		s = l > 0.5 ? d / (2 - hi - lo) : d / (hi + lo);
		if (hi == r) h = (g - b) / d + (g < b ? 6 : 0);
		else if (hi == g) h = (b - r) / d + 2;
		else h = (r - g) / d + 4;
		h /= 6;
	}
	for (;; l += lighten ? 0.01 : -0.01) {
		bool end = lighten ? l >= 1 : l <= 0;
		if (end) l = lighten ? 1 : 0;
		double rgb[3];
		hsl_to_rgb(h, s, l, rgb);
		uint32_t c[3];
		for (int k = 0; k < 3; k++)
			c[k] = (uint32_t)lround(fmin(fmax(rgb[k], 0), 1) * 255);
		double fg = luminance(c[0] / 255.0, c[1] / 255.0, c[2] / 255.0);
		double ratio = lighten ? (fg + 0.05) / (bg + 0.05) : (bg + 0.05) / (fg + 0.05);
		if (ratio >= TINT_CONTRAST || end) return c[0] << 16 | c[1] << 8 | c[2];
	}
}

uint32_t backdrop_tint(const uint16_t *thumb160) {
	static backdrop_small_t small;
	look_small(thumb160, SRC, &small);
	/* The brightest of the frame: the clock reads over every part of it, with nothing laid under the text. Each
	 * channel at its level above, which the dither may show. */
	double bg = 0;
	for (int i = 0; i < SW * SH; i++) {
		const uint32_t c[3] = {(small.c[0][i] + 63u) / 64, (small.c[1][i] + 63u) / 64, (small.c[2][i] + 63u) / 64};
		double l = level_lum(c);
		if (l > bg) bg = l;
	}
	return backdrop_tint_over(thumb160, bg);
}

/* ---- the chunked build --------------------------------------------------- */

bool (*backdrop_copy_fn)(const char *key, int size, uint16_t *px) = thumbs_copy;

static struct {
	char key[64];		 /* the cover in buf, built or building ("" none) */
	uint16_t *buf;		 /* FW x FH; first holds the 160 px source, then the frame */
	backdrop_small_t small;
	bool have_src;		 /* small is made: the upscale runs */
	int warmth;		 /* the night tint the frame's rows take as they are upscaled (nighttint_warmth) */
	bool done;
	bool whole;		 /* buf holds a finished frame of key, done or being tinted again over itself */
	int32_t row;		 /* the next row to upscale */
	lv_timer_t *timer;
	void (*ready)(void); /* called once when done */
	bool logged;
} bd;

static void stop_timer(void) {
	if (bd.timer) lv_timer_delete(bd.timer);
	bd.timer = NULL;
}

bool backdrop_build_step(void) {
	if (!bd.buf || !bd.have_src || bd.done) {
		stop_timer();
		return false;
	}
	backdrop_upscale(&bd.small, bd.buf, bd.row, CHUNK_ROWS);
	int32_t rows = FH - bd.row < CHUNK_ROWS ? FH - bd.row : CHUNK_ROWS;
	nighttint_buf(bd.buf + (size_t)bd.row * FW, FW, FW, rows); /* the blur and its ceiling decided untinted */
	bd.row += CHUNK_ROWS;
	if (bd.row >= FH) {
		bd.done = bd.whole = true;
		stop_timer();
		void (*ready)(void) = bd.ready;
		bd.ready = NULL;
		if (ready) ready();
	}
	return true;
}

/* A chunk a frame: at 1 ms the timer woke the loop's poll for every one of them. */
#define BUILD_TICK_MS 16

static void build_tick(lv_timer_t *t) {
	(void)t;
	backdrop_build_step();
}

/* The source in: the small blurred image is made at once (a few ms on the R1). False: the thumbnail is queued. */
static bool source(void) {
	if (look.rows) {
		look_small(NULL, 0, &bd.small); /* no cover in it */
	} else {
		if (!backdrop_copy_fn || !backdrop_copy_fn(bd.key, SRC, bd.buf)) return false; /* backdrop_art_ready retries */
		look_small(bd.buf, SRC, &bd.small);
	}
	bd.have_src = true;
	bd.warmth = nighttint_warmth();
	bd.row = 0;
	return true;
}

/* Then the upscale goes in chunks. */
static void try_source(void) {
	if (!source()) return;
	if (!bd.timer) bd.timer = lv_timer_create(build_tick, BUILD_TICK_MS, NULL);
}

/* The buffer, for key's cover: another's pixels are void from here. False: no memory. */
static bool take(const char *cover_key) {
	if (!bd.buf) {
		bd.buf = malloc((size_t)FW * FH * sizeof *bd.buf);
		if (!bd.buf) {
			if (!bd.logged) fprintf(stderr, "backdrop: no memory\n");
			bd.logged = true;
			bd.key[0] = '\0';
			return false;
		}
		bd.key[0] = '\0';
	}
	if (strcmp(cover_key, bd.key) != 0) {
		stop_timer();
		snprintf(bd.key, sizeof bd.key, "%s", cover_key);
		bd.have_src = bd.done = bd.whole = false;
		bd.row = 0;
	}
	return true;
}

bool backdrop_draft(const char *cover_key, const uint16_t **px, bool *made) {
	*made = false;
	if (!cover_key || !*cover_key || strlen(cover_key) >= sizeof bd.key || !take(cover_key)) return false;
	if (!bd.whole) {
		stop_timer();
		bd.have_src = false;
		if (!source()) return false;
		uint32_t scale[3];
		nighttint_scales(scale);
		upscale_draft(bd.small.c, SH, bd.buf, FH, scale);
		bd.whole = *made = true;
	}
	*px = bd.buf;
	return true;
}

bool backdrop_get(const char *cover_key, const uint16_t **px, void (*ready)(void)) {
	if (!cover_key || !*cover_key || strlen(cover_key) >= sizeof bd.key) {
		backdrop_release();
		return false;
	}
	if (!take(cover_key)) return false;
	if (bd.have_src && bd.warmth != nighttint_warmth()) {
		/* Another night tint: upscaled again from the small blur, over the frame, which shows until ready says the
		 * new one is in (one in the making starts again). */
		bd.warmth = nighttint_warmth();
		bd.done = false;
		bd.row = 0;
		if (!bd.timer) bd.timer = lv_timer_create(build_tick, BUILD_TICK_MS, NULL);
	}
	if (bd.done || bd.whole) {
		*px = bd.buf;
		if (!bd.done) {
			bd.ready = ready;
			if (!bd.timer) bd.timer = lv_timer_create(build_tick, BUILD_TICK_MS, NULL); /* a draft: the whole frame over it */
		}
		return true;
	}
	bd.ready = ready;
	if (!bd.have_src) try_source();
	return false;
}

void backdrop_set_ceiling(double max_lum) {
	if (max_lum == ceiling) return;
	ceiling = max_lum;
	stop_timer(); /* the frame is void: the next backdrop_get builds it again */
	bd.have_src = bd.done = bd.whole = false;
	bd.row = 0;
}

bool backdrop_look_equal(const backdrop_look_t *a, const backdrop_look_t *b) {
	if (a->rows != b->rows || a->mirror != b->mirror) return false;
	if (a->mirror) return a->top == b->top && a->blur == b->blur;
	if (a->rows) return a->top == b->top && a->bottom == b->bottom && a->y0 == b->y0 && a->y1 == b->y1;
	const backdrop_tune_t *s = &a->tune, *t = &b->tune;
	return a->kind == b->kind && a->keep_pct == b->keep_pct && s->passes == t->passes && s->sat_pct == t->sat_pct &&
	       s->dark_pct == t->dark_pct && s->mesh_sat == t->mesh_sat && s->mesh_blend == t->mesh_blend &&
	       s->grey_floor == t->grey_floor;
}

void backdrop_set_look(const backdrop_look_t *l) {
	if (backdrop_look_equal(l, &look)) return;
	look = *l;
	stop_timer(); /* the frame is void, as for a new ceiling */
	bd.have_src = bd.done = bd.whole = false;
	bd.row = 0;
}

void backdrop_release(void) {
	stop_timer();
	free(bd.buf);
	bd.buf = NULL;
	bd.key[0] = '\0';
	bd.have_src = bd.done = bd.whole = false;
	bd.row = 0;
	bd.ready = NULL;
}

void backdrop_art_ready(void) {
	if (bd.buf && bd.key[0] && !bd.have_src) try_source();
}
