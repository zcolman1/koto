/* A row's swipe: the row's content follows the finger, left or right, and beside it opens a band that says what letting go
 * does: first the action's icon, then its word, on a grey that takes on the action's colour as it widens. Past the
 * arming distance the band fills with the colour and the icon bounces; both go back if the finger does. One band for a
 * list, laid over it: the page feeds rowswipe_feed (gesture.h) and passes on what it says.
 *
 *   BEGIN   rowact_begin, at the row's place
 *   MOVE    rowact_follow(dx, armed)
 *   CANCEL  rowact_back
 *   COMMIT  rowact_leave for an action that takes the row away (then rowact_shrink while the rows below close up,
 *           and rowact_hide), rowact_back for one that keeps it (add to queue)
 * A band whose action depends on the swipe takes it with rowact_look, before BEGIN. */
#ifndef R1_UI_ROWACT_H
#define R1_UI_ROWACT_H

#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"
#include "src/ui/style.h"

#define ROWACT_COMMIT 104 /* rowswipe_reset's commit: the band is as wide as its word and icon need */

typedef struct {
	lv_obj_t *box, *fill, *cell, *icon, *text;
	role_t role; /* the action's colour */
	role_t on;   /* the icon and the word on it, once armed */
	int32_t w, h; /* a row's */
	int32_t x;    /* the content's x: 0 to -w, or to w on a swipe right */
	int32_t y;    /* the row's y in the parent */
	bool armed, leaving;
	void (*place)(int32_t x);  /* puts the row's content at x */
	void (*settled)(bool left); /* the row is back in its place, or off the left edge */
} rowact_t;

/* parent: what the rows are clipped to; the band draws over its earlier children. icon is an icons_r28 glyph. */
void rowact_create(rowact_t *, lv_obj_t *parent, int32_t w, int32_t h, const char *icon, const char *text, role_t role,
	void (*place)(int32_t x), void (*settled)(bool left));
/* Another action: its icon, word, colour, and what is written on the colour (ROLE_WHITE at first). */
void rowact_look(rowact_t *, const char *icon, const char *text, role_t role, role_t on);
void rowact_begin(rowact_t *, int32_t y);
void rowact_follow(rowact_t *, int32_t x, bool armed);
void rowact_back(rowact_t *);
void rowact_leave(rowact_t *);
/* Ends a slide under way where it was going (settled is called). */
void rowact_finish(rowact_t *);
/* After it left: the band alone, h px of the row's height at y. */
void rowact_shrink(rowact_t *, int32_t y, int32_t h);
void rowact_hide(rowact_t *);

#endif
