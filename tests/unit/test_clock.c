#define _GNU_SOURCE
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "src/app/clock.h"
#include "src/core/prefs.h"
#include "tests/unit/test.h"

static void test_clock_tz_string(void) {
	char b[32];
	clock_tz_string(60, b, sizeof b);
	CHECK(strcmp(b, "UTC-01:00") == 0);
	clock_tz_string(-330, b, sizeof b);
	CHECK(strcmp(b, "UTC+05:30") == 0);
	clock_tz_string(0, b, sizeof b);
	CHECK(strcmp(b, "UTC0") == 0);
	clock_tz_string(840, b, sizeof b);
	CHECK(strcmp(b, "UTC-14:00") == 0);
	clock_tz_string(-720, b, sizeof b);
	CHECK(strcmp(b, "UTC+12:00") == 0);
}

static void test_clock_offset_label(void) {
	char b[32];
	clock_offset_label(330, b, sizeof b);
	CHECK(strcmp(b, "UTC+05:30") == 0);
	clock_offset_label(-480, b, sizeof b);
	CHECK(strcmp(b, "UTC\xe2\x88\x92" "08:00") == 0); /* U+2212 */
	clock_offset_label(0, b, sizeof b);
	CHECK(strcmp(b, "UTC") == 0);
}

static void test_clock_format_hm(void) {
	char b[16];
	struct tm t = {.tm_hour = 14, .tm_min = 32};
	clock_format_hm(&t, true, b, sizeof b);
	CHECK(strcmp(b, "14:32") == 0);
	clock_format_hm(&t, false, b, sizeof b);
	CHECK(strcmp(b, "2:32 PM") == 0);
	t = (struct tm){.tm_hour = 0, .tm_min = 5};
	clock_format_hm(&t, true, b, sizeof b);
	CHECK(strcmp(b, "00:05") == 0);
	clock_format_hm(&t, false, b, sizeof b);
	CHECK(strcmp(b, "12:05 AM") == 0);
	t = (struct tm){.tm_hour = 12, .tm_min = 0};
	clock_format_hm(&t, false, b, sizeof b);
	CHECK(strcmp(b, "12:00 PM") == 0);
}

static void test_clock_days_in_month(void) {
	CHECK(clock_days_in_month(2026, 2) == 28);
	CHECK(clock_days_in_month(2028, 2) == 29);
	CHECK(clock_days_in_month(2026, 4) == 30);
	CHECK(clock_days_in_month(2026, 12) == 31);
	CHECK(clock_days_in_month(2100, 2) == 28);
}

static void test_clock_apply_tz(void) {
	clock_apply_tz(60);
	time_t t = 1792152000;
	struct tm lt;
	localtime_r(&t, &lt);
	CHECK(lt.tm_hour == 13);
	clock_apply_tz(0);
}

static void test_clock_set_local(void) {
	clock_apply_tz(120);
	CHECK(!clock_set_local(2026, 2, 30, 10, 0));
	CHECK(!clock_set_local(2026, 13, 1, 10, 0));
	CHECK(!clock_set_local(2026, 1, 1, 24, 0));
	CHECK(!clock_set_local(2038, 1, 20, 0, 0)); /* the target's time_t ends in 2038 */
	CHECK(clock_set_local(2037, 12, 31, 23, 59));
	struct tm lt;
	time_t now = clock_now();
	localtime_r(&now, &lt);
	CHECK(lt.tm_year == 137 && lt.tm_mon == 11 && lt.tm_mday == 31 && lt.tm_hour == 23);
	/* local to UTC: 22:00 at +10:00 is 12:00 UTC, 1792152000 */
	clock_apply_tz(600);
	CHECK(clock_set_local(2026, 10, 16, 22, 0));
	now = clock_now();
	CHECK(now >= 1792152000 && now <= 1792152060);
	/* put the host's skew back */
	time_t real = time(NULL);
	struct tm t;
	gmtime_r(&real, &t);
	clock_apply_tz(0);
	CHECK(clock_set_local(t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min));
}

/* Spec 4.6: a network set when none was made this run, or the last is 12 h old. */
static void test_clock_net_due(void) {
	const uint64_t h12 = 12ull * 60 * 60 * 1000;
	CHECK(clock_net_due(0, 5000));
	CHECK(clock_net_due(0, 0));
	CHECK(!clock_net_due(1000, 1000 + h12 - 1));
	CHECK(clock_net_due(1000, 1000 + h12));
	CHECK(clock_net_due(1000, 1000 + h12 + 1));
	CHECK(!clock_net_due(5000, 4000)); /* a clock that went back: not due */
}

/* A zoneinfo fixture and a prefs dir in one temp dir; the caller removes it. */
static void make_zone_dir(char *dir) {
	strcpy(dir, "/tmp/r1clockXXXXXX");
	CHECK(mkdtemp(dir) != NULL);
	char p[200];
	snprintf(p, sizeof p, "%s/zi/Australia", dir);
	char cmd[300];
	snprintf(cmd, sizeof cmd, "mkdir -p '%s'", p);
	CHECK(system(cmd) == 0);
	snprintf(p, sizeof p, "%s/zi/Australia/Sydney", dir);
	FILE *f = fopen(p, "w");
	CHECK(f != NULL);
	if (f) {
		fputs("TZif2....", f);
		fclose(f);
	}
}

static void drop_zone_dir(const char *dir) {
	char cmd[300];
	snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir);
	CHECK(system(cmd) == 0);
}

/* A saved zone that is no longer a zone falls back to the saved offset. */
static void test_clock_zone_fallback(void) {
	char dir[64], zi[100];
	const char *old = getenv("TZ");
	char *saved = old ? strdup(old) : NULL;
	make_zone_dir(dir);
	snprintf(zi, sizeof zi, "%s/zi", dir);
	setenv("R1_ZONEINFO", zi, 1);
	CHECK(prefs_load(dir));
	CHECK(prefs_set("clock.zone", "Mars/Base"));
	CHECK(prefs_set("clock.offset_min", "60"));
	clock_apply_saved();
	CHECK(strcmp(getenv("TZ"), "UTC-01:00") == 0);
	CHECK(prefs_set("clock.zone", "Australia/Sydney"));
	clock_apply_saved();
	CHECK(strcmp(getenv("TZ"), ":Australia/Sydney") == 0);
	unsetenv("R1_ZONEINFO");
	if (saved) setenv("TZ", saved, 1);
	else unsetenv("TZ");
	free(saved);
	tzset();
	CHECK(prefs_load("/proc/r1prefs-cannot-be-made/sub")); /* defaults again, nothing under the dropped dir */
	drop_zone_dir(dir);
}

static void test_clock_link_localtime(void) {
	char dir[64], zi[100], link[100], want[200], got[200];
	make_zone_dir(dir);
	snprintf(zi, sizeof zi, "%s/zi", dir);
	snprintf(link, sizeof link, "%s/localtime", dir);
	setenv("R1_ZONEINFO", zi, 1);
	setenv("R1_LOCALTIME", link, 1);
	CHECK(symlink("/nowhere", link) == 0); /* an old link is replaced */
	CHECK(clock_link_localtime("Australia/Sydney"));
	snprintf(want, sizeof want, "%s/Australia/Sydney", zi);
	ssize_t n = readlink(link, got, sizeof got - 1);
	CHECK(n > 0);
	if (n > 0) {
		got[n] = 0;
		CHECK(strcmp(got, want) == 0);
	}
	CHECK(!clock_link_localtime("Mars/Base"));
	unsetenv("R1_ZONEINFO");
	unsetenv("R1_LOCALTIME");
	drop_zone_dir(dir);
}

void run_clock_tests(void) {
	RUN(test_clock_tz_string);
	RUN(test_clock_offset_label);
	RUN(test_clock_format_hm);
	RUN(test_clock_days_in_month);
	RUN(test_clock_apply_tz);
	RUN(test_clock_set_local);
	RUN(test_clock_net_due);
	RUN(test_clock_zone_fallback);
	RUN(test_clock_link_localtime);
}
