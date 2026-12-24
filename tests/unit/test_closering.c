/* The ring that goes round while koto closes, drawn into a page of its own. */
#include <stdlib.h>
#include <string.h>

#include "src/ui/closering.h"
#include "test.h"

#define W 480
#define H 800
#define CX 240
#define CY 354
#define R 100
#define LINE 8

static uint16_t *page;

/* The pixel d from the centre, up (0), right (1), down (2) or left (3). */
static uint16_t at(int dir, int d) {
	static const int dx[] = {0, 1, 0, -1}, dy[] = {-1, 0, 1, 0};
	return page[(CY + dy[dir] * d) * W + CX + dx[dir] * d];
}

static void test_level(void) {
	CHECK(closering_level(0, 0) == 255 && closering_level(900, 0) == 255); /* the power page's full ring first */
	CHECK(closering_level(0, CLOSERING_OPEN_MS) == 255);
	CHECK(closering_level(900, CLOSERING_OPEN_MS) == CLOSERING_TRACK);
	for (int b = 1; b < 1020; b++) CHECK(closering_level(b, 5000) <= closering_level(b - 1, 5000));
	for (int b = 0; b < 1024; b++) CHECK(closering_level(b, 200) >= CLOSERING_TRACK && closering_level(b, 200) <= 255);
}

static void test_draw(void) {
	page = malloc(W * H * 2);
	memset(page, 0x55, W * H * 2);
	CHECK(closering_init(CX, CY, R, LINE, 0xFF0000));
	int mid = R - LINE / 2;
	closering_draw(page, W, 0);
	for (int dir = 0; dir < 4; dir++) {
		CHECK(at(dir, mid) == 0xF800);
		CHECK(at(dir, R - LINE - 5) == 0x5555 && at(dir, R + 4) == 0x5555); /* only the ring's own band */
	}
	CHECK(at(1, R + 1) == 0 && at(1, R - LINE - 2) == 0); /* cleared either side of the line */
	/* The head goes clockwise: at the right a quarter of a turn on, the top behind it, the bottom not reached. */
	uint32_t t = CLOSERING_TURN_MS * 4;
	closering_draw(page, W, t + CLOSERING_TURN_MS * 26 / 100);
	CHECK(at(1, mid) > at(0, mid) && at(0, mid) > at(2, mid));
	closering_draw(page, W, t + CLOSERING_TURN_MS * 51 / 100);
	CHECK(at(2, mid) > at(1, mid) && at(1, mid) > at(3, mid));
	free(page);
}

void run_closering_tests(void) {
	RUN(test_level);
	RUN(test_draw);
}
