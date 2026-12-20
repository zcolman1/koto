#include "src/ui/swipe.h"

#include <string.h>

#define LOCK_PX 12 /* the gesture is judged once the finger is this far from the press point */
#define SLANT_SLOP 32 /* ... or this far, when slanted is set and it went neither way clearly */
#define COMMIT_DX 160
#define FLICK_DX 48
#define FLICK_MS 50 /* the speed is measured over this window before the release */
/* 0.6 px/ms, as a ratio: px * FLICK_DEN >= ms * FLICK_NUM */
#define FLICK_NUM 6
#define FLICK_DEN 10

enum { IDLE, PENDING, TRACKING, REJECTED };

void swipe_reset(swipe_t *s, int32_t zone_top, int32_t zone_bottom, int32_t zone_right) {
	memset(s, 0, sizeof *s);
	s->zone_top = zone_top;
	s->zone_bottom = zone_bottom;
	s->zone_right = zone_right;
	s->allow_back = true;
	s->commit_dx = COMMIT_DX;
}

static void remember(swipe_t *s, int32_t x, uint32_t now) {
	s->hist[s->head].x = x;
	s->hist[s->head].t = now;
	s->head = (s->head + 1) % SWIPE_HISTORY;
	if (s->n < SWIPE_HISTORY) s->n++;
}

/* At least 0.6 px/ms in the locked direction over the last 50 ms: from the newest reading
 * at least 50 ms old (else the oldest kept) to the release at (x, now). */
static bool flicked(const swipe_t *s, int32_t x, uint32_t now) {
	if (s->n == 0) return false;
	unsigned i = (s->head + SWIPE_HISTORY - 1) % SWIPE_HISTORY;
	for (unsigned k = 1; k < s->n && now - s->hist[i].t < FLICK_MS; k++)
		i = (i + SWIPE_HISTORY - 1) % SWIPE_HISTORY;
	uint32_t ms = now - s->hist[i].t;
	int32_t px = (x - s->hist[i].x) * s->direction;
	return ms > 0 && px > 0 && (int64_t)px * FLICK_DEN >= (int64_t)ms * FLICK_NUM;
}

swipe_action_t swipe_feed(swipe_t *s, bool pressed, int32_t x, int32_t y, uint32_t now, int32_t *dx) {
	*dx = 0;
	if (!pressed) {
		int state = s->state;
		s->state = IDLE;
		if (state != TRACKING) return SWIPE_NONE;
		int32_t distance = (x - s->x0) * s->direction;
		*dx = distance > 0 ? distance : 0;
		return *dx >= s->commit_dx || (*dx >= FLICK_DX && flicked(s, x, now)) ? SWIPE_COMMIT : SWIPE_CANCEL;
	}

	if (s->state == IDLE) {
		bool in_zone = y >= s->zone_top && y < s->zone_bottom && x < s->zone_right;
		s->state = in_zone ? PENDING : REJECTED;
		s->x0 = x;
		s->y0 = y;
		s->n = s->head = 0;
		if (in_zone) remember(s, x, now);
		return SWIPE_NONE;
	}
	if (s->state == REJECTED) return SWIPE_NONE;

	remember(s, x, now);
	int32_t mx = x - s->x0, my = y - s->y0;
	if (s->state == PENDING) {
		if ((int64_t)mx * mx + (int64_t)my * my < LOCK_PX * LOCK_PX) return SWIPE_NONE;
		int32_t ay = my < 0 ? -my : my;
		int32_t ax = mx < 0 ? -mx : mx;
		if (s->slanted && ax <= ay && ay < 2 * ax && (int64_t)mx * mx + (int64_t)my * my < SLANT_SLOP * SLANT_SLOP)
			return SWIPE_NONE; /* neither way yet */
		bool sideways = s->slanted ? ax > ay : ax >= 2 * ay;
		if (!sideways || (mx < 0 && !s->allow_forward) || (mx > 0 && !s->allow_back)) {
			s->state = REJECTED;
			return SWIPE_NONE;
		}
		s->state = TRACKING;
		s->direction = mx > 0 ? 1 : -1;
		*dx = ax;
		return SWIPE_BEGIN;
	}
	int32_t distance = mx * s->direction;
	*dx = distance > 0 ? distance : 0;
	return SWIPE_MOVE;
}
