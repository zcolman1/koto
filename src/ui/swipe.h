/* Horizontal navigation recognizer: separates drags from taps/vertical scrolling
 * and judges completion on release. Pure: no LVGL. */
#ifndef R1_UI_SWIPE_H
#define R1_UI_SWIPE_H

#include <stdbool.h>
#include <stdint.h>

typedef enum { SWIPE_NONE, SWIPE_BEGIN, SWIPE_MOVE, SWIPE_COMMIT, SWIPE_CANCEL } swipe_action_t;

#define SWIPE_HISTORY 16

typedef struct {
	int32_t zone_top, zone_bottom, zone_right;
	int state;
	bool allow_back; /* default true (swipe_reset); false rejects a rightward lock as a leftward one is without allow_forward */
	bool allow_forward; /* default false; true also recognizes a leftward Forward */
	bool slanted; /* default false; true takes a thumb's arc too (swipe_feed) */
	int32_t commit_dx; /* default 160 (swipe_reset): a release this far out commits, however slow */
	int direction; /* +1 Back, -1 Forward; fixed once the gesture locks */
	int32_t x0, y0; /* the press point */
	struct {
		int32_t x;
		uint32_t t;
	} hist[SWIPE_HISTORY]; /* the latest readings while pressed, for the release speed */
	unsigned head, n;
} swipe_t;

/* [zone_top, zone_bottom) is the content area's y range and x < zone_right
 * its width: a press outside it (the header, the mini player, the A–Z strip's
 * column) never begins a swipe. */
void swipe_reset(swipe_t *, int32_t zone_top, int32_t zone_bottom, int32_t zone_right);
/* One pointer reading. Once the finger is 12 px from the press point the
 * gesture locks: BEGIN when horizontal travel is at least twice the vertical,
 * right for Back (when allow_back is set), or left for Forward when allow_forward is set,
 * else nothing until release. With slanted set, anything flatter than 45 degrees locks, a way between that and the
 * vertical (under 2:1) is judged again at each reading up to 32 px, and only then is it nothing: a thumb's swipe sets
 * off on an arc, (-12, 7) or (-10, 9) at its first 12 px (recorded on the R1, 2026-12-20). What is vertical by 2:1
 * is let go of at 12 px either way, as the pull-down (gesture.h) takes it there.
 * Then MOVE per reading, and on release COMMIT (dx >= commit_dx, or >= 48 at 0.6 px/ms
 * or faster over the last 50 ms) or CANCEL.
 * *dx is the x distance from the press point, never below 0 (0 for NONE). */
swipe_action_t swipe_feed(swipe_t *, bool pressed, int32_t x, int32_t y, uint32_t now, int32_t *dx);

#endif
