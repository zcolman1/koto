/* The USB DAC mode (step 5d, spec §3-§6): the R1 as a sound card for a computer or a phone.
 * One thread while the mode is on: it enters (the USB-C role to Sink, charging held off unless
 * dac.charge, the audio gadget, the node, the pump's PCM), runs the pump's steps, and leaves
 * in reverse. It reports to the UI thread through an eventfd on the loop: ui_dac_changed, the
 * standby hold (duties_set_dac) and the power light (duties_set_dac_charging).
 *
 * Volume: in Independent (dac.volume_mode independent) the keys and the panel set dac.volume
 * on the DAC; in One volume (host) the DAC sits at dac.volume_limit and each step is a Volume
 * Up or Down to the host through the HID media keys. The gadget carries the media keys in both
 * modes: play/pause, next and previous always go to the host. Leaving the mode puts the
 * player's level back on the DAC.
 *
 * Prefs: dac.volume (0-100, default 25), dac.volume_mode (independent | host),
 * dac.volume_limit (0-100, default 25), dac.charge (0/1, default 0).
 * Everything here runs on the UI thread unless noted. */
#ifndef R1_APP_USBDAC_H
#define R1_APP_USBDAC_H

#include <stdbool.h>
#include <stdint.h>

#include "src/app/dacpump.h"
#include "src/core/loop.h"
#include "src/device/hidkeys.h"
#include "src/ui/ui.h"

/* At start-up, before system_card_start (a crash or kill in the mode, Review Focus 1): adbd is
 * continued (a kill mid-teardown leaves it stopped); anything of the audio gadget's
 * (usbg_dac_leftovers), or the role left at Sink, goes back (usbg_dac_down, role NormalDRP). A
 * charge bit found clear is set earlier, at the very start of main. */
void usbdac_boot_cleanup(void);
/* Releases the engine's PCM (CMD_RELEASE) and starts the thread. False when the mode is on (or
 * starting) already, or the thread cannot start ("Couldn't start USB DAC"). */
bool usbdac_start(loop_t *loop);
/* Tears the mode down and returns when that is done; the player's level is back on the DAC.
 * Nothing when it is off. */
void usbdac_stop(void);
bool usbdac_on(void);  /* on, or starting */
/* While the mode starts, and for ms after its thread last ended (a stop, or a failed start that
 * put the gadget back): a gadget disconnect now may be the mode's own unbind (ruling R9). */
bool usbdac_rebinding(uint32_t ms);
void usbdac_state(ui_dac_state_t *out);
/* The side keys and the panel while on: Independent, dac.volume by delta (the pop-up as for
 * local playback, saved 2 s after the last change); One volume, one press to the host. */
void usbdac_volume_key(int delta, bool popup);
/* The play, next and previous keys while on (either volume mode): one press to the host. */
void usbdac_media_key(hidkeys_key_t key);
void usbdac_set_charge(bool on);
/* Saves dac.volume_mode; while on, the DAC goes to the new mode's level at once (the media keys
 * are in the gadget either way: no restart). */
void usbdac_set_volume_mode(ui_dac_volume_mode_t m);
void usbdac_set_limit(int level);
/* The DAC's level while on (dac.volume, or dac.volume_limit in One volume). */
int usbdac_level(void);
/* The pump's phase (verify's `dac`). */
dacpump_phase_t usbdac_phase(void);
/* A USB uevent (system.c's, managed or not; also after lost messages): the UDC's state is read
 * again for dac_state's host. */
void usbdac_usb_event(void);

#endif
