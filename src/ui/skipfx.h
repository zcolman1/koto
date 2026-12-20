/* How the title and artist lines follow a sideways swipe that skips a track on the mini player. While the
 * finger is down they slide with it and fade over half the width. On a skip they carry on out the way the swipe went,
 * and the moment the watched label's text changes (the next track came in), or after SKIPFX_WAIT_MS, they come back
 * in from the other side. A swipe that does not skip glides them back. */
#ifndef R1_UI_SKIPFX_H
#define R1_UI_SKIPFX_H

#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"

#define SKIPFX_WAIT_MS 400

/* Settings > Lists and gestures, all on unless "0": the swipe itself (both places), the lines' animation on the mini
 * player, and the cover's on Now Playing (coverslide.h), whose lines stay put. */
#define SKIPFX_PREF_SWIPE "gesture.track_swipe"
#define SKIPFX_PREF_ANIM_MINI "gesture.track_anim_mini"
#define SKIPFX_PREF_ANIM_NP "gesture.track_anim_np"
bool skipfx_pref(const char *key);

typedef struct {
	lv_obj_t *objs[2]; /* moved and faded */
	lv_obj_t *watch;   /* a label whose text changes with the track */
	int32_t width;     /* the area's width: the lines are gone at width / 2 */
	int32_t x;         /* the offset now */
	int32_t from, to;  /* an animation's ends */
	int dir;           /* the way the lines went out: +1 right, -1 left */
	bool fading_in;    /* the animation running is the way back in */
	char was[256];     /* watch's text at the skip */
	lv_timer_t *timer; /* waits for the text to change */
	uint32_t t0;       /* the release that skipped */
	bool still;        /* the animation is off: the lines never move (skipfx_set_still) */
} skipfx_t;

void skipfx_init(skipfx_t *, lv_obj_t *a, lv_obj_t *b, lv_obj_t *watch, int32_t width);
/* On: the lines stay put through a swipe (put back first if they were moving). */
void skipfx_set_still(skipfx_t *, bool on);
void skipfx_drag(skipfx_t *, int32_t dx); /* the finger is dx from where it went down; stops anything running */
/* The finger let go: skipped (dir +1 right, -1 left), or not. */
void skipfx_release(skipfx_t *, bool skipped, int dir);
void skipfx_stop(skipfx_t *); /* at once back where they belong */

#endif
