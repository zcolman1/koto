/* The Bluetooth glue (step 5c): btstack's events and the player's state go
 * into btpolicy, and bt carries out what it asks: output moves between the
 * DAC and Bluetooth (CMD_REOPEN), playback pauses on a drop, bt.last is tried
 * again. It routes the volume to the device while on Bluetooth, maps the
 * device's buttons onto the transports, sends the metadata, and serves the
 * UI's Bluetooth actions. Everything runs on the UI thread.
 *
 * Prefs: bt.on (0/1, default 0), bt.last (an address, default ""), bt.held
 * (bt.last's address, default "": the person disconnected bt.last, or it left by itself while the R1 was awake,
 * so it is not reconnected until a device connects again), bt.volume.<addr> (0-100: each device's own level, set as its audio comes up; a
 * device with none starts at 30, or its own level when lower; cleared when it is forgotten), restored at bt_start.
 * bt.volume, the one level of earlier versions, becomes bt.last's own.
 * Host checks: R1_BT_WINDOW_SCALE (a factor, 0.01 say) shortens the policy's
 * times (the grace, the reconnect window) by that factor.
 *
 * Start-up: after player_restore, before duties_start (so that a restored
 * bt.on keeps the start's bt_suspend away). Shutdown: bt_shutdown after
 * player_last_save and duties_shutdown, before player_shutdown. */
#ifndef R1_APP_BT_H
#define R1_APP_BT_H

#include <stdbool.h>
#include <stddef.h>

#include "src/core/loop.h"
#include "src/ui/ui.h"

/* btstack, the prefs, and Bluetooth on again if bt.on is 1. */
void bt_start(loop_t *loop);
/* Powers the stack off and joins its worker (it can take seconds): at exit
 * only, a re-exec included, so that the next run starts clean. */
void bt_shutdown(void);

/* Output is on Bluetooth (player_on_bt, the router's target): the volume
 * goes to the device. */
bool bt_on_device(void);
/* The device's level as the side keys set it (0-100, clamped): bt.volume,
 * the device, the status bar; popup as for the DAC's. */
void bt_set_volume(int step, bool popup);
int bt_volume(void);
/* The codec of the device the output follows ("SBC", "AAC"), "" none. */
const char *bt_codec(void);
/* The device's level now, bt.volume kept (the sleep timer's fade): while it
 * differs from bt.volume the device's own changes (its echo of the faded
 * level) are not adopted. */
void bt_apply_level(int step);
/* volume.max lowered to cap: bt.volume above it comes down to it and is
 * saved; the device's level too, unless a fade has it lower already. */
void bt_cap_volume(int cap);
/* After a wake from suspend (standby suspends with Bluetooth on once nothing
 * plays): the chip lost its state, so the stack comes up again, and bt.last is
 * tried at once (btpolicy's wake). */
void bt_woke(void);
/* The stack is on its way up, the radio perhaps half way: an AIC R1 must not suspend now. */
bool bt_starting(void);
/* The screen went off or came on (the duties): a scan the list asks for
 * stops with the screen and comes back with it. */
void bt_screen(bool on);
/* What Now Playing shows changed (player.c's show_now_playing): the device's
 * player hears of a new track or play state. */
void bt_now_playing(const ui_np_t *np);

/* The receiver (btdac's): on — output off Bluetooth, the policy's reconnects held, the stack powered if off
 * (bt.on and its pref untouched), then btstack_receiver(true); off — btstack_receiver(false), the stack off if
 * bt.on is 0, else 5c's reconnect rules as after a Bluetooth on. The receiver's events go to btdac_event. */
void bt_receiver(bool on);
bool bt_receiver_on(void);
/* The receiver up again with the codecs btdac.ldac says (btstack_receiver_ldac): off, then on, while the mode stays
 * wanted (nothing reconnects in between). A connected sender is let go. Nothing while the receiver is not wanted, or
 * the stack is still coming up (its POWERED sends the receiver with the pref as it is then). */
void bt_receiver_restart(void);

/* The UI's actions (ui_actions_t's bt_*). bt_set_on is refused while the receiver is on. */
void bt_set_on(bool on);
void bt_scan(bool on);
void bt_pair(const char *addr);
void bt_connect(const char *addr);
void bt_disconnect(const char *addr);
void bt_forget(const char *addr);
bool bt_rename(const char *addr, const char *name);
void bt_set_codec(const char *addr, const char *codec);
size_t bt_devices(ui_bt_device_t *out, size_t cap);
void bt_state(ui_bt_state_t *out);

#endif
