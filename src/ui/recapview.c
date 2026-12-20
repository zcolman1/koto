#include "src/ui/recapview.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lvgl_private.h" /* lv_cover_check_info_t */
#include "src/core/lang.h"
#include "src/core/prefs.h"
#include "src/library/library.h"
#include "src/library/userdata.h"
#include "src/ui/backdrop.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/fmt.h"
#include "src/ui/gesture.h"
#include "src/ui/kit.h"
#include "src/ui/minibar.h"
#include "src/ui/nav.h"
#include "src/ui/nighttint.h"
#include "src/ui/nplogic.h"
#include "src/ui/pxscale.h"
#include "src/ui/recapcard.h"
#include "src/ui/recapplay.h"
#include "src/ui/recapwall.h"
#include "src/ui/recapyear.h"
#include "src/ui/rows.h"
#include "src/ui/scr_recap.h"
#include "src/ui/sheet.h"
#include "src/ui/touch.h"
#include "src/ui/style.h"
#include "src/ui/theme.h"
#include "src/ui/thumbs.h"
#include "src/ui/ui.h"
#include "src/ui/vlist.h"

#define TINT_NONE 0x3B3480 /* a card whose album has no colour, or no album */
#define TINT_NONE_SHOWN 0xFFFFFFFFu /* bg_tint: the buffer holds no tint */
#define TINT_MAX_LUM 0.07 /* the tint's top at most this light (WCAG luminance; the mock's are 0.05 and 0.07), so white reads */
#define SEG_X 16
#define SEG_W 448
#define SEG_GAP 6
#define SEG_Y 12 /* full screen: no status bar above them */
#define SEG_H 4
#define CLOSE_SIZE 72 /* the X's target, top right */
#define CLOSE_X (W - CLOSE_SIZE - 4)
#define CLOSE_Y 8
#define SLIDE_MS 200 /* a whole height */
#define PULL_LOCK 12
#define PULL_COMMIT 120
#define FLICK_PX 48 /* swipe back's flick rule */
#define FLICK_SPEED 600
#define BLUR_PX 160 /* the blur's source: blurred past recognition, 400 px would only cost */
#define CAP_SONGS 100
#define CAP_ALBUMS 50
#define CAP_ARTISTS 50
#define TOP_N 5
#define ROW_Y 144 /* cards 3 and 5: the first row */
#define ROW_PITCH 112
#define ROW_COVER 84
#define SEEALL_Y 712 /* the See all target, 64 tall */
#define LIST_TOP 88 /* See all: the header above it, the list under */
#define LIST_COVER 64
#define LIST_TEXT_X 148
#define MAX_ARTS 16 /* the #1 song each month shows 12 covers */
#define WALL_TILE 120 /* the opening's cover wall: 4 x 7 tiles, the top row cut by 20 px */
#define WALL_COLS 4
#define WALL_TILES 28
#define WALL_Y0 -20
#define WALL_KEY "wall" /* blur_key while the buffer holds the wall */
#define SOUND_TRIES 16 /* a card's candidate songs tried at most */

typedef struct {
	lv_obj_t *art;
	cover_t c;
} art_slot_t;

static struct {
	bool ready, open, touching, swallow, held;
	bool sound; /* recap_sound_begin called, recap_sound_end not yet */
	lv_obj_t *root, *blur_img, *card, *segs[RECAP_MAX_CARDS], *close;
	int32_t y;
	recap_period_t p;
	char title[96]; /* "October 2026" */
	ud_recap_totals_t t;
	toplist_t lists[LIST_COUNT];
	ud_recap_year_t year; /* a year's: its months, counts, first and last (zero for a month) */
	/* The top two artists' and the top album's songs from all the period's plays (the cards' music). */
	ud_top_row_t *subj_songs[3];
	size_t nsubj_songs[3];
	recapyear_t yr;       /* what the year's cards draw from */
	recap_card_t cards[RECAP_MAX_CARDS]; /* the period's (recap_cards) */
	int ncards;
	int at;     /* the card shown, 0 .. ncards - 1 */
	int cd_step; /* the countdown card's step (recaplogic) */
	int seeall; /* the list shown over the card (LIST_*), -1 none */
	vlist_t *vl;
	uint32_t light; /* the card's light colour (captions, ranks, See all) */
	art_slot_t arts[MAX_ARTS];
	int narts;
	/* Cards 2 and 4's big cover, scaled from the 400 px thumbnail through a buffer of its own for the moment
	 * (rows_art's shared scale buffer would keep 400 px for good); the card owns its pixels. */
	lv_obj_t *big_img;
	uint16_t *big_px;
	lv_image_dsc_t big_dsc;
	cover_t big_c;
	int big_shown;
	bool big_ok;
	uint16_t *blur; /* the background (try_blur), W x H, owned here from the open to the close */
	lv_image_dsc_t blur_dsc;
	char blur_key[17];  /* the cover blurred in it (WALL_KEY: the cover wall; "" none: the tint or nothing) */
	uint32_t tint;      /* the card's tint, darkened (hold_dark) */
	uint32_t bg_tint;   /* the tint in the buffer (TINT_NONE_SHOWN: none) */
	char blur_want[17]; /* the card's ("" for a card without one) */
	bool wall_want;     /* the card's background is the cover wall (a year's opening) */
	recapwall_t wall;   /* the wall in the buffer while blur_key is WALL_KEY: which tiles still wait for a cover */
	lv_obj_t *pl_label; /* card 6's button words */
	edgepull_t g;
	/* A pull moves one picture of the overlay (freeze), taken as it begins, in place of the live tree: snap shows
	 * snap_buf (its own W x H RGB565 pixels, snap_px, not the background's buffer) while frozen. */
	bool frozen;
	lv_obj_t *snap;
	lv_draw_buf_t snap_buf;
	uint8_t *snap_px;
} s;

/* ---- data ------------------------------------------------------------------- */

static void list_load(toplist_t *l, ud_top_t what, size_t cap, const char *from, const char *to) {
	userdata_t *ud = ui_userdata();
	memset(l, 0, sizeof *l);
	if (!ud) return;
	l->rows = malloc(cap * sizeof *l->rows);
	l->covers = calloc(cap, sizeof *l->covers);
	if (!l->rows || !l->covers) {
		free(l->rows);
		free(l->covers);
		memset(l, 0, sizeof *l);
		return;
	}
	l->n = userdata_recap_top(ud, what, from, to, l->rows, cap);
}

#define CAP_SUBJ 12 /* songs per subject (artist, album) for the cards' music */

static void subj_load(const char *from, const char *to) {
	userdata_t *ud = ui_userdata();
	for (int i = 0; i < 3; i++) {
		s.nsubj_songs[i] = 0;
		const toplist_t *l = &s.lists[i < 2 ? LIST_ARTISTS : LIST_ALBUMS];
		size_t k = i < 2 ? (size_t)i : 0;
		if (!ud || k >= l->n || !(s.subj_songs[i] = malloc(CAP_SUBJ * sizeof *s.subj_songs[i]))) continue;
		const ud_top_row_t *r = &l->rows[k];
		s.nsubj_songs[i] = userdata_recap_songs_of(ud, from, to, i < 2 ? r->title : NULL,
												   i < 2 ? NULL : r->album_identity, s.subj_songs[i], CAP_SUBJ);
	}
}

static void subj_free(void) {
	for (int i = 0; i < 3; i++) {
		free(s.subj_songs[i]);
		s.subj_songs[i] = NULL;
		s.nsubj_songs[i] = 0;
	}
}

static void list_free(toplist_t *l) {
	free(l->rows);
	free(l->covers);
	memset(l, 0, sizeof *l);
}

void rc_resolve(cover_t *c, const char *album_identity) {
	c->resolved = true;
	library_t *lib = ui_library();
	lib_album_t a;
	if (lib && library_album_by_identity(lib, album_identity, &a)) {
		snprintf(c->cover, sizeof c->cover, "%s", a.cover);
		c->color = a.color;
	}
}

const cover_t *rc_cover_at(toplist_t *l, size_t i) {
	if (i >= l->n) return NULL;
	cover_t *c = &l->covers[i];
	if (!c->resolved) rc_resolve(c, l->rows[i].album_identity);
	return c;
}

/* The card's colour: its list's top row's album (the artists', the songs'), else the top album's. */
static uint32_t tint_of(recap_card_t kind) {
	int list = kind == RC_ARTIST || kind == RC_ARTISTS ? LIST_ARTISTS
		: kind == RC_SONGS ? LIST_SONGS
		: LIST_ALBUMS;
	const cover_t *c = rc_cover_at(&s.lists[list], 0);
	return c && c->color ? c->color : TINT_NONE;
}

static double lin(int c) {
	double v = c / 255.0;
	return v <= 0.04045 ? v / 12.92 : pow((v + 0.055) / 1.055, 2.4);
}

static uint32_t scaled(uint32_t rgb, double k) {
	uint32_t out = 0;
	for (int sh = 16; sh >= 0; sh -= 8) out = out << 8 | (uint32_t)lround(((rgb >> sh) & 0xFF) * k);
	return out;
}

/* The colour darkened (its hue kept) until its luminance is at most max. */
static uint32_t hold_dark(uint32_t rgb, double max) {
	double lo = 0, hi = 1;
	for (int i = 0; i < 16; i++) {
		double k = (lo + hi) / 2;
		uint32_t c = scaled(rgb, k);
		double l = 0.2126 * lin((int)(c >> 16) & 0xFF) + 0.7152 * lin((int)(c >> 8) & 0xFF) + 0.0722 * lin((int)c & 0xFF);
		if (l <= max) lo = k;
		else hi = k;
	}
	return scaled(rgb, lo);
}

/* A light colour of the same hue, for text on the tint: brightened to full, then half way to white. */
static uint32_t light_of(uint32_t rgb) {
	int c[3] = {(int)(rgb >> 16) & 0xFF, (int)(rgb >> 8) & 0xFF, (int)rgb & 0xFF};
	int m = c[0] > c[1] ? c[0] : c[1];
	if (c[2] > m) m = c[2];
	uint32_t out = 0;
	for (int i = 0; i < 3; i++) {
		int v = m ? c[i] * 255 / m : 255;
		v += (255 - v) * 55 / 100;
		out = out << 8 | (uint32_t)v;
	}
	return out;
}

void rc_plays_text(unsigned n, char *out, size_t cap) {
	snprintf(out, cap, trn("%u play", "%u plays", (long)n), n);
}

/* ---- pieces ----------------------------------------------------------------- */

lv_obj_t *rc_box(lv_obj_t *parent, int32_t x, int32_t y, int32_t w, int32_t h) {
	lv_obj_t *b = lv_obj_create(parent);
	lv_obj_remove_style_all(b);
	lv_obj_set_pos(b, x, y);
	lv_obj_set_size(b, w, h);
	lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	return b;
}

lv_obj_t *rc_text_lines(lv_obj_t *parent, const lv_font_t *f, int32_t x, int32_t y, int32_t w, int lines,
	const char *t, int opa) {
	lv_obj_t *l = kit_label(parent, f, ROLE_WHITE, w);
	lv_obj_set_pos(l, x, y);
	if (lines > 1) lv_obj_set_height(l, lines * lv_font_get_line_height(f));
	if (opa < 100) lv_obj_set_style_text_opa(l, (lv_opa_t)(255 * opa / 100), 0);
	lv_label_set_text(l, t);
	return l;
}

lv_obj_t *rc_text(lv_obj_t *parent, const lv_font_t *f, int32_t x, int32_t y, int32_t w, const char *t, int opa) {
	return rc_text_lines(parent, f, x, y, w, 1, t, opa);
}

void rc_set_light(lv_obj_t *l) {
	lv_obj_set_style_text_color(l, nighttint_color(s.light), 0);
}

lv_obj_t *rc_caps(lv_obj_t *parent, int32_t x, int32_t y, int32_t w, const char *t) {
	char up[192];
	size_t i = 0;
	for (; t[i] && i + 1 < sizeof up; i++) up[i] = t[i] >= 'a' && t[i] <= 'z' ? (char)(t[i] - 'a' + 'A') : t[i];
	if (t[i]) while (i > 0 && ((unsigned char)t[i] & 0xC0) == 0x80) i--; /* cut on a character boundary */
	up[i] = 0;
	lv_obj_t *l = rc_text(parent, &inter_medium_18, x, y, w, up, 100);
	lv_obj_set_style_text_letter_space(l, 2, 0);
	rc_set_light(l);
	return l;
}

static void bind_slot(art_slot_t *a) {
	lib_album_t al;
	memset(&al, 0, sizeof al);
	snprintf(al.cover, sizeof al.cover, "%s", a->c.cover);
	al.color = a->c.color;
	rows_art_bind(a->art, &al);
}

static void big_cover(lv_obj_t *b, int shown, const cover_t *c);

/* A cover shown x shown, from the thumb px thumbnail, in a box with round corners that clips it (so the tint shows
 * past them, whatever is under). A cover the library no longer has, or none, is a blank surface square. */
lv_obj_t *rc_cover(lv_obj_t *parent, int32_t x, int32_t y, int shown, int thumb, int radius, const cover_t *c) {
	lv_obj_t *b = rc_box(parent, x, y, shown, shown);
	lv_obj_set_style_radius(b, radius, 0);
	lv_obj_set_style_clip_corner(b, true, 0);
	style_bg(b, ROLE_SURFACE);
	if (!c || !c->cover[0]) return b;
	if (thumb == PXSCALE_MAX) {
		if (!s.big_px) big_cover(b, shown, c);
		return b;
	}
	if (s.narts >= MAX_ARTS) return b;
	lv_obj_t *art = rows_art_create_capped(b, thumb, shown < thumb ? shown : thumb); /* only the pixels shown */
	rows_art_set_bg(art, ROLE_SURFACE); /* its baked corners are inside the box's */
	lv_obj_set_pos(art, 0, 0);
	art_slot_t *a = &s.arts[s.narts++];
	a->art = art;
	a->c = *c;
	bind_slot(a);
	return b;
}

static void bind_big(void) {
	if (!s.big_img || s.big_ok) return;
	uint16_t *tmp = malloc((size_t)PXSCALE_MAX * PXSCALE_MAX * sizeof *tmp);
	if (tmp && thumbs_copy(s.big_c.cover, PXSCALE_MAX, tmp)) {
		pxscale_565(tmp, PXSCALE_MAX, s.big_px, s.big_shown);
		nighttint_buf(s.big_px, s.big_shown, s.big_shown, s.big_shown);
		s.big_ok = true;
		lv_image_cache_drop(&s.big_dsc);
		lv_obj_invalidate(s.big_img);
	}
	free(tmp);
}

static void free_big(void) {
	if (s.big_px) lv_image_cache_drop(&s.big_dsc);
	free(s.big_px);
	s.big_px = NULL;
	s.big_img = NULL;
	s.big_ok = false;
}

/* The big cover in box b: its colour until the thumbnail is in. */
static void big_cover(lv_obj_t *b, int shown, const cover_t *c) {
	s.big_px = malloc((size_t)shown * shown * sizeof *s.big_px);
	if (!s.big_px) return;
	uint16_t fill = nighttint_px(c->color ? c->color : style_rgb(ROLE_SURFACE));
	for (int i = 0; i < shown * shown; i++) s.big_px[i] = fill;
	s.big_dsc = (lv_image_dsc_t){
		.header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565, .w = (uint32_t)shown, .h = (uint32_t)shown,
			.stride = (uint32_t)shown * 2},
		.data_size = (uint32_t)shown * (uint32_t)shown * 2,
		.data = (const uint8_t *)s.big_px,
	};
	s.big_img = lv_image_create(b);
	lv_obj_remove_flag(s.big_img, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_pos(s.big_img, 0, 0);
	lv_image_set_src(s.big_img, &s.big_dsc);
	s.big_c = *c;
	s.big_shown = shown;
	s.big_ok = false;
	bind_big();
}

/* A clickable area with nothing painted (dimmed while pressed). */
static lv_obj_t *target(lv_obj_t *parent, int32_t x, int32_t y, int32_t w, int32_t h, lv_event_cb_t cb) {
	lv_obj_t *t = rc_box(parent, x, y, w, h);
	lv_obj_add_flag(t, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_style_opa(t, LV_OPA_60, LV_STATE_PRESSED);
	lv_obj_add_event_cb(t, cb, LV_EVENT_CLICKED, NULL);
	return t;
}

/* ---- the background: one W x H RGB565 buffer, the card's tint or (cards 2 and 4) its cover's blur ---------------- */

static void free_blur(void) {
	if (s.blur) {
		lv_image_set_src(s.blur_img, NULL);
		lv_image_cache_drop(&s.blur_dsc);
	}
	free(s.blur);
	s.blur = NULL;
	s.blur_key[0] = 0;
	s.bg_tint = TINT_NONE_SHOWN;
	lv_obj_add_flag(s.blur_img, LV_OBJ_FLAG_HIDDEN);
}

static bool bg_buffer(void) {
	if (!s.blur) s.blur = malloc((size_t)W * H * sizeof *s.blur);
	if (!s.blur) return false;
	lv_image_cache_drop(&s.blur_dsc); /* before its pixels change */
	return true;
}

static void bg_show(void) {
	s.blur_dsc = (lv_image_dsc_t){
		.header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565, .w = W, .h = H, .stride = W * 2},
		.data_size = (uint32_t)W * H * 2,
		.data = (const uint8_t *)s.blur,
	};
	lv_image_set_src(s.blur_img, &s.blur_dsc);
	lv_obj_invalidate(s.blur_img);
	lv_obj_remove_flag(s.blur_img, LV_OBJ_FLAG_HIDDEN);
}

static uint16_t rgb565(uint32_t rgb) {
	return (uint16_t)((rgb >> 8 & 0xF800) | (rgb >> 5 & 0x07E0) | (rgb >> 3 & 0x001F));
}

/* A year's opening: the cover wall into the buffer, the top albums (the albums list, up to CAP_ALBUMS, those with a
 * cover) in rank order, repeated to fill its WALL_TILES; a tile whose thumbnail is not cached yet is the card's tint
 * until it is. With the wall in the buffer already, only the tiles whose covers came in since are pasted (and only
 * their part of the picture redrawn): an arrival that brings none of them costs nothing. False when no album has a
 * cover, or no buffer: the tint then. */
static bool try_wall(void) {
	if (s.blur && strcmp(s.blur_key, WALL_KEY) == 0) {
		lv_obj_remove_flag(s.blur_img, LV_OBJ_FLAG_HIDDEN);
		recapwall_rect_t r;
		if (!recapwall_complete(&s.wall) && recapwall_update(&s.wall, s.blur, &r)) {
			lv_image_cache_drop(&s.blur_dsc);
			lv_area_t a;
			lv_obj_get_coords(s.blur_img, &a);
			a = (lv_area_t){a.x1 + r.x1, a.y1 + r.y1, a.x1 + r.x2 - 1, a.y1 + r.y2 - 1};
			lv_obj_invalidate_area(s.blur_img, &a);
		}
		return true;
	}
	char keys[CAP_ALBUMS][17];
	bool has[CAP_ALBUMS];
	int order[WALL_TILES];
	toplist_t *l = &s.lists[LIST_ALBUMS];
	size_t n = l->n < CAP_ALBUMS ? l->n : CAP_ALBUMS;
	for (size_t i = 0; i < n; i++) {
		const cover_t *c = rc_cover_at(l, i);
		snprintf(keys[i], sizeof keys[i], "%s", c->cover);
		has[i] = keys[i][0] != 0;
	}
	if (!recap_wall_order(has, n, order, WALL_TILES) || !bg_buffer()) return false;
	s.wall = (recapwall_t){.w = W, .h = H, .tile = WALL_TILE, .cols = WALL_COLS, .x0 = 0, .y0 = WALL_Y0,
		.ntiles = WALL_TILES, .fill = rgb565(s.tint), .shade = RECAPWALL_STORIES, .tint = nighttint_buf};
	for (int i = 0; i < WALL_TILES; i++) memcpy(s.wall.keys[i], keys[order[i]], sizeof s.wall.keys[i]);
	recapwall_draw(&s.wall, s.blur);
	snprintf(s.blur_key, sizeof s.blur_key, "%s", WALL_KEY);
	s.bg_tint = TINT_NONE_SHOWN;
	bg_show();
	return true;
}

/* The card's background into the buffer, unless it holds it already: a year's opening's cover wall (try_wall), the
 * blur of the card's cover once its 160 px thumbnail is cached (else at its art_ready), else the tint, its colour
 * fading to black by 85 % down, with an ordered dither across the RGB565 steps (np_gradient), so the panel shows no
 * bands. Without the buffer (no memory) the root's own gradient shows. */
static void try_blur(void) {
	if (s.wall_want && try_wall()) return;
	if (s.blur_want[0]) {
		if (s.blur && strcmp(s.blur_key, s.blur_want) == 0) {
			lv_obj_remove_flag(s.blur_img, LV_OBJ_FLAG_HIDDEN);
			return;
		}
		uint16_t *src = malloc((size_t)BLUR_PX * BLUR_PX * sizeof *src);
		if (src && thumbs_copy(s.blur_want, BLUR_PX, src) && bg_buffer()) {
			backdrop_page(src, BLUR_PX, s.blur, H, 100, 0, 0, 0.12); /* dithered by its upscale */
			nighttint_buf(s.blur, W, W, H);
			snprintf(s.blur_key, sizeof s.blur_key, "%s", s.blur_want);
			s.bg_tint = TINT_NONE_SHOWN;
			free(src);
			bg_show();
			return;
		}
		free(src);
	}
	if (s.blur && !s.blur_key[0] && s.bg_tint == s.tint) {
		lv_obj_remove_flag(s.blur_img, LV_OBJ_FLAG_HIDDEN);
		return;
	}
	if (!bg_buffer()) {
		lv_obj_add_flag(s.blur_img, LV_OBJ_FLAG_HIDDEN);
		return;
	}
	np_gradient(s.blur, W, H, s.tint, 0x000000, 0, H * 85 / 100);
	nighttint_buf(s.blur, W, W, H);
	s.blur_key[0] = 0;
	s.bg_tint = s.tint;
	bg_show();
}

/* ---- the cards ---------------------------------------------------------------- */

static void show_card(int card);
static void open_list(int which);

static void on_see_artists(lv_event_t *e) {
	(void)e;
	open_list(LIST_ARTISTS);
}

static void on_see_albums(lv_event_t *e) {
	(void)e;
	open_list(LIST_ALBUMS);
}

static void on_see_songs(lv_event_t *e) {
	(void)e;
	open_list(LIST_SONGS);
}

/* Opens the playlist page: after the click handler returns, since the stories (this button with them) close first. */
static void open_playlist_async(void *arg) {
	intptr_t id = (intptr_t)arg;
	recapview_close();
	nav_jump_next();
	nav_jump_state(SCR_PLAYLIST, id, NULL);
}

static void open_playlist(int64_t id) {
	if (id == 0) {
		ui_toast(tr("The playlist shows after the scan"));
		return;
	}
	lv_async_call(open_playlist_async, (void *)(intptr_t)id);
}

static bool playlist_exists(int64_t *id) {
	library_t *lib = ui_library();
	char name[64];
	recap_playlist_name(s.p, name, sizeof name);
	*id = lib ? library_playlist_find(lib, name) : 0;
	return *id != 0;
}

/* Card 6's button: make the Top 100 playlist, or open it once it is there. */
static void on_playlist(lv_event_t *e) {
	(void)e;
	int64_t id = 0;
	if (playlist_exists(&id)) {
		open_playlist(id);
		return;
	}
	library_t *lib = ui_library();
	userdata_t *ud = ui_userdata();
	if (!lib || !ud) {
		ui_toast(tr("Could not make the playlist"));
		return;
	}
	switch (recap_make_playlist(lib, ud, s.p, &id)) {
	case RECAP_PL_MADE:
		ui_toast(tr("Playlist made"));
		if (s.pl_label) lv_label_set_text(s.pl_label, tr("Open playlist"));
		break;
	case RECAP_PL_EXISTS: open_playlist(id); break;
	case RECAP_PL_EMPTY: ui_toast(tr("Songs not on the card")); break;
	case RECAP_PL_ERROR: ui_toast(tr("Could not make the playlist")); break;
	}
}

static void see_all(lv_obj_t *card, const char *label, lv_event_cb_t cb) {
	lv_obj_t *t = target(card, TEXT_X - 16, SEEALL_Y, 280, 64, cb);
	char line[96];
	snprintf(line, sizeof line, "%s \xE2\x80\xBA", label); /* U+203A */
	lv_obj_t *l = rc_text(t, &inter_medium_22, 16, 0, 248, line, 100);
	lv_obj_set_y(l, (64 - lv_font_get_line_height(&inter_medium_22)) / 2);
	rc_set_light(l);
}

/* The ink of text t in font f, from the top of its label: the highest glyph's top and the baseline (what LVGL's
 * label draws: a glyph's top is line_height - base_line - box_h - ofs_y down). */
void rc_ink(const lv_font_t *f, const char *t, int32_t *top, int32_t *base) {
	int32_t base_y = f->line_height - f->base_line, hi = base_y;
	for (const char *c = t; *c; c++) {
		lv_font_glyph_dsc_t g;
		if (lv_font_get_glyph_dsc(f, &g, (uint32_t)(unsigned char)*c, 0) && g.box_h) {
			int32_t gt = base_y - g.box_h - g.ofs_y;
			if (gt < hi) hi = gt;
		}
	}
	*top = hi;
	*base = base_y;
}

/* The caption, "You listened for", the hours, their unit and the lines under them, laid out by their ink (the 200 px
 * digits' line box is mostly air) with even gaps, the group a little above the middle of the card. */
static void card_hours(lv_obj_t *card) {
	enum { GAP = 30, NUM_X = 22, NUM_AVAIL = W - NUM_X - TEXT_X };
	lv_obj_t *cap = rc_caps(card, TEXT_X, 0, TEXT_W, s.title);
	lv_obj_t *lead = rc_text(card, &inter_regular_30, TEXT_X, 0, TEXT_W, tr("You listened for"), 100);
	char num[24];
	const char *unit = "hours";
	recap_amount(s.t.music_ms, num, sizeof num, &unit);
	lv_obj_t *n = lv_label_create(card);
	style_text(n, &recap_bold_200, ROLE_WHITE);
	/* A year's 1000 hours and more: closer digits first, then the number scaled down to fit, about its ink's top. */
	int32_t space = -8, w = lv_text_get_width(num, (uint32_t)strlen(num), &recap_bold_200, space);
	if (w > NUM_AVAIL) w = lv_text_get_width(num, (uint32_t)strlen(num), &recap_bold_200, space = -14);
	lv_obj_set_style_text_letter_space(n, space, 0);
	lv_label_set_text(n, num);
	int32_t n_top, n_base, u_top, u_base, l_top, l_base;
	rc_ink(&recap_bold_200, num, &n_top, &n_base);
	int scale = recap_fit_scale(w, NUM_AVAIL);
	if (scale != 256) {
		lv_obj_set_style_transform_pivot_x(n, 0, 0);
		lv_obj_set_style_transform_pivot_y(n, n_top, 0);
		lv_obj_set_style_transform_scale(n, scale, 0);
	}
	int32_t n_ink = (n_base - n_top) * scale / 256; /* digits sit on the baseline: no descenders */
	lv_obj_t *u = rc_text(card, &inter_bold_40, TEXT_X, 0, TEXT_W, unit, 100);
	rc_ink(&inter_bold_40, unit, &u_top, &u_base);
	rc_ink(&inter_regular_30, tr("You listened for"), &l_top, &l_base);
	char a[192], b[192], line[400];
	recap_minutes_line(s.t.music_ms, s.t.plays, a, sizeof a);
	recap_best_line(s.p, &s.t, b, sizeof b);
	snprintf(line, sizeof line, "%s%s%s", a, b[0] ? " " : "", b);
	lv_obj_t *para = kit_label(card, &inter_regular_24, ROLE_WHITE, TEXT_W);
	lv_label_set_long_mode(para, LV_LABEL_LONG_MODE_WRAP);
	lv_obj_set_height(para, LV_SIZE_CONTENT);
	lv_obj_set_style_text_opa(para, 204, 0);
	lv_label_set_text(para, line);
	lv_obj_update_layout(para);

	/* Offsets from the caption's top: the lead's baseline GAP over the digits' top, the unit's top GAP under their
	 * baseline, the lines GAP under the unit's baseline. */
	int32_t y_lead = lv_font_get_line_height(&inter_medium_18) + 14;
	int32_t y_num_ink = y_lead + l_base + GAP;
	int32_t y_unit = y_num_ink + n_ink + GAP - u_top;
	int32_t y_para = y_unit + u_base + GAP - 8; /* the lines' own top air (about 8 px at 24) */
	int32_t total = y_para + lv_obj_get_height(para);
	int32_t y0 = (H - total) / 2 - 24; /* a little above the middle */
	if (y0 < CLOSE_Y + CLOSE_SIZE + 8) y0 = CLOSE_Y + CLOSE_SIZE + 8;
	lv_obj_set_y(cap, y0);
	lv_obj_set_y(lead, y0 + y_lead);
	lv_obj_set_pos(n, NUM_X, y0 + y_num_ink - n_top);
	lv_obj_set_y(u, y0 + y_unit);
	lv_obj_set_pos(para, TEXT_X, y0 + y_para);
}

static void card_artist(lv_obj_t *card) {
	rc_caps(card, TEXT_X, 94, TEXT_W, tr("Your top artist"));
	toplist_t *l = &s.lists[LIST_ARTISTS];
	if (!l->n) return;
	const ud_top_row_t *r = &l->rows[0];
	rc_cover(card, (W - 400) / 2, 134, 400, 400, 18, rc_cover_at(l, 0)); /* the thumbnail's own size: no scaling */
	char sn[160], plays[64], share[192];
	rc_text_lines(card, &inter_bold_40, TEXT_X, 556, TEXT_W, 2, fmt_shown_name(r->title, sn, sizeof sn), 100);
	rc_plays_text(r->plays, plays, sizeof plays);
	rc_text(card, &inter_semibold_24, TEXT_X, 664, TEXT_W, plays, 87);
	/* TR: %d is a percentage, the share of all plays that were this artist: "12 % of everything you played". */
	snprintf(share, sizeof share, tr("%d %% of everything you played"), recap_share(r->plays, s.t.plays));
	rc_text(card, &inter_regular_20, TEXT_X, 702, TEXT_W, share, 67);
}

/* Cards 3 and 5: the top five, a cover, the rank, the name and a line each; then See all. */
static void card_ranked(lv_obj_t *card, int which, const char *heading, const char *more, lv_event_cb_t cb) {
	rc_caps(card, TEXT_X, 94, TEXT_W, heading);
	toplist_t *l = &s.lists[which];
	for (size_t i = 0; i < l->n && i < TOP_N; i++) {
		const ud_top_row_t *r = &l->rows[i];
		int32_t y = ROW_Y + (int32_t)i * ROW_PITCH;
		rc_cover(card, TEXT_X, y, ROW_COVER, 160, 12, rc_cover_at(l, i));
		char rank[8], plays[64], line[300], sn[160], sa[160];
		snprintf(rank, sizeof rank, "#%zu", i + 1);
		rc_set_light(rc_text(card, &inter_semibold_24, 132, y, 120, rank, 100));
		rc_text(card, &inter_semibold_26, 132, y + 28, W - 132 - TEXT_X,
			which == LIST_ARTISTS ? fmt_shown_name(r->title, sn, sizeof sn) : r->title, 100);
		rc_plays_text(r->plays, plays, sizeof plays);
		if (which == LIST_SONGS && r->artist[0])
			snprintf(line, sizeof line, "%s \xC2\xB7 %s", fmt_shown_name(r->artist, sa, sizeof sa), plays);
		else snprintf(line, sizeof line, "%s", plays);
		rc_text(card, type_secondary, 132, y + 62, W - 132 - TEXT_X, line, 75);
	}
	if (l->n) see_all(card, more, cb);
}

static void card_album(lv_obj_t *card) {
	rc_caps(card, TEXT_X, 94, TEXT_W, tr("Your top album"));
	toplist_t *l = &s.lists[LIST_ALBUMS];
	if (!l->n) return;
	const ud_top_row_t *r = &l->rows[0];
	rc_cover(card, (W - 368) / 2, 132, 368, 400, 18, rc_cover_at(l, 0));
	rc_text(card, &inter_bold_40, TEXT_X, 520, TEXT_W, r->title, 100);
	char plays[64], sa[160];
	rc_text(card, &inter_semibold_26, TEXT_X, 574, TEXT_W, fmt_shown_name(r->artist, sa, sizeof sa), 90);
	rc_plays_text(r->plays, plays, sizeof plays);
	rc_text(card, type_secondary, TEXT_X, 612, TEXT_W, plays, 70);
	if (l->n > 1) {
		const ud_top_row_t *r2 = &l->rows[1];
		char line[300];
		if (r2->artist[0]) snprintf(line, sizeof line, "#2  %s \xC2\xB7 %s", r2->title, fmt_shown_name(r2->artist, sa, sizeof sa));
		else snprintf(line, sizeof line, "#2  %s", r2->title);
		rc_text(card, &inter_regular_20, TEXT_X, 654, TEXT_W, line, 60);
	}
	see_all(card, tr("See all"), on_see_albums);
}

/* The summary's column: a caption and the top five names, ranked. */
static void summary_column(lv_obj_t *panel, int32_t x, int32_t w, const char *heading, const toplist_t *l) {
	lv_obj_t *c = rc_text(panel, &inter_medium_18, x, 22, w, heading, 67);
	lv_obj_set_style_text_letter_space(c, 2, 0);
	for (size_t i = 0; i < l->n && i < TOP_N; i++) {
		int32_t y = 56 + (int32_t)i * 40;
		char rank[4];
		snprintf(rank, sizeof rank, "%zu", i + 1);
		char sn[160];
		rc_set_light(rc_text(panel, &inter_semibold_24, x, y - 2, 24, rank, 100));
		rc_text(panel, type_secondary, x + 26, y, w - 26,
			l == &s.lists[LIST_ARTISTS] ? fmt_shown_name(l->rows[i].title, sn, sizeof sn) : l->rows[i].title, 100);
	}
}

static void card_summary(lv_obj_t *card) {
	rc_caps(card, TEXT_X, 78, TEXT_W, s.title);
	char head[192];
	/* TR: %s is the period, "October 2026" or "2026": "October 2026 in music". */
	snprintf(head, sizeof head, tr("%s in music"), s.title);
	lv_obj_t *h = kit_label(card, &inter_bold_40, ROLE_WHITE, W - 48);
	lv_label_set_long_mode(h, LV_LABEL_LONG_MODE_WRAP);
	lv_obj_set_height(h, LV_SIZE_CONTENT);
	lv_obj_set_pos(h, TEXT_X, 106);
	lv_label_set_text(h, head);
	lv_obj_update_layout(h);
	int32_t y = 106 + lv_obj_get_height(h) + 32;

	enum { PANEL_W = 432, PANEL_H = 356, PAD = 22, COL_GAP = 20 };
	lv_obj_t *panel = rc_box(card, 24, y, PANEL_W, PANEL_H);
	lv_obj_set_style_radius(panel, 22, 0);
	lv_obj_set_style_bg_opa(panel, 18, 0);
	lv_obj_set_style_bg_color(panel, lv_color_white(), 0);
	int32_t col_w = (PANEL_W - 2 * PAD - COL_GAP) / 2;
	summary_column(panel, PAD, col_w, tr("TOP ARTISTS"), &s.lists[LIST_ARTISTS]);
	summary_column(panel, PAD + col_w + COL_GAP, col_w, tr("TOP SONGS"), &s.lists[LIST_SONGS]);
	char amount[96], plays[24];
	recap_short_amount(s.t.music_ms, amount, sizeof amount);
	snprintf(plays, sizeof plays, "%u", s.t.plays);
	lv_obj_t *c = rc_text(panel, &inter_medium_18, PAD, 268, col_w, tr("TIME"), 67);
	lv_obj_set_style_text_letter_space(c, 2, 0);
	c = rc_text(panel, &inter_medium_18, PAD + col_w + COL_GAP, 268, col_w, tr("PLAYS"), 67);
	lv_obj_set_style_text_letter_space(c, 2, 0);
	rc_text(panel, &inter_bold_40, PAD, 292, col_w, amount, 100);
	rc_text(panel, &inter_bold_40, PAD + col_w + COL_GAP, 292, col_w, plays, 100);
	y += PANEL_H + 32;

	/* A white pill: the playlist glyph and the words, centred together. */
	lv_obj_t *b = target(card, 24, y, PANEL_W, KIT_BUTTON_H, on_playlist);
	lv_obj_set_style_opa(b, LV_OPA_COVER, LV_STATE_PRESSED);
	lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
	lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
	lv_obj_set_style_bg_color(b, nighttint_color(0xFFFFFF), 0);
	lv_obj_set_style_bg_color(b, nighttint_color(0xD0D0D0), LV_STATE_PRESSED);
	lv_obj_set_flex_flow(b, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(b, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_column(b, 10, 0);
	kit_icon(b, &icons_r28, ICON_PLAYLIST, ROLE_BLACK);
	lv_obj_t *bl = lv_label_create(b);
	style_text(bl, type_button, ROLE_BLACK);
	int64_t pid;
	lv_label_set_text(bl, playlist_exists(&pid) ? tr("Open playlist") : tr("Make Top 100 playlist"));
	s.pl_label = bl;
	y += KIT_BUTTON_H + 28;
	if (y + 24 <= H - 16) {
		lv_obj_t *hint = rc_text(card, &inter_regular_20, 0, y, W, tr("Tap left to go back"), 50);
		lv_obj_set_style_text_align(hint, LV_TEXT_ALIGN_CENTER, 0);
	}
}

static void clear_card(void) {
	if (s.vl) {
		vlist_destroy(s.vl);
		s.vl = NULL;
	}
	lv_obj_clean(s.card); /* the covers free their pixels with them, but the big one */
	s.pl_label = NULL;
	free_big();
	s.narts = 0;
	s.seeall = -1;
}

/* The card's song: its candidates tried in order until one is playable, quiet when none is; nothing when the card
 * keeps what plays (the countdown's first step) or before the stories' music has begun. A redraw of the same card asks
 * for the same song, which plays on. */
static void card_sound(void) {
	const ui_actions_t *a = ui_actions();
	if (!s.open || !s.sound || !a) return;
	recap_card_t kind = s.cards[s.at];
	if (recap_card_keeps(kind, s.cd_step)) return;
	int best = -1; /* the Month by month card's biggest month, when it is in the period's year (recapyear.c) */
	if (s.t.best_month[0] && atoi(s.t.best_month) == s.p.year) best = atoi(s.t.best_month + 5) - 1;
	if (best < 0 || best > 11) best = -1;
	recap_songs_in_t in = {
		.songs = s.lists[LIST_SONGS].rows,
		.artists = s.lists[LIST_ARTISTS].rows,
		.albums = s.lists[LIST_ALBUMS].rows,
		.nsongs = s.lists[LIST_SONGS].n,
		.nartists = s.lists[LIST_ARTISTS].n,
		.nalbums = s.lists[LIST_ALBUMS].n,
		.year = s.p.month != 0 ? NULL : &s.year,
		.best_month = best,
		.artist_songs = {s.subj_songs[0], s.subj_songs[1]},
		.nartist_songs = {s.nsubj_songs[0], s.nsubj_songs[1]},
		.album_songs = s.subj_songs[2],
		.nalbum_songs = s.nsubj_songs[2],
	};
	/* Each song once a story: what the cards before played and what a later card reveals go last. */
	const char *avoid[48];
	in.navoid = recap_story_avoid(s.cards, s.ncards, s.at, &in, avoid, 48);
	in.avoid = avoid;
	const char *songs[SOUND_TRIES];
	size_t n = recap_card_songs(kind, s.cd_step, &in, songs, SOUND_TRIES);
	for (size_t i = 0; i < n; i++)
		if (a->recap_sound_play && a->recap_sound_play(songs[i])) return;
	if (a->recap_sound_quiet) a->recap_sound_quiet();
}

static void paint_tint(uint32_t rgb) {
	s.light = light_of(rgb);
	s.tint = hold_dark(rgb, TINT_MAX_LUM);
	lv_obj_set_style_bg_color(s.root, nighttint_color(s.tint), 0); /* under the buffer; shows only without it */
}

static void show_card(int card) {
	clear_card();
	int prev = s.at;
	s.at = card;
	/* Arriving at the countdown sets its step; a redraw of the card itself (back from See all) keeps it. */
	if (s.cards[card] == RC_COUNTDOWN && prev != card)
		s.cd_step = recap_countdown_entry(prev == card + 1, s.lists[LIST_SONGS].n);
	recap_card_t kind = s.cards[card];
	paint_tint(tint_of(kind));
	for (int i = 0; i < s.ncards; i++) {
		lv_obj_remove_flag(s.segs[i], LV_OBJ_FLAG_HIDDEN);
		lv_obj_set_style_bg_opa(s.segs[i], i <= card ? LV_OPA_COVER : 77, 0);
	}
	s.blur_want[0] = 0;
	s.wall_want = kind == RC_OPENING;
	const cover_t *c = kind == RC_ARTIST ? rc_cover_at(&s.lists[LIST_ARTISTS], 0)
		: kind == RC_ALBUM ? rc_cover_at(&s.lists[LIST_ALBUMS], 0)
		: NULL;
	if (c) snprintf(s.blur_want, sizeof s.blur_want, "%s", c->cover);
	try_blur();
	switch (kind) {
	case RC_HOURS: card_hours(s.card); break;
	case RC_ARTIST: card_artist(s.card); break;
	case RC_ARTISTS: card_ranked(s.card, LIST_ARTISTS, tr("Your top artists"), tr("See all"), on_see_artists); break;
	case RC_ALBUM: card_album(s.card); break;
	case RC_COUNTDOWN: recapyear_countdown(s.card, &s.yr, s.cd_step, on_see_songs); break;
	case RC_SONGS: {
		char more[96];
		/* TR: %zu is how many songs the list has: "See all 100". */
		snprintf(more, sizeof more, tr("See all %zu"), s.lists[LIST_SONGS].n);
		card_ranked(s.card, LIST_SONGS, tr("Your top songs"), more, on_see_songs);
		break;
	}
	case RC_OPENING: recapyear_opening(s.card, &s.yr); break;
	case RC_MONTHS: recapyear_months(s.card, &s.yr); break;
	case RC_NUMBERS: recapyear_numbers(s.card, &s.yr); break;
	case RC_MONTH_TOPS: recapyear_month_tops(s.card, &s.yr); break;
	case RC_FIRST_LAST: recapyear_first_last(s.card, &s.yr); break;
	case RC_SUMMARY: card_summary(s.card); break;
	}
	card_sound(); /* a countdown step redraws the card: its reveal's song too */
}

/* ---- See all ---------------------------------------------------------------- */

static void on_list_back(lv_event_t *e) {
	(void)e;
	show_card(s.at);
}

/* A row's name and line run to its margin, which the fast-scroll bar moves in. */
static void row_size(lv_event_t *e) {
	lv_obj_t *r = lv_event_get_target(e);
	int32_t w = lv_obj_get_width(r) - LIST_TEXT_X - KIT_MARGIN;
	for (int32_t c = 2; c <= 3; c++)
		if (w > 0 && lv_obj_get_style_width(lv_obj_get_child(r, c), LV_PART_MAIN) != w) lv_obj_set_width(lv_obj_get_child(r, c), w);
}

/* A row as the Library's: the rank, a 64 px cover (in a clipping box, child 0), the name and a line. */
static lv_obj_t *make_row(void *ud, lv_obj_t *parent) {
	(void)ud;
	lv_obj_t *r = rc_box(parent, 0, 0, W, KIT_ROW_H);
	lv_obj_t *rank = kit_label(r, &inter_semibold_24, ROLE_WHITE, 48);
	lv_obj_set_style_text_align(rank, LV_TEXT_ALIGN_RIGHT, 0);
	lv_obj_set_pos(rank, 8, (KIT_ROW_H - lv_font_get_line_height(&inter_semibold_24)) / 2);
	rc_set_light(rank);
	lv_obj_t *b = rc_box(r, 68, (KIT_ROW_H - LIST_COVER) / 2, LIST_COVER, LIST_COVER);
	lv_obj_set_style_radius(b, KIT_R_COVER_M, 0);
	lv_obj_set_style_clip_corner(b, true, 0);
	style_bg(b, ROLE_SURFACE);
	lv_obj_t *art = rows_art_create(b, LIST_COVER);
	rows_art_set_bg(art, ROLE_SURFACE);
	lv_obj_set_pos(art, 0, 0);
	lv_obj_t *t = kit_label(r, &inter_semibold_26, ROLE_WHITE, W - LIST_TEXT_X - KIT_MARGIN);
	lv_obj_set_pos(t, LIST_TEXT_X, 8);
	lv_obj_t *l = kit_label(r, type_secondary, ROLE_WHITE, W - LIST_TEXT_X - KIT_MARGIN);
	lv_obj_set_pos(l, LIST_TEXT_X, 44);
	lv_obj_set_style_text_opa(l, 190, 0);
	lv_obj_add_event_cb(r, row_size, LV_EVENT_SIZE_CHANGED, NULL);
	return r;
}

static void bind_row(void *ud, lv_obj_t *row, size_t i) {
	(void)ud;
	if (s.seeall < 0) return;
	toplist_t *l = &s.lists[s.seeall];
	if (i >= l->n) return;
	const ud_top_row_t *r = &l->rows[i];
	const cover_t *c = rc_cover_at(l, i);
	char rank[24], plays[64], line[300];
	snprintf(rank, sizeof rank, "%zu", i + 1);
	kit_label_set(lv_obj_get_child(row, 0), rank);
	lv_obj_t *art = lv_obj_get_child(lv_obj_get_child(row, 1), 0);
	if (c->cover[0]) {
		lib_album_t al;
		memset(&al, 0, sizeof al);
		snprintf(al.cover, sizeof al.cover, "%s", c->cover);
		al.color = c->color;
		rows_art_bind(art, &al);
		lv_obj_remove_flag(art, LV_OBJ_FLAG_HIDDEN);
	} else {
		lv_obj_add_flag(art, LV_OBJ_FLAG_HIDDEN); /* the box's blank surface */
	}
	char sn[160], sa[160];
	kit_label_set(lv_obj_get_child(row, 2), s.seeall == LIST_ARTISTS ? fmt_shown_name(r->title, sn, sizeof sn) : r->title);
	rc_plays_text(r->plays, plays, sizeof plays);
	if (s.seeall != LIST_ARTISTS && r->artist[0])
		snprintf(line, sizeof line, "%s \xC2\xB7 %s", fmt_shown_name(r->artist, sa, sizeof sa), plays);
	else snprintf(line, sizeof line, "%s", plays);
	kit_label_set(lv_obj_get_child(row, 3), line);
}

static void open_list(int which) {
	static const char *const titles[LIST_COUNT] = {TR_MARK("Top artists"), TR_MARK("Top albums"), TR_MARK("Top songs")};
	int at = s.at;
	clear_card();
	s.at = at;
	s.seeall = which;
	s.blur_want[0] = 0; /* the tint under a list */
	s.wall_want = false;
	try_blur();
	for (int i = 0; i < RECAP_MAX_CARDS; i++) lv_obj_add_flag(s.segs[i], LV_OBJ_FLAG_HIDDEN);
	lv_obj_t *back = target(s.card, 0, CLOSE_Y, KIT_BAR_TARGET, KIT_BAR_TARGET, on_list_back);
	lv_obj_center(kit_icon(back, &icons_r32, ICON_CARET_LEFT, ROLE_WHITE));
	rc_text(s.card, type_title, KIT_BAR_TARGET, CLOSE_Y + (KIT_BAR_TARGET - lv_font_get_line_height(type_title)) / 2,
		CLOSE_X - KIT_BAR_TARGET, tr(titles[which]), 100);
	lv_obj_t *area = rc_box(s.card, 0, LIST_TOP, W, H - LIST_TOP);
	s.vl = vlist_create(area, KIT_ROW_H, 0, make_row, bind_row, NULL);
	if (!s.vl) return;
	vlist_set_bottom_pad(s.vl, 24);
	vlist_set_fastscroll(s.vl, NULL, NULL);
	vlist_set_fastscroll_to_bottom(s.vl, true); /* the recap has no mini player under it */
	vlist_set_count(s.vl, s.lists[which].n);
}

/* ---- open, close, touch -------------------------------------------------------- */

static void set_y(void *var, int32_t v) {
	(void)var;
	s.y = v;
	lv_obj_set_y(s.frozen ? s.snap : s.root, v);
}

/* As the Control Panel's: each frame of a pull redrew the whole overlay (the 480 x 800 background, the big digits'
 * glyphs, the covers) and the page it uncovers, and on the R1 a third of them missed a refresh. The pull moves one
 * picture of it instead, taken as it begins, until it rests at the top again or closes. What changes under the
 * picture meanwhile (a cover coming in) shows at the thaw. Without the memory the live tree moves, as before. */
static void freeze(void) {
	if (s.frozen) return;
	s.snap_px = malloc((size_t)W * H * 2);
	if (!s.snap_px) return;
	lv_draw_buf_init(&s.snap_buf, W, H, LV_COLOR_FORMAT_RGB565, W * 2, s.snap_px, (uint32_t)W * H * 2);
	if (lv_snapshot_take_to_draw_buf(s.root, LV_COLOR_FORMAT_RGB565, &s.snap_buf) != LV_RESULT_OK) {
		free(s.snap_px);
		s.snap_px = NULL;
		return;
	}
	lv_image_cache_drop(&s.snap_buf);
	lv_image_set_src(s.snap, &s.snap_buf);
	lv_obj_set_y(s.snap, s.y);
	lv_obj_remove_flag(s.snap, LV_OBJ_FLAG_HIDDEN);
	lv_obj_add_flag(s.root, LV_OBJ_FLAG_HIDDEN);
	s.frozen = true;
}

static void thaw(void) {
	if (!s.frozen) return;
	s.frozen = false;
	lv_obj_set_y(s.root, s.y);
	lv_obj_remove_flag(s.root, LV_OBJ_FLAG_HIDDEN);
	lv_obj_add_flag(s.snap, LV_OBJ_FLAG_HIDDEN);
	lv_image_set_src(s.snap, NULL);
	lv_image_cache_drop(&s.snap_buf);
	free(s.snap_px);
	s.snap_px = NULL;
}

static void finish_close(void) {
	if (!s.open) return;
	if (s.sound) { /* every close comes here, once: the snippet fades out, the voice and the music go back */
		const ui_actions_t *a = ui_actions();
		s.sound = false;
		if (a && a->recap_sound_end) a->recap_sound_end();
	}
	lv_anim_delete(&s, set_y);
	thaw();
	clear_card();
	free_blur();
	s.blur_want[0] = 0;
	s.wall_want = false;
	for (int i = 0; i < LIST_COUNT; i++) list_free(&s.lists[i]);
	subj_free();
	lv_obj_add_flag(s.root, LV_OBJ_FLAG_HIDDEN);
	set_y(NULL, 0);
	s.open = false;
	s.held = s.swallow = false;
	edgepull_reset(&s.g, INT32_MAX, PULL_LOCK, PULL_COMMIT);
	edgepull_set_flick(&s.g, FLICK_PX, FLICK_SPEED);
	minibar_uncover(); /* a cover deferred while the mini player was under it */
}

static void slide_done(lv_anim_t *a) {
	(void)a;
	if (s.y >= H) finish_close();
	else if (s.y == 0) thaw();
}

static void slide(int32_t to) {
	lv_anim_delete(&s, set_y);
	uint32_t ms = (uint32_t)LV_ABS(to - s.y) * SLIDE_MS / H;
	if (ms == 0) {
		set_y(NULL, to);
		slide_done(NULL);
		return;
	}
	lv_anim_t a;
	lv_anim_init(&a);
	lv_anim_set_var(&a, &s);
	lv_anim_set_exec_cb(&a, set_y);
	lv_anim_set_values(&a, s.y, to);
	lv_anim_set_duration(&a, ms);
	lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
	lv_anim_set_completed_cb(&a, slide_done);
	a.act_time = 16; /* a refresh: the next frame already moves, rather than showing the start again */
	lv_anim_start(&a);
}

static void on_close(lv_event_t *e) {
	(void)e;
	minibar_uncover();
	slide(H);
}

/* A tap at x on the card shown: the left half back, the right half on (the countdown's reveals first). */
static void step(int32_t x) {
	if (s.cards[s.at] == RC_COUNTDOWN) {
		int next = recap_countdown_tap(s.cd_step, s.lists[LIST_SONGS].n, x);
		if (next >= 0) { /* a step redraws the card in place */
			s.cd_step = next;
			show_card(s.at);
			return;
		}
		int to = next == RECAP_CD_BACK ? s.at - 1 : s.at + 1;
		if (to >= 0 && to < s.ncards) show_card(to);
		return;
	}
	int to = recap_tap_card(s.at, s.ncards, x);
	if (to >= 0) show_card(to);
}

/* Left half back, right half on; the X, See all and the button are targets of their own. */
static void on_tap(lv_event_t *e) {
	(void)e;
	lv_indev_t *in = lv_indev_active();
	if (!s.open || s.seeall >= 0 || s.y != 0 || !in) return;
	lv_point_t pt;
	lv_indev_get_point(in, &pt);
	step(pt.x);
}

/* The side keys tap at the screen's edges. */
void ui_recap_key(bool next) {
	if (!s.ready || !s.open || s.seeall >= 0 || s.y != 0) return;
	step(next ? W - 1 : 0);
}

/* The picture is opaque, the whole screen's worth: a redraw inside it starts there and not at the page under it (LVGL
 * takes an image for one that may have holes). */
static void on_snap_cover(lv_event_t *e) {
	lv_cover_check_info_t *info = lv_event_get_param(e);
	lv_obj_t *img = lv_event_get_target_obj(e);
	if (info->res != LV_COVER_RES_MASKED && lv_area_is_in(info->area, &img->coords, 0)) info->res = LV_COVER_RES_COVER;
}

void recapview_create(lv_obj_t *parent) {
	memset(&s, 0, sizeof s);
	s.seeall = -1;
	s.root = lv_obj_create(parent);
	lv_obj_remove_style_all(s.root);
	lv_obj_set_pos(s.root, 0, 0);
	lv_obj_set_size(s.root, W, H);
	lv_obj_remove_flag(s.root, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(s.root, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);
	/* The tint: the card's colour fading to black (an opaque gradient covers what is under it). */
	lv_obj_set_style_bg_opa(s.root, LV_OPA_COVER, 0);
	lv_obj_set_style_bg_grad_color(s.root, lv_color_black(), 0);
	lv_obj_set_style_bg_grad_dir(s.root, LV_GRAD_DIR_VER, 0);
	lv_obj_set_style_bg_main_stop(s.root, 0, 0);
	lv_obj_set_style_bg_grad_stop(s.root, 217, 0); /* black from 85 % down */
	lv_obj_add_event_cb(s.root, on_tap, LV_EVENT_CLICKED, NULL);

	s.blur_img = lv_image_create(s.root);
	lv_obj_remove_flag(s.blur_img, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_pos(s.blur_img, 0, 0);
	lv_obj_add_flag(s.blur_img, LV_OBJ_FLAG_HIDDEN);
	s.card = rc_box(s.root, 0, 0, W, H);

	for (int i = 0; i < RECAP_MAX_CARDS; i++) { /* placed at the open, for the period's count */
		s.segs[i] = rc_box(s.root, 0, SEG_Y, 0, SEG_H);
		lv_obj_set_style_radius(s.segs[i], 2, 0);
		lv_obj_set_style_bg_color(s.segs[i], lv_color_white(), 0);
		lv_obj_add_flag(s.segs[i], LV_OBJ_FLAG_HIDDEN);
	}
	s.close = target(s.root, CLOSE_X, CLOSE_Y, CLOSE_SIZE, CLOSE_SIZE, on_close);
	lv_obj_center(kit_icon(s.close, &icons_r32, ICON_X_CIRCLE, ROLE_WHITE));
	/* The root's picture while frozen: its next sibling, so in its place in the stack. Clickable, as the root is, so a
	 * press on it reaches nothing under it. */
	s.snap = lv_image_create(parent);
	lv_obj_set_pos(s.snap, 0, 0);
	lv_obj_add_flag(s.snap, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);
	lv_obj_add_event_cb(s.snap, on_snap_cover, LV_EVENT_COVER_CHECK, NULL);
	edgepull_reset(&s.g, INT32_MAX, PULL_LOCK, PULL_COMMIT);
	edgepull_set_flick(&s.g, FLICK_PX, FLICK_SPEED);
	s.ready = true;
}

/* The period's segments spaced over SEG_W, the rest hidden. */
static void place_segs(void) {
	for (int i = 0; i < RECAP_MAX_CARDS; i++) {
		if (i >= s.ncards) {
			lv_obj_add_flag(s.segs[i], LV_OBJ_FLAG_HIDDEN);
			continue;
		}
		int32_t x0 = SEG_X + i * (SEG_W + SEG_GAP) / s.ncards, x1 = SEG_X + (i + 1) * (SEG_W + SEG_GAP) / s.ncards - SEG_GAP;
		lv_obj_set_pos(s.segs[i], x0, SEG_Y);
		lv_obj_set_size(s.segs[i], x1 - x0, SEG_H);
	}
}

/* A year's own data: its months, counts, days (the longest run) and first and last play, their covers looked up. */
static void year_load(const char *from, const char *to) {
	static char days[366][11];
	memset(&s.year, 0, sizeof s.year);
	memset(&s.yr, 0, sizeof s.yr);
	s.yr.p = s.p;
	s.yr.t = &s.t;
	s.yr.y = &s.year;
	s.yr.lists = s.lists;
	userdata_t *ud = ui_userdata();
	if (!ud) return;
	if (!userdata_recap_year(ud, from, to, &s.year)) memset(&s.year, 0, sizeof s.year);
	size_t n = userdata_recap_days(ud, from, to, days, sizeof days / sizeof *days);
	s.yr.run = recap_longest_run((const char (*)[11])days, n);
	for (int i = 0; i < 12; i++) {
		if (!s.year.month_top[i].plays) continue;
		rc_resolve(&s.yr.month_covers[i], s.year.month_top[i].album_identity);
		rc_resolve(&s.yr.month_album_covers[i], s.year.month_album[i]);
	}
	if (s.year.first.plays) rc_resolve(&s.yr.first_cover, s.year.first.album_identity);
	if (s.year.last.plays) rc_resolve(&s.yr.last_cover, s.year.last.album_identity);
}

void recapview_open(recap_period_t p) {
	if (!s.ready) return;
	recapview_close();
	s.p = p;
	recap_title(p, s.title, sizeof s.title);
	char from[11], to[11];
	recap_range(p, from, to);
	memset(&s.t, 0, sizeof s.t);
	userdata_t *ud = ui_userdata();
	if (ud) userdata_recap_totals(ud, from, to, &s.t);
	list_load(&s.lists[LIST_ARTISTS], UD_TOP_ARTISTS, CAP_ARTISTS, from, to);
	list_load(&s.lists[LIST_ALBUMS], UD_TOP_ALBUMS, CAP_ALBUMS, from, to);
	list_load(&s.lists[LIST_SONGS], UD_TOP_SONGS, CAP_SONGS, from, to);
	subj_load(from, to);
	s.ncards = (int)recap_cards(p, s.cards);
	place_segs();
	if (p.month == 0) year_load(from, to);
	s.open = true;
	lv_obj_remove_flag(s.root, LV_OBJ_FLAG_HIDDEN);
	show_card(0);
	const ui_actions_t *a = ui_actions();
	if (a && a->recap_sound_begin) {
		a->recap_sound_begin();
		s.sound = true;
		card_sound();
	}
	set_y(NULL, H);
	slide(0);

	char key[8];
	recap_key(p, key);
	if (recap_is_new(p, prefs_get("recap.seen", ""))) {
		prefs_set("recap.seen", key); /* a failure is logged */
		recap_page_seen(p);          /* the page under it drops its "New" */
	}
}

void recapview_close(void) {
	finish_close();
}

int32_t recapview_opaque_top(void) {
	return s.open ? s.y : -1;
}

bool recapview_is_open(void) {
	return s.ready && s.open;
}

lv_obj_t *recapview_root(void) {
	return s.root;
}

/* As nowplaying.c's: LVGL drops the press under the finger, so nothing under it clicks. */
static void lock_touch(void) {
	lv_indev_t *pointer = lv_indev_active();
	if (pointer) {
		lv_indev_reset(pointer, NULL);
		lv_indev_wait_release(pointer);
	}
}

static void pull_reset(void) {
	edgepull_reset(&s.g, INT32_MAX, PULL_LOCK, PULL_COMMIT);
	edgepull_set_flick(&s.g, FLICK_PX, FLICK_SPEED);
}

/* While open every touch is the stories': a swipe down anywhere (but on a See all list scrolled down, which scrolls
 * back first) moves the overlay with the finger, and closes it past PULL_COMMIT or on a flick, else it goes back. */
bool recapview_touch(bool pressed, int32_t x, int32_t y, uint32_t now) {
	if (!s.ready || !s.open) return false;
	bool fresh = pressed && !s.touching;
	s.touching = pressed;
	if (sheet_is_open()) { /* a sheet over it (USB) has the touch */
		pull_reset();
		touch_set_gesture_active(false);
		if (!lv_anim_get(&s, set_y)) {
			if (s.y != 0) slide(0);
			else thaw(); /* a pull back at its start: no slide will end it */
		}
		s.swallow = pressed; /* the rest of a touch that met the sheet is nobody's, though it closes */
		sheet_touch(pressed, x, y, now);
		return true;
	}
	if (s.swallow || lv_anim_get(&s, set_y)) { /* a slide finishes on its own */
		pull_reset();
		s.swallow = pressed;
		return true;
	}
	/* A press on the list's fast-scroll bar is the bar's too: no pull. */
	if (fresh) s.held = s.vl && (vlist_scroll_y(s.vl) > 0 || vlist_fastscroll_hit(s.vl, x, y));
	if (s.held) {
		pull_reset();
		if (!pressed) s.held = false;
		return true;
	}
	int32_t dy;
	switch (edgepull_feed(&s.g, pressed, x, y, now, &dy)) {
	case SWIPE_BEGIN:
		lock_touch();
		touch_set_gesture_active(true);
		minibar_uncover(); /* the bar shows under it from here */
		freeze();
		set_y(NULL, dy);
		break;
	case SWIPE_MOVE:
		set_y(NULL, dy > H ? H : dy);
		break;
	case SWIPE_COMMIT: /* the distance, or a flick */
		slide(H);
		break;
	case SWIPE_CANCEL:
		slide(0);
		break;
	default:
		break;
	}
	return true; /* nothing moves under it */
}

void recapview_art_ready(void) {
	if (!recapview_is_open()) return;
	try_blur();
	bind_big();
	for (int i = 0; i < s.narts; i++) bind_slot(&s.arts[i]);
	if (s.vl) vlist_rebind(s.vl);
}
