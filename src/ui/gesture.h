/* Vertical pull-down and leftward row-swipe recognisers, in the style of swipe.h.
 * Pure: no LVGL. Both reuse swipe_action_t. */
#ifndef R1_UI_GESTURE_H
#define R1_UI_GESTURE_H

#include <stdbool.h>
#include <stdint.h>

#include "src/ui/swipe.h"

#define GESTURE_HISTORY 16

typedef struct {
	int state;
	int32_t a0, c0; /* the press point: along the gesture's axis, and across it */
	struct {
		int32_t a;
		uint32_t t;
	} hist[GESTURE_HISTORY]; /* the latest readings while pressed, for the release speed */
	unsigned head, n;
} gesture_core_t;

typedef struct {
	gesture_core_t core;
	int32_t dead_top, dead_bottom;
} pulldown_t;

/* A press in [dead_top, dead_bottom) (the seek bar) never begins one. */
void pulldown_reset(pulldown_t *, int32_t dead_top, int32_t dead_bottom);
/* Locks 12 px from the press when downward travel is at least twice the sideways
 * travel: BEGIN, MOVE per reading, then COMMIT on release at dy >= 200, or at
 * dy >= 48 moving 0.6 px/ms or faster over the last 50 ms; else CANCEL. *dy >= 0. */
swipe_action_t pulldown_feed(pulldown_t *, bool pressed, int32_t x, int32_t y, uint32_t now, int32_t *dy);

typedef struct {
	gesture_core_t core;
	int32_t reveal_w;
} rowswipe_t;

void rowswipe_reset(rowswipe_t *, int32_t reveal_w); /* 120 */
/* Leftward lock (12 px, |dx| >= 2|dy|); *dx in [-reveal_w, 0] while moving; COMMIT
 * (stay open) on release past reveal_w / 2, or a leftward flick of at least 48 px at 0.6 px/ms;
 * else CANCEL. */
swipe_action_t rowswipe_feed(rowswipe_t *, bool pressed, int32_t x, int32_t y, uint32_t now, int32_t *dx);

typedef struct {
	gesture_core_t core;
	int32_t band, lock, commit;
	int32_t flick_min; /* INT32_MAX while the flick rule is off */
	int32_t flick_speed; /* px per second */
} edgepull_t;

/* Only a press at y < band may begin one (any other press is rejected for its whole touch).
 * For an upward drag from the bottom edge, feed mirrored y (800 - y) with band = INT32_MAX.
 * The panel's pull-down: 50, 24, 267; its swipe up: INT32_MAX, 24, 200; the lock screen's: INT32_MAX, 24, 267, with a flick (96, 600). */
void edgepull_reset(edgepull_t *, int32_t band, int32_t lock, int32_t commit);
/* Locks `lock` px from the press when downward travel is at least twice the sideways travel:
 * BEGIN, MOVE per reading, then COMMIT on release at dy >= commit (or, once edgepull_set_flick is
 * called, at dy >= its min_px moving that fast over the last 50 ms), else CANCEL. *dy >= 0. */
swipe_action_t edgepull_feed(edgepull_t *, bool pressed, int32_t x, int32_t y, uint32_t now, int32_t *dy);

/* Opts in to the flick rule (reset turns it off): a release after at least min_px at px_per_s or
 * faster commits however short the drag. Swipe back's rule is 48 and 600 (0.6 px/ms). */
void edgepull_set_flick(edgepull_t *, int32_t min_px, int32_t px_per_s);

#endif
