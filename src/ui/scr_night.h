#ifndef R1_UI_SCR_NIGHT_H
#define R1_UI_SCR_NIGHT_H

/* Builds and registers the Night mode page (SCR_NIGHT), opened from Settings › Display and the Control Panel
 * tile's long press: the Night mode switch, Warmth (a slider sheet, 1 to 100), the Schedule switch, and while
 * the schedule is on, From and To (one sheet each, with hour and minute rollers). Without a set clock Schedule
 * is dim, says "Set the clock first" and does not switch. */
void night_page_create(void);
/* Night mode changed (ui_night_changed): the page, if it is the one shown, reads night_get again. */
void night_page_changed(void);

#endif
