#ifndef R1_UI_SCR_SETUP_H
#define R1_UI_SCR_SETUP_H

#include <stdbool.h>

/* Builds and registers first-run Setup: a welcome, then a page for each choice: Appearance, Wi-Fi, Date & time, the
 * library's folders and how Now Playing opens. The clock is saved as it is changed; the last page's button marks
 * setup.done and goes to the library loading screen (SCR_LOADING). */
void setup_create(void);
/* Setup has been shown and not yet handed off to the loading screen: the mini
 * player stays hidden (dac_bar_sync). */
bool setup_running(void);
/* Setup uses network time instead of manual input once automatic sync succeeds. */
bool setup_clock_synced(void);
/* ui_wifi_changed: the Wi-Fi step reads the state again, and a network joined from it leads back to it. */
void setup_wifi_changed(void);
/* Display power changed: the step's animation or clock stops while dark. */
void setup_screen(bool on);

#endif
