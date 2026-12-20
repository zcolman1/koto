#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "src/app/night.h"
#include "src/core/prefs.h"
#include "tests/unit/test.h"

static night_t sched(int from, int to) {
	return (night_t){.schedule = true, .from_min = from, .to_min = to, .warmth = 50, .last_eval = -1};
}

static void test_night_schedule_window(void) {
	night_t n = sched(1260, 420);
	CHECK(night_effective(&n, 1260, true));
	n = sched(1260, 420);
	CHECK(night_effective(&n, 0, true));
	n = sched(1260, 420);
	CHECK(night_effective(&n, 419, true));
	n = sched(1260, 420);
	CHECK(!night_effective(&n, 420, true));
	n = sched(1260, 420);
	CHECK(!night_effective(&n, 1259, true));
	night_t d = sched(60, 120); /* a window inside the day */
	CHECK(night_effective(&d, 90, true));
	CHECK(!night_effective(&d, 120, true));
}

static void test_night_same_from_to(void) {
	night_t n = sched(600, 600);
	for (int m = 0; m < 1440; m += 37) CHECK(!night_effective(&n, m, true));
}

static void test_night_override_until_edge(void) {
	/* off in the window: held until the To edge, then the schedule takes over (off), until From turns it on */
	night_t n = sched(1260, 420);
	CHECK(night_effective(&n, 1300, true));
	n.override_set = true;
	n.override_on = false;
	CHECK(!night_effective(&n, 1301, true));
	CHECK(!night_effective(&n, 100, true)); /* midnight is no edge */
	CHECK(n.override_set);
	CHECK(!night_effective(&n, 420, true)); /* To: the override ends */
	CHECK(!n.override_set);
	CHECK(night_effective(&n, 1260, true)); /* From: on by schedule */
	/* on outside the window: held until the From edge, even across a long gap that spans it */
	night_t m = sched(1260, 420);
	CHECK(!night_effective(&m, 700, true));
	m.override_set = true;
	m.override_on = true;
	CHECK(night_effective(&m, 800, true));
	CHECK(night_effective(&m, 1200, true));
	CHECK(night_effective(&m, 1259, true));
	CHECK(night_effective(&m, 1260, true)); /* the edge: schedule says on anyway */
	CHECK(!m.override_set);
	/* the edge crossed between two evaluations (the screen was off) */
	night_t k = sched(1260, 420);
	CHECK(!night_effective(&k, 700, true));
	k.override_set = true;
	k.override_on = true;
	CHECK(night_effective(&k, 1000, true) && k.override_set);
	CHECK(night_effective(&k, 1300, true)); /* crossed 1260: schedule, on */
	CHECK(!k.override_set);
}

static void test_night_no_clock(void) {
	night_t n = sched(1260, 420);
	CHECK(!night_effective(&n, 1300, false)); /* the schedule is ignored */
	n.on = true;
	CHECK(night_effective(&n, 700, false)); /* manual only */
	n.schedule = false;
	n.on = false;
	CHECK(!night_effective(&n, 1300, true)); /* schedule off: only the switch */
	n.on = true;
	CHECK(night_effective(&n, 700, true));
}

static void test_night_prefs(void) {
	char dir[] = "/tmp/r1night-XXXXXX";
	CHECK(mkdtemp(dir) != NULL);
	CHECK(prefs_load(dir));
	night_init();
	night_t n = night_state();
	CHECK(!n.on && !n.schedule && n.warmth == 50 && n.from_min == 1260 && n.to_min == 420);
	CHECK(prefs_set("night.warmth", "500"));
	CHECK(prefs_set("night.from", "25:00"));
	CHECK(prefs_set("night.to", "7:5"));
	CHECK(prefs_set("night.on", "1"));
	night_init();
	n = night_state();
	CHECK(n.warmth == 100 && n.from_min == 1260 && n.to_min == 420 && n.on);
	CHECK(prefs_set("night.warmth", "-4"));
	CHECK(prefs_set("night.from", "06:30"));
	CHECK(prefs_set("night.to", "23:59"));
	night_init();
	n = night_state();
	CHECK(n.warmth == 1 && n.from_min == 390 && n.to_min == 1439);
	CHECK(prefs_set("night.warmth", "junk"));
	night_init();
	CHECK(night_state().warmth == 50);
	char cmd[64];
	snprintf(cmd, sizeof cmd, "rm -rf %s", dir);
	CHECK(system(cmd) == 0);
}

void run_night_tests(void) {
	RUN(test_night_schedule_window);
	RUN(test_night_same_from_to);
	RUN(test_night_override_until_edge);
	RUN(test_night_no_clock);
	RUN(test_night_prefs);
}
