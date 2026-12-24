#include "src/ui/trackswipe.h"

#include <string.h>

#include "src/core/lang.h"
#include "src/core/prefs.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/gesture.h"
#include "src/ui/kit.h"
#include "src/ui/nav.h"
#include "src/ui/rowact.h"
#include "src/ui/rows.h"
#include "src/ui/touch.h"
#include "src/ui/ui.h"
#include "src/ui/vlist.h"

/* The least the page keeps at the left for Back, where a row has nothing before its title (an artist's tracks A-Z). It
 * is what a numbered row leaves before its own. */
#define BACK_W 68
#define TITLE_CHILD 1
#define RIGHT_CHILD 3

static struct {
	enum { IDLE, ARMED, ROW, SWALLOW } state; /* ARMED: a press on a title, neither way yet; SWALLOW: its row went */
	rowswipe_t left, right; /* right hears x mirrored; at most one of them begins */
	bool can_left;
	int32_t press_x, press_y;
	bool crossed; /* the finger went from one side to the other: no flick acts any more */
	int dir; /* +1 right (the queue), -1 left (Favourites) */
	const trackswipe_row_t *def;
	lv_obj_t *row; /* the one pressed, swiped or on its way back; NULL: none */
	size_t index;  /* what it showed */
	lib_track_t track;
	char rel[sizeof(((lib_track_t *)0)->path)];
	bool fav;  /* it was a favourite as the swipe began */
	bool fav_read; /* fav and rel are this touch's */
	bool tell; /* def->changed is due once the row is back */
	rowact_t act; /* one for every list, moved to the one swiped */
	bool made;
} t;

static bool same_row(void) {
	return t.row && !lv_obj_has_flag(t.row, LV_OBJ_FLAG_HIDDEN) && vlist_index_of(t.row) == t.index;
}

/* A search can replace a result in the same slot during the press or drag. Check at
 * both boundaries, not at every move: some lists look the path up in the library. */
static bool same_track(void) {
	lib_track_t current;
	return same_row() && ui_library() && t.def->track(t.row, &current) && !strcmp(current.path, t.track.path);
}

/* The row stands for another track now, or goes: it is where it belongs, and the band closes. */
static void lose_row(void) {
	if (t.row) lv_obj_set_x(t.row, 0);
	t.row = NULL;
	if (t.made) rowact_hide(&t.act);
}

void trackswipe_rebind(lv_obj_t *row) {
	if (t.state == ROW && row == t.row && !same_track()) {
		lose_row();
		t.state = SWALLOW;
	}
}

static void place(int32_t x) {
	if (same_row()) lv_obj_set_x(t.row, x);
	else lose_row();
}

static void settled(bool left) {
	(void)left;
	if (t.row) lv_obj_set_x(t.row, 0);
	t.row = NULL;
	if (!t.tell) return;
	t.tell = false;
	if (t.def->changed) t.def->changed();
}

/* The list it lay in was deleted: the next swipe makes another. */
static void on_band_delete(lv_event_t *e) {
	(void)e;
	lv_anim_delete(&t.act, NULL);
	t.made = t.tell = false;
	t.row = NULL;
	if (t.state != IDLE) t.state = SWALLOW;
}

static void on_row_delete(lv_event_t *e) {
	if (lv_event_get_target_obj(e) != t.row) return;
	t.row = NULL;
	if (t.state != IDLE) t.state = SWALLOW;
}

static void on_press(lv_event_t *e) {
	lv_obj_t *row = lv_event_get_current_target_obj(e);
	const trackswipe_row_t *def = lv_event_get_user_data(e);
	lv_indev_t *indev = lv_event_get_indev(e);
	if (!indev || t.state != IDLE || strcmp(prefs_get(TRACKSWIPE_PREF, "1"), "0") == 0) return;
	lv_point_t p;
	lv_indev_get_point(indev, &p);
	lv_area_t at, title, right;
	lv_obj_get_coords(row, &at);
	lv_obj_get_coords(lv_obj_get_child(row, TITLE_CHILD), &title);
	lv_obj_get_coords(lv_obj_get_child(row, RIGHT_CHILD), &right);
	if (p.x < LV_MAX(title.x1, at.x1 + BACK_W)) return;
	if (!ui_library() || !def->track(row, &t.track)) return;
	t.state = ARMED;
	t.def = def;
	t.row = row;
	t.index = vlist_index_of(row);
	t.can_left = !nav_np_swipe() || p.x < right.x1;
	t.press_x = p.x;
	t.press_y = p.y;
	t.crossed = t.fav_read = false;
	rowswipe_reset(&t.left, lv_area_get_width(&at), ROWACT_COMMIT);
	rowswipe_reset(&t.right, lv_area_get_width(&at), ROWACT_COMMIT);
	int32_t d;
	uint32_t now = lv_tick_get();
	rowswipe_feed(&t.left, true, p.x, p.y, now, &d);
	rowswipe_feed(&t.right, true, -p.x, p.y, now, &d);
}

void trackswipe_row(lv_obj_t *row, const trackswipe_row_t *def) {
	lv_obj_add_event_cb(row, on_press, LV_EVENT_PRESSED, (void *)def);
	lv_obj_add_event_cb(row, on_row_delete, LV_EVENT_DELETE, NULL);
}

/* The band for that side; the row lies in its place. */
static void show_side(int dir) {
	t.dir = dir;
	if (dir > 0) {
		/* TR: under an icon beside a track swiped right: add it to the queue. 80 px at the most */
		rowact_look(&t.act, ICON_QUEUE, trc("swipe", "Queue"), ROLE_ACCENT_FILL, ROLE_ON_ACCENT);
	} else {
		if (!t.fav_read) {
			userdata_t *u = ui_userdata();
			if (!library_rel(ui_library(), t.track.path, t.rel, sizeof t.rel)) t.rel[0] = '\0';
			t.fav = u && t.rel[0] && userdata_is_favourite(u, t.rel);
			t.fav_read = true;
		}
		if (t.fav) rowact_look(&t.act, ICON_HEART_BREAK, tr("Remove"), ROLE_REMOVE, ROLE_WHITE);
		/* TR: under a heart beside a track swiped left: make it a favourite. 80 px at the most */
		else rowact_look(&t.act, ICON_HEART, trc("swipe", "Favourite"), ROLE_HEART, ROLE_WHITE);
	}
	rowact_begin(&t.act, lv_obj_get_y(t.row));
}

static void begin(int dir) {
	/* The row is not pressed any more: no tap at the release, no hold. */
	lv_indev_t *pointer = lv_indev_active();
	if (pointer) {
		lv_indev_reset(pointer, NULL);
		lv_indev_wait_release(pointer);
	}
	if (!same_track()) {
		lose_row();
		t.state = SWALLOW;
		return;
	}
	t.state = ROW;
	touch_set_gesture_active(true);
	lv_obj_t *list = lv_obj_get_parent(t.row);
	if (!t.made) {
		rowact_create(&t.act, list, lv_obj_get_width(t.row), KIT_ROW_H, ICON_QUEUE, "", ROLE_ACCENT_FILL, place, settled);
		lv_obj_add_event_cb(t.act.box, on_band_delete, LV_EVENT_DELETE, NULL);
		t.made = true;
	} else if (lv_obj_get_parent(t.act.box) != list) {
		lv_obj_set_parent(t.act.box, list);
	}
	t.act.w = lv_obj_get_width(t.row);
	show_side(dir);
}

static void commit(void) {
	if (t.dir > 0) {
		const ui_actions_t *a = ui_actions();
		const char *path = t.track.path;
		if (a && a->queue_add) a->queue_add(&path, 1, false, t.track.title); /* toasts, refused too */
	} else if (t.rel[0]) {
		t.tell = rows_set_favourite(t.rel, false, !t.fav);
	}
}

/* The row is back in its place under a finger still down: 12 px on, past where it set off, it goes out the other side,
 * with that side's action. The recogniser of that side starts over there, as from a press. */
static bool cross(int32_t x, uint32_t now) {
	int to = -t.dir;
	if (to < 0 && !t.can_left) return false;
	rowswipe_t *from = t.dir > 0 ? &t.right : &t.left, *r = to > 0 ? &t.right : &t.left;
	int32_t d, x0 = t.press_x + t.dir * from->start;
	rowswipe_reset(r, from->max, from->commit);
	rowswipe_feed(r, true, to > 0 ? -x0 : x0, t.press_y, now, &d);
	/* its height says nothing by now: the touch is the row's, however the finger has wandered */
	if (rowswipe_feed(r, true, to > 0 ? -x : x, t.press_y, now, &d) != SWIPE_BEGIN) return false;
	t.press_x = x0;
	t.crossed = true;
	show_side(to);
	return true;
}

static void feed_row(bool pressed, int32_t x, int32_t y, uint32_t now) {
	rowswipe_t *r = t.dir > 0 ? &t.right : &t.left;
	int32_t d;
	switch (rowswipe_feed(r, pressed, t.dir > 0 ? -x : x, y, now, &d)) {
	case SWIPE_MOVE:
		if (d == 0 && cross(x, now)) break;
		rowact_follow(&t.act, t.dir > 0 ? -d : d, r->armed);
		break;
	case SWIPE_COMMIT:
		/* A flick back to call the swipe off runs past the row's place: on the other side it is no flick. */
		if ((!t.crossed || r->armed) && same_track()) commit();
		rowact_back(&t.act);
		break;
	case SWIPE_CANCEL:
		rowact_back(&t.act);
		break;
	default:
		break;
	}
}

void trackswipe_press(void) {
	t.state = IDLE;
	if (t.made) rowact_finish(&t.act);
}

bool trackswipe_touch(bool pressed, int32_t x, int32_t y, uint32_t now) {
	if (t.state == ARMED) {
		lv_indev_t *pointer = lv_indev_active();
		if (!pressed || (pointer && lv_indev_get_scroll_obj(pointer))) { /* a tap, or the list scrolls */
			t.state = IDLE;
			return false;
		}
		int32_t d;
		if (t.can_left && rowswipe_feed(&t.left, true, x, y, now, &d) == SWIPE_BEGIN) begin(-1);
		else if (rowswipe_feed(&t.right, true, -x, y, now, &d) == SWIPE_BEGIN) begin(1);
		return t.state != ARMED;
	}
	if (t.state == IDLE) return false;
	if (t.state == ROW && !same_row()) { /* the list changed under the finger: nothing is done to what is there now */
		lose_row();
		t.state = SWALLOW;
	}
	if (t.state == ROW) feed_row(pressed, x, y, now);
	if (!pressed) t.state = IDLE;
	return true;
}

void trackswipe_cancel(void) {
	if (t.state == ROW) rowact_back(&t.act);
	t.state = IDLE;
}
