#include "src/ui/powerpage.h"

#include <stddef.h>

#include "lvgl.h"
#include "src/core/lang.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/kit.h"
#include "src/ui/style.h"
#include "src/ui/theme.h"

#define W 480
#define H 800
#define ROOT_OPA 242 /* black at 95 %: the page under it only just shows */

/* The slide: a track near the top, the round knob at its left end holding the red power glyph. */
#define TRACK_X 32
#define TRACK_Y 120
#define TRACK_W (W - 2 * TRACK_X)
#define TRACK_H 96
#define KNOB_INSET 6
#define KNOB (TRACK_H - 2 * KNOB_INSET)
#define TRAVEL (TRACK_W - 2 * KNOB_INSET - KNOB)
#define GRAB_SLOP 16           /* a press this far beside the knob still takes it */
#define COMMIT_AT (TRAVEL * 85 / 100)
#define SETTLE_MS 220          /* back to the start from the far end; shorter distances take less */
#define FINISH_MS 90

/* Restart: a round button in the middle, its name under it. Cancel: a pill near the bottom. */
#define ROUND 104
#define ROUND_Y 336
#define ROUND_LABEL_Y (ROUND_Y + ROUND + 14)
#define CANCEL_W 220
#define CANCEL_H KIT_BUTTON_H
#define CANCEL_Y 664

static struct {
	lv_obj_t *root, *track, *knob, *hint, *restart, *cancel;
	void (*fn)(int choice);
	bool open, done; /* done: a choice is made, the page stays up while the player stops */
	int32_t kx;      /* the knob's offset along the track, 0..TRAVEL */
	bool touching, dragging;
	int32_t grab;
} pp;

static void place_knob(int32_t kx) {
	if (kx < 0) kx = 0;
	if (kx > TRAVEL) kx = TRAVEL;
	pp.kx = kx;
	lv_obj_set_x(pp.knob, KNOB_INSET + kx);
	/* The hint fades out over the first half of the travel. */
	int32_t o = 255 - kx * 255 * 2 / TRAVEL;
	lv_opa_t opa = o < 0 ? 0 : (lv_opa_t)o;
	/* Past the half it stays 0, and setting a style redraws its object even at the value it has. */
	if (lv_obj_get_style_text_opa(pp.hint, 0) != opa) lv_obj_set_style_text_opa(pp.hint, opa, 0);
}

static void knob_anim(void *var, int32_t v) {
	(void)var;
	place_knob(v);
}

static void finish(int choice) {
	void (*fn)(int) = pp.fn;
	pp.fn = NULL;
	pp.done = true;
	if (fn) fn(choice);
}

static void finished(lv_anim_t *a) {
	(void)a;
	finish(0);
}

static void slide_to(int32_t to, uint32_t ms, lv_anim_completed_cb_t done) {
	lv_anim_t a;
	lv_anim_init(&a);
	lv_anim_set_var(&a, &pp);
	lv_anim_set_exec_cb(&a, knob_anim);
	lv_anim_set_values(&a, pp.kx, to);
	lv_anim_set_duration(&a, ms ? ms : 1);
	lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
	if (done) lv_anim_set_completed_cb(&a, done);
	lv_anim_start(&a);
}

static void on_restart(lv_event_t *e) {
	(void)e;
	if (pp.open && !pp.done) finish(1);
}

static void on_cancel(lv_event_t *e) {
	(void)e;
	powerpage_close();
}

static lv_obj_t *plain(lv_obj_t *parent, int32_t x, int32_t y, int32_t w, int32_t h) {
	lv_obj_t *o = lv_obj_create(parent);
	lv_obj_remove_style_all(o);
	lv_obj_set_pos(o, x, y);
	lv_obj_set_size(o, w, h);
	lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
	return o;
}

/* The dark appearance's surface, solid (nothing under it shows through), its pressed colour while pressed. */
static void fill(lv_obj_t *o, bool pressable) {
	if (pressable) {
		style_pressable_dark(o, ROLE_SURFACE, ROLE_PRESSED);
		lv_obj_add_flag(o, LV_OBJ_FLAG_CLICKABLE);
	} else {
		style_bg_dark(o, ROLE_SURFACE);
	}
}

void powerpage_create(void) {
	/* Full screen and clickable: every press lands here, nothing under it hears one. */
	pp.root = plain(lv_layer_top(), 0, 0, W, H);
	lv_obj_add_flag(pp.root, LV_OBJ_FLAG_CLICKABLE);
	style_bg_dark(pp.root, ROLE_BLACK);
	lv_obj_set_style_bg_opa(pp.root, ROOT_OPA, 0);

	pp.track = plain(pp.root, TRACK_X, TRACK_Y, TRACK_W, TRACK_H);
	fill(pp.track, false);
	lv_obj_set_style_radius(pp.track, LV_RADIUS_CIRCLE, 0);

	/* The hint in the track's free part, right of the knob. */
	pp.hint = lv_label_create(pp.track);
	style_text_dark(pp.hint, type_body, ROLE_WHITE);
	lv_label_set_text(pp.hint, tr("Slide to power off"));
	lv_obj_align(pp.hint, LV_ALIGN_CENTER, (KNOB_INSET + KNOB) / 2, 0);

	pp.knob = plain(pp.track, KNOB_INSET, KNOB_INSET, KNOB, KNOB);
	style_bg_dark(pp.knob, ROLE_WHITE);
	lv_obj_set_style_radius(pp.knob, LV_RADIUS_CIRCLE, 0);
	lv_obj_center(kit_icon(pp.knob, &icons_r32, ICON_POWER, ROLE_REMOVE));

	pp.restart = plain(pp.root, (W - ROUND) / 2, ROUND_Y, ROUND, ROUND);
	fill(pp.restart, true);
	lv_obj_set_style_radius(pp.restart, LV_RADIUS_CIRCLE, 0);
	lv_obj_t *g = lv_label_create(pp.restart);
	style_text_dark(g, &icons_r32, ROLE_WHITE);
	lv_label_set_text(g, ICON_ARROWS_CLOCKWISE);
	lv_obj_center(g);
	lv_obj_add_event_cb(pp.restart, on_restart, LV_EVENT_CLICKED, NULL);
	kit_press_dip(pp.restart);
	lv_obj_t *name = lv_label_create(pp.root);
	style_text_dark(name, type_body, ROLE_WHITE);
	lv_label_set_text(name, tr("Restart"));
	lv_obj_align(name, LV_ALIGN_TOP_MID, 0, ROUND_LABEL_Y);

	pp.cancel = plain(pp.root, (W - CANCEL_W) / 2, CANCEL_Y, CANCEL_W, CANCEL_H);
	fill(pp.cancel, true);
	lv_obj_set_style_radius(pp.cancel, LV_RADIUS_CIRCLE, 0);
	lv_obj_t *c = lv_label_create(pp.cancel);
	style_text_dark(c, type_button, ROLE_WHITE);
	lv_label_set_text(c, tr("Cancel"));
	lv_obj_center(c);
	lv_obj_add_event_cb(pp.cancel, on_cancel, LV_EVENT_CLICKED, NULL);

	lv_obj_add_flag(pp.root, LV_OBJ_FLAG_HIDDEN);
}

void powerpage_open(void (*on_choice)(int choice)) {
	powerpage_close(); /* an open page's -1 goes to its own on_choice */
	lv_anim_delete(&pp, knob_anim);
	pp.fn = on_choice;
	pp.open = true;
	pp.done = false;
	pp.touching = pp.dragging = false;
	place_knob(0);
	lv_obj_move_foreground(pp.root);
	lv_obj_remove_flag(pp.root, LV_OBJ_FLAG_HIDDEN);
}

void powerpage_close(void) {
	if (!pp.open) return;
	lv_anim_delete(&pp, knob_anim);
	pp.open = false;
	pp.touching = pp.dragging = false;
	lv_obj_add_flag(pp.root, LV_OBJ_FLAG_HIDDEN);
	void (*fn)(int) = pp.fn;
	pp.fn = NULL;
	if (fn) fn(-1);
}

bool powerpage_is_open(void) {
	return pp.open;
}

lv_obj_t *powerpage_root(void) {
	return pp.root;
}

/* The knob follows the finger along the track; let go past COMMIT_AT it runs to the end and powers off, short of it
 * it slides back. Every touch is the page's while it shows. */
bool powerpage_touch(bool pressed, int32_t x, int32_t y, uint32_t now) {
	(void)now;
	if (!pp.open) return false;
	if (pp.done) return true;
	if (pressed && !pp.touching) {
		pp.touching = true;
		int32_t kx0 = TRACK_X + KNOB_INSET + pp.kx;
		pp.dragging = y >= TRACK_Y && y < TRACK_Y + TRACK_H && x >= kx0 - GRAB_SLOP && x < kx0 + KNOB + GRAB_SLOP;
		if (pp.dragging) {
			lv_anim_delete(&pp, knob_anim);
			pp.grab = x - pp.kx;
		}
	} else if (pressed && pp.dragging) {
		place_knob(x - pp.grab);
	} else if (!pressed && pp.touching) {
		pp.touching = false;
		if (pp.dragging) {
			pp.dragging = false;
			if (pp.kx >= COMMIT_AT) slide_to(TRAVEL, FINISH_MS, finished);
			else slide_to(0, (uint32_t)(pp.kx * SETTLE_MS / TRAVEL), NULL);
		}
	}
	return true;
}
