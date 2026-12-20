#include "src/core/lang.h"
#include "src/ui/fastscroll.h"

#include <stdlib.h>
#include <string.h>

#include "src/core/prefs.h"
#include "src/ui/azstrip.h"
#include "src/ui/kit.h"
#include "src/ui/nowplaying.h"
#include "src/ui/recapview.h"
#include "src/ui/style.h"
#include "src/ui/theme.h"
#include "src/ui/touch.h"

#define TRACK_PAD 8 /* the track's ends, this far inside the column's */
#define THUMB_W 16
#define THUMB_W_PRESSED 24
#define BUBBLE_H 64
#define BUBBLE_PAD 24 /* each side of its text */
/* As the A-Z strip's. */
#define BUBBLE_GAP 56  /* from the column's left edge: clear of the finger on the column */
#define BUBBLE_LIFT 24 /* its bottom this far above the finger, which covers what is under it */
#define PILL_W 32
#define PILL_OPA 209
#define THIN_W 6
#define THIN_RIGHT 4 /* the thin thumb's gap to the screen's edge */
#define RAIL_W 2
#define RAIL_OPA 41 /* Column's rail: the text colour, faint */
#define IDLE_MS 1500
#define FADE_OUT_MS 300

const char *const fastscroll_mode_names[FASTSCROLL_MODE_COUNT] = {TR_MARK("Fading"), TR_MARK("Column")};
static const char *const mode_prefs[FASTSCROLL_MODE_COUNT] = {"fade", "1"};

fastscroll_mode_t fastscroll_mode(void) {
	const char *v = prefs_get("ui.fastscroll", "fade");
	return strcmp(v, "fade") == 0 || strcmp(v, "0") == 0 ? FASTSCROLL_FADING : FASTSCROLL_COLUMN;
}

bool fastscroll_set_mode(fastscroll_mode_t m) {
	return m < FASTSCROLL_MODE_COUNT && prefs_set("ui.fastscroll", mode_prefs[m]);
}

struct fastscroll {
	lv_obj_t *col, *pill, *rail, *thumb, *bubble, *label;
	fastscroll_look_t look;
	void (*drag)(void *ud, int32_t y, fastscroll_phase_t phase);
	void *ud;
	int32_t thumb_y, thumb_len, thumb_w, bubble_y;
	bool on; /* fastscroll_set_shown */
	bool overlay;
	bool autohide; /* an overlay's fading, by choice */
	bool revealed; /* an autohiding overlay drawn and touchable, perhaps fading out */
	bool fading;   /* ... fading out now */
	bool pressed; /* a press that began on the shown column and has not ended or been dropped */
	bool bubble_on;
	lv_timer_t *idle; /* fades a revealed overlay out; paused otherwise */
};

lv_obj_t *fastscroll_obj(fastscroll_t *s) {
	return s->col;
}

int32_t fastscroll_track_h(fastscroll_t *s) {
	int32_t h = lv_obj_get_height(s->col) - 2 * TRACK_PAD;
	return h > 0 ? h : 0;
}

/* Hidden, the column neither draws nor takes touch, and nav gives its column back to swipes. */
static void update_hidden(fastscroll_t *s) {
	if (s->on && (!(s->overlay && s->autohide) || s->revealed)) lv_obj_remove_flag(s->col, LV_OBJ_FLAG_HIDDEN);
	else lv_obj_add_flag(s->col, LV_OBJ_FLAG_HIDDEN);
}

static void place_thumb(fastscroll_t *s) {
	/* Thin, at the edge: widened by a press, it grows to the left. */
	int32_t x = s->look == FASTSCROLL_LOOK_PILL ? (AZSTRIP_W - s->thumb_w) / 2 : AZSTRIP_W - THIN_RIGHT - s->thumb_w;
	lv_obj_set_pos(s->thumb, x, TRACK_PAD + s->thumb_y);
	if (lv_obj_get_style_width(s->thumb, 0) != s->thumb_w || lv_obj_get_style_height(s->thumb, 0) != s->thumb_len)
		lv_obj_set_size(s->thumb, s->thumb_w, s->thumb_len); /* a scroll moves it and leaves its size */
}

void fastscroll_layout(fastscroll_t *s, bool to_bottom) {
	lv_obj_t *parent = lv_obj_get_parent(s->col);
	lv_obj_update_layout(parent);
	lv_area_t pa;
	lv_obj_get_coords(parent, &pa);
	/* Above the mini player, unless the parent ends first or sits off-screen below it (a closed sheet). */
	int32_t h = lv_obj_get_height(parent), above = kit_content_bottom() - pa.y1;
	if (!to_bottom && above > 2 * TRACK_PAD && above < h) h = above;
	lv_obj_set_pos(s->col, lv_obj_get_width(parent) - AZSTRIP_W, 0);
	lv_obj_set_size(s->col, AZSTRIP_W, h);
	lv_obj_set_height(s->pill, h);
	lv_obj_set_height(s->rail, h > 2 * TRACK_PAD ? h - 2 * TRACK_PAD : 0);
	lv_obj_update_layout(s->col);
}

static void update_parts(fastscroll_t *s) {
	if (s->look == FASTSCROLL_LOOK_RAIL) lv_obj_remove_flag(s->rail, LV_OBJ_FLAG_HIDDEN);
	else lv_obj_add_flag(s->rail, LV_OBJ_FLAG_HIDDEN);
}

static int32_t rest_w(const fastscroll_t *s) {
	return s->look == FASTSCROLL_LOOK_PILL ? THUMB_W : THIN_W;
}

void fastscroll_set_look(fastscroll_t *s, fastscroll_look_t look) {
	if (s->look == look) return;
	s->look = look;
	s->thumb_w = s->pressed ? THUMB_W_PRESSED : rest_w(s);
	place_thumb(s);
	update_parts(s);
}

static void set_thumb_w(fastscroll_t *s, int32_t w) {
	if (s->thumb_w == w) return;
	s->thumb_w = w;
	place_thumb(s);
}

void fastscroll_request_frame(fastscroll_t *s) {
	lv_obj_invalidate(s->thumb);
}

void fastscroll_set_thumb(fastscroll_t *s, int32_t y, int32_t len) {
	if (s->thumb_y == y && s->thumb_len == len) return;
	s->thumb_y = y;
	s->thumb_len = len;
	place_thumb(s);
}

/* The bubble reaches left of the column, which draws it only within its ext draw size; that is kept at 0
 * while the bubble is hidden, so the overlay's fade does not repaint (or layer) the page beside it. */
static void on_ext_size(lv_event_t *e) {
	fastscroll_t *s = lv_event_get_user_data(e);
	if (s->bubble_on) lv_event_set_ext_draw_size(e, lv_obj_get_x(s->col));
}

void fastscroll_set_bubble(fastscroll_t *s, const char *text) {
	if (!text) {
		if (!s->bubble_on) return;
		s->bubble_on = false;
		lv_obj_add_flag(s->bubble, LV_OBJ_FLAG_HIDDEN);
		lv_obj_refresh_ext_draw_size(s->col);
		return;
	}
	if (strcmp(lv_label_get_text(s->label), text) != 0) lv_label_set_text(s->label, text);
	if (s->bubble_on) return;
	s->bubble_on = true;
	lv_obj_remove_flag(s->bubble, LV_OBJ_FLAG_HIDDEN);
	lv_obj_refresh_ext_draw_size(s->col);
}

static void anim_opa(void *col, int32_t v) {
	lv_obj_set_style_opa(col, (lv_opa_t)v, 0);
}

static void faded_out(lv_anim_t *a) {
	fastscroll_t *s = lv_obj_get_user_data(a->var);
	s->revealed = s->fading = false;
	update_hidden(s);
}

static void fade_out(fastscroll_t *s) {
	s->fading = true;
	lv_anim_t a;
	lv_anim_init(&a);
	lv_anim_set_var(&a, s->col);
	lv_anim_set_exec_cb(&a, anim_opa);
	lv_anim_set_values(&a, LV_OPA_COVER, LV_OPA_TRANSP);
	lv_anim_set_duration(&a, FADE_OUT_MS);
	lv_anim_set_completed_cb(&a, faded_out);
	lv_anim_start(&a);
}

/* Any fade out ended where it is, and the column at opa. A scroll comes here every frame, with nothing to do: setting
 * the opacity it has already would still redraw the column. */
static void set_opa_now(fastscroll_t *s, lv_opa_t opa) {
	if (s->fading) lv_anim_delete(s->col, anim_opa);
	s->fading = false;
	if (lv_obj_get_style_opa(s->col, 0) != opa) lv_obj_set_style_opa(s->col, opa, 0);
}

/* Shown at once (or hidden), with no fades. */
static void settle(fastscroll_t *s) {
	lv_timer_pause(s->idle);
	set_opa_now(s, LV_OPA_COVER);
	s->revealed = false;
	update_hidden(s);
}

static void on_idle(lv_timer_t *t) {
	fastscroll_t *s = lv_timer_get_user_data(t);
	lv_timer_pause(t);
	if (!s->pressed && s->revealed && !s->fading) fade_out(s);
}

void fastscroll_reveal(fastscroll_t *s) {
	if (!s->on || !s->overlay || !s->autohide) return;
	if (nowplaying_is_open() || recapview_is_open()) return; /* under the layer: its fade would show in a drag down */
	/* Opaque at once, with no fade in: it comes with a scroll's first frames, the ones a finger feels, and a fade is a
	 * layer the column's size blended again on each of them. */
	set_opa_now(s, LV_OPA_COVER);
	s->revealed = true;
	update_hidden(s);
	if (!s->pressed) {
		lv_timer_reset(s->idle);
		lv_timer_resume(s->idle);
	}
}

void fastscroll_hide_now(fastscroll_t *s) {
	if (!s->revealed || s->pressed) return;
	lv_timer_pause(s->idle);
	set_opa_now(s, LV_OPA_TRANSP);
	s->revealed = false;
	update_hidden(s);
}

/* A press that is over, or dropped: the thumb narrows again and the bubble goes. */
static void end_press(fastscroll_t *s) {
	s->pressed = false;
	set_thumb_w(s, rest_w(s));
	fastscroll_set_bubble(s, NULL);
}

void fastscroll_set_shown(fastscroll_t *s, bool on) {
	if (s->on == on) return;
	s->on = on;
	if (!on) end_press(s);
	if (on && s->overlay && s->autohide) fastscroll_reveal(s);
	else settle(s);
}

void fastscroll_set_overlay(fastscroll_t *s, bool overlay, bool pill, bool autohide) {
	s->overlay = overlay;
	s->autohide = autohide;
	if (overlay && pill) lv_obj_remove_flag(s->pill, LV_OBJ_FLAG_HIDDEN);
	else lv_obj_add_flag(s->pill, LV_OBJ_FLAG_HIDDEN);
	update_parts(s);
	if (s->on && overlay && autohide) fastscroll_reveal(s); /* seen once, then fades */
	else settle(s);
}

static void on_touch(lv_event_t *e) {
	fastscroll_t *s = lv_event_get_user_data(e);
	lv_event_code_t code = lv_event_get_code(e);
	if (code == LV_EVENT_PRESSED) {
		if (!s->on) return;
		s->pressed = true;
		set_thumb_w(s, THUMB_W_PRESSED);
		fastscroll_reveal(s); /* held through a fade out: kept */
	} else if (!s->pressed) {
		return; /* a press dropped as the column hid: none of it is ours now */
	} else if (code == LV_EVENT_INDEV_RESET) { /* lv_indev_reset (a lock, the panel): dropped where it was */
		end_press(s);
		if (s->drag) s->drag(s->ud, 0, FASTSCROLL_CANCEL);
		return;
	}
	lv_indev_t *in = lv_indev_active();
	lv_point_t p = {0, 0};
	if (in) lv_indev_get_point(in, &p);
	lv_area_t a;
	lv_obj_get_coords(s->col, &a);
	/* Kept within the column's ends, which lie TRACK_PAD past the track's: a thumb held off its centre still
	 * reaches either end. */
	int32_t track = fastscroll_track_h(s), y = p.y - a.y1 - TRACK_PAD;
	y = y < -TRACK_PAD ? -TRACK_PAD : y > track + TRACK_PAD ? track + TRACK_PAD : y;
	if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
		end_press(s);
		if (s->drag) s->drag(s->ud, y, FASTSCROLL_RELEASE);
		fastscroll_reveal(s); /* the idle wait starts again from the release */
		return;
	}

	/* The bubble follows the finger up and down, up and to the left of it, kept inside the parent's height
	 * and above the mini player (as the strip's). */
	lv_area_t pa;
	lv_obj_get_coords(lv_obj_get_parent(s->col), &pa);
	int32_t by = p.y - BUBBLE_LIFT - BUBBLE_H, bottom = LV_MIN(pa.y2 + 1, kit_content_bottom());
	by = by < pa.y1 ? pa.y1 : by > bottom - BUBBLE_H ? bottom - BUBBLE_H : by;
	if (by - a.y1 != s->bubble_y) {
		s->bubble_y = by - a.y1;
		lv_obj_align(s->bubble, LV_ALIGN_TOP_RIGHT, -(AZSTRIP_W + BUBBLE_GAP), s->bubble_y);
	}
	if (s->drag) s->drag(s->ud, y, code == LV_EVENT_PRESSED ? FASTSCROLL_PRESS : FASTSCROLL_MOVE);
}

static void on_delete(lv_event_t *e) {
	fastscroll_t *s = lv_event_get_user_data(e);
	lv_anim_delete(s->col, anim_opa);
	lv_timer_delete(s->idle);
	free(s);
}

fastscroll_t *fastscroll_create(lv_obj_t *parent, void (*drag)(void *ud, int32_t y, fastscroll_phase_t phase),
				void *ud) {
	fastscroll_t *s = calloc(1, sizeof *s);
	if (!s) return NULL;
	s->idle = lv_timer_create(on_idle, IDLE_MS, s);
	if (!s->idle) {
		free(s);
		return NULL;
	}
	lv_timer_pause(s->idle);
	s->drag = drag;
	s->ud = ud;
	s->thumb_w = THUMB_W; /* LOOK_PILL until set */
	s->thumb_len = 0;

	lv_obj_t *col = lv_obj_create(parent);
	s->col = col;
	lv_obj_remove_style_all(col);
	lv_obj_add_flag(col, LV_OBJ_FLAG_CLICKABLE | TOUCH_FLAG_DRAGS | LV_OBJ_FLAG_HIDDEN | LV_OBJ_FLAG_OVERFLOW_VISIBLE);
	/* A press or drag here is the bar's own: it never scrolls the list or swipes the screen. */
	lv_obj_remove_flag(col, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_SCROLL_CHAIN | LV_OBJ_FLAG_SCROLL_ELASTIC | LV_OBJ_FLAG_GESTURE_BUBBLE);
	lv_obj_set_user_data(col, s);

	/* Before the thumb, so it draws over it; shown only as an overlay. */
	s->pill = lv_obj_create(col);
	lv_obj_remove_style_all(s->pill);
	lv_obj_set_pos(s->pill, (AZSTRIP_W - PILL_W) / 2, 0);
	lv_obj_set_width(s->pill, PILL_W);
	style_bg(s->pill, ROLE_SURFACE);
	lv_obj_set_style_bg_opa(s->pill, PILL_OPA, 0); /* the translucency is local; the colour follows the appearance */
	lv_obj_set_style_radius(s->pill, 8, 0);
	lv_obj_remove_flag(s->pill, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(s->pill, LV_OBJ_FLAG_HIDDEN);

	/* Column's rail: a hairline under the thin thumb's middle, end to end of the travel. */
	s->rail = lv_obj_create(col);
	lv_obj_remove_style_all(s->rail);
	lv_obj_set_pos(s->rail, AZSTRIP_W - THIN_RIGHT - (THIN_W + RAIL_W) / 2, TRACK_PAD);
	lv_obj_set_width(s->rail, RAIL_W);
	style_bg(s->rail, ROLE_TEXT);
	lv_obj_set_style_bg_opa(s->rail, RAIL_OPA, 0);
	lv_obj_set_style_radius(s->rail, LV_RADIUS_CIRCLE, 0);
	lv_obj_remove_flag(s->rail, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(s->rail, LV_OBJ_FLAG_HIDDEN);

	s->thumb = lv_obj_create(col);
	lv_obj_remove_style_all(s->thumb);
	style_bg(s->thumb, ROLE_CTL); /* the accent, as the strip's letters */
	lv_obj_set_style_radius(s->thumb, LV_RADIUS_CIRCLE, 0);
	lv_obj_remove_flag(s->thumb, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
	place_thumb(s);

	/* A child of the column, drawn to its left: a pill sized to its text. */
	s->bubble = lv_obj_create(col);
	lv_obj_remove_style_all(s->bubble);
	lv_obj_set_size(s->bubble, LV_SIZE_CONTENT, BUBBLE_H);
	lv_obj_set_style_pad_hor(s->bubble, BUBBLE_PAD, 0);
	style_bg(s->bubble, ROLE_CTL_FILL);
	lv_obj_set_style_radius(s->bubble, LV_RADIUS_CIRCLE, 0);
	lv_obj_remove_flag(s->bubble, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(s->bubble, LV_OBJ_FLAG_HIDDEN);
	lv_obj_align(s->bubble, LV_ALIGN_TOP_RIGHT, -(AZSTRIP_W + BUBBLE_GAP), 0);
	s->label = lv_label_create(s->bubble);
	style_text(s->label, type_headline, ROLE_ON_CTL);
	lv_label_set_text(s->label, "");
	lv_obj_align(s->label, LV_ALIGN_LEFT_MID, 0, 0);

	lv_obj_add_event_cb(col, on_touch, LV_EVENT_PRESSED, s);
	lv_obj_add_event_cb(col, on_touch, LV_EVENT_PRESSING, s);
	lv_obj_add_event_cb(col, on_touch, LV_EVENT_RELEASED, s);
	lv_obj_add_event_cb(col, on_touch, LV_EVENT_PRESS_LOST, s);
	lv_obj_add_event_cb(col, on_touch, LV_EVENT_INDEV_RESET, s);
	touch_set_read_at_frame(col);
	lv_obj_add_event_cb(col, on_ext_size, LV_EVENT_REFR_EXT_DRAW_SIZE, s);
	lv_obj_add_event_cb(col, on_delete, LV_EVENT_DELETE, s);
	fastscroll_layout(s, false);
	return s;
}
