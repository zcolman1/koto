#include <string.h>
#include <time.h>
#include <unistd.h>

#include "src/tools/evrate_count.h"
#include "test.h"

static struct input_event ev(uint16_t type, uint16_t code) {
	struct input_event e;
	memset(&e, 0, sizeof e);
	e.type = type;
	e.code = code;
	return e;
}

static void test_evrate_only_syn_report_counts(void) {
	struct input_event report = ev(EV_SYN, SYN_REPORT);
	struct input_event mt = ev(EV_SYN, SYN_MT_REPORT);
	struct input_event abs = ev(EV_ABS, SYN_REPORT); /* code 0 on a different type */
	struct input_event key = ev(EV_KEY, BTN_TOUCH);
	CHECK(evrate_is_report(&report));
	CHECK(!evrate_is_report(&mt));
	CHECK(!evrate_is_report(&abs));
	CHECK(!evrate_is_report(&key));
}

static void test_evrate_counts_per_second(void) {
	evrate_t e = {0};
	struct input_event report = ev(EV_SYN, SYN_REPORT);
	struct input_event abs = ev(EV_ABS, ABS_X);
	for (int t = 0; t < 1000; t += 10) {
		evrate_feed(&e, &abs, t);
		evrate_feed(&e, &report, t); /* 100 reports in second 0 */
	}
	for (int t = 1000; t < 2000; t += 20) evrate_feed(&e, &report, t); /* 50 in second 1 */
	CHECK(evrate_second(&e, 1000) == 100);
	/* an event just after the tick (jitter) must not shift later windows */
	evrate_feed(&e, &report, 1003);
	CHECK(evrate_second(&e, 2000) == 51);
	/* nothing in second 2 and 3 */
	CHECK(evrate_second(&e, 3000) == 0);
	CHECK(evrate_second(&e, 4000) == 0);
}

static void test_evrate_idle_start_reads_zero(void) {
	evrate_t e = {0};
	CHECK(evrate_second(&e, 1000) == 0);
	CHECK(evrate_second(&e, 2000) == 0);
}

static int64_t mono_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* Reading loop on a pipe: five reports among other events, writer left open. */
static void test_evrate_run_reads_a_pipe(void) {
	int p[2];
	CHECK(pipe(p) == 0);
	struct input_event evs[8] = {
		ev(EV_ABS, ABS_X),   ev(EV_SYN, SYN_REPORT), ev(EV_SYN, SYN_REPORT),
		ev(EV_KEY, BTN_TOUCH), ev(EV_SYN, SYN_REPORT), ev(EV_SYN, SYN_REPORT),
		ev(EV_ABS, ABS_Y),   ev(EV_SYN, SYN_REPORT),
	};
	CHECK(write(p[1], evs, sizeof evs) == (ssize_t)sizeof evs);

	char buf[128] = {0};
	FILE *out = fmemopen(buf, sizeof buf, "w");
	CHECK(out != NULL);
	int64_t t0 = mono_ms();
	int rc = evrate_run(p[0], 1, mono_ms, out);
	int64_t took = mono_ms() - t0;
	fclose(out);
	CHECK(rc == 0);
	CHECK(strcmp(buf, "reports=5\n") == 0);
	CHECK(took >= 990 && took < 1500); /* waited for the tick, did not spin to a deadline early */
	close(p[0]);
	close(p[1]);
}

static void test_evrate_run_fails_on_eof(void) {
	int p[2];
	CHECK(pipe(p) == 0);
	close(p[1]);
	char buf[64] = {0};
	FILE *out = fmemopen(buf, sizeof buf, "w");
	CHECK(evrate_run(p[0], 3, mono_ms, out) == -1);
	fclose(out);
	close(p[0]);
}

void run_evrate_tests(void) {
	RUN(test_evrate_only_syn_report_counts);
	RUN(test_evrate_counts_per_second);
	RUN(test_evrate_idle_start_reads_zero);
	RUN(test_evrate_run_reads_a_pipe);
	RUN(test_evrate_run_fails_on_eof);
}
