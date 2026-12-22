#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "lvgl.h"
#include "src/ui/backdrop.h"
#include "src/ui/minibar.h"
#include "src/ui/nighttint.h"
#include "src/core/prefs.h"
#include "src/ui/nowplaying.h"
#include "src/ui/nplogic.h"
#include "src/ui/pagebg.h"
#include "src/ui/palette.h"
#include "src/ui/statusbar.h"
#include "src/ui/style.h"
#include "src/ui/wallhdr.h"
#include "test.h"

#define SW 48
#define SH 80
#define FW 480
#define FH 800

static uint16_t rgb565(int r, int g, int b) {
	return (uint16_t)((r >> 3) << 11 | (g >> 2) << 5 | (b >> 3));
}

static void fill(uint16_t *px, int n, uint16_t c) {
	for (int i = 0; i < n; i++)
		px[i] = c;
}

static int ch_r(uint16_t c) {
	return c >> 11;
}
static int ch_g(uint16_t c) {
	return c >> 5 & 63;
}
static int ch_b(uint16_t c) {
	return c & 31;
}

/* A flat cover, x 0.45, in 1/64 levels. */
static void test_backdrop_blur_flat(void) {
	static uint16_t src[160 * 160];
	static backdrop_small_t dst;
	const uint16_t colours[] = {0xFFFF, rgb565(200, 120, 40), rgb565(10, 250, 90), 0x0000, rgb565(0, 0, 128)};
	for (size_t k = 0; k < sizeof colours / sizeof colours[0]; k++) {
		uint16_t c = colours[k];
		fill(src, 160 * 160, c);
		backdrop_blur_small(src, 160, 160, &dst);
		int er = (int)lround(ch_r(c) * 0.45 * 64), eg = (int)lround(ch_g(c) * 0.45 * 64), eb = (int)lround(ch_b(c) * 0.45 * 64);
		bool ok = true;
		for (int i = 0; i < SW * SH; i++)
			if (abs(dst.c[0][i] - er) > 1 || abs(dst.c[1][i] - eg) > 1 || abs(dst.c[2][i] - eb) > 1) ok = false;
		CHECK(ok);
	}
}

static void test_backdrop_blur_fit(void) {
	static uint16_t src[160 * 160];
	static backdrop_small_t dst;
	const uint16_t red = rgb565(255, 0, 0), blue = rgb565(0, 0, 255);
	for (int y = 0; y < 160; y++)
		for (int x = 0; x < 160; x++)
			src[y * 160 + x] = x < 80 ? red : blue;
	backdrop_blur_small(src, 160, 160, &dst);
	for (int y = 0; y < SH; y += 7) {
		int l = y * SW, r = y * SW + SW - 1, m = y * SW + SW / 2;
		CHECK(dst.c[0][l] > 10 * 64 && dst.c[2][l] < 2 * 64);
		CHECK(dst.c[2][r] > 10 * 64 && dst.c[0][r] < 2 * 64);
		CHECK(dst.c[0][m] > 2 * 64 && dst.c[2][m] > 2 * 64); /* the centre column a mix of both */
	}
}

/* Chunks make the same frame as one pass; a flat whole level stays flat, and a flat fraction of a level dithers
 * between the two levels around it, in the right proportion. */
static void test_backdrop_upscale_rows(void) {
	backdrop_small_t *small = malloc(sizeof *small);
	uint16_t *whole = malloc((size_t)FW * FH * sizeof *whole), *chunks = malloc((size_t)FW * FH * sizeof *chunks);
	srand(7);
	for (int i = 0; i < SW * SH; i++)
		for (int k = 0; k < 3; k++)
			small->c[k][i] = (uint16_t)(rand() % ((k == 1 ? 63 : 31) * 64 + 1));
	memset(whole, 0x55, (size_t)FW * FH * sizeof *whole);
	memset(chunks, 0xAA, (size_t)FW * FH * sizeof *chunks);
	backdrop_upscale(small, whole, 0, FH);
	for (int32_t r = 0; r < FH; r += 37)
		backdrop_upscale(small, chunks, r, r + 37 <= FH ? 37 : FH - r);
	CHECK(memcmp(whole, chunks, (size_t)FW * FH * sizeof *whole) == 0);
	const uint16_t c = rgb565(90, 60, 200);
	for (int i = 0; i < SW * SH; i++)
		small->c[0][i] = (uint16_t)(ch_r(c) * 64), small->c[1][i] = (uint16_t)(ch_g(c) * 64), small->c[2][i] = (uint16_t)(ch_b(c) * 64);
	backdrop_upscale(small, whole, 0, FH);
	bool flat = true;
	for (int i = 0; i < FW * FH; i++)
		if (whole[i] != c) flat = false;
	CHECK(flat);
	for (int i = 0; i < SW * SH; i++) /* red 10.25 levels: a quarter of the pixels at 11, the rest at 10 */
		small->c[0][i] = 10 * 64 + 16, small->c[1][i] = small->c[2][i] = 0;
	backdrop_upscale(small, whole, 0, FH);
	int up = 0, other = 0;
	for (int i = 0; i < FW * FH; i++) {
		up += whole[i] == 11 << 11;
		other += whole[i] != 11 << 11 && whole[i] != 10 << 11;
	}
	CHECK(other == 0 && up == FW * FH / 4);
	free(small);
	free(whole);
	free(chunks);
}

/* WCAG relative luminance and contrast, in doubles (the reference for the integer code). */
static double lin(double c) {
	return c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4);
}
static double lum(double r, double g, double b) {
	return 0.2126 * lin(r) + 0.7152 * lin(g) + 0.0722 * lin(b);
}
static double contrast(double a, double b) {
	return a > b ? (a + 0.05) / (b + 0.05) : (b + 0.05) / (a + 0.05);
}

static void test_backdrop_tint_contrast(void) {
	static uint16_t thumb[160 * 160];
	static backdrop_small_t small;
	for (int k = 0; k < 6; k++) {
		srand(11);
		for (int y = 0; y < 160; y++)
			for (int x = 0; x < 160; x++) {
				uint16_t c = 0;
				switch (k) {
				case 0: c = rgb565(0, 0, 128); break;                          /* navy */
				case 1: c = 0xFFFF; break;                                     /* white */
				case 2: c = 0x0000; break;                                     /* black */
				case 3: c = (uint16_t)(rand() & 0xFFFF); break;                /* noise */
				case 4: c = x < 80 ? rgb565(230, 200, 30) : rgb565(30, 160, 90); break; /* two hues */
				case 5: c = rgb565(x * 255 / 159, x * 255 / 159, x * 255 / 159); break; /* grey ramp */
				}
				thumb[y * 160 + x] = c;
			}
		backdrop_blur_small(thumb, 160, 160, &small);
		double bg = 0; /* the brightest of the frame (each channel's level above: the dither may show it) */
		for (int i = 0; i < SW * SH; i++) {
			double l = lum((small.c[0][i] + 63) / 64 / 31.0, (small.c[1][i] + 63) / 64 / 63.0, (small.c[2][i] + 63) / 64 / 31.0);
			if (l > bg) bg = l;
		}
		uint32_t t = backdrop_tint(thumb);
		double fg = lum((t >> 16 & 255) / 255.0, (t >> 8 & 255) / 255.0, (t & 255) / 255.0);
		CHECK(contrast(fg, bg) >= 4.5);
		if (k == 1 || k == 2 || k == 5) CHECK(t == 0xFFFFFF); /* grey covers: white */
		if (k == 0) CHECK((t & 255) > (t >> 16 & 255));       /* navy stays blue */
	}
}

/* The page's tint against a given frame: >= 4.5:1 against its brightest, dark frames and light ones (the album page
 * in light appearance) alike, and the hue kept where a lightness reaches it. */
static void test_backdrop_tint_over(void) {
	static uint16_t thumb[160 * 160];
	static const double frames[] = {0.0, 0.02, 0.1, 0.17, 0.18, 0.19, 0.4, 0.75, 1.0};
	for (int k = 0; k < 4; k++) {
		for (int y = 0; y < 160; y++)
			for (int x = 0; x < 160; x++) {
				uint16_t c = 0;
				switch (k) {
				case 0: c = rgb565(0, 0, 128); break;                                   /* navy */
				case 1: c = rgb565(230, 200, 30); break;                                /* yellow */
				case 2: c = x < 80 ? rgb565(230, 200, 30) : rgb565(30, 160, 90); break; /* two hues */
				case 3: c = rgb565(x * 255 / 159, x * 255 / 159, x * 255 / 159); break; /* grey ramp */
				}
				thumb[y * 160 + x] = c;
			}
		for (size_t f = 0; f < sizeof frames / sizeof frames[0]; f++) {
			uint32_t t = backdrop_tint_over(thumb, frames[f]);
			double fg = lum((t >> 16 & 255) / 255.0, (t >> 8 & 255) / 255.0, (t & 255) / 255.0);
			CHECK(contrast(fg, frames[f]) >= 4.5);
			if (frames[f] <= 0.1) CHECK(fg > frames[f]);  /* a dark frame: lighter text */
			if (frames[f] >= 0.4) CHECK(fg < frames[f]);  /* a light one: darker */
			if (k == 0 && frames[f] >= 0.4) CHECK((t & 255) > (t >> 16 & 255)); /* navy stays blue */
		}
	}
}

/* The source copy, stubbed: "a" red, "b" blue, each only once its flag says it is cached. */
static bool a_cached, b_cached;
static int copies;
static bool stub_copy(const char *key, int size, uint16_t *px) {
	CHECK(size == 160);
	copies++;
	if (strcmp(key, "a") == 0 && a_cached) {
		fill(px, 160 * 160, rgb565(255, 0, 0));
		return true;
	}
	if (strcmp(key, "b") == 0 && b_cached) {
		fill(px, 160 * 160, rgb565(0, 0, 255));
		return true;
	}
	return false;
}

static int readies;
static void on_ready(void) {
	readies++;
}

static bool any_red(const uint16_t *px) {
	for (int i = 0; i < FW * FH; i++)
		if (ch_r(px[i]) != 0) return true;
	return false;
}

static void build_all(void) {
	for (int n = 0; n < 1000 && backdrop_build_step(); n++) {
	}
}

/* Review Focus 3: a cover change (or a track without one) mid-build never shows the earlier cover's blur. */
static void test_backdrop_key_change(void) {
	if (!lv_is_initialized()) lv_init();
	bool (*saved)(const char *, int, uint16_t *) = backdrop_copy_fn;
	backdrop_copy_fn = stub_copy;
	a_cached = true;
	b_cached = false;
	readies = 0;
	const uint16_t *px = NULL;
	CHECK(!backdrop_get("a", &px, on_ready)); /* building */
	CHECK(backdrop_build_step());             /* part of "a" */
	CHECK(!backdrop_get("", &px, on_ready));  /* no cover: released */
	CHECK(!backdrop_build_step());            /* nothing left of "a" */
	CHECK(readies == 0);

	/* "b" not cached yet: nothing builds until the thumbs come in */
	CHECK(!backdrop_get("a", &px, on_ready));
	CHECK(backdrop_build_step());
	CHECK(!backdrop_get("b", &px, on_ready));
	CHECK(!backdrop_build_step());
	CHECK(!backdrop_get("b", &px, on_ready));
	b_cached = true;
	backdrop_art_ready();
	build_all();
	CHECK(readies == 1);
	px = NULL;
	CHECK(backdrop_get("b", &px, on_ready));
	CHECK(px && !any_red(px));
	CHECK(px && ch_b(px[0]) > 10);

	/* kept: the same key again does not copy or build again */
	int before = copies;
	CHECK(backdrop_get("b", &px, on_ready));
	CHECK(copies == before);
	CHECK(!backdrop_build_step());
	CHECK(readies == 1);

	/* a finished "b", then "a" all the way: only "a" */
	CHECK(!backdrop_get("a", &px, on_ready));
	build_all();
	CHECK(readies == 2);
	CHECK(backdrop_get("a", &px, on_ready));
	CHECK(px && any_red(px));
	backdrop_release();
	CHECK(!backdrop_build_step());
	backdrop_copy_fn = saved;
}

/* A warmth change over a finished frame: the old frame still shows (no plain backdrop) while the new tint is
 * upscaled over it from the small blur kept (no copy), and the frame that comes out is a fresh build's. */
static void test_backdrop_warmth_keeps_frame(void) {
	static uint16_t fresh[FW * FH];
	if (!lv_is_initialized()) lv_init();
	bool (*saved)(const char *, int, uint16_t *) = backdrop_copy_fn;
	backdrop_copy_fn = stub_copy;
	a_cached = true;
	nighttint_set(50);
	const uint16_t *px = NULL;
	backdrop_get("a", &px, on_ready);
	build_all();
	CHECK(backdrop_get("a", &px, on_ready));
	memcpy(fresh, px, sizeof fresh);
	backdrop_release();

	nighttint_set(0);
	backdrop_get("a", &px, on_ready);
	build_all();
	readies = 0;
	int before = copies;
	nighttint_set(50);
	px = NULL;
	CHECK(backdrop_get("a", &px, on_ready)); /* the old tint's frame, still shown */
	CHECK(px != NULL);
	CHECK(backdrop_build_step());            /* the new tint going over it */
	CHECK(backdrop_get("a", &px, on_ready)); /* asked again mid-way: still shown */
	build_all();
	CHECK(readies == 1);
	CHECK(copies == before);
	CHECK(backdrop_get("a", &px, on_ready));
	CHECK(px && memcmp(px, fresh, sizeof fresh) == 0);
	backdrop_release();
	nighttint_set(0);
	backdrop_copy_fn = saved;
}

static double lum565(uint16_t c) {
	static double r5[32], g6[64], b5[32];
	static bool ready;
	if (!ready) {
		for (int i = 0; i < 32; i++) {
			double l = lin(i / 31.0);
			r5[i] = 0.2126 * l;
			b5[i] = 0.0722 * l;
		}
		for (int i = 0; i < 64; i++) g6[i] = 0.7152 * lin(i / 63.0);
		ready = true;
	}
	return r5[ch_r(c)] + g6[ch_g(c)] + b5[ch_b(c)];
}

/* A text colour as LVGL shows it in RGB565: each channel cut to its level below. */
static double lum_rgb(uint32_t c) {
	return lum((double)((c >> 16 & 255) * 31 / 255) / 31, (double)((c >> 8 & 255) * 63 / 255) / 63, (double)((c & 255) * 31 / 255) / 31);
}

/* The bar's two lines stay readable over the strip of any cover, in the settings the bar uses. A flat cover gives
 * every colour a blurred one can have, each with its dither. */
static void strip_readable(appearance_t a, int keep, int min_luma) {
	static uint16_t src[64 * 64], dst[480 * 84];
	const palette_t *p = palette_get(a, ACCENT_DEFAULT);
	const uint16_t toward = lv_color_to_u16(lv_color_hex(p->bg));
	double worst_title = 99, worst_line = 99;
	for (int r = 0; r < 32; r += 10)
		for (int g = 0; g < 64; g += 21)
			for (int b = 0; b < 32; b += 10) {
				fill(src, 64 * 64, (uint16_t)(r << 11 | g << 5 | b));
				backdrop_strip(src, 64, dst, 84, keep, toward, min_luma);
				for (int i = 0; i < 480 * 4; i++) {
					double l = lum565(dst[i]), t = contrast(lum_rgb(p->text), l), s = contrast(lum_rgb(p->mini_line), l);
					if (t < worst_title) worst_title = t;
					if (s < worst_line) worst_line = s;
				}
			}
	CHECK(worst_title >= 4.5);
	CHECK(worst_line >= 4.5);
}

static void test_backdrop_strip_readable(void) {
	strip_readable(APPEARANCE_DARK, MINIBAR_KEEP_DARK, 0);
	strip_readable(APPEARANCE_LIGHT, MINIBAR_KEEP_LIGHT, MINIBAR_MIN_LUMA_LIGHT);
}

/* The lock's ceiling: every pixel of the built frame is under it (the dither a level at most past it), its tint clock
 * reads over the brightest of the frame, and a new ceiling voids a built frame until it is built again. */
static bool white_cached(const char *key, int size, uint16_t *px) {
	(void)key;
	for (int i = 0; i < size * size; i++)
		px[i] = (uint16_t)(i % size < size / 2 ? 0xFFFF : rgb565(255, 40, 40)); /* white beside a bright red */
	return true;
}

static void test_backdrop_ceiling(void) {
	if (!lv_is_initialized()) lv_init();
	const double ceil = 0.049;
	bool (*saved)(const char *, int, uint16_t *) = backdrop_copy_fn;
	backdrop_copy_fn = white_cached;
	backdrop_set_ceiling(ceil);
	const uint16_t *px = NULL;
	CHECK(!backdrop_get("w", &px, NULL));
	for (int n = 0; n < 1000 && backdrop_build_step(); n++) {
	}
	CHECK(backdrop_get("w", &px, NULL) && px);
	double hi = 0;
	for (int i = 0; px && i < FW * FH; i += 3) {
		double l = lum565(px[i]);
		if (l > hi) hi = l;
	}
	CHECK(hi > 0.02 && hi <= ceil + 0.01); /* held, and not just black */
	static uint16_t thumb[160 * 160];
	white_cached("w", 160, thumb);
	uint32_t t = backdrop_tint(thumb);
	CHECK(contrast(lum_rgb(t), hi) >= 4.5);
	backdrop_set_ceiling(0.03); /* voided: false until built again */
	CHECK(!backdrop_get("w", &px, NULL));
	backdrop_release();
	backdrop_set_ceiling(1);
	backdrop_copy_fn = saved;
}

/* ---- the other page styles and the reflection --------------------------------------------- */

/* A colour's hue in sixths of a turn x 256 (0..1535), and its saturation 0..255, from RGB565. */
static void hue_sat(uint16_t c, int *h, int *sat) {
	int r = ch_r(c) * 255 / 31, g = ch_g(c) * 255 / 63, b = ch_b(c) * 255 / 31;
	int mx = r > g ? (r > b ? r : b) : (g > b ? g : b), mn = r < g ? (r < b ? r : b) : (g < b ? g : b), d = mx - mn;
	*sat = mx ? d * 255 / mx : 0;
	if (!d) *h = 0;
	else if (mx == r) *h = ((g - b) * 256 / d + 1536) % 1536;
	else if (mx == g) *h = (b - r) * 256 / d + 512;
	else *h = (r - g) * 256 / d + 1024;
}

/* A page with nothing held (no bounds, all of the cover kept), so the colours show as the style makes them. */
static void open_page(const uint16_t *src, int size, uint16_t *dst, backdrop_kind_t kind) {
	backdrop_page_kind(src, size, dst, 800, 100, 0, 0, 1, kind, NULL);
}

/* The mean of a 20 x 20 patch at (x, y) of a 480-wide page. */
static uint16_t patch(const uint16_t *px, int x, int y) {
	int r = 0, g = 0, b = 0;
	for (int j = 0; j < 20; j++)
		for (int i = 0; i < 20; i++) {
			uint16_t c = px[(y + j) * 480 + x + i];
			r += ch_r(c), g += ch_g(c), b += ch_b(c);
		}
	return (uint16_t)((r + 200) / 400 << 11 | (g + 200) / 400 << 5 | (b + 200) / 400);
}

static int dist565(uint16_t a, uint16_t b) {
	return abs(ch_r(a) - ch_r(b)) * 2 + abs(ch_g(a) - ch_g(b)) + abs(ch_b(a) - ch_b(b)) * 2;
}

/* Four vivid blocks: the mesh lays different colours in different parts of the page (its corners and sides). */
static void test_backdrop_mesh_colours(void) {
	static uint16_t src[160 * 160], dst[480 * 800];
	const uint16_t q[4] = {rgb565(230, 30, 30), rgb565(30, 200, 60), rgb565(40, 60, 230), rgb565(240, 210, 30)};
	for (int y = 0; y < 160; y++)
		for (int x = 0; x < 160; x++) src[y * 160 + x] = q[(y >= 80) * 2 + (x >= 80)];
	open_page(src, 160, dst, BACKDROP_MESH);
	uint16_t tl = patch(dst, 20, 40), br = patch(dst, 440, 740), rs = patch(dst, 440, 240), ls = patch(dst, 20, 540);
	CHECK(dist565(tl, br) > 20 && dist565(tl, rs) > 20 && dist565(br, ls) > 20);
	int h, sat;
	hue_sat(tl, &h, &sat);
	CHECK(sat > 120); /* vivid, not a muddy mean */
}

/* A cover half grey and half orange: each on its own side of the mesh, as on the cover, the orange vivid and the grey
 * still a grey. */
static void test_backdrop_mesh_grey_beside_colour(void) {
	static uint16_t src[160 * 160], dst[480 * 800];
	for (int y = 0; y < 160; y++)
		for (int x = 0; x < 160; x++) src[y * 160 + x] = x < 80 ? rgb565(128, 128, 128) : rgb565(240, 120, 20);
	open_page(src, 160, dst, BACKDROP_MESH);
	int h, sat;
	hue_sat(patch(dst, 440, 740), &h, &sat);
	CHECK(sat > 120 && h <= 256); /* orange: hue within the first sixth */
	hue_sat(patch(dst, 20, 40), &h, &sat);
	CHECK(sat < 40);
}

/* A near black is a grey, whatever its saturation says (0, 4, 1 is "pure green"): black and white make no colour, in
 * the mesh at any Colour or in the duotone; and the duotone's bright end is the white, not the first colour found. */
static void test_backdrop_black_is_grey(void) {
	static uint16_t src[160 * 160], dst[480 * 800];
	for (int y = 0; y < 160; y++)
		for (int x = 0; x < 160; x++) src[y * 160 + x] = y < 100 ? rgb565(0, 4, 1) : rgb565(235, 235, 235);
	backdrop_tune_t t = BACKDROP_TUNE_NORMAL;
	t.mesh_sat = 240;
	for (int k = 0; k < 2; k++) {
		backdrop_page_kind(src, 160, dst, 800, 100, 0, 0, 1, k ? BACKDROP_DUOTONE : BACKDROP_MESH, &t);
		int most = 0;
		for (int y = 20; y < 780; y += 60)
			for (int x = 20; x < 460; x += 60) {
				uint16_t c = patch(dst, x, y);
				int r = ch_r(c) * 255 / 31, g = ch_g(c) * 255 / 63, b = ch_b(c) * 255 / 31; /* 0..255 */
				int mx = r > g ? (r > b ? r : b) : (g > b ? g : b), mn = r < g ? (r < b ? r : b) : (g < b ? g : b);
				if (mx - mn > most) most = mx - mn;
			}
		CHECK(most < 16);
	}
	CHECK(lum565(patch(dst, 230, 740)) > 0.5 && lum565(patch(dst, 230, 40)) < 0.05); /* the duotone: white below */
}

/* A cover and its thumb make the same page: the lock (from the thumb) and Now Playing (from the cover) agree. */
static void test_backdrop_thumb_agrees(void) {
	static uint16_t big[400 * 400], small[160 * 160], a[480 * 800], b[480 * 800];
	const uint16_t q[5] = {rgb565(200, 40, 50), rgb565(30, 60, 150), rgb565(230, 200, 60), rgb565(20, 20, 24), rgb565(240, 240, 235)};
	for (int y = 0; y < 400; y++)
		for (int x = 0; x < 400; x++) {
			int d = (x - 250) * (x - 250) + (y - 150) * (y - 150);
			big[y * 400 + x] = d < 70 * 70 ? q[2] : y > 300 ? q[3] : x + y < 260 ? q[0] : x > 300 ? q[4] : q[1];
		}
	for (int y = 0; y < 160; y++)
		for (int x = 0; x < 160; x++) small[y * 160 + x] = big[(y * 5 / 2 + 1) * 400 + x * 5 / 2 + 1];
	for (int k = 0; k < 2; k++) {
		open_page(big, 400, a, k ? BACKDROP_DUOTONE : BACKDROP_MESH);
		open_page(small, 160, b, k ? BACKDROP_DUOTONE : BACKDROP_MESH);
		int most = 0;
		for (int y = 20; y < 780; y += 60)
			for (int x = 20; x < 460; x += 60) {
				int d = dist565(patch(a, x, y), patch(b, x, y));
				if (d > most) most = d;
			}
		CHECK(most < 24);
	}
}

/* A flat cover: a flat mesh and a flat duotone (one colour has nothing to lay out). */
static void test_backdrop_styles_flat(void) {
	static uint16_t src[160 * 160], dst[480 * 800];
	fill(src, 160 * 160, rgb565(60, 120, 200));
	for (int k = 0; k < 2; k++) {
		open_page(src, 160, dst, k ? BACKDROP_DUOTONE : BACKDROP_MESH);
		uint16_t a = patch(dst, 0, 0), b = patch(dst, 460, 780), c = patch(dst, 230, 390);
		CHECK(dist565(a, b) <= 2 && dist565(a, c) <= 2);
	}
}

/* The largest step between neighbouring patches across the page's middle: how hard an edge still is. */
static int sharpest(const uint16_t *px) {
	int most = 0;
	for (int x = 0; x + 40 < 480; x += 20) {
		int d = dist565(patch(px, x, 390), patch(px, x + 20, 390));
		if (d > most) most = d;
	}
	return most;
}

/* A cover's mean saturation over the page. */
static int mean_sat(const uint16_t *px) {
	int sum = 0, n = 0;
	for (int y = 20; y < 780; y += 60)
		for (int x = 20; x < 460; x += 60) {
			int h, sat;
			hue_sat(patch(px, x, y), &h, &sat);
			sum += sat, n++;
		}
	return sum / n;
}

/* Each setting does what it says, in order; NULL is the normal one. */
static void test_backdrop_tune(void) {
	static uint16_t src[160 * 160], a[480 * 800], b[480 * 800];
	const backdrop_tune_t normal = BACKDROP_TUNE_NORMAL;
	for (int y = 0; y < 160; y++)
		for (int x = 0; x < 160; x++) src[y * 160 + x] = x < 80 ? rgb565(200, 80, 60) : rgb565(50, 110, 170);
	backdrop_tune_t t = normal;
	/* Softness: an edge softer with more passes. */
	t.passes = 1;
	backdrop_page_kind(src, 160, a, 800, 100, 0, 0, 1, BACKDROP_BLUR, &t);
	t.passes = 12;
	backdrop_page_kind(src, 160, b, 800, 100, 0, 0, 1, BACKDROP_BLUR, &t);
	CHECK(sharpest(a) > sharpest(b));
	/* Colour: more saturated as it rises. */
	t = normal, t.sat_pct = 60;
	backdrop_page_kind(src, 160, a, 800, 100, 0, 0, 1, BACKDROP_BLUR, &t);
	t.sat_pct = 150;
	backdrop_page_kind(src, 160, b, 800, 100, 0, 0, 1, BACKDROP_BLUR, &t);
	CHECK(mean_sat(a) + 20 < mean_sat(b));
	/* Contrast: a smaller dark end leaves the darkest part darker. */
	for (int y = 0; y < 160; y++)
		for (int x = 0; x < 160; x++) src[y * 160 + x] = x < 80 ? rgb565(120, 110, 100) : rgb565(240, 120, 30);
	t = normal, t.dark_pct = 60;
	backdrop_page_kind(src, 160, a, 800, 100, 0, 0, 1, BACKDROP_DUOTONE, &t);
	t.dark_pct = 15;
	backdrop_page_kind(src, 160, b, 800, 100, 0, 0, 1, BACKDROP_DUOTONE, &t);
	CHECK(ch_g(patch(b, 0, 390)) + 4 < ch_g(patch(a, 0, 390)));
	/* The mesh's Colour and Blend: stronger, and its corners closer together when it blends wider. */
	const uint16_t q[4] = {rgb565(170, 70, 70), rgb565(70, 150, 90), rgb565(80, 90, 170), rgb565(170, 150, 70)};
	for (int y = 0; y < 160; y++)
		for (int x = 0; x < 160; x++) src[y * 160 + x] = q[(y >= 80) * 2 + (x >= 80)];
	t = normal, t.mesh_sat = 100;
	backdrop_page_kind(src, 160, a, 800, 100, 0, 0, 1, BACKDROP_MESH, &t);
	t.mesh_sat = 240;
	backdrop_page_kind(src, 160, b, 800, 100, 0, 0, 1, BACKDROP_MESH, &t);
	CHECK(mean_sat(a) + 20 < mean_sat(b));
	t = normal, t.mesh_blend = 0; /* tight */
	backdrop_page_kind(src, 160, a, 800, 100, 0, 0, 1, BACKDROP_MESH, &t);
	t.mesh_blend = 100; /* wide */
	backdrop_page_kind(src, 160, b, 800, 100, 0, 0, 1, BACKDROP_MESH, &t);
	CHECK(dist565(patch(a, 20, 40), patch(a, 440, 740)) > dist565(patch(b, 20, 40), patch(b, 440, 740)));
	/* NULL is the normal one. */
	backdrop_page_kind(src, 160, a, 800, 45, 0, 0, 1, BACKDROP_BLUR, NULL);
	backdrop_page_kind(src, 160, b, 800, 45, 0, 0, 1, BACKDROP_BLUR, &normal);
	CHECK(memcmp(a, b, sizeof a) == 0);
}

/* Black to blue, left to right: the duotone keeps the cover's light in order, darkest at the left and blue at the
 * right. */
static void test_backdrop_duotone_ramp(void) {
	static uint16_t src[160 * 160], dst[480 * 800];
	for (int y = 0; y < 160; y++)
		for (int x = 0; x < 160; x++) src[y * 160 + x] = rgb565(x * 40 / 159, x * 80 / 159, x * 255 / 159);
	open_page(src, 160, dst, BACKDROP_DUOTONE);
	double prev = -1;
	bool steady = true;
	for (int x = 0; x < 460; x += 20) {
		double l = lum565(patch(dst, x, 390));
		if (l < prev - 0.002) steady = false;
		prev = l;
	}
	CHECK(steady);
	uint16_t left = patch(dst, 0, 390), right = patch(dst, 460, 390);
	CHECK(lum565(left) < lum565(right) && ch_b(right) > ch_r(right));
}

/* The reflection of a white cover over black: brightest in its middle just under the fade-in, soft at the sides and
 * the corners (the cover's rounded ones), and gone by its last row. */
static void test_backdrop_reflection(void) {
	enum { SIZE = 400, LW = SIZE + 2 * BACKDROP_REFL_PAD, LH = 332 };
	static uint16_t cover[SIZE * SIZE], layer[LW * LH];
	fill(cover, SIZE * SIZE, 0xFFFF);
	fill(layer, LW * LH, 0x0000);
	backdrop_reflect(cover, SIZE, 14, layer, LH, 102, 125); /* 40 %, the 1.25 fade */
	const int mid = LW / 2, row = 20;
	CHECK(ch_g(layer[row * LW + mid]) > 10);                                 /* there, at its strongest */
	CHECK(ch_g(layer[row * LW]) == 0 && ch_g(layer[row * LW + LW - 1]) == 0); /* soft sides: nothing at the very edge */
	CHECK(ch_g(layer[row * LW + BACKDROP_REFL_PAD]) < ch_g(layer[row * LW + mid])); /* the cover's edge: half-way */
	CHECK(ch_g(layer[2 * LW + BACKDROP_REFL_PAD + 2]) < ch_g(layer[2 * LW + mid])); /* a rounded corner */
	CHECK(ch_g(layer[0 * LW + mid]) < ch_g(layer[row * LW + mid]));                 /* fading in */
	CHECK(layer[(LH - 1) * LW + mid] == 0x0000);                                     /* gone */
	bool falls = true;
	for (int y = row; y + 10 < LH; y += 10)
		if (ch_g(layer[(y + 10) * LW + mid]) > ch_g(layer[y * LW + mid])) falls = false;
	CHECK(falls);
	/* Weaker, and a fade of a higher power, give less: halfway down, the 1.25 at 40 % over the square at 31 %. */
	static uint16_t square[LW * LH];
	fill(square, LW * LH, 0x0000);
	backdrop_reflect(cover, SIZE, 14, square, LH, 80, 200);
	CHECK(ch_g(square[(LH / 2) * LW + mid]) < ch_g(layer[(LH / 2) * LW + mid]));
	CHECK(ch_g(square[row * LW + mid]) < ch_g(layer[row * LW + mid]));
}

/* The most the means of 8 x 8 patches of the two w x h images differ by, in green levels: a draft's coarser pixels and
 * dither even out over a patch. */
static double patch_diff(const uint16_t *a, const uint16_t *b, int w, int h) {
	double most = 0;
	for (int y = 0; y + 8 <= h; y += 8)
		for (int x = 0; x + 8 <= w; x += 8) {
			int d = 0;
			for (int i = 0; i < 64; i++) {
				int at = (y + i / 8) * w + x + i % 8;
				d += ch_g(a[at]) - ch_g(b[at]);
			}
			if (abs(d) / 64.0 > most) most = abs(d) / 64.0;
		}
	return most;
}

/* A draft is the full paint, only coarser: the page of each kind, and the reflection of each sort laid again from its kept
 * layers at another length, strength and fade. */
static void test_backdrop_drafts(void) {
	enum { W = 480, LW = 400 + 2 * BACKDROP_REFL_PAD, LH = 332 };
	static uint16_t thumb[160 * 160], full[FW * FH], draft[FW * FH], cover[400 * 400];
	for (int i = 0; i < 160 * 160; i++) thumb[i] = rgb565(i % 160, 255 - i / 160, 128);
	for (int i = 0; i < 400 * 400; i++) cover[i] = rgb565(i % 400 / 2, 255 - i / 400 / 2, 128);
	static const uint32_t as_it_is[3] = {4096, 4096, 4096};
	for (int k = BACKDROP_BLUR; k <= BACKDROP_MESH; k++) {
		backdrop_page_kind(thumb, 160, full, FH, 60, 0, 0, 0.5, (backdrop_kind_t)k, NULL);
		backdrop_page_draft(thumb, 160, draft, FH, 60, 0, 0, 0.5, (backdrop_kind_t)k, NULL, as_it_is);
		CHECK(patch_diff(full, draft, FW, FH) < 1);
	}
	for (int floor = 0; floor < 2; floor++) {
		const int w = floor ? W : LW, h = floor ? 336 : LH;
		backdrop_refl_t j;
		CHECK(backdrop_refl_keep(&j, floor, cover, 400, 14, w, h));
		for (int rows = 160; rows <= h; rows += h - 160) {
			fill(full, w * h, 0x2104);
			fill(draft, w * h, 0x2104);
			if (floor) backdrop_reflect_floor(cover, 400, 14, full, w, h, rows, 128, 160);
			else backdrop_reflect(cover, 400, 14, full, rows, 128, 160);
			backdrop_refl_draft(&j, draft, rows, 128, 160);
			CHECK(patch_diff(full, draft, w, h) < 1.5);
		}
		backdrop_refl_end(&j);
	}
}

/* The fade between its four plain powers: a higher one never gives more, and each step of 5 changes something. */
static void test_backdrop_fade_steps(void) {
	enum { LW = 400 + 2 * BACKDROP_REFL_PAD, LH = 332 };
	static uint16_t cover[400 * 400], layer[LW * LH];
	fill(cover, 400 * 400, 0xFFFF);
	long last = 0;
	for (int p = 100; p <= 200; p += 5) {
		fill(layer, LW * LH, 0x0000);
		backdrop_reflect(cover, 400, 14, layer, LH, 256, p);
		long sum = 0;
		for (int i = 0; i < LW * LH; i++) sum += ch_g(layer[i]);
		if (p > 100) CHECK(sum < last);
		last = sum;
	}
}

/* How many columns of the row are lit (any green over black). */
static int lit_columns(const uint16_t *row, int w) {
	int n = 0;
	for (int x = 0; x < w; x++) n += ch_g(row[x]) > 0;
	return n;
}

/* The reflection on the floor, of a white cover over black: there from the cover's foot, widening toward the viewer
 * past the cover's own width, soft at its sides further out, gone by its last row and nothing past it. */
static void test_backdrop_floor(void) {
	enum { SIZE = 400, W = 480, H = 336 };
	static uint16_t cover[SIZE * SIZE], layer[W * H];
	fill(cover, SIZE * SIZE, 0xFFFF);
	fill(layer, W * H, 0x0000);
	backdrop_reflect_floor(cover, SIZE, 14, layer, W, H, H, 102, 125); /* 40 %, the 1.25 fade */
	const int mid = W / 2, row = 64; /* past the shadow */
	CHECK(ch_g(layer[row * W + mid]) > 5);
	CHECK(ch_g(layer[0 * W + mid]) > 5); /* no fade-in: there on the first row, under the shadow */
	CHECK(layer[(H - 1) * W + mid] == 0x0000);                         /* gone */
	/* Wider further out: past the cover's 400 by a third of the way, and across the page later on. */
	CHECK(lit_columns(&layer[32 * W], W) < lit_columns(&layer[(H / 3) * W], W));
	CHECK(lit_columns(&layer[(H / 3) * W], W) > SIZE);
	/* Soft sides: from the middle out to nothing, in steps, not a cliff (a hard edge drops the lot in one column). */
	int worst = 0, y = H / 8;
	for (int x = mid; x + 1 < W; x++) {
		int drop = ch_g(layer[y * W + x]) - ch_g(layer[y * W + x + 1]);
		if (drop > worst) worst = drop;
	}
	CHECK(worst <= 3);
	bool falls = true;
	for (int r = row; r + 16 < H; r += 16)
		if (ch_g(layer[(r + 16) * W + mid]) > ch_g(layer[r * W + mid]) + 1) falls = false; /* (the dither: a level) */
	CHECK(falls);
	/* Length: the whole cover in fewer rows, and the rows past them left alone. */
	static uint16_t shorter[W * H];
	fill(shorter, W * H, 0x1234);
	backdrop_reflect_floor(cover, SIZE, 14, shorter, W, H, 200, 102, 125);
	CHECK(shorter[150 * W + mid] != 0x1234);
	for (int x = 0; x < W; x++) CHECK(shorter[220 * W + x] == 0x1234);
	/* Asked for more rows than there are: no further than the strip (the sanitizer watches). */
	backdrop_reflect_floor(cover, SIZE, 14, shorter, W, 100, 400, 102, 125);
}

/* Where it touches, it is the cover itself: a hard step across the cover is hard on the first rows and blurred further
 * out, and the cover's rounded corner is mirrored. */
static void test_backdrop_floor_contact(void) {
	enum { SIZE = 400, W = 480, H = 336, X0 = (W - SIZE) / 2 };
	static uint16_t cover[SIZE * SIZE], layer[W * H];
	for (int y = 0; y < SIZE; y++)
		for (int x = 0; x < SIZE; x++) cover[y * SIZE + x] = x < SIZE / 2 ? 0x0000 : 0xFFFF;
	fill(layer, W * H, 0x0000);
	backdrop_reflect_floor(cover, SIZE, 14, layer, W, H, H, 256, 100);
	int step1 = ch_g(layer[1 * W + W / 2 + 2]) - ch_g(layer[1 * W + W / 2 - 3]);
	int step_far = ch_g(layer[100 * W + W / 2 + 2]) - ch_g(layer[100 * W + W / 2 - 3]);
	CHECK(step1 > 3 * step_far && step1 > 10);
	CHECK(ch_g(layer[1 * W + X0 + SIZE - 2]) < ch_g(layer[1 * W + X0 + SIZE - 40])); /* the corner, on the white side */
}

/* The cover's shadow: over a flat floor, with a cover of the floor's own colour so no reflection shows, darkest at its
 * foot, easing back with no step to the floor's own light; none at the page's edge, none past its reach. */
static void test_backdrop_floor_shadow(void) {
	enum { SIZE = 400, W = 480, H = 336, MID = W / 2 };
	const uint16_t grey = 0x8410; /* 16, 32, 16 */
	static uint16_t cover[SIZE * SIZE], layer[W * H];
	fill(cover, SIZE * SIZE, grey);
	fill(layer, W * H, grey);
	backdrop_reflect_floor(cover, SIZE, 14, layer, W, H, H, 0, 100); /* no reflection at all */
	/* the mean of a row's columns round the middle, in green's 1/16 levels: the dither averages out */
	int prev = -1, steepest = 0;
	for (int y = 8; y < 80; y += 4) {
		int sum = 0;
		for (int x = MID - 32; x < MID + 32; x++)
			for (int r = 0; r < 4; r++) sum += ch_g(layer[(y + r) * W + x]);
		sum /= 16;
		CHECK(sum >= prev - 1); /* never darker further out (but for what is left of the dither) */
		if (prev >= 0 && sum - prev > steepest) steepest = sum - prev;
		prev = sum;
	}
	CHECK(steepest <= 16); /* a 4-row step of no more than a level */
	CHECK(ch_g(layer[0 * W + MID]) < 32 - 6);       /* darkest at the foot */
	CHECK(ch_g(layer[70 * W + MID]) >= 31);         /* past its reach */
	CHECK(ch_g(layer[0 * W + 2]) >= 31);            /* the page's edge beside the foot */
	CHECK(ch_g(layer[0 * W + (W - SIZE) / 2]) >= ch_g(layer[0 * W + MID])); /* the rounded corner does not touch */
}

/* The far rows are closer together: the half of the cover at its foot takes up less than half of the floor's rows,
 * and the foot comes first (mirrored). */
static void test_backdrop_floor_rows(void) {
	enum { SIZE = 400, W = 480, H = 336 };
	static uint16_t cover[SIZE * SIZE], layer[W * H];
	for (int y = 0; y < SIZE; y++)
		for (int x = 0; x < SIZE; x++) cover[y * SIZE + x] = y >= SIZE / 2 ? 0x001F : 0xF800; /* blue foot, red top */
	fill(layer, W * H, 0x0000);
	backdrop_reflect_floor(cover, SIZE, 14, layer, W, H, H, 128, 100);
	const int mid = W / 2;
	CHECK(ch_b(layer[32 * W + mid]) > ch_r(layer[32 * W + mid])); /* the foot first */
	int change = -1;
	for (int y = 32; y < H && change < 0; y++)
		if (ch_r(layer[y * W + mid]) > ch_b(layer[y * W + mid])) change = y;
	CHECK(change > 32 && change < H / 2);
}

/* Now Playing's blurred page keeps text and text_dim readable: flat covers, and two-colour covers, whose blends between
 * the colours the bounds alone do not see. */
static void page_readable(appearance_t a) {
	static uint16_t src[64 * 64], dst[480 * 800];
	const palette_t *p = palette_get(a, ACCENT_DEFAULT);
	const uint16_t toward = lv_color_to_u16(lv_color_hex(p->bg));
	const int keep = a == APPEARANCE_LIGHT ? NP_BLUR_KEEP_LIGHT : NP_BLUR_KEEP_DARK;
	double lo, hi, worst = 99;
	np_page_lum(a, &lo, &hi);
	srand(5);
	for (int n = 0; n < 32; n++) {
		uint16_t c1, c2;
		if (n < 16) c1 = c2 = (uint16_t)(((n >> 3) & 1) * 31 << 11 | ((n >> 1) & 3) * 21 << 5 | (n & 1) * 31); /* flat corners */
		else c1 = (uint16_t)rand(), c2 = (uint16_t)rand();
		for (int i = 0; i < 64 * 64; i++) src[i] = i % 64 < 32 ? c1 : c2;
		backdrop_page(src, 64, dst, 800, keep, toward, lo, hi);
		for (int i = 0; i < 480 * 800; i += 97) {
			double l = lum565(dst[i]);
			double t = contrast(lum_rgb(p->text), l), d = contrast(lum_rgb(p->text_dim), l);
			if (t < worst) worst = t;
			if (d < worst) worst = d;
		}
	}
	CHECK(worst >= 4.5);
}

static double lum565(uint16_t c);

/* Text stays readable at every Brightness and with the strongest of each background's settings. */
static void test_page_readable_every_setting(void) {
	static uint16_t src[64 * 64], dst[480 * 800];
	const backdrop_tune_t normal = BACKDROP_TUNE_NORMAL;
	backdrop_tune_t tunes[3] = {normal, normal, normal};
	tunes[0].sat_pct = 150, tunes[0].passes = 1;
	tunes[1].dark_pct = 60;
	tunes[2].mesh_sat = 240, tunes[2].mesh_blend = 4;
	const backdrop_kind_t kinds[3] = {BACKDROP_BLUR, BACKDROP_DUOTONE, BACKDROP_MESH};
	/* album pages (text_dim, np_page_lum), then Now Playing (np_dim, np_player_lum, its grey floor and keep) */
	for (int run = 0; run < 4; run++) {
		appearance_t a = run & 1 ? APPEARANCE_LIGHT : APPEARANCE_DARK;
		bool player = run >= 2;
		const palette_t *p = palette_get(a, ACCENT_DEFAULT);
		const uint16_t toward = lv_color_to_u16(lv_color_hex(p->bg));
		const uint32_t dim = player ? p->np_dim : p->text_dim;
		double lo, hi, worst = 99;
		if (player) np_player_lum(a, &lo, &hi);
		else np_page_lum(a, &lo, &hi);
		for (int k = 0; k < 3; k++) tunes[k].grey_floor = player ? (int)(np_player_grey_lum(a) * 10000) : 0;
		srand(7);
		for (int n = 0; n < 4; n++) {
			uint16_t c1 = (uint16_t)rand(), c2 = (uint16_t)rand();
			if (n == 0) c1 = c2 = 0xFFFF;
			if (n == 1) c1 = c2 = 0;
			for (int i = 0; i < 64 * 64; i++) src[i] = i % 64 < 32 ? c1 : c2;
			for (int k = 0; k < 3; k++)
				for (int bright = 0; bright < 4; bright += 3) {
					int keep = player ? np_player_keep(bright, a) : np_blur_keep(bright, a);
					backdrop_page_kind(src, 64, dst, 800, keep, toward, lo, hi, kinds[k], &tunes[k]);
					for (int i = 0; i < 480 * 800; i += 97) {
						double l = lum565(dst[i]);
						double t = contrast(lum_rgb(p->text), l), d = contrast(lum_rgb(dim), l);
						if (t < worst) worst = t;
						if (d < worst) worst = d;
					}
				}
		}
		CHECK(worst >= 4.5);
	}
}

/* A cover brightening steadily left to right gives a page that brightens steadily too, through the cap that keeps the
 * text readable: no column (a small image pixel's span, its dither averaged) darker than the one before it, and no
 * step between them of more than a level. The cap once darkened in whole sixteenths of whole levels, which drew rings
 * around every bright area. */
static void page_smooth(appearance_t a, uint16_t from, uint16_t to) {
	static uint16_t src[160 * 160], dst[480 * 800];
	const palette_t *p = palette_get(a, ACCENT_DEFAULT);
	double lo, hi;
	np_page_lum(a, &lo, &hi);
	for (int y = 0; y < 160; y++)
		for (int x = 0; x < 160; x++) {
			int r0 = ch_r(from), g0 = ch_g(from), b0 = ch_b(from);
			int r = r0 + (ch_r(to) - r0) * x / 159, g = g0 + (ch_g(to) - g0) * x / 159, b = b0 + (ch_b(to) - b0) * x / 159;
			src[y * 160 + x] = (uint16_t)(r << 11 | g << 5 | b);
		}
	backdrop_page(src, 160, dst, 800, a == APPEARANCE_LIGHT ? NP_BLUR_KEEP_LIGHT : NP_BLUR_KEEP_DARK,
		lv_color_to_u16(lv_color_hex(p->bg)), lo, hi);
	double prev = -1, step = 0;
	bool steady = true;
	for (int cx = 0; cx < 480; cx += 10) {
		double l = 0; /* luminance, averaged over a column span in the middle rows */
		for (int y = 400; y < 480; y++)
			for (int x = cx; x < cx + 10; x++)
				l += lum565(dst[y * 480 + x]);
		l /= 800;
		if (prev >= 0 && l < prev - 0.002) steady = false;
		if (prev >= 0 && l - prev > step) step = l - prev;
		prev = l;
	}
	CHECK(steady);
	CHECK(step < 0.02); /* (the ramp itself climbs about 0.01 a column at its brightest) */
}

static void test_backdrop_page_smooth(void) {
	page_smooth(APPEARANCE_DARK, rgb565(0, 40, 0), rgb565(255, 255, 255));
	page_smooth(APPEARANCE_DARK, rgb565(40, 0, 60), rgb565(255, 160, 40));
	page_smooth(APPEARANCE_LIGHT, rgb565(0, 0, 0), rgb565(120, 255, 120));
}

/* Light Now Playing's grey floor: a grey cover's page stays as light as an album page's, a colourful one may go
 * darker, down to np_player_lum's floor. */
static double page_mean(uint16_t c, int grey_floor) {
	static uint16_t src[64 * 64], dst[480 * 800];
	const palette_t *p = palette_get(APPEARANCE_LIGHT, ACCENT_DEFAULT);
	backdrop_tune_t tune = BACKDROP_TUNE_NORMAL;
	tune.grey_floor = grey_floor;
	double lo, hi, sum = 0;
	np_player_lum(APPEARANCE_LIGHT, &lo, &hi);
	for (int i = 0; i < 64 * 64; i++) src[i] = c;
	backdrop_page_kind(src, 64, dst, 800, np_player_keep(1, APPEARANCE_LIGHT), lv_color_to_u16(lv_color_hex(p->bg)),
		lo, hi, BACKDROP_BLUR, &tune);
	for (int i = 0; i < 480 * 800; i += 7) sum += lum565(dst[i]);
	return sum / ((480 * 800 + 6) / 7);
}

static void test_backdrop_grey_floor(void) {
	double grey = np_player_grey_lum(APPEARANCE_LIGHT), lo, hi;
	int g = (int)(grey * 10000);
	np_player_lum(APPEARANCE_LIGHT, &lo, &hi);
	CHECK(page_mean(rgb565(0, 0, 0), g) >= grey - 0.01);      /* black: lifted to the grey floor */
	CHECK(page_mean(rgb565(0, 0, 0), 0) < grey - 0.1);        /* (without it, far darker) */
	double blue = page_mean(rgb565(20, 40, 200), g);
	CHECK(blue < grey - 0.1 && blue >= lo - 0.01);            /* a strong colour: down near np_player_lum's floor */
}

static void test_backdrop_page_readable(void) {
	page_readable(APPEARANCE_DARK);
	page_readable(APPEARANCE_LIGHT);
}

/* Keep and floor: a flat cover mixes toward the colour, and only what is under the floor is lifted. */
static void test_backdrop_strip_mix(void) {
	static uint16_t src[64 * 64], dst[480 * 84];
	fill(src, 64 * 64, 0xFFFF);
	backdrop_strip(src, 64, dst, 84, 50, 0x0000, 0);
	double r = 0, g = 0; /* half of white: red 15.5 and green 31.5 levels, dithered between the two around each */
	bool near = true;
	for (int i = 0; i < 480 * 84; i++) {
		near = near && ch_r(dst[i]) >= 15 && ch_r(dst[i]) <= 16 && ch_g(dst[i]) >= 31 && ch_g(dst[i]) <= 32;
		r += ch_r(dst[i]);
		g += ch_g(dst[i]);
	}
	CHECK(near);
	CHECK(fabs(r / (480 * 84) - 15.5) < 0.05 && fabs(g / (480 * 84) - 31.5) < 0.05);
	fill(src, 64 * 64, 0x0000);
	backdrop_strip(src, 64, dst, 84, 100, 0xFFFF, 40);
	CHECK(ch_g(dst[0]) == 40 && ch_r(dst[0]) == 20 && ch_b(dst[0]) == 20);
	fill(src, 64 * 64, 0xFFFF);
	backdrop_strip(src, 64, dst, 84, 100, 0x0000, 40);
	CHECK(dst[0] == 0xFFFF);
}

/* The strip is the centre band of the cover, and the bottom rows are written (h is the strip's, not a frame's). */
static void test_backdrop_strip_band(void) {
	static uint16_t src[64 * 64], dst[480 * 84];
	for (int y = 0; y < 64; y++)
		for (int x = 0; x < 64; x++)
			src[y * 64 + x] = y >= 24 && y < 40 ? rgb565(255, 0, 0) : rgb565(0, 0, 255);
	backdrop_strip(src, 64, dst, 84, 100, 0, 0);
	for (int y = 0; y < 84; y += 83)
		CHECK(ch_r(dst[y * 480 + 240]) > 25 && ch_b(dst[y * 480 + 240]) < 6);
}

/* The lock's looks: a gradient is built with no cover copied, held under the ceiling, from its colour down to black,
 * a mesh from the cover; a look change voids the frame. */
static void test_backdrop_looks(void) {
	if (!lv_is_initialized()) lv_init();
	bool (*saved)(const char *, int, uint16_t *) = backdrop_copy_fn;
	backdrop_copy_fn = stub_copy;
	a_cached = true;
	const double ceil = 0.049;
	backdrop_set_ceiling(ceil);
	backdrop_look_t grad = BACKDROP_LOOK_NORMAL;
	grad.rows = true;
	grad.top = 0xC03020;
	grad.bottom = 0x000000;
	grad.y0 = 25;
	grad.y1 = 400;
	backdrop_set_look(&grad);
	const uint16_t *px = NULL;
	int before = copies;
	CHECK(!backdrop_get("fill", &px, NULL));
	build_all();
	CHECK(copies == before); /* no cover in it */
	CHECK(backdrop_get("fill", &px, NULL) && px);
	if (px) {
		double hi = 0;
		for (int i = 0; i < FW * FH; i += 3) hi = fmax(hi, lum565(px[i]));
		CHECK(hi > 0.02 && hi <= ceil + 0.01);                            /* held */
		CHECK(ch_r(px[10 * FW]) > ch_r(px[300 * FW]) && ch_r(px[300 * FW]) > 0); /* fading */
		CHECK(px[500 * FW] == 0 && px[799 * FW + 479] == 0);                  /* black past y1 */
		CHECK(ch_r(px[10 * FW]) > ch_g(px[10 * FW]) / 2);                    /* its colour */
	}
	static uint16_t first[FW * FH];
	if (px) memcpy(first, px, sizeof first);
	grad.y1 = 600;
	backdrop_set_look(&grad);
	CHECK(!backdrop_get("fill", &px, NULL)); /* voided by the change */
	build_all();
	CHECK(backdrop_get("fill", &px, NULL) && px && memcmp(px, first, sizeof first) != 0);

	backdrop_look_t mesh = BACKDROP_LOOK_NORMAL;
	mesh.kind = BACKDROP_MESH;
	backdrop_set_look(&mesh);
	before = copies;
	CHECK(!backdrop_get("a", &px, NULL));
	build_all();
	CHECK(copies == before + 1 && backdrop_get("a", &px, NULL) && px && any_red(px));
	backdrop_release();
	backdrop_look_t normal = BACKDROP_LOOK_NORMAL;
	CHECK(backdrop_look_equal(&normal, &normal) && !backdrop_look_equal(&normal, &mesh));
	backdrop_set_look(&normal);
	backdrop_set_ceiling(1);
	backdrop_copy_fn = saved;
}

/* A look changing under a slider (Customise): each change's draft shows at once, near the frame that then comes out whole
 * over it, which is a fresh build's. With no thumbnail yet there is none. */
static void test_backdrop_look_draft(void) {
	static uint16_t fresh[FW * FH];
	if (!lv_is_initialized()) lv_init();
	bool (*saved)(const char *, int, uint16_t *) = backdrop_copy_fn;
	backdrop_copy_fn = stub_copy;
	backdrop_look_t normal = BACKDROP_LOOK_NORMAL, more = BACKDROP_LOOK_NORMAL;
	more.keep_pct = 80;
	const uint16_t *px = NULL;
	bool made = true;
	a_cached = false;
	CHECK(!backdrop_draft("", &px, &made) && !made);
	CHECK(!backdrop_draft("a", &px, &made) && !made);
	a_cached = true;
	backdrop_set_look(&more);
	backdrop_get("a", &px, NULL);
	build_all();
	CHECK(backdrop_get("a", &px, NULL));
	memcpy(fresh, px, sizeof fresh);
	CHECK(backdrop_draft("a", &px, &made) && !made); /* whole already */

	backdrop_set_look(&normal);
	CHECK(backdrop_draft("a", &px, &made) && made);
	backdrop_set_look(&more);
	CHECK(backdrop_draft("a", &px, &made) && made);
	int worst = 0;
	for (int i = 0; px && i < FW * FH; i++) worst = LV_MAX(worst, abs(ch_r(px[i]) - ch_r(fresh[i])));
	CHECK(worst <= 1);
	readies = 0;
	CHECK(backdrop_get("a", &px, on_ready)); /* the draft, still shown */
	build_all();
	CHECK(readies == 1);
	CHECK(backdrop_get("a", &px, on_ready) && px && memcmp(px, fresh, sizeof fresh) == 0);
	backdrop_release();
	backdrop_set_look(&normal);
	backdrop_copy_fn = saved;
}

/* A cover red over blue, and a white one. */
static bool mirror_copy(const char *key, int size, uint16_t *px) {
	fill(px, size * size, strcmp(key, "white") == 0 ? 0xFFFF : rgb565(200, 40, 40));
	if (strcmp(key, "bands") == 0) fill(px + size * size * 3 / 4, size * size / 4, rgb565(40, 40, 200));
	return true;
}

/* Full cover's reflection: the cover upside down from its foot, under the ceiling, and a white cover's in the tint. */
static void test_backdrop_mirror(void) {
	static uint16_t frame[FW * FH];
	if (!lv_is_initialized()) lv_init();
	bool (*saved)(const char *, int, uint16_t *) = backdrop_copy_fn;
	backdrop_copy_fn = mirror_copy;
	backdrop_look_t m = BACKDROP_LOOK_NORMAL, normal = BACKDROP_LOOK_NORMAL;
	m.mirror = true;
	m.top = 0x8040C0;
	m.blur = 40;
	CHECK(!backdrop_look_equal(&m, &normal) && backdrop_look_equal(&m, &m));
	backdrop_set_look(&m);
	backdrop_set_ceiling(0.03);
	const uint16_t *px = NULL;
	for (int white = 0; white < 2; white++) {
		backdrop_get(white ? "white" : "bands", &px, NULL);
		build_all();
		CHECK(backdrop_get(white ? "white" : "bands", &px, NULL) && px);
		if (!px) break;
		memcpy(frame, px, sizeof frame);
		int over = 0;
		for (int i = BACKDROP_MIRROR_Y * FW; i < FW * FH; i++) over += lum565(frame[i]) > 0.03 * 1.3; /* a dither level */
		CHECK(over == 0);
		uint16_t near = frame[(BACKDROP_MIRROR_Y + 20) * FW + 240], far = frame[(BACKDROP_MIRROR_Y + 250) * FW + 240];
		if (white) CHECK(ch_b(near) > ch_g(near) / 2 + 2); /* violet */
		else CHECK(ch_b(near) > 2 * ch_r(near) && ch_r(far) > 2 * ch_b(far)); /* its blue foot, then the red over it */
	}
	/* The strength: the more, the more rows the blue takes to become the red (120 rows under the foot). */
	int was = 0;
	for (int blur = 0; blur <= 100; blur += 25) {
		backdrop_look_t s = m;
		s.blur = blur;
		CHECK(blur == 40 || !backdrop_look_equal(&s, &m));
		backdrop_set_look(&s);
		backdrop_get("bands", &px, NULL);
		build_all();
		CHECK(backdrop_get("bands", &px, NULL) && px);
		if (!px) break;
		int both = 0;
		for (int y = BACKDROP_MIRROR_Y; y < FH; y++) {
			uint16_t c = px[y * FW + 240];
			both += ch_b(c) < 3 * ch_r(c) && ch_r(c) < 3 * ch_b(c);
		}
		CHECK(both > was);
		was = both;
	}
	backdrop_release();
	backdrop_set_look(&normal);
	backdrop_set_ceiling(1);
	backdrop_copy_fn = saved;
}

/* Rows y0..y1 of a page: each channel's mean level. */
static void page_means(const uint16_t *px, int y0, int y1, double m[3]) {
	double sum[3] = {0, 0, 0};
	for (int i = y0 * PAGEBG_W; i < y1 * PAGEBG_W; i++) {
		sum[0] += px[i] >> 11;
		sum[1] += px[i] >> 5 & 63;
		sum[2] += px[i] & 31;
	}
	for (int k = 0; k < 3; k++) m[k] = sum[k] / ((y1 - y0) * PAGEBG_W);
}

static uint8_t view_draw_buf[480 * 40 * 2];
static void view_flush(lv_display_t *d, const lv_area_t *a, uint8_t *px) {
	(void)a, (void)px;
	lv_display_flush_ready(d);
}

/* LVGL with a display, and the earlier tests' buffers gone (their check runs). */
static void view_setup(void) {
	if (!lv_is_initialized()) lv_init();
	if (!lv_display_get_default()) {
		lv_display_t *d = lv_display_create(480, 800);
		lv_display_set_flush_cb(d, view_flush);
		lv_display_set_buffers(d, view_draw_buf, NULL, sizeof view_draw_buf, LV_DISPLAY_RENDER_MODE_PARTIAL);
	}
	lv_timer_handler();
}

/* A colour's rows (each one colour) through the flat upscale are the full upscale's pixels exactly, with a fade and a
 * night tint, from row 0 or from a row in the middle. */
static void test_backdrop_upscale_flat(void) {
	static backdrop_small_t small;
	static uint16_t full[FW * FH], flat[FW * FH], mix[FH];
	for (int y = 0; y < SH; y++)
		for (int x = 0; x < SW; x++) {
			small.c[0][y * SW + x] = (uint16_t)(5 * 64 + y * 37 % 900);
			small.c[1][y * SW + x] = (uint16_t)(20 * 64 + y * 53 % 1500);
			small.c[2][y * SW + x] = (uint16_t)(9 * 64 + y * 11 % 700);
		}
	for (int y = 0; y < FH; y++) mix[y] = (uint16_t)(y < 300 ? 0 : y >= 700 ? 1024 : (y - 300) * 1024 / 400);
	for (int t = 0; t < 3; t++) {
		backdrop_finish_t f = {.mix = t ? mix : NULL, .to = {3 * 64, 7 * 64, 4 * 64},
			.scale = {4096, t == 2 ? 3500 : 4096, t == 2 ? 2900 : 4096}, .solid = rgb565(24, 28, 32)};
		backdrop_upscale_finish(&small, SH, full, FH, 0, FH, &f);
		memset(flat, 0, sizeof flat);
		backdrop_upscale_flat(&small, SH, flat, FH, 0, 333, &f);
		backdrop_upscale_flat(&small, SH, flat, FH, 333, FH - 333, &f);
		CHECK(memcmp(full, flat, sizeof full) == 0);
	}
}

/* A finished row is what mixing and scaling each pixel after its interpolation gives, though it is done to the small
 * image's columns: within the dither's level, and off it by a level in under one pixel of 500. */
static void test_backdrop_upscale_finish(void) {
	static const int bay[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};
	static backdrop_small_t small;
	static uint16_t out[FW * FH], mix[FH];
	uint32_t seed = 7;
	for (int k = 0; k < 3; k++)
		for (int i = 0; i < SW * SH; i++) {
			seed = seed * 1664525u + 1013904223u;
			small.c[k][i] = (uint16_t)((seed >> 8) % ((k == 1 ? 63u : 31u) * 64 + 1));
		}
	for (int y = 0; y < FH; y++) mix[y] = (uint16_t)(y * 1023 / FH);
	const backdrop_finish_t f = {.mix = mix, .to = {31 * 64, 63 * 64, 31 * 64}, .scale = {4096, 3500, 2900}};
	backdrop_upscale_finish(&small, SH, out, FH, 0, FH, &f);
	int off = 0, far = 0;
	for (int y = 0; y < FH; y++)
		for (int x = 0; x < FW; x++) {
			double u = fmin(fmax((x + 0.5) / 10 - 0.5, 0), SW - 1), v = fmin(fmax((y + 0.5) / 10 - 0.5, 0), SH - 1);
			u = floor(u * 256) / 256, v = floor(v * 256) / 256;
			int x0 = (int)u, y0 = (int)v, x1 = x0 + 1 < SW ? x0 + 1 : x0, y1 = y0 + 1 < SH ? y0 + 1 : y0;
			const int got[3] = {ch_r(out[y * FW + x]), ch_g(out[y * FW + x]), ch_b(out[y * FW + x])};
			for (int k = 0; k < 3; k++) {
				const uint16_t *c = small.c[k];
				double a = c[y0 * SW + x0] * (1 - (v - y0)) + c[y1 * SW + x0] * (v - y0);
				double b = c[y0 * SW + x1] * (1 - (v - y0)) + c[y1 * SW + x1] * (v - y0);
				double l = (a + (b - a) * (u - x0)) / 64, m = mix[y] / 1024.0;
				l = (l * (1 - m) + f.to[k] / 64.0 * m) * f.scale[k] / 4096;
				int want = (int)floor(l + (bay[y & 3][x & 3] + 0.5) / 16);
				off += got[k] != want;
				far += abs(got[k] - want) > 1;
			}
		}
	CHECK(far == 0);
	CHECK(off < 3 * FW * FH / 500);
}

/* A colour's look (colour, gradient, and a cover look with no thumbnail: thumbs is not up, so none loads) is built
 * whole in the bind, in both reaches: pagebg_paint's frame exactly (no night tint), measured as pagebg_measure
 * measures it. The same bind again builds nothing; another reach builds anew. The night tint goes in before the
 * dither: each channel's mean is the untinted one scaled, to a tenth of a level (a table from level to level is off
 * by up to half a level, the bands it makes). Plain: none, and the buffer goes. */
static void test_pagebg_build(void) {
	view_setup();
	static pagebg_view_t v;
	static uint16_t want[PAGEBG_W * PAGEBG_H];
	const uint32_t dominant = 0x3E537D;
	lv_obj_t *root = lv_obj_create(lv_screen_active());
	pagebg_view_create(&v, root);
	static const char *looks[] = {"colour", "gradient", "blur"};
	static const np_bg_t bgs[] = {NP_BG_COLOUR, NP_BG_GRADIENT, NP_BG_BLUR};
	for (int l = 0; l < 3; l++)
		for (int r = 0; r < 2; r++) {
			prefs_set("ui.pages", looks[l]);
			prefs_set("ui.pages_reach", r ? "header" : "page");
			CHECK(pagebg_view_bind(&v, "abc", dominant, 418, 0));
			CHECK(v.px != NULL);
			CHECK(pagebg_paint(want, bgs[l], r ? PAGEBG_REACH_HEADER : PAGEBG_REACH_PAGE, 418, NULL, dominant,
				style_rgb(ROLE_BG), style_appearance()));
			CHECK(v.px && memcmp(v.px, want, sizeof want) == 0);
			uint32_t mean;
			double max;
			pagebg_measure(want, 50, r ? 418 : PAGEBG_H, &mean, &max);
			CHECK(v.mean == (mean | 0x010101));
			CHECK(pagebg_view_behind(&v) == (r ? 0 : v.mean));
		}
	/* Playlists inherit the current look until changed, then can differ on both axes. */
	CHECK(pagebg_view_bind_playlist(&v, "abc", dominant, 418, 0));
	CHECK(v.reach == PAGEBG_REACH_HEADER && memcmp(v.px, want, sizeof want) == 0);
	prefs_set("ui.playlists", "plain");
	CHECK(!pagebg_view_bind_playlist(&v, "abc", dominant, 418, 0));
	CHECK(pagebg_view_bind(&v, "abc", dominant, 418, 0));
	prefs_set("ui.pages", "plain");
	prefs_set("ui.playlists", "gradient");
	prefs_set("ui.playlists_reach", "page");
	CHECK(pagebg_view_bind_playlist(&v, "abc", dominant, 418, 0));
	CHECK(v.reach == PAGEBG_REACH_PAGE && pagebg_view_behind(&v));
	CHECK(!pagebg_view_bind(&v, "abc", dominant, 418, 0));
	prefs_set("ui.pages", "blur");
	prefs_set("ui.pages_reach", "page");
	CHECK(pagebg_view_bind(&v, "abc", dominant, 418, 0));
	const uint16_t *px = v.px;
	uint32_t serial = v.serial;
	CHECK(pagebg_view_bind(&v, "abc", dominant, 418, 0) && v.px == px && v.serial == serial);
	CHECK(pagebg_paint(want, NP_BG_BLUR, PAGEBG_REACH_PAGE, 418, NULL, dominant, style_rgb(ROLE_BG), style_appearance()));
	nighttint_set(60);
	uint32_t scale[3];
	nighttint_scales(scale);
	CHECK(scale[1] < 4096 && scale[2] < 4096);
	CHECK(pagebg_view_bind(&v, "abc", dominant, 418, 0) && v.serial != serial);
	if (v.px) {
		double plain[3], tinted[3];
		page_means(want, 50, PAGEBG_DARKEN_FROM, plain);
		page_means(v.px, 50, PAGEBG_DARKEN_FROM, tinted);
		for (int k = 0; k < 3; k++) CHECK(fabs(tinted[k] - plain[k] * scale[k] / 4096) < 0.1);
	}
	nighttint_set(0);
	prefs_set("ui.pages", "plain");
	CHECK(!pagebg_view_bind(&v, "abc", dominant, 418, 0) && !v.px);
	lv_timer_handler();
	CHECK(!pagebg_held());
	prefs_set("ui.pages", "blur");
	pagebg_view_hide(&v);
	lv_obj_delete(root);
}

/* A 160 px cover with colour and shape: stripes of six hues over a gradient, so each look makes something of it. */
static void cover_pattern(uint16_t *px, int variant) {
	for (int y = 0; y < 160; y++)
		for (int x = 0; x < 160; x++) {
			int band = (x + variant * 13) / 27 % 6;
			int r = band == 0 || band == 1 || band == 5 ? 31 : y / 12;
			int g = band == 1 || band == 2 || band == 3 ? 63 : y / 6;
			int b = band == 3 || band == 4 || band == 5 ? 31 : (x * variant) % 16;
			px[y * 160 + x] = (uint16_t)(r << 11 | g << 5 | b);
		}
}

/* A look's small image made a part at a time is the one made at once, for every look and setting; and it is made in
 * several parts, none of them the whole (the build gives each a refresh of its own). */
static void test_backdrop_planes_parts(void) {
	static uint16_t thumb[160 * 160];
	static backdrop_small_t whole, parts;
	for (int variant = 0; variant < 3; variant++) {
		cover_pattern(thumb, variant);
		for (int kind = 0; kind < 3; kind++)
			for (int t = 0; t < 3; t++) {
				backdrop_tune_t tune = BACKDROP_TUNE_NORMAL;
				if (t == 1) tune.passes = 1, tune.sat_pct = 140, tune.dark_pct = 20, tune.mesh_sat = 240, tune.mesh_blend = 4;
				if (t == 2) tune.passes = 5, tune.sat_pct = 60, tune.dark_pct = 60, tune.mesh_sat = 100, tune.mesh_blend = 1;
				memset(&whole, 0, sizeof whole);
				memset(&parts, 0, sizeof parts);
				int sh = backdrop_page_planes(thumb, 160, &whole, 800, (backdrop_kind_t)kind, &tune);
				backdrop_planes_t job;
				CHECK(backdrop_planes_begin(&job, thumb, 160, backdrop_page_sh(800), (backdrop_kind_t)kind, &tune) == sh);
				int n = 1;
				while (!backdrop_planes_step(&job, parts.c)) n++;
				CHECK(n >= 6);
				CHECK(memcmp(whole.c, parts.c, sizeof whole.c) == 0);
			}
	}
}

static uint16_t cover_thumb[160 * 160];
static int thumb_coming; /* how many asks without now say it is on its way */
static int thumb_now;    /* the asks with now */
static pagebg_thumb_t cover_copy(const char *key, int size, uint16_t *px, bool now) {
	(void)key;
	CHECK(size == 160);
	if (now) thumb_now++;
	else if (thumb_coming > 0) {
		thumb_coming--;
		return PAGEBG_THUMB_COMING;
	}
	memcpy(px, cover_thumb, sizeof cover_thumb);
	return PAGEBG_THUMB_IN;
}

/* From the cover's thumbnail, every cover look's bind builds pagebg_paint's frame exactly, measured as pagebg_measure
 * measures it, over both reaches, with the text's tint. A press first (pagebg_prepare) builds it in slices, several of
 * them, part way here; the bind finishes it: the same frame. */
static void test_pagebg_build_cover(void) {
	view_setup();
	static pagebg_view_t v;
	static uint16_t want[PAGEBG_W * PAGEBG_H];
	pagebg_thumb_t (*saved)(const char *, int, uint16_t *, bool) = pagebg_thumb_fn;
	pagebg_thumb_fn = cover_copy;
	thumb_coming = 0;
	cover_pattern(cover_thumb, 1);
	style_set_appearance(APPEARANCE_DARK);
	lv_obj_t *root = lv_obj_create(lv_screen_active());
	pagebg_view_create(&v, root);
	static const char *looks[] = {"blur", "mesh", "duotone"};
	static const np_bg_t bgs[] = {NP_BG_BLUR, NP_BG_MESH, NP_BG_DUOTONE};
	for (int l = 0; l < 3; l++)
		for (int r = 0; r < 2; r++)
			for (int press = 0; press < 2; press++) {
				prefs_set("ui.pages", looks[l]);
				prefs_set("ui.pages_reach", r ? "header" : "page");
				const char *key = press ? "0123456789abcdef" : "fedcba9876543210";
				if (press) {
					pagebg_prepare(key, 0x3E537D, 418);
					CHECK(pagebg_preparing());
					int slices = 0;
					while (slices < 8 && pagebg_prepare_step()) slices++;
					CHECK(slices == 8); /* not done yet */
				}
				CHECK(pagebg_view_bind(&v, key, 0x3E537D, 418, 0));
				CHECK(!pagebg_preparing());
				CHECK(pagebg_paint(want, bgs[l], r ? PAGEBG_REACH_HEADER : PAGEBG_REACH_PAGE, 418, cover_thumb,
					0x3E537D, style_rgb(ROLE_BG), style_appearance()));
				CHECK(v.px && memcmp(v.px, want, sizeof want) == 0);
				uint32_t mean;
				double max;
				pagebg_measure(want, 50, r ? 418 : PAGEBG_H, &mean, &max);
				CHECK(v.mean == (mean | 0x010101));
				CHECK(pagebg_view_tint(&v) == (backdrop_tint_over(cover_thumb, max) | 0x1000000));
				pagebg_view_hide(&v);
				lv_timer_handler();
				CHECK(!pagebg_held());
			}
	/* A press's build, all of it in slices: at least ten. */
	prefs_set("ui.pages", "blur");
	prefs_set("ui.pages_reach", "page");
	pagebg_prepare("0123456789abcdef", 0x3E537D, 418);
	int slices = 0;
	while (pagebg_prepare_step()) slices++;
	CHECK(slices >= 10);
	lv_tick_inc(20); /* no finger down: its refresh ends it, and it goes */
	lv_timer_handler();
	lv_timer_handler();
	CHECK(!pagebg_preparing() && !pagebg_held());
	lv_obj_delete(root);
	pagebg_thumb_fn = saved;
}

/* The thumbnail still on its way when the page binds (a press too short for it, or none): read then, and the page
 * shows the cover's look, not its colour. While a press waits for it, its slices do nothing. */
static void test_pagebg_thumb_at_show(void) {
	view_setup();
	static pagebg_view_t v;
	static uint16_t want[PAGEBG_W * PAGEBG_H];
	pagebg_thumb_t (*saved)(const char *, int, uint16_t *, bool) = pagebg_thumb_fn;
	pagebg_thumb_fn = cover_copy;
	cover_pattern(cover_thumb, 2);
	prefs_set("ui.pages", "blur");
	prefs_set("ui.pages_reach", "page");
	lv_obj_t *root = lv_obj_create(lv_screen_active());
	pagebg_view_create(&v, root);
	thumb_coming = 100;
	thumb_now = 0;
	pagebg_prepare("0123456789abcdef", 0x3E537D, 418);
	CHECK(!pagebg_prepare_step() && !pagebg_prepare_step());
	CHECK(pagebg_view_bind(&v, "0123456789abcdef", 0x3E537D, 418, 0));
	CHECK(thumb_now == 1);
	CHECK(pagebg_paint(want, NP_BG_BLUR, PAGEBG_REACH_PAGE, 418, cover_thumb, 0x3E537D, style_rgb(ROLE_BG),
		style_appearance()));
	CHECK(v.px && memcmp(v.px, want, sizeof want) == 0);
	pagebg_view_hide(&v);
	thumb_coming = 0;
	lv_timer_handler();
	CHECK(!pagebg_held());
	lv_obj_delete(root);
	pagebg_thumb_fn = saved;
}

/* A press that ends with no page bound to it (a scroll, a drag, a lift elsewhere): its refresh stops it and its
 * buffer goes. Here no pointer is pressed at all. */
static void test_pagebg_press_dropped(void) {
	view_setup();
	pagebg_thumb_t (*saved)(const char *, int, uint16_t *, bool) = pagebg_thumb_fn;
	pagebg_thumb_fn = cover_copy;
	thumb_coming = 0;
	prefs_set("ui.pages", "blur");
	pagebg_prepare("0123456789abcdef", 0x3E537D, 418);
	CHECK(pagebg_preparing() && pagebg_held() && !pagebg_settled());
	for (int i = 0; i < 5; i++) {
		lv_tick_inc(20);
		lv_timer_handler();
	}
	CHECK(!pagebg_preparing() && !pagebg_held() && pagebg_settled());
	/* A colour's look: nothing on a press. */
	prefs_set("ui.pages", "colour");
	pagebg_prepare("0123456789abcdef", 0x3E537D, 418);
	CHECK(!pagebg_preparing() && !pagebg_held());
	prefs_set("ui.pages", "blur");
	pagebg_thumb_fn = saved;
}

static pagebg_view_t view_a, view_b;

/* Two pages (the album and the artist page) on screen at once (a slide, a swipe's preview): each shows its own
 * backdrop from its bind, the first's untouched by the second's; the same cover is one buffer for both. One page going
 * leaves the other's; the last going, with its slice still on the status bar, frees it and drops the slice. */
static void test_pagebg_two_views(void) {
	view_setup();
	pagebg_thumb_t (*saved)(const char *, int, uint16_t *, bool) = pagebg_thumb_fn;
	pagebg_thumb_fn = cover_copy;
	thumb_coming = 0;
	cover_pattern(cover_thumb, 0);
	prefs_set("ui.pages", "blur");
	prefs_set("ui.pages_reach", "page");
	static uint16_t a_px[PAGEBG_W * PAGEBG_H];
	lv_obj_t *ra = lv_obj_create(lv_screen_active()), *rb = lv_obj_create(lv_screen_active());
	pagebg_view_create(&view_a, ra);
	pagebg_view_create(&view_b, rb);
	CHECK(pagebg_view_bind(&view_a, "aaaaaaaaaaaaaaaa", 0x3E537D, 418, 0) && view_a.px);
	if (view_a.px) memcpy(a_px, view_a.px, sizeof a_px);
	CHECK(statusbar_page_image() == &view_a.bar);
	cover_pattern(cover_thumb, 2);
	CHECK(pagebg_view_bind(&view_b, "bbbbbbbbbbbbbbbb", 0x7D533E, 418, 0) && view_b.px && view_b.px != view_a.px);
	CHECK(statusbar_page_image() == &view_b.bar);
	CHECK(view_a.px && memcmp(view_a.px, a_px, sizeof a_px) == 0);
	CHECK(view_b.px && memcmp(view_b.px, a_px, sizeof a_px) != 0);
	CHECK(pagebg_view_bind(&view_b, "aaaaaaaaaaaaaaaa", 0x3E537D, 418, 0) && view_b.px == view_a.px);
	lv_timer_handler(); /* b's own goes */
	pagebg_view_hide(&view_a);
	lv_timer_handler();
	CHECK(pagebg_held() && view_b.px && memcmp(view_b.px, a_px, sizeof a_px) == 0);
	pagebg_view_hide(&view_b);
	lv_timer_handler();
	CHECK(statusbar_page_image() == NULL && !pagebg_held());
	lv_obj_delete(ra);
	lv_obj_delete(rb);
	pagebg_thumb_fn = saved;
}

/* A plain cover of one grey at any size, for a poster. */
static uint16_t poster_grey;
static pagebg_thumb_t grey_cover(const char *key, int size, uint16_t *px, bool now) {
	(void)key;
	(void)now;
	for (int i = 0; i < size * size; i++) px[i] = poster_grey;
	return PAGEBG_THUMB_IN;
}

/* White but for a black block behind the clock and Back. */
static pagebg_thumb_t parted_cover(const char *key, int size, uint16_t *px, bool now) {
	(void)key;
	(void)now;
	for (int y = 0; y < size; y++)
		for (int x = 0; x < size; x++) px[y * size + x] = x < size * 3 / 10 ? 0 : 0xFFFF;
	return PAGEBG_THUMB_IN;
}

/* Each end of the bars takes the ink that reads over its own part of the cover. */
static void test_pagebg_poster_ink_ends(void) {
	view_setup();
	pagebg_thumb_t (*saved)(const char *, int, uint16_t *, bool) = pagebg_thumb_fn;
	pagebg_thumb_fn = parted_cover;
	prefs_set("ui.pages", "gradient");
	static pagebg_view_t v;
	lv_obj_t *root = lv_obj_create(lv_screen_active());
	pagebg_view_create(&v, root);
	appearance_t was = style_appearance();
	style_set_appearance(APPEARANCE_DARK); /* the page's own text is light */
	CHECK(pagebg_view_bind_poster(&v, "pppppppppppppppp", 0x808080, 586, 400, 0));
	CHECK(statusbar_ink() == INK_PAGE && statusbar_ink_right() == INK_DARK);
	CHECK(pagebg_view_ink(&v, PAGEBG_INK_LEFT, 70, 102, INK_PAGE) == INK_PAGE);
	CHECK(pagebg_view_ink(&v, PAGEBG_INK_CORNER, 70, 102, INK_PAGE) == INK_DARK);
	style_set_appearance(was);
	pagebg_view_hide(&v);
	statusbar_set_page_bg(ROLE_BG);
	lv_timer_handler();
	lv_obj_delete(root);
	pagebg_thumb_fn = saved;
}

/* A poster shows its cover as it is above the title's fade, which then only goes toward the page's colour. The bars'
 * text is dark over a white cover and light over a black one in either appearance, and the page's own below it. */
static void test_pagebg_poster(void) {
	view_setup();
	pagebg_thumb_t (*saved)(const char *, int, uint16_t *, bool) = pagebg_thumb_fn;
	pagebg_thumb_fn = grey_cover;
	prefs_set("ui.pages", "gradient");
	static pagebg_view_t v;
	lv_obj_t *root = lv_obj_create(lv_screen_active());
	pagebg_view_create(&v, root);
	appearance_t was = style_appearance();
	for (int light_page = 0; light_page < 2; light_page++)
		for (int white = 0; white < 2; white++) {
			style_set_appearance(light_page ? APPEARANCE_LIGHT : APPEARANCE_DARK);
			poster_grey = white ? 0xFFFF : 0;
			CHECK(pagebg_view_bind_poster(&v, white ? "wwwwwwwwwwwwwwww" : "kkkkkkkkkkkkkkkk", 0x808080, 586, 400, 0) && v.px);
			if (!v.px) continue;
			int changed = 0, back = 0;
			for (int i = 0; i < 300 * PAGEBG_W; i++) changed += v.px[i] != poster_grey;
			CHECK(changed == 0);
			int32_t last = -1;
			for (int y = 300; y < 470; y++) { /* a row's green, level x 480 */
				int32_t sum = 0;
				for (int x = 0; x < PAGEBG_W; x++) sum += v.px[y * PAGEBG_W + x] >> 5 & 63;
				int32_t gone = white ? 63 * PAGEBG_W - sum : sum;
				if (last >= 0 && gone < last - PAGEBG_W / 2) back++; /* past half a level: a line */
				last = gone;
			}
			CHECK(white == light_page || back == 0); /* the page's own colour goes by the gradient's tint and back */
			style_ink_t want = white == light_page ? INK_PAGE : white ? INK_DARK : INK_LIGHT;
			CHECK(pagebg_view_ink(&v, PAGEBG_INK_LEFT, 70, 102, INK_PAGE) == want && statusbar_ink() == want && statusbar_ink_right() == want);
			pagebg_view_scroll(&v, 470);
			CHECK(pagebg_view_ink(&v, PAGEBG_INK_LEFT, 70, 102, want) == INK_PAGE && statusbar_ink() == INK_PAGE && statusbar_ink_right() == INK_PAGE);
		}
	style_set_appearance(was);
	pagebg_view_hide(&v);
	statusbar_set_page_bg(ROLE_BG);
	lv_timer_handler();
	CHECK(!pagebg_held());
	lv_obj_delete(root);
	pagebg_thumb_fn = saved;
}

/* Each cover one grey of its own (its key's first letter, 'a' the darkest), at the wall's tile size only. */
static pagebg_thumb_t wall_cover(const char *key, int size, uint16_t *px, bool now) {
	(void)now;
	CHECK(size == 160);
	for (int i = 0; i < size * size; i++) px[i] = (uint16_t)((key[0] - 'a' + 1) * 0x0841);
	return PAGEBG_THUMB_IN;
}

/* However many covers there are, all of them are on the wall (up to its cells) and none lies beside or under itself. */
static void test_pagebg_wall_cells(void) {
	CHECK(pagebg_wall_cell(4, 1) == 0 && pagebg_wall_cell(4, 0) == 0);
	CHECK(pagebg_wall_cell(3, 9) == 0 && pagebg_wall_cell(8, 9) == 5 && pagebg_wall_cell(0, 9) == 6);
	for (size_t n = 2; n <= PAGEBG_WALL; n++) {
		unsigned seen = 0;
		CHECK(pagebg_wall_cell(PAGEBG_WALL_SIDE, n) == 0); /* the newest leads the row that shows whole */
		for (size_t c = 0; c < PAGEBG_WALL; c++) {
			size_t k = pagebg_wall_cell(c, n);
			CHECK(k < n);
			seen |= 1u << k;
			if (c % PAGEBG_WALL_SIDE) CHECK(pagebg_wall_cell(c - 1, n) != k);
			if (c >= PAGEBG_WALL_SIDE) CHECK(pagebg_wall_cell(c - PAGEBG_WALL_SIDE, n) != k);
		}
		CHECK(seen == (1u << n) - 1);
	}
}

/* The wall shows each cover's pixels as they are between the shade behind the bars and the title's fade; a cover not in
 * yet is a flat tile, and comes in with another build; with none in the page is plain. */
static void test_pagebg_wall(void) {
	view_setup();
	pagebg_thumb_t (*saved)(const char *, int, uint16_t *, bool) = pagebg_thumb_fn;
	pagebg_thumb_fn = wall_cover;
	prefs_set("ui.pages", "blur");
	static pagebg_view_t v;
	lv_obj_t *root = lv_obj_create(lv_screen_active());
	pagebg_view_create(&v, root);
	appearance_t was = style_appearance();
	style_set_appearance(APPEARANCE_DARK);
	pagebg_wall_t w = {.n = PAGEBG_WALL};
	for (int k = 0; k < PAGEBG_WALL; k++) memset(w.cover[k], 'a' + k, 16);
	CHECK(!pagebg_view_bind_wall(&v, &w, 0x808080, 506, 323, 396, 0) && !v.px);
	w.in = (1u << PAGEBG_WALL) - 1 - (1u << 1);
	CHECK(pagebg_view_bind_wall(&v, &w, 0x808080, 506, 323, 396, 0) && v.px);
	if (v.px) {
		const uint16_t *row = v.px + 200 * PAGEBG_W;
		uint16_t flat = row[240];
		CHECK(row[0] == 0x0841 && row[159] == 0x0841 && row[320] == 3 * 0x0841 && row[479] == 3 * 0x0841);
		CHECK(flat == row[160] && flat == row[319] && flat != 2 * 0x0841);
		CHECK((v.px[70 * PAGEBG_W + 400] >> 5 & 63) < (row[400] >> 5 & 63)); /* the shade, toward black */
		CHECK(v.px[219 * PAGEBG_W] == 0x0841 && v.px[220 * PAGEBG_W] == 4 * 0x0841); /* the edge, well above the name */
		uint32_t serial = v.serial;
		CHECK(pagebg_view_bind_wall(&v, &w, 0x808080, 506, 323, 396, 0) && v.serial == serial); /* the same: no build */
		w.in |= 1u << 1;
		CHECK(pagebg_view_bind_wall(&v, &w, 0x808080, 506, 323, 396, 0) && v.serial != serial);
		CHECK(v.px[200 * PAGEBG_W + 240] == 2 * 0x0841);
	}
	style_set_appearance(was);
	pagebg_view_hide(&v);
	statusbar_set_page_bg(ROLE_BG);
	lv_timer_handler();
	CHECK(!pagebg_held());
	lv_obj_delete(root);
	pagebg_thumb_fn = saved;
}

static void test_wallhdr_color(void) {
	const uint32_t covers[] = {0x161A17, 0x98AAB8, 0x4778B7, 0xC60137};
	CHECK(wallhdr_color(covers, 4) == 0x4778B7); /* the first colour, past the greys */
	CHECK(wallhdr_color(covers, 2) == 0x161A17);
	const uint32_t unknown[] = {0, 0x98AAB8};
	CHECK(wallhdr_color(unknown, 2) == 0x98AAB8 && wallhdr_color(unknown, 1) == 0 && wallhdr_color(NULL, 0) == 0);
}

/* backdrop_page_top matches the top rows of backdrop_page_kind bit-for-bit, and minibar_style_parse/name round-trips. */
static void test_backdrop_page_top(void) {
	enum { SZ = 64, ROWS = 84 };
	static uint16_t src[SZ * SZ], full[FW * FH], top[FW * ROWS];
	for (int y = 0; y < SZ; y++)
		for (int x = 0; x < SZ; x++)
			src[y * SZ + x] = rgb565(x * 4, y * 4, (x + y) * 2);
	static const backdrop_kind_t kinds[] = {BACKDROP_BLUR, BACKDROP_DUOTONE, BACKDROP_MESH};
	for (int k = 0; k < 3; k++) {
		for (int light = 0; light < 2; light++) {
			appearance_t a = light ? APPEARANCE_LIGHT : APPEARANCE_DARK;
			double lo, hi;
			np_player_lum(a, &lo, &hi);
			backdrop_tune_t tune = BACKDROP_TUNE_NORMAL;
			tune.grey_floor = (int)(np_player_grey_lum(a) * 10000);
			uint16_t bg = rgb565(light ? 255 : 0, light ? 255 : 0, light ? 255 : 0);
			backdrop_page_kind(src, SZ, full, FH, np_player_keep(1, a), bg, lo, hi, kinds[k], &tune);
			backdrop_page_top(src, SZ, top, FH, ROWS, np_player_keep(1, a), bg, lo, hi, kinds[k], &tune);
			CHECK(memcmp(full, top, sizeof top) == 0);
		}
	}
	CHECK(minibar_style_parse(NULL) == MINIBAR_BLUR);
	CHECK(minibar_style_parse("bogus") == MINIBAR_BLUR);
	for (int t = 0; t < MINIBAR_STYLE_COUNT; t++)
		CHECK(minibar_style_parse(minibar_style_name((minibar_style_t)t)) == (minibar_style_t)t);
	CHECK(strcmp(minibar_style_name(MINIBAR_SAME), "same") == 0);
	CHECK(nowplaying_morph_parse(NULL) == NP_MORPH_ZOOM);
	CHECK(nowplaying_morph_parse("bogus") == NP_MORPH_ZOOM);
	CHECK(nowplaying_morph_parse("compact") == NP_MORPH_COMPACT);
	for (int m = 0; m < NP_MORPH_COUNT; m++)
		CHECK(nowplaying_morph_parse(nowplaying_morph_name((np_morph_t)m)) == (np_morph_t)m);
}

void run_backdrop_tests(void) {
	RUN(test_backdrop_looks);
	RUN(test_backdrop_look_draft);
	RUN(test_backdrop_mirror);
	RUN(test_backdrop_warmth_keeps_frame);
	RUN(test_backdrop_strip_readable);
	RUN(test_backdrop_page_readable);
	RUN(test_backdrop_page_top);
	RUN(test_backdrop_page_smooth);
	RUN(test_backdrop_mesh_colours);
	RUN(test_backdrop_mesh_grey_beside_colour);
	RUN(test_backdrop_black_is_grey);
	RUN(test_backdrop_thumb_agrees);
	RUN(test_backdrop_styles_flat);
	RUN(test_backdrop_duotone_ramp);
	RUN(test_backdrop_tune);
	RUN(test_page_readable_every_setting);
	RUN(test_backdrop_grey_floor);
	RUN(test_backdrop_reflection);
	RUN(test_backdrop_drafts);
	RUN(test_backdrop_fade_steps);
	RUN(test_backdrop_floor);
	RUN(test_backdrop_floor_contact);
	RUN(test_backdrop_floor_shadow);
	RUN(test_backdrop_floor_rows);
	RUN(test_backdrop_ceiling);
	RUN(test_backdrop_strip_mix);
	RUN(test_backdrop_strip_band);
	RUN(test_backdrop_blur_flat);
	RUN(test_backdrop_blur_fit);
	RUN(test_backdrop_upscale_rows);
	RUN(test_backdrop_upscale_flat);
	RUN(test_backdrop_upscale_finish);
	RUN(test_backdrop_tint_contrast);
	RUN(test_backdrop_tint_over);
	RUN(test_backdrop_key_change);
	RUN(test_pagebg_build);
	RUN(test_backdrop_planes_parts);
	RUN(test_pagebg_build_cover);
	RUN(test_pagebg_thumb_at_show);
	RUN(test_pagebg_press_dropped);
	RUN(test_pagebg_two_views);
	RUN(test_pagebg_poster);
	RUN(test_pagebg_poster_ink_ends);
	RUN(test_pagebg_wall_cells);
	RUN(test_pagebg_wall);
	RUN(test_wallhdr_color);
}
