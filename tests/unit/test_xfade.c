#include <math.h>
#include <stdint.h>
#include <stdlib.h>

#include "src/engine/xfade.h"
#include "test.h"

static xfade_ask_t ask(void) {
	return (xfade_ask_t){.setting_ms = 6000, .speed_x100 = 100, .out_path = "M/A/1.flac", .in_path = "M/B/1.flac",
		.out_rate = 44100, .in_rate = 44100, .out_channels = 2, .in_channels = 2,
		.out_frames = 44100 * 200, .in_frames = 44100 * 200};
}
static void test_plain_fade_is_the_setting(void) { xfade_ask_t a = ask(); CHECK(xfade_frames(&a) == 6 * 44100); }
static void test_no_fade(void) {
	xfade_ask_t a;
	a = ask(); a.setting_ms = 0;            CHECK(xfade_frames(&a) == 0);
	a = ask(); a.speed_x100 = 150;          CHECK(xfade_frames(&a) == 0);
	a = ask(); a.repeat_one = true;         CHECK(xfade_frames(&a) == 0);
	a = ask(); a.in_path = "M/A/2.flac";    CHECK(xfade_frames(&a) == 0);     /* same folder, in order */
	a = ask(); a.in_path = "M/A/2.flac"; a.shuffle = true; CHECK(xfade_frames(&a) == 6 * 44100);
	a = ask(); a.out_frames = 0;            CHECK(xfade_frames(&a) == 0);
	a = ask(); a.out_dsd = true;            CHECK(xfade_frames(&a) == 0);
	a = ask(); a.in_dsd = true;             CHECK(xfade_frames(&a) == 0);
	a = ask(); a.in_rate = 48000;           CHECK(xfade_frames(&a) == 0);
	a = ask(); a.in_channels = 6;           CHECK(xfade_frames(&a) == 0);
	a = ask(); a.out_frames = 44100 * 0.9;  CHECK(xfade_frames(&a) == 0);     /* half is 0.45 s < 0.5 s */
}
/* The album rule is for an album in order: one folder, shuffle off, the next track number (or names without one). */
static void test_album_order(void) {
	xfade_ask_t a;
	const uint64_t fade = 6 * 44100;
	a = ask(); a.out_path = "M/A/03 - x.m4a"; a.in_path = "M/A/04 - y.m4a"; CHECK(xfade_frames(&a) == 0);
	a = ask(); a.out_path = "M/A/9 - x.m4a";  a.in_path = "M/A/10 - y.m4a"; CHECK(xfade_frames(&a) == 0);
	a = ask(); a.out_path = "M/A/x.m4a";      a.in_path = "M/A/y.m4a";      CHECK(xfade_frames(&a) == 0);
	a = ask(); a.out_path = "M/A/03 - x.m4a"; a.in_path = "M/A/y.m4a";      CHECK(xfade_frames(&a) == 0);
	a = ask(); a.out_path = "M/A/03 - x.m4a"; a.in_path = "M/A/06 - y.m4a"; CHECK(xfade_frames(&a) == fade);
	a = ask(); a.out_path = "M/A/14 - x.m4a"; a.in_path = "M/A/04 - y.m4a"; CHECK(xfade_frames(&a) == fade);
	a = ask(); a.out_path = "M/A/04 - x.m4a"; a.in_path = "M/A/03 - y.m4a"; CHECK(xfade_frames(&a) == fade);
	a = ask(); a.out_path = "M/A/03 - x.m4a"; a.in_path = "M/B/04 - y.m4a"; CHECK(xfade_frames(&a) == fade);
}
static void test_clamps(void) {
	xfade_ask_t a;
	a = ask(); a.setting_ms = 20000;        CHECK(xfade_frames(&a) == 12 * 44100);
	a = ask(); a.out_frames = 44100 * 4;    CHECK(xfade_frames(&a) == 2 * 44100);
	a = ask(); a.in_frames = 44100 * 3;     CHECK(xfade_frames(&a) == 44100 * 3 / 2);
	a = ask(); a.in_frames = 0;             CHECK(xfade_frames(&a) == 6 * 44100);  /* unknown: no clamp */
	a = ask(); a.in_rate = 0; a.in_channels = 0; a.in_dsd = true; CHECK(xfade_frames(&a) == 6 * 44100); /* first look */
}
static void test_gains(void) {
	/* ends, monotonic, equal power within 2^-20 */
	int32_t f, i, pf = INT32_MAX, pi = 0;
	xfade_gains(0, 1000, &f, &i); CHECK(f == INT32_MAX && i == 0);
	xfade_gains(1000, 1000, &f, &i); CHECK(f == 0 && i == INT32_MAX);
	for (uint64_t k = 0; k <= 1000; k++) {
		xfade_gains(k, 1000, &f, &i);
		CHECK(f <= pf && i >= pi);
		double p = ((double)f * f + (double)i * i) / ((double)INT32_MAX * INT32_MAX);
		CHECK(fabs(p - 1.0) < 1.0 / (1 << 20));
		pf = f; pi = i;
	}
}
static void test_mix_saturates(void) {
	int32_t dst[4] = {INT32_MAX, INT32_MIN, 1 << 30, 0}, fade[4] = {INT32_MAX, INT32_MIN, 1 << 30, 0};
	xfade_mix(dst, fade, 2, 500, 1000);        /* the middle: both at ~0.707, sums past the rails */
	CHECK(dst[0] == INT32_MAX && dst[1] == INT32_MIN);
	CHECK(dst[2] > (1 << 30) && dst[2] < INT32_MAX); /* 2 x 0.707 x 2^30 */
}

/* A chunk starting at k0 > 0 is mixed with the gains of frames k0 + i (as the engine mixes a fade chunk by chunk),
 * within 2 LSB of the Q31 gain applied; a chunk running past the fade's end takes (0, INT32_MAX) there. A full-scale
 * fading left channel and a full-scale incoming right one read each gain back. */
static void test_mix_from_k0_follows_gains(void) {
	enum { N = 4096 };
	static const uint64_t cases[][2] = {{100003, 6 * 44100}, {6 * 44100 - 1000, 6 * 44100}, {7, 12 * 384000}};
	static int32_t dst[2 * N], fade[2 * N];
	for (size_t c = 0; c < sizeof cases / sizeof *cases; c++) {
		uint64_t k0 = cases[c][0], total = cases[c][1];
		for (long i = 0; i < N; i++) {
			fade[2 * i] = INT32_MAX, fade[2 * i + 1] = 0;
			dst[2 * i] = 0, dst[2 * i + 1] = INT32_MAX;
		}
		xfade_mix(dst, fade, N, k0, total);
		bool near = true;
		for (long i = 0; i < N; i++) {
			int32_t gf, gi;
			xfade_gains(k0 + (uint64_t)i, total, &gf, &gi);
			int64_t wf = ((int64_t)INT32_MAX * gf) >> 31, wi = ((int64_t)INT32_MAX * gi) >> 31;
			if (llabs(dst[2 * i] - wf) > 2 || llabs(dst[2 * i + 1] - wi) > 2) near = false;
		}
		CHECK(near);
	}
}

void run_xfade_tests(void) {
	RUN(test_plain_fade_is_the_setting);
	RUN(test_no_fade);
	RUN(test_album_order);
	RUN(test_clamps);
	RUN(test_gains);
	RUN(test_mix_saturates);
	RUN(test_mix_from_k0_follows_gains);
}
