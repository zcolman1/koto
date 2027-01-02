/* The device duties: see duties.h. */

#include "src/app/duties.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/timerfd.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "lvgl.h"
#include "src/app/ambient.h"
#include "src/app/bt.h"
#include "src/app/btdac.h"
#include "src/app/clicks.h"
#include "src/app/clock.h"
#include "src/app/keyact.h"
#include "src/app/keybind.h"
#include "src/app/keyrepeat.h"
#include "src/app/lsend.h"
#include "src/app/night.h"
#include "src/app/player.h"
#include "src/app/recapsound.h"
#include "src/app/sound.h"
#include "src/app/spotify.h"
#include "src/app/standby.h"
#include "src/app/sysrules.h"
#include "src/app/system.h"
#include "src/app/usbdac.h"
#include "src/app/wifi.h"
#include "src/core/lang.h"
#include "src/core/prefs.h"
#include "src/device/battery.h"
#include "src/device/charger.h"
#include "src/device/child.h"
#include "src/device/display.h"
#include "src/device/jack.h"
#include "src/device/power.h"
#include "src/device/radio.h"
#include "src/device/rtc.h"
#include "src/device/uevent.h"
#include "src/device/volume.h"
#include "src/ui/scr_buttons.h"
#include "src/ui/ui.h"

#define BATTERY_SCREEN_ON_MS 30000  /* the battery read with the screen on */
#define BATTERY_SCREEN_OFF_MS 60000 /* and with it off, while music, ambient or a DAC mode plays */
#define EMPTY_WARN_MS 10000 /* the empty battery's warning, before the power off */
#define EMPTY_TOAST_MS 2500 /* its toast again this often: it stays up all that time */
#define RELEASE_WAIT_MS 3000        /* the engine's answer to CMD_RELEASE */
#define MINUTE_MARGIN_MS 50         /* the minute tick lands this far past the minute */

#if defined(R1_TARGET)
#define BT_SUSPEND "/usr/bin/bt_suspend"
#define RFKILL_STATE "/sys/class/rfkill/rfkill0/state"
#endif
#define LED_RED "red/brightness"
#define LED_RED_TRIGGER "red/trigger"
#define LED_BLUE "blue/brightness"

static struct {
	loop_t *loop;
	bool started;
	bool keys_screen_off; /* power.keys_screen_off: the side keys work with the screen off */
	standby_t sb;
	clicks_t clicks;
	keyrepeat_t rep; /* a held side key that changes the volume */
	keybind_map_t map; /* what the buttons do */
	keybind_t bind; /* the side buttons' presses under way */
	bool power_down; /* the power key is held */
	uint64_t power_ms, power_at; /* its press: when it was read, and when it was (key_event_t) */
	int tfd, ufd;               /* the timerfd and the uevent socket, -1 when not open */
	bool armed_valid;           /* the timerfd is armed at `armed` (UINT64_MAX: disarmed) */
	uint64_t armed;
	battery_t bat;              /* the last reading */
	bool bat_known;
	int jack;                   /* -1 unknown, 0 unplugged, 1 plugged */
	int play;                   /* the sb_play_t last heard, -1 before the first */
	bool scanning, sheet_open;  /* busy is any of these */
	bool bt;                    /* bt.on: the start leaves the radio up (no bt_suspend). Not busy: with nothing
	                             * playing, standby suspends with it on (radio_off; bt_woke brings it back) */
	bool dac;                   /* the USB DAC streams (or holds its PCM open): standby is busy, no suspend */
	bool lsend;                 /* the LocalSend helper runs: the same */
	bool podcasts;              /* the podcasts' r1net work runs or waits (a download): the same */
	bool ambient;               /* ambient plays: the same */
	bool dac_held;              /* the USB DAC holds charging off: the light shows the battery */
	bool limit_held;            /* the charge limit holds charging off: the same, and the bar's not charging */
	bool limit_failed;          /* the charge bit refused a change: logged once */
	bool low_charge;            /* the battery is low on the cable: charging runs over both holds (charger_override) */
	bool low_failed;            /* the charge bit refused the override's change: logged once */
	bool busy;                  /* as standby was told */
	lv_timer_t *battery_timer;  /* 30 s with the screen on, 60 s with it off while music, ambient or a DAC mode plays */
	lv_timer_t *empty_timer;    /* the empty battery's warning runs (battery_empty) */
	uint64_t empty_at;          /* since then */
	bool empty_on_cable;        /* it emptied on the cable */
	lv_timer_t *minute_timer;   /* the status bar's time, with the screen on */
	int exit_action;            /* 0 none, 1 power off, 2 reboot, 3 re-execute */
	leds_t led;                 /* the lights last written (sysrules_leds), when led_known */
	bool led_known;
	bool quitting;              /* SIGTERM raised: the timerfd fires at once, to wake the poll */
} d = {.tfd = -1, .ufd = -1, .jack = -1, .play = -1};

static uint64_t mono_ms(void) {
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u;
}

static void act(unsigned bits);
static void power_act(kb_gesture_t gesture);
static void arm(void);
static void empty_tick(lv_timer_t *t);

/* ---- standby's inputs ----------------------------------------------------------- */

static void handle(const sb_event_t *ev) {
	act(standby_handle(&d.sb, ev));
	arm();
}

static void send_at(sb_ev_type_t type, int value, bool flag, uint64_t now) {
	sb_event_t ev = {.type = type, .now = now, .value = value, .flag = flag};
	handle(&ev);
}

static void send(sb_ev_type_t type, int value, bool flag) {
	send_at(type, value, flag, mono_ms());
}

/* Charging is held off now (the USB DAC's or the charge limit's hold, not overridden by the low battery). */
static bool charge_held(void) {
	return (d.dac_held || d.limit_held) && !d.low_charge;
}

/* A battery reading's event (SB_EV_BATTERY or SB_EV_VOLTAGE): the cable, and whether charging is held off on it. */
static void send_battery(sb_ev_type_t type, int value, bool external) {
	sb_event_t ev = {.type = type, .now = mono_ms(), .value = value, .flag = external, .held = charge_held()};
	handle(&ev);
}

/* The timerfd at the soonest of standby's deadline, the remote's count, a side
 * button's hold or double press and the volume repeat, absolute on CLOCK_MONOTONIC; disarmed when there is none. */
static void arm(void) {
	if (d.tfd < 0) return;
	if (d.quitting) {
		/* At once and relative: the poll returns and the main loop sees the
		 * signal's flag (the LVGL deadline may be seconds away). */
		struct itimerspec now = {.it_value = {.tv_sec = 0, .tv_nsec = 1}};
		timerfd_settime(d.tfd, 0, &now, NULL);
		d.armed_valid = false;
		return;
	}
	uint64_t dl = standby_deadline(&d.sb);
	uint64_t c = clicks_deadline(&d.clicks);
	if (c < dl) dl = c;
	c = keybind_deadline(&d.bind);
	if (c < dl) dl = c;
	c = keyrepeat_deadline(&d.rep);
	if (c < dl) dl = c;
	if (d.armed_valid && dl == d.armed) return;
	struct itimerspec its;
	memset(&its, 0, sizeof its);
	if (dl != UINT64_MAX) {
		its.it_value.tv_sec = (time_t)(dl / 1000u);
		its.it_value.tv_nsec = (long)(dl % 1000u) * 1000000L;
		if (its.it_value.tv_sec == 0 && its.it_value.tv_nsec == 0) its.it_value.tv_nsec = 1; /* 0 disarms */
	}
	if (timerfd_settime(d.tfd, TFD_TIMER_ABSTIME, &its, NULL) == 0) {
		d.armed = dl;
		d.armed_valid = true;
	} else {
		printf("power: cannot arm the timer: %s\n", strerror(errno));
		d.armed_valid = false;
	}
}

static void update_busy(void) {
	bool busy = d.scanning || d.sheet_open || d.dac || d.lsend || d.podcasts || d.ambient;
	if (busy == d.busy) return;
	d.busy = busy;
	send(SB_EV_BUSY, busy, false);
}

/* ---- device readings -------------------------------------------------------------- */

static bool write_sysfs(const char *path, const char *value) {
	FILE *f = fopen(path, "w");
	if (!f) return false;
	bool ok = fputs(value, f) >= 0;
	if (fclose(f) != 0) ok = false;
	return ok;
}

/* R1_LEDS overrides the sysfs directory, as R1_POWER_SUPPLY does for the battery.
 * The host leaves its hardware alone unless a directory is supplied. */
static bool write_led(const char *attr, const char *value) {
	const char *root = getenv("R1_LEDS");
	if (!root || !*root) {
#if defined(R1_TARGET)
		root = "/sys/class/leds";
#else
		return true;
#endif
	}
	char path[PATH_MAX];
	if (snprintf(path, sizeof path, "%s/%s", root, attr) >= (int)sizeof path) return false;
	return write_sysfs(path, value);
}

#if defined(R1_TARGET)
static int read_sysfs_int(const char *path) {
	FILE *f = fopen(path, "r");
	if (!f) return -1;
	int v = -1;
	if (fscanf(f, "%d", &v) != 1) v = -1;
	fclose(f);
	return v;
}
#endif

/* The indicator lights (spec 2026-11-09, the rule in sysrules_leds): red breathes while charging, blue when
 * charged on the cable, both when the battery is low, dark otherwise; Dim or Night mode makes them level 1.
 * Written on change, and once at start; red's trigger before its brightness, so leaving breathing sticks. */
static void power_led(bool external) {
	led_facts_t f = {.pref = system_lights(), .night = night_now(), .external = external,
		.charging = d.bat.charging, .dac_held = d.dac_held && !d.low_charge, .limit_held = d.limit_held && !d.low_charge,
		.capacity = d.bat_known ? d.bat.capacity : -1};
	leds_t l = sysrules_leds(&f);
	if (d.led_known && l.red == d.led.red && l.blue == d.led.blue && l.breathe == d.led.breathe) return;
	char red[8], blue[8];
	snprintf(red, sizeof red, "%d", l.red);
	snprintf(blue, sizeof blue, "%d", l.blue);
	bool ok = write_led(LED_RED_TRIGGER, l.breathe ? "breathing" : "none");
	ok &= write_led(LED_RED, red);
	ok &= write_led(LED_BLUE, blue);
	d.led = l;
	d.led_known = ok; /* retry a partial write at the next battery read */
}

/* Suspended, an on-battery light (low) goes dark, as the guide's "blue off in suspend"; a cable's light is
 * left as it is. d.led is forgotten so the wake writes it again. */
static void led_suspend(void) {
	if (d.bat.external && !(d.dac_held && !d.low_charge)) return;
	if (!d.led_known || (d.led.red == 0 && d.led.blue == 0)) return;
	write_led(LED_RED, "0");
	write_led(LED_BLUE, "0");
	d.led_known = false;
}

/* The charge limit, at each reading. A refused change is tried again at the next one. The CW2015's
 * status follows the cable and still says Charging while held, so read_power corrects the reading. */
static void charge_limit(battery_t *b) {
	bool want = charger_limit_holds(system_charge_limit(), b->capacity, b->external, d.limit_held);
	if (want != d.limit_held) {
		if (charger_hold(CHARGER_HOLD_LIMIT, want)) {
			printf("power: charge limit: charging %s at %d %%\n", want ? "held off" : "resumed", b->capacity);
			d.limit_held = want;
			d.limit_failed = false;
		} else if (!d.limit_failed) {
			printf("power: charge limit: cannot %s charging\n", want ? "hold off" : "resume");
			d.limit_failed = true;
		}
	}
}

/* What holds charging off now, for the log: "the USB DAC's", "the charge limit's", both, or NULL. */
static const char *holds_now(void) {
	if (d.dac_held && d.limit_held) return "the USB DAC's and the charge limit's";
	if (d.dac_held) return "the USB DAC's";
	return d.limit_held ? "the charge limit's" : NULL;
}

/* The low battery on the cable, at each reading after the limit's: from CHARGER_LOW_ON % down charging runs over
 * the USB DAC's and the charge limit's holds, until the level is back at CHARGER_LOW_OFF % or the cable goes. On a
 * cable too weak for the R1's load, a held battery would drain to the PMIC's cut-off, and standby's power-off
 * waits for no cable. A refused change is tried again at the next reading. */
static void low_charge(const battery_t *b) {
	bool want = charger_low_overrides(b->capacity, b->external, d.low_charge);
	if (want == d.low_charge) return;
	if (!charger_override(want)) {
		if (!d.low_failed) printf("power: low battery: cannot %s the override\n", want ? "start" : "end");
		d.low_failed = true;
		return;
	}
	d.low_failed = false;
	d.low_charge = want;
	const char *holds = holds_now();
	if (want) {
		printf("power: low battery: %d %% on the cable: charging on until %d %%%s%s%s\n", b->capacity, CHARGER_LOW_OFF,
			   holds ? ", over " : "", holds ? holds : "", holds ? " hold" : "");
		if (holds) ui_toast_status(TOAST_BATTERY_CHARGING, tr("Battery low: charging"));
	} else {
		printf("power: low battery: over at %d %%%s%s\n", b->capacity, b->external ? "" : " (no cable)",
			   holds && b->external ? "; charging held off again" : "");
	}
}

/* The battery and the charger. The CW2015 sends a uevent every few seconds:
 * only a change reaches the bar and standby. */
static void read_power(void) {
	battery_t b;
	battery_read(&b);
	charge_limit(&b);
	low_charge(&b);
	if (d.limit_held && !d.low_charge) b.charging = false;
	bool external_changed = !d.bat_known || b.external != d.bat.external;
	bool changed = external_changed || b.capacity != d.bat.capacity || b.charging != d.bat.charging;
	d.bat = b;
	d.bat_known = true;
	power_led(b.external);
	if (!b.external && b.voltage_mv > 0 && b.voltage_mv <= SB_BATTERY_CRITICAL_MV)
		printf("power: the battery reads %d mV (%d %%)\n", b.voltage_mv, b.capacity);
	send_battery(SB_EV_VOLTAGE, b.voltage_mv, b.external); /* every reading: standby times a sag */
	if (!changed) return;
	ui_status_battery(b.capacity, b.charging);
	send_battery(SB_EV_BATTERY, b.capacity, b.external);
	if (external_changed) send(SB_EV_CABLE, b.external, false);
}

static void read_jack(void) {
	int j = jack_state();
	if (j < 0 || j == d.jack) return;
	duties_jack(j);
}

static void on_uevent(int fd, short revents, void *ud) {
	(void)revents;
	(void)ud;
	bool power = false, jack = false;
	uevent_msg_t m;
	errno = 0;
	while (uevent_read(fd, &m)) {
		if (m.subsystem && strcmp(m.subsystem, "power_supply") == 0) power = true;
		else if (jack_uevent(&m)) jack = true;
		system_uevent(&m); /* the card and the USB cable */
	}
	bool lost = errno == ENOBUFS;
	if (lost) power = jack = true; /* messages were lost: read both */
	if (power) read_power();
	if (jack) read_jack();
	if (lost) system_uevent(NULL);
}

/* ---- the LVGL timers ------------------------------------------------------------------ */

static void delete_timer(lv_timer_t **t) {
	if (*t) lv_timer_delete(*t);
	*t = NULL;
}

static void battery_tick(lv_timer_t *t) {
	(void)t;
	read_power();
}

static void set_battery_timer(uint32_t period) {
	delete_timer(&d.battery_timer);
	d.battery_timer = lv_timer_create(battery_tick, period, NULL);
}

/* With the screen off the battery is read only while music, ambient or a DAC mode plays, so that a critical level
 * powers off whatever the CW2015's uevents do. */
static void dark_battery_timer(void) {
	if (d.play != SB_PLAY_PLAYING && !d.ambient && !d.dac) delete_timer(&d.battery_timer);
	else if (!d.battery_timer) set_battery_timer(BATTERY_SCREEN_OFF_MS);
}

/* Until just past the next minute of the wall clock (time zones are whole
 * minutes, so it is the local one's too). */
static uint32_t ms_to_next_minute(void) {
	struct timespec ts;
	clock_gettime(CLOCK_REALTIME, &ts);
	time_t now = clock_now(); /* the host's set time is an offset of whole seconds */
	long sec = (long)(now % 60);
	if (sec < 0) sec += 60;
	long into = sec * 1000 + ts.tv_nsec / 1000000;
	return (uint32_t)(60000 - into + MINUTE_MARGIN_MS);
}

/* Local minutes after midnight. */
static int minute_of_day(void) {
	time_t now = clock_now();
	struct tm lt;
	return localtime_r(&now, &lt) ? lt.tm_hour * 60 + lt.tm_min : 0;
}

static void minute_tick(lv_timer_t *t) {
	player_time_refresh();
	night_minute(minute_of_day());
	if (d.bat_known) power_led(d.bat.external); /* a schedule edge dims or brightens the lights */
	lv_timer_set_period(t, ms_to_next_minute()); /* realigned every minute */
}

void duties_clock_changed(void) {
	if (!d.minute_timer) return; /* the screen is off: screen on starts it aligned */
	lv_timer_set_period(d.minute_timer, ms_to_next_minute());
	lv_timer_reset(d.minute_timer); /* the period runs from now */
}

static void start_screen_timers(void) {
	set_battery_timer(BATTERY_SCREEN_ON_MS);
	delete_timer(&d.minute_timer);
	d.minute_timer = lv_timer_create(minute_tick, ms_to_next_minute(), NULL);
}

/* ---- standby's outputs --------------------------------------------------------------- */

void duties_quit(int action, const char *why) {
	printf("power: %s: %s\n", why, action == 3 ? "re-execute" : action == 2 ? "restart" : "power off");
	if (!d.exit_action) d.exit_action = action;
	raise(SIGTERM); /* the main loop ends; main saves, closes and then execs */
	d.quitting = true;
	arm();
}

static void screen_off(void) {
	/* Nobody is choosing in the dark: an open power page is a Cancel, or it
	 * would keep standby busy all night. */
	if (d.sheet_open) ui_power_sheet_close();
	ui_control_panel_close(); /* the next wake shows the page, or the lock */
	/* The lock (lock.on) goes up while the panel still shows, so the wake shows it with no flash of the page.
	 * First-run Setup never locks. */
	if (strcmp(prefs_get("setup.done", ""), "1") == 0) ui_lock_raise();
	display_sleep();
	delete_timer(&d.minute_timer);
	delete_timer(&d.battery_timer);
	player_positions(false); /* the 30 s save reads them: kept, at the slow rate */
	dark_battery_timer();
	system_screen(false); /* the USB sheet closes with the screen */
	bt_screen(false);     /* nobody is pairing in the dark */
	wifi_screen(false);   /* nor choosing a network: the page's scans stop */
	lsend_screen(false);  /* nor receiving: an idle LocalSend page stops its helper, so standby can come */
	ui_screen(false);     /* nor following lyrics */
}

static void screen_on(void) {
	ui_screen(true); /* the lyrics' line, before the first frame */
	display_wake();
	read_power();
	player_time_refresh();
	night_minute(minute_of_day()); /* a schedule edge passed while the screen was off */
	start_screen_timers();
	player_positions(ui_now_playing_open() || ui_lock_is_up()); /* the lock's progress line moves too */
	system_screen(true); /* a USB sheet that waited for the screen */
	bt_screen(true);     /* the scan list, if it still shows, searches again */
	wifi_screen(true);   /* the Wi-Fi page, if it still shows, scans again */
	lsend_screen(true);  /* the LocalSend page, if it still shows, receives again */
}

static void on_power_choice(int choice) {
	d.sheet_open = false;
	update_busy();
	if (choice == 0) duties_quit(1, "the power page");
	else if (choice == 1) duties_quit(2, "the power page");
}

void duties_power_sheet(void) {
	if (d.empty_timer) empty_tick(d.empty_timer); /* a cable just in calls it off, else it is said again */
	if (d.empty_timer || d.quitting) return;      /* the page would cover the warning */
	ui_power_sheet(on_power_choice); /* an open one closes first: its -1 comes now */
	d.sheet_open = true;
	update_busy();
}

/* Stock's bt_suspend takes the radio down, but bluetoothd or a restart may
 * bring it back: with it on, a suspend comes back at once. False: the R1 must
 * not sleep (an AIC radio that stays on; a Broadcom's never stops it).
 * *cut: the Bluetooth chip lost its power here, whether the R1 then sleeps or not. */
static bool radio_off(bool *cut) {
	*cut = false;
#if defined(R1_TARGET)
	if (radio_aic()) {
		*cut = true;
		return radio_sleep();
	}
	if (read_sysfs_int(RFKILL_STATE) != 1) return true;
	bool ok = *cut = write_sysfs(RFKILL_STATE, "0");
	printf("power: Bluetooth radio %s before the suspend\n", ok ? "off" : "would not go off");
#endif
	return true;
}

/* Why not to suspend now, NULL if nothing: standby tries again after its time. */
static const char *suspend_blocker(void) {
	if (!player_release_wait(RELEASE_WAIT_MS)) return "the output was not released";
#if defined(R1_TARGET)
	if (radio_aic() && bt_starting()) return "Bluetooth is starting";
#endif
	return NULL;
}

/* The spec's sequence: nothing audio-related open, the places saved and the
 * WALs checkpointed, everything synced, then mem. */
static void suspend(void) {
	printf("power: standby\n");
	const char *blocker = suspend_blocker();
	if (blocker) {
		printf("power: suspend skipped: %s\n", blocker);
		sb_event_t ev = {.type = SB_EV_SUSPENDED, .now = mono_ms(), .skipped = true};
		handle(&ev);
		return;
	}
	player_save_now();
	sync();
	spotify_suspend(); /* the helper stops before Wi-Fi goes down */
	wifi_suspend(); /* spec 4.7: Wi-Fi on does not hold the suspend off; down, at most 3 s */
	bool cut;
	bool quiet = radio_off(&cut);
	uint32_t slept = 0;
	led_suspend();
	suspend_result_t r = quiet ? power_suspend(&slept) : SUSPEND_REFUSED;
	power_led(d.bat.external); /* the light as for the current source, right after the wake */
	/* Before the loop reads the keys again: the press that woke the device is
	 * already on event0, and must land in the swallow window. */
	sb_event_t ev = {.type = SB_EV_SUSPENDED, .now = mono_ms(), .slept_ms = slept, .refused = r != SUSPEND_SLEPT};
	handle(&ev);
	read_power();
	/* A DAC mode owns it while on. */
	int level = usbdac_on() ? usbdac_level() : btdac_on() ? btdac_level() : player_volume();
	if (!volume_set(level)) printf("power: cannot set the volume after the wake\n");
	/* With Bluetooth on the chip lost its state: the stack comes up again, after a refused suspend too when radio_off
	 * had cut the chip's power. */
	if (r == SUSPEND_SLEPT || cut) bt_woke();
	wifi_woke(); /* slept or refused: wifi_suspend took it down either way; up again if wifi.on */
	if (r == SUSPEND_SLEPT) printf("power: awake after %u s\n", (unsigned)((slept + 500u) / 1000u));
	else printf("power: suspend refused\n");
}

static void empty_tick(lv_timer_t *t) {
	bool called_off = d.bat.external && !d.empty_on_cable;
	if (!called_off && !d.quitting && mono_ms() - d.empty_at < EMPTY_WARN_MS) {
		ui_toast_status(TOAST_BATTERY_EMPTY, tr("Battery empty: powering off"));
		return;
	}
	lv_timer_delete(t);
	d.empty_timer = NULL;
	if (d.quitting) return;
	if (called_off) {
		printf("power: a cable came: staying on\n");
		ui_toast_hide();
		send_battery(SB_EV_BATTERY, d.bat.capacity, true); /* standby forgets the power off it asked for */
		return;
	}
	duties_quit(1, d.empty_on_cable ? "the battery is empty on the cable (it cannot carry the load)" : "the battery is empty");
}

/* The battery is empty: said on the screen, lit for it, for EMPTY_WARN_MS before the power off, which a cable plugged
 * in by then calls off (unless the battery emptied on the cable). The places are saved first, should it not last. */
static void battery_empty(void) {
	if (d.empty_timer || d.quitting) return;
	if (d.sheet_open) ui_power_sheet_close(); /* it would cover the warning */
	printf("power: the battery is empty: powering off in %d s\n", EMPTY_WARN_MS / 1000);
	fflush(stdout);
	player_save_now();
	d.empty_at = mono_ms();
	d.empty_on_cable = d.bat.external;
	d.empty_timer = lv_timer_create(empty_tick, EMPTY_TOAST_MS, NULL);
	if (!d.empty_timer) {
		duties_quit(1, "the battery is empty");
		return;
	}
	duties_wake();
	ui_toast_status(TOAST_BATTERY_EMPTY, tr("Battery empty: powering off"));
}

/* In this order: the screen comes on before the sheet shows on it; the
 * suspend, which may wake the screen itself, goes last. */
static void act(unsigned bits) {
	if (bits & SB_DO_SCREEN_ON) screen_on();
	if (bits & SB_DO_SCREEN_OFF) screen_off();
	if (bits & SB_DO_PAUSE) player_pause();
	if (bits & SB_DO_RESUME) player_resume();
	if (bits & SB_DO_POWER_HOLD) power_act(KB_HOLD);
	if (bits & SB_DO_POWER_DOUBLE) power_act(KB_DOUBLE);
	if (bits & SB_DO_LOW_TOAST) ui_toast_status(TOAST_BATTERY_LOW, tr("Battery low"));
	if (bits & SB_DO_POWER_OFF) battery_empty();
	if (bits & SB_DO_SUSPEND) {
		keyrepeat_stop(&d.rep); /* the release may land in the sleep */
		keybind_reset(&d.bind);
		suspend();
	}
}

/* ---- the buttons' actions ------------------------------------------------------------- */

/* Does what the slot is set to. A volume change by a side button still held (key) repeats. */
static void act_slot(int slot, key_action_t key, uint64_t now) {
	kb_action_t a = d.map.act[slot];
	key_action_t as = keybind_key(a);
	if (as == KEY_ACT_NONE) {
		keyact_run(a, slot);
		return;
	}
	if (as == KEY_ACT_PLAYPAUSE || as == KEY_ACT_NEXT || as == KEY_ACT_PREV) send_at(SB_EV_TRANSPORT, 0, false, now);
	player_key(as);
	if (key == KEY_ACT_POWER ? d.power_down : keybind_held(&d.bind, slot)) keyrepeat_press(&d.rep, key, as, now);
}

/* A side button's slot (-1: none): dropped when the screen went off meanwhile and the side keys are off with it. */
static void act_side(int slot, uint64_t now) {
	static const key_action_t keys[KB_BTN_COUNT] = {[KB_BTN_PLAY] = KEY_ACT_PLAYPAUSE, [KB_BTN_NEXT] = KEY_ACT_NEXT,
		[KB_BTN_VOL_UP] = KEY_ACT_VOL_UP, [KB_BTN_VOL_DOWN] = KEY_ACT_VOL_DOWN};
	if (slot < 0 || !standby_side_key_allowed(&d.sb, d.keys_screen_off)) return;
	act_slot(slot, keys[slot / KB_GESTURES], now);
}

/* The power key's hold or double press: the power page whatever shows, anything else as a side button's (act_side). */
static void power_act(kb_gesture_t gesture) {
	int slot = KB_SLOT(KB_BTN_POWER, gesture);
	if (d.map.act[slot] == KB_POWER_PAGE || standby_side_key_allowed(&d.sb, d.keys_screen_off))
		act_slot(slot, KEY_ACT_POWER, mono_ms());
}

/* The holds, and the presses no second one came for, by at (a key's own time); done now. */
static void act_due(uint64_t at, uint64_t now) {
	for (int slot; (slot = keybind_take(&d.bind, at)) >= 0;) act_side(slot, now);
}

/* ---- the loop's fds and the app's hooks ----------------------------------------------- */

static void on_timer(int fd, short revents, void *ud) {
	(void)revents;
	(void)ud;
	uint64_t expirations;
	if (read(fd, &expirations, sizeof expirations) < 0 && errno != EAGAIN)
		printf("power: timer read: %s\n", strerror(errno));
	d.armed_valid = false; /* a one-shot: it is disarmed now */
	if (d.quitting) return; /* it only woke the poll: nothing more happens before the exit */
	/* After a busy spell a key let go in time, or pressed again, waits unread: it comes before what is due. */
	keys_read_pending();
	if (d.quitting) return;
	uint64_t now = mono_ms();
	int clicks = clicks_take(&d.clicks, now);
	if (clicks > 0) act_slot(KB_SLOT_REMOTE(clicks), KEY_ACT_NONE, now);
	act_due(now, now);
	key_action_t a = keyrepeat_take(&d.rep, now);
	if (a != KEY_ACT_NONE) {
		if (!standby_side_key_allowed(&d.sb, d.keys_screen_off)) {
			keyrepeat_stop(&d.rep);
		} else {
			int before = player_user_level();
			send_at(SB_EV_KEY, 0, false, now); /* a held key is activity */
			player_key_held(a);
			/* At an end, stop; a DAC mode's level may be the host's, so it goes on. */
			if (player_user_level() == before && !usbdac_on() && !btdac_on()) keyrepeat_stop(&d.rep);
		}
	}
	if (now >= standby_deadline(&d.sb)) send_at(SB_EV_TICK, 0, false, now);
	arm();
}

static void on_play(sb_play_t play, bool transport, void *ud) {
	(void)ud;
	if (transport) send(SB_EV_TRANSPORT, 0, false);
	if ((int)play == d.play) return;
	d.play = (int)play;
	send(SB_EV_PLAYBACK, (int)play, false);
	if (!standby_screen_on(&d.sb)) dark_battery_timer();
}

void duties_key(const key_event_t *k) {
	if (!d.started) return;
	if (k->src != KEY_SRC_REMOTE) buttons_key(k->action, k->pressed);
	if (k->action == KEY_ACT_POWER) {
		d.power_down = k->pressed;
		if (!k->pressed) keyrepeat_release(&d.rep, KEY_ACT_POWER);
		uint64_t now = k->ms;
		bool second = false; /* told by the key's own times: a busy spell reads both presses late */
		if (k->pressed) {
			second = k->at - d.power_at <= SB_DOUBLE_MS;
			d.power_ms = k->ms;
			d.power_at = k->at;
		} else if (d.power_ms + (k->at - d.power_at) < now) {
			now = d.power_ms + (k->at - d.power_at); /* held as long as it was, not as long as the reading took */
		}
		send_at(k->pressed ? SB_EV_POWER_DOWN : SB_EV_POWER_UP, 0, second, now);
		return;
	}
	if (k->src == KEY_SRC_REMOTE) {
		/* Muted from just before a suspend until 1.5 s after the wake (the
		 * phantom volume-up at resume). */
		if (!standby_remote_allowed(&d.sb, k->ms) || !k->pressed) return;
		send_at(SB_EV_KEY, 0, false, k->ms);
		switch (k->action) {
		case KEY_ACT_PLAYPAUSE:
			clicks_press(&d.clicks, k->ms); /* counted: one, two or three, each its own action */
			arm();
			break;
		case KEY_ACT_NEXT:
		case KEY_ACT_PREV:
			clicks_cancel(&d.clicks);
			send_at(SB_EV_TRANSPORT, 0, false, k->ms);
			player_key(k->action);
			arm();
			break;
		default: player_key(k->action); break;
		}
		return;
	}
	if (!k->pressed) {
		keyrepeat_release(&d.rep, k->action);
		act_side(keybind_release(&d.bind, keybind_button(k->action), k->at), k->ms);
		arm();
		return;
	}
	if (!standby_side_key_allowed(&d.sb, d.keys_screen_off)) return; /* ignored, so not activity either */
	send_at(SB_EV_KEY, 0, false, k->ms);
	keyrepeat_stop(&d.rep); /* any other key ends it */
	act_due(k->at, k->ms);
	if (k->action == KEY_ACT_PREV) { /* no button of the R1's: as it is */
		send_at(SB_EV_TRANSPORT, 0, false, k->ms);
		player_key(k->action);
	}
	act_side(keybind_press(&d.bind, &d.map, keybind_button(k->action), k->at), k->ms);
	arm();
}

static void on_key(const key_event_t *k, void *ud) {
	(void)ud;
	duties_key(k);
}

void duties_touch(void) {
	if (d.started) send(SB_EV_TOUCH, 0, false);
}

void duties_setup_loading(bool loading) {
	if (d.started) send(SB_EV_KEEP_SCREEN_ON, loading, false);
	if (!loading) system_usb_eval();
}

void duties_library_event(const lib_event_t *ev) {
	if (ev->type == LIB_SCAN_STARTED) d.scanning = true;
	else if (ev->type == LIB_SCAN_DONE || ev->type == LIB_SCAN_FAILED) d.scanning = false;
	else return;
	if (d.started) update_busy();
}

void duties_battery(int pct, bool charging) {
	ui_status_battery(pct, charging);
	d.bat.capacity = pct;
	d.bat.charging = charging;
	d.bat_known = true;
	if (d.started) send_battery(SB_EV_BATTERY, pct, d.bat.external);
}

void duties_battery_now(int *pct, bool *external) {
	if (pct) *pct = d.bat_known ? d.bat.capacity : -1;
	if (external) *external = d.bat.external;
}

static bool pref_on(const char *key, const char *def) {
	return strcmp(prefs_get(key, def), "0") != 0;
}

void duties_jack(int plugged) {
	d.jack = plugged ? 1 : 0;
	if (!d.started) return;
	/* Require output pauses whatever Pause on unplug says: then a replug may resume as well. */
	d.sb.cfg.pause_on_unplug = pref_on("audio.pause_on_unplug", "1") || sound_require_output();
	if (!plugged) { /* at once, as the music pauses; not on Bluetooth */
		ambient_jack_out();
		recapsound_jack_out();
	}
	if (!bt_on_device()) {
		sb_event_t ev = {.type = SB_EV_JACK, .now = mono_ms(), .value = d.jack};
		unsigned bits = standby_handle(&d.sb, &ev);
		if (!d.jack && sound_require_output()) bits |= SB_DO_PAUSE; /* one not playing yet too */
		act(bits);
		arm();
		return;
	}
	/* On Bluetooth the headphone jack plays no part: the change is recorded,
	 * but neither pauses nor resumes, and no resume waits for a replug. */
	sb_event_t ev = {.type = SB_EV_JACK, .now = mono_ms(), .value = d.jack};
	unsigned bits = standby_handle(&d.sb, &ev) & ~(unsigned)(SB_DO_PAUSE | SB_DO_RESUME);
	ev = (sb_event_t){.type = SB_EV_TRANSPORT, .now = ev.now}; /* forgets a replug's resume */
	bits |= standby_handle(&d.sb, &ev);
	act(bits);
	arm();
}

bool duties_jack_plugged(void) {
	return d.jack == 1;
}

void duties_set_bt(bool on) {
	d.bt = on;
	if (d.started) update_busy();
}

void duties_set_dac(bool busy) {
	d.dac = busy;
	if (d.started) {
		update_busy();
		if (!standby_screen_on(&d.sb)) dark_battery_timer();
	}
}

void duties_set_lsend(bool busy) {
	d.lsend = busy;
	if (d.started) update_busy();
}

void duties_set_podcasts(bool busy) {
	if (busy != d.podcasts) printf("duties: podcasts %s\n", busy ? "busy: no suspend" : "idle");
	d.podcasts = busy;
	if (d.started) update_busy();
}

void duties_ambient(bool on) {
	if (on != d.ambient) printf("duties: ambient %s\n", on ? "busy: no suspend" : "idle");
	d.ambient = on;
	if (d.started) {
		update_busy();
		if (!standby_screen_on(&d.sb)) dark_battery_timer();
	}
}

void duties_wake(void) {
	if (d.started) send(SB_EV_WAKE, 0, false);
}

void duties_set_dac_charging(bool held) {
	if (held == d.dac_held) return;
	d.dac_held = held;
	if (held && d.low_charge) {
		printf("power: low battery: charging stays on over the USB DAC's hold\n");
		ui_toast_status(TOAST_BATTERY_CHARGING, tr("Battery low: charging"));
	}
	if (d.bat_known) power_led(d.bat.external);
}

void duties_cable(int online) {
	d.bat.external = online != 0;
	if (d.started) {
		power_led(d.bat.external);
		send(SB_EV_CABLE, online != 0, false);
	}
}

int duties_exit_action(void) {
	return d.exit_action;
}

/* ---- start and shutdown ------------------------------------------------------------- */

/* A whole number of seconds from the prefs, in ms; def when unset or not one. */
static uint32_t pref_seconds_ms(const char *key, long def) {
	const char *v = prefs_get(key, NULL);
	long s = def;
	if (v && *v) {
		char *end;
		errno = 0;
		long n = strtol(v, &end, 10);
		if (!errno && *end == '\0' && n >= 0) s = n;
		else printf("power: %s=%s is not a number of seconds; %ld\n", key, v, def);
	}
	if (s > 86400) s = 86400; /* a day: far beyond any use, and no overflow */
	return (uint32_t)s * 1000u;
}

static void read_cfg(standby_cfg_t *c) {
	memset(c, 0, sizeof *c);
	c->screen_timeout_ms = pref_seconds_ms("display.timeout", 30);
	d.keys_screen_off = pref_on("power.keys_screen_off", "1");
	c->standby_on = pref_on("power.standby", "1");
	c->standby_after_ms = pref_seconds_ms("power.standby_after", 60);
	c->suspend_available = power_suspend_available();
	c->pause_on_unplug = pref_on("audio.pause_on_unplug", "1");
	c->resume_on_replug = pref_on("audio.resume_on_replug", "1");
}

#if defined(R1_TARGET)
/* Starts path and does not wait for it (child_detach). Its output goes to /dev/null: stock's bt_suspend runs
 * hciconfig hci0 down while there is no hci0 ("Can't get device info: No such device" in the log at every start) and
 * killall over what is not running. */
static void spawn_detached(const char *path) {
	if (access(path, X_OK) != 0) {
		printf("power: no %s\n", path);
		return;
	}
	const char *const argv[] = {path, NULL};
	if (child_detach(argv)) printf("power: started %s\n", path);
	else printf("power: cannot start %s: %s\n", path, strerror(errno));
}
#endif

/* The screen timeout for the log: "after 30 s", or "never" (0). */
static const char *screen_after(const standby_cfg_t *c, char *buf, size_t cap) {
	if (!c->screen_timeout_ms) return "never";
	snprintf(buf, cap, "after %u s", c->screen_timeout_ms / 1000u);
	return buf;
}

void duties_buttons_changed(void) {
	keybind_load(&d.map, prefs_get);
	keybind_reset(&d.bind);
	keyrepeat_stop(&d.rep);
	standby_power_double(&d.sb, d.map.act[KB_SLOT(KB_BTN_POWER, KB_DOUBLE)] != KB_NOTHING);
	if (d.started) arm();
}

void duties_power_changed(void) {
	if (!d.started) return;
	standby_cfg_t cfg;
	read_cfg(&cfg);
	standby_configure(&d.sb, &cfg, mono_ms()); /* the tap that chose it was activity: the timeout runs from it */
	char after[24];
	printf("power: screen off %s, standby %s after %u s\n", screen_after(&cfg, after, sizeof after),
		   cfg.standby_on ? "on" : "off", d.sb.cfg.standby_after_ms / 1000u);
	arm();
}

void duties_indicator_lights_changed(void) {
	if (d.started) power_led(d.bat.external);
}

void duties_charge_limit_changed(void) {
	if (d.started) read_power();
}

bool duties_start(loop_t *loop) {
	d.loop = loop;
	standby_cfg_t cfg;
	read_cfg(&cfg);
	standby_init(&d.sb, &cfg, mono_ms());
	duties_buttons_changed();
	if (display_start_dark()) standby_start_dark(&d.sb, mono_ms());
	char after[24];
	printf("power: screen off %s, standby %s after %u s (suspend %s)\n", screen_after(&cfg, after, sizeof after),
		   cfg.standby_on ? "on" : "off", d.sb.cfg.standby_after_ms / 1000u,
		   cfg.suspend_available ? "available" : "unavailable");

	bool ok = true;
	d.tfd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
	if (d.tfd < 0 || !loop_add(loop, d.tfd, POLLIN, on_timer, NULL)) {
		printf("power: no timer: %s; nothing will time out\n", strerror(errno));
		if (d.tfd >= 0) close(d.tfd);
		d.tfd = -1;
		ok = false;
	}
	d.ufd = uevent_open();
	if (d.ufd < 0 || !loop_add(loop, d.ufd, POLLIN, on_uevent, NULL)) {
		printf("power: no uevents; the battery is read on the timer only\n");
		if (d.ufd >= 0) close(d.ufd);
		d.ufd = -1;
	}
	if (!keys_open(loop, on_key, NULL)) printf("koto: no key devices opened\n");
	d.started = true;

#if defined(R1_TARGET)
	/* The radio down, unless Bluetooth comes back on: bt_suspend stops the firmware
	 * loader and rfkill's the chip, under btstack's bring-up. */
	if (!d.bt) spawn_detached(BT_SUSPEND);
#endif
	update_busy(); /* a restored bt.on */
	player_set_listener(on_play, NULL); /* the playback state now */
	read_jack();
	read_power();
	ui_status_volume(player_volume());
	player_time_refresh();
	if (display_start_dark()) screen_off(); /* as a screen off: no screen timers, the slow battery rate */
	else start_screen_timers();
	arm();
	return ok;
}

void duties_shutdown(void) {
	if (!d.started) return;
	d.started = false;
	/* Off, restarting or into the stock player, nothing would watch the level or let go of the bit.
	 * A new start holds it again at its first reading. */
	if (d.limit_held && charger_hold(CHARGER_HOLD_LIMIT, false)) d.limit_held = false;
	player_set_listener(NULL, NULL);
#if defined(R1_TARGET)
	if (!rtc_write(time(NULL))) printf("power: cannot write the RTC\n");
#else
	(void)rtc_write(clock_now()); /* nothing on the host */
#endif
	delete_timer(&d.battery_timer);
	delete_timer(&d.minute_timer);
	if (d.tfd >= 0) {
		loop_remove(d.loop, d.tfd);
		close(d.tfd);
		d.tfd = -1;
	}
	if (d.ufd >= 0) {
		loop_remove(d.loop, d.ufd);
		close(d.ufd);
		d.ufd = -1;
	}
	fflush(stdout);
}
