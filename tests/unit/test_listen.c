#include "src/app/listen.h"
#include "test.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

static void test_counts_playing_only(void) {
	listen_t l = {0};
	listen_kind_t k;
	listen_state(&l, false, LISTEN_MUSIC, 0);
	listen_state(&l, true, LISTEN_MUSIC, 1000);
	listen_state(&l, false, LISTEN_MUSIC, 31000);
	CHECK(listen_take(&l, 90000, &k) == 30000);
	CHECK(k == LISTEN_MUSIC);
	CHECK(listen_take(&l, 120000, &k) == 0); /* paused time adds nothing */
}

static void test_kind_change(void) {
	listen_t l = {0};
	listen_kind_t k = LISTEN_MUSIC;
	listen_state(&l, true, LISTEN_BOOK, 0);
	listen_state(&l, true, LISTEN_MUSIC, 10000);
	CHECK(listen_take(&l, 10000, &k) == 10000);
	CHECK(k == LISTEN_BOOK);
}

static void test_due_at_60s(void) {
	listen_t l = {0};
	listen_kind_t k;
	listen_state(&l, true, LISTEN_MUSIC, 0);
	CHECK(!listen_due(&l, 59999));
	CHECK(listen_due(&l, 60000));
	CHECK(listen_take(&l, 60000, &k) == 60000);
	CHECK(!listen_due(&l, 60000));
	CHECK(!listen_due(&l, 119999));
}

static void test_clock_back(void) {
	listen_t l = {0};
	listen_kind_t k;
	listen_state(&l, true, LISTEN_MUSIC, 5000);
	CHECK(listen_take(&l, 4000, &k) == 0);
}

static void test_days(void) {
	char d[11];
	setenv("TZ", "UTC", 1);
	tzset();
	listen_tomorrow(1767139200, d); /* 2025-12-31 */
	CHECK(strcmp(d, "2026-01-01") == 0);
	listen_day(1761782400, d);
	CHECK(strcmp(d, "2025-10-30") == 0);
	listen_week_start(1761782400, d); /* Thursday */
	CHECK(strcmp(d, "2025-10-27") == 0);
	listen_week_start(1761523200, d); /* Monday 2025-10-27 */
	CHECK(strcmp(d, "2025-10-27") == 0);
	listen_week_start(1762041600, d); /* Sunday 2025-11-02 */
	CHECK(strcmp(d, "2025-10-27") == 0);
	listen_week_start(1762300800, d); /* Wednesday 2025-11-05, a month on */
	CHECK(strcmp(d, "2025-11-03") == 0);
	listen_month_start(1761782400, d);
	CHECK(strcmp(d, "2025-10-01") == 0);
}

void run_listen_tests(void) {
	RUN(test_counts_playing_only);
	RUN(test_kind_change);
	RUN(test_due_at_60s);
	RUN(test_clock_back);
	RUN(test_days);
}
