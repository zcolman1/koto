/* The Control Panel's widgets (cpanel.widgets): full-width rows CP_WIDGET_ROW_H tall, each under a hairline with
 * its caption, no card. The panel places them (cpanel.c) and forwards what changes; each row reads its data again
 * when the panel shows and on the events below while it shows. */
#ifndef R1_UI_CPWIDGETS_H
#define R1_UI_CPWIDGETS_H

#include <stdbool.h>
#include <stdint.h>

#include "src/ui/cptiles.h"
#include "src/ui/kit.h"
#include "src/ui/ui.h"

/* The rows' objects are about to be deleted (their parent cleaned): forget them. */
void cpwidgets_clear(void);
/* Builds id's row in parent: a cell at (x, y), CP_WIDGET_FULL_W x h (CP_WIDGET_ROW_H at least), its content centred. */
void cpwidgets_build(lv_obj_t *parent, cpw_id_t id, int32_t x, int32_t y, int32_t h);
/* The panel shows (every row read again) or hides. */
void cpwidgets_visible(bool on);

void cpwidgets_now_playing(const ui_np_t *np);
void cpwidgets_battery(int pct, bool charging); /* pct -1: not known */
void cpwidgets_bt_changed(void);
void cpwidgets_queue_changed(void);
void cpwidgets_art_ready(void);   /* a thumb came in: covers still blank try again */
void cpwidgets_restyle(void);     /* the night tint changed: the covers again */
void cpwidgets_sleep_changed(void);
void cpwidgets_changed(void);      /* a DAC mode came or went (cpanel_changed): where the sound goes */

#endif
