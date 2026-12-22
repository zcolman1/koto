#include "src/ui/pagebg.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "lvgl.h"
#include "lvgl_private.h" /* lv_cover_check_info_t */
#include "src/core/lang.h"
#include "src/core/prefs.h"
#include "src/ui/backdrop.h"
#include "src/ui/kit.h"
#include "src/ui/minibar.h"
#include "src/ui/nighttint.h"
#include "src/ui/nav.h"
#include "src/ui/npprof.h" /* np_look_t, np_sets: each look at its default settings */
#include "src/ui/statusbar.h"
#include "src/ui/style.h"
#include "src/ui/thumbs.h"

/* BAND: the rows a slice of a press's build upscales (and measures), and HOLD_PARTS the parts the small image is held
 * in: each slice well under a tenth of a millisecond on the host (2-3 ms at most on the R1). */
enum { THUMB = 160, BAND = 24, HOLD_PARTS = 4 };

/* The poster's rows: the whole cover down to POSTER_LEAD above the title, gone by POSTER_END. */
enum { POSTER_SRC = 400, POSTER_BAND = 12, POSTER_LEAD = 84, POSTER_END = 476 };
/* The wall's shade behind the bars: this much of the page's colour (of 1024) down to WALL_SHADE_FROM, gone by
 * WALL_SHADE_END. Its covers meet there, and are small enough for a title or a face to lie right behind Back. */
enum { WALL_SHADE = 640, WALL_SHADE_FROM = 60, WALL_SHADE_END = 190 };
/* The wall starts this far above the screen, so no edge between two rows of covers runs along the bars' text or the
 * page's name: they are at rows 60 (between the status bar and Back) and 220, and its foot, 380, is faded away. */
enum { WALL_UP = 100 };
_Static_assert(PAGEBG_WALL_SIDE * THUMB == PAGEBG_W && PAGEBG_WALL <= 16, "the wall's tiles are thumbnails as they are");
/* What the bars' text stands on, for its ink: how much of the cover (of 255) is bright right where the text is, by
 * bands of INK_BAND rows; a pixel counts in full from INK_WHITE, not at all to INK_BLACK and in part between, where
 * either ink reads. Dark text where most is bright and light where most is not, kept within INK_KEEP of half. Not the
 * average over a wider strip: a cover black and white in parts averages to a grey that is nowhere on it. The status
 * bar's two ends have one ink unless more than INK_SHARE of an end would be lost in it. */
enum { INK_BAND = 10, INK_BANDS = (POSTER_END + INK_BAND - 1) / INK_BAND, INK_BLACK = 110, INK_WHITE = 170, INK_KEEP = 14,
	INK_SHARE = 153 };
#define STATUS_TEXT_Y0 10 /* the rows of the status bar its text is in */
#define STATUS_TEXT_Y1 40
static const struct { int16_t x0, x1; } ink_at[PAGEBG_INKS] = {
	[PAGEBG_INK_LEFT] = {12, 132},     /* the time; Back */
	[PAGEBG_INK_RIGHT] = {300, 468},   /* the volume and the battery */
	[PAGEBG_INK_CORNER] = {424, 472},  /* a bar's button */
};

np_bg_t pagebg_bg_parse(const char *s) {
	if (s)
		for (int t = 0; t < NP_BG_COUNT; t++)
			if (strcmp(s, np_bg_name((np_bg_t)t)) == 0) return (np_bg_t)t;
	return NP_BG_GRADIENT;
}

pagebg_reach_t pagebg_reach_parse(const char *s) {
	return s && strcmp(s, "page") == 0 ? PAGEBG_REACH_PAGE : PAGEBG_REACH_HEADER;
}

const char *pagebg_reach_name(pagebg_reach_t r) {
	return r == PAGEBG_REACH_HEADER ? "header" : "page";
}

const char *pagebg_reach_label(pagebg_reach_t r) {
	return r == PAGEBG_REACH_HEADER ? TR_MARK("Header") : TR_MARK("Whole page");
}

np_bg_t pagebg_playlist_bg(void) {
	return pagebg_bg_parse(prefs_get("ui.playlists", np_bg_name(pagebg_bg())));
}

pagebg_reach_t pagebg_playlist_reach(void) {
	return pagebg_reach_parse(prefs_get("ui.playlists_reach", pagebg_reach_name(pagebg_reach())));
}

np_bg_t pagebg_bg(void) {
	return pagebg_bg_parse(prefs_get("ui.pages", "gradient"));
}

pagebg_reach_t pagebg_reach(void) {
	return pagebg_reach_parse(prefs_get("ui.pages_reach", "header"));
}

static uint16_t to565(uint32_t rgb) {
	return (uint16_t)(((rgb >> 8) & 0xF800) | ((rgb >> 5) & 0x07E0) | ((rgb >> 3) & 0x001F));
}

static bool cover_look(np_bg_t bg) {
	return bg == NP_BG_BLUR || bg == NP_BG_DUOTONE || bg == NP_BG_MESH;
}

/* ---- the paint: a small image, then its rows finished ---------------------------- */

/* What a paint is made of: the small image (the cover's look, or its colour's rows), and how each row of the upscale
 * is finished (the darkening or fade toward the page colour, the night tint) before its dither. A cover's small image
 * is made in steps: its planes (paint_planes), then held (paint_hold), a part at a time. */
typedef struct {
	backdrop_small_t small;
	int sh;
	bool cover; /* from the cover's thumbnail, with these; else the colour's rows, made by paint_begin */
	backdrop_kind_t kind;
	backdrop_tune_t tune;
	int keep;
	uint16_t toward;
	double lo, hi;
	uint16_t mix[PAGEBG_H]; /* of 1024, toward the page colour */
	backdrop_finish_t fin;
	backdrop_planes_t job; /* a build's planes, a part a slice */
} paint_t;

/* np_gradient's rows into the small image: top to row from, then to bottom over length rows, each small row the colour
 * at its centre's page row (bilinear between them: the same line, but for the corners, rounded over a few rows). */
static void gradient_small(paint_t *p, uint32_t top, uint32_t bottom, int from, int length) {
	static const int shifts[3] = {16, 8, 0}, maxv[3] = {31, 63, 31};
	p->sh = BACKDROP_SMALL_H;
	int64_t den = 2 * (int64_t)(length > 0 ? length : 1);
	for (int oy = 0; oy < p->sh; oy++) {
		int64_t t = (int64_t)(2 * oy + 1) * PAGEBG_H / p->sh - 1 - 2 * from; /* the centre's page row x 2 */
		if (t < 0) t = 0;
		if (t > den) t = den;
		for (int k = 0; k < 3; k++) {
			int64_t a = top >> shifts[k] & 0xff, b = bottom >> shifts[k] & 0xff;
			uint16_t v = (uint16_t)(((a * (den - t) + b * t) * maxv[k] * 64 + 255 * den / 2) / (255 * den));
			for (int ox = 0; ox < BACKDROP_SMALL_W; ox++) p->small.c[k][oy * BACKDROP_SMALL_W + ox] = v;
		}
	}
}

/* Each row's mix toward the page colour, in 1024ths: none above from, a ramp from from to end, all of it from end;
 * and darken, the whole page's darkening from PAGEBG_DARKEN_FROM. */
static void paint_mix(paint_t *p, int from, int end, bool darken) {
	for (int y = 0; y < PAGEBG_H; y++) {
		int32_t m = 0;
		if (y >= end) m = 1024;
		else if (y >= from) m = (y - from) * 1024 / (end - from);
		else if (darken && y >= PAGEBG_DARKEN_FROM)
			m = (y - PAGEBG_DARKEN_FROM) * PAGEBG_DARKEN_PCT * 1024 / (100 * (PAGEBG_H - 1 - PAGEBG_DARKEN_FROM));
		p->mix[y] = (uint16_t)m;
	}
}

/* A paint (pagebg_paint's arguments, a cover look's thumb160 only said to be there): its look, and the colour's rows
 * made (a gradient's full tint held to row hold_y); scale the night tint's (of 4096), solid the page colour as shown (tinted). False for nothing to paint. */
static bool paint_begin(paint_t *p, np_bg_t bg, pagebg_reach_t reach, int hold_y, int fade_y, bool thumb160,
	uint32_t dominant, uint32_t bg_rgb, appearance_t a, const uint32_t scale[3], uint16_t solid) {
	if (bg == NP_BG_PLAIN || (!thumb160 && dominant == 0)) return false;
	np_look_t look = {0};
	look.bg = bg;
	np_look_defaults(&look);
	p->cover = cover_look(bg) && thumb160;
	if (p->cover) {
		int strength = np_look_tune(&look, &p->kind, &p->tune);
		p->keep = np_blur_keep(strength, a);
		p->toward = to565(bg_rgb);
		np_page_lum(a, &p->lo, &p->hi);
		/* Header: a long fade into the page colour; whole page: darkened toward the bottom. */
		if (reach == PAGEBG_REACH_HEADER) paint_mix(p, fade_y - PAGEBG_FADE_LEN, fade_y, false);
		else paint_mix(p, PAGEBG_H, PAGEBG_H, true);
	} else {
		/* The tint is readable under the text (np_page_tint), so neither look needs darkening. */
		uint32_t tint = np_page_tint(dominant, a);
		if (bg == NP_BG_GRADIENT) { /* a ramp from the full tint at row 0 to the page colour, then the page colour */
			int end = reach == PAGEBG_REACH_HEADER ? fade_y : PAGEBG_GRAD_END;
			gradient_small(p, tint, bg_rgb, hold_y, end - hold_y);
			paint_mix(p, end, end, false);
		} else { /* flat: the header's ends sharp at fade_y (the page leaves its hairline out), the whole page's goes
			  * all the way down */
			gradient_small(p, tint, tint, 0, PAGEBG_H);
			if (reach == PAGEBG_REACH_HEADER) paint_mix(p, fade_y, fade_y, false);
			else paint_mix(p, PAGEBG_H, PAGEBG_H, false);
		}
	}
	uint16_t b = to565(bg_rgb);
	p->fin.mix = p->mix;
	p->fin.to[0] = (uint32_t)(b >> 11) << 6;
	p->fin.to[1] = (uint32_t)(b >> 5 & 63) << 6;
	p->fin.to[2] = (uint32_t)(b & 31) << 6;
	memcpy(p->fin.scale, scale, sizeof p->fin.scale);
	p->fin.solid = solid;
	return true;
}

/* A cover's planes from its 160 px thumbnail (nothing for the colour's rows). */
static void paint_planes(paint_t *p, const uint16_t *thumb160) {
	if (p->cover) p->sh = backdrop_page_planes(thumb160, THUMB, &p->small, PAGEBG_H, p->kind, &p->tune);
}

/* A cover's small rows y0..y1 held (its keep and the page's luminance bounds). */
static void paint_hold(paint_t *p, int y0, int y1) {
	if (p->cover) backdrop_page_hold(&p->small, y0, y1, p->keep, p->toward, p->lo, p->hi);
}

/* Rows row0 .. row0 + rows - 1 of the page. */
static void paint_rows(const paint_t *p, uint16_t *dst, int row0, int rows) {
	backdrop_upscale_finish(&p->small, p->sh, dst, PAGEBG_H, row0, rows, &p->fin);
}

bool pagebg_paint(uint16_t *dst, np_bg_t bg, pagebg_reach_t reach, int fade_y, const uint16_t *thumb160,
	uint32_t dominant, uint32_t bg_rgb, appearance_t a) {
	static const uint32_t untinted[3] = {4096, 4096, 4096};
	if (bg == NP_BG_PLAIN || (!thumb160 && dominant == 0)) return false;
	paint_t *p = malloc(sizeof *p);
	if (!p) return false;
	bool ok = paint_begin(p, bg, reach, 0, fade_y, thumb160 != NULL, dominant, bg_rgb, a, untinted, to565(bg_rgb));
	if (ok) {
		paint_planes(p, thumb160);
		paint_hold(p, 0, p->sh);
		paint_rows(p, dst, 0, PAGEBG_H);
	}
	free(p);
	return ok;
}

/* ---- the measure ------------------------------------------------------------------ */

/* WCAG luminance of the 32 and 64 levels, each weighted for its channel (0.2126, 0.7152, 0.0722) and scaled by
 * LUM_ONE: a pixel's luminance is the sum of its three, in integers (at most LUM_ONE + 2). */
#define LUM_ONE (1u << 24)
static uint32_t lum_r[32], lum_g[64], lum_b[32];

static double linear(double c) {
	return c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4);
}

static void lum_tables(void) {
	static bool made;
	if (made) return;
	for (int v = 0; v < 64; v++) {
		lum_g[v] = (uint32_t)lround(0.7152 * linear(v / 63.0) * LUM_ONE);
		if (v < 32) {
			lum_r[v] = (uint32_t)lround(0.2126 * linear(v / 31.0) * LUM_ONE);
			lum_b[v] = (uint32_t)lround(0.0722 * linear(v / 31.0) * LUM_ONE);
		}
	}
	made = true;
}

/* The channels' sums of 8-bit levels, the pixels counted and the brightest's luminance (x LUM_ONE), as rows add in. */
typedef struct {
	uint64_t r, g, b, n;
	uint32_t max;
} measure_t;

static void measure_rows(const uint16_t *px, int y0, int y1, measure_t *m) {
	lum_tables();
	for (int y = y0; y < y1; y++) {
		const uint16_t *row = px + (size_t)y * PAGEBG_W;
		uint32_t rr = 0, gg = 0, bb = 0, max = m->max; /* a row's sums: at most 480 x 255 */
		for (int x = 0; x < PAGEBG_W; x++) {
			uint32_t p = row[x], pr = p >> 11, pg = (p >> 5) & 63, pb5 = p & 31;
			rr += pr << 3 | pr >> 2;
			gg += pg << 2 | pg >> 4;
			bb += pb5 << 3 | pb5 >> 2;
			uint32_t l = lum_r[pr] + lum_g[pg] + lum_b[pb5];
			if (l > max) max = l;
		}
		m->r += rr;
		m->g += gg;
		m->b += bb;
		m->n += PAGEBG_W;
		m->max = max;
	}
}

static void measure_end(const measure_t *m, uint32_t *mean, double *max_lum) {
	*mean = m->n ? (uint32_t)((m->r / m->n) << 16 | (m->g / m->n) << 8 | (m->b / m->n)) : 0;
	*max_lum = (double)m->max / LUM_ONE;
}

void pagebg_measure(const uint16_t *px, int y0, int y1, uint32_t *mean, double *max_lum) {
	measure_t m = {0};
	measure_rows(px, y0, y1, &m);
	measure_end(&m, mean, max_lum);
}

/* ---- the builds ------------------------------------------------------------------------ */

/* What a buffer is built for: the cover, its colour and the fade row (the header reach's), and the prefs it is painted
 * under. */
typedef struct {
	char key[128];
	uint32_t dominant;
	np_bg_t bg;
	pagebg_reach_t reach;
	int fade_y, warmth;
	appearance_t a;
	int poster; /* a poster: the row its title starts at; 0 none */
	int end;    /* a poster: the row it is gone by, POSTER_END at most */
	bool shade; /* a poster: shaded behind the bars (WALL_SHADE) */
	pagebg_wall_t wall; /* a poster of several covers (n 0: of key's alone), key the first that is in */
} params_t;

/* The side of the square a poster is scaled from. */
static int poster_src(const params_t *p) {
	return p->wall.n ? PAGEBG_W : POSTER_SRC;
}

/* A build's phases: the thumbnail copied (a press may wait for it); the small image's planes, a part a slice (or the
 * colour's rows, made at once); held, in HOLD_PARTS; the rows, BAND a slice (a colour's all at once); the tint for text
 * over it; done. */
typedef enum { PH_COPY, PH_PLANES, PH_HOLD, PH_ROWS, PH_POSTER, PH_TINT, PH_DONE } phase_t;

/* One buffer. live: built, or being built, for p. made: done with a frame (done without one, nothing could be
 * painted). fresh: built and not yet shown, its line not logged. */
typedef struct {
	uint16_t *px, *thumb;
	uint16_t *big; /* a poster's cover, while it is painted */
	uint8_t bright[PAGEBG_INKS][INK_BANDS]; /* a poster's, for the bars' ink */
	paint_t *paint;
	params_t p;
	bool live, made, fresh, thumb_ok, big_ok;
	phase_t phase;
	int part; /* the phase's: the hold's part, or the next row */
	uint32_t mean, tint, serial;
	double max_lum; /* the brightest of the frame where text lies (rows 50..fade, or 50..799), WCAG */
	measure_t m;
	uint64_t press_us; /* the work done for it while a finger was down */
} slot_t;

/* PREP_US: a refresh's share of a press's build (one slice is 2-3 ms at most on the R1; its slide renders in 5-6 ms of
 * the 16). */
enum { SLOTS = 2, PREP_US = 4000 };
static slot_t slots[SLOTS];
static pagebg_view_t *views; /* the pages' (and the tests'), through next */
static slot_t *prep;               /* the press's build */
static lv_indev_t *prep_indev;
static lv_timer_t *prep_timer;
static uint32_t serials;

static uint64_t now_us(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
}

static pagebg_thumb_t thumb_get(const char *key, int size, uint16_t *px, bool now) {
	if (now) return thumbs_load_now(key, size, px) ? PAGEBG_THUMB_IN : PAGEBG_THUMB_NONE;
	if (thumbs_copy(key, size, px)) return PAGEBG_THUMB_IN;
	return thumbs_failed(key, size) ? PAGEBG_THUMB_NONE : PAGEBG_THUMB_COMING;
}

pagebg_thumb_t (*pagebg_thumb_fn)(const char *key, int size, uint16_t *px, bool now) = thumb_get;

static void params_now(params_t *p, bool playlist, const char *key, uint32_t dominant, int fade_y, int poster, int end,
	bool shade, const pagebg_wall_t *wall) {
	memset(p, 0, sizeof *p);
	snprintf(p->key, sizeof p->key, "%s", key);
	p->dominant = dominant;
	p->bg = playlist ? pagebg_playlist_bg() : pagebg_bg();
	p->reach = playlist ? pagebg_playlist_reach() : pagebg_reach();
	p->poster = poster;
	if (poster) {
		p->end = end < POSTER_END ? end : POSTER_END;
		if (wall && p->end > PAGEBG_W - WALL_UP) p->end = PAGEBG_W - WALL_UP;
		p->shade = shade;
		if (wall) {
			p->wall.n = wall->n;
			p->wall.in = wall->in;
			for (int k = 0; k < wall->n; k++) snprintf(p->wall.cover[k], sizeof p->wall.cover[k], "%s", wall->cover[k]);
		}
		p->reach = PAGEBG_REACH_HEADER;
		if (p->bg == NP_BG_PLAIN) p->bg = NP_BG_GRADIENT;
		if (!dominant) p->dominant = 0x303030;
	}
	p->fade_y = p->reach == PAGEBG_REACH_HEADER ? fade_y : 0; /* the whole page's has none */
	p->warmth = nighttint_warmth();
	p->a = style_appearance();
}

static bool same_params(const params_t *a, const params_t *b) {
	return a->dominant == b->dominant && a->bg == b->bg && a->reach == b->reach && a->fade_y == b->fade_y &&
		a->warmth == b->warmth && a->a == b->a && a->poster == b->poster && a->end == b->end &&
		a->shade == b->shade && strcmp(a->key, b->key) == 0 &&
		memcmp(&a->wall, &b->wall, sizeof a->wall) == 0; /* params_now cleared both whole */
}

/* The rows the mean and the brightest are of: from under the status bar to the header's fade, or to the bottom. */
static int measure_end_row(const slot_t *s) {
	int y1 = s->p.reach == PAGEBG_REACH_HEADER ? s->p.fade_y : PAGEBG_H;
	return y1 > PAGEBG_H ? PAGEBG_H : y1;
}

/* Rows y0..y1 of a colour's frame, each its first four pixels repeated (backdrop_upscale_flat): measured from those. */
static void measure_flat_rows(const uint16_t *px, int y0, int y1, measure_t *m) {
	lum_tables();
	for (int y = y0; y < y1; y++) {
		const uint16_t *row = px + (size_t)y * PAGEBG_W;
		uint32_t rr = 0, gg = 0, bb = 0;
		for (int x = 0; x < 4; x++) {
			uint32_t q = row[x], pr = q >> 11, pg = (q >> 5) & 63, pb5 = q & 31;
			rr += pr << 3 | pr >> 2;
			gg += pg << 2 | pg >> 4;
			bb += pb5 << 3 | pb5 >> 2;
			uint32_t l = lum_r[pr] + lum_g[pg] + lum_b[pb5];
			if (l > m->max) m->max = l;
		}
		m->r += rr * (PAGEBG_W / 4);
		m->g += gg * (PAGEBG_W / 4);
		m->b += bb * (PAGEBG_W / 4);
		m->n += PAGEBG_W;
	}
}

static void slot_buffers_free(slot_t *s) {
	free(s->px);
	free(s->thumb);
	free(s->big);
	free(s->paint);
	s->px = s->thumb = s->big = NULL;
	s->paint = NULL;
}

/* The slot empty, never under a status bar that still shows a slice of it (the mini player copies its corners). */
static void slot_free(slot_t *s) {
	const lv_image_dsc_t *bar = statusbar_page_image();
	if (bar && s->px && bar->data >= (const uint8_t *)s->px && bar->data < (const uint8_t *)(s->px + PAGEBG_W * PAGEBG_H))
		statusbar_set_page_image(NULL);
	slot_buffers_free(s);
	memset(s, 0, sizeof *s);
}

static void slot_begin(slot_t *s, const params_t *p) {
	free(s->big); /* a build dropped half way: another poster's may be larger */
	s->big = NULL;
	s->p = *p;
	s->live = true;
	s->made = s->thumb_ok = s->big_ok = false;
	s->fresh = true;
	s->phase = PH_COPY;
	s->part = 0;
	s->press_us = 0;
}

static bool slot_alloc(slot_t *s) {
	if (!s->px) s->px = malloc((size_t)PAGEBG_W * PAGEBG_H * sizeof *s->px);
	if (!s->thumb) s->thumb = malloc((size_t)THUMB * THUMB * sizeof *s->thumb);
	if (!s->paint) s->paint = malloc(sizeof *s->paint);
	size_t side = (size_t)poster_src(&s->p);
	if (s->p.poster && !s->big) s->big = malloc(side * side * sizeof *s->big);
	return s->px && s->thumb && s->paint && (!s->p.poster || s->big);
}

size_t pagebg_wall_cell(size_t cell, size_t n) {
	if (!n) return 0;
	/* A row's length of covers would stand in columns: each row starts one further on. */
	size_t shift = n == PAGEBG_WALL_SIDE, middle = PAGEBG_WALL_SIDE + shift; /* the middle row's first, for cover 0 */
	return (cell + shift * (cell / PAGEBG_WALL_SIDE) + n - middle % n) % n;
}

/* The wall's tiles into the slot, read now (no press begins one), and its look's thumbnail from the whole of it: a
 * pixel in three each way, for a look that blurs them anyway. */
static void wall_copy(slot_t *s) {
	const pagebg_wall_t *w = &s->p.wall;
	uint16_t flat = to565(style_rgb(ROLE_SURFACE));
	uint64_t t0 = now_us();
	for (size_t k = 0; k < w->n; k++) {
		/* s->thumb holds the tile meanwhile. */
		bool in = w->in >> k & 1 && pagebg_thumb_fn(w->cover[k], THUMB, s->thumb, true) == PAGEBG_THUMB_IN;
		s->big_ok |= in;
		for (size_t c = 0; c < PAGEBG_WALL; c++) {
			if (pagebg_wall_cell(c, w->n) != k) continue;
			uint16_t *to = s->big + (c / PAGEBG_WALL_SIDE * PAGEBG_W + c % PAGEBG_WALL_SIDE) * THUMB;
			for (int y = 0; y < THUMB; y++, to += PAGEBG_W) {
				if (in) memcpy(to, s->thumb + y * THUMB, THUMB * sizeof *to);
				else
					for (int x = 0; x < THUMB; x++) to[x] = flat;
			}
		}
	}
	if (s->big_ok && cover_look(s->p.bg)) {
		for (int y = 0; y < THUMB; y++)
			for (int x = 0; x < THUMB; x++)
				s->thumb[y * THUMB + x] = s->big[(y * PAGEBG_WALL_SIDE + 1) * PAGEBG_W + x * PAGEBG_WALL_SIDE + 1];
		s->thumb_ok = true;
	}
	printf("pagebg: wall of %d covers in %.1f ms\n", w->n, (double)(now_us() - t0) / 1000);
}

/* The cover's thumbnail into the slot: false while a press waits for it. At a show (now), one not in yet is read now. */
static bool slot_copy(slot_t *s, bool now) {
	s->thumb_ok = false;
	if (s->p.wall.n) {
		wall_copy(s);
		return true;
	}
	if (s->p.poster && s->p.key[0] && !s->big_ok) {
		pagebg_thumb_t big = pagebg_thumb_fn(s->p.key, POSTER_SRC, s->big, false);
		if (big == PAGEBG_THUMB_COMING) {
			if (!now) return false;
			uint64_t t0 = now_us();
			big = pagebg_thumb_fn(s->p.key, POSTER_SRC, s->big, true);
			printf("pagebg: poster cover loaded at show in %.1f ms\n", (double)(now_us() - t0) / 1000);
		}
		s->big_ok = big == PAGEBG_THUMB_IN;
	}
	if (!cover_look(s->p.bg) || !s->p.key[0]) return true;
	pagebg_thumb_t got = pagebg_thumb_fn(s->p.key, THUMB, s->thumb, false);
	if (got == PAGEBG_THUMB_COMING) {
		if (!now) return false;
		uint64_t t0 = now_us();
		got = pagebg_thumb_fn(s->p.key, THUMB, s->thumb, true);
		printf("pagebg: thumb loaded at show in %.1f ms\n", (double)(now_us() - t0) / 1000);
	}
	s->thumb_ok = got == PAGEBG_THUMB_IN;
	return true;
}

/* t of 1024 eased, flat at both ends. */
static uint32_t ease(int32_t t) {
	if (t <= 0) return 0;
	if (t >= 1024) return 1024;
	return (uint32_t)((int64_t)t * t * (3072 - 2 * t) >> 20);
}

/* Rows y0..y1 of the cover (side px square) scaled to PAGEBG_W and starting up rows above the screen, as it is but for its
 * fade from row fade0 to end over what px holds, and a wall's shade above: bilinear, dithered last. */
static void poster_rows(uint16_t *px, const uint16_t *src, int side, int up, int y0, int y1, int fade0, int end, bool shade,
	const backdrop_finish_t *fin) {
	/* Every row's thresholds have the same mean (to 3/32 of a level), which a 4 x 4 Bayer's do not: on a fade down the
	 * page those make rows lighter than the ones above them, lines across a plain cover. */
	static const uint8_t across[8] = {0, 4, 2, 6, 1, 5, 3, 7}, down[4] = {0, 2, 1, 3};
	static uint16_t cx[PAGEBG_W];
	static uint8_t cf[PAGEBG_W];
	static int c_side; /* the one they are of */
	if (c_side != side) {
		c_side = side;
		for (int x = 0; x < PAGEBG_W; x++) {
			int32_t u = (2 * x + 1) * side * 128 / PAGEBG_W - 128;
			if (u < 0) u = 0;
			cx[x] = (uint16_t)(u >> 8);
			cf[x] = (uint8_t)(u & 255);
		}
	}
	for (int y = y0; y < y1; y++) {
		int32_t v = (2 * (y + up) + 1) * side * 128 / PAGEBG_W - 128;
		if (v < 0) v = 0;
		int32_t sy = v >> 8, fy = v & 255;
		const uint16_t *r0 = src + (size_t)sy * side, *r1 = sy + 1 < side ? r0 + side : r0;
		uint32_t a = 1024 - ease((y - fade0) * 1024 / (end - fade0)), under = 1024 - a;
		uint32_t dim = shade ? WALL_SHADE * (1024 - ease((y - WALL_SHADE_FROM) * 1024 / (WALL_SHADE_END - WALL_SHADE_FROM))) >> 10 : 0;
		a = a * (1024 - dim) >> 10;
		uint32_t mul[3]; /* levels x 2^18, through the night tint */
		int32_t add[3];  /* the shade's: fin->to is levels x 2^6 */
		for (int k = 0; k < 3; k++) {
			mul[k] = a * fin->scale[k] >> 12;
			add[k] = (int32_t)((uint64_t)(fin->to[k] * dim << 2) * fin->scale[k] >> 12);
		}
		static int32_t lr[PAGEBG_W + 1], lg[PAGEBG_W + 1], lb[PAGEBG_W + 1];
		for (int x = 0; x < side; x++) {
			uint32_t p = r0[x], q = r1[x];
			lr[x] = (int32_t)(((p >> 11) * (uint32_t)(256 - fy) + (q >> 11) * (uint32_t)fy) * mul[0]);
			lg[x] = (int32_t)(((p >> 5 & 63) * (uint32_t)(256 - fy) + (q >> 5 & 63) * (uint32_t)fy) * mul[1]);
			lb[x] = (int32_t)(((p & 31) * (uint32_t)(256 - fy) + (q & 31) * (uint32_t)fy) * mul[2]);
		}
		lr[side] = lr[side - 1];
		lg[side] = lg[side - 1];
		lb[side] = lb[side - 1];
		uint16_t *d = px + (size_t)y * PAGEBG_W;
		for (int x = 0; x < PAGEBG_W; x++) {
			int32_t i = cx[x], f = cf[x], dz = (2 * (4 * across[(x + 3 * y) & 7] + down[y & 3]) + 1) << 12;
			int32_t r = lr[i] + ((lr[i + 1] - lr[i]) >> 8) * f + dz + add[0];
			int32_t g = lg[i] + ((lg[i + 1] - lg[i]) >> 8) * f + dz + add[1];
			int32_t b = lb[i] + ((lb[i + 1] - lb[i]) >> 8) * f + dz + add[2];
			if (under) {
				uint32_t u = d[x];
				r += (int32_t)((u >> 11) * under << 8);
				g += (int32_t)((u >> 5 & 63) * under << 8);
				b += (int32_t)((u & 31) * under << 8);
			}
			d[x] = (uint16_t)((r >> 18) << 11 | (g >> 18) << 5 | (b >> 18));
		}
	}
}

/* How much of the painted rows is bright under the bars' texts, by bands (a row in two, a pixel in two). */
static void poster_bright(slot_t *s) {
	for (int k = 0; k < PAGEBG_INKS; k++)
		for (int b = 0; b < INK_BANDS; b++) {
			uint32_t bright = 0, n = 0;
			for (int y = b * INK_BAND; y < (b + 1) * INK_BAND; y += 2) {
				const uint16_t *row = s->px + (size_t)y * PAGEBG_W;
				for (int x = ink_at[k].x0; x < ink_at[k].x1; x += 2, n++) {
					uint32_t p = row[x];
					int32_t level = (int32_t)(2 * ((p >> 11) << 3) + 5 * ((p >> 5 & 63) << 2) + ((p & 31) << 3)) / 8;
					bright += (uint32_t)(level < INK_BLACK ? 0 : level > INK_WHITE ? INK_WHITE - INK_BLACK : level - INK_BLACK);
				}
			}
			s->bright[k][b] = (uint8_t)(bright * 255 / ((INK_WHITE - INK_BLACK) * n));
		}
}

/* One slice of the slot's build. False when it did nothing (a press waiting for the thumbnail, or done). */
static bool slot_step(slot_t *s, bool now) {
	paint_t *p = s->paint;
	switch (s->phase) {
	case PH_COPY: {
		if (!slot_copy(s, now)) return false;
		uint32_t scale[3];
		nighttint_scales(scale);
		uint32_t bg_rgb = style_rgb(ROLE_BG);
		int hold_y = s->big_ok ? s->p.poster : 0;
		if (!paint_begin(p, s->p.bg, s->p.reach, hold_y, s->p.fade_y, s->thumb_ok, s->p.dominant, bg_rgb, s->p.a, scale,
				nighttint_px(bg_rgb))) {
			s->phase = PH_DONE; /* nothing to paint (no thumbnail, no colour): no frame, and no buffers kept */
			slot_buffers_free(s);
			return true;
		}
		memset(&s->m, 0, sizeof s->m);
		if (p->cover) p->sh = backdrop_planes_begin(&p->job, s->thumb, THUMB, backdrop_page_sh(PAGEBG_H), p->kind, &p->tune);
		s->phase = p->cover ? PH_PLANES : PH_ROWS; /* the colour's rows are made already */
		s->part = 0;
		return true;
	}
	case PH_PLANES:
		if (backdrop_planes_step(&p->job, p->small.c)) s->phase = PH_HOLD;
		return true;
	case PH_HOLD:
		paint_hold(p, s->part * p->sh / HOLD_PARTS, (s->part + 1) * p->sh / HOLD_PARTS);
		if (++s->part == HOLD_PARTS) s->phase = PH_ROWS, s->part = s->big_ok ? s->p.poster - POSTER_LEAD : 0; /* the cover hides those */
		return true;
	case PH_ROWS: {
		int y = s->part, rows = PAGEBG_H - y < BAND ? PAGEBG_H - y : BAND;
		if (!p->cover) /* each row one colour: all of them at once, measured from their four pixels */
			rows = PAGEBG_H - y;
		else if (p->mix[y] >= 1024) /* the page colour to the bottom: a fill, four bands a slice */
			rows = PAGEBG_H - y < 4 * BAND ? PAGEBG_H - y : 4 * BAND;
		if (p->cover) paint_rows(p, s->px, y, rows);
		else backdrop_upscale_flat(&p->small, p->sh, s->px, PAGEBG_H, y, rows, &p->fin);
		int top = s->big_ok ? s->p.end : KIT_STATUS_H; /* text over a poster has the page's own colours: no tint to measure for */
		int y0 = y > top ? y : top, y1 = measure_end_row(s);
		if (y1 > y + rows) y1 = y + rows;
		if (y1 > y0) (p->cover ? measure_rows : measure_flat_rows)(s->px, y0, y1, &s->m);
		s->part = y + rows;
		if (s->part >= PAGEBG_H) {
			measure_end(&s->m, &s->mean, &s->max_lum);
			s->phase = PH_TINT;
			if (s->big_ok) {
				s->phase = PH_POSTER;
				s->part = 0;
			}
		}
		return true;
	}
	case PH_POSTER: {
		int y = s->part, y1 = y + POSTER_BAND < s->p.end ? y + POSTER_BAND : s->p.end;
		poster_rows(s->px, s->big, poster_src(&s->p), s->p.wall.n ? WALL_UP : 0, y, y1, s->p.poster - POSTER_LEAD, s->p.end, s->p.shade, &p->fin);
		s->part = y1;
		if (y1 < s->p.end) return true;
		poster_bright(s);
		free(s->big);
		s->big = NULL;
		s->phase = PH_TINT;
		return true;
	}
	case PH_TINT: /* text over it: the cover's tint against the frame's brightest (none without a thumbnail) */
		s->tint = s->thumb_ok && !s->big_ok ? backdrop_tint_over(s->thumb, s->max_lum) | 0x1000000 : 0; /* bit 24: made */
		s->made = true;
		s->serial = ++serials;
		s->phase = PH_DONE;
		return true;
	case PH_DONE:
		break;
	}
	return false;
}

bool pagebg_cover_look(void) {
	return cover_look(pagebg_bg());
}

static bool will_paint(np_bg_t bg, const char *cover_key, uint32_t dominant) {
	return bg != NP_BG_PLAIN && (dominant != 0 || (cover_look(bg) && cover_key && cover_key[0]));
}

bool pagebg_will(const char *cover_key, uint32_t dominant) {
	return will_paint(pagebg_bg(), cover_key, dominant);
}

static bool held(const slot_t *s, const pagebg_view_t *except) {
	for (const pagebg_view_t *v = views; v; v = v->next)
		if (v != except && v->slot == (int)(s - slots)) return true;
	return false;
}

static slot_t *find(const params_t *p) {
	for (int i = 0; i < SLOTS; i++)
		if (slots[i].live && same_params(&slots[i].p, p)) return &slots[i];
	return NULL;
}

/* A slot to build in for v (NULL: none): its own, unless another page has it too, else one no page has (an empty one
 * first). A press's build in it is dropped. */
static slot_t *take(const pagebg_view_t *v) {
	slot_t *s = NULL;
	if (v && v->slot >= 0 && !held(&slots[v->slot], v)) s = &slots[v->slot];
	for (int i = 0; !s && i < SLOTS; i++)
		if (!slots[i].live && !held(&slots[i], NULL)) s = &slots[i];
	for (int i = 0; !s && i < SLOTS; i++)
		if (!held(&slots[i], NULL)) s = &slots[i];
	if (s && s == prep) prep = NULL;
	return s;
}

/* Every slot no page has and no press builds goes. Checked once the page change in hand is over (a hide comes before
 * the next page's show, which may want the buffer as it is). */
static bool check_queued;
static void check_unwanted(void *ud) {
	(void)ud;
	check_queued = false;
	for (int i = 0; i < SLOTS; i++)
		if (&slots[i] != prep && !held(&slots[i], NULL) && (slots[i].live || slots[i].px)) slot_free(&slots[i]);
}

static void queue_check(void) {
	if (check_queued) return;
	check_queued = true;
	if (lv_async_call(check_unwanted, NULL) != LV_RESULT_OK) check_unwanted(NULL); /* no memory to wait: now */
}

/* ---- the press ------------------------------------------------------------------------- */

/* A press waits PREP_WAIT_MS for its build: its first frames are the row's highlight and, if the finger moves, the
 * scroll's start, which a malloc of the 750 KB frame and the first slices would hold up. Most presses that scroll have
 * by then. What it asked for, until the build begins or the press turns out to be no tap. */
#define PREP_WAIT_MS 32
static struct {
	bool on;
	params_t p;
	uint32_t at; /* the press */
} prep_wait;

static void prep_end(void) {
	if (prep_timer) lv_timer_delete(prep_timer);
	prep_timer = NULL;
	prep_wait.on = false;
	prep = NULL;
	prep_indev = NULL;
	queue_check();
}

/* The build begun for p: in a slot of its own, or the one it has already. */
static void prep_begin(const params_t *p) {
	slot_t *s = find(p);
	if (s && s->phase == PH_DONE && held(s, NULL)) return; /* a page shows it: the next takes it as it is */
	if (!s) {
		s = take(NULL);
		if (!s) return;
		slot_begin(s, p);
		if (!slot_alloc(s)) {
			slot_free(s);
			return;
		}
	}
	if (prep && prep != s) queue_check(); /* an earlier press's, not taken */
	prep = s;
}

/* A refresh while the finger is down: the wait, then the build's slices until PREP_US has gone (the first always
 * runs). The finger lifted (the tap's page has taken the build, or none did), or a scroll or a page's drag begun: it
 * stops. */
static void prep_tick(lv_timer_t *t) {
	(void)t;
	if ((!prep && !prep_wait.on) || !prep_indev || lv_indev_get_state(prep_indev) != LV_INDEV_STATE_PRESSED ||
		lv_indev_get_scroll_obj(prep_indev) || nav_is_moving()) {
		prep_end();
		return;
	}
	if (prep_wait.on) {
		if (lv_tick_elaps(prep_wait.at) < PREP_WAIT_MS) return;
		prep_wait.on = false;
		prep_begin(&prep_wait.p);
		if (!prep) {
			prep_end();
			return;
		}
	}
	uint64_t t0 = now_us();
	while (now_us() - t0 < PREP_US && slot_step(prep, false)) {
	}
	prep->press_us += now_us() - t0;
}

static void prepare(const char *cover_key, uint32_t dominant, int fade_y, int poster) {
	if (!cover_key || !cover_key[0] || strlen(cover_key) >= sizeof prep->p.key) return;
	if (!poster && !cover_look(pagebg_bg())) return;
	params_t p;
	params_now(&p, false, cover_key, dominant, fade_y, poster, POSTER_END, false, NULL);
	prep_indev = lv_indev_active();
	if (prep_indev) {
		if (prep) queue_check(); /* an earlier press's, not taken */
		prep = NULL;
		prep_wait.on = true;
		prep_wait.p = p;
		prep_wait.at = lv_tick_get();
		if (pagebg_thumb_fn == thumb_get) { /* its file is read meanwhile, off this thread */
			if (cover_look(p.bg)) thumbs_prefetch(cover_key, THUMB);
			if (poster) thumbs_prefetch(cover_key, POSTER_SRC);
		}
	} else { /* no finger to wait for (a test's) */
		prep_wait.on = false;
		prep_begin(&p);
		if (!prep) return;
	}
	if (!prep_timer) prep_timer = lv_timer_create(prep_tick, LV_DEF_REFR_PERIOD, NULL);
}

void pagebg_prepare(const char *cover_key, uint32_t dominant, int fade_y) {
	prepare(cover_key, dominant, fade_y, 0);
}

void pagebg_prepare_poster(const char *cover_key, uint32_t dominant, int fade_y, int title_y) {
	prepare(cover_key, dominant, fade_y, title_y);
}

bool pagebg_preparing(void) {
	return prep != NULL || prep_wait.on;
}

bool pagebg_prepare_step(void) {
	return prep && slot_step(prep, false);
}

bool pagebg_held(void) {
	for (int i = 0; i < SLOTS; i++)
		if (slots[i].px || slots[i].thumb || slots[i].paint) return true;
	return false;
}

bool pagebg_settled(void) {
	/* A page that moves still binds or hides; a check for the buffers still to come may free one. */
	return !nav_is_moving() && !check_queued && !prep && !prep_wait.on;
}

/* ---- a page's view of it ---------------------------------------------------- */

/* The image is opaque: a redraw inside it starts there (the root's fill under it is not painted). */
static void on_view_cover(lv_event_t *e) {
	lv_cover_check_info_t *info = lv_event_get_param(e);
	lv_obj_t *img = lv_event_get_target_obj(e);
	if (info->res != LV_COVER_RES_MASKED && lv_area_is_in(info->area, &img->coords, 0)) info->res = LV_COVER_RES_COVER;
}

static void view_dsc(lv_image_dsc_t *d, const uint16_t *px, int h) {
	memset(d, 0, sizeof *d);
	d->header.magic = LV_IMAGE_HEADER_MAGIC;
	d->header.cf = LV_COLOR_FORMAT_RGB565;
	d->header.w = PAGEBG_W;
	d->header.h = (uint32_t)h;
	d->header.stride = PAGEBG_W * 2;
	d->data_size = (uint32_t)PAGEBG_W * (uint32_t)h * 2;
	d->data = (const uint8_t *)px;
}

void pagebg_view_create(pagebg_view_t *v, lv_obj_t *root) {
	bool listed = false;
	for (const pagebg_view_t *o = views; o; o = o->next) listed |= o == v;
	pagebg_view_t *next = listed ? v->next : views;
	memset(v, 0, sizeof *v);
	v->slot = -1;
	v->next = next;
	if (!listed) views = v;
	v->img = lv_image_create(root);
	lv_obj_remove_flag(v->img, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_pos(v->img, 0, 0);
	lv_obj_move_to_index(v->img, 0); /* behind the bar and the list */
	lv_obj_add_flag(v->img, LV_OBJ_FLAG_HIDDEN);
	lv_obj_add_event_cb(v->img, on_view_cover, LV_EVENT_COVER_CHECK, NULL);
}

/* The view's page is the one shown, or during a swipe the one it uncovers: the status bar and the mini player's corners
 * are its. Not the page swiped away, still nav_current until the commit: nav gave the bars to the other at the swipe's
 * start, and a bind of this one meanwhile (a cover read, a scan) would put back its slice and ink, which a commit then
 * leaves on the other page (dark text on a dark bar: no status bar). With no page registered (a unit test's bare
 * view), any. */
static bool view_on_top(const pagebg_view_t *v) {
	const nav_screen_t *cur = nav_current(), *pre = nav_preview();
	lv_obj_t *root = lv_obj_get_parent(v->img);
	if (pre) return pre->root == root;
	return !cur || cur->root == root;
}

/* How bright the poster is at a bar's text on screen rows y0..y1 (0-255), or -1: no poster there. */
static int32_t bright_at(const pagebg_view_t *v, pagebg_ink_t at, int y0, int y1) {
	const slot_t *s = v->px && v->slot >= 0 ? &slots[v->slot] : NULL;
	int32_t scroll = v->scroll > 0 ? v->scroll : 0;
	int b0 = (y0 + scroll) / INK_BAND, b1 = (y1 + scroll + INK_BAND - 1) / INK_BAND;
	if (!s || !s->made || !s->big_ok || b1 > INK_BANDS) return -1;
	int32_t sum = 0;
	for (int b = b0; b < b1; b++) sum += s->bright[at][b];
	return sum / (b1 - b0);
}

static bool page_light(const pagebg_view_t *v) {
	return slots[v->slot].p.a == APPEARANCE_DARK;
}

static bool was_light(const pagebg_view_t *v, style_ink_t was) {
	return was == INK_PAGE ? page_light(v) : was == INK_LIGHT;
}

static style_ink_t ink_of(const pagebg_view_t *v, bool light) {
	return light == page_light(v) ? INK_PAGE : light ? INK_LIGHT : INK_DARK;
}

style_ink_t pagebg_view_ink(const pagebg_view_t *v, pagebg_ink_t at, int y0, int y1, style_ink_t was) {
	int32_t bright = bright_at(v, at, y0, y1);
	if (bright < 0) return INK_PAGE; /* below the cover: the page's own */
	return ink_of(v, bright < 128 + (was_light(v, was) ? INK_KEEP : -INK_KEEP));
}

/* The status bar's two inks, one for both ends where it reads at both. */
static void status_ink(pagebg_view_t *v) {
	style_ink_t l = pagebg_view_ink(v, PAGEBG_INK_LEFT, STATUS_TEXT_Y0, STATUS_TEXT_Y1, v->ink);
	style_ink_t r = pagebg_view_ink(v, PAGEBG_INK_RIGHT, STATUS_TEXT_Y0, STATUS_TEXT_Y1, v->ink_right);
	if (l != r) {
		int32_t a = bright_at(v, PAGEBG_INK_LEFT, STATUS_TEXT_Y0, STATUS_TEXT_Y1);
		int32_t b = bright_at(v, PAGEBG_INK_RIGHT, STATUS_TEXT_Y0, STATUS_TEXT_Y1);
		int32_t lost_light = LV_MAX(a, b), lost_dark = 255 - LV_MIN(a, b); /* the worse end's, in either */
		if (LV_MIN(lost_light, lost_dark) <= INK_SHARE + (v->ink == v->ink_right ? INK_KEEP : -INK_KEEP) / 2)
			l = r = ink_of(v, lost_light <= lost_dark);
	}
	statusbar_set_ink(v->ink = l, v->ink_right = r);
}

static void view_place(pagebg_view_t *v, int32_t scroll) {
	if (v->reach != PAGEBG_REACH_HEADER || scroll < 0) scroll = 0;
	/* Header: past fade_y every row in view is the page colour, which the root and the bar have of their own. */
	bool past = scroll >= v->fade_y || scroll > PAGEBG_H - KIT_STATUS_H;
	if (past) {
		lv_obj_add_flag(v->img, LV_OBJ_FLAG_HIDDEN);
		if (view_on_top(v)) {
			statusbar_set_ink(v->ink = INK_PAGE, v->ink_right = INK_PAGE);
			statusbar_set_page_image(NULL);
		}
		return;
	}
	lv_obj_set_y(v->img, -scroll);
	if (lv_obj_has_flag(v->img, LV_OBJ_FLAG_HIDDEN)) {
		lv_obj_remove_flag(v->img, LV_OBJ_FLAG_HIDDEN);
		lv_obj_invalidate(v->img);
	}
	const uint16_t *slice = v->px + (size_t)scroll * PAGEBG_W;
	bool same = v->bar.data == (const uint8_t *)slice;
	if (!same) view_dsc(&v->bar, slice, KIT_STATUS_H); /* kept whole off top too: a swipe's split bar may show it */
	if (!view_on_top(v)) return; /* a page swiped or sliding away: the bars are the arriving page's */
	/* The mini player's top corners over the whole page's backdrop; the header's ends in the page colour there. */
	minibar_set_page_behind(v->reach == PAGEBG_REACH_PAGE ? v->px : NULL);
	status_ink(v);
	if (statusbar_page_image() == &v->bar && same) return; /* shows it already */
	statusbar_set_page_image(&v->bar);
}

/* The page shows its slot's frame, with its mean. The same frame as before redraws nothing. */
static void view_show(pagebg_view_t *v, const slot_t *s) {
	if (s->px != v->px || s->serial != v->serial) {
		v->px = s->px;
		view_dsc(&v->page, v->px + (size_t)KIT_STATUS_H * PAGEBG_W, PAGEBG_H - KIT_STATUS_H);
		lv_image_cache_drop(&v->page); /* the pixels may have changed under the same source */
		lv_image_set_src(v->img, &v->page);
		lv_obj_invalidate(v->img);
		v->bar.data = NULL; /* the status bar's slice is set again */
		v->serial = s->serial;
	}
	v->mean = s->mean | 0x010101; /* never 0, which means none */
	v->edge = s->p.reach == PAGEBG_REACH_HEADER && !(cover_look(s->p.bg) && s->thumb_ok) && s->p.bg != NP_BG_GRADIENT;
	view_place(v, v->scroll);
}

/* The page shows no backdrop and has no buffer (which goes, unless another page has it); bars: the status bar's slice
 * and the mini player's corners back to the page colour, if it showed them. */
static void view_drop(pagebg_view_t *v, bool bars) {
	bool was = v->px != NULL;
	lv_obj_add_flag(v->img, LV_OBJ_FLAG_HIDDEN);
	v->px = NULL;
	v->mean = 0;
	v->edge = false;
	if (v->slot >= 0) {
		v->slot = -1;
		queue_check();
	}
	if (!bars) return;
	if (statusbar_page_image() == &v->bar) {
		statusbar_set_page_image(NULL);
		statusbar_set_ink(v->ink = INK_PAGE, v->ink_right = INK_PAGE);
	}
	if (was) minibar_set_page_behind(NULL);
}

static bool view_bind(pagebg_view_t *v, bool playlist, const char *cover_key, uint32_t dominant, int fade_y, int32_t scroll,
	int poster, int end, bool shade, const pagebg_wall_t *wall) {
	/* A key too long to keep would never match the one kept: none (a thumbnail's key is 16 characters). */
	if (!cover_key || strlen(cover_key) >= sizeof slots[0].p.key) cover_key = "";
	v->fade_y = fade_y;
	v->scroll = scroll;
	if (!cover_key[0]) poster = 0;
	params_t p;
	params_now(&p, playlist, cover_key, dominant, fade_y, poster, end, shade, wall);
	v->reach = p.reach;
	v->will = poster || will_paint(p.bg, cover_key, dominant);
	if (!v->will) {
		view_drop(v, true);
		return false;
	}
	prep_wait.on = false; /* a tap shorter than the wait: the page builds all of it now */
	slot_t *s = find(&p);
	if (!s) {
		s = take(v);
		if (s) slot_begin(s, &p);
	}
	if (s && s->phase != PH_DONE && !slot_alloc(s)) {
		slot_free(s);
		s = NULL;
	}
	if (!s) { /* no memory */
		view_drop(v, true);
		v->will = false;
		return false;
	}
	if (s == prep) prep = NULL; /* the press's build is this page's now */
	if (v->slot != (int)(s - slots)) {
		if (v->slot >= 0) queue_check(); /* its old one may be no page's now */
		v->slot = (int)(s - slots);
	}
	uint64_t t0 = now_us();
	while (slot_step(s, true)) {
	}
	if (s->fresh) {
		s->fresh = false;
		if (s->made) {
			double show = (double)(now_us() - t0) / 1000, press = (double)s->press_us / 1000;
			printf("pagebg: built in %.1f ms (%.1f ms on press, %.1f ms at show)\n", press + show, press, show);
		}
	}
	if (!s->made) { /* nothing could be painted (no thumbnail, no colour) */
		view_drop(v, true);
		v->will = false;
		return false;
	}
	view_show(v, s);
	return true;
}

bool pagebg_view_bind(pagebg_view_t *v, const char *cover_key, uint32_t dominant, int fade_y, int32_t scroll) {
	return view_bind(v, false, cover_key, dominant, fade_y, scroll, 0, 0, false, NULL);
}

bool pagebg_view_bind_playlist(pagebg_view_t *v, const char *cover_key, uint32_t dominant, int fade_y, int32_t scroll) {
	return view_bind(v, true, cover_key, dominant, fade_y, scroll, 0, 0, false, NULL);
}

bool pagebg_view_bind_poster(pagebg_view_t *v, const char *cover_key, uint32_t dominant, int fade_y, int title_y,
	int32_t scroll) {
	return view_bind(v, false, cover_key, dominant, fade_y, scroll, title_y, POSTER_END, false, NULL);
}

bool pagebg_view_bind_wall(pagebg_view_t *v, const pagebg_wall_t *wall, uint32_t dominant, int fade_y, int title_y,
	int end_y, int32_t scroll) {
	const char *first = "";
	for (int k = wall->n; k-- > 0;)
		if (wall->in >> k & 1) first = wall->cover[k];
	/* No cover to show yet: a plain page, not the colour's look with nothing over it. */
	return view_bind(v, true, first, first[0] ? dominant : 0, fade_y, scroll, title_y, end_y, true,
		wall->n > 1 ? wall : NULL);
}

void pagebg_view_scroll(pagebg_view_t *v, int32_t scroll) {
	v->scroll = scroll;
	if (v->px && v->reach == PAGEBG_REACH_HEADER) view_place(v, scroll);
}

bool pagebg_view_edge(const pagebg_view_t *v) {
	return v->px && v->edge;
}

uint32_t pagebg_view_behind(const pagebg_view_t *v) {
	return v->px && v->reach == PAGEBG_REACH_PAGE ? v->mean : 0;
}

uint32_t pagebg_view_tint(const pagebg_view_t *v) {
	if (!v->px || v->slot < 0) return 0;
	const slot_t *s = &slots[v->slot];
	return s->thumb_ok ? s->tint : 0;
}

void pagebg_view_hide(pagebg_view_t *v) {
	v->will = false;
	view_drop(v, false); /* nav's page change drops the status bar's slice and the mini player's corners */
}
