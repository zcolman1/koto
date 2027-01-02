#include "src/app/keyrepeat.h"
#include "src/core/volstep.h"
#include "tests/unit/test.h"

static void test_keyrepeat_timing(void) {
	keyrepeat_t r = {0};
	CHECK(keyrepeat_deadline(&r) == UINT64_MAX);
	keyrepeat_press(&r, KEY_ACT_VOL_UP, KEY_ACT_VOL_UP, 1000);
	CHECK(keyrepeat_deadline(&r) == 1000 + KEYREPEAT_DELAY_MS);
	CHECK(keyrepeat_take(&r, 1000 + KEYREPEAT_DELAY_MS - 1) == KEY_ACT_NONE);
	CHECK(keyrepeat_take(&r, 1000 + KEYREPEAT_DELAY_MS) == KEY_ACT_VOL_UP);
	CHECK(keyrepeat_deadline(&r) == 1000 + KEYREPEAT_DELAY_MS + KEYREPEAT_EVERY_MS);
	CHECK(keyrepeat_take(&r, 1000 + KEYREPEAT_DELAY_MS + KEYREPEAT_EVERY_MS) == KEY_ACT_VOL_UP);
	keyrepeat_release(&r, KEY_ACT_VOL_UP);
	CHECK(keyrepeat_deadline(&r) == UINT64_MAX);
	CHECK(keyrepeat_take(&r, 5000) == KEY_ACT_NONE);
}

static void test_keyrepeat_late(void) {
	keyrepeat_t r = {0};
	keyrepeat_press(&r, KEY_ACT_VOL_UP, KEY_ACT_VOL_UP, 0);
	CHECK(keyrepeat_take(&r, 2000) == KEY_ACT_VOL_UP);
	CHECK(keyrepeat_deadline(&r) == 2000 + KEYREPEAT_EVERY_MS);
	CHECK(keyrepeat_take(&r, 2000) == KEY_ACT_NONE);
}

static void test_keyrepeat_other_key(void) {
	keyrepeat_t r = {0};
	keyrepeat_press(&r, KEY_ACT_VOL_UP, KEY_ACT_VOL_UP, 100);
	keyrepeat_press(&r, KEY_ACT_PLAYPAUSE, KEY_ACT_PLAYPAUSE, 200);
	CHECK(keyrepeat_deadline(&r) == UINT64_MAX);
	keyrepeat_press(&r, KEY_ACT_VOL_UP, KEY_ACT_VOL_UP, 300);
	keyrepeat_press(&r, KEY_ACT_VOL_DOWN, KEY_ACT_VOL_DOWN, 350);
	CHECK(keyrepeat_take(&r, 350 + KEYREPEAT_DELAY_MS) == KEY_ACT_VOL_DOWN);
	keyrepeat_release(&r, KEY_ACT_VOL_UP);
	CHECK(keyrepeat_deadline(&r) == 350 + KEYREPEAT_DELAY_MS + KEYREPEAT_EVERY_MS);
	keyrepeat_release(&r, KEY_ACT_VOL_DOWN);
	CHECK(keyrepeat_deadline(&r) == UINT64_MAX);
}

/* A button given another action: it is the button let go that ends the repeat. */
static void test_keyrepeat_remapped(void) {
	keyrepeat_t r = {0};
	keyrepeat_press(&r, KEY_ACT_NEXT, KEY_ACT_VOL_UP, 1000);
	keyrepeat_release(&r, KEY_ACT_VOL_UP);
	CHECK(keyrepeat_take(&r, 1000 + KEYREPEAT_DELAY_MS) == KEY_ACT_VOL_UP);
	keyrepeat_release(&r, KEY_ACT_NEXT);
	CHECK(keyrepeat_deadline(&r) == UINT64_MAX);
}

static void test_volstep(void) {
	CHECK(volstep_parse("1") == 1 && volstep_parse("2") == 2 && volstep_parse("3") == 3 && volstep_parse("5") == 5);
	CHECK(volstep_parse(NULL) == 1 && volstep_parse("") == 1 && volstep_parse("4") == 1 && volstep_parse("50") == 1 && volstep_parse("-5") == 1);
}

void run_keyrepeat_tests(void) {
	RUN(test_volstep);
	RUN(test_keyrepeat_timing);
	RUN(test_keyrepeat_late);
	RUN(test_keyrepeat_other_key);
	RUN(test_keyrepeat_remapped);
}
