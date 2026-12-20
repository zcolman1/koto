#include "src/app/clicks.h"
#include "tests/unit/test.h"

static void test_clicks_one(void) {
	clicks_t c = {0};
	CHECK(clicks_deadline(&c) == UINT64_MAX);
	CHECK(clicks_take(&c, 1000) == KEY_ACT_NONE);
	clicks_press(&c, 1000);
	CHECK(clicks_deadline(&c) == 1300);
	CHECK(clicks_take(&c, 1299) == KEY_ACT_NONE);
	CHECK(clicks_deadline(&c) == 1300);
	CHECK(clicks_take(&c, 1300) == KEY_ACT_PLAYPAUSE);
	CHECK(clicks_deadline(&c) == UINT64_MAX);
	CHECK(clicks_take(&c, 2000) == KEY_ACT_NONE);
}

static void test_clicks_two(void) {
	clicks_t c = {0};
	clicks_press(&c, 1000);
	clicks_press(&c, 1200);
	CHECK(clicks_deadline(&c) == 1500);
	CHECK(clicks_take(&c, 1300) == KEY_ACT_NONE); /* the first's window was extended */
	CHECK(clicks_take(&c, 1500) == KEY_ACT_NEXT);
	CHECK(clicks_deadline(&c) == UINT64_MAX);
}

static void test_clicks_three(void) {
	clicks_t c = {0};
	clicks_press(&c, 1000);
	clicks_press(&c, 1200);
	clicks_press(&c, 1400);
	CHECK(clicks_take(&c, 1699) == KEY_ACT_NONE);
	CHECK(clicks_take(&c, 1700) == KEY_ACT_PREV);
	CHECK(clicks_deadline(&c) == UINT64_MAX);
}

static void test_clicks_five(void) {
	clicks_t c = {0};
	for (int i = 0; i < 5; i++)
		clicks_press(&c, 1000 + 200 * (uint64_t)i);
	CHECK(clicks_deadline(&c) == 2100);
	CHECK(clicks_take(&c, 2100) == KEY_ACT_PREV);
	/* Idle again: the next press starts a new count. */
	clicks_press(&c, 3000);
	CHECK(clicks_take(&c, 3300) == KEY_ACT_PLAYPAUSE);
}

static void test_clicks_cancel(void) {
	clicks_t c = {0};
	clicks_press(&c, 1000);
	clicks_press(&c, 1200);
	clicks_cancel(&c);
	CHECK(clicks_deadline(&c) == UINT64_MAX);
	CHECK(clicks_take(&c, 5000) == KEY_ACT_NONE);
}

void run_clicks_tests(void) {
	RUN(test_clicks_one);
	RUN(test_clicks_two);
	RUN(test_clicks_three);
	RUN(test_clicks_five);
	RUN(test_clicks_cancel);
}
