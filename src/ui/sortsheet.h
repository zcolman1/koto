/* The sort button of a list page's top bar (spec 7.4): a funnel icon button that opens the page's
 * "Sort & filter" sheet, with a small accent dot at the glyph's corner while a filter is on. */
#ifndef R1_UI_SORTSHEET_H
#define R1_UI_SORTSHEET_H

#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"

#define SORTSHEET_DOT 10  /* the accent disc's diameter */
#define SORTSHEET_RING 2  /* the ring around it, in the page background */

/* A kit_icon_button with ICON_FUNNEL_SIMPLE at x in the header (y 0), cb on a click, and the dot:
 * ROLE_ACCENT inside a ROLE_BG ring, with no click of its own, its centre 4 px inside the glyph's
 * top-right corner, hidden. */
lv_obj_t *sortsheet_button(lv_obj_t *header, int32_t x, lv_event_cb_t cb, void *ud);
/* Shows or hides the dot of a button made by sortsheet_button. */
void sortsheet_set_dot(lv_obj_t *button, bool on);

#endif
