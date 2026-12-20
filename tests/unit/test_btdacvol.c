#include "src/app/btdacvol.h"
#include "tests/unit/test.h"

static btdacvol_t synced(int raw) {
	btdacvol_t v;
	btdacvol_connected(&v, raw);
	btdacvol_sender(&v, raw);
	return v;
}

static void test_btdacvol_steps(void) {
	btdacvol_t v = synced(64);
	CHECK(btdacvol_step(&v, +1) == 71);
	CHECK(v.raw == 71);
	v = synced(64);
	CHECK(btdacvol_step(&v, -1) == 56);
	v = synced(127);
	CHECK(btdacvol_step(&v, +1) == 127);
	v = synced(0);
	CHECK(btdacvol_step(&v, -1) == 0);
	for (int i = 0; i < 16; i++)
		btdacvol_step(&v, +1);
	CHECK(v.raw == 127);
}

static void test_btdacvol_initial_volume(void) {
	btdacvol_t v;
	btdacvol_connected(&v, -1);
	CHECK(v.raw == 64);
	btdacvol_connected(&v, 87);
	CHECK(v.raw == 87);
	btdacvol_connected(&v, 200);
	CHECK(v.raw == 127);
	btdacvol_sender(&v, -2);
	CHECK(v.raw == 0);
	btdacvol_sender(&v, 200);
	CHECK(v.raw == 127);
	btdacvol_sender(&v, 90);
	CHECK(v.raw == 90);
}

void run_btdacvol_tests(void) {
	RUN(test_btdacvol_steps);
	RUN(test_btdacvol_initial_volume);
}
