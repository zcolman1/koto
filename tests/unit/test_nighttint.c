#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "lvgl.h"
#include "src/ui/nighttint.h"
#include "tests/unit/test.h"

#define PW 480
#define PH 800

static void test_tint_identity(void) {
	nighttint_t t;
	nighttint_build(&t, 0);
	CHECK(t.identity);
	static uint16_t all[65536], ref[65536];
	for (int i = 0; i < 65536; i++) all[i] = ref[i] = (uint16_t)i;
	nighttint_apply(&t, all, 256, 256, 256);
	CHECK(memcmp(all, ref, sizeof all) == 0);
}

static void test_tint_red_untouched(void) {
	nighttint_t t;
	nighttint_build(&t, 100);
	CHECK(!t.identity);
	static uint16_t all[65536];
	for (int i = 0; i < 65536; i++) all[i] = (uint16_t)i;
	nighttint_apply(&t, all, 256, 256, 256);
	int bad = 0;
	for (int i = 0; i < 65536; i++)
		if ((all[i] >> 11) != (i >> 11)) bad++;
	CHECK(bad == 0);
}

/* White at the range's two ends: warmth 1 is the first range's 25 (G x0.945, B x0.87), warmth 100 its 150 (G x0.67,
 * B x0.22). */
static void test_tint_white_warms(void) {
	static const struct { int warmth, g, b; } want[] = {{1, 60, 27}, {100, 42, 7}};
	for (size_t i = 0; i < sizeof want / sizeof *want; i++) {
		nighttint_t t;
		nighttint_build(&t, want[i].warmth);
		uint16_t px = 0xFFFF;
		nighttint_apply(&t, &px, 1, 1, 1);
		CHECK(((px >> 5) & 63) == want[i].g);
		CHECK((px & 31) == want[i].b);
		CHECK((px >> 11) == 31);
	}
}

static void test_tint_monotonic(void) {
	int pg = 63, pb = 31;
	for (int w = 0; w <= 100; w++) {
		nighttint_t t;
		nighttint_build(&t, w);
		uint16_t px = 0xFFFF;
		nighttint_apply(&t, &px, 1, 1, 1);
		int g = (px >> 5) & 63, b = px & 31;
		CHECK(g <= pg);
		CHECK(b <= pb);
		pg = g;
		pb = b;
	}
}

/* Direct mode: two pages; LVGL copies the areas it did not redraw from the other page (already tinted) and
 * draws the redrawn ones fresh, so each pixel must be tinted exactly once. */
static void test_tint_flush_areas(void) {
	nighttint_t t;
	nighttint_build(&t, 70);
	uint16_t *src = malloc(PW * PH * 2), *a = malloc(PW * PH * 2), *b = malloc(PW * PH * 2), *once = malloc(PW * PH * 2);
	for (int i = 0; i < PW * PH; i++) src[i] = (uint16_t)(i * 2654435761u >> 16);
	memcpy(once, src, PW * PH * 2);
	nighttint_apply(&t, once, PW, PW, PH);
	/* Frame 1: page A drawn whole, tinted whole. */
	memcpy(a, src, PW * PH * 2);
	nighttint_apply(&t, a, PW, PW, PH);
	/* Frame 2: page B takes A's pixels for the area not redrawn, redraws rows 0-399, tints only those. */
	memcpy(b, a, PW * PH * 2);
	memcpy(b, src, (size_t)PW * 400 * 2);
	nighttint_apply(&t, b, PW, PW, 400);
	CHECK(memcmp(b, once, PW * PH * 2) == 0);
	/* A sub-rectangle (stride apart from width) touches nothing outside it. */
	memcpy(b, src, PW * PH * 2);
	nighttint_apply(&t, b + 10 * PW + 20, PW, 30, 5);
	CHECK(b[9 * PW + 20] == src[9 * PW + 20]);
	CHECK(b[10 * PW + 19] == src[10 * PW + 19]);
	CHECK(b[10 * PW + 50] == src[10 * PW + 50]);
	CHECK(b[14 * PW + 49] == once[14 * PW + 49]);
	CHECK(b[15 * PW + 20] == src[15 * PW + 20]);
	free(src);
	free(a);
	free(b);
	free(once);
}

/* The word-wise loop against the tables pixel by pixel: odd starts, odd widths, tails shorter than a turn. */
static void test_tint_alignment(void) {
	nighttint_t t;
	nighttint_build(&t, 70);
	enum { S = 37, H = 3 };
	static uint16_t buf[S * H + 1], ref[S * H + 1];
	const int32_t starts[] = {0, 1, 2, 3}, widths[] = {0, 1, 2, 3, 7, 8, 9, 17, 33};
	for (size_t si = 0; si < sizeof starts / sizeof starts[0]; si++)
		for (size_t wi = 0; wi < sizeof widths / sizeof widths[0]; wi++) {
			int32_t x0 = starts[si], w = widths[wi];
			for (int i = 0; i < S * H + 1; i++) buf[i] = ref[i] = (uint16_t)(i * 2654435761u >> 7);
			nighttint_apply(&t, buf + x0, S, w, H);
			for (int y = 0; y < H; y++)
				for (int x = x0; x < x0 + w; x++) {
					uint16_t p = ref[y * S + x];
					ref[y * S + x] = (uint16_t)((p & 0xF800) | (t.g[(p >> 5) & 63] << 5) | t.b[p & 31]);
				}
			CHECK(memcmp(buf, ref, sizeof buf) == 0);
		}
}

/* The source table (colours as they are made) gives what the flush's table gives the same colour; the flush
 * table is the identity then. Under R1_NIGHT_FLUSH the two swap. */
static void test_tint_source_matches_table(void) {
	static const uint32_t rgbs[] = {0xFFFFFF, 0x000000, 0x1C1C1E, 0x8E8EFF, 0xFF453A, 0x30D158, 0x7F7F7F, 0x123456};
	static const int warmths[] = {0, 1, 50, 100};
	nighttint_flush_mode_for_test(false);
	for (size_t wi = 0; wi < sizeof warmths / sizeof *warmths; wi++) {
		nighttint_t t;
		nighttint_build(&t, warmths[wi]);
		nighttint_set(warmths[wi]);
		CHECK(nighttint_warmth() == warmths[wi]);
		CHECK(nighttint_current()->identity); /* the flush does nothing */
		for (size_t i = 0; i < sizeof rgbs / sizeof *rgbs; i++) {
			uint16_t raw = lv_color_to_u16(lv_color_hex(rgbs[i])), want = raw;
			nighttint_apply(&t, &want, 1, 1, 1);
			CHECK(nighttint_px(rgbs[i]) == want);
			CHECK(lv_color_to_u16(nighttint_color(rgbs[i])) == want);
			uint16_t b = raw;
			nighttint_buf(&b, 1, 1, 1);
			CHECK(b == want);
			if (warmths[wi] == 0) CHECK(nighttint_rgb(rgbs[i]) == rgbs[i]); /* off: the colour exactly as given */
		}
	}
	nighttint_flush_mode_for_test(true);
	nighttint_set(100);
	CHECK(nighttint_warmth() == 0 && !nighttint_current()->identity);
	CHECK(nighttint_px(0xFFFFFF) == 0xFFFF);
	CHECK(nighttint_rgb(0x1C1C1E) == 0x1C1C1E); /* sources as before: not even rounded to 565 */
	nighttint_flush_mode_for_test(false);
	nighttint_set(0);
}

void run_nighttint_tests(void) {
	RUN(test_tint_identity);
	RUN(test_tint_red_untouched);
	RUN(test_tint_white_warms);
	RUN(test_tint_monotonic);
	RUN(test_tint_flush_areas);
	RUN(test_tint_alignment);
	RUN(test_tint_source_matches_table);
}
