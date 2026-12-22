/* The date and time controls: rollers for the date and the time, and two cards of rows (kit_card_group): Set manually
 * and a Time zone row that opens the zone page (scr_zones.h), then the 24-hour clock and Show time switches. Setup and
 * the Date & time page in Settings use them, each on bg_grouped. One set exists at a time. */
#ifndef R1_UI_DATETIME_H
#define R1_UI_DATETIME_H

#include "lvgl.h"
#include "src/ui/nav.h"
#include "src/ui/ui.h"

/* A scrollable column of the controls, 480 wide, set to init; the caller sizes and places it, and may put its own
 * title at the top (a child of the column, moved to index 0). With
 * wheels_parent NULL the Date and Time wheels are in the column; else they are in a column of
 * their own on wheels_parent (the Set manually page, SCR_DATETIME_SET: datetime_wheels, the caller
 * places it), and the column has a Set manually row (the wheels' date and time) that opens that page. */
lv_obj_t *datetime_create(lv_obj_t *parent, const ui_clock_t *init, lv_obj_t *wheels_parent);
/* A row at the first card's end that opens page (the name at left, a caret at right): the column is kept for the
 * return, as from the zone page. Its value label (empty), NULL before datetime_create. Setup's Wi-Fi row. */
lv_obj_t *datetime_add_link(const char *name, screen_id_t page);
/* A row, for a caller that orders the first card's (lv_obj_move_to_index: its hairlines follow); NULL for Set manually
 * without it. The first card has Set manually, Time zone and what the caller added, the second the switches. */
typedef enum { DATETIME_ROW_MANUAL, DATETIME_ROW_ZONE, DATETIME_ROW_24H, DATETIME_ROW_SHOW } datetime_row_t;
lv_obj_t *datetime_row(datetime_row_t which);
/* The wheels' own column, NULL when they are in the controls' column or there is none. */
lv_obj_t *datetime_wheels(void);
/* The clock was set from the controls: until a wheel is pressed again, datetime_get reads the clock as it is,
 * and datetime_touched is false. */
void datetime_saved(void);
/* A wheel was pressed since datetime_create or datetime_saved. */
bool datetime_wheels_touched(void);
/* fn runs (on the next loop turn) after each change of the 24-hour clock or Show time switch or the zone;
 * NULL for none (Setup saves at its Done). Kept across datetime_create. */
void datetime_on_change(void (*fn)(void));
/* A switch row (text at left, the switch at right, a tap anywhere on the row toggles it and sends the
 * switch LV_EVENT_VALUE_CHANGED) at the top of the first card: the Date & time page's Set automatically.
 * NULL before datetime_create. */
lv_obj_t *datetime_add_switch_first(const char *text, bool on);
/* Since datetime_create, the person pressed a roller or the 24-hour clock or Show time row (not a row
 * datetime_add_switch_first added). */
bool datetime_touched(void);
/* The Time zone row's tap: marks the column as away and opens the zone page (SCR_ZONES). */
void datetime_open_zones(void);
/* The zone page's choice ("Australia/Sydney", "UTC"): the row and datetime_get follow. */
void datetime_set_zone(const char *zone);
/* The zone or Set manually page is open over the column, or was and the page that holds the column is shown again
 * with nothing else between: that page's show then keeps the column as it is (the person's edits). */
bool datetime_returning(void);
/* The hide of every page that holds the column or a page it opens: clears the away mark unless the
 * screen now showing is one of them (the zone pages, Set manually, Wi-Fi and its join page). */
void datetime_hidden(void);
/* The chosen values, the day clamped to the month's length; the date and time are the clock's now until a
 * wheel is pressed (datetime_saved). With a zone chosen, offset_min is its offset now; without, the offset it
 * began with. */
void datetime_get(ui_clock_t *out);

/* A row of hour and minute rollers (and AM/PM for a 12-hour clock) on parent, at minutes after midnight, for a
 * sheet; independent of the column above. datetime_time_get: the minutes after midnight the row now shows. */
lv_obj_t *datetime_time_row(lv_obj_t *parent, int minutes, bool h24);
int datetime_time_get(lv_obj_t *row, bool h24);

#endif
