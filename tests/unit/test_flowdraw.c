#include <stdint.h>
#include <stdlib.h>

#include "src/ui/flowdraw.h"
#include "tests/unit/test.h"

#define N (2 * FLOW_REACH + 1)
#define HIT_Y (FLOW_CENTRE_Y - 28) /* a little above the middle: the centred cover, or one coming in from above */

/* Every place a drag, a fling or a pull past an end can draw: inside the stage (the sanitizers watch the textures and
 * the stage), every pixel written, and what is in front near the middle is what a tap there hits. */
static void test_flowdraw_every_place(void) {
	const int size = FLOW_W * FLOW_H;
	uint16_t *src = malloc(FLOW_COVER * FLOW_COVER * sizeof *src);
	uint16_t *mem = malloc(flow_tex_bytes(FLOW_COVER)), *dst = malloc((size_t)size * sizeof *dst);
	CHECK(src && mem && dst);
	if (src && mem && dst) {
		for (int i = 0; i < FLOW_COVER * FLOW_COVER; i++) src[i] = 0xF800;
		flow_tex_t whole, flat;
		uint16_t blue = 0x001F;
		flow_tex_make(&whole, src, FLOW_COVER, mem);
		flow_tex_flat(&flat, &blue);
		for (int step = -100; step <= 100; step++) {
			float off = (float)step / 100;
			flow_card_t card[N] = {0};
			for (int i = 0; i < N; i++) {
				card[i].p = (float)(i - FLOW_REACH) + off;
				card[i].tex = i % 2 ? &flat : &whole;
			}
			for (int i = 0; i < size; i++) dst[i] = 0xABCD; /* no colour the draw makes */
			flow_draw(dst, card, N, 0);
			int left = 0;
			for (int i = 0; i < size; i++) left += dst[i] == 0xABCD;
			CHECK(left == 0);
			int hit = flow_hit(card, N, FLOW_W / 2, HIT_Y);
			CHECK(hit >= 0);
			if (hit < 0) continue;
			uint16_t mid = dst[HIT_Y * FLOW_W + FLOW_W / 2];
			CHECK(hit % 2 ? (mid & 0xF800) == 0 : (mid & 0x001F) == 0);
		}
		CHECK(flow_hit(NULL, 0, FLOW_W / 2, HIT_Y) < 0);
	}
	free(src);
	free(mem);
	free(dst);
}

static void test_flowdraw_rounded_corners(void) {
	const int size = FLOW_W * FLOW_H;
	uint16_t *src = malloc(FLOW_COVER * FLOW_COVER * sizeof *src);
	uint16_t *mem = malloc(flow_tex_bytes(FLOW_COVER)), *dst = malloc((size_t)size * sizeof *dst);
	CHECK(src && mem && dst);
	if (src && mem && dst) {
		for (int i = 0; i < FLOW_COVER * FLOW_COVER; i++) src[i] = 0xF800; /* red */
		flow_tex_t whole;
		flow_tex_make(&whole, src, FLOW_COVER, mem);
		flow_card_t card = {.tex = &whole, .p = 0};
		uint16_t bg = 0x07E0; /* green */
		flow_draw(dst, &card, 1, bg);
		int x0 = (FLOW_W - FLOW_COVER) / 2, y0 = FLOW_CENTRE_Y - FLOW_COVER / 2;
		/* Extreme corner pixel is clipped to pure bg; interior pixel is pure cover red. */
		CHECK(dst[y0 * FLOW_W + x0] == bg);
		CHECK(dst[(y0 + FLOW_COVER - 1) * FLOW_W + (x0 + FLOW_COVER - 1)] == bg);
		CHECK(dst[(y0 + 16) * FLOW_W + (x0 + 16)] == 0xF800);
	}
	free(src);
	free(mem);
	free(dst);
}

/* Alternating rows reveal a whole-pixel jump even when the sharpest texture is already loaded.
 * Follow the last few pixels of a coast in either direction, including its snap from 0.005 to rest. */
static void test_flowdraw_landing(void) {
	uint16_t *src = malloc((size_t)FLOW_COVER * FLOW_COVER * sizeof *src);
	uint16_t *mem = malloc(flow_tex_bytes(FLOW_COVER)), *dst = malloc((size_t)FLOW_W * FLOW_H * sizeof *dst);
	CHECK(src && mem && dst);
	if (src && mem && dst) {
		for (int i = 0; i < FLOW_COVER * FLOW_COVER; i++) src[i] = (i / FLOW_COVER) % 2 ? 0xffff : 0;
		flow_tex_t tex;
		flow_tex_make(&tex, src, FLOW_COVER, mem);
		flow_card_t card = {.tex = &tex};
		flow_draw(dst, &card, 1, 0);
		CHECK(dst[FLOW_CENTRE_Y * FLOW_W + FLOW_W / 2] == 0);
		CHECK(dst[(FLOW_CENTRE_Y + 1) * FLOW_W + FLOW_W / 2] == 0xffff);
		for (int dir = -1; dir <= 1; dir += 2) {
			int prev = 0;
			for (int i = 60; i >= 20; i--) {
				card.p = dir * i / 4000.0f;
				flow_draw(dst, &card, 1, 0);
				int green = (dst[FLOW_CENTRE_Y * FLOW_W + FLOW_W / 2] >> 5) & 63;
				if (i < 60) CHECK(abs(green - prev) <= 10);
				if (i == 20) CHECK(green <= 4);
				prev = green;
			}
		}
	}
	free(dst);
	free(mem);
	free(src);
}

/* A solid cover moving through centre should change brightness in small, monotone steps even on RGB565. */
static void test_flowdraw_light(void) {
	uint16_t *dst = malloc((size_t)FLOW_W * FLOW_H * sizeof *dst);
	CHECK(dst);
	if (!dst) return;
	for (int dark = 0; dark <= 1; dark++) {
		uint16_t colour = dark ? 0xffff : 0, bg = dark ? 0 : 0xffff;
		flow_tex_t tex;
		flow_tex_flat(&tex, &colour);
		int prev = 0;
		for (int i = 0; i <= 128; i++) {
			flow_card_t card = {.tex = &tex, .p = i / 256.0f};
			flow_draw(dst, &card, 1, bg);
			int dim = 0;
			for (int y = FLOW_CENTRE_Y; y < FLOW_CENTRE_Y + 4; y++)
				for (int x = FLOW_W / 2; x < FLOW_W / 2 + 4; x++) {
					uint16_t px = dst[y * FLOW_W + x];
					if (!i) CHECK(px == colour);
					dim += ((px ^ colour) >> 5) & 63;
				}
			CHECK(dim >= prev && dim - prev <= 4); /* at most 1/4 green level on average */
			prev = dim;
		}
		/* At halfway, half of the original 8/32 or 4/32 side fade, truncated to RGB565. */
		CHECK(prev == (dark ? 63 - 63 * 28 / 32 : 63 * 2 / 32) * 16);
	}
	free(dst);
}

/* Just either side of halfway, the two tilted covers meet in the middle. Neither takes the whole overlap. */
static void test_flowdraw_crossing(void) {
	uint16_t *dst = malloc((size_t)FLOW_W * FLOW_H * sizeof *dst);
	CHECK(dst);
	if (!dst) return;
	uint16_t red = 0xf800, blue = 0x001f;
	flow_tex_t top, bottom;
	flow_tex_flat(&top, &red);
	flow_tex_flat(&bottom, &blue);
	for (int side = -1; side <= 1; side++) {
		float pos = 0.5f + side * 0.0001f;
		flow_card_t cards[] = {{.tex = &top, .p = -pos}, {.tex = &bottom, .p = 1 - pos}};
		flow_draw(dst, cards, 2, 0);
		for (int i = 0; i < 2; i++) {
			int y = FLOW_CENTRE_Y + (i ? 5 : -5);
			CHECK(dst[y * FLOW_W + FLOW_W / 2] & (i ? blue : red));
			CHECK(flow_hit(cards, 2, FLOW_W / 2, y) == i);
		}
	}
	free(dst);
}

/* Each of Cover Flow's layouts: with and without the mini player's place (coverflow.c), then back to the first. */
static const int layout[][2] = {{504, 340}, {570, 384}};

static void test_flowdraw_layouts(void) {
	for (size_t k = 0; k < sizeof layout / sizeof *layout; k++) {
		flow_set_layout(layout[k][0], layout[k][1]);
		CHECK(FLOW_H == layout[k][0] && FLOW_COVER == layout[k][1]);
		test_flowdraw_every_place();
		test_flowdraw_rounded_corners();
		test_flowdraw_landing();
		test_flowdraw_light();
		test_flowdraw_crossing();
	}
	flow_set_layout(FLOW_H_MAX + 4, 340); /* past the largest: kept as it was */
	flow_set_layout(504, 342);             /* not a multiple of 4 */
	CHECK(FLOW_H == 570 && FLOW_COVER == 384);
	flow_set_layout(504, 340);
}

void run_flowdraw_tests(void) {
	RUN(test_flowdraw_layouts);
}
