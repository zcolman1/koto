#include "src/app/standby.h"
#include "tests/unit/test.h"

/* A fake clock: every event carries its own time. */

static standby_cfg_t cfg(void) {
	standby_cfg_t c = {
		.screen_timeout_ms = 30000,
		.standby_on = true,
		.standby_after_ms = 60000,
		.suspend_available = true,
		.pause_on_unplug = true,
		.resume_on_replug = false,
	};
	return c;
}

static unsigned ev(standby_t *s, sb_ev_type_t type, uint64_t now, int value) {
	sb_event_t e = {.type = type, .now = now, .value = value};
	return standby_handle(s, &e);
}

static unsigned battery(standby_t *s, uint64_t now, int pct, bool charger) {
	sb_event_t e = {.type = SB_EV_BATTERY, .now = now, .value = pct, .flag = charger};
	return standby_handle(s, &e);
}

static unsigned suspended(standby_t *s, uint64_t now, uint32_t slept_ms, bool refused, bool skipped) {
	sb_event_t e = {.type = SB_EV_SUSPENDED, .now = now, .slept_ms = slept_ms, .refused = refused, .skipped = skipped};
	return standby_handle(s, &e);
}

static unsigned tick(standby_t *s, uint64_t now) {
	return ev(s, SB_EV_TICK, now, 0);
}

/* A power tap: down at now, up 200 ms later; the up's bits. */
static unsigned tap(standby_t *s, uint64_t now) {
	unsigned down = ev(s, SB_EV_POWER_DOWN, now, 0);
	CHECK(down == 0);
	return ev(s, SB_EV_POWER_UP, now + 200, 0);
}

/* Started at 0 with c, playback paused; the screen times out at 30000. */
static void paused_screen_off(standby_t *s, const standby_cfg_t *c) {
	standby_init(s, c, 0);
	CHECK(ev(s, SB_EV_PLAYBACK, 0, SB_PLAY_PAUSED) == 0);
	CHECK(standby_deadline(s) == 30000);
	CHECK(tick(s, 30000) == SB_DO_SCREEN_OFF);
	CHECK(!standby_screen_on(s));
}

static void test_standby_timeout(void) {
	standby_cfg_t c = cfg();
	standby_t s;
	standby_init(&s, &c, 0);
	CHECK(standby_screen_on(&s));
	CHECK(standby_deadline(&s) == 30000);
	CHECK(ev(&s, SB_EV_TOUCH, 20000, 0) == 0);
	CHECK(standby_deadline(&s) == 50000);
	CHECK(tick(&s, 30000) == 0); /* a stale tick does nothing */
	CHECK(standby_screen_on(&s));
	CHECK(ev(&s, SB_EV_KEY, 25000, 0) == 0); /* a key counts as activity too */
	CHECK(standby_deadline(&s) == 55000);
	CHECK(tick(&s, 54999) == 0);
	CHECK(tick(&s, 55000) == SB_DO_SCREEN_OFF);
	CHECK(!standby_screen_on(&s));
	/* Playback stopped and the screen off: the countdown runs from 55000. */
	CHECK(standby_deadline(&s) == 115000);

	c.screen_timeout_ms = 0;
	standby_init(&s, &c, 0);
	CHECK(standby_deadline(&s) == UINT64_MAX);
	CHECK(tick(&s, 10000000) == 0);
	CHECK(standby_screen_on(&s));
}

static void test_keep_screen_on(void) {
	standby_cfg_t c = cfg();
	standby_t s;
	standby_init(&s, &c, 0);
	CHECK(ev(&s, SB_EV_KEEP_SCREEN_ON, 2000, 1) == 0);
	CHECK(standby_deadline(&s) == UINT64_MAX);
	CHECK(tick(&s, 30000) == 0); /* a stale timeout */
	CHECK(tap(&s, 40000) == SB_DO_SCREEN_OFF);
	CHECK(tap(&s, 42000) == SB_DO_SCREEN_ON);
	CHECK(standby_deadline(&s) == UINT64_MAX);
	CHECK(tick(&s, 180000) == 0);
	CHECK(ev(&s, SB_EV_KEEP_SCREEN_ON, 180001, 0) == 0);
	CHECK(standby_deadline(&s) == 210001);
	CHECK(tick(&s, 210001) == SB_DO_SCREEN_OFF);
}

static void test_standby_power_tap(void) {
	standby_cfg_t c = cfg();
	standby_t s;
	standby_init(&s, &c, 0);
	CHECK(ev(&s, SB_EV_POWER_DOWN, 1000, 0) == 0);
	CHECK(standby_screen_on(&s)); /* decided at the up */
	CHECK(ev(&s, SB_EV_POWER_UP, 1200, 0) == SB_DO_SCREEN_OFF);
	CHECK(!standby_screen_on(&s));
	CHECK(ev(&s, SB_EV_POWER_DOWN, 5000, 0) == 0);
	CHECK(!standby_screen_on(&s));
	CHECK(ev(&s, SB_EV_POWER_UP, 5200, 0) == SB_DO_SCREEN_ON);
	CHECK(standby_screen_on(&s));
	CHECK(standby_deadline(&s) == 35200); /* the timeout runs from the wake */
	/* A stray release (its press was never seen) does nothing. */
	CHECK(ev(&s, SB_EV_POWER_UP, 6000, 0) == 0);
	CHECK(standby_screen_on(&s));
}

/* A press within SB_DOUBLE_MS of the one before, by the key's times. */
static unsigned second_down(standby_t *s, uint64_t now) {
	sb_event_t e = {.type = SB_EV_POWER_DOWN, .now = now, .flag = true};
	return standby_handle(s, &e);
}

static void test_standby_power_double(void) {
	standby_cfg_t c = cfg();
	standby_t s;
	/* Set to nothing, a tap waits for no second one: off, then on. */
	standby_init(&s, &c, 0);
	CHECK(ev(&s, SB_EV_POWER_DOWN, 1000, 0) == 0 && ev(&s, SB_EV_POWER_UP, 1060, 0) == SB_DO_SCREEN_OFF);
	CHECK(second_down(&s, 1200) == 0 && ev(&s, SB_EV_POWER_UP, 1260, 0) == SB_DO_SCREEN_ON);

	/* Screen on: one tap turns it off once no second can come. */
	standby_init(&s, &c, 0);
	standby_power_double(&s, true);
	CHECK(ev(&s, SB_EV_POWER_DOWN, 1000, 0) == 0 && ev(&s, SB_EV_POWER_UP, 1060, 0) == 0);
	CHECK(standby_screen_on(&s) && standby_deadline(&s) == 1000 + SB_DOUBLE_MS);
	CHECK(tick(&s, 999 + SB_DOUBLE_MS) == 0);
	CHECK(tick(&s, 1000 + SB_DOUBLE_MS) == SB_DO_SCREEN_OFF);
	/* Off: a tap turns it on at once, and a second acts with it on; held or let go, nothing more. */
	CHECK(ev(&s, SB_EV_POWER_DOWN, 3000, 0) == 0 && ev(&s, SB_EV_POWER_UP, 3060, 0) == SB_DO_SCREEN_ON);
	CHECK(second_down(&s, 3200) == SB_DO_POWER_DOUBLE && standby_screen_on(&s));
	CHECK(tick(&s, 3200 + SB_HOLD_MS) == 0 && ev(&s, SB_EV_POWER_UP, 4300, 0) == 0 && standby_screen_on(&s));
	/* On: two presses act and the screen stays; a third is a tap of its own. */
	CHECK(ev(&s, SB_EV_POWER_DOWN, 6000, 0) == 0 && ev(&s, SB_EV_POWER_UP, 6060, 0) == 0);
	CHECK(second_down(&s, 6200) == SB_DO_POWER_DOUBLE && ev(&s, SB_EV_POWER_UP, 6260, 0) == 0);
	CHECK(tick(&s, 6000 + SB_DOUBLE_MS) == 0 && standby_screen_on(&s));
	CHECK(second_down(&s, 6400) == 0 && ev(&s, SB_EV_POWER_UP, 6460, 0) == 0);
	CHECK(tick(&s, 6400 + SB_DOUBLE_MS) == SB_DO_SCREEN_OFF);
	/* A late second is a tap: on, then off. */
	CHECK(tap(&s, 9000) == SB_DO_SCREEN_ON);
	CHECK(ev(&s, SB_EV_POWER_DOWN, 9400, 0) == 0 && ev(&s, SB_EV_POWER_UP, 9460, 0) == 0);
	CHECK(tick(&s, 9400 + SB_DOUBLE_MS) == SB_DO_SCREEN_OFF);
	/* Too slow a tap for a second waits for none, and a hold is a hold. */
	CHECK(tap(&s, 11000) == SB_DO_SCREEN_ON);
	CHECK(ev(&s, SB_EV_POWER_DOWN, 12000, 0) == 0);
	CHECK(tick(&s, 12000 + SB_HOLD_MS) == SB_DO_POWER_HOLD && ev(&s, SB_EV_POWER_UP, 13500, 0) == 0);
	CHECK(ev(&s, SB_EV_POWER_DOWN, 15000, 0) == 0);
	CHECK(ev(&s, SB_EV_POWER_UP, 15000 + SB_DOUBLE_MS, 0) == SB_DO_SCREEN_OFF);

	/* The press that woke it from standby is a first press too. */
	standby_cfg_t w = cfg();
	paused_screen_off(&s, &w);
	standby_power_double(&s, true);
	CHECK(tick(&s, 90000) == SB_DO_SUSPEND);
	CHECK(suspended(&s, 90010, 60000, false, false) == SB_DO_SCREEN_ON);
	CHECK(ev(&s, SB_EV_POWER_DOWN, 90020, 0) == 0 && ev(&s, SB_EV_POWER_UP, 90080, 0) == 0);
	CHECK(second_down(&s, 90200) == SB_DO_POWER_DOUBLE && ev(&s, SB_EV_POWER_UP, 90260, 0) == 0);
	CHECK(standby_screen_on(&s) && standby_deadline(&s) == 90200 + 30000);
}

static void test_standby_power_hold(void) {
	standby_cfg_t c = cfg();
	standby_t s;
	standby_init(&s, &c, 0);
	CHECK(ev(&s, SB_EV_POWER_DOWN, 1000, 0) == 0);
	CHECK(standby_deadline(&s) == 2000);
	CHECK(tick(&s, 1999) == 0);
	CHECK(tick(&s, 2000) == SB_DO_POWER_HOLD);
	CHECK(standby_screen_on(&s));
	CHECK(standby_deadline(&s) != 2000);
	CHECK(ev(&s, SB_EV_POWER_UP, 3000, 0) == 0);
	CHECK(standby_screen_on(&s));

	/* With the screen off it stays off: that is for what the hold does to say. */
	CHECK(tap(&s, 7000) == SB_DO_SCREEN_OFF);
	CHECK(ev(&s, SB_EV_POWER_DOWN, 8000, 0) == 0);
	CHECK(standby_deadline(&s) == 9000);
	CHECK(tick(&s, 9000) == SB_DO_POWER_HOLD);
	CHECK(!standby_screen_on(&s));
	CHECK(ev(&s, SB_EV_POWER_UP, 9500, 0) == 0);
	CHECK(!standby_screen_on(&s));
}

/* A release at or past 1 s whose tick has not come yet is still a hold. */
static void test_standby_power_hold_late_release(void) {
	standby_cfg_t c = cfg();
	standby_t s;
	standby_init(&s, &c, 0);
	CHECK(ev(&s, SB_EV_POWER_DOWN, 1000, 0) == 0);
	CHECK(ev(&s, SB_EV_POWER_UP, 2000, 0) == SB_DO_POWER_HOLD);
	CHECK(standby_screen_on(&s));
	CHECK(tick(&s, 2000) == 0);
}

/* A release before 1 s is a tap. */
static void test_standby_power_short_press(void) {
	standby_cfg_t c = cfg();
	standby_t s;
	standby_init(&s, &c, 0);
	CHECK(ev(&s, SB_EV_POWER_DOWN, 1000, 0) == 0);
	CHECK(ev(&s, SB_EV_POWER_UP, 1999, 0) == SB_DO_SCREEN_OFF);
	CHECK(!standby_screen_on(&s));
}

static void test_standby_standby_after_screen_off(void) {
	standby_cfg_t c = cfg();
	standby_t s;
	paused_screen_off(&s, &c);
	CHECK(standby_deadline(&s) == 90000);
	CHECK(tick(&s, 89999) == 0);
	CHECK(tick(&s, 90000) == SB_DO_SUSPEND);
	/* Nothing more until the suspend's result. */
	CHECK(standby_deadline(&s) == UINT64_MAX);
	CHECK(tick(&s, 200000) == 0);

	c.standby_after_ms = 5000;
	paused_screen_off(&s, &c);
	CHECK(standby_deadline(&s) == 45000);
	CHECK(tick(&s, 45000) == SB_DO_SUSPEND);

	/* A screen off by a power tap starts it too. */
	c = cfg();
	standby_init(&s, &c, 0);
	CHECK(tap(&s, 1000) == SB_DO_SCREEN_OFF);
	CHECK(standby_deadline(&s) == 61200);
}

static void test_standby_countdown_restarts(void) {
	standby_cfg_t c = cfg();
	standby_t s;
	paused_screen_off(&s, &c);
	CHECK(standby_deadline(&s) == 90000);
	CHECK(ev(&s, SB_EV_KEY, 50000, 0) == 0);
	CHECK(!standby_screen_on(&s)); /* only the power key wakes the screen */
	CHECK(standby_deadline(&s) == 110000);
	CHECK(ev(&s, SB_EV_PLAYBACK, 60000, SB_PLAY_STOPPED) == 0);
	CHECK(standby_deadline(&s) == 120000);
	CHECK(ev(&s, SB_EV_PLAYBACK, 65000, SB_PLAY_STOPPED) == 0); /* no change */
	CHECK(standby_deadline(&s) == 120000);
	CHECK(ev(&s, SB_EV_CABLE, 70000, 1) == 0);
	CHECK(standby_deadline(&s) == UINT64_MAX);
	CHECK(ev(&s, SB_EV_CABLE, 80000, 0) == 0);
	CHECK(standby_deadline(&s) == 140000);
	CHECK(ev(&s, SB_EV_BUSY, 90000, 1) == 0);
	CHECK(standby_deadline(&s) == UINT64_MAX);
	CHECK(ev(&s, SB_EV_BUSY, 100000, 0) == 0);
	CHECK(standby_deadline(&s) == 160000);
	CHECK(tick(&s, 159999) == 0);
	CHECK(tick(&s, 160000) == SB_DO_SUSPEND);
}

/* Set up by setup (started at 0, the condition set before the screen goes off
 * at 30000): no suspend and no deadline for one. */
static void no_suspend(standby_t *s) {
	CHECK(tick(s, 30000) == SB_DO_SCREEN_OFF);
	CHECK(standby_deadline(s) == UINT64_MAX);
	CHECK(tick(s, 90000) == 0);
	CHECK(tick(s, 10000000) == 0);
}

static void test_standby_no_suspend_while_playing(void) {
	standby_cfg_t c = cfg();
	standby_t s;
	standby_init(&s, &c, 0);
	ev(&s, SB_EV_PLAYBACK, 0, SB_PLAY_PLAYING);
	no_suspend(&s);
}

static void test_standby_no_suspend_while_loading(void) {
	standby_cfg_t c = cfg();
	standby_t s;
	standby_init(&s, &c, 0);
	ev(&s, SB_EV_PLAYBACK, 0, SB_PLAY_LOADING);
	no_suspend(&s);
}

static void test_standby_no_suspend_with_cable(void) {
	standby_cfg_t c = cfg();
	standby_t s;
	standby_init(&s, &c, 0);
	ev(&s, SB_EV_CABLE, 0, 1);
	no_suspend(&s);
}

static void test_standby_no_suspend_while_busy(void) {
	standby_cfg_t c = cfg();
	standby_t s;
	standby_init(&s, &c, 0);
	ev(&s, SB_EV_BUSY, 0, 1);
	no_suspend(&s);
}

static void test_standby_no_suspend_when_off(void) {
	standby_cfg_t c = cfg();
	c.standby_on = false;
	standby_t s;
	standby_init(&s, &c, 0);
	no_suspend(&s);
}

static void test_standby_no_suspend_unavailable(void) {
	standby_cfg_t c = cfg();
	c.suspend_available = false;
	standby_t s;
	standby_init(&s, &c, 0);
	no_suspend(&s);
}

static void test_standby_instant_wakes_block(void) {
	standby_cfg_t c = cfg();
	standby_t s;
	paused_screen_off(&s, &c);
	CHECK(tick(&s, 90000) == SB_DO_SUSPEND);
	CHECK(suspended(&s, 90100, 500, false, false) == 0);
	CHECK(standby_deadline(&s) == 150100);
	CHECK(tick(&s, 150100) == SB_DO_SUSPEND);
	CHECK(suspended(&s, 150200, 0, true, false) == 0); /* refused counts */
	CHECK(standby_deadline(&s) == 210200);
	/* A skipped attempt does not count, and restarts the countdown. */
	CHECK(tick(&s, 210200) == SB_DO_SUSPEND);
	CHECK(suspended(&s, 213200, 0, false, true) == 0);
	CHECK(!standby_screen_on(&s));
	CHECK(standby_deadline(&s) == 273200);
	CHECK(tick(&s, 273200) == SB_DO_SUSPEND);
	CHECK(suspended(&s, 273300, 1999, false, false) == 0); /* the third */
	CHECK(!standby_screen_on(&s));
	CHECK(standby_deadline(&s) == UINT64_MAX);
	CHECK(tick(&s, 333300) == 0);
	CHECK(tick(&s, 10000000) == 0);

	/* The screen on resets the count. */
	CHECK(tap(&s, 400000) == SB_DO_SCREEN_ON);
	CHECK(tap(&s, 401000) == SB_DO_SCREEN_OFF);
	CHECK(standby_deadline(&s) == 461200);
	CHECK(tick(&s, 461200) == SB_DO_SUSPEND);
}

static void test_standby_wake_turns_screen_on(void) {
	standby_cfg_t c = cfg();
	standby_t s;
	paused_screen_off(&s, &c);
	CHECK(tick(&s, 90000) == SB_DO_SUSPEND);
	CHECK(suspended(&s, 90050, 120000, false, false) == SB_DO_SCREEN_ON);
	CHECK(standby_screen_on(&s));
	CHECK(standby_deadline(&s) == 120050); /* the screen timeout, from the wake */

	paused_screen_off(&s, &c);
	CHECK(tick(&s, 90000) == SB_DO_SUSPEND);
	CHECK(suspended(&s, 90050, 500, false, false) == 0);
	CHECK(!standby_screen_on(&s));
	CHECK(standby_deadline(&s) == 150050);
}

/* An offer (LocalSend) lights a dark screen and counts as activity on a lit one. */
static void test_standby_wake_event(void) {
	standby_cfg_t c = cfg();
	standby_t s;
	paused_screen_off(&s, &c);
	CHECK(ev(&s, SB_EV_WAKE, 40000, 0) == SB_DO_SCREEN_ON);
	CHECK(standby_screen_on(&s));
	CHECK(standby_deadline(&s) == 70000);
	CHECK(ev(&s, SB_EV_WAKE, 50000, 0) == 0);
	CHECK(standby_deadline(&s) == 80000);
}

static void test_standby_swallows_waking_press(void) {
	standby_cfg_t c = cfg();
	standby_t s;
	paused_screen_off(&s, &c);
	CHECK(tick(&s, 90000) == SB_DO_SUSPEND);
	uint64_t t = 90050;
	CHECK(suspended(&s, t, 120000, false, false) == SB_DO_SCREEN_ON);
	CHECK(ev(&s, SB_EV_POWER_DOWN, t + 300, 0) == 0);
	CHECK(standby_deadline(&s) == t + 30000); /* no hold for it */
	CHECK(ev(&s, SB_EV_POWER_UP, t + 400, 0) == 0);
	CHECK(standby_screen_on(&s));
	CHECK(ev(&s, SB_EV_POWER_DOWN, t + 1500, 0) == 0);
	CHECK(ev(&s, SB_EV_POWER_UP, t + 1600, 0) == SB_DO_SCREEN_OFF);
	CHECK(!standby_screen_on(&s));

	/* Only one press is swallowed. */
	paused_screen_off(&s, &c);
	CHECK(tick(&s, 90000) == SB_DO_SUSPEND);
	CHECK(suspended(&s, t, 120000, false, false) == SB_DO_SCREEN_ON);
	CHECK(tap(&s, t + 100) == 0);
	CHECK(tap(&s, t + 500) == SB_DO_SCREEN_OFF);
}

static void test_standby_remote_quiet_window(void) {
	standby_cfg_t c = cfg();
	standby_t s;
	paused_screen_off(&s, &c);
	CHECK(standby_remote_allowed(&s, 89999));
	CHECK(tick(&s, 90000) == SB_DO_SUSPEND);
	CHECK(!standby_remote_allowed(&s, 90000));
	CHECK(suspended(&s, 90050, 120000, false, false) == SB_DO_SCREEN_ON);
	CHECK(!standby_remote_allowed(&s, 90050));
	CHECK(!standby_remote_allowed(&s, 91549));
	CHECK(standby_remote_allowed(&s, 91550));
	CHECK(standby_remote_allowed(&s, 100000));

	/* A skipped attempt never slept: allowed at once. */
	paused_screen_off(&s, &c);
	CHECK(tick(&s, 90000) == SB_DO_SUSPEND);
	CHECK(!standby_remote_allowed(&s, 91000));
	CHECK(suspended(&s, 93000, 0, false, true) == 0);
	CHECK(standby_remote_allowed(&s, 93000));
}

static void test_standby_unplug_pauses(void) {
	standby_cfg_t c = cfg();
	standby_t s;
	standby_init(&s, &c, 0);
	CHECK(ev(&s, SB_EV_JACK, 0, 1) == 0);
	CHECK(ev(&s, SB_EV_PLAYBACK, 100, SB_PLAY_PLAYING) == 0);
	CHECK(ev(&s, SB_EV_JACK, 1000, 0) == SB_DO_PAUSE);
	CHECK(ev(&s, SB_EV_PLAYBACK, 1010, SB_PLAY_PAUSED) == 0);
	CHECK(ev(&s, SB_EV_JACK, 1020, 0) == 0); /* a repeat of the same state */

	/* Paused already: nothing to do. */
	standby_init(&s, &c, 0);
	CHECK(ev(&s, SB_EV_PLAYBACK, 100, SB_PLAY_PAUSED) == 0);
	CHECK(ev(&s, SB_EV_JACK, 1000, 0) == 0);

	c.pause_on_unplug = false;
	standby_init(&s, &c, 0);
	CHECK(ev(&s, SB_EV_JACK, 0, 1) == 0);
	CHECK(ev(&s, SB_EV_PLAYBACK, 100, SB_PLAY_PLAYING) == 0);
	CHECK(ev(&s, SB_EV_JACK, 1000, 0) == 0);
}

/* Playing, unplugged (paused by it), then the playback's PAUSED. */
static void unplugged(standby_t *s, const standby_cfg_t *c) {
	standby_init(s, c, 0);
	CHECK(ev(s, SB_EV_JACK, 0, 1) == 0);
	CHECK(ev(s, SB_EV_PLAYBACK, 100, SB_PLAY_PLAYING) == 0);
	CHECK(ev(s, SB_EV_JACK, 1000, 0) == SB_DO_PAUSE);
	CHECK(ev(s, SB_EV_PLAYBACK, 1010, SB_PLAY_PAUSED) == 0);
}

static void test_standby_replug_resumes_only_when_enabled(void) {
	standby_cfg_t c = cfg();
	standby_t s;
	unplugged(&s, &c);
	CHECK(ev(&s, SB_EV_JACK, 5000, 1) == 0); /* resume_on_replug is off */

	c.resume_on_replug = true;
	unplugged(&s, &c);
	CHECK(ev(&s, SB_EV_JACK, 5000, 1) == SB_DO_RESUME);
	CHECK(ev(&s, SB_EV_PLAYBACK, 5010, SB_PLAY_PLAYING) == 0);
	/* Once: paused by hand, then unplugged and replugged, it stays paused. */
	CHECK(ev(&s, SB_EV_PLAYBACK, 6000, SB_PLAY_PAUSED) == 0);
	CHECK(ev(&s, SB_EV_JACK, 7000, 0) == 0);
	CHECK(ev(&s, SB_EV_JACK, 8000, 1) == 0);

	/* The person played, paused or skipped in between. */
	unplugged(&s, &c);
	CHECK(ev(&s, SB_EV_TRANSPORT, 3000, 0) == 0);
	CHECK(ev(&s, SB_EV_JACK, 5000, 1) == 0);

	/* It played again, then paused, in between. */
	unplugged(&s, &c);
	CHECK(ev(&s, SB_EV_PLAYBACK, 3000, SB_PLAY_PLAYING) == 0);
	CHECK(ev(&s, SB_EV_PLAYBACK, 4000, SB_PLAY_PAUSED) == 0);
	CHECK(ev(&s, SB_EV_JACK, 5000, 1) == 0);

	/* The setting read at the replug. */
	c.resume_on_replug = false;
	unplugged(&s, &c);
	c.resume_on_replug = true;
	standby_configure(&s, &c, 3000);
	CHECK(ev(&s, SB_EV_JACK, 5000, 1) == SB_DO_RESUME);
}

static void test_standby_first_jack_reading_only_records(void) {
	standby_cfg_t c = cfg();
	c.resume_on_replug = true;
	standby_t s;
	standby_init(&s, &c, 0);
	/* Booted without headphones: the restore is loading when the first reading arrives. */
	CHECK(ev(&s, SB_EV_PLAYBACK, 0, SB_PLAY_LOADING) == 0);
	CHECK(ev(&s, SB_EV_JACK, 10, 0) == 0); /* no pause */
	CHECK(ev(&s, SB_EV_JACK, 5000, 1) == 0); /* no resume */
}

static void test_standby_battery_low_once(void) {
	standby_cfg_t c = cfg();
	standby_t s;
	standby_init(&s, &c, 0);
	CHECK(battery(&s, 0, 11, false) == 0);
	CHECK(battery(&s, 1000, 10, false) == SB_DO_LOW_TOAST);
	CHECK(battery(&s, 2000, 10, false) == 0);
	CHECK(battery(&s, 3000, 9, false) == 0);
	CHECK(battery(&s, 4000, 9, true) == 0);
	CHECK(battery(&s, 5000, 10, false) == SB_DO_LOW_TOAST);
	CHECK(battery(&s, 6000, -1, false) == 0);
}

/* With the screen off the toast waits for it, unless a charger or the power off comes first. */
static void test_standby_battery_low_waits_for_screen(void) {
	standby_cfg_t c = cfg();
	standby_t s;
	standby_init(&s, &c, 0);
	CHECK(tap(&s, 0) == SB_DO_SCREEN_OFF);
	CHECK(battery(&s, 1000, 10, false) == 0);
	CHECK(battery(&s, 2000, 9, false) == 0);
	CHECK(tap(&s, 3000) == (SB_DO_SCREEN_ON | SB_DO_LOW_TOAST));
	CHECK(tap(&s, 5000) == SB_DO_SCREEN_OFF);
	CHECK(tap(&s, 7000) == SB_DO_SCREEN_ON); /* once */
	CHECK(battery(&s, 8000, 20, true) == 0);
	CHECK(tap(&s, 9000) == SB_DO_SCREEN_OFF);
	CHECK(battery(&s, 10000, 10, false) == 0);
	CHECK(battery(&s, 11000, 10, true) == 0); /* a charger */
	CHECK(tap(&s, 12000) == SB_DO_SCREEN_ON);
}

static void test_standby_battery_critical(void) {
	standby_cfg_t c = cfg();
	standby_t s;
	standby_init(&s, &c, 0);
	CHECK(battery(&s, 0, 2, false) == SB_DO_POWER_OFF);
	CHECK(battery(&s, 1000, 2, false) == 0);
	CHECK(battery(&s, 2000, 1, false) == 0);

	standby_init(&s, &c, 0);
	CHECK(battery(&s, 0, 2, true) == 0);
	CHECK(battery(&s, 1000, 1, true) == 0);
	CHECK(battery(&s, 2000, -1, false) == 0);
	/* The low toast first, then the power off. */
	CHECK(battery(&s, 3000, 5, false) == SB_DO_LOW_TOAST);
	CHECK(battery(&s, 4000, 2, false) == SB_DO_POWER_OFF);
	/* A charger resets it. */
	CHECK(battery(&s, 5000, 2, true) == 0);
	CHECK(battery(&s, 6000, 2, false) == SB_DO_POWER_OFF);
}

static unsigned volts(standby_t *s, uint64_t now, int mv, bool charger) {
	sb_event_t e = {.type = SB_EV_VOLTAGE, .now = now, .value = mv, .flag = charger};
	return standby_handle(s, &e);
}

/* The voltage at or under 3.3 V for 30 s and three readings on battery powers off once, whatever the level says; a burst of load that
 * passes, an unknown voltage or a charger does not. */
static void test_standby_battery_voltage_sag(void) {
	standby_cfg_t c = cfg();
	standby_t s;
	standby_init(&s, &c, 0);
	CHECK(volts(&s, 0, 3700, false) == 0);
	CHECK(volts(&s, 1000, 3250, false) == 0);  /* a sag starts */
	CHECK(volts(&s, 20000, 3290, false) == 0);
	CHECK(volts(&s, 25000, 3400, false) == 0); /* and passes */
	CHECK(volts(&s, 30000, 3300, false) == 0); /* another */
	CHECK(volts(&s, 59000, 3280, false) == 0);
	CHECK(volts(&s, 60000, 3280, false) == SB_DO_POWER_OFF);
	CHECK(volts(&s, 90000, 3200, false) == 0);   /* once */
	CHECK(battery(&s, 91000, 1, false) == 0);    /* the level's power off is the same one */

	standby_init(&s, &c, 0);
	CHECK(volts(&s, 0, 3100, true) == 0);
	CHECK(volts(&s, 40000, 3100, true) == 0);   /* on a charger: never */
	CHECK(volts(&s, 50000, -1, false) == 0);
	CHECK(volts(&s, 90000, -1, false) == 0);    /* unknown: never */
	CHECK(volts(&s, 100000, 3200, false) == 0);
	CHECK(volts(&s, 110000, 3200, true) == 0);  /* the cable in between starts it again */
	CHECK(volts(&s, 120000, 3200, false) == 0);
	CHECK(volts(&s, 140000, 3200, false) == 0);
	CHECK(volts(&s, 150000, 3200, false) == SB_DO_POWER_OFF);

	/* Two low readings a minute apart (the screen off) are not enough; the third is. */
	standby_init(&s, &c, 0);
	CHECK(volts(&s, 0, 3250, false) == 0);
	CHECK(volts(&s, 60000, 3250, false) == 0);
	CHECK(volts(&s, 120000, 3250, false) == SB_DO_POWER_OFF);
}

static unsigned on_cable(standby_t *s, sb_ev_type_t type, uint64_t now, int value, bool held) {
	sb_event_t e = {.type = type, .now = now, .value = value, .flag = true, .held = held};
	return standby_handle(s, &e);
}

/* On the cable with charging on, a level that falls to 2 % means the cable cannot carry the load: the power off, once.
 * Not while charging is held off, and not an R1 plugged in nearly empty (the cable has not read above 2 % yet). */
static void test_standby_battery_critical_on_cable(void) {
	standby_cfg_t c = cfg();
	standby_t s;
	standby_init(&s, &c, 0);
	CHECK(on_cable(&s, SB_EV_BATTERY, 0, 4, false) == 0); /* no toast on the cable */
	CHECK(on_cable(&s, SB_EV_BATTERY, 1000, 3, false) == 0);
	CHECK(on_cable(&s, SB_EV_BATTERY, 2000, 2, false) == SB_DO_POWER_OFF);
	CHECK(on_cable(&s, SB_EV_BATTERY, 3000, 1, false) == 0); /* once */
	CHECK(battery(&s, 4000, 1, false) == 0);                 /* the cable out: the same one */

	/* Plugged in at 1 %: it charges; once above 2 % a fall back to it powers off. */
	standby_init(&s, &c, 0);
	CHECK(battery(&s, 0, 1, false) == SB_DO_POWER_OFF);
	CHECK(on_cable(&s, SB_EV_BATTERY, 1000, 1, false) == 0);
	CHECK(on_cable(&s, SB_EV_BATTERY, 2000, 2, false) == 0);
	CHECK(on_cable(&s, SB_EV_BATTERY, 3000, 3, false) == 0);
	CHECK(on_cable(&s, SB_EV_BATTERY, 4000, 2, false) == SB_DO_POWER_OFF);

	/* Held off (the USB DAC, the charge limit): the cable is not charging it; nothing. A replug starts again. */
	standby_init(&s, &c, 0);
	CHECK(on_cable(&s, SB_EV_BATTERY, 0, 30, true) == 0);
	CHECK(on_cable(&s, SB_EV_BATTERY, 1000, 2, true) == 0);
	CHECK(on_cable(&s, SB_EV_BATTERY, 2000, -1, false) == 0);
	CHECK(battery(&s, 3000, 5, false) == SB_DO_LOW_TOAST);
	CHECK(on_cable(&s, SB_EV_BATTERY, 4000, 2, false) == 0); /* not above it on this cable yet */

	/* The voltage: three readings over 30 s at or under 3.3 V after one above it on this cable, charging on. */
	standby_init(&s, &c, 0);
	CHECK(on_cable(&s, SB_EV_VOLTAGE, 0, 3250, false) == 0); /* plugged in low: not counted */
	CHECK(on_cable(&s, SB_EV_VOLTAGE, 40000, 3250, false) == 0);
	CHECK(on_cable(&s, SB_EV_VOLTAGE, 80000, 3250, false) == 0);
	CHECK(on_cable(&s, SB_EV_VOLTAGE, 90000, 3600, false) == 0);
	CHECK(on_cable(&s, SB_EV_VOLTAGE, 100000, 3250, false) == 0);
	CHECK(on_cable(&s, SB_EV_VOLTAGE, 110000, 3250, true) == 0); /* held: starts again */
	CHECK(on_cable(&s, SB_EV_VOLTAGE, 120000, 3250, false) == 0);
	CHECK(on_cable(&s, SB_EV_VOLTAGE, 140000, 3250, false) == 0);
	CHECK(on_cable(&s, SB_EV_VOLTAGE, 150000, 3250, false) == SB_DO_POWER_OFF);
	CHECK(on_cable(&s, SB_EV_VOLTAGE, 160000, 3250, false) == 0); /* once */
}

static void test_standby_side_key_allowed(void) {
	standby_cfg_t c = cfg();
	standby_t s;
	standby_init(&s, &c, 0);
	CHECK(standby_side_key_allowed(&s, true));
	CHECK(standby_side_key_allowed(&s, false)); /* the screen is on: the switch does not matter */
	CHECK(tick(&s, 30000) == SB_DO_SCREEN_OFF);
	CHECK(!standby_screen_on(&s));
	CHECK(standby_side_key_allowed(&s, true));
	CHECK(!standby_side_key_allowed(&s, false));
}

void run_standby_tests(void) {
	RUN(test_standby_side_key_allowed);
	RUN(test_standby_timeout);
	RUN(test_keep_screen_on);
	RUN(test_standby_power_tap);
	RUN(test_standby_power_double);
	RUN(test_standby_power_hold);
	RUN(test_standby_power_hold_late_release);
	RUN(test_standby_power_short_press);
	RUN(test_standby_standby_after_screen_off);
	RUN(test_standby_countdown_restarts);
	RUN(test_standby_no_suspend_while_playing);
	RUN(test_standby_no_suspend_while_loading);
	RUN(test_standby_no_suspend_with_cable);
	RUN(test_standby_no_suspend_while_busy);
	RUN(test_standby_no_suspend_when_off);
	RUN(test_standby_no_suspend_unavailable);
	RUN(test_standby_instant_wakes_block);
	RUN(test_standby_wake_turns_screen_on);
	RUN(test_standby_wake_event);
	RUN(test_standby_swallows_waking_press);
	RUN(test_standby_remote_quiet_window);
	RUN(test_standby_unplug_pauses);
	RUN(test_standby_replug_resumes_only_when_enabled);
	RUN(test_standby_first_jack_reading_only_records);
	RUN(test_standby_battery_low_once);
	RUN(test_standby_battery_low_waits_for_screen);
	RUN(test_standby_battery_critical);
	RUN(test_standby_battery_voltage_sag);
	RUN(test_standby_battery_critical_on_cable);
}
