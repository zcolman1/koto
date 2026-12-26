/* The night filter as its settings and switch drive it (night.h's UI actions); the schedule's own maths is
 * test_night.c's. Times are set hours from now, so that the real clock's minute does not matter. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "src/app/clock.h"
#include "src/app/night.h"
#include "src/core/prefs.h"
#include "tests/unit/test.h"

static char dir[] = "/tmp/r1nightset-XXXXXX";

static ui_night_t got(void) {
	ui_night_t n;
	night_get(&n);
	return n;
}

static bool pref_is(const char *key, const char *want) {
	return strcmp(prefs_get(key, "(none)"), want) == 0;
}

/* The minute of day this many from now. */
static int in(int minutes) {
	time_t t = clock_now();
	struct tm lt;
	localtime_r(&t, &lt);
	return (lt.tm_hour * 60 + lt.tm_min + minutes) % 1440;
}

static void test_nightset_switch(void) {
	night_init();
	CHECK(!got().on && !got().scheduled_now);
	night_set_on(true);
	CHECK(got().on && pref_is("night.on", "1"));
	night_init(); /* a restart */
	CHECK(got().on);
	night_set_on(false);
	CHECK(!got().on && pref_is("night.on", "0"));
}

/* The switch over a schedule holds to the schedule's next edge, and is not the setting. */
static void test_nightset_override(void) {
	CHECK(prefs_set("setup.done", "1"));
	night_init();
	int from = in(300), to = in(600), before = in(240), inside = in(360), after = in(660);
	night_set_schedule(true, from, to);
	CHECK(!got().on && got().scheduled_now);
	night_set_on(true);
	CHECK(got().on && !got().scheduled_now && pref_is("night.on", "0"));
	night_minute(before);
	CHECK(got().on && !got().scheduled_now);
	night_minute(inside);
	CHECK(got().on && got().scheduled_now);
	night_minute(after);
	CHECK(!got().on && got().scheduled_now);
	night_init();
	night_set_on(true);
	night_init(); /* a restart forgets it: the schedule decides */
	CHECK(!got().on && got().scheduled_now && got().from_min == from && got().to_min == to);
	night_set_on(true);
	night_set_schedule(true, from, to); /* so does a schedule set again */
	CHECK(!got().on && got().scheduled_now);
}

/* Before Setup has set the clock, a schedule waits and the switch is the plain setting. */
static void test_nightset_no_clock(void) {
	CHECK(prefs_set("setup.done", "0"));
	night_init();
	night_set_schedule(true, in(-60 + 1440), in(300));
	CHECK(!got().on && !got().scheduled_now && !got().clock_set);
	night_set_on(true);
	CHECK(got().on && pref_is("night.on", "1"));
	night_set_on(false);
}

static void test_nightset_saved(void) {
	night_set_schedule(false, 5, 1439);
	CHECK(pref_is("night.from", "00:05") && pref_is("night.to", "23:59") && pref_is("night.schedule", "0"));
	night_init();
	CHECK(!got().schedule && got().from_min == 5 && got().to_min == 1439);
	night_set_schedule(false, 1440, -1); /* no such times: the defaults */
	CHECK(pref_is("night.from", "21:00") && pref_is("night.to", "07:00"));
	night_set_warmth(70, true);
	night_set_warmth(20, false); /* the slider still under a finger */
	CHECK(got().warmth == 20 && pref_is("night.warmth", "70"));
	night_set_warmth(1000, true);
	CHECK(got().warmth == 100 && pref_is("night.warmth", "100"));
	night_set_warmth(0, true);
	CHECK(got().warmth == 1 && pref_is("night.warmth", "1"));
}

void run_nightset_tests(void) {
	bool ready = mkdtemp(dir) && prefs_load(dir);
	CHECK(ready);
	if (!ready) return;
	RUN(test_nightset_switch);
	RUN(test_nightset_override);
	RUN(test_nightset_no_clock);
	RUN(test_nightset_saved);
	char cmd[64];
	snprintf(cmd, sizeof cmd, "rm -rf %s", dir);
	CHECK(system(cmd) == 0);
}
