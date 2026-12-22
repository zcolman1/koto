#include "src/ui/gesture.h"

#include <string.h>

#define LOCK_PX 12
#define FLICK_MS 50 /* the speed is measured over this window before the release */
#define FLICK_SPEED 600 /* 0.6 px/ms, in px per second */
#define PULL_COMMIT 200
#define PULL_FLICK_MIN 48
#define ROW_FLICK_MIN 64 /* a quick brush shorter than this never acts on a row */
#define ROW_SLACK 16
#define SLANT_SLOP 32 /* as swipe.c's */

enum { IDLE, PENDING, TRACKING, REJECTED };

static void remember(gesture_core_t *g, int32_t a, uint32_t now) {
	g->hist[g->head].a = a;
	g->hist[g->head].t = now;
	g->head = (g->head + 1) % GESTURE_HISTORY;
	if (g->n < GESTURE_HISTORY) g->n++;
}

/* At least px_per_s along the axis (backwards for a negative one) over the last 50 ms: from the newest reading at
 * least 50 ms old (else the oldest kept) to the release at (a, now). As swipe.c does. */
static bool flicked(const gesture_core_t *g, int32_t a, uint32_t now, int32_t px_per_s) {
	if (g->n == 0) return false;
	unsigned i = (g->head + GESTURE_HISTORY - 1) % GESTURE_HISTORY;
	for (unsigned k = 1; k < g->n && now - g->hist[i].t < FLICK_MS; k++) i = (i + GESTURE_HISTORY - 1) % GESTURE_HISTORY;
	uint32_t ms = now - g->hist[i].t;
	int32_t px = a - g->hist[i].a;
	if (px_per_s < 0) px = -px, px_per_s = -px_per_s;
	return ms > 0 && px > 0 && (int64_t)px * 1000 >= (int64_t)ms * px_per_s;
}

/* The shared state machine. `a` is the coordinate along the gesture's direction, signed so
 * that travelling the right way makes it grow; `c` is across it. *prog is the progress from the
 * press point, never below 0. `allowed` says whether a press here may begin; `lock_px` is how far
 * it must travel to lock; `commit_px`, `flick_min` and `flick_speed` (px/s) judge the release. */
static swipe_action_t core_feed(gesture_core_t *g, bool pressed, int32_t a, int32_t c, uint32_t now, bool allowed,
                                int32_t lock_px, int32_t commit_px, int32_t flick_min, int32_t flick_speed, int32_t *prog) {
	*prog = 0;
	if (!pressed) {
		int state = g->state;
		g->state = IDLE;
		if (state != TRACKING) return SWIPE_NONE;
		*prog = a - g->a0 > 0 ? a - g->a0 : 0;
		return *prog >= commit_px || (*prog >= flick_min && flicked(g, a, now, flick_speed)) ? SWIPE_COMMIT : SWIPE_CANCEL;
	}
	if (g->state == IDLE) {
		g->state = allowed ? PENDING : REJECTED;
		g->a0 = a;
		g->c0 = c;
		g->n = g->head = 0;
		if (allowed) remember(g, a, now);
		return SWIPE_NONE;
	}
	if (g->state == REJECTED) return SWIPE_NONE;

	remember(g, a, now);
	int32_t ma = a - g->a0, mc = c - g->c0;
	if (g->state == PENDING) {
		if ((int64_t)ma * ma + (int64_t)mc * mc < (int64_t)lock_px * lock_px) return SWIPE_NONE;
		int32_t aa = ma < 0 ? -ma : ma, ac = mc < 0 ? -mc : mc;
		if (g->slanted && ma > 0 && aa <= ac && ac < 2 * aa && (int64_t)ma * ma + (int64_t)mc * mc < SLANT_SLOP * SLANT_SLOP)
			return SWIPE_NONE; /* neither way yet */
		if (ma <= 0 || (g->slanted ? aa <= ac : aa < 2 * ac)) {
			g->state = REJECTED;
			return SWIPE_NONE;
		}
		g->state = TRACKING;
		*prog = ma;
		return SWIPE_BEGIN;
	}
	*prog = ma > 0 ? ma : 0;
	return SWIPE_MOVE;
}

void pulldown_reset(pulldown_t *p, int32_t dead_top, int32_t dead_bottom) {
	memset(p, 0, sizeof *p);
	p->dead_top = dead_top;
	p->dead_bottom = dead_bottom;
}

swipe_action_t pulldown_feed(pulldown_t *p, bool pressed, int32_t x, int32_t y, uint32_t now, int32_t *dy) {
	bool allowed = !(y >= p->dead_top && y < p->dead_bottom);
	return core_feed(&p->core, pressed, y, x, now, allowed, LOCK_PX, PULL_COMMIT, PULL_FLICK_MIN, FLICK_SPEED, dy);
}

void rowswipe_reset(rowswipe_t *r, int32_t max, int32_t commit) {
	memset(r, 0, sizeof *r);
	r->max = max;
	r->commit = commit;
	r->core.slanted = true;
}

swipe_action_t rowswipe_feed(rowswipe_t *r, bool pressed, int32_t x, int32_t y, uint32_t now, int32_t *dx) {
	int32_t prog;
	/* leftward travel is positive progress, so feed -x; the core commits a flick alone */
	swipe_action_t act = core_feed(&r->core, pressed, -x, y, now, true, LOCK_PX, INT32_MAX, ROW_FLICK_MIN, FLICK_SPEED, &prog);
	if (act == SWIPE_BEGIN) {
		r->start = prog < SLANT_SLOP ? prog : SLANT_SLOP;
		r->armed = false;
	}
	prog = act == SWIPE_NONE || prog < r->start ? 0 : prog - r->start;
	if (prog > r->max) prog = r->max;
	*dx = -prog;
	if (act == SWIPE_MOVE || act == SWIPE_CANCEL) r->armed = prog >= (r->armed ? r->commit - ROW_SLACK : r->commit);
	if (act == SWIPE_CANCEL && r->armed && !flicked(&r->core, -x, now, -FLICK_SPEED)) return SWIPE_COMMIT;
	return act;
}

void edgepull_reset(edgepull_t *e, int32_t band, int32_t lock, int32_t commit) {
	memset(e, 0, sizeof *e);
	e->band = band;
	e->lock = lock;
	e->commit = commit;
	e->flick_min = INT32_MAX; /* the flick rule is opt-in */
}

void edgepull_set_flick(edgepull_t *e, int32_t min_px, int32_t px_per_s) {
	e->flick_min = min_px;
	e->flick_speed = px_per_s;
}

swipe_action_t edgepull_feed(edgepull_t *e, bool pressed, int32_t x, int32_t y, uint32_t now, int32_t *dy) {
	return core_feed(&e->core, pressed, y, x, now, y < e->band, e->lock, e->commit, e->flick_min, e->flick_speed, dy);
}
