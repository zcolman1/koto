#ifndef R1_UI_SCR_DATETIME_H
#define R1_UI_SCR_DATETIME_H

#include <stdbool.h>

#include "lvgl.h"

/* Builds and registers the Date & time page (SCR_DATETIME), opened from
 * Settings: Set automatically (clock.auto, saved when toggled), then the
 * controls from datetime.h, set from the clock at every show and saved as they
 * change; and the Set manually page (SCR_DATETIME_SET) that holds their wheels. */
void datetime_page_create(void);
/* Set manually's root: datetime_create's wheels_parent for another page's controls (Setup). */
lv_obj_t *datetime_set_page_root(void);
/* Places the wheels datetime_create put on that root under its bar. The clock is set from the controls when Set
 * manually is left after a wheel moved. */
void datetime_set_page_adopt(void);
/* The controls to the clock, now; false when it was refused (set_clock toasted why). */
bool datetime_page_save(void);
/* ui_clock_changed: the page, if it is the one showing and none of its
 * controls was pressed since it was shown, reads the clock again. */
void datetime_page_clock_changed(void);

#endif
