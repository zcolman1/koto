#ifndef R1_APP_STANDBY_H
#define R1_APP_STANDBY_H

#include <stdbool.h>
#include <stdint.h>

/* Every power rule (spec "Behaviour"): the screen timeout, the power key's
 * tap, double tap and hold, the standby countdown and its conditions, the instant wakes,
 * the swallowed waking press, the remote's quiet window, headphone unplug and
 * replug, and the battery's levels. Pure: no I/O and no clock of its own.
 * Times are CLOCK_MONOTONIC ms, carried by each event; events come in time
 * order. The caller (duties.c) feeds events, carries out the SB_DO_* bits
 * returned, and sends SB_EV_TICK at standby_deadline(). */

#define SB_STANDBY_MIN_MS 15000u   /* standby_after is raised to this */
#define SB_HOLD_MS 1000u           /* a power press held this long is a hold */
#define SB_DOUBLE_MS 350u          /* a second power press within this of the first is a double press (as keybind.h's) */
#define SB_INSTANT_WAKE_MS 2000u   /* a wake sooner than this is instant */
#define SB_INSTANT_WAKES_MAX 3     /* this many in a row block standby until the screen is on */
#define SB_REMOTE_QUIET_MS 1500u   /* the remote is ignored this long after a wake */
#define SB_SWALLOW_MS 1000u        /* a power press this soon after a wake woke the device */
#define SB_BATTERY_LOW 10          /* % or less: the "Battery low" toast, once per discharge, when the screen is next on */
#define SB_BATTERY_CRITICAL 2      /* % or less: a clean power off, once */
/* Or the voltage this low for SB_BATTERY_SAG_MS and SB_BATTERY_SAG_READS readings in a row, the level aside: a
 * battery that sags under load (Wi-Fi, Bluetooth, the DAC) can reach the PMIC's cut-off before the CW2015 reads 2 %,
 * and that cut saves nothing. A rested Li-ion at 3.3 V is all but empty; the 30 s let a burst of load pass, and the
 * three readings keep two unlucky ones (the level is read every 30 to 60 s) from deciding it. */
#define SB_BATTERY_CRITICAL_MV 3300
#define SB_BATTERY_SAG_MS 30000u
#define SB_BATTERY_SAG_READS 3

typedef struct {
	uint32_t screen_timeout_ms; /* 0: never */
	bool standby_on;
	uint32_t standby_after_ms;  /* raised to SB_STANDBY_MIN_MS if lower */
	bool suspend_available;     /* power_suspend_available() */
	bool pause_on_unplug, resume_on_replug;
} standby_cfg_t;

typedef enum { SB_PLAY_STOPPED, SB_PLAY_PAUSED, SB_PLAY_PLAYING, SB_PLAY_LOADING } sb_play_t;

typedef enum {
	SB_EV_TOUCH,     /* a touch while the screen is on */
	SB_EV_KEY,       /* any key press but power (side or remote), screen on or off */
	SB_EV_POWER_DOWN, /* flag: within SB_DOUBLE_MS of the press before, by the key's own times */
	SB_EV_POWER_UP,
	SB_EV_TRANSPORT, /* the person played, paused or skipped (keys, the UI) */
	SB_EV_PLAYBACK,  /* value: sb_play_t */
	SB_EV_CABLE,     /* value: 1 a charger or USB is online */
	SB_EV_BUSY,      /* value: 1 a scan runs or the power page is open */
	SB_EV_KEEP_SCREEN_ON, /* value: 1 pauses the idle timeout, 0 restarts it */
	SB_EV_JACK,      /* value: 1 plugged, 0 unplugged */
	SB_EV_BATTERY,   /* value: capacity (-1 unknown); flag: external power; held: charging is held off */
	SB_EV_SUSPENDED, /* slept_ms; refused; skipped (the release was not acknowledged) */
	SB_EV_TICK,      /* the deadline was reached */
	SB_EV_WAKE,      /* something to see came (a LocalSend offer): the screen on, as activity */
	SB_EV_VOLTAGE    /* each battery reading: value: the battery's mV (-1 unknown); flag: external power; held: as above */
} sb_ev_type_t;

typedef struct {
	sb_ev_type_t type;
	uint64_t now;
	int value;
	bool flag;
	uint32_t slept_ms;
	bool refused, skipped;
	bool held; /* SB_EV_BATTERY, SB_EV_VOLTAGE: on the cable, charging is held off (the USB DAC, the charge limit) */
} sb_event_t;

enum {
	SB_DO_SCREEN_OFF = 1,
	SB_DO_SCREEN_ON = 2,
	SB_DO_SUSPEND = 4,
	SB_DO_PAUSE = 8,
	SB_DO_RESUME = 16,
	SB_DO_POWER_HOLD = 32, /* the power key is held: what it is set to (keybind.h); the screen stays as it is */
	SB_DO_POWER_OFF = 64,
	SB_DO_LOW_TOAST = 128,
	SB_DO_POWER_DOUBLE = 256 /* the power key was pressed twice: what that is set to; the screen is on */
};

/* Defined here so tests and duties hold it by value; its fields are private:
 * use the functions below. */
typedef struct standby {
	standby_cfg_t cfg;     /* standby_after_ms already raised to the minimum */
	bool screen_on, keep_screen_on;
	uint64_t activity_at;  /* the last touch, key or screen on: the timeout runs from it */
	uint64_t countdown_at; /* the standby countdown runs from it (decision 7) */
	sb_play_t play;
	bool cable, busy;
	int jack;              /* -1 unknown, 0 unplugged, 1 plugged */
	/* The power key. */
	bool power_down;       /* pressed and not yet released (and not swallowed) */
	uint64_t power_down_at;
	bool hold_fired;       /* the 1 s hold was told: its release does nothing */
	bool power_double;     /* a double press does something: a tap waits for a second before the screen goes off */
	enum { SB_TAP_NONE, SB_TAP_OFF, SB_TAP_ON } tap; /* a tap a second press may follow: OFF is still to turn the
	                        * screen off (at power_down_at + SB_DOUBLE_MS), ON turned it on at once */
	bool swallowing;       /* the press that woke the device: its release does nothing */
	bool woke;             /* a wake from suspend at woke_at whose press may still come */
	uint64_t woke_at;
	/* Suspend. */
	bool suspending;       /* SB_DO_SUSPEND returned, SB_EV_SUSPENDED not yet in */
	int instant_wakes;     /* in a row since the screen was last on */
	uint64_t remote_quiet_until; /* the remote is ignored before this */
	/* Headphones. */
	bool replug_pending;   /* the unplug paused playback and nothing changed since */
	/* Battery: once per discharge; a charger resets both. On the cable with charging on, a level that falls to
	 * SB_BATTERY_CRITICAL (or a voltage that sags as on battery) means the cable cannot carry the load: the same
	 * power off, once. "Falls": the cable has read above it first (cable_level_ok, cable_volt_ok, cleared when the
	 * cable goes), so an R1 plugged in nearly empty charges on. */
	bool low_done, critical_done;
	bool low_owed;         /* low_done came with the screen off: the toast waits for the screen */
	bool cable_level_ok, cable_volt_ok;
	bool volt_low;         /* at or under SB_BATTERY_CRITICAL_MV since volt_low_at, on battery */
	uint64_t volt_low_at;
	unsigned volt_low_reads; /* the readings in a row at or under it */
} standby_t;

/* Screen on, playback stopped, no cable, not busy, jack unknown; the screen
 * timeout and the countdown run from now. */
void standby_init(standby_t *s, const standby_cfg_t *c, uint64_t now);
/* After standby_init: the run starts with the screen off (a re-execute in the dark). */
void standby_start_dark(standby_t *s, uint64_t now);
/* New settings (a prefs change); the countdown restarts at now. */
void standby_configure(standby_t *s, const standby_cfg_t *c, uint64_t now);
/* Whether a double press of power does anything (false at first): only then does a tap wait for one. */
void standby_power_double(standby_t *s, bool on);
/* One event; returns the SB_DO_* bits to carry out. */
unsigned standby_handle(standby_t *s, const sb_event_t *ev);
/* When to send SB_EV_TICK: the soonest of the screen timeout (screen on,
 * timeout > 0), the power hold's 1 s (power held), a tap's wait for a second one and the standby countdown
 * (when every suspend condition holds). UINT64_MAX for never. */
uint64_t standby_deadline(const standby_t *s);
bool standby_screen_on(const standby_t *s);
/* false from SB_DO_SUSPEND until SB_REMOTE_QUIET_MS after its SB_EV_SUSPENDED
 * (at once after a skipped one: the device never slept). */
bool standby_remote_allowed(const standby_t *s, uint64_t now);

/* A side-button key (not power, not the remote) is acted on: the screen is on, or the person
 * allows side keys with the screen off. */
bool standby_side_key_allowed(const standby_t *s, bool keys_screen_off);

#endif
