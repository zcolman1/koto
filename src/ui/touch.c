#include "src/ui/touch.h"

#include "lvgl_private.h" /* the pointer's pressed object: lv_indev_get_active_obj is NULL during a read */
#include "src/ui/overscroll.h"

#define TAP_SLOP 16 /* a press that moves further than this without scrolling is no tap */

static struct {
	lv_indev_read_cb_t read; /* the driver's own */
	void (*fn)(bool pressed, int32_t x, int32_t y, uint32_t now, void *ud);
	void *ud;
	void (*activity)(void);
	bool down, checked; /* a press is on; it has moved past TAP_SLOP and was looked at */
	lv_obj_t *coasting; /* the list a flick was still moving when the press began; compared, never used */
	bool caught;        /* the press landed on it */
	int32_t press_x, press_y, last_x, last_y; /* where it began; the reading before this one */
	uint32_t pressed_at; /* the tick of the last pressed reading */
	bool gesture; /* touch_set_gesture_active */
} touch;

static bool takes_drags(lv_obj_t *obj) {
	for (; obj; obj = lv_obj_get_parent(obj))
		if (lv_obj_has_flag(obj, TOUCH_FLAG_DRAGS) || lv_obj_check_type(obj, &lv_roller_class)) return true;
	return false;
}

/* Only its presence on an object counts (touch_set_read_at_frame); at the delete it does nothing. */
static void read_at_frame_mark(lv_event_t *e) {
	(void)e;
}

void touch_set_read_at_frame(lv_obj_t *obj) {
	lv_obj_add_event_cb(obj, read_at_frame_mark, LV_EVENT_DELETE, NULL);
}

void touch_set_gesture_active(bool active) {
	touch.gesture = active;
}

bool touch_is_gesture_active(void) {
	return touch.gesture;
}

bool touch_reads_at_frame(lv_obj_t *obj) {
	if (touch.gesture) return true;
	for (; obj; obj = lv_obj_get_parent(obj))
		for (uint32_t i = 0, n = lv_obj_get_event_count(obj); i < n; i++)
			if (lv_event_dsc_get_cb(lv_obj_get_event_dsc(obj, i)) == read_at_frame_mark) return true;
	return false;
}

static bool far_from_press(int32_t x, int32_t y) {
	int32_t dx = x - touch.press_x, dy = y - touch.press_y;
	return dx * dx + dy * dy > TAP_SLOP * TAP_SLOP;
}

/* A finger that moves where nothing scrolls (a page that fits, a list at its end) meant to scroll,
 * not to tap: LVGL keeps such a press, so its release would click and a hold would long-press.
 * Once the press has moved past TAP_SLOP and no scroll began, LVGL drops it until the release.
 * The state read here is LVGL's after the readings before this one, so a scroll that the move
 * could start (LVGL's limit is 10 px) has started by then and is left alone. The listener still
 * sees every reading, so the gestures built on them (swipes, pulls) are not affected.
 * The release reading is judged too, against the press point: a flick can end far from where it
 * began before any reading shows it moving, and must not click the row it started on. */
static void drop_moved_press(lv_indev_t *indev, bool pressed, int32_t x, int32_t y) {
	if (!pressed) {
		if (touch.down && !touch.checked && far_from_press(x, y)) {
			lv_obj_t *obj = indev->pointer.act_obj;
			if (obj && !lv_indev_get_scroll_obj(indev) && !takes_drags(obj)) lv_indev_reset(indev, NULL);
		}
		touch.down = false;
		return;
	}
	if (!touch.down) {
		touch.down = true;
		touch.checked = false;
		touch.press_x = touch.last_x = x;
		touch.press_y = touch.last_y = y;
		return;
	}
	bool moved = far_from_press(touch.last_x, touch.last_y);
	touch.last_x = x;
	touch.last_y = y;
	if (touch.checked || !moved) return;
	touch.checked = true;
	lv_obj_t *obj = indev->pointer.act_obj;
	if (!obj || lv_indev_get_scroll_obj(indev) || takes_drags(obj)) return;
	lv_indev_reset(indev, NULL);
	lv_indev_wait_release(indev);
}

/* A finger that lands on a list still coasting from a flick stops it, and that is all: LVGL would
 * also press the row under it, so lifting tapped it and holding long-pressed it. The press's
 * events (pressed, clicks, long presses, released) stop at the pointer, so the row never sees
 * them; a drag from it still scrolls. The reading is looked at before LVGL takes it, while the
 * flick's throw is still running. A press on anything outside that list (the mini player, a
 * header button) is an ordinary one. */
static bool inside(lv_obj_t *obj, const lv_obj_t *list) {
	for (; obj; obj = lv_obj_get_parent(obj))
		if (obj == list) return true;
	return false;
}

static void stop_caught_events(lv_event_t *e) {
	lv_event_code_t code = lv_event_get_code(e);
	if (code == LV_EVENT_PRESSED) touch.caught = touch.coasting && inside(lv_event_get_param(e), touch.coasting);
	if (!touch.caught) return;
	switch (code) {
	case LV_EVENT_PRESSED:
	case LV_EVENT_SHORT_CLICKED:
	case LV_EVENT_CLICKED:
	case LV_EVENT_RELEASED:
	case LV_EVENT_LONG_PRESSED:
	case LV_EVENT_LONG_PRESSED_REPEAT: lv_indev_stop_processing(lv_event_get_target(e)); break;
	default: break;
	}
}

static void read_cb(lv_indev_t *indev, lv_indev_data_t *data) {
	touch.read(indev, data);
	bool pressed = data->state == LV_INDEV_STATE_PRESSED;
	if (pressed && !touch.down) {
		touch.coasting = indev->scroll_throw_anim ? indev->pointer.scroll_obj : overscroll_settling();
		touch.caught = false;
		touch.gesture = false;
	}
	overscroll_touch(pressed);
	if (pressed) touch.pressed_at = lv_tick_get();
	if (pressed && touch.activity) touch.activity();
	drop_moved_press(indev, pressed, data->point.x, data->point.y);
	if (touch.fn) touch.fn(pressed, data->point.x, data->point.y, lv_tick_get(), touch.ud);
	if (!pressed) touch.gesture = false;
}

void touch_install(lv_indev_t *pointer) {
	if (!pointer || touch.read) return;
	touch.read = lv_indev_get_read_cb(pointer);
	overscroll_install(pointer);
	if (touch.read) lv_indev_set_read_cb(pointer, read_cb);
	lv_indev_add_event_cb(pointer, stop_caught_events, LV_EVENT_ALL, NULL);
}

void touch_set_listener(void (*fn)(bool pressed, int32_t x, int32_t y, uint32_t now, void *ud), void *ud) {
	touch.fn = fn;
	touch.ud = ud;
}

void touch_set_activity(void (*fn)(void)) {
	touch.activity = fn;
}

bool touch_is_down(void) {
	return touch.down;
}

void touch_drop_press(void) {
	lv_indev_t *pointer = lv_indev_active();
	for (lv_indev_t *i = lv_indev_get_next(NULL); i && !pointer; i = lv_indev_get_next(i))
		if (lv_indev_get_type(i) == LV_INDEV_TYPE_POINTER) pointer = i;
	if (pointer) {
		lv_indev_reset(pointer, NULL);
		lv_indev_wait_release(pointer);
	}
}

uint32_t touch_still_ms(void) {
	return touch.down ? 0 : lv_tick_elaps(touch.pressed_at);
}
