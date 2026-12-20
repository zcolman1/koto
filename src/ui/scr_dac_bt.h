#ifndef R1_UI_SCR_DAC_BT_H
#define R1_UI_SCR_DAC_BT_H

#include <stdbool.h>
#include <stdint.h>

/* Builds and registers the Bluetooth DAC page (SCR_DAC_BT, step 5e), opened from the DAC mode list's
 * Bluetooth DAC row. Built as the USB DAC page (scr_dac_usb.h): opening it starts the mode (unless it
 * is up already) and hides the mini player; a grouped page that does not scroll, with a ring around the
 * Bluetooth glyph that is the accent colour, with a soft glow, while a sender is connected.
 *   Starting: as Waiting, so nothing flashes. After a failed start: the ring, "Bluetooth DAC" and a line
 *   on what it does, the card's Volume choice and LDAC (no Volume limit), the red error line and "Try again" (a new start) pinned at
 *   the bottom.
 *   Waiting: "Not connected" and "Visible as HiBy R1".
 *   Connected: the sender's name, its codec and rate in the badge on the ring (a refused stream says so
 *   there in red), "Title — Artist" (or "Paused" while its player is paused). The Volume
 *   settings match USB DAC: Independent (default) shows the local slider and level; One volume
 *   hides them and shows Volume limit. Under them the LDAC switch (btdac_set_ldac): flipped while the mode
 *   runs, the receiver restarts with the new codecs and a connected sender is let go. There is no Stop: the back button and the
 *   back swipe end the mode; leaving forward to another page keeps it running. The page reads
 *   btdac_state at every show and dac_bt_changed. */
void dac_bt_create(void);
/* ui_btdac_changed (through dac_changed): the page showing reads the state again. */
void dac_bt_changed(void);
/* The page's own sliders hold a press: a touch that begins on one is not a back swipe. */
bool dac_bt_owns_touch(int32_t x, int32_t y);

#endif
