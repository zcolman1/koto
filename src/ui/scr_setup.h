#ifndef R1_UI_SCR_SETUP_H
#define R1_UI_SCR_SETUP_H

#include <stdbool.h>

/* Builds and registers first-run Setup (a 4-step wizard: Appearance & accent,
 * Now Playing gesture, Music & Audiobooks folders, and Date & time). Finishing
 * saves the clock, marks setup.done, and transitions to the library loading
 * screen (SCR_LOADING). */
void setup_create(void);
/* Setup has been shown and not yet handed off to the loading screen: the mini
 * player stays hidden (dac_bar_sync). */
bool setup_running(void);
/* ui_wifi_changed: the Date & time step's Wi-Fi row reads the state again. */
void setup_wifi_changed(void);
/* Display power changed: pauses the animated Now Playing preview while dark. */
void setup_screen(bool on);

#endif
