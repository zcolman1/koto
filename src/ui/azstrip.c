#include "src/ui/azstrip.h"

#include <stdlib.h>
#include <string.h>

#include "src/core/prefs.h"
#include "src/ui/nowplaying.h"
#include "src/ui/recapview.h"
#include "src/ui/style.h"
#include "src/ui/theme.h"
#include "src/ui/touch.h"
#include "src/ui/kit.h"

#define LABELS 10 /* every third letter is drawn: # A D G J M P S V Z */
#define BUBBLE 96
#define BUBBLE_GAP 56  /* from the strip's left edge: clear of the thumb on the strip */
#define BUBBLE_LIFT 24 /* its bottom this far above the finger, which covers what is under it */
#define PILL_W 32 /* centred in the strip: 4 px clear of the screen edge */
#define PILL_OPA 209 /* 82 %: the cover shows through; the letters stay readable */
/* The letters are Latin only. */
#define LETTER_FONT type_strip
#define IDLE_MS 1500 /* an overlay fades this long after the last scroll or touch */
#define FADE_OUT_MS 300

bool azstrip_autohide(void) {
	return strcmp(prefs_get("albums.azstrip_autohide", "0"), "1") == 0;
}

bool azstrip_set_autohide(bool autohide) {
	return prefs_set("albums.azstrip_autohide", autohide ? "1" : "0");
}

typedef struct {
	void (*jump)(void *ud, char letter);
	void *ud;
	lv_obj_t *pill, *bubble, *bubble_label;
	lv_obj_t *label[LABELS];
	char last; /* the letter last jumped to while pressed; 0 when not pressed */
	bool on; /* eligible (azstrip_apply) */
	bool overlay;
	bool autohide; /* an overlay's fading, by choice */
	bool shown; /* an overlay revealed: drawn and touchable, perhaps fading out */
	bool fading; /* fading out now */
	bool pressed;
	lv_timer_t *idle; /* fades a revealed overlay out; paused otherwise */
} strip_t;

/* Hidden, a strip neither draws nor takes touch, and nav gives its column
 * back to swipes. */
static void update_hidden(strip_t *s, lv_obj_t *strip) {
	if (s->on && (!(s->overlay && s->autohide) || s->shown)) lv_obj_remove_flag(strip, LV_OBJ_FLAG_HIDDEN);
	else lv_obj_add_flag(strip, LV_OBJ_FLAG_HIDDEN);
}

static void anim_opa(void *strip, int32_t v) {
	lv_obj_set_style_opa(strip, (lv_opa_t)v, 0);
}

static void faded_out(lv_anim_t *a) {
	lv_obj_t *strip = a->var;
	strip_t *s = lv_obj_get_user_data(strip);
	s->shown = s->fading = false;
	update_hidden(s, strip);
}

static void fade_out(strip_t *s, lv_obj_t *strip) {
	s->fading = true;
	lv_anim_t a;
	lv_anim_init(&a);
	lv_anim_set_var(&a, strip);
	lv_anim_set_exec_cb(&a, anim_opa);
	lv_anim_set_values(&a, LV_OPA_COVER, LV_OPA_TRANSP);
	lv_anim_set_duration(&a, FADE_OUT_MS);
	lv_anim_set_completed_cb(&a, faded_out);
	lv_anim_start(&a);
}

/* Any fade out ended where it is, and the strip at opa. A scroll comes here every frame, with nothing to do: setting
 * the opacity it has already would still redraw the strip. */
static void set_opa_now(strip_t *s, lv_obj_t *strip, lv_opa_t opa) {
	if (s->fading) lv_anim_delete(strip, anim_opa);
	s->fading = false;
	if (lv_obj_get_style_opa(strip, 0) != opa) lv_obj_set_style_opa(strip, opa, 0);
}

/* Shown at once, as a column beside the content; no fades. */
static void settle(strip_t *s, lv_obj_t *strip) {
	lv_timer_pause(s->idle);
	set_opa_now(s, strip, LV_OPA_COVER);
	s->shown = false;
	update_hidden(s, strip);
}

static void on_idle(lv_timer_t *t) {
	lv_obj_t *strip = lv_timer_get_user_data(t);
	strip_t *s = lv_obj_get_user_data(strip);
	lv_timer_pause(t);
	if (!s->pressed && s->shown && !s->fading) fade_out(s, strip);
}

void azstrip_reveal(lv_obj_t *strip) {
	strip_t *s = lv_obj_get_user_data(strip);
	if (!s || !s->on || !s->overlay || !s->autohide) return;
	if (nowplaying_is_open() || recapview_is_open()) return; /* under the layer: its fade would show in a drag down */
	/* Opaque at once, with no fade in: it comes with a scroll's first frames, the ones a finger feels, and a fade is a
	 * layer the strip's size blended again on each of them (8 ms of a frame on the R1). */
	set_opa_now(s, strip, LV_OPA_COVER);
	s->shown = true;
	update_hidden(s, strip);
	if (!s->pressed) {
		lv_timer_reset(s->idle);
		lv_timer_resume(s->idle);
	}
}

void azstrip_hide_now(lv_obj_t *strip) {
	strip_t *s = lv_obj_get_user_data(strip);
	if (!s || !s->shown || s->pressed) return;
	lv_timer_pause(s->idle);
	set_opa_now(s, strip, LV_OPA_TRANSP);
	s->shown = false;
	update_hidden(s, strip);
}

int32_t azstrip_apply(lv_obj_t *strip, bool eligible) {
	bool on = eligible;
	strip_t *s = lv_obj_get_user_data(strip);
	if (!s) { /* the empty strip of a failed create */
		lv_obj_add_flag(strip, LV_OBJ_FLAG_HIDDEN);
		return 0;
	}
	s->on = on;
	if (s->overlay && s->autohide && on) azstrip_reveal(strip);
	else settle(s, strip);
	return on ? AZSTRIP_ROWS_W : 0;
}

/* Label k (0-9) of a strip h tall is centred on y = h (2k + 1) / 20. */
static int32_t label_y(int k, int32_t h) {
	return h * (2 * k + 1) / 20;
}

static const char label_text[LABELS + 1] = "#ADGJMPSVZ";
/* The band ('#' is 0, 'a'..'z' are 1..26) of each label. */
static const int label_band[LABELS] = {0, 1, 4, 7, 10, 13, 16, 19, 22, 26};

/* The 27 letters are spread between the labels: from one label's centre to the next the
 * band runs linearly from one's band to the other's, rounded to the nearest; above the
 * first centre it is '#', below the last it is 'z'. */
char azstrip_letter_at(int32_t y, int32_t h) {
	if (h <= 0 || y < 0) return '#';
	if (y >= h) return 'z';
	int k = 0;
	while (k < LABELS - 1 && y >= label_y(k + 1, h)) k++;
	int band = label_band[k];
	if (k < LABELS - 1 && y > label_y(k, h)) {
		int64_t dy = y - label_y(k, h), dc = label_y(k + 1, h) - label_y(k, h);
		band += (int)((2 * dy * (label_band[k + 1] - label_band[k]) + dc) / (2 * dc));
	}
	return band == 0 ? '#' : (char)('a' + band - 1);
}

/* Each label centred on its place in the strip; follows the strip's height. */
static void layout(strip_t *s, lv_obj_t *strip) {
	int32_t h = lv_obj_get_height(strip);
	int32_t lh = lv_font_get_line_height(LETTER_FONT);
	lv_obj_set_height(s->pill, h);
	for (int i = 0; i < LABELS; i++)
		lv_obj_set_pos(s->label[i], 0, label_y(i, h) - lh / 2);
}

static void on_size(lv_event_t *e) {
	layout(lv_event_get_user_data(e), lv_event_get_target(e));
}

static void on_ext_size(lv_event_t *e) {
	lv_event_set_ext_draw_size(e, BUBBLE + BUBBLE_GAP + BUBBLE_LIFT);
}

static void on_touch(lv_event_t *e) {
	strip_t *s = lv_event_get_user_data(e);
	lv_obj_t *strip = lv_event_get_target(e);
	lv_event_code_t code = lv_event_get_code(e);
	if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST || code == LV_EVENT_INDEV_RESET) {
		s->last = 0;
		s->pressed = false;
		lv_obj_add_flag(s->bubble, LV_OBJ_FLAG_HIDDEN);
		azstrip_reveal(strip); /* the idle wait starts again from the release */
		return;
	}
	if (code == LV_EVENT_PRESSED) {
		s->pressed = true;
		azstrip_reveal(strip); /* held through a fade out: kept */
	}
	lv_indev_t *in = lv_indev_active();
	if (!in) return;
	lv_point_t p;
	lv_indev_get_point(in, &p);
	lv_area_t a;
	lv_obj_get_coords(strip, &a);
	char c = azstrip_letter_at(p.y - a.y1, lv_area_get_height(&a));

	/* The bubble follows the finger up and down, up and to the left of it, where the thumb on the
	 * strip does not cover it; kept inside the parent's height and above the mini player (the page
	 * runs on under it, to y 800). */
	lv_area_t pa;
	lv_obj_get_coords(lv_obj_get_parent(strip), &pa);
	int32_t y = p.y - BUBBLE_LIFT - BUBBLE, bottom = LV_MIN(pa.y2 + 1, kit_content_bottom());
	y = y < pa.y1 ? pa.y1 : y > bottom - BUBBLE ? bottom - BUBBLE : y;
	lv_obj_set_pos(s->bubble, -BUBBLE_GAP - BUBBLE, y - a.y1);
	if (c != s->last || lv_obj_has_flag(s->bubble, LV_OBJ_FLAG_HIDDEN)) {
		char t[2] = {c == '#' ? '#' : (char)(c - 'a' + 'A'), 0};
		lv_label_set_text(s->bubble_label, t);
		lv_obj_remove_flag(s->bubble, LV_OBJ_FLAG_HIDDEN);
	}
	if (c != s->last) {
		s->last = c;
		if (s->jump) s->jump(s->ud, c);
	}
}

static void on_delete(lv_event_t *e) {
	strip_t *s = lv_event_get_user_data(e);
	lv_anim_delete(lv_event_get_target(e), anim_opa);
	lv_timer_delete(s->idle);
	free(s);
}

lv_obj_t *azstrip_create(lv_obj_t *parent, void (*jump)(void *ud, char letter), void *ud) {
	lv_obj_update_layout(parent);
	strip_t *s = calloc(1, sizeof *s);
	lv_obj_t *strip = lv_obj_create(parent);
	lv_timer_t *idle = s ? lv_timer_create(on_idle, IDLE_MS, strip) : NULL;
	if (!s || !idle) {
		free(s);
		/* Callers keep the handle to show and hide it: an empty, hidden object. */
		lv_obj_remove_style_all(strip);
		lv_obj_set_size(strip, 0, 0);
		lv_obj_add_flag(strip, LV_OBJ_FLAG_HIDDEN);
		return strip;
	}
	s->jump = jump;
	s->ud = ud;
	s->on = true;
	s->idle = idle;
	lv_timer_pause(idle);
	lv_obj_remove_style_all(strip);
	lv_obj_set_size(strip, AZSTRIP_W, lv_obj_get_height(parent));
	lv_obj_set_pos(strip, lv_obj_get_width(parent) - AZSTRIP_W, 0);
	lv_obj_add_flag(strip, LV_OBJ_FLAG_CLICKABLE | TOUCH_FLAG_DRAGS);
	lv_obj_set_user_data(strip, s);
	touch_set_read_at_frame(strip);
	/* A press or drag here is the strip's own: it never scrolls the list or swipes the screen. */
	lv_obj_remove_flag(strip, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_SCROLL_CHAIN | LV_OBJ_FLAG_SCROLL_ELASTIC | LV_OBJ_FLAG_GESTURE_BUBBLE);

	/* Before the letters, so they draw over it; shown only as an overlay. */
	s->pill = lv_obj_create(strip);
	lv_obj_remove_style_all(s->pill);
	lv_obj_set_pos(s->pill, (AZSTRIP_W - PILL_W) / 2, 0);
	lv_obj_set_width(s->pill, PILL_W);
	style_bg(s->pill, ROLE_SURFACE);
	lv_obj_set_style_bg_opa(s->pill, PILL_OPA, 0); /* the translucency is local; the colour follows the appearance */
	lv_obj_set_style_radius(s->pill, 8, 0); /* rounder would crowd the # and Z */
	lv_obj_remove_flag(s->pill, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(s->pill, LV_OBJ_FLAG_HIDDEN);

	for (int i = 0; i < LABELS; i++) {
		lv_obj_t *l = lv_label_create(strip);
		style_text(l, LETTER_FONT, ROLE_CTL);
		lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
		lv_obj_set_size(l, AZSTRIP_W, lv_font_get_line_height(LETTER_FONT));
		char t[2] = {label_text[i], 0};
		lv_label_set_text(l, t);
		lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);
		s->label[i] = l;
	}
	layout(s, strip);

	/* A child of the strip, drawn to its left (the strip does not clip it). */
	lv_obj_add_flag(strip, LV_OBJ_FLAG_OVERFLOW_VISIBLE);
	s->bubble = lv_obj_create(strip);
	lv_obj_remove_style_all(s->bubble);
	lv_obj_set_size(s->bubble, BUBBLE, BUBBLE);
	style_bg(s->bubble, ROLE_CTL_FILL);
	lv_obj_set_style_radius(s->bubble, 16, 0);
	lv_obj_remove_flag(s->bubble, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(s->bubble, LV_OBJ_FLAG_HIDDEN);
	lv_obj_refresh_ext_draw_size(strip);
	s->bubble_label = lv_label_create(s->bubble);
	style_text(s->bubble_label, type_display, ROLE_ON_CTL);
	lv_label_set_text(s->bubble_label, "");
	lv_obj_center(s->bubble_label);

	lv_obj_add_event_cb(strip, on_touch, LV_EVENT_PRESSED, s);
	lv_obj_add_event_cb(strip, on_touch, LV_EVENT_PRESSING, s);
	lv_obj_add_event_cb(strip, on_touch, LV_EVENT_RELEASED, s);
	lv_obj_add_event_cb(strip, on_touch, LV_EVENT_PRESS_LOST, s);
	lv_obj_add_event_cb(strip, on_touch, LV_EVENT_INDEV_RESET, s); /* lv_indev_reset: a gesture took the touch */
	lv_obj_add_event_cb(strip, on_ext_size, LV_EVENT_REFR_EXT_DRAW_SIZE, s);
	lv_obj_add_event_cb(strip, on_size, LV_EVENT_SIZE_CHANGED, s);
	lv_obj_add_event_cb(strip, on_delete, LV_EVENT_DELETE, s);
	return strip;
}

void azstrip_set_overlay(lv_obj_t *strip, bool overlay, bool pill, bool autohide) {
	strip_t *s = lv_obj_get_user_data(strip);
	if (!s) return;
	s->overlay = overlay;
	s->autohide = autohide;
	if (overlay && pill) lv_obj_remove_flag(s->pill, LV_OBJ_FLAG_HIDDEN);
	else lv_obj_add_flag(s->pill, LV_OBJ_FLAG_HIDDEN);
	if (overlay && autohide) azstrip_reveal(strip); /* seen once, then fades */
	else settle(s, strip);
}
