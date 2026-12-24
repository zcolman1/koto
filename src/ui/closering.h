/* The ring that goes round while koto closes for a power off or a restart: drawn straight into the panel's pages by
 * display_run_alone's thread, and then its process, with no LVGL, which the UI thread no longer runs then. It takes over from the power
 * page's full ring (the same circle and line), on black. */
#ifndef R1_UI_CLOSERING_H
#define R1_UI_CLOSERING_H

#include <stdbool.h>
#include <stdint.h>

#define CLOSERING_TURN_MS 1100
#define CLOSERING_OPEN_MS 500 /* the full ring's tail fades to the comet's meanwhile */
#define CLOSERING_TRACK 51    /* the ring's faint rest, of 255: an arc's LV_OPA_20 */

/* The ring centred at cx, cy (the middle between pixels cx - 1 and cx), outer radius r, its line w px, in rgb
 * (0xRRGGBB, night mode's tint applied here). Call on the UI thread, before closering_draw. false: no memory. */
bool closering_init(int32_t cx, int32_t cy, int32_t r, int32_t w, uint32_t rgb);
void closering_draw(uint16_t *px, int32_t stride_px, uint32_t ms); /* display_run_alone's draw */
/* How bright (CLOSERING_TRACK to 255) the ring is `behind` 1024ths of a turn behind its head, at ms. */
int closering_level(int behind, uint32_t ms);

#endif
