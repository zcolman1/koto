#ifndef R1_UI_SCR_DAC_USB_H
#define R1_UI_SCR_DAC_USB_H

#include <stdbool.h>
#include <stdint.h>

/* Builds and registers the USB DAC page (SCR_DAC_USB, step 5d), opened from the DAC mode list's
 * USB DAC row, Home's row through the list, and the cable (ui_go("dac")). Opening it starts the mode
 * (unless it is up already) and hides the mini player; a grouped page that does not scroll (both
 * layouts fit), with a ring around the USB glyph that is the accent colour, with a soft glow, while
 * a host is connected.
 *   Starting: the running layout at once. After a failed start: the ring, "USB DAC" and a line on
 *   what it does (not in One volume, whose card is taller), the card, the red error line and "Try
 *   again" (a new start) pinned at the bottom.
 *   Running: the ring, the state ("Not connected", "Connected", "Playing"), the rate in a badge on
 *   the ring while streaming (a refused stream says so there in red), "Plays through the headphone
 *   jack" while Bluetooth is connected, the volume (Independent only: a slider for dac.volume and its
 *   number; One volume has none, the host holds it), and the card. There is no Stop: the back
 *   button and the back swipe end the mode; leaving forward to another page (the Control Panel's
 *   Settings button) keeps it running, and coming back does not start it again. The page reads
 *   dac_state at every show and dac_usb_changed. */
void dac_usb_create(void);
/* ui_dac_changed (through dac_changed): the page showing reads the state again. */
void dac_usb_changed(void);
/* ui_status_volume: the level the slider shows while the mode is on (the side keys move it). */
void dac_usb_volume(int step);
/* Starts the mode (the page, the Control Panel's tile). With the card the computer's (Mass storage) it asks first:
 * the start takes the card back. cancelled (NULL: none) runs when the person says no. */
void dac_usb_start(void (*cancelled)(void));
/* The page's own sliders hold a press: a touch that begins on one is not a back swipe. */
bool dac_usb_owns_touch(int32_t x, int32_t y);

#endif
