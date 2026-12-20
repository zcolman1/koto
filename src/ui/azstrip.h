/* The A-Z jump strip: a full-height column at the right edge of its parent, beside
 * the content, labelled "# A D G J M P S V Z". Pressing or dragging on it calls jump
 * each time the letter changes ('#', then a-z: all 27, not only the labelled ones),
 * and shows the letter in a bubble. */
#ifndef R1_UI_AZSTRIP_H
#define R1_UI_AZSTRIP_H

#include <stdint.h>
#include <stdbool.h>

#include "lvgl.h"

/* The strip's (and the fast-scroll bar's) touch column is AZSTRIP_W; the rows give up only AZSTRIP_ROWS_W of it, its
 * right part reaching over their right margin. The strip and a Column bar take the same from the rows. */
enum { AZSTRIP_W = 40, AZSTRIP_ROWS_W = 24 };

/* Shows the strip when the page's sort is one it can jump (eligible), hides it otherwise; there is no setting to
 * turn it off. Returns the content's right inset (AZSTRIP_ROWS_W or 0). The caller rebinds/resizes its rows and
 * keeps this strip in nav_screen_t.azstrip. */
int32_t azstrip_apply(lv_obj_t *strip, bool eligible);
/* Saved albums.azstrip_autohide preference for the Albums cover grid's
 * overlay: only "1" enables; absent/unknown values leave it always shown. */
bool azstrip_autohide(void);
bool azstrip_set_autohide(bool autohide);
/* Over content that keeps its full width (the Albums cover grid, whose 220 px
 * covers would otherwise be scaled, or Cover Flow): the column's background goes and
 * the letters sit on a translucent pill (or bare, without pill), still AZSTRIP_W
 * of touch. With autohide
 * it shows when set or revealed, then fades out 1.5 s after the last reveal
 * or touch; faded, it is hidden, so taps reach the content beneath. Off by
 * default. */
void azstrip_set_overlay(lv_obj_t *strip, bool overlay, bool pill, bool autohide);
/* For an autohiding overlay: shows it (fading in) and restarts its idle wait.
 * The caller calls it as its content scrolls. Does nothing otherwise. */
void azstrip_reveal(lv_obj_t *strip);
/* For an autohiding overlay that is showing: hidden now, with no fade (Now Playing has covered it). While
 * Now Playing is open azstrip_reveal does nothing, so the next scroll after it closes shows the strip. */
void azstrip_hide_now(lv_obj_t *strip);

/* The letter under y, for a strip h tall: the 27 letters ('#', then 'a'..'z') are spread
 * between the 10 labels, each label's centre being its own letter; above the first
 * label it is '#', below the last 'z'; y is clamped. */
char azstrip_letter_at(int32_t y, int32_t h);
/* The strip is a sibling over the list, not inside it. The caller may move or
 * resize it (lv_obj_set_y / lv_obj_set_height); the bands follow its height. */
lv_obj_t *azstrip_create(lv_obj_t *parent, void (*jump)(void *ud, char letter), void *ud);

#endif
