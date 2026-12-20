#include "src/ui/nplogic.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "src/core/lang.h"
#include "src/engine/playqueue.h"
#include "src/ui/palette.h"

/* np_accent's fallback for a cover with no colour of its own: the periwinkle that was the dark
 * accent when it was made, whatever accent is chosen now. */
#define NP_ACCENT 0x9C86FF

#define AUTOSCROLL_BAND 80
#define AUTOSCROLL_MAX 24

int np_luma(uint32_t rgb) {
	return (int)((30 * ((rgb >> 16) & 0xff) + 59 * ((rgb >> 8) & 0xff) + 11 * (rgb & 0xff)) / 100);
}

/* Per channel, pct percent of `b`: (a * (100 - pct) + b * pct) / 100, truncating. */
static uint32_t mix(uint32_t a, uint32_t b, int pct) {
	uint32_t out = 0;
	for (int shift = 16; shift >= 0; shift -= 8) {
		uint32_t ca = (a >> shift) & 0xff, cb = (b >> shift) & 0xff;
		out |= ((ca * (uint32_t)(100 - pct) + cb * (uint32_t)pct) / 100) << shift;
	}
	return out;
}

uint32_t np_accent(uint32_t dominant) {
	if (dominant == 0) return NP_ACCENT;
	uint32_t c = dominant;
	for (int i = 0; i < 20 && np_luma(c) < 150; i++) c = mix(c, 0xffffff, 12);
	return c;
}

uint32_t np_tint(uint32_t dominant, appearance_t a) {
	uint32_t bg = palette_get(a, ACCENT_DEFAULT)->bg;
	if (dominant == 0) return bg;
	return mix(dominant, bg, a == APPEARANCE_LIGHT ? 70 : 55);
}

static double lin8(uint32_t c) { /* an 8-bit channel to linear light (WCAG) */
	double v = c / 255.0;
	return v <= 0.04045 ? v / 12.92 : pow((v + 0.055) / 1.055, 2.4);
}

static double lum8(uint32_t rgb) {
	return 0.2126 * lin8(rgb >> 16 & 255) + 0.7152 * lin8(rgb >> 8 & 255) + 0.0722 * lin8(rgb & 255);
}

/* rgb's channels each rounded to RGB565's level below (up false) or above: the two the dither shows. */
static uint32_t level565(uint32_t rgb, bool up) {
	uint32_t out = 0;
	for (int k = 0; k < 3; k++) {
		uint32_t c = rgb >> (16 - 8 * k) & 255, m = k == 1 ? 63 : 31, l = (c * m + (up ? 254 : 0)) / 255;
		out |= (l * 255 / m) << (16 - 8 * k);
	}
	return out;
}

/* A text colour's luminance as LVGL shows it: each channel cut to its RGB565 level below. */
static double text_lum(uint32_t rgb) {
	return lum8(level565(rgb, false));
}

/* The worst contrast of two text colours over c, shown dithered between its two RGB565 levels. */
static double worst_contrast(uint32_t c, uint32_t fg1, uint32_t fg2) {
	double worst = 99;
	for (int up = 0; up < 2; up++) {
		double bg = lum8(level565(c, up));
		for (int t = 0; t < 2; t++) {
			double fg = text_lum(t ? fg2 : fg1);
			double r = fg > bg ? (fg + 0.05) / (bg + 0.05) : (bg + 0.05) / (fg + 0.05);
			if (r < worst) worst = r;
		}
	}
	return worst;
}

/* np_tint moved toward black (dark) or white (light) until both text colours read over it. */
static uint32_t readable_tint(uint32_t dominant, appearance_t a, uint32_t fg1, uint32_t fg2) {
	uint32_t c = np_tint(dominant, a), away = a == APPEARANCE_LIGHT ? 0xffffff : 0x000000;
	for (int i = 0; i < 40 && worst_contrast(c, fg1, fg2) < NP_READABLE_CONTRAST; i++) c = mix(c, away, 6);
	return c;
}

uint32_t np_mini_tint(uint32_t dominant, appearance_t a) {
	const palette_t *p = palette_get(a, ACCENT_DEFAULT);
	return readable_tint(dominant, a, p->text, p->mini_line);
}

uint32_t np_page_tint(uint32_t dominant, appearance_t a) {
	const palette_t *p = palette_get(a, ACCENT_DEFAULT);
	return readable_tint(dominant, a, p->text, p->text_dim);
}

uint32_t np_player_tint(uint32_t dominant, appearance_t a) {
	const palette_t *p = palette_get(a, ACCENT_DEFAULT);
	return readable_tint(dominant, a, p->text, p->np_dim);
}

static void lum_bounds(appearance_t a, uint32_t dim, double *min_lum, double *max_lum) {
	const palette_t *p = palette_get(a, ACCENT_DEFAULT);
	double t = text_lum(p->text), d = text_lum(dim);
	*min_lum = 0;
	*max_lum = 1;
	if (a == APPEARANCE_LIGHT) *min_lum = NP_BLUR_CONTRAST * ((t > d ? t : d) + 0.05) - 0.05; /* dark text: the lighter */
	else *max_lum = ((t < d ? t : d) + 0.05) / NP_BLUR_CONTRAST - 0.05; /* light text: the darker */
}

void np_page_lum(appearance_t a, double *min_lum, double *max_lum) {
	lum_bounds(a, palette_get(a, ACCENT_DEFAULT)->text_dim, min_lum, max_lum);
}

void np_player_lum(appearance_t a, double *min_lum, double *max_lum) {
	lum_bounds(a, palette_get(a, ACCENT_DEFAULT)->np_dim, min_lum, max_lum);
}

double np_player_grey_lum(appearance_t a) {
	double lo, hi;
	np_page_lum(a, &lo, &hi);
	return a == APPEARANCE_LIGHT ? lo : 0;
}

/* Through (0, at[0]), (50, at[1]) and (100, at[2]); strength clamped to 0..100. */
static int keep_at(int strength, const int at[3]) {
	if (strength < 0) strength = 0;
	if (strength > 100) strength = 100;
	int i = strength > 50, t = strength - 50 * i;
	return at[i] + ((at[i + 1] - at[i]) * t + 25) / 50;
}

int np_blur_keep(int strength, appearance_t a) {
	static const int dark[3] = {10, NP_BLUR_KEEP_DARK, 85}, light[3] = {20, NP_BLUR_KEEP_LIGHT, 80};
	return keep_at(strength, a == APPEARANCE_LIGHT ? light : dark);
}

int np_player_keep(int strength, appearance_t a) {
	static const int light[3] = {40, 75, 95};
	return a == APPEARANCE_LIGHT ? keep_at(strength, light) : np_blur_keep(strength, a);
}

uint32_t np_rgb_mix(uint32_t a, uint32_t b, int pct) {
	return mix(a, b, pct);
}

np_bg_t np_bg_parse(const char *s) {
	if (s && strcmp(s, "blur") == 0) return NP_BG_BLUR;
	if (s && strcmp(s, "colour") == 0) return NP_BG_COLOUR;
	if (s && strcmp(s, "plain") == 0) return NP_BG_PLAIN;
	if (s && strcmp(s, "duotone") == 0) return NP_BG_DUOTONE;
	if (s && strcmp(s, "mesh") == 0) return NP_BG_MESH;
	return NP_BG_GRADIENT;
}

const char *np_bg_name(np_bg_t t) {
	static const char *const names[NP_BG_COUNT] = {"gradient", "blur", "colour", "plain", "duotone", "mesh"};
	return t >= 0 && t < NP_BG_COUNT ? names[t] : "gradient";
}

const char *np_bg_label(np_bg_t t) {
	static const char *const labels[NP_BG_COUNT] = {TR_MARK("Gradient"), TR_MARK("Blurred cover"), TR_MARK("Cover colour"), TR_MARK("Plain"), TR_MARK("Duotone"), TR_MARK("Mesh")};
	return t >= 0 && t < NP_BG_COUNT ? labels[t] : labels[0];
}

/* A pixel's value depends only on its row and its dither threshold, and a row
 * uses four thresholds (bayer[y & 3][x & 3]). So each row computes its four
 * RGB565 values (12 divisions) and fills the row from them: no division per pixel. */
void np_gradient_rows(uint16_t *px, int w, int h, int row0, int rows, uint32_t top, uint32_t bottom, int y0, int y1) {
	static const uint8_t bayer[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};
	static const int shifts[3] = {16, 8, 0};
	static const int maxv[3] = {31, 63, 31};
	if (row0 < 0) {
		rows += row0;
		row0 = 0;
	}
	if (rows > h - row0) rows = h - row0;
	if (rows <= 0) return;
	int64_t span = y1 - y0 > 0 ? y1 - y0 : 1;
	int64_t step = 255 * span * 32;
	for (int y = row0; y < row0 + rows; y++) {
		int64_t d = y <= y0 ? 0 : y >= y1 ? span : y - y0; /* 0..span: from `top` to `bottom` */
		uint16_t val[4];
		for (int k = 0; k < 4; k++) {
			int thr = bayer[y & 3][k];
			uint32_t out[3];
			for (int c = 0; c < 3; c++) {
				int64_t a = (top >> shifts[c]) & 0xff, b = (bottom >> shifts[c]) & 0xff;
				/* The channel in 8-bit units times span; one output step is 255 * span / maxv
				 * of those. The ordered-dither offset is (thr + 0.5) / 16 of a step. */
				int64_t v = (a * (span - d) + b * d) * maxv[c] * 32;
				int64_t q = (v + step * (2 * thr + 1) / 32) / step;
				out[c] = (uint32_t)(q > maxv[c] ? maxv[c] : q);
			}
			val[k] = (uint16_t)(out[0] << 11 | out[1] << 5 | out[2]);
		}
		uint16_t *row = px + (size_t)y * (size_t)w;
		for (int x = 0; x < w; x++) row[x] = val[x & 3];
	}
}

void np_gradient(uint16_t *px, int w, int h, uint32_t top, uint32_t bottom, int y0, int y1) {
	np_gradient_rows(px, w, h, 0, h, top, bottom, y0, y1);
}

#define BD_CELL 8 /* the blur's cell: the cover averaged over these squares */
#define BD_MAXN 64
#define BD_R 3 /* each box pass's reach, in cells */
#define BD_PASSES 3 /* one box shows its edges, three are near a Gaussian */

/* The cell (or the row of cells) under pixel p, in 1/256 cells: the cells' centres are at 3.5 + 8 i. */
static int bd_at(int p, int n) {
	int u = 32 * p - 112;
	return u < 0 ? 0 : u > (n - 1) * 256 ? (n - 1) * 256 : u;
}

/* One box pass along a line of n values stride apart, the end ones repeated past the ends. */
static void bd_box(uint32_t *p, int n, int stride) {
	uint32_t line[BD_MAXN], sum = 0;
	for (int i = 0; i < n; i++) line[i] = p[i * stride];
	for (int i = -BD_R; i <= BD_R; i++) sum += line[i < 0 ? 0 : i >= n ? n - 1 : i];
	for (int i = 0; i < n; i++) {
		p[i * stride] = (sum + BD_R) / (2 * BD_R + 1);
		int in = i + BD_R + 1, out = i - BD_R;
		sum += line[in >= n ? n - 1 : in];
		sum -= line[out < 0 ? 0 : out];
	}
}

/* The cells' averages (in 1/65535 of full scale), box passes over them, then bilinear back up, for about one multiply
 * per channel per pixel and step, with no division per pixel. */
bool np_backdrop(const uint16_t *src, uint16_t *dst, int size, int keep) {
	/* The 8x8 ordered dither: 64 parts of a level, so a slow dark ramp has no steps to see. */
	static const uint8_t bayer[8][8] = {
		{0, 32, 8, 40, 2, 34, 10, 42}, {48, 16, 56, 24, 50, 18, 58, 26},
		{12, 44, 4, 36, 14, 46, 6, 38}, {60, 28, 52, 20, 62, 30, 54, 22},
		{3, 35, 11, 43, 1, 33, 9, 41}, {51, 19, 59, 27, 49, 17, 57, 25},
		{15, 47, 7, 39, 13, 45, 5, 37}, {63, 31, 55, 23, 61, 29, 53, 21},
	};
	static const uint32_t full[3] = {31, 63, 31};
	int n = size / BD_CELL;
	if (n < 1 || n > BD_MAXN || n * BD_CELL != size) return false;
	const int row3 = n * 3;
	size_t cells = (size_t)n * (size_t)row3;
	uint32_t *cell = calloc(cells, sizeof *cell);
	if (!cell) return false;
	for (int y = 0; y < size; y++) {
		const uint16_t *row = src + (size_t)y * (size_t)size;
		uint32_t *c = cell + (y / BD_CELL) * row3;
		for (int x = 0; x < size; x++) {
			uint32_t *cc = c + (x / BD_CELL) * 3;
			cc[0] += row[x] >> 11;
			cc[1] += row[x] >> 5 & 63;
			cc[2] += row[x] & 31;
		}
	}
	for (size_t i = 0; i < cells; i++)
		cell[i] = cell[i] * 65535 / (full[i % 3] * BD_CELL * BD_CELL);
	for (int pass = 0; pass < BD_PASSES; pass++)
		for (int c = 0; c < 3; c++)
			for (int i = 0; i < n; i++) {
				bd_box(cell + i * row3 + c, n, 3);
				bd_box(cell + i * 3 + c, n, row3);
			}
	for (size_t i = 0; i < cells; i++) cell[i] = cell[i] * (uint32_t)keep / 256;
	uint32_t line[3 * BD_MAXN];
	for (int y = 0; y < size; y++) {
		int v = bd_at(y, n), i0 = v >> 8, i1 = i0 + 1 < n ? i0 + 1 : i0;
		uint32_t f = (uint32_t)(v & 255);
		const uint32_t *a = cell + i0 * row3, *b = cell + i1 * row3;
		for (int k = 0; k < row3; k++) line[k] = (a[k] * (256 - f) + b[k] * f) >> 8;
		uint16_t *row = dst + (size_t)y * (size_t)size;
		for (int x = 0; x < size; x++) {
			int u = bd_at(x, n), j0 = u >> 8, j1 = j0 + 1 < n ? j0 + 1 : j0;
			uint32_t g = (uint32_t)(u & 255), off = (2u * bayer[y & 7][x & 7] + 1) * 512, q[3];
			for (int c = 0; c < 3; c++) {
				uint32_t val = (line[j0 * 3 + c] * (256 - g) + line[j1 * 3 + c] * g) >> 8;
				q[c] = (val * full[c] + off) >> 16;
				if (q[c] > full[c]) q[c] = full[c];
			}
			row[x] = (uint16_t)(q[0] << 11 | q[1] << 5 | q[2]);
		}
	}
	free(cell);
	return true;
}

uint64_t np_seek_ms(int32_t x, int32_t bar_x, int32_t bar_w, uint64_t duration_ms) {
	if (duration_ms == 0 || bar_w <= 0) return 0;
	int32_t rel = x - bar_x;
	if (rel <= 0) return 0;
	if (rel >= bar_w) return duration_ms;
	return duration_ms * (uint64_t)rel / (uint64_t)bar_w;
}

int32_t np_seek_fill(uint64_t ms, uint64_t duration_ms, int32_t bar_w) {
	if (duration_ms == 0 || bar_w <= 0) return 0;
	if (ms >= duration_ms) return bar_w;
	return (int32_t)((uint64_t)bar_w * ms / duration_ms);
}

void np_format_label(char *out, size_t cap, const char *lib_fmt, uint32_t rate, uint8_t bits, bool dsd, bool dop) {
	if (cap == 0) return;
	if (lib_fmt && lib_fmt[0]) {
		snprintf(out, cap, "%s", lib_fmt);
		return;
	}
	if (dsd) { /* not the carrier's 24/176.4: the DSD rate is DoP's x 16 (lib_format's names) */
		uint32_t r = dop ? rate * 16 : 0;
		snprintf(out, cap, "%s", r == 2822400 ? "DSD64" : r == 5644800 ? "DSD128" : "DSD");
		return;
	}
	if (rate == 0 || bits == 0) {
		out[0] = '\0';
		return;
	}
	if (rate % 1000 == 0) {
		snprintf(out, cap, "%u/%u", (unsigned)bits, (unsigned)(rate / 1000));
	} else {
		unsigned tenths = (rate + 50) / 100; /* kHz to one decimal, rounded */
		snprintf(out, cap, "%u/%u.%u", (unsigned)bits, tenths / 10, tenths % 10);
	}
}

void np_badge_text(char *out, size_t cap, const char *label) {
	if (cap == 0) return;
	const char *sp = strchr(label, ' ');
	snprintf(out, cap, "%s", sp && sp[1] ? sp + 1 : label);
}

/* Appends " · 1 h 42 min" (" · 38 min" under an hour) to the n chars already in out: the minutes
 * rounded to the nearest, at least 1 when ms > 0. */
static void append_hours_minutes(char *out, size_t cap, int n, uint64_t ms) {
	if (n < 0 || (size_t)n >= cap) return;
	uint64_t min = (ms + 30000) / 60000;
	if (min == 0 && ms > 0) min = 1;
	int len = snprintf(out + n, cap - (size_t)n, " \xC2\xB7 ");
	if (len < 0 || (size_t)(n + len) >= cap) return;
	n += len;
	/* TR: hours then minutes after the "·", "1 h 42 min". */
	if (min >= 60) snprintf(out + n, cap - (size_t)n, tr("%1$d h %2$d min"), (int)(min / 60), (int)(min % 60));
	/* TR: minutes after the "·", "38 min". */
	else snprintf(out + n, cap - (size_t)n, tr("%d min"), (int)min);
}

size_t np_queue_remaining(size_t current, size_t count) {
	return current < count ? count - current - 1 : count;
}

void np_queue_line(char *out, size_t cap, size_t tracks, uint64_t total_ms, bool known) {
	if (cap == 0) return;
	int n = snprintf(out, cap, trn("%zu track", "%zu tracks", (long)tracks), tracks);
	if (known) append_hours_minutes(out, cap, n, total_ms);
}

const char *np_queue_last_text(int repeat, bool station) {
	if (station) return tr("Last station");
	if (repeat == REPEAT_ONE) return tr("Repeating this track");
	if (repeat == REPEAT_ALL) return tr("Repeats from the start");
	return tr("Last track");
}

void np_chapters_line(char *out, size_t cap, size_t chapters, uint64_t total_ms) {
	if (cap == 0) return;
	int n = snprintf(out, cap, "%zu", chapters);
	if (total_ms == 0 || n < 0 || (size_t)n >= cap) return;
	if (total_ms >= 59500) { /* 59.5 s rounds to a minute */
		append_hours_minutes(out, cap, n, total_ms);
		return;
	}
	uint64_t sec = (total_ms + 500) / 1000;
	int len = snprintf(out + n, cap - (size_t)n, " \xC2\xB7 ");
	if (len < 0 || (size_t)(n + len) >= cap) return;
	/* TR: seconds after the "·", "42 s". */
	snprintf(out + n + len, cap - (size_t)(n + len), tr("%d s"), (int)(sec ? sec : 1));
}

size_t np_drag_map(size_t i, size_t from, size_t to) {
	if (from < to) {
		if (i == to) return from;
		if (i >= from && i < to) return i + 1;
	} else if (from > to) {
		if (i == to) return from;
		if (i > to && i <= from) return i - 1;
	}
	return i;
}

size_t np_drop_slot(int32_t content_y, int32_t row_h, size_t n) {
	if (n == 0 || row_h <= 0 || content_y < 0) return 0;
	size_t slot = (size_t)(content_y / row_h);
	return slot > n - 1 ? n - 1 : slot;
}

int32_t np_autoscroll(int32_t y, int32_t top, int32_t bottom) {
	if (y < top + AUTOSCROLL_BAND) {
		int32_t depth = top + AUTOSCROLL_BAND - y;
		if (depth > AUTOSCROLL_BAND) depth = AUTOSCROLL_BAND;
		return -(AUTOSCROLL_MAX * depth / AUTOSCROLL_BAND);
	}
	if (y > bottom - AUTOSCROLL_BAND) {
		int32_t depth = y - (bottom - AUTOSCROLL_BAND);
		if (depth > AUTOSCROLL_BAND) depth = AUTOSCROLL_BAND;
		return AUTOSCROLL_MAX * depth / AUTOSCROLL_BAND;
	}
	return 0;
}

int32_t np_sheet_y(bool opening, int32_t dy, int32_t h) {
	int32_t y = opening ? h - dy : dy;
	return y < 0 ? 0 : y > h ? h : y;
}

static void khz(char *out, size_t cap, uint32_t rate) {
	unsigned tenths = (rate + 50) / 100;
	if (tenths % 10 == 0) snprintf(out, cap, "%u kHz", tenths / 10);
	else snprintf(out, cap, "%u.%u kHz", tenths / 10, tenths % 10);
}

/* Adds a row (label "" for a heading); nothing past cap. */
static size_t row(np_info_row_t *rows, size_t cap, size_t n, const char *label, const char *fmt, ...)
	__attribute__((format(printf, 5, 6)));
static size_t row(np_info_row_t *rows, size_t cap, size_t n, const char *label, const char *fmt, ...) {
	if (n >= cap) return n;
	snprintf(rows[n].label, sizeof rows[n].label, "%s", label);
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(rows[n].value, sizeof rows[n].value, fmt, ap);
	va_end(ap);
	return n + 1;
}

static void clock_text(char *out, size_t cap, uint64_t ms) {
	unsigned s = (unsigned)((ms + 500) / 1000);
	if (s >= 3600) snprintf(out, cap, "%u:%02u:%02u", s / 3600, s / 60 % 60, s % 60);
	else snprintf(out, cap, "%u:%02u", s / 60, s % 60);
}

size_t np_info_output(np_info_row_t *rows, size_t cap, size_t n, const ui_np_t *np) {
	char k[32];
	n = row(rows, cap, n, "", tr("PLAYBACK"));
	if (np->factor == 0) { /* bit_perfect and gain are not known yet */
		n = row(rows, cap, n, tr("Output"), tr("Not open yet"));
	} else if (np->codec && np->codec[0]) {
		/* TR: Info sheet, Output row; %s is the Bluetooth codec, "aptX HD". */
		n = row(rows, cap, n, tr("Output"), tr("Bluetooth %s"), np->codec);
	} else { /* the device, then what the sound goes through */
		n = row(rows, cap, n, tr("Output"), tr("Headphones"));
		if (np->dsd && np->dop) n = row(rows, cap, n, tr("Signal"), tr("DoP")); /* always bit-perfect */
		else if (np->dsd && np->bit_perfect) n = row(rows, cap, n, tr("Signal"), tr("DSD as PCM"));
		else if (np->dsd) n = row(rows, cap, n, tr("Signal"), tr("DSD as PCM, DSP gain %.1f dB"), (double)np->gain_db);
		else if (np->bit_perfect) n = row(rows, cap, n, tr("Signal"), tr("Bit-perfect"));
		else if (np->depth_bits) n = row(rows, cap, n, tr("Signal"), tr("Dithered to %u-bit"), (unsigned)np->depth_bits);
		else n = row(rows, cap, n, tr("Signal"), tr("DSP, gain %.1f dB"), (double)np->gain_db);
	}
	if (np->factor > 1) {
		khz(k, sizeof k, np->rate * np->factor);
		n = row(rows, cap, n, tr("Upsampling"), "%s", k);
	}
	if (np->eq && np->eq[0]) n = row(rows, cap, n, tr("Equalizer"), "%s", np->eq);
	return n;
}

/* The folder of path, under root when it is there ("Music/Artist/Album", "Card" for root itself). */
static void folder_text(char *out, size_t cap, const char *path, const char *root) {
	const char *slash = strrchr(path, '/');
	size_t end = slash ? (size_t)(slash - path) : 0;
	size_t rl = root ? strlen(root) : 0;
	while (rl > 0 && root[rl - 1] == '/') rl--;
	if (rl > 0 && end >= rl && strncmp(path, root, rl) == 0 && (end == rl || path[rl] == '/')) {
		if (end == rl) snprintf(out, cap, "%s", tr("Card"));
		else snprintf(out, cap, "%.*s", (int)(end - rl - 1), path + rl + 1);
	} else {
		snprintf(out, cap, "%.*s", (int)end, path);
	}
}

size_t np_info_file(np_info_row_t *rows, size_t cap, const char *path, const char *root, const media_tags_t *tags,
                    uint64_t file_bytes, const ui_np_t *np) {
	size_t n = 0;
	char k[32], folder[256];
	path = path ? path : "";
	folder_text(folder, sizeof folder, path, root);
	n = row(rows, cap, n, "", tr("FILE"));
	if (!tags) {
		const char *slash = strrchr(path, '/');
		n = row(rows, cap, n, tr("File"), "%s", slash ? slash + 1 : path);
		n = row(rows, cap, n, tr("Folder"), "%s", folder);
		return np_info_output(rows, cap, n, np);
	}
	if (tags->album[0]) n = row(rows, cap, n, tr("Album"), "%s", tags->album);
	khz(k, sizeof k, tags->rate);
	if (tags->bits) n = row(rows, cap, n, tr("Format"), tr("%s \xC2\xB7 %u bit \xC2\xB7 %s"), tags->codec, (unsigned)tags->bits, k);
	else n = row(rows, cap, n, tr("Format"), tr("%s \xC2\xB7 %u kbps \xC2\xB7 %s"), tags->codec, (unsigned)tags->kbps, k);
	if (tags->channels == 1) n = row(rows, cap, n, tr("Channels"), tr("Mono"));
	else if (tags->channels == 2) n = row(rows, cap, n, tr("Channels"), tr("Stereo"));
	else n = row(rows, cap, n, tr("Channels"), trn("%u channel", "%u channels", (long)tags->channels), (unsigned)tags->channels);
	clock_text(k, sizeof k, tags->duration_ms);
	n = row(rows, cap, n, tr("Length"), "%s", k);
	uint64_t tenths = (file_bytes + 50000) / 100000;
	n = row(rows, cap, n, tr("Size"), tr("%u.%u MB"), (unsigned)(tenths / 10), (unsigned)(tenths % 10));
	n = row(rows, cap, n, tr("Folder"), "%s", folder);
	n = np_info_output(rows, cap, n, np);
	if (np->replaygain == 0) return n;
	bool t = !isnan(tags->gain.track_db), a = !isnan(tags->gain.album_db);
	if (t && a) n = row(rows, cap, n, tr("ReplayGain"), tr("Track %.1f dB\nAlbum %.1f dB"), (double)tags->gain.track_db,
		(double)tags->gain.album_db);
	else if (t) n = row(rows, cap, n, tr("ReplayGain"), tr("Track %.1f dB"), (double)tags->gain.track_db);
	else if (a) n = row(rows, cap, n, tr("ReplayGain"), tr("Album %.1f dB"), (double)tags->gain.album_db);
	return n;
}

size_t np_info_stream(np_info_row_t *rows, size_t cap, const char *source, const char *album, const char *artist, const char *format,
                      uint64_t duration_ms, const ui_np_t *np) {
	size_t n = 0;
	char k[32];
	n = row(rows, cap, n, "", tr("STREAM"));
	n = row(rows, cap, n, tr("Source"), "%s", source);
	if (album && album[0]) n = row(rows, cap, n, tr("Album"), "%s", album);
	if (artist && artist[0]) n = row(rows, cap, n, tr("Artist"), "%s", artist);
	if (format && format[0]) n = row(rows, cap, n, tr("Format"), "%s", format);
	clock_text(k, sizeof k, duration_ms);
	n = row(rows, cap, n, tr("Length"), "%s", k);
	return np_info_output(rows, cap, n, np);
}

size_t np_info_station(np_info_row_t *rows, size_t cap, const char *name, const char *line, const ui_np_t *np) {
	size_t n = 0;
	n = row(rows, cap, n, "", tr("STREAM"));
	n = row(rows, cap, n, tr("Source"), tr("Radio"));
	if (name && name[0]) n = row(rows, cap, n, tr("Station"), "%s", name);
	if (line && line[0]) n = row(rows, cap, n, tr("Stream"), "%s", line);
	n = row(rows, cap, n, tr("Length"), tr("Live"));
	return np_info_output(rows, cap, n, np);
}

size_t np_up_next(size_t current, size_t count, int repeat) {
	if (count == 0 || current >= count) return SIZE_MAX;
	if (repeat == REPEAT_ONE) return current;
	if (current + 1 < count) return current + 1;
	return repeat == REPEAT_ALL ? 0 : SIZE_MAX;
}

size_t np_skip_to(size_t current, size_t count, int repeat, int dir, bool wrap) {
	if (current >= count || (wrap && count == 1)) return SIZE_MAX;
	bool round = wrap || repeat == REPEAT_ALL;
	if (dir > 0) return current + 1 < count ? current + 1 : round ? 0 : SIZE_MAX;
	return current > 0 ? current - 1 : round ? count - 1 : SIZE_MAX;
}

static uint32_t title_scroll_ms(int32_t dist) {
	return dist > 0 ? (uint32_t)dist * 1000 / NP_TITLE_SPEED : 0;
}

uint32_t np_title_round_ms(int32_t dist) {
	return 2 * NP_TITLE_WAIT_MS + title_scroll_ms(dist);
}

int32_t np_title_x(int32_t t, int32_t dist) {
	uint32_t ms = title_scroll_ms(dist);
	if (t < NP_TITLE_WAIT_MS || ms == 0) return 0;
	if (t >= NP_TITLE_WAIT_MS + (int32_t)ms) return -dist;
	return -(int32_t)((int64_t)(t - NP_TITLE_WAIT_MS) * dist / ms);
}

void np_up_next_text(char *out, size_t cap, const char *title, const char *artist) {
	if (!title) snprintf(out, cap, "%s", tr("End of queue"));
	else if (!artist || !*artist) snprintf(out, cap, "%s", title);
	else snprintf(out, cap, "%s \xC2\xB7 %s", title, artist);
}
