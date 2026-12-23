/* The Play button of a page a queue can come from (an album, an artist, a playlist, a service's list): Pause while that
 * page's queue plays and Resume while it is paused, so a tap never starts again what is playing. */
#ifndef R1_UI_PLAYBTN_H
#define R1_UI_PLAYBTN_H

#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"
#include "src/ui/nav.h"

typedef enum { PLAYBTN_PLAY, PLAYBTN_PAUSE, PLAYBTN_RESUME } playbtn_t;

/* What the page's button does now. The page is as origin_is has it. */
playbtn_t playbtn_state(screen_id_t page, intptr_t arg, const char *key);
/* The icon, and the text of a button that has one (a kit_button, or a circle with an icon alone). Cheap when nothing
 * changed. */
void playbtn_set(lv_obj_t *button, playbtn_t st);
/* The button's tap: the page's own queue is paused or resumed. False: it is not loaded, and the page plays it. */
bool playbtn_toggle(screen_id_t page, intptr_t arg, const char *key);

#endif
