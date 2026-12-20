#include "src/ui/skipfx.h"

#include <stdio.h> /* snprintf */
#include <string.h>

#include "src/core/prefs.h"

#define OUT_MS 140  /* from where the finger let go to gone */
#define BACK_MS 180 /* a swipe that did not skip, back to rest */
#define IN_MS 150   /* the next track's lines, in from the other side */
#define IN_FROM 4   /* ... starting a quarter of the width out */
#define POLL_MS 5   /* as often as the UI loop runs */

static void place(skipfx_t *f, int32_t x, lv_opa_t opa) {
	f->x = x;
	for (size_t i = 0; i < 2; i++) {
		if (!f->objs[i]) continue;
		lv_obj_set_style_translate_x(f->objs[i], x, 0);
		lv_obj_set_style_opa(f->objs[i], opa, 0);
	}
}

/* Faded by distance: opaque at rest, gone at half the width. */
static lv_opa_t opa_at(const skipfx_t *f, int32_t x) {
	int32_t a = x < 0 ? -x : x, half = f->width / 2;
	return a >= half ? LV_OPA_TRANSP : (lv_opa_t)(LV_OPA_COVER - a * LV_OPA_COVER / half);
}

static void anim_cb(void *var, int32_t v) {
	skipfx_t *f = var;
	int32_t x = f->from + (int32_t)((int64_t)(f->to - f->from) * v / 1024);
	/* Coming in, the fade follows the time, so the lines are clear at the end of their short way. */
	place(f, x, f->fading_in ? (lv_opa_t)(v * LV_OPA_COVER / 1024) : opa_at(f, x));
}

static void run(skipfx_t *f, int32_t from, int32_t to, uint32_t ms, bool in) {
	f->from = from;
	f->to = to;
	f->fading_in = in;
	lv_anim_t a;
	lv_anim_init(&a);
	lv_anim_set_var(&a, f);
	lv_anim_set_exec_cb(&a, anim_cb);
	lv_anim_set_values(&a, 0, 1024);
	lv_anim_set_duration(&a, ms);
	lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
	a.act_time = 16; /* a refresh: the next frame already moves, rather than showing the start again */
	lv_anim_start(&a);
}

static const char *watched(const skipfx_t *f) {
	return f->watch ? lv_label_get_text(f->watch) : "";
}

/* The next track's lines, in from the other side: as soon as its title shows, even while the old lines are still on
 * their way out (they are mostly faded by then). */
static void come_in(skipfx_t *f) {
	if (f->timer) {
		lv_timer_delete(f->timer);
		f->timer = NULL;
	}
	lv_anim_delete(f, anim_cb);
	/* Hidden at the start of their way in, then the frame the new track brought (a new cover) drawn now, before the
	 * clock starts: else that one frame takes part of the way in, and the lines jump. After it only the lines' own
	 * area redraws. */
	int32_t from = -f->dir * f->width / IN_FROM;
	place(f, from, LV_OPA_TRANSP);
	lv_refr_now(NULL);
	run(f, from, 0, IN_MS, true);
}

/* From the release: watches the title for the next track's (or gives up after SKIPFX_WAIT_MS). */
static void poll_cb(lv_timer_t *t) {
	skipfx_t *f = lv_timer_get_user_data(t);
	if (strcmp(watched(f), f->was) != 0 || lv_tick_get() - f->t0 >= SKIPFX_WAIT_MS) come_in(f);
}

static void halt(skipfx_t *f) {
	lv_anim_delete(f, anim_cb);
	if (f->timer) {
		lv_timer_delete(f->timer);
		f->timer = NULL;
	}
}

void skipfx_init(skipfx_t *f, lv_obj_t *a, lv_obj_t *b, lv_obj_t *watch, int32_t width) {
	memset(f, 0, sizeof *f);
	f->objs[0] = a;
	f->objs[1] = b;
	f->watch = watch;
	f->width = width;
}

bool skipfx_pref(const char *key) {
	return strcmp(prefs_get(key, "1"), "0") != 0;
}

void skipfx_set_still(skipfx_t *f, bool on) {
	if (on && !f->still) skipfx_stop(f);
	f->still = on;
}

void skipfx_drag(skipfx_t *f, int32_t dx) {
	if (f->still) return;
	halt(f);
	place(f, dx, opa_at(f, dx));
}

void skipfx_release(skipfx_t *f, bool skipped, int dir) {
	if (f->still) return;
	halt(f);
	if (!skipped) {
		run(f, f->x, 0, BACK_MS, false);
		return;
	}
	f->dir = dir;
	snprintf(f->was, sizeof f->was, "%s", watched(f));
	f->t0 = lv_tick_get();
	run(f, f->x, dir * f->width / 2, OUT_MS, false);
	f->timer = lv_timer_create(poll_cb, POLL_MS, f);
}

void skipfx_stop(skipfx_t *f) {
	halt(f);
	place(f, 0, LV_OPA_COVER);
}
