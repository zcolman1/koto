#ifndef R1_UI_SCR_LOADING_H
#define R1_UI_SCR_LOADING_H

#include <stdbool.h>

#include "src/library/library.h"

/* Post-setup library loading screen (SCR_LOADING). Shows the live file
 * count and recent album, then the percentage of albums checked for artwork.
 * Shown after Setup finishes (arg 0): starts the initial library
 * scan, tracks LIB_SCAN_STARTED / LIB_SCAN_PROGRESS / LIB_COVERS_PROGRESS /
 * LIB_SCAN_DONE, and transitions cleanly into Home once ready. */
void loading_create(void);
/* True while the loading screen is active (hides status bar, Control Panel,
 * mini player, and floating scan pill). */
bool loading_running(void);
/* Forwarded from ui_library_event. */
void loading_library_event(const lib_event_t *ev);
/* Display power changed: pauses animation while dark. */
void loading_screen(bool on);

#endif
