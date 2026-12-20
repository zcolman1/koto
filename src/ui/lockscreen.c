#include "src/ui/lockscreen.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "src/core/lang.h"
#include "src/ui/fmt.h"
#include "src/ui/backdrop.h"
#include "src/ui/cpanel.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/gesture.h"
#include "src/ui/kit.h"
#include "src/ui/locklogic.h"
#include "src/ui/nav.h"
#include "src/ui/nighttint.h"
#include "src/ui/nowplaying.h"
#include "src/ui/nplogic.h"
#include "src/ui/npprof.h"
#include "src/ui/pxscale.h"
#include "src/ui/sheet.h"
#include "src/ui/style.h"
#include "src/ui/theme.h"
#include "src/ui/thumbs.h"
#include "src/ui/touch.h"
#include "src/ui/trackmeta.h"

#define W 480
#define H 800
#define SLIDE_MS 200 /* the Control Panel's: the whole height; shorter distances take less */
#define PULL_LOCK 24
#define PULL_COMMIT 267 /* a third of the height */
/* Or a quick flick up, however short: the Control Panel's speed (0.6 px/ms) over a longer minimum, as a stray brush
 * should not unlock. */
#define FLICK_MIN 96
#define FLICK_SPEED 600
/* The text over a blurred cover reads at this over its brightest (backdrop_set_ceiling); the margin over 4.5 is for
 * the upscale's dither, which can land a level above a bound (4.73 at worst for Now Playing's, swept). */
#define CEILING_CONTRAST 4.9f
#define DOT " \xC2\xB7 "

/* Board F: the clock and date at the top, the 400 px cover, its lines and the bar to swipe up from. The
 * lock covers the status bar, so the column has the screen: 58 px over the clock and between the progress line and
 * the bar, and about 42 over and under the cover (large_cover_y). */
#define L_CLOCK_PX 88
#define L_CLOCK_Y 58
#define DATE_GAP 8 /* under the clock */
#define COVER 400
#define COVER_X 40
#define COVER_Y 204 /* until the first bind: large_cover_y's, with the Light clock and a date */
#define TITLE_Y 638
#define TITLE_CAP_H 21 /* the headline font's capitals */
#define SUB_Y (TITLE_Y + 36)
#define LINE_Y (TITLE_Y + 84) /* the progress line */
#define LINE_H 4
/* The bar (iOS's home indicator, in its proportions): a third of the width, close to the bottom edge. */
#define BAR_W 164
#define BAR_H 6
#define BAR_Y (H - 10 - BAR_H)

#define AMPM_GAP 6
#define GRAD_TOP 25 /* Now Playing's: the gradient holds the cover's colour above this row */

static struct {
	bool ready, up;
	lv_obj_t *root, *bd_img;
	lv_obj_t *clock, *ampm, *date;
	lv_obj_t *large, *cover_box, *cover_img, *title, *sub, *line, *line_fill, *bar;
	uint16_t *cover_px; /* 400 x 400, only while the lock is up */
	lv_image_dsc_t cover_dsc;
	int32_t cover_y;
	bool cover_ok; /* cover_px holds the cover, its corners on what is behind them now */

	/* The backdrop: bd_img shows backdrop_get's pixels for bd_key while bd_on, made in the look bind_look chose; it is
	 * dark under the text. */
	lv_image_dsc_t bd_dsc;
	bool bd_on;
	char bd_key[17];
	backdrop_look_t look;
	float ceiling; /* the blur's, from bind_ceiling (0 before the first) */

	/* What shows (copied: ui_now_playing's strings are borrowed). */
	lock_prefs_t prefs;
	char time_text[64]; /* the status bar's: "" while the clock is not set or hidden */
	bool loaded;
	bool dac; /* a USB or Bluetooth DAC mode holds the sound: the loaded track is not what plays */
	char path[512], book[512], key[17], art_key[17];
	char title_text[512], sub_text[300]; /* a file name can be as long as the path */
	uint32_t dominant; /* the cover's colour (the library's), 0 for none: the gradient's and Cover colour's */
	uint64_t duration_ms, pos_ms;
	uint32_t tint; /* the cover tint of art_key, when tint_known */
	bool tint_known;
	uint32_t clock_rgb;
	bool dark; /* what is behind the text is dark (a blurred cover, or the dark appearance) */
	uint32_t painted[8]; /* paint's colours as last set (and the night tint): none is set again while they hold */
	int warmth; /* the night tint the covers and the backdrop were bound under */

	/* The swipe up (the Control Panel's push_up, from anywhere). */
	edgepull_t g;
	int32_t y;
	bool touching, swallow;
} ls;

/* ---- pixels ------------------------------------------------------------------ */

static void init_dsc(lv_image_dsc_t *d, const uint16_t *px, int w, int h) {
	memset(d, 0, sizeof *d);
	d->header.magic = LV_IMAGE_HEADER_MAGIC;
	d->header.cf = LV_COLOR_FORMAT_RGB565;
	d->header.w = (uint32_t)w;
	d->header.h = (uint32_t)h;
	d->header.stride = (uint32_t)w * 2;
	d->data_size = (uint32_t)w * (uint32_t)h * 2;
	d->data = (const uint8_t *)px;
}

static void show_image(lv_obj_t *img, lv_image_dsc_t *d, bool on) {
	if (on) {
		lv_image_cache_drop(d); /* the pixels changed under the same source */
		lv_image_set_src(img, d);
		lv_obj_remove_flag(img, LV_OBJ_FLAG_HIDDEN);
		lv_obj_invalidate(img);
	} else {
		lv_image_set_src(img, NULL);
		lv_obj_add_flag(img, LV_OBJ_FLAG_HIDDEN);
	}
}

static uint16_t to565(uint32_t rgb) {
	return lv_color_to_u16(lv_color_hex(rgb));
}

/* WCAG relative luminance of an RGB565 level: a table per channel width. */
static float lin5[32], lin6[64];

static float lin(float c) {
	return c <= 0.04045f ? c / 12.92f : powf((c + 0.055f) / 1.055f, 2.4f);
}

static float lum565(uint16_t c) {
	return 0.2126f * lin5[c >> 11] + 0.7152f * lin6[c >> 5 & 63] + 0.0722f * lin5[c & 31];
}

/* The colour behind a screen pixel: the backdrop there, or the plain background. For the corners baked into the
 * covers. */
static uint16_t behind(int32_t x, int32_t y) {
	if (!ls.bd_on) return nighttint_px(style_rgb(ROLE_BG));
	return ((const uint16_t *)ls.bd_dsc.data)[y * W + x];
}

/* A cover's place on the screen. */
typedef struct {
	int32_t x, y;
} cover_place_t;

static uint16_t cover_behind(int x, int y, void *ud) {
	const cover_place_t *p = ud;
	return behind(p->x + x, p->y + y);
}

/* ---- construction ---------------------------------------------------------- */

static lv_obj_t *box(lv_obj_t *parent, int32_t x, int32_t y, int32_t w, int32_t h) {
	lv_obj_t *o = lv_obj_create(parent);
	lv_obj_remove_style_all(o);
	lv_obj_set_pos(o, x, y);
	lv_obj_set_size(o, w, h);
	lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	return o;
}

/* A label as wide as its text. Its colour is local (paint): the lock's colours follow what is behind them. */
static lv_obj_t *label(lv_obj_t *parent, const lv_font_t *font) {
	lv_obj_t *l = lv_label_create(parent);
	lv_obj_set_style_text_font(l, font, 0);
	lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);
	lv_label_set_text(l, "");
	return l;
}

/* A one-line label w wide whose top is at (x, y), cut with "...". */
static lv_obj_t *line_label(lv_obj_t *parent, const lv_font_t *font, int32_t x, int32_t y, int32_t w) {
	lv_obj_t *l = label(parent, font);
	lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
	lv_obj_set_size(l, w, lv_font_get_line_height(font));
	lv_obj_set_pos(l, x, y);
	return l;
}

static lv_obj_t *image(lv_obj_t *parent) {
	lv_obj_t *img = lv_image_create(parent);
	lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_pos(img, 0, 0);
	lv_obj_add_flag(img, LV_OBJ_FLAG_HIDDEN);
	return img;
}

static void make_large(void) {
	ls.large = box(ls.root, 0, 0, W, H);
	ls.cover_y = COVER_Y;
	ls.cover_box = box(ls.large, COVER_X, COVER_Y, COVER, COVER);
	lv_obj_set_style_radius(ls.cover_box, KIT_R_COVER_L, 0);
	lv_obj_set_style_bg_opa(ls.cover_box, LV_OPA_COVER, 0);
	ls.cover_img = image(ls.cover_box);
	ls.title = line_label(ls.large, type_headline, COVER_X, TITLE_Y, COVER);
	ls.sub = line_label(ls.large, type_secondary, COVER_X, SUB_Y, COVER);
	ls.line = box(ls.large, COVER_X, LINE_Y, COVER, LINE_H);
	lv_obj_set_style_radius(ls.line, LINE_H / 2, 0);
	lv_obj_set_style_bg_opa(ls.line, LV_OPA_30, 0);
	ls.line_fill = box(ls.line, 0, 0, 0, LINE_H);
	lv_obj_set_style_radius(ls.line_fill, LINE_H / 2, 0);
	lv_obj_set_style_bg_opa(ls.line_fill, LV_OPA_COVER, 0);
}

/* The bar that says swipe up: on the root, so it shows with no track and in a DAC mode too (else, with the time not
 * shown, the lock is blank). */
static void make_bar(void) {
	ls.bar = box(ls.root, (W - BAR_W) / 2, BAR_Y, BAR_W, BAR_H);
	lv_obj_set_style_radius(ls.bar, BAR_H / 2, 0);
	lv_obj_set_style_bg_opa(ls.bar, LV_OPA_COVER, 0);
}

static void on_style(void);

/* The swipe up: past a third of the height, or a flick. */
static void reset_gesture(void) {
	edgepull_reset(&ls.g, INT32_MAX, PULL_LOCK, PULL_COMMIT);
	edgepull_set_flick(&ls.g, FLICK_MIN, FLICK_SPEED);
}

void lockscreen_create(lv_obj_t *parent) {
	for (int i = 0; i < 32; i++)
		lin5[i] = lin((float)i / 31);
	for (int i = 0; i < 64; i++)
		lin6[i] = lin((float)i / 63);

	/* Over the pages, Now Playing, the Control Panel and the status bar (moved to the front when it goes up),
	 * under the top layer's sheets and toast. Clickable: a press anywhere on it is its
	 * own, so nothing under it clicks. */
	ls.root = box(parent, 0, 0, W, H);
	lv_obj_set_style_bg_opa(ls.root, LV_OPA_COVER, 0);
	lv_obj_add_flag(ls.root, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_flag(ls.root, LV_OBJ_FLAG_HIDDEN);
	ls.bd_img = image(ls.root);
	ls.clock = label(ls.root, lock_font(LOCK_FONT_LIGHT));
	ls.ampm = label(ls.root, type_caption);
	ls.date = label(ls.root, type_body);
	make_large();
	make_bar();
	reset_gesture();
	style_listen(on_style);
	ls.ready = true;
}

/* ---- binding ----------------------------------------------------------------- */

static void set_text(lv_obj_t *l, const char *t) {
	const char *old = lv_label_get_text(l);
	if (!old || strcmp(old, t) != 0) lv_label_set_text(l, t);
}

static const char *base_name(const char *path) {
	const char *s = strrchr(path, '/');
	return s ? s + 1 : path;
}

/* 0 Sunday .. 6 Saturday, as tm_wday (Sakamoto's method). */
static int weekday(int y, int m, int d) {
	static const int t[] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
	if (m < 1 || m > 12 || y < 1) return 0;
	if (m < 3) y--;
	return (y + y / 4 - y / 100 + y / 400 + t[m - 1] + d) % 7;
}

/* The title and "artist · album" (a book: its title and author), the cover key and the cover's colour; none in a DAC
 * mode (the plain backdrop: backdrop_get("") frees the buffer). */
static void bind_meta(void) {
	ls.title_text[0] = ls.sub_text[0] = ls.key[0] = '\0';
	ls.dominant = 0;
	if (!ls.loaded || ls.dac) return;
	lib_track_t t;
	bool in_lib = ui_track_meta_art(ls.path, &t); /* the library or Spotify (a Spotify cover is asked for) */
	lib_book_t bk;
	library_t *lib = ui_library();
	bool is_bk = ls.book[0] && lib && library_book_by_key(lib, ls.book, &bk);
	char shown[256];
	const char *artist = is_bk ? fmt_shown_name(bk.author, shown, sizeof shown) : in_lib ? fmt_shown_name(t.artist, shown, sizeof shown) : "", *album = !is_bk && in_lib ? t.album : "";
	snprintf(ls.title_text, sizeof ls.title_text, "%s", is_bk ? bk.title : in_lib ? t.title : base_name(ls.path));
	snprintf(ls.sub_text, sizeof ls.sub_text, "%s%s%s", artist, artist[0] && album[0] ? DOT : "", album);
	snprintf(ls.key, sizeof ls.key, "%s", is_bk ? bk.cover : in_lib ? t.cover : "");
	ls.dominant = in_lib ? t.color : 0; /* Now Playing's */
}

/* The cover's corners are baked on what is behind them: anything that changes that bakes them again. */
static void corners_stale(void) {
	ls.cover_ok = false;
}

/* No image on the shared buffer: backdrop_get rebuilds it in place for another cover, and frees it for none. */
static void detach(void) {
	if (!ls.bd_on) return;
	show_image(ls.bd_img, &ls.bd_dsc, false);
	ls.bd_on = false;
	corners_stale();
}

static void backdrop_ready(void);

/* The background (lock_look_shown) as backdrop.c builds it, and the key it is built for: a cover style the cover's,
 * the gradient and Cover colour the cover's colour (the key "fill": the look holds the colours), as Now Playing paints
 * them in its dark appearance. Plain, and a style without its cover or colour, is the root's plain background: no
 * backdrop. False: no backdrop. */
static bool bind_look(const char **key) {
	np_look_t l;
	lock_look_shown(&l);
	backdrop_look_t b = BACKDROP_LOOK_NORMAL;
	bool cover = l.bg == NP_BG_BLUR || l.bg == NP_BG_DUOTONE || l.bg == NP_BG_MESH;
	bool colour = l.bg == NP_BG_GRADIENT || l.bg == NP_BG_COLOUR;
	if (cover && ls.key[0]) {
		int strength = np_look_tune(&l, &b.kind, &b.tune);
		b.keep_pct = np_blur_keep(strength, APPEARANCE_DARK); /* Normal: the lock's 45 */
		*key = ls.key;
	} else if (colour && ls.dominant) {
		uint32_t bg = style_rgb_dark(ROLE_BG), tint = np_page_tint(ls.dominant, APPEARANCE_DARK);
		b.rows = true;
		b.top = b.bottom = tint;
		b.y0 = 0;
		b.y1 = H;
		if (l.bg == NP_BG_GRADIENT) {
			int length = np_look_value(&l, NP_SET_GRAD_LENGTH);
			b.top = np_rgb_mix(bg, tint, np_look_value(&l, NP_SET_GRAD_STRENGTH));
			b.bottom = bg;
			b.y0 = GRAD_TOP;
			b.y1 = length ? length : H;
		}
		*key = "fill";
	} else {
		return false;
	}
	if (!backdrop_look_equal(&b, &ls.look)) ls.tint_known = false; /* chosen against the frame it reads over */
	ls.look = b;
	backdrop_set_look(&b);
	return true;
}

/* The background once it is built; the plain backdrop (the root's background) until then, and with none. */
static void bind_backdrop(void) {
	const char *key = "";
	bind_look(&key);
	if (strcmp(ls.bd_key, key) != 0) { /* another cover is asked for: its build writes over the buffer */
		detach();
		snprintf(ls.bd_key, sizeof ls.bd_key, "%s", key);
	}
	const uint16_t *px = NULL;
	if (!backdrop_get(key, &px, backdrop_ready)) { /* "" releases the buffer: nothing shows it by now */
		detach();
		return;
	}
	if (ls.bd_on && ls.bd_dsc.data == (const uint8_t *)px) return;
	init_dsc(&ls.bd_dsc, px, W, H);
	show_image(ls.bd_img, &ls.bd_dsc, true);
	ls.bd_on = true;
	corners_stale();
}

/* The cover tint, from a transient copy of the 160 px thumb. A thumb not in the cache is queued: the art_ready
 * refresh comes back here. */
static void bind_thumb160(void) {
	if (strcmp(ls.art_key, ls.key) != 0) {
		snprintf(ls.art_key, sizeof ls.art_key, "%s", ls.key);
		ls.tint_known = false;
		corners_stale();
	}
	if (!ls.key[0] || ls.tint_known) return;
	uint16_t *t = malloc((size_t)160 * 160 * sizeof *t);
	if (t && thumbs_copy(ls.key, 160, t)) {
		ls.tint = backdrop_tint(t);
		ls.tint_known = true;
	}
	free(t);
}

/* The clock's colour (lock.colour) and whether the text is on a dark background. A light plain backdrop takes
 * the appearance's text colours: white or a pale tint would not read on it. */
static void bind_colours(void) {
	ls.dark = ls.bd_on || style_appearance() == APPEARANCE_DARK;
	if (!ls.dark) ls.clock_rgb = style_rgb(ls.prefs.colour == LOCK_COLOUR_ACCENT ? ROLE_ACCENT : ROLE_TEXT);
	else if (ls.prefs.colour == LOCK_COLOUR_ACCENT) ls.clock_rgb = style_rgb_dark(ROLE_ACCENT);
	else if (ls.prefs.colour == LOCK_COLOUR_TINT && ls.key[0] && ls.tint_known) ls.clock_rgb = ls.tint;
	else ls.clock_rgb = 0xFFFFFF; /* white, and the tint with no cover */
}

/* The brightest the background may be: the clock and date and the dim lines read over all of it at CEILING_CONTRAST,
 * each colour as LVGL shows it (RGB565), with nothing laid under the text. A tint clock is chosen to read over it
 * (backdrop_tint); an accent one is a fixed colour, so the background holds darker for a dark accent. The title is
 * white. */
static void bind_ceiling(void) {
	float least = lum565(to565(style_rgb_dark(ROLE_TEXT_DIM)));
	if (ls.prefs.colour == LOCK_COLOUR_ACCENT) {
		float a = lum565(to565(style_rgb_dark(ROLE_ACCENT)));
		if (a < least) least = a;
	}
	float ceiling = (least + 0.05f) / CEILING_CONTRAST - 0.05f;
	if (ceiling == ls.ceiling) return;
	ls.ceiling = ceiling;
	backdrop_set_ceiling(ceiling);
	ls.tint_known = false; /* chosen against the old one */
}

static uint32_t rgb_of(role_t r) {
	return ls.dark ? style_rgb_dark(r) : style_rgb(r);
}

/* The cover, its corners rounded into what is behind them (once per change, not clipped every frame). */
static void bind_covers(void) {
	if (!ls.cover_ok && ls.key[0] && ls.cover_px) {
		ls.cover_ok = thumbs_copy(ls.key, COVER, ls.cover_px);
		if (ls.cover_ok) nighttint_buf(ls.cover_px, COVER, COVER, COVER);
		cover_place_t place = {COVER_X, ls.cover_y};
		if (ls.cover_ok) pxscale_round_565_over(ls.cover_px, COVER, KIT_R_COVER_L, cover_behind, &place);
		show_image(ls.cover_img, &ls.cover_dsc, ls.cover_ok);
	}
	if (!ls.key[0]) {
		ls.cover_ok = false;
		show_image(ls.cover_img, &ls.cover_dsc, false);
	}
}

/* The clock and date as one block at lock.clock_pos, each line aligned in it; "AM" / "PM" a small label after
 * the digits (the clock fonts hold digits, ':' and A M P only). Hidden while the status bar has no time. */
static void bind_clock(void) {
	const ui_actions_t *a = ui_actions();
	lv_obj_t *parts[] = {ls.clock, ls.ampm, ls.date};
	ui_clock_t c = {0};
	bool show = ls.time_text[0] && a && a->get_clock;
	if (show) a->get_clock(&c);
	for (int i = 0; i < 3; i++)
		lv_obj_set_flag(parts[i], LV_OBJ_FLAG_HIDDEN, !show);
	if (!show) return;
	char hm[16], ap[64], date[96];
	lock_time_text(c.hour, c.minute, c.h24, hm, sizeof hm, ap, sizeof ap);
	lock_date_text(ls.prefs.date, c.year, c.month, c.day, weekday(c.year, c.month, c.day), date, sizeof date);
	const lv_font_t *font = lock_font(ls.prefs.font);
	if (lv_obj_get_style_text_font(ls.clock, 0) != font) lv_obj_set_style_text_font(ls.clock, font, 0);
	set_text(ls.clock, hm);
	set_text(ls.ampm, ap);
	set_text(ls.date, date);
	lv_obj_set_flag(ls.ampm, LV_OBJ_FLAG_HIDDEN, !ap[0]);
	lv_obj_set_flag(ls.date, LV_OBJ_FLAG_HIDDEN, !date[0]);

	lv_point_t hs, as = {0}, ds = {0};
	lv_text_get_size(&hs, hm, font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
	if (ap[0]) lv_text_get_size(&as, ap, type_caption, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
	if (date[0]) lv_text_get_size(&ds, date, type_body, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
	int32_t line_w = hs.x + (ap[0] ? AMPM_GAP + as.x : 0), block_w = line_w > ds.x ? line_w : ds.x;
	int32_t bx = lock_block_x(ls.prefs.pos, block_w);
	int32_t lx = bx, dx = bx; /* left */
	if (ls.prefs.pos == LOCK_POS_CENTRE) {
		lx = bx + (block_w - line_w) / 2;
		dx = bx + (block_w - ds.x) / 2;
	} else if (ls.prefs.pos == LOCK_POS_RIGHT) {
		lx = bx + block_w - line_w;
		dx = bx + block_w - ds.x;
	}
	lv_obj_set_pos(ls.clock, lx, L_CLOCK_Y);
	/* "PM" on the digits' baseline */
	int32_t base = L_CLOCK_Y + font->line_height - font->base_line;
	lv_obj_set_pos(ls.ampm, lx + hs.x + AMPM_GAP, base - (type_caption->line_height - type_caption->base_line));
	lv_obj_set_pos(ls.date, dx, L_CLOCK_Y + font->line_height + DATE_GAP);
}

static void paint_progress(void) {
	int32_t w = np_seek_fill(ls.pos_ms, ls.duration_ms, COVER);
	if (lv_obj_get_width(ls.line_fill) != w) lv_obj_set_width(ls.line_fill, w);
}

/* The cover, centred between the date's baseline (the clock's with no date) and the tops of the title's capitals.
 * The clock font's height moves the date, and bind_clock places it from the same sum. */
static int32_t large_cover_y(void) {
	const lv_font_t *font = lock_font(ls.prefs.font);
	int32_t above = L_CLOCK_Y + font->line_height - font->base_line;
	if (ls.prefs.date != LOCK_DATE_NONE) above = L_CLOCK_Y + font->line_height + DATE_GAP + type_body->line_height - type_body->base_line;
	int32_t below = TITLE_Y + type_headline->line_height - type_headline->base_line - TITLE_CAP_H;
	return (above + below - COVER) / 2;
}

static void bind_large(void) {
	int32_t y = large_cover_y();
	if (y != ls.cover_y) {
		ls.cover_y = y;
		lv_obj_set_y(ls.cover_box, y);
		corners_stale(); /* what is behind its corners moved */
	}
	set_text(ls.title, ls.title_text);
	set_text(ls.sub, ls.sub_text);
	lv_obj_set_flag(ls.sub, LV_OBJ_FLAG_HIDDEN, !ls.sub_text[0]);
}

static void text_colour(lv_obj_t *l, uint32_t rgb) {
	lv_obj_set_style_text_color(l, nighttint_color(rgb), 0);
}

static void bg_colour(lv_obj_t *o, uint32_t rgb) {
	lv_obj_set_style_bg_color(o, nighttint_color(rgb), 0);
}

/* Every colour is local and set here: what is behind the text (a dark background or the plain backdrop) decides
 * the set (rgb_of), and lock.colour the clock's. */
static void paint(void) {
	uint32_t text = rgb_of(ROLE_TEXT), dim = rgb_of(ROLE_TEXT_DIM);
	uint32_t now[8] = {1u << 24 | style_rgb(ROLE_BG), ls.clock_rgb, text, dim, rgb_of(ROLE_PRESSED), rgb_of(ROLE_BG),
	                   ls.bd_on, (uint32_t)nighttint_warmth()};
	if (memcmp(now, ls.painted, sizeof now) == 0) return;
	memcpy(ls.painted, now, sizeof now);
	bg_colour(ls.root, style_rgb(ROLE_BG));
	text_colour(ls.clock, ls.clock_rgb);
	text_colour(ls.ampm, ls.clock_rgb);
	text_colour(ls.date, ls.clock_rgb);
	bg_colour(ls.cover_box, rgb_of(ROLE_PRESSED)); /* Now Playing's placeholder, under the cover */
	text_colour(ls.title, text);
	text_colour(ls.sub, dim);
	bg_colour(ls.line, text);
	bg_colour(ls.line_fill, text);
	bg_colour(ls.bar, text);
}

/* A DAC mode on or on its way: the loaded track stays paused under it (player_release_for_dac), and the lock
 * gives way as the mini player and Now Playing do (dac_bar_sync). */
static bool dac_holds(void) {
	const ui_actions_t *a = ui_actions();
	ui_dac_state_t dac = {0};
	ui_btdac_state_t bt = {0};
	if (a && a->dac_state) a->dac_state(&dac);
	if (a && a->btdac_state) a->btdac_state(&bt);
	return dac.on || dac.starting || bt.on || bt.starting;
}

/* Everything again, from what was last heard; each part changes only what moved. */
static void bind(void) {
	if (ls.warmth != nighttint_warmth()) { /* a new night tint: the cover is made again under it, and the background
						 * is tinted again under the old one, which shows until backdrop_ready */
		ls.warmth = nighttint_warmth();
		corners_stale();
	}
	lock_prefs_read(&ls.prefs);
	ls.dac = dac_holds();
	/* No track (or a DAC mode's sound): the clock and date, and the bar. */
	lv_obj_set_flag(ls.large, LV_OBJ_FLAG_HIDDEN, !(ls.loaded && !ls.dac));
	bind_meta();
	bind_ceiling();
	bind_backdrop();
	bind_large();
	bind_thumb160();
	bind_colours();
	bind_clock();
	bind_covers();
	paint_progress();
	paint();
}

static void backdrop_ready(void) {
	if (!ls.up) return;
	if (ls.bd_on) { /* tinted again in place: the image redraws, the corners bake on it again */
		lv_obj_invalidate(ls.bd_img);
		corners_stale();
	}
	bind(); /* the blur is built: it replaces the plain backdrop */
}

static void on_style(void) {
	if (ls.up) bind();
}

/* ---- up, down and the swipe ------------------------------------------------------ */

static void set_y(void *var, int32_t v) {
	(void)var;
	ls.y = v;
	lv_obj_set_y(ls.root, v);
}

static void hide(void) {
	lv_anim_delete(&ls, set_y);
	ls.up = false;
	lv_obj_add_flag(ls.root, LV_OBJ_FLAG_HIDDEN);
	set_y(&ls, 0);
	lockscreen_release_backdrop(); /* the image first, then the 768 KB: the next raise builds it again */
	show_image(ls.cover_img, &ls.cover_dsc, false);
	free(ls.cover_px);
	ls.cover_px = NULL;
	ls.cover_ok = false;
	const ui_actions_t *a = ui_actions();
	if (a && a->positions) a->positions(nowplaying_is_open()); /* the fast rate was the lock's progress line's */
}

static void slide_done(lv_anim_t *a) {
	(void)a;
	if (ls.y <= -H) hide();
}

/* Ease-out, in proportion to the distance: the Control Panel's settle. */
static void slide(int32_t to) {
	int32_t from = ls.y;
	lv_anim_delete(&ls, set_y);
	uint32_t ms = (uint32_t)abs(to - from) * SLIDE_MS / H;
	if (ms == 0) {
		set_y(&ls, to);
		slide_done(NULL);
		return;
	}
	lv_anim_t a;
	lv_anim_init(&a);
	lv_anim_set_var(&a, &ls);
	lv_anim_set_exec_cb(&a, set_y);
	lv_anim_set_values(&a, from, to);
	lv_anim_set_duration(&a, ms);
	lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
	lv_anim_set_completed_cb(&a, slide_done);
	a.act_time = 16; /* a refresh: the next frame already moves, rather than showing the start again */
	lv_anim_start(&a);
}

/* As cpanel.c's: LVGL drops the press under the finger, so nothing on the lock (the play button) or under it
 * clicks. Outside a pointer read (a raise from a key) the pointer is looked up. */
static void drop_press(void) {
	lv_indev_t *pointer = lv_indev_active();
	for (lv_indev_t *i = lv_indev_get_next(NULL); i && !pointer; i = lv_indev_get_next(i))
		if (lv_indev_get_type(i) == LV_INDEV_TYPE_POINTER) pointer = i;
	if (pointer) {
		lv_indev_reset(pointer, NULL);
		lv_indev_wait_release(pointer);
	}
}

/* The gesture forgets the touch: a touch held through this is nobody's, to its release. */
static void forget(void) {
	reset_gesture();
	ls.swallow = ls.touching;
}

/* Up over everything (lock.on, or a preview), the sheet (and a keyboard in it) and the Control Panel closed
 * first: the page, Now Playing and the Queue stay as they are under it. Already up: in place again (a slide
 * stopped), drawn again. */
static void show(bool preview) {
	lock_prefs_read(&ls.prefs);
	if (!preview && !ls.prefs.on) return;
	/* A finger on the glass at the raise (a key, the timeout): from here every reading is the lock's, so the layers
	 * under it hear that touch end now, before the panel and the sheet close (their forget would else swallow the
	 * first touch after unlocking). LVGL's press is dropped below (drop_press). */
	if (!ls.up && ls.touching) nav_cancel_touch();
	if (sheet_is_open()) sheet_close(); /* its fn hears -1, as for a tap outside */
	cpanel_close_now();
	bool was_up = ls.up;
	lv_anim_delete(&ls, set_y);
	set_y(&ls, 0);
	ls.up = true;
	if (!ls.cover_px) {
		ls.cover_px = malloc((size_t)COVER * COVER * sizeof *ls.cover_px); /* 320 KB: Large's cover, while up */
		if (ls.cover_px) init_dsc(&ls.cover_dsc, ls.cover_px, COVER, COVER);
		ls.cover_ok = false;
	}
	forget();
	if (ls.touching) drop_press();
	if (!was_up) {
		lv_obj_remove_flag(ls.root, LV_OBJ_FLAG_HIDDEN);
		lv_obj_move_foreground(ls.root); /* over Now Playing, the panel and the status bar */
	}
	bind();
}

void lockscreen_raise(void) {
	if (ls.ready) show(false);
}

void lockscreen_lock_now(void) {
	if (ls.ready) show(true); /* lock.on is for screen off only */
}

int32_t lockscreen_opaque_bottom(void) {
	return ls.up ? ls.y + H : -1;
}

bool lockscreen_is_up(void) {
	return ls.up;
}

void lockscreen_preview(void) {
	if (!ls.ready) return;
	show(true);
	const ui_actions_t *a = ui_actions();
	if (a && a->positions) a->positions(true); /* the screen is on: the progress line moves */
}

/* While up, every touch is the lock's: a swipe up anywhere lifts it with the finger and slides it away past a third
 * of its height or on a quick flick, else back. LVGL still has the press until the swipe locks: a tap lands on
 * the lock's root, which does nothing. A sheet over the lock (the power sheet) has the touch. */
bool lockscreen_touch(bool pressed, int32_t x, int32_t y, uint32_t now) {
	if (!ls.ready) return false;
	ls.touching = pressed;
	if (!ls.up) return false;
	if (sheet_is_open()) {
		reset_gesture();
		touch_set_gesture_active(false);
		if (ls.y != 0 && !lv_anim_get(&ls, set_y)) slide(0);
		ls.swallow = pressed; /* the rest of a touch that met the sheet is nobody's, though it closes */
		sheet_touch(pressed, x, y, now);
		return true;
	}
	if (ls.swallow || lv_anim_get(&ls, set_y)) { /* a slide finishes on its own */
		forget();
		ls.swallow = pressed;
		return true;
	}
	int32_t dy;
	switch (edgepull_feed(&ls.g, pressed, x, H - y, now, &dy)) {
	case SWIPE_BEGIN:
		drop_press();
		touch_set_gesture_active(true);
		lv_anim_delete(&ls, set_y);
		set_y(&ls, -dy);
		break;
	case SWIPE_MOVE:
		set_y(&ls, -(dy > H ? H : dy));
		break;
	case SWIPE_COMMIT: /* the distance, or a flick */
		slide(-H);
		break;
	case SWIPE_CANCEL:
		slide(0);
		break;
	default:
		break;
	}
	return true; /* nothing moves under it */
}

void lockscreen_refresh(void) {
	if (ls.ready && ls.up) bind();
}

void lockscreen_now_playing(const ui_np_t *np) {
	bool loaded = np->path && *np->path;
	if (!loaded) {
		ls.path[0] = '\0';
	} else {
		if (strcmp(ls.path, np->path) != 0) ls.pos_ms = 0;
		snprintf(ls.path, sizeof ls.path, "%s", np->path);
	}
	ls.loaded = loaded;
	snprintf(ls.book, sizeof ls.book, "%s", loaded && np->book ? np->book : "");
	ls.duration_ms = np->duration_ms;
	lockscreen_refresh();
}

void lockscreen_position(uint64_t ms) {
	ls.pos_ms = ms;
	if (ls.ready && ls.up) paint_progress();
}

void lockscreen_time(const char *text) {
	snprintf(ls.time_text, sizeof ls.time_text, "%s", text ? text : "");
	if (ls.ready && ls.up) bind_clock(); /* the minute tick: the clock, and at midnight the date */
}

lv_obj_t *lockscreen_root(void) {
	return ls.root;
}

void lockscreen_release_backdrop(void) {
	if (!ls.ready) return;
	detach(); /* nothing shows the buffer when it goes */
	ls.bd_key[0] = '\0';
	backdrop_release();
}

bool lockscreen_backdrop_shown(void) {
	return ls.up && ls.bd_on;
}
