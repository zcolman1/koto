/* The recap's stories: a full-screen overlay (480 x 800, over the status bar, the mini player and Now Playing, under
 * the lock screen, the sheets and the toasts) with the cards of a finished month or year (recap_cards: a month's six,
 * the hours, the top artist, the top artists, the top album, the top songs and the summary; a year's ten, its own in
 * recapyear.c), and a See all list for the ranked ones. A tap on the
 * right half goes on, on the left half back; the X or a swipe down closes it. While it is open it owns the touch
 * (recapview_touch), so nothing under it moves. Everything it holds (rows, covers, the blur) is freed at the close. */
#ifndef R1_UI_RECAPVIEW_H
#define R1_UI_RECAPVIEW_H

#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"
#include "src/ui/recaplogic.h"

/* On the active screen, after the Control Panel and before the lock screen. */
void recapview_create(lv_obj_t *parent);
/* Opens the stories of period p (a month, or a year with month 0) at the first card, and writes recap.seen when p is
 * newer than it. */
void recapview_open(recap_period_t p);
/* Closes it at once and frees what it held. Nothing when closed. */
void recapview_close(void);
/* From the open to the end of the close. */
bool recapview_is_open(void);
/* Its first row (a pull down lowers it), or -1 while closed: nav cuts redraws there, so that nothing under it is
 * drawn below. */
int32_t recapview_opaque_top(void);
/* One pointer reading (nav.c routes it after the lock screen's). True while open: navigation, the Control Panel's
 * pull and the mini player's pull-up ignore it. An open sheet over it has the touch. */
bool recapview_touch(bool pressed, int32_t x, int32_t y, uint32_t now);
/* Cover thumbnails came in (ui.c's thumbs ready callback). */
void recapview_art_ready(void);
/* The overlay's root, for the host's label dump; NULL before create. */
lv_obj_t *recapview_root(void);

#endif
