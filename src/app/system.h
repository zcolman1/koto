/* The system side: Settings (the USB mode, the ADB flag, the update file on the
 * card, the one-shot "Restart into stock player"), and the card and the USB
 * cable (step 5b). player.c fills the ui_actions_t members from these.
 *
 * The card is decided and mounted at start-up only (system_card_start, before
 * library_open). Every later change (removed, inserted, Retry, mass storage and
 * its end) stores the step it needs and ends the run with duties_quit(3, why);
 * main closes everything and calls system_finish, which does that step and
 * re-executes koto in place. One change does not: the card pulled out on the
 * "Card can't be read" page shows No card at once. Everything runs on the UI thread. */
#ifndef R1_APP_SYSTEM_H
#define R1_APP_SYSTEM_H

#include <stdbool.h>

#include "src/core/loop.h"
#include "src/device/uevent.h"
#include "src/ui/ui.h"

/* The prefs, the ADB flag (usbg_adb_enabled; off by default), the
 * library root's entries for r1.upt (any case) while the card is online, and the version and
 * build date compiled in. */
void system_get(ui_system_t *out);
/* Saves usb.on_connect (ask, storage, charge or dac). */
void system_set_usb_mode(ui_usb_mode_t m);
/* Saves display.timeout (seconds; 0 never) and applies it now (duties_power_changed). */
void system_set_screen_timeout(int seconds);
/* Saves power.standby and power.standby_after (seconds) and applies them now. */
void system_set_standby(bool on, int after_s);
/* Saves power.keys_screen_off and applies it now. */
void system_set_keys_screen_off(bool on);
/* Saves what a button does (a keybind.h slot, a kb_action_t) and applies it now. */
void system_set_button(int slot, int action, const char *what, const char *name);
/* Saves audio.pause_on_unplug and applies it now. */
void system_set_pause_on_unplug(bool on);
/* Saves audio.resume_on_replug and applies it now. */
void system_set_resume_on_replug(bool on);
/* Applies display.panel_cal (the panel's colour calibration, on unless "0") and display.panel_rgb at start. */
void system_init_panel_cal(void);
/* Previews the strengths; save: also saves display.panel_rgb and writes them to the panel (a short blink). */
void system_set_panel_rgb(const int rgb[3], bool save);
/* Saves display.panel_cal and applies it now (display_set_panel_cal). */
void system_set_panel_cal(bool on);
/* power.indicator_lights: 0 Off, 2 Dim, 1 or anything else Normal (the default). */
ui_lights_t system_lights(void);
/* Saves power.indicator_lights and applies it now. */
void system_set_indicator_lights(ui_lights_t lights);
/* power.charge_limit: the % at which a plugged-in R1 stops charging, 0 off (the default). */
int system_charge_limit(void);
/* power.charge_limit_last: the limit there was when it was last switched off, for switching it on again; 80 by default. */
int system_charge_limit_last(void);
/* Saves power.charge_limit (0 off, which keeps the limit there was in power.charge_limit_last) and applies it now. */
void system_set_charge_limit(int pct);
/* The backlight level (5-100) now. */
int system_get_brightness(void);
/* Sets it (display_set_brightness); with save, also display.brightness (prefs_set fsyncs, so the
 * panel saves once, at the end of a drag) and prints "brightness: <n> saved". */
void system_set_brightness(int level, bool save);
/* The ADB switch: usbg_adb(on). False when it could not be done: the toast "ADB: <error>" has
 * been shown and the switch stays as it was. While the card is exported (adb_demo holds it)
 * nothing is done: the toast is "ADB: eject the R1 first". */
bool system_set_adb(bool on);
/* After the confirm sheet: below 30 % without external power the toast "Charge to 30 % first";
 * else r1.upt is checked on a thread (uptcheck.c: its layout, every md5 it carries, its player), the toast
 * "Checking r1.upt… N %" meanwhile; refused: a sheet "Can't update" says why and nothing else happens. Checked:
 * the run ends (duties_quit 3, "update") and system_finish syncs, unmounts the card,
 * runs R1_BOOTMODE (/usr/bin/bootmode.sh) Recovery and reboots. If bootmode.sh fails, the
 * reason goes to <state>/update-error, the run re-executes, and the next start toasts it once. */
void system_update_from_sd(void);
/* The same for koto's own update (update.c), the image at path, which must have the signed sha256: its battery, its check and what follows, with the toast
 * and the sheet in the update's words. Checked, place puts it where recovery looks (the card's r1.upt); false: it could
 * not, a toast says so and nothing is installed. The image refused: refused, before the sheet. Nothing while another
 * check runs. */
void system_install(const char *path, const char *sha256, bool (*place)(void), void (*refused)(void));
/* About's version ("0.9.0-34-gabc1234"); R1_FAKE_VERSION on the host. */
const char *system_version(void);
/* Writes <state>/boot-stock, then asks the shutdown for a reboot (duties_quit 2, "stock player"). */
void system_boot_stock(void);
/* Where boot-stock goes; main calls it after prefs_load. dir is copied. */
void system_set_state_dir(const char *dir);
const char *system_state_dir(void); /* what system_set_state_dir was given ("" before) */

/* Before library_open: decides the card (sysrules_start), mounting or unexporting as
 * asked, waiting up to 2 s for the node; not after a removal's re-execute (R1_CARD_GONE=1,
 * cleared here), where a missing node means no card at once. Returns whether the library
 * root may be opened.
 * Card management is on for the target's default root and, on the host, when R1_MOUNTS
 * is set (decision 6); off, it returns true at once and the USB cable is left alone. */
bool system_card_start(const char *mount_point);
/* The card is online but the library would not open (err: why): the card page shows
 * "Card can't be read" with err, and Retry. */
void system_card_failed(const char *err);
/* After duties_start: the card page if there is no library, the USB state now (decision
 * 4's window with ADB off and a cable in), the eject check while exported. */
void system_start(loop_t *loop);
/* duties' on_uevent forwards every message; NULL: messages were lost, read everything again. */
void system_uevent(const uevent_msg_t *m);
/* duties' screen_on / screen_off: the USB sheet waits for the screen, and closes with it. */
void system_screen(bool on);
/* Reconsider the current connection when setup releases the screen. */
void system_usb_eval(void);
/* The card page's Retry and the Control Panel's Eject and Connect (ui_actions_t card_retry,
 * usb_stop, usb_connect). Connect shares the card at once, whatever the pref and an answer
 * already given; it does nothing unless ui_system_t usb_connectable. */
void system_card_retry(void);
void system_usb_stop(void);
void system_usb_connect(void);
/* The USB DAC page's Start and Stop (ui_actions_t dac_start, dac_stop). A host attached with
 * usb.on_connect dac, or the sheet's "USB DAC" (2), starts the mode and opens its page; while it
 * is on there is no sheet, no export and no storage window. A start or stop with a cable in is
 * this connection's answer, and for 3 s after it a gadget disconnect while the usb supply stays
 * online is the mode's own rebind, not the cable going (ruling R9). */
void system_dac_start(void);
void system_dac_stop(void);
/* After the main loop and every close, when duties_exit_action is 3: the pending unmount,
 * export or unexport, then execv of /proc/self/exe with argv. Prints
 * "koto: restart (<why>)" first; with R1_NO_REEXEC=1 it returns 0 there. It returns 1
 * when the exec fails (main's exit status: the start script counts it and starts again). */
int system_finish(char **argv);
/* Power off or reboot (duties_exit_action 1 or 2, the update's reboot): writes the start
 * script's stopping file (R1_STOPPING, else the target's /tmp/koto-stopping or the host's
 * <state>/stopping), prints "koto: stopping for the reboot|power off", then power_exec.
 * On the target it returns only when that failed, with the file removed again: false. */
bool system_power(bool reboot);
/* The run ends for an update: system_finish restarts the R1 into it. */
bool system_update_next(void);

#endif
