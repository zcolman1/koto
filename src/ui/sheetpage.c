#include "src/ui/sheetpage.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/nighttint.h"
#include "src/ui/nowplaying.h"
#include "src/ui/nplogic.h"
#include "src/ui/sheet.h"
#include "src/ui/theme.h"
#include "src/ui/thumbs.h"
#include "src/ui/touch.h"
#include "src/ui/ui.h"

#define W 480
#define H 800
#define SQUARE 64 /* the strip's cover and play/pause */
#define TEXT_X 92
#define TEXT_W 292
#define PAGES_MAX 2

/* The strip's cover, one for every page: each page's image shows the same pixels. */
static uint16_t cover_px[SQUARE * SQUARE]; /* static, never freed */
static struct {
	lv_image_dsc_t dsc;
	char key[17]; /* the cover wanted, "" for none */
	bool have;    /* cover_px holds it */
	int warmth;   /* the night tint cover_px has */
	sheetpage_t *pages[PAGES_MAX];
	size_t n;
	int32_t radius;
	bool covered;
	void (*cover_cb)(bool covered);
} sp;

/* ---- small builders ------------------------------------------------------------ */

void sheetpage_set_text(lv_obj_t *l, const char *t) {
	const char *old = lv_label_get_text(l);
	if (!old || strcmp(old, t) != 0) lv_label_set_text(l, t);
}

void sheetpage_fit_row(lv_obj_t *row, uint32_t first, int32_t text_x, int32_t right_inset) {
	int32_t w = lv_obj_get_width(row), x = w - right_inset;
	if (w <= 0) return; /* not laid out yet */
	uint32_t n = lv_obj_get_child_count(row);
	lv_obj_t *right = lv_obj_get_child(row, (int32_t)n - 1);
	if (lv_obj_get_style_x(right, LV_PART_MAIN) == x) return;
	lv_obj_set_x(right, x);
	for (uint32_t i = first; i + 1 < n; i++) lv_obj_set_width(lv_obj_get_child(row, (int32_t)i), x - 8 - text_x);
}

void sheetpage_show(lv_obj_t *o, bool on) {
	if (on) lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
	else lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
}

lv_obj_t *sheetpage_box(lv_obj_t *parent, int32_t x, int32_t y, int32_t w, int32_t h) {
	lv_obj_t *o = lv_obj_create(parent);
	lv_obj_remove_style_all(o);
	lv_obj_set_pos(o, x, y);
	lv_obj_set_size(o, w, h);
	lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	return o;
}

lv_obj_t *sheetpage_filled(lv_obj_t *parent, int32_t x, int32_t y, int32_t w, int32_t h, role_t bg) {
	lv_obj_t *o = sheetpage_box(parent, x, y, w, h);
	style_bg(o, bg);
	return o;
}

lv_obj_t *sheetpage_label(lv_obj_t *parent, const lv_font_t *font, role_t role, int32_t x, int32_t y, int32_t w) {
	lv_obj_t *l = lv_label_create(parent);
	style_text(l, font, role);
	lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
	lv_obj_set_pos(l, x, y);
	lv_obj_set_size(l, w, lv_font_get_line_height(font)); /* one line: DOTS needs a height */
	lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);
	lv_label_set_text(l, "");
	return l;
}

void sheetpage_two_lines(lv_obj_t *parent, int32_t x, int32_t y, int32_t h, int32_t w, const lv_font_t *f1, role_t r1,
                         const lv_font_t *f2, role_t r2, lv_obj_t **first, lv_obj_t **second) {
	int32_t h1 = lv_font_get_line_height(f1);
	int32_t top = y + (h - h1 - lv_font_get_line_height(f2)) / 2;
	lv_obj_t *a = sheetpage_label(parent, f1, r1, x, top, w), *b = sheetpage_label(parent, f2, r2, x, top + h1, w);
	if (first) *first = a;
	if (second) *second = b;
}

lv_obj_t *sheetpage_centred(lv_obj_t *parent, const lv_font_t *font, role_t role, const char *text) {
	lv_obj_t *l = lv_label_create(parent);
	style_text(l, font, role);
	lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);
	lv_label_set_text(l, text);
	lv_obj_center(l);
	return l;
}

void sheetpage_lock_touch(void) {
	lv_indev_t *pointer = lv_indev_active();
	if (pointer) {
		lv_indev_reset(pointer, NULL);
		lv_indev_wait_release(pointer);
	}
}

bool sheetpage_gesture_begins(void) {
	sheetpage_lock_touch();
	if (!sheet_is_open()) return true;
	sheet_close();
	return false;
}

/* ---- the slide ----------------------------------------------------------------- */

bool sheetpage_covering(void) {
	if (sp.radius > 0) return false;
	for (size_t i = 0; i < sp.n; i++) {
		const sheetpage_t *p = sp.pages[i];
		if (p->ready && p->open && !p->sliding && sheetpage_shown(p) && p->y <= 0) return true;
	}
	return false;
}

int32_t sheetpage_opaque_top(void) {
	int32_t best = -1;
	int32_t base = nowplaying_top();
	if (base < 0) base = 0;
	for (size_t i = 0; i < sp.n; i++) {
		const sheetpage_t *p = sp.pages[i];
		if (!p->ready || !sheetpage_shown(p)) continue;
		int32_t top = base + p->y + sp.radius;
		if (top > 0 && top < H && (best < 0 || top < best)) best = top;
	}
	return best;
}

void sheetpage_set_cover_cb(void (*cb)(bool covered)) {
	sp.cover_cb = cb;
}

static void sync_cover(void) {
	bool cov = sheetpage_covering();
	if (cov == sp.covered) return;
	sp.covered = cov;
	if (sp.cover_cb) sp.cover_cb(cov);
}

static void set_page_y(sheetpage_t *p, int32_t v) {
	p->y = v;
	lv_obj_set_y(p->root, v);
	sync_cover();
}

static void page_y(void *var, int32_t v) {
	set_page_y(var, v);
}

static void page_done(lv_anim_t *a) {
	sheetpage_t *p = lv_anim_get_user_data(a);
	p->sliding = false;
	if (!p->open) sheetpage_show(p->root, false);
	sync_cover();
}

/* Slides the page to y `to`, a whole height per NP_SLIDE_MS, easing out. */
static void page_slide(sheetpage_t *p, int32_t to) {
	lv_anim_delete(p, page_y);
	int32_t from = p->y;
	uint32_t ms = (uint32_t)abs(to - from) * NP_SLIDE_MS / H;
	p->sliding = true;
	sync_cover();
	if (ms == 0) {
		set_page_y(p, to);
		p->sliding = false;
		if (!p->open) sheetpage_show(p->root, false);
		sync_cover();
		return;
	}
	lv_anim_t a;
	lv_anim_init(&a);
	lv_anim_set_var(&a, p);
	lv_anim_set_user_data(&a, p);
	lv_anim_set_exec_cb(&a, page_y);
	lv_anim_set_values(&a, from, to);
	lv_anim_set_duration(&a, ms);
	lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
	lv_anim_set_completed_cb(&a, page_done);
	lv_anim_start(&a);
}

void sheetpage_begin_open(sheetpage_t *p) {
	p->open = true;
	if (lv_obj_has_flag(p->root, LV_OBJ_FLAG_HIDDEN)) set_page_y(p, H);
	sheetpage_show(p->root, true);
	sync_cover();
}

void sheetpage_rise(sheetpage_t *p) {
	page_slide(p, 0);
}

void sheetpage_pull(sheetpage_t *p, int32_t dy) {
	lv_anim_delete(p, page_y);
	p->sliding = false;
	set_page_y(p, np_sheet_y(true, dy, H));
}

void sheetpage_lower(sheetpage_t *p) {
	p->open = false;
	page_slide(p, H);
}

void sheetpage_hide_now(sheetpage_t *p) {
	p->open = false;
	lv_anim_delete(p, page_y);
	p->sliding = false;
	set_page_y(p, H);
	sheetpage_show(p->root, false);
	sync_cover();
}

bool sheetpage_shown(const sheetpage_t *p) {
	return !lv_obj_has_flag(p->root, LV_OBJ_FLAG_HIDDEN);
}

/* ---- the strip's feed ------------------------------------------------------------ */

/* cover_px holds the copy (sp.have) or nothing: tinted, onto every page's strip. */
static void cover_in(void) {
	if (sp.have) nighttint_buf(cover_px, SQUARE, SQUARE, SQUARE);
	sp.warmth = nighttint_warmth();
	if (sp.have) lv_image_cache_drop(&sp.dsc); /* the pixels changed under the same source */
	for (size_t i = 0; i < sp.n; i++) {
		if (sp.have) {
			lv_image_set_src(sp.pages[i]->s_img, &sp.dsc);
			lv_obj_invalidate(sp.pages[i]->s_img);
		}
		sheetpage_show(sp.pages[i]->s_img, sp.have);
	}
}

static void load_cover(void) {
	sp.have = sp.key[0] && thumbs_copy(sp.key, SQUARE, cover_px);
	cover_in();
}

void sheetpage_play(bool playing) {
	for (size_t i = 0; i < sp.n; i++) playicon_set(&sp.pages[i]->s_play_icon, ui_playing_path(), playing);
}

void sheetpage_now(const char *title, const char *artist, const char *cover_key, bool playing) {
	for (size_t i = 0; i < sp.n; i++) {
		sheetpage_set_text(sp.pages[i]->s_title, title ? title : "");
		sheetpage_set_text(sp.pages[i]->s_artist, artist ? artist : "");
	}
	sheetpage_play(playing);
	const char *key = cover_key ? cover_key : "";
	if (strcmp(sp.key, key) != 0 || !sp.have) {
		snprintf(sp.key, sizeof sp.key, "%s", key);
		load_cover();
	}
}

/* Another night tint: the cover copied again under it. Out of the cache, it shows as it was until art_ready brings it
 * (a miss does not write cover_px), not the placeholder for a moment. */
static void on_style(void) {
	if (sp.have && sp.warmth != nighttint_warmth() && thumbs_copy(sp.key, SQUARE, cover_px)) cover_in();
}

void sheetpage_art_ready(void) {
	if (!sp.have && sp.key[0]) load_cover();
	else on_style();
}

void sheetpage_background(const lv_image_dsc_t *gradient) {
	for (size_t i = 0; i < sp.n; i++) {
		if (gradient) {
			lv_image_set_src(sp.pages[i]->grad, gradient); /* Now Playing dropped the cache for its new pixels */
			lv_obj_invalidate(sp.pages[i]->grad);
		}
		sheetpage_show(sp.pages[i]->grad, gradient != NULL);
	}
}

uint32_t sheetpage_rgb(const sheetpage_t *p, int32_t y) {
	const lv_image_dsc_t *d = lv_image_get_src(p->grad);
	if (!d || lv_obj_has_flag(p->grad, LV_OBJ_FLAG_HIDDEN) || d->header.cf != LV_COLOR_FORMAT_RGB565) return 0;
	if (y < 0) y = 0;
	if (y >= (int32_t)d->header.h) y = (int32_t)d->header.h - 1;
	const uint16_t *px = (const uint16_t *)(d->data + (size_t)y * d->header.stride);
	uint32_t r = 0, g = 0, b = 0;
	for (int i = 0; i < 8; i++) {
		uint16_t c = px[16 + i * 8];
		r += c >> 11, g += c >> 5 & 63, b += c & 31;
	}
	return r * 255 / (31 * 8) << 16 | g * 255 / (63 * 8) << 8 | b * 255 / (31 * 8);
}

void sheetpage_set_radius(int32_t r) {
	sp.radius = r;
	for (size_t i = 0; i < sp.n; i++) {
		lv_obj_set_style_radius(sp.pages[i]->root, r, 0);
		lv_obj_set_style_radius(sp.pages[i]->grad, r, 0);
	}
	sync_cover();
}

/* ---- the swipe down ---------------------------------------------------------------- */

void sheetpage_touch_begin(sheetpage_t *p, int32_t dead_top) {
	pulldown_reset(&p->close, dead_top, INT32_MAX);
}

sheetpage_close_t sheetpage_close_feed(sheetpage_t *p, bool pressed, int32_t x, int32_t y, uint32_t now) {
	int32_t d;
	if (pulldown_feed(&p->close, pressed, x, y, now, &d) != SWIPE_BEGIN) return SHEETPAGE_PENDING;
	if (!sheetpage_gesture_begins()) return SHEETPAGE_SWALLOW;
	touch_set_gesture_active(true);
	lv_anim_delete(p, page_y);
	set_page_y(p, np_sheet_y(false, d, H));
	return SHEETPAGE_CLOSING;
}

void sheetpage_close_follow(sheetpage_t *p, bool pressed, int32_t x, int32_t y, uint32_t now) {
	int32_t d;
	switch (pulldown_feed(&p->close, pressed, x, y, now, &d)) {
	case SWIPE_MOVE:
		set_page_y(p, np_sheet_y(false, d, H));
		break;
	case SWIPE_COMMIT:
		p->lower();
		break;
	case SWIPE_CANCEL:
		page_slide(p, 0);
		break;
	default:
		break;
	}
}

/* ---- construction ------------------------------------------------------------------ */

static void on_strip(lv_event_t *e) {
	((sheetpage_t *)lv_event_get_user_data(e))->lower();
}

static void on_play(lv_event_t *e) {
	const ui_actions_t *a = ui_actions();
	if (((sheetpage_t *)lv_event_get_user_data(e))->open && a && a->playpause) a->playpause();
}

static void make_strip(sheetpage_t *p) {
	lv_obj_t *strip = sheetpage_box(p->root, 0, 0, W, SHEETPAGE_STRIP_H);
	lv_obj_add_flag(strip, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(strip, on_strip, LV_EVENT_CLICKED, p);

	lv_obj_t *grab = sheetpage_filled(strip, W / 2 - 20, 6, 40, 4, ROLE_TEXT_DIM); /* centred at (240, 8) */
	lv_obj_set_style_radius(grab, 2, 0);

	lv_obj_t *art = sheetpage_filled(strip, 16, 16, SQUARE, SQUARE, ROLE_PRESSED); /* the square until there is a cover */
	p->s_img = lv_image_create(art);
	lv_obj_remove_flag(p->s_img, LV_OBJ_FLAG_CLICKABLE);
	sheetpage_show(p->s_img, false);

	sheetpage_two_lines(strip, TEXT_X, 0, SHEETPAGE_STRIP_H, TEXT_W, type_body, ROLE_TEXT, type_secondary,
	                    ROLE_TEXT_DIM, &p->s_title, &p->s_artist);

	lv_obj_t *play = sheetpage_box(strip, 400, 16, SQUARE, SQUARE);
	lv_obj_set_style_radius(play, LV_RADIUS_CIRCLE, 0);
	style_pressable(play, ROLE_CTL_FILL, ROLE_CTL);
	lv_obj_add_flag(play, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(play, on_play, LV_EVENT_CLICKED, p);
	playicon_create(&p->s_play_icon, play, ROLE_ON_CTL);
}

void sheetpage_create(sheetpage_t *p, lv_obj_t *layer, void (*lower)(void)) {
	memset(p, 0, sizeof *p);
	p->lower = lower;
	if (sp.dsc.header.magic != LV_IMAGE_HEADER_MAGIC) {
		sp.dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
		sp.dsc.header.cf = LV_COLOR_FORMAT_RGB565;
		sp.dsc.header.w = sp.dsc.header.h = SQUARE;
		sp.dsc.header.stride = SQUARE * 2;
		sp.dsc.data_size = sizeof cover_px;
		sp.dsc.data = (const uint8_t *)cover_px;
	}

	/* Below the screen and hidden until opened, on the album's tint over bg. */
	p->y = H;
	p->root = sheetpage_filled(layer, 0, H, W, H, ROLE_BG);
	lv_obj_add_flag(p->root, LV_OBJ_FLAG_CLICKABLE); /* a press on the page never reaches Now Playing under it */
	sheetpage_show(p->root, false);
	p->grad = lv_image_create(p->root);
	lv_obj_remove_flag(p->grad, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_pos(p->grad, 0, 0);
	sheetpage_show(p->grad, false);

	make_strip(p);
	bool known = false;
	for (size_t i = 0; i < sp.n; i++) known |= sp.pages[i] == p;
	if (!known && sp.n < PAGES_MAX) sp.pages[sp.n++] = p;
	static bool listening;
	if (!listening) listening = style_listen(on_style);
	p->ready = true;
}
