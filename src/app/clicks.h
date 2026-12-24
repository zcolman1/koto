#ifndef R1_APP_CLICKS_H
#define R1_APP_CLICKS_H

#include <stdint.h>

/* The in-line remote's clicks (decision 5): only the single click's
 * KEY_PLAYPAUSE arrives, so the app counts them. A press opens (or extends) a
 * CLICKS_WINDOW_MS window; at its end the count is 1, 2, or 3 for three or more
 * (what each does is keybind.h's). Pure: times are CLOCK_MONOTONIC ms. */

#define CLICKS_WINDOW_MS 300u

typedef struct {
	int clicks;   /* presses in the open window; 0: idle */
	uint64_t due; /* when the window closes */
} clicks_t;       /* zeroed: idle */

/* A press (not a release; a held key is one press): due = now + CLICKS_WINDOW_MS. */
void clicks_press(clicks_t *c, uint64_t now);
/* When to call clicks_take; UINT64_MAX when idle. */
uint64_t clicks_deadline(const clicks_t *c);
/* 0 when idle or before due; else the clicks, 3 at the most, and idle again. */
int clicks_take(clicks_t *c, uint64_t now);
/* Drops a pending count (a remote NEXT or PREV acts at once). */
void clicks_cancel(clicks_t *c);

#endif
