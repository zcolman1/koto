#include "src/ui/minibar.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "src/core/lang.h"
#include "src/core/prefs.h"
#include "src/ui/backdrop.h"
#include "src/ui/fmt.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/kit.h"
#include "src/ui/nighttint.h"
#include "src/ui/nav.h"
#include "src/ui/nowplaying.h"
#include "src/ui/recapview.h"
#include "src/ui/scr_home.h"
#include "src/ui/nplogic.h"
#include "src/ui/npprof.h"
#include "src/ui/playicon.h"
#include "src/ui/pxscale.h"
#include "src/ui/sheet.h"
#include "src/ui/skipfx.h"
#include "src/ui/style.h"
#include "src/ui/swipe.h"
#include "src/ui/theme.h"
#include "src/ui/trackmeta.h"
#include "src/ui/thumbs.h"
#include "src/ui/touch.h"
#include "src/ui/ui.h"
#include "src/ui/uiidle.h"

/* In the bar's coordinates (spec 6.7). */
#define THUMB 64    /* the thumbnail read */
#define COVER 56    /* the cover drawn */
#define COVER_X 24
#define COVER_Y ((KIT_MINI_H - COVER) / 2)
#define TEXT_X 94
#define TEXT_W 294
#define TEXT_GAP 2  /* between the title and the line */
#define PLAY 72     /* the play/pause target */
#define PLAY_X 396
#define PLAY_Y ((KIT_MINI_H - PLAY) / 2)
#define STILL_MS 300 /* a cover out of sight is baked once the UI has been still this long */
#define NP_GRAD_TOP 25 /* Now Playing's (nowplaying.c): the gradient holds its top colour above this row */
#define NP_H 800       /* Now Playing's full height, so MINIBAR_SAME matches its top KIT_MINI_H rows */

static uint16_t thumb_px[THUMB * THUMB]; /* the cover as read: static, never freed */
static uint16_t cover_px[COVER * COVER]; /* as drawn: scaled, its corners rounded against what is behind it */
/* The blurred cover behind the bar, its top corners rounded at rest; KIT_R_MINI extra rows (clipped by mb.bar) so LVGL's
 * radius mask rounds only the top corners while riding over Now Playing. */
static uint16_t strip_px[KIT_MINI_W * (KIT_MINI_H + KIT_R_MINI)];
/* The strip's two top corner squares as made, before rounding (so they round again into another background), and
 * what is behind them over an album page's backdrop (minibar_set_page_behind): left, then right. */
enum { CORNER = KIT_R_MINI };
static uint16_t corner_src[2][CORNER * CORNER], behind_px[2][CORNER * CORNER];

static struct {
	lv_obj_t *bar, *card, *edge, *title, *line, *play, *img, *strip;
	playicon_t play_icon;
	role_t page_bg; /* the page's role under the bar's corners, from minibar_set_page_bg */
	lv_image_dsc_t dsc, strip_dsc;
	char key[17]; /* the cover wanted, "" for none */
	bool have;    /* thumb_px holds it */
	bool due;     /* the cover changed out of sight: not baked yet (cover_due, or minibar_uncover) */
	uint32_t color; /* the playing cover's dominant colour from the library, 0 unknown */
	char chapter[128]; /* a book's chapter title (minibar_chapter) */
	char book_key[512], book_title[128]; /* the last book looked up, so a chapter's update does not query */
	bool behind; /* behind_px holds the backdrop under the corners: the bar is clear, the strip rounded into it */
	bool active;     /* logically shown (a card or Spotify, not suppressed or under a keyboard) */
	bool riding;     /* riding on Now Playing's top edge during open/close (minibar_ride) */
	lv_opa_t ride_opa;
	int32_t ride_y, ride_dx;
	bool ride_cover;
	int32_t rest_index; /* mb.bar's child index on the screen at rest */
	bool suppressed; /* the USB DAC mode: hidden whatever is loaded */
	bool page_hidden; /* minibar_set_page_hidden */
	bool keyboard;   /* an on-screen keyboard is up: hidden too */
	swipe_t skip;    /* a sideways swipe on the bar: Next (finger moving left) or Previous (right) */
	bool skipping;   /* it locked: the lines follow the finger */
	bool down;       /* the last reading was a press */
	skipfx_t fx;     /* how the lines follow it */
} mb = {.page_bg = ROLE_BG, .ride_opa = LV_OPA_COVER};

static const char *base_name(const char *path) {
	const char *s = strrchr(path, '/');
	return s ? s + 1 : path;
}

static void on_play(lv_event_t *e) {
	(void)e;
	const ui_actions_t *a = ui_actions();
	if (a && a->playpause) a->playpause();
}

static void on_bar(lv_event_t *e) {
	(void)e;
	nowplaying_open();
}

minibar_style_t minibar_style_parse(const char *s) {
	if (s && strcmp(s, "same") == 0) return MINIBAR_SAME;
	if (s && strcmp(s, "colour") == 0) return MINIBAR_COLOUR;
	if (s && strcmp(s, "plain") == 0) return MINIBAR_PLAIN;
	return MINIBAR_BLUR;
}

const char *minibar_style_name(minibar_style_t t) {
	return t == MINIBAR_SAME ? "same" : t == MINIBAR_COLOUR ? "colour" : t == MINIBAR_PLAIN ? "plain" : "blur";
}

static uint16_t px_of(role_t r);

static uint32_t cover_dominant(void) {
	uint32_t dominant = mb.color ? mb.color : thumbs_color(mb.key); /* (a streamed cover's came with it) */
	if (!dominant) { /* not known: the thumbnail's mean */
		uint32_t r = 0, g = 0, b = 0;
		for (int i = 0; i < THUMB * THUMB; i++) {
			r += thumb_px[i] >> 11;
			g += thumb_px[i] >> 5 & 63;
			b += thumb_px[i] & 31;
		}
		const uint32_t n = THUMB * THUMB;
		dominant = (r * 255 / 31 / n) << 16 | (g * 255 / 63 / n) << 8 | (b * 255 / 31 / n);
	}
	return dominant;
}

/* The cover's colour flat over the whole bar: the top of Now Playing's gradient, kept readable (np_mini_tint). */
static void paint_colour(void) {
	const uint32_t tint = np_mini_tint(cover_dominant(), style_appearance());
	np_gradient(strip_px, KIT_MINI_W, KIT_MINI_H, tint, tint, 0, KIT_MINI_H); /* both ends the same, for its dither */
}

/* Now Playing's own top KIT_MINI_H rows: same look and tuning as nowplaying.c (NP_BG_PLAIN is handled by strip_on). */
static void paint_same(void) {
	appearance_t a = style_appearance();
	np_look_t look;
	np_look_read(&look);
	if (look.bg == NP_BG_GRADIENT || look.bg == NP_BG_COLOUR) {
		uint32_t tint = np_player_tint(cover_dominant(), a);
		if (look.bg == NP_BG_GRADIENT) {
			int length = np_look_value(&look, NP_SET_GRAD_LENGTH);
			uint32_t bg = style_rgb(ROLE_BG), top = np_rgb_mix(bg, tint, np_look_value(&look, NP_SET_GRAD_STRENGTH));
			np_gradient(strip_px, KIT_MINI_W, KIT_MINI_H, top, bg, NP_GRAD_TOP, length ? length : NP_H);
		} else {
			np_gradient(strip_px, KIT_MINI_W, KIT_MINI_H, tint, tint, 0, KIT_MINI_H);
		}
		return;
	}
	backdrop_tune_t tune;
	backdrop_kind_t kind;
	int strength = np_look_tune(&look, &kind, &tune);
	double lo, hi;
	np_player_lum(a, &lo, &hi);
	tune.grey_floor = (int)(np_player_grey_lum(a) * 10000);
	backdrop_page_top(thumb_px, THUMB, strip_px, NP_H, KIT_MINI_H, np_player_keep(strength, a), px_of(ROLE_BG), lo, hi, kind,
	                  &tune);
}

static uint16_t px_of(role_t r) {
	return lv_color_to_u16(lv_color_hex(style_rgb(r)));
}

/* px_of as night mode shows it: what is composited into pixels already tinted. */
static uint16_t shown_px(role_t r) {
	return nighttint_px(style_rgb(r));
}

static uint16_t behind_corner(int x, int y, void *ud) {
	(void)ud;
	return y < CORNER ? behind_px[x >= CORNER][y * CORNER + x % CORNER] : 0; /* the bottom half is not used */
}

/* The strip's two top corners (as made: corner_src) rounded into the page, or into the backdrop behind them: pxscale's
 * rounding takes a square, so they go through one. */
static void round_strip(uint16_t page) {
	enum { R = CORNER, SIDE = 2 * R };
	uint16_t sq[SIDE * SIDE] = {0}; /* its bottom half is not used */
	for (int y = 0; y < R; y++) {
		memcpy(sq + y * SIDE, corner_src[0] + y * R, R * sizeof *sq);
		memcpy(sq + y * SIDE + R, corner_src[1] + y * R, R * sizeof *sq);
	}
	if (mb.behind) pxscale_round_565_over(sq, SIDE, R, behind_corner, NULL);
	else pxscale_round_565(sq, SIDE, R, page, page);
	for (int y = 0; y < R; y++) {
		memcpy(strip_px + y * KIT_MINI_W, sq + y * SIDE, R * sizeof *sq);
		memcpy(strip_px + y * KIT_MINI_W + KIT_MINI_W - R, sq + y * SIDE + R, R * sizeof *sq);
	}
}

/* Keeps the strip's corners as made, for round_strip and unround_strip. */
static void keep_corners(void) {
	for (int y = 0; y < CORNER; y++) {
		memcpy(corner_src[0] + y * CORNER, strip_px + y * KIT_MINI_W, CORNER * sizeof *strip_px);
		memcpy(corner_src[1] + y * CORNER, strip_px + y * KIT_MINI_W + KIT_MINI_W - CORNER, CORNER * sizeof *strip_px);
	}
}

/* Restores the unrounded top corners so LVGL's radius mask rounds them directly over whatever is behind while riding. */
static void unround_strip(void) {
	for (int y = 0; y < CORNER; y++) {
		memcpy(strip_px + y * KIT_MINI_W, corner_src[0] + y * CORNER, CORNER * sizeof *strip_px);
		memcpy(strip_px + y * KIT_MINI_W + KIT_MINI_W - CORNER, corner_src[1] + y * CORNER, CORNER * sizeof *strip_px);
	}
}

static uint16_t behind_cover(int x, int y, void *ud) {
	(void)ud;
	return strip_px[(COVER_Y + y) * KIT_MINI_W + COVER_X + x];
}

/* Whether the strip shows: a cover, and a style that paints behind it. */
static bool strip_on(void) {
	if (!mb.have) return false;
	minibar_style_t st = minibar_style_parse(prefs_get("ui.mini", NULL));
	if (st == MINIBAR_PLAIN) return false;
	if (st == MINIBAR_SAME && np_bg_parse(prefs_get("ui.np", NULL)) == NP_BG_PLAIN) return false;
	return true;
}

/* Bakes what the bar shows: with a cover, the strip (Now Playing's top, the cover blurred, or its colour) and the cover
 * scaled to 56 with its corners blended into the strip; with the plain style, the cover blended into
 * the card; without a cover, a flat pressed-grey square there. Again on an appearance switch, since
 * the colours change, when the page's bg does, and when the style does. The strip is made untinted (its luma floor
 * decides on the cover as it is), then tinted; the cover is tinted when scaled; what is rounded in after is tinted. */
static void render(void) {
	bool strip = strip_on();
	if (strip) {
		minibar_style_t st = minibar_style_parse(prefs_get("ui.mini", NULL));
		bool light = style_appearance() == APPEARANCE_LIGHT;
		if (st == MINIBAR_SAME) paint_same();
		else if (st == MINIBAR_COLOUR) paint_colour();
		else backdrop_strip(thumb_px, THUMB, strip_px, KIT_MINI_H, light ? MINIBAR_KEEP_LIGHT : MINIBAR_KEEP_DARK, px_of(ROLE_BG),
		                    light ? MINIBAR_MIN_LUMA_LIGHT : 0);
		nighttint_buf(strip_px, KIT_MINI_W, KIT_MINI_W, KIT_MINI_H);
		keep_corners();
		if (!mb.riding) round_strip(shown_px(mb.page_bg));
	}
	uint16_t card = shown_px(ROLE_MINI);
	if (mb.have) {
		pxscale_565(thumb_px, THUMB, cover_px, COVER);
		nighttint_buf(cover_px, COVER, COVER, COVER);
	} else {
		uint16_t fill = shown_px(ROLE_PRESSED);
		for (int i = 0; i < COVER * COVER; i++) cover_px[i] = fill;
	}
	if (strip) pxscale_round_565_over(cover_px, COVER, KIT_R_COVER_S, behind_cover, NULL);
	else pxscale_round_565(cover_px, COVER, KIT_R_COVER_S, card, card);
	lv_obj_set_style_bg_opa(mb.card, mb.riding ? LV_OPA_TRANSP : LV_OPA_COVER, 0);
	lv_obj_set_flag(mb.strip, LV_OBJ_FLAG_HIDDEN, !strip || mb.riding);
	style_apply(mb.line, PROP_TEXT, strip ? ROLE_MINI_LINE : ROLE_TEXT_DIM, 0);
	mb.strip_dsc.header.h = KIT_MINI_H;
	mb.strip_dsc.data_size = KIT_MINI_W * KIT_MINI_H * sizeof *strip_px;
	lv_image_cache_drop(&mb.strip_dsc);
	lv_image_set_src(mb.strip, &mb.strip_dsc);
	lv_image_cache_drop(&mb.dsc);
	lv_obj_invalidate(mb.bar);
}

void minibar_style_changed(void) {
	if (mb.bar) render();
}

void minibar_create(lv_obj_t *parent) {
	/* The bar docked to the bottom edge, in the page background's role: a tap anywhere but
	 * play/pause opens Now Playing. It clips its children. */
	mb.bar = lv_obj_create(parent);
	lv_obj_remove_style_all(mb.bar);
	lv_obj_set_pos(mb.bar, KIT_MINI_X, KIT_MINI_Y);
	lv_obj_set_size(mb.bar, KIT_MINI_W, KIT_MINI_H);
	style_bg(mb.bar, mb.page_bg);
	lv_obj_remove_flag(mb.bar, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(mb.bar, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(mb.bar, on_bar, LV_EVENT_CLICKED, NULL);

	/* The card in it: taller than the bar by its radius, so the bottom corners fall below the
	 * bar and are clipped. Only the top corners are round, and the notches show the background. */
	lv_obj_t *card = mb.card = lv_obj_create(mb.bar);
	lv_obj_remove_style_all(card);
	lv_obj_set_pos(card, 0, 0);
	lv_obj_set_size(card, KIT_MINI_W, KIT_MINI_H + KIT_R_MINI);
	style_bg(card, ROLE_MINI);
	lv_obj_set_style_radius(card, KIT_R_MINI, 0);
	lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_remove_flag(card, LV_OBJ_FLAG_CLICKABLE); /* a press goes to the bar */

	/* The top edge on grouped pages: the outline of the card, over it, so it follows the rounded top
	 * corners. 1 px wider on each side, so its vertical sides fall outside the bar and are clipped,
	 * as the bottom is; only the top and the two arcs show. Its own object, as a border on the card
	 * would push the contents down a pixel. */
	mb.edge = lv_obj_create(mb.bar);
	lv_obj_remove_style_all(mb.edge);
	lv_obj_set_pos(mb.edge, -1, 0);
	lv_obj_set_size(mb.edge, KIT_MINI_W + 2, KIT_MINI_H + KIT_R_MINI);
	lv_obj_set_style_radius(mb.edge, KIT_R_MINI, 0);
	lv_obj_set_style_border_opa(mb.edge, LV_OPA_COVER, 0);
	style_apply(mb.edge, PROP_BORDER, ROLE_SEP, 0);
	lv_obj_remove_flag(mb.edge, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	minibar_set_page_bg(mb.page_bg);

	/* The blurred cover over the card, under everything else; hidden without a cover. */
	memset(&mb.strip_dsc, 0, sizeof mb.strip_dsc);
	mb.strip_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
	mb.strip_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
	mb.strip_dsc.header.w = KIT_MINI_W;
	mb.strip_dsc.header.h = KIT_MINI_H;
	mb.strip_dsc.header.stride = KIT_MINI_W * 2;
	mb.strip_dsc.data_size = KIT_MINI_W * KIT_MINI_H * sizeof *strip_px;
	mb.strip_dsc.data = (const uint8_t *)strip_px;
	mb.strip = lv_image_create(card);
	lv_obj_remove_flag(mb.strip, LV_OBJ_FLAG_CLICKABLE); /* a press goes to the bar */
	lv_obj_set_pos(mb.strip, 0, 0);
	lv_image_set_src(mb.strip, &mb.strip_dsc);

	memset(&mb.dsc, 0, sizeof mb.dsc);
	mb.dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
	mb.dsc.header.cf = LV_COLOR_FORMAT_RGB565;
	mb.dsc.header.w = mb.dsc.header.h = COVER;
	mb.dsc.header.stride = COVER * 2;
	mb.dsc.data_size = sizeof cover_px;
	mb.dsc.data = (const uint8_t *)cover_px;
	mb.img = lv_image_create(card);
	lv_obj_remove_flag(mb.img, LV_OBJ_FLAG_CLICKABLE); /* a press goes to the bar */
	lv_obj_set_pos(mb.img, COVER_X, COVER_Y);
	lv_image_set_src(mb.img, &mb.dsc);

	/* The two lines, as a pair centred on the bar's height from the fonts' own line heights. */
	int32_t title_h = lv_font_get_line_height(type_button), line_h = lv_font_get_line_height(type_secondary);
	int32_t top = (KIT_MINI_H - (title_h + TEXT_GAP + line_h)) / 2;
	mb.title = kit_label(card, type_button, ROLE_TEXT, TEXT_W); /* a step under the rows: Semibold 26 */
	lv_obj_set_pos(mb.title, TEXT_X, top);
	mb.line = kit_label(card, type_secondary, ROLE_TEXT_DIM, TEXT_W);
	lv_obj_set_pos(mb.line, TEXT_X, top + title_h + TEXT_GAP);

	lv_obj_t *b = mb.play = lv_obj_create(card);
	lv_obj_remove_style_all(b); /* transparent at rest */
	lv_obj_set_size(b, PLAY, PLAY);
	lv_obj_set_pos(b, PLAY_X, PLAY_Y);
	lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
	style_apply(b, PROP_BG, ROLE_PRESSED, LV_STATE_PRESSED); /* the card -> pressed */
	lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(b, on_play, LV_EVENT_CLICKED, NULL);
	kit_press_dip(b);
	playicon_create(&mb.play_icon, b, ROLE_TEXT);

	swipe_reset(&mb.skip, KIT_MINI_Y, KIT_MINI_Y + KIT_MINI_H, KIT_MINI_W);
	mb.skip.allow_forward = true;
	skipfx_init(&mb.fx, mb.title, mb.line, mb.title, KIT_MINI_W);

	render();
	style_listen(render);
	minibar_set(NULL, false);
}

bool minibar_touch(bool pressed, int32_t x, int32_t y, uint32_t now) {
	if (!mb.bar || !minibar_shown() || sheet_is_open()) {
		if (mb.skipping) skipfx_stop(&mb.fx);
		mb.skipping = mb.down = false;
		swipe_reset(&mb.skip, KIT_MINI_Y, KIT_MINI_Y + KIT_MINI_H, KIT_MINI_W);
		mb.skip.allow_forward = true;
		return false;
	}
	if (pressed && !mb.down) { /* a new touch: whatever the last one left (a release another layer took) goes */
		bool on = skipfx_pref(SKIPFX_PREF_SWIPE);
		swipe_reset(&mb.skip, KIT_MINI_Y, on ? KIT_MINI_Y + KIT_MINI_H : KIT_MINI_Y, KIT_MINI_W); /* off: no zone */
		mb.skip.allow_forward = true;
		skipfx_set_still(&mb.fx, !skipfx_pref(SKIPFX_PREF_ANIM_MINI));
	}
	mb.down = pressed;
	int32_t dx;
	swipe_action_t act = swipe_feed(&mb.skip, pressed, x, y, now, &dx);
	switch (act) {
	case SWIPE_BEGIN: {
		lv_indev_t *pointer = lv_indev_active(); /* neither the bar's tap nor play/pause fires */
		if (pointer) {
			lv_indev_reset(pointer, NULL);
			lv_indev_wait_release(pointer);
		}
		mb.skipping = true;
		touch_set_gesture_active(true);
		skipfx_drag(&mb.fx, dx * mb.skip.direction);
		return true;
	}
	case SWIPE_MOVE:
		if (mb.skipping) skipfx_drag(&mb.fx, dx * mb.skip.direction);
		return mb.skipping;
	case SWIPE_COMMIT:
	case SWIPE_CANCEL: {
		if (!mb.skipping) return false;
		mb.skipping = false;
		const ui_actions_t *a = ui_actions();
		skipfx_release(&mb.fx, act == SWIPE_COMMIT && a, mb.skip.direction);
		if (act == SWIPE_COMMIT && a) {
			if (mb.skip.direction < 0 && a->next) a->next(); /* the finger went left: on a track */
			else if (mb.skip.direction > 0 && a->back) a->back(); /* right: the track before, never a restart */
		}
		return true;
	}
	default:
		return mb.skipping;
	}
}

void minibar_cancel_touch(void) {
	if (mb.skipping) skipfx_release(&mb.fx, false, mb.skip.direction);
	mb.skipping = mb.down = false;
	swipe_reset(&mb.skip, KIT_MINI_Y, KIT_MINI_Y + KIT_MINI_H, KIT_MINI_W);
	mb.skip.allow_forward = true;
}

void minibar_set_page_behind(const uint16_t *frame) {
	uint16_t sq[2][CORNER * CORNER];
	if (frame)
		for (int y = 0; y < CORNER; y++) {
			const uint16_t *row = frame + (size_t)(KIT_MINI_Y + y) * KIT_MINI_W;
			memcpy(sq[0] + y * CORNER, row, CORNER * sizeof *row);
			memcpy(sq[1] + y * CORNER, row + KIT_MINI_W - CORNER, CORNER * sizeof *row);
		}
	bool on = frame != NULL;
	if (on == mb.behind && (!on || memcmp(sq, behind_px, sizeof sq) == 0)) return; /* the same: nothing to draw */
	mb.behind = on;
	if (on) memcpy(behind_px, sq, sizeof sq);
	if (!mb.bar || mb.riding) return;
	/* The card's own round corners (no strip) show what is under a clear bar: the backdrop. */
	if (on) lv_obj_set_style_bg_opa(mb.bar, LV_OPA_TRANSP, 0);
	else lv_obj_remove_local_style_prop(mb.bar, LV_STYLE_BG_OPA, 0);
	if (strip_on()) {
		round_strip(shown_px(mb.page_bg));
		lv_image_cache_drop(&mb.strip_dsc);
	}
	lv_obj_invalidate(mb.bar);
}

void minibar_set_page_bg(role_t r) {
	minibar_set_page_behind(NULL); /* every page change: an album page's backdrop sets it again */
	bool corners = strip_on() && px_of(r) != px_of(mb.page_bg); /* the strip's corners show the page */
	mb.page_bg = r;
	if (!mb.bar) return;
	style_bg(mb.bar, r);
	lv_obj_set_style_border_width(mb.edge, r != ROLE_BG ? 1 : 0, 0);
	if (corners && !mb.riding) render();
}

static void cover_due(void *ud);

/* Copies the wanted cover in, or leaves the placeholder. */
static void load_cover(void) {
	if (mb.due) uiidle_cancel(cover_due, NULL);
	mb.due = false;
	mb.have = mb.key[0] && thumbs_copy(mb.key, THUMB, thumb_px);
	render();
}

/* Hidden (the USB DAC mode, a keyboard), or under Now Playing or the recap's stories at rest: they call minibar_uncover
 * before a close or a drag down shows the bar. */
static bool out_of_sight(void) {
	return !mb.active || nowplaying_is_open() || recapview_is_open();
}

static void cover_due(void *ud) {
	(void)ud;
	if (mb.due) load_cover();
}

/* load_cover, or out of sight once the UI is still: baking the strip is a frame's work, and a track change while Now
 * Playing is open already has Now Playing's own to draw. */
static void load_cover_seen(void) {
	if (!out_of_sight()) {
		load_cover();
		return;
	}
	mb.due = true;
	mb.have = false; /* thumb_px is the last cover's until then */
	if (nav_np_swipe()) return; /* no bar: baked if it comes back */
	uiidle_when_still(cover_due, NULL, STILL_MS, 0);
}

void minibar_uncover(void) {
	if (mb.bar && mb.due && !nav_np_swipe()) load_cover();
}

bool minibar_strip_dsc(lv_image_dsc_t *out) {
	if (!mb.bar || !strip_on()) return false;
	if (out) {
		*out = mb.strip_dsc;
		out->header.h = KIT_MINI_H + KIT_R_MINI;
		out->data_size = sizeof strip_px;
	}
	return true;
}

void minibar_ride(lv_obj_t *over, int32_t y, lv_opa_t opa, int32_t text_dx, bool show_cover) {
	if (!mb.bar || !mb.active) return;
	bool first = !mb.riding;
	if (first) {
		mb.rest_index = lv_obj_get_index(mb.bar);
		mb.riding = true;
		mb.ride_opa = LV_OPA_COVER;
		mb.ride_y = INT32_MIN;
		mb.ride_dx = INT32_MIN;
		mb.ride_cover = !show_cover;
		lv_obj_remove_flag(mb.bar, LV_OBJ_FLAG_CLICKABLE);
		lv_obj_remove_flag(mb.play, LV_OBJ_FLAG_CLICKABLE);
		lv_obj_set_style_bg_opa(mb.bar, LV_OPA_TRANSP, 0);
		lv_obj_set_style_bg_opa(mb.card, LV_OPA_TRANSP, 0);
		lv_obj_add_flag(mb.strip, LV_OBJ_FLAG_HIDDEN);
		lv_obj_add_flag(mb.edge, LV_OBJ_FLAG_HIDDEN);
		if (strip_on()) unround_strip(); /* Now Playing's handoff strip uses the unrounded corners */
	}
	if (opa <= LV_OPA_MIN) {
		if (first || mb.ride_opa > LV_OPA_MIN) lv_obj_add_flag(mb.bar, LV_OBJ_FLAG_HIDDEN);
		mb.ride_opa = opa;
		return;
	}
	if (first || mb.ride_opa <= LV_OPA_MIN) {
		int32_t over_i = lv_obj_get_index(over), mb_i = lv_obj_get_index(mb.bar);
		if (mb_i < over_i) lv_obj_move_to_index(mb.bar, over_i);
		else if (mb_i > over_i + 1) lv_obj_move_to_index(mb.bar, over_i + 1);
		lv_obj_remove_flag(mb.bar, LV_OBJ_FLAG_HIDDEN);
	}
	if (y != mb.ride_y) {
		mb.ride_y = y;
		lv_obj_set_y(mb.bar, y);
	}
	if (show_cover != mb.ride_cover) {
		mb.ride_cover = show_cover;
		lv_obj_set_flag(mb.img, LV_OBJ_FLAG_HIDDEN, !show_cover);
	}
	if (text_dx != mb.ride_dx) {
		mb.ride_dx = text_dx;
		lv_obj_set_x(mb.title, TEXT_X + text_dx);
		lv_obj_set_x(mb.line, TEXT_X + text_dx);
	}
	if (first || opa != mb.ride_opa) {
		mb.ride_opa = opa;
		if (show_cover) lv_obj_set_style_image_opa(mb.img, opa, 0);
		lv_obj_set_style_opa(mb.title, opa, 0);
		lv_obj_set_style_opa(mb.line, opa, 0);
		playicon_set_opa(&mb.play_icon, opa);
	}
}

void minibar_ride_end(bool covered) {
	if (!mb.bar || !mb.riding) return;
	lv_display_t *d = lv_obj_get_display(mb.bar);
	if (covered) lv_display_enable_invalidation(d, false);
	mb.riding = false;
	mb.ride_opa = LV_OPA_COVER;
	lv_obj_set_y(mb.bar, KIT_MINI_Y);
	lv_obj_set_x(mb.title, TEXT_X);
	lv_obj_set_x(mb.line, TEXT_X);
	lv_obj_set_style_image_opa(mb.img, LV_OPA_COVER, 0);
	lv_obj_set_style_opa(mb.title, LV_OPA_COVER, 0);
	lv_obj_set_style_opa(mb.line, LV_OPA_COVER, 0);
	playicon_set_opa(&mb.play_icon, LV_OPA_COVER);
	if (mb.behind) lv_obj_set_style_bg_opa(mb.bar, LV_OPA_TRANSP, 0);
	else lv_obj_remove_local_style_prop(mb.bar, LV_STYLE_BG_OPA, 0);
	lv_obj_set_style_bg_opa(mb.card, LV_OPA_COVER, 0);
	lv_obj_remove_flag(mb.img, LV_OBJ_FLAG_HIDDEN);
	lv_obj_remove_flag(mb.edge, LV_OBJ_FLAG_HIDDEN);
	lv_obj_set_flag(mb.strip, LV_OBJ_FLAG_HIDDEN, !strip_on());
	if (strip_on()) {
		round_strip(shown_px(mb.page_bg));
		lv_image_cache_drop(&mb.strip_dsc);
		lv_image_set_src(mb.strip, &mb.strip_dsc);
	}
	lv_obj_add_flag(mb.bar, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_flag(mb.play, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_move_to_index(mb.bar, mb.rest_index);
	lv_obj_set_flag(mb.bar, LV_OBJ_FLAG_HIDDEN, !mb.active);
	if (covered) lv_display_enable_invalidation(d, true);
}

void minibar_art_ready(void) {
	if (mb.key[0] && !mb.have) load_cover_seen();
}

static void set_cover(const char *key) {
	if (strcmp(mb.key, key) == 0 && (mb.have || !key[0])) {
		if (mb.due && !out_of_sight()) load_cover(); /* in sight again (the keyboard went) */
		return;
	}
	snprintf(mb.key, sizeof mb.key, "%s", key);
	load_cover_seen();
}

const char *minibar_title(void) {
	return mb.title ? lv_label_get_text(mb.title) : "";
}

const char *minibar_line(void) {
	return mb.line ? lv_label_get_text(mb.line) : "";
}

void minibar_chapter(const char *title) {
	snprintf(mb.chapter, sizeof mb.chapter, "%s", title ? title : "");
}

/* The title of the book playing, "" when it is not in the library. */
static const char *book_title(library_t *lib, const char *key) {
	if (strcmp(mb.book_key, key) != 0 || !mb.book_title[0]) {
		lib_book_t *b = malloc(sizeof *b);
		snprintf(mb.book_key, sizeof mb.book_key, "%s", key);
		mb.book_title[0] = '\0';
		if (b && lib && library_book_by_key(lib, key, b)) snprintf(mb.book_title, sizeof mb.book_title, "%s", b->title);
		free(b);
	}
	return mb.book_title;
}

/* The title alone is centred on the bar's height; with the line under it, the pair is (minibar_create). */
static void title_place(bool alone) {
	int32_t title_h = lv_font_get_line_height(type_button), line_h = lv_font_get_line_height(type_secondary);
	lv_obj_set_y(mb.title, alone ? (KIT_MINI_H - title_h) / 2 : (KIT_MINI_H - (title_h + TEXT_GAP + line_h)) / 2);
}

void minibar_set(const char *path, bool playing) {
	playicon_set(&mb.play_icon, path, playing);
	bool loaded = path && *path;
	if (!ui_library() && !(loaded && ui_is_stream(path))) {
		/* No card: nothing but a streaming service can play (a queue kept from the card waits for it), and Home's card message
		 * needs the room (the title keeps its "Not playing" for the host checks). */
		kit_label_set(mb.title, tr("Not playing"));
		kit_label_set(mb.line, "");
		set_cover("");
		mb.active = false;
		lv_obj_add_flag(mb.bar, LV_OBJ_FLAG_HIDDEN);
		home_mini_shown(false);
		return;
	}
	mb.active = !mb.suppressed && !mb.keyboard && !mb.page_hidden && !nav_np_swipe();
	lv_obj_set_flag(mb.bar, LV_OBJ_FLAG_HIDDEN, !mb.active || (mb.riding && mb.ride_opa <= LV_OPA_MIN));
	home_mini_shown(minibar_shown()); /* without a card, Spotify's track: the card message gives it the room */
	title_place(!loaded);
	if (!loaded) {
		/* Nothing loaded: Play starts a queue that ended from its top (an audiobook played out, or one that never
		 * loaded; any other is shown on its top, paused); with no queue there is nothing for it to do. */
		const ui_actions_t *a = ui_actions();
		kit_label_set(mb.title, tr("Not playing"));
		kit_label_set(mb.line, "");
		set_cover("");
		lv_obj_set_flag(mb.play, LV_OBJ_FLAG_HIDDEN, !(a && a->queue_count && a->queue_count() > 0));
		return;
	}
	lv_obj_remove_flag(mb.play, LV_OBJ_FLAG_HIDDEN);
	lib_track_t t;
	library_t *lib = ui_library();
	const char *book = ui_playing_book();
	const char *btitle = book[0] ? book_title(lib, book) : "";
	if (ui_track_meta_art(path, &t)) {
		char shown[256], shown_ch[256];
		const char *line = ui_station_line(path, fmt_shown_name(t.artist, shown, sizeof shown), NULL);
		kit_label_set(mb.title, btitle[0] ? btitle : t.title);
		/* A book's chapter; an episode's show (its show queue's chapters are its episodes). */
		bool chapter = book[0] && strncmp(book, "pod:", 4) != 0 && mb.chapter[0];
		kit_label_set(mb.line, chapter ? fmt_shown_name(mb.chapter, shown_ch, sizeof shown_ch) : line);
		mb.color = t.color;
		set_cover(t.cover);
	} else {
		kit_label_set(mb.title, base_name(path));
		kit_label_set(mb.line, "");
		set_cover("");
	}
}

bool minibar_shown(void) {
	return mb.bar && mb.active;
}

int32_t minibar_top(void) {
	return minibar_shown() && !mb.riding ? KIT_MINI_Y : KIT_MINI_Y + KIT_MINI_H;
}

void minibar_set_suppressed(bool on) {
	if (mb.suppressed == on) return;
	mb.suppressed = on;
	if (mb.bar) minibar_set(ui_playing_path(), ui_is_playing()); /* shows or hides it as the track says */
}

void minibar_start_changed(void) {
	if (mb.bar) minibar_set(ui_playing_path(), ui_is_playing());
}

void minibar_place_changed(void) {
	if (mb.bar) minibar_set(ui_playing_path(), ui_is_playing());
}

void minibar_set_page_hidden(bool on) {
	if (mb.page_hidden == on) return;
	mb.page_hidden = on;
	if (mb.bar) minibar_set(ui_playing_path(), ui_is_playing());
}

void minibar_set_keyboard(bool up) {
	if (mb.keyboard == up) return;
	mb.keyboard = up;
	if (mb.bar) minibar_set(ui_playing_path(), ui_is_playing());
}
