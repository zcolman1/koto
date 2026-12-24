/* First run's backdrop: light in the accent drifting over the whole screen. */
#ifndef R1_UI_FOCUS_H
#define R1_UI_FOCUS_H

#include "src/ui/style.h"

#define FOCUS_FRAME_MS 33 /* two of the panel's refreshes (32.6 ms): any other time makes long and short frames */
#define FOCUS_TOUCHES 3

typedef struct {
	lv_point_t point;
	uint32_t start;
} focus_touch_t;

typedef struct {
	lv_obj_t *image;
	lv_image_dsc_t dsc;
	role_t bg;
	uint32_t elapsed, last_tick; /* ms on show since focus_free */
	focus_touch_t touches[FOCUS_TOUCHES];
	unsigned n_touches;
	struct {
		int accent, warmth;
		appearance_t appearance;
	} look; /* the picture's: a light at rest is drawn again when these change */
	bool active, live, at_rest;
} focus_t;

#define FOCUS_SOFT_OPA 190 /* the quieter text's, over the light: a grey would go muddy */

/* Create before the page's text. A live light drifts for as long as it is drawn, and a press stirs it. Any other fades in,
 * slows and is at rest after FOCUS_REST_MS: a frame of the light is most of the one core's time, which a page over long
 * work (a first scan makes every cover) must leave to it. */
#define FOCUS_REST_MS 3000
void focus_create(focus_t *f, lv_obj_t *parent, role_t bg, bool live);
void focus_resume(focus_t *f); /* exclude the time spent asleep or sliding */
void focus_draw(focus_t *f); /* nothing to do, and nothing done, once at rest */
void focus_free(focus_t *f); /* release the pixels until next shown */

#endif
