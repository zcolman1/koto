#include "src/probe/ratemeter.h"
#include "test.h"

static void test_ratemeter_counts_last_full_second(void) {
	ratemeter_t r = {0};
	for (uint32_t t = 0; t < 1000; t += 10) ratemeter_add(&r, t); /* 100 events */
	ratemeter_add(&r, 1005);                                        /* closes the window */
	CHECK(ratemeter_rate(&r, 1005) == 100);
}

static void test_ratemeter_gap_resets_to_zero(void) {
	ratemeter_t r = {0};
	ratemeter_add(&r, 0);
	ratemeter_add(&r, 5000);
	CHECK(ratemeter_rate(&r, 5000) == 0); /* a window with no events in between */
}

static void test_ratemeter_decays_when_events_stop(void) {
	ratemeter_t r = {0};
	for (uint32_t t = 0; t < 1000; t += 10) ratemeter_add(&r, t);
	ratemeter_add(&r, 1005);
	CHECK(ratemeter_rate(&r, 1500) == 100); /* still within the next window */
	CHECK(ratemeter_rate(&r, 3100) == 0);   /* a whole second with no events */
}

void run_ratemeter_tests(void) {
	RUN(test_ratemeter_decays_when_events_stop);
	RUN(test_ratemeter_counts_last_full_second);
	RUN(test_ratemeter_gap_resets_to_zero);
}
