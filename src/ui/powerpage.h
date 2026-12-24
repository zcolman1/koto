/* The power page: the power key's 1 s hold and the Control Panel's power button. Black over everything, the status bar
 * and the lock included: Power off and Restart, two round buttons that are held until their ring has closed, and
 * Cancel. What was held stays, in the middle, "Powering off" or "Restarting" under it, while koto closes. */
#ifndef R1_UI_POWERPAGE_H
#define R1_UI_POWERPAGE_H

#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"

#define POWERPAGE_HOLD_MS 800

void powerpage_create(void); /* on the top layer, after the sheets; hidden */
/* Shows it; on_choice hears 0 (power off) or 1 (restart) as a hold is over, once, or -1 (closed before: Cancel, or
 * powerpage_close). An open page is closed first, so its own on_choice hears -1 now. */
void powerpage_open(void (*on_choice)(int choice));
void powerpage_close(void); /* its on_choice hears -1, unless it has heard a choice; nothing when it is not open */
bool powerpage_is_open(void);
/* The end of it, on the panel as this returns: "Powering off" or "Restarting" (whatever showed before; the button held slides to the middle first), its ring going
 * round on a thread of its own from here (display_run_alone). No LVGL after this. */
void powerpage_closing(bool restart);
lv_obj_t *powerpage_root(void); /* for the host check's dump */
bool powerpage_touch(bool pressed, int32_t x, int32_t y, uint32_t now); /* nav.c routes touches here first */

#endif
