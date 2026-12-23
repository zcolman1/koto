/* First run's backdrop: light in the accent drifting over the whole screen, and on the welcome koto's name written into it. */
#ifndef R1_UI_FOCUS_H
#define R1_UI_FOCUS_H

#include "src/ui/style.h"

#define FOCUS_FRAME_MS 40
#define FOCUS_TOUCHES 3

typedef struct {
	lv_point_t point;
	uint32_t start;
} focus_touch_t;

typedef struct {
	lv_obj_t *image;
	lv_image_dsc_t dsc;
	role_t bg;
	uint32_t elapsed, last_tick;
	focus_touch_t touches[FOCUS_TOUCHES];
	unsigned n_touches;
	uint8_t *ink, *when; /* the name's coverage, and the moment each of its pixels is written: NULL without one */
	bool active, wordmark;
} focus_t;

/* The name's place on the screen: across it between the margins, standing on FOCUS_BASELINE. */
#define FOCUS_NAME_W 432
#define FOCUS_NAME_H 186
#define FOCUS_NAME_RISE 182 /* its rows over the baseline */
#define FOCUS_BASELINE 418 /* with the lines around it, midway between the top and the button */
#define FOCUS_SOFT_OPA 190 /* the quieter text's, over the light: a grey would go muddy */

/* Create before the page's text. A press stirs the light. */
void focus_create(focus_t *f, lv_obj_t *parent, role_t bg, bool wordmark);
void focus_resume(focus_t *f); /* exclude the time spent asleep or sliding */
void focus_draw(focus_t *f);
void focus_free(focus_t *f); /* release the pixels until next shown */

#endif
