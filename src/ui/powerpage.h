/* The power page: the power key's 1 s hold and the Control Panel's power button. A dark layer over everything, the
 * status bar and the lock included: a slide to power off, a Restart button and Cancel. */
#ifndef R1_UI_POWERPAGE_H
#define R1_UI_POWERPAGE_H

#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"

void powerpage_create(void); /* on the top layer, after the sheets; hidden */
/* Shows it; on_choice hears 0 (power off), 1 (restart) or -1 (closed: Cancel, or powerpage_close). An open page is
 * closed first, so its own on_choice hears -1 now. */
void powerpage_open(void (*on_choice)(int choice));
void powerpage_close(void); /* its on_choice hears -1; nothing when it is not open */
bool powerpage_is_open(void);
lv_obj_t *powerpage_root(void); /* for the host check's dump */
bool powerpage_touch(bool pressed, int32_t x, int32_t y, uint32_t now); /* nav.c routes touches here first */

#endif
