/* The Bluetooth DAC mode (step 5e, spec §3-§6): the R1 as a pair of wired headphones for a phone or
 * a computer. A start releases the engine's PCM (CMD_RELEASE), starts the pump's thread and asks bt.c
 * for the receiver (bt_receiver); the mode is on once the receiver is up. One thread from start to
 * stop runs 5d's dacpump from the sender's sink PCM (btsink) into the DAC; it reports to the UI
 * thread through an eventfd on the loop: ui_btdac_changed and the standby hold (duties_set_dac).
 *
 * The sender: its sink PCM appearing (BT_EV_SINK_UP) is the pump's source; its going keeps it for
 * BTDAC_REOPEN_MS (a codec change builds the transport again), then the page is back to Waiting, at
 * once if its device disconnects meanwhile. A sink PCM that will not open in 3 s is refused ("Format
 * not supported") and tried again every 10 s after.
 * Volume: the same explicit choice as USB DAC. Independent (default) keeps btdac.volume on
 * the DAC; One volume keeps btdac.volume_limit on the DAC and the keys step the sender's
 * AVRCP volume. BlueALSA applies the sender's volume in software in both modes. Leaving
 * restores the player's level and status-bar/control-panel behavior.
 *
 * Prefs: btdac.volume_mode (independent | host, default independent),
 * btdac.volume_limit and btdac.volume (0-100, default 25), btdac.ldac ("1": the receiver offers LDAC too).
 * Everything here runs on the UI thread. */
#ifndef R1_APP_BTDAC_H
#define R1_APP_BTDAC_H

#include <stdbool.h>

#include "src/app/dacpump.h"
#include "src/core/loop.h"
#include "src/device/btstack.h"
#include "src/ui/ui.h"

#define BTDAC_REOPEN_MS 5000 /* a sender's sink PCM may come back this long after it went */

/* CMD_RELEASE, the pump's thread, bt_receiver(true). False when the mode is on (or starting)
 * already, the USB DAC is on, or the thread cannot start ("Couldn't start Bluetooth DAC"). */
bool btdac_start(loop_t *loop);
/* bt_receiver(false), the thread joined, the player's level back on the DAC. Nothing when off. */
void btdac_stop(void);
bool btdac_on(void); /* on, or starting */
void btdac_state(ui_btdac_state_t *out);
/* bt.c's, while the receiver is wanted: BT_EV_RECEIVER (!ok ends the mode with the error),
 * BT_EV_SINK_UP, _DOWN, _VOLUME, _PLAYER and BT_EV_DEVICES. */
void btdac_event(const bt_event_t *ev);
/* The side keys and panel: Independent steps the saved hardware level; One volume steps the
 * sender's AVRCP volume and does nothing without a sink PCM. popup as for local playback. */
void btdac_volume_key(int delta, bool popup);
/* PLAYPAUSE toggles the requested state immediately and sends Play/Pause; a matching fresh
 * Status confirms it, or after 3 s the last reported state wins. NEXT/PREV pass through.
 * Nothing without a sender player. */
void btdac_control(bt_player_cmd_t c);
void btdac_set_volume_mode(ui_dac_volume_mode_t mode);
void btdac_set_limit(int level);
/* The page's LDAC switch: btdac.ldac saved; while the mode is on, the receiver restarts with it (bt_receiver_restart:
 * a connected sender is let go and connects again). */
void btdac_set_ldac(bool on);
/* The Independent page's slider, 0-100. Nothing in One volume. */
void btdac_set_level(int level);
/* The DAC's level while on. */
int btdac_level(void);
/* The pump's phase (verify's `btdac`). */
dacpump_phase_t btdac_phase(void);

#endif
