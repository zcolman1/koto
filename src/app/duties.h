/* The device duties, the device counterpart of player.c: the keys, the
 * uevents (battery, charger, headphones) and one timerfd feed standby.c,
 * clicks.c and keybind.c (what each button does), and duties carries out what they ask: screen off and on, the
 * suspend sequence, pause and resume for the headphones, the power page, the
 * battery's toast and power off. Everything runs on the UI thread.
 *
 * Start-up: after ui_create, player_restore and ui_start_setup. Shutdown:
 * after the main loop and player_last_save, duties_shutdown before
 * player_shutdown; then, once everything is closed, system_power when
 * duties_exit_action asks for it. */
#ifndef R1_APP_DUTIES_H
#define R1_APP_DUTIES_H

#include <stdbool.h>

#include "src/core/loop.h"
#include "src/device/keys.h"
#include "src/library/library.h"

/* Opens the keys, the uevent socket and the timerfd on loop, reads the prefs
 * (display.timeout, power.standby, power.standby_after, audio.pause_on_unplug,
 * audio.resume_on_replug), then the battery, the jack, the volume and the time.
 * Target: stock's /usr/bin/bt_suspend once, in the background, unless
 * Bluetooth is on (duties_set_bt before this; a live radio wakes a suspend at
 * once). False when the timerfd cannot be made (nothing then times out). */
bool duties_start(loop_t *loop);
/* Every library event (main's on_library_fd): a scan is busy from
 * LIB_SCAN_STARTED to LIB_SCAN_DONE or LIB_SCAN_FAILED. */
void duties_library_event(const lib_event_t *ev);
/* A power pref was saved (Settings: display.timeout, power.standby, power.standby_after,
 * power.keys_screen_off): re-reads them into standby and the side-key flag; the screen-off
 * countdown restarts from now. */
void duties_power_changed(void);
/* What a button does was saved (keybind.h's prefs): read again; a press under way does nothing more. */
void duties_buttons_changed(void);
/* power.indicator_lights or Night mode changed: write the indicator lights again now. */
void duties_indicator_lights_changed(void);
/* power.charge_limit was saved: apply it now. */
void duties_charge_limit_changed(void);
/* A pressed touch reading (touch_set_activity): activity for the screen timeout. */
void duties_touch(void);
/* The initial library load pauses the idle screen timeout. Power taps still work. */
void duties_setup_loading(bool loading);
/* A key, as keys_open reports it (the host check's `key` command too). */
void duties_key(const key_event_t *k);
/* The host check's synthesised readings: a battery reading (the bar, then the
 * policy, with the charger as last read), the jack (1 plugged), the cable
 * (1 a charger online). */
void duties_battery(int pct, bool charging);
void duties_jack(int plugged);
/* True when wired headphones are plugged in (the last jack reading was 1). */
bool duties_jack_plugged(void);
/* The battery as duties last read it: *pct (-1: not read yet or unknown) and whether external
 * power is on. Either pointer may be NULL. */
void duties_battery_now(int *pct, bool *external);
void duties_cable(int online);
/* bt.on (bt.c): from before duties_start too, so that the start leaves the radio up. Not busy: with
 * nothing playing, standby suspends with Bluetooth on (the radio off first, the stack up again and
 * bt.last tried at the wake), as stock does. */
void duties_set_bt(bool on);
/* The USB DAC mode (usbdac.c). busy: on and streaming, or its PCM in the 30 s before it closes:
 * standby counts as busy (no suspend; the screen still goes off). held: the mode holds charging
 * off, so the power light shows the battery (blue) though the cable powers the R1. */
void duties_set_dac(bool busy);
void duties_set_dac_charging(bool held);
/* The LocalSend helper runs (lsend.c): standby counts as busy (no suspend; the screen still goes off). */
void duties_set_lsend(bool busy);
/* The podcasts' work runs or waits (podcasts.c: a download, a check, a search): standby counts as busy, so no
 * suspend takes Wi-Fi down under it. */
void duties_set_podcasts(bool busy);
/* Ambient plays (ambient.c's ambient_playing): standby counts as busy, so the R1 does not suspend under it, and with the screen off the battery is read as while music plays. */
void duties_ambient(bool on);
/* Something came for the person to see (a LocalSend offer): the screen on if it is off, and activity for the
 * screen timeout. */
void duties_wake(void);
/* The clock was set (Setup, Date & time): the minute tick realigns to the new minute. */
void duties_clock_changed(void);
/* Opens the power page as the power key does (an open one closes first), the standby busy flag
 * set while it is up. */
void duties_power_sheet(void);
/* Ends the run as the power page does: action 1 power off, 2 reboot, 3 re-execute (system.c,
 * step 5b). The main loop ends, main saves and closes, then main carries it out. why is logged.
 * The first action asked for is the one carried out. */
void duties_quit(int action, const char *why);
/* After the main loop: 0 none, 1 power off, 2 reboot, 3 re-execute (system_finish). */
int duties_exit_action(void);
/* Before player_shutdown: writes the clock to the RTC, removes and closes its
 * fds and deletes its LVGL timers. */
void duties_shutdown(void);

#endif
