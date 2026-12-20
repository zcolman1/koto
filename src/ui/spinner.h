/* A ring going round: something is on its way. One animation turns them all, only while one shows and the panel is on. */
#ifndef R1_UI_SPINNER_H
#define R1_UI_SPINNER_H

#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"
#include "src/ui/style.h"

#define SPINNER_PAGE 64           /* in the middle of a page whose content is being fetched */
#define SPINNER_PAGE_AFTER_MS 400 /* (so a page that comes at once never flashes one) */

/* size px across, its line w px, in the role's colour; hidden. The caller places it; it lives as long as the UI. */
lv_obj_t *spinner_create(lv_obj_t *parent, int32_t size, int32_t w, role_t role);
/* Shows it once it has been asked for for after_ms, or hides it. A page that leaves hides its own. */
void spinner_set(lv_obj_t *spinner, bool on, uint32_t after_ms);
/* A page's: SPINNER_PAGE, in the accent, halfway between y top of a page's body (under the top bar) and where the
 * page's content ends. */
lv_obj_t *spinner_create_page(lv_obj_t *body);
void spinner_set_page(lv_obj_t *spinner, bool on, int32_t top);
/* The panel went on or off: nothing goes round in the dark. */
void spinner_screen(bool on);

#endif
