#include "src/ui/overscroll.h"

#include <math.h>
#include <stdlib.h>

#include "lvgl_private.h" /* lv_obj_scroll_by_raw: past the edge, unclamped */

/* The stretch's stiffness: at the edge a drag moves the list this share of the finger's travel, less the further
 * it goes, and never BAND_DIM of the view's height out (0.55 and the whole height let it go too far: a 300 px pull
 * showed 134 px; now 81). */
#define BAND_C 0.35f
#define BAND_DIM 0.5f
/* The spring past the edge is critically damped with this time constant: a flick arriving at v px/ms runs
 * v * SPRING_MS / e px out (its peak, SPRING_MS after the edge) and is back within about 7 * SPRING_MS; a list let go
 * out there is back as soon. */
#define SPRING_MS 65.0f
/* A flick faster than this at the edge runs out no further than this one (about 84 px). */
#define V_MAX 3.5f
#define SPRING_MAX_MS 1500.0f
/* A throw's step with no step before it (or after a pause): one frame's worth. */
#define FRAME_MS 16.0f

float overscroll_band(float pull, float dim) {
	if (pull <= 0 || dim <= 0) return 0;
	return dim * pull * BAND_C / (pull * BAND_C + dim);
}

float overscroll_unband(float shown, float dim) {
	if (shown <= 0 || dim <= 0) return 0;
	if (shown > dim - 1) shown = dim - 1;
	return shown * dim / (BAND_C * (dim - shown));
}

float overscroll_spring(float o0, float v0, float t_ms, float *v) {
	const float w = 1.0f / SPRING_MS;
	float b = v0 + w * o0, e = expf(-w * t_ms);
	if (v) *v = (b - w * (o0 + b * t_ms)) * e;
	return (o0 + b * t_ms) * e;
}

static struct {
	lv_indev_t *pointer;
	bool down;
	/* The drag past the edge: where the finger has pulled it, unbanded, so a slow drag still meets the stretch.
	 * Taken again from the list when it is not where the drag left it (drag_p). */
	lv_obj_t *drag_obj; /* compared, never read */
	lv_dir_t drag_dir;
	float drag_r;
	int32_t drag_p;
	/* The spring past an edge: a throw's (LVGL moves the list a step at a time) or its own (settle). */
	bool on, own;
	lv_obj_t *obj;
	lv_dir_t dir;
	int edge; /* -1: the top (left), 1: the bottom (right) */
	uint32_t t0;
	float t0_ms; /* before t0: the time it had already spent past the edge at its first step */
	float o0, v0;
	/* The throw's last step, for its speed. */
	lv_obj_t *step_obj; /* compared, never read */
	uint32_t step_at;
	/* The last list moved past an edge, for the release: compared, and read only once lv_obj_is_valid. */
	lv_obj_t *last;
	lv_dir_t last_dir;
} os;

static float dim_of(lv_obj_t *obj, lv_dir_t dir) {
	return BAND_DIM * (float)(dir == LV_DIR_HOR ? lv_obj_get_width(obj) : lv_obj_get_height(obj));
}

/* The scroll position (start: the scroll on the near side) and its end (start + end, never below 0: a list that
 * fits has none). */
static int32_t range_of(int32_t start, int32_t end) {
	int64_t r = (int64_t)start + end;
	return r > 0 ? (int32_t)r : 0;
}

/* How far past an edge p is, and which edge (0 when inside). */
static int32_t past(int32_t p, int32_t range, int *edge) {
	if (p < 0) {
		*edge = -1;
		return -p;
	}
	if (p > range) {
		*edge = 1;
		return p - range;
	}
	*edge = 0;
	return 0;
}

static void get_pos(lv_obj_t *obj, lv_dir_t dir, int32_t *p, int32_t *range) {
	int32_t start = dir == LV_DIR_HOR ? lv_obj_get_scroll_left(obj) : lv_obj_get_scroll_top(obj);
	int32_t end = dir == LV_DIR_HOR ? lv_obj_get_scroll_right(obj) : lv_obj_get_scroll_bottom(obj);
	*p = start;
	*range = range_of(start, end);
}

/* ---- the drag ---------------------------------------------------------------------- */

static float band_pos(float r, int32_t range, float dim) {
	if (r < 0) return -overscroll_band(-r, dim);
	if (r > (float)range) return (float)range + overscroll_band(r - (float)range, dim);
	return r;
}

static float unband_pos(int32_t p, int32_t range, float dim) {
	if (p < 0) return -overscroll_unband((float)-p, dim);
	if (p > range) return (float)range + overscroll_unband((float)(p - range), dim);
	return (float)p;
}

static int32_t on_drag(lv_obj_t *obj, lv_dir_t dir, int32_t diff, int32_t start, int32_t end) {
	int32_t p = start, range = range_of(start, end);
	float dim = dim_of(obj, dir);
	if (obj != os.drag_obj || dir != os.drag_dir || p != os.drag_p) {
		os.drag_obj = obj;
		os.drag_dir = dir;
		os.drag_r = unband_pos(p, range, dim);
	}
	float r = os.drag_r - (float)diff; /* the finger down (diff > 0) takes the list toward its top */
	if (r < 0 && dir == LV_DIR_VER && lv_obj_has_flag(obj, OVERSCROLL_FLAG_NO_TOP_PULL)) {
		float floor = os.drag_r < 0 ? os.drag_r : 0;
		if (r < floor) r = floor;
	}
	int32_t to = (int32_t)lroundf(band_pos(r, range, dim));
	os.drag_r = r;
	os.drag_p = to;
	int edge;
	if (past(to, range, &edge)) {
		os.last = obj;
		os.last_dir = dir;
	}
	return p - to;
}

/* ---- the spring -------------------------------------------------------------------- */

static void settle_cb(void *var, int32_t unused);

static void spring_begin(lv_obj_t *obj, lv_dir_t dir, int edge, float o0, float v0, uint32_t now, float before_ms, bool own) {
	os.on = true;
	os.own = own;
	os.obj = obj;
	os.dir = dir;
	os.edge = edge;
	os.t0 = now;
	os.t0_ms = before_ms;
	os.o0 = o0;
	os.v0 = v0 > V_MAX ? V_MAX : v0;
	os.last = obj;
	os.last_dir = dir;
}

/* Where the spring puts the list now: *to, and true while it goes on; false when it is over (*to the edge), with
 * *back the speed (px/ms) it went back in with, when it did. */
static bool spring_at(uint32_t now, int32_t range, int32_t *to, float *back) {
	float t = (float)(uint32_t)(now - os.t0) + os.t0_ms, v;
	float o = overscroll_spring(os.o0, os.v0, t, &v);
	int32_t at = os.edge < 0 ? 0 : range;
	*back = 0;
	if (o <= 0 && v < 0) *back = -v; /* through the edge, inward */
	if ((o < 0.5f && v <= 0) || t > SPRING_MAX_MS) {
		*to = at;
		return false;
	}
	int32_t out = (int32_t)lroundf(o);
	*to = os.edge < 0 ? at - out : at + out;
	return true;
}

static int32_t on_throw(lv_obj_t *obj, lv_dir_t dir, int32_t step, int32_t start, int32_t end, int32_t *move) {
	uint32_t now = lv_tick_get();
	float dt = obj == os.step_obj ? (float)(uint32_t)(now - os.step_at) : 0;
	if (dt < 1 || dt > 50) dt = FRAME_MS;
	os.step_obj = obj;
	os.step_at = now;
	*move = 0;
	/* A press stops the throw where it is (LVGL gives it one last step): the drag goes on from there, or the
	 * release takes it back. */
	if (os.down) {
		os.on = false;
		return 0;
	}
	int32_t p = start, range = range_of(start, end);
	if (!(os.on && !os.own && os.obj == obj && os.dir == dir)) {
		if (os.on && os.own) lv_anim_delete(os.obj, settle_cb);
		os.on = false;
		int edge;
		int32_t o = past(p, range, &edge);
		if (o > 0) {
			/* Let go past the edge: back from there, the flick's speed (outward at the top: the list going down) taken in. */
			spring_begin(obj, dir, edge, (float)o, (float)(edge < 0 ? step : -step) / dt, now, 0, false);
		} else {
			int32_t to = p - step;
			if (to >= 0 && to <= range) {
				*move = step;
				return step;
			}
			/* This step reaches the edge: the rest of it is already the spring's. */
			edge = to < 0 ? -1 : 1;
			float v = (float)abs(step) / dt;
			int32_t over = to < 0 ? -to : to - range;
			spring_begin(obj, dir, edge, 0, v, now, (float)over / v, false);
		}
	}
	int32_t to;
	float back;
	bool going = spring_at(now, range, &to, &back);
	*move = p - to;
	if (going) return os.edge < 0 ? 100 : -100; /* any throw: LVGL goes on calling; the spring ignores it */
	os.on = false;
	if (back <= 0) return 0;
	/* Through the edge and on into the list: a throw of its own from here. */
	int32_t in = (int32_t)lroundf(back * FRAME_MS);
	return os.edge < 0 ? -in : in;
}

/* ---- the release ------------------------------------------------------------------- */

static void scroll_to(lv_obj_t *obj, lv_dir_t dir, int32_t p, int32_t to) {
	if (p == to) return;
	if (dir == LV_DIR_HOR) lv_obj_scroll_by_raw(obj, p - to, 0);
	else lv_obj_scroll_by_raw(obj, 0, p - to);
}

static void settle_cb(void *var, int32_t unused) {
	(void)unused;
	lv_obj_t *obj = var;
	int32_t p, range, to;
	float back;
	get_pos(obj, os.dir, &p, &range);
	bool going = spring_at(lv_tick_get(), range, &to, &back);
	scroll_to(obj, os.dir, p, to);
	if (going) return;
	lv_anim_delete(obj, settle_cb);
	lv_obj_send_event(obj, LV_EVENT_SCROLL_END, NULL);
}

/* Over, stopped by a press, or gone with its list. */
static void settle_deleted(lv_anim_t *a) {
	if (os.on && os.own && os.obj == a->var) os.on = false;
}

/* After LVGL has taken the release: a list left past its edge that no throw moves (a press stopped its spring, a
 * gesture took the touch) springs back on its own. */
static void settle_check(void *unused) {
	(void)unused;
	lv_obj_t *obj = os.last;
	if (os.down || os.on || !obj || !lv_obj_is_valid(obj)) return;
	if (os.pointer && lv_indev_get_scroll_obj(os.pointer) == obj) return;
	int32_t p, range;
	int edge;
	get_pos(obj, os.last_dir, &p, &range);
	int32_t o = past(p, range, &edge);
	if (!o) return;
	spring_begin(obj, os.last_dir, edge, (float)o, 0, lv_tick_get(), 0, true);
	lv_obj_send_event(obj, LV_EVENT_SCROLL_BEGIN, NULL);
	lv_anim_t a;
	lv_anim_init(&a);
	lv_anim_set_var(&a, obj);
	lv_anim_set_exec_cb(&a, settle_cb);
	lv_anim_set_deleted_cb(&a, settle_deleted);
	lv_anim_set_duration(&a, 1024);
	lv_anim_set_values(&a, 0, 1024);
	lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
	lv_anim_start(&a);
}

void overscroll_touch(bool pressed) {
	if (pressed == os.down) return;
	os.down = pressed;
	if (pressed) {
		if (os.on && os.own) { /* stops where it is */
			lv_obj_t *obj = os.obj;
			lv_anim_delete(obj, settle_cb);
			lv_obj_send_event(obj, LV_EVENT_SCROLL_END, NULL);
		}
		os.on = false;
		return;
	}
	lv_async_call(settle_check, NULL);
}

lv_obj_t *overscroll_settling(void) {
	return os.on && os.own ? os.obj : NULL;
}

void overscroll_install(lv_indev_t *pointer) {
	os.pointer = pointer;
	lv_indev_scroll_set_elastic_cbs(on_drag, on_throw);
}
