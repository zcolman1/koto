#include "src/ui/nighttint.h"

#include <stdlib.h>
#include <string.h>

#include "lvgl.h"

/* The strength a warmth gives, in hundredths: warmth 1 is 25, warmth 100 is 150, linear between (the first range,
 * 1..100 to 1..100, started too warm and ended too mild). G loses G_LOSS and B B_LOSS ten-thousandths of the scale per
 * strength step: warmth 1 scales G by 0.945 and B by 0.87, warmth 100 G by 0.67 and B by 0.22. */
#define STRENGTH_LO 2500
#define STRENGTH_HI 15000
#define G_LOSS 22
#define B_LOSS 52

/* G's and B's scales at a warmth, in ten-thousandths. */
static void scales(int warmth, int *gs, int *bs) {
	if (warmth < 0) warmth = 0;
	if (warmth > 100) warmth = 100;
	int strength = warmth ? STRENGTH_LO + (warmth - 1) * (STRENGTH_HI - STRENGTH_LO) / 99 : 0;
	*gs = 10000 - G_LOSS * strength / 100;
	*bs = 10000 - B_LOSS * strength / 100;
}

void nighttint_build(nighttint_t *t, int warmth) {
	if (warmth < 0) warmth = 0;
	if (warmth > 100) warmth = 100;
	int gs, bs;
	scales(warmth, &gs, &bs);
	for (int i = 0; i < 64; i++) t->g[i] = (uint8_t)((i * gs + 5000) / 10000);
	for (int i = 0; i < 32; i++) t->b[i] = (uint8_t)((i * bs + 5000) / 10000);
	for (int i = 0; i < 2048; i++) t->gb[i] = (uint16_t)((t->g[i >> 5] << 5) | t->b[i & 31]);
	t->identity = warmth == 0;
}

/* R stays as it is (bits 15..11), so only G and B go through their tables. */
static inline uint16_t tint1(const nighttint_t *t, uint16_t p) {
	return (uint16_t)((p & 0xF800) | t->gb[p & 0x7FF]);
}

static inline uint32_t tint2(const nighttint_t *t, uint32_t w) {
	return (w & 0xF800F800u) | t->gb[w & 0x7FF] | ((uint32_t)t->gb[(w >> 16) & 0x7FF] << 16);
}

/* Two pixels a word, four words a turn (on the R1 a full page takes about 3.2 ms this way, 7.4 ms a pixel at a
 * time); an odd first pixel and the tail go one at a time. */
void nighttint_apply(const nighttint_t *t, uint16_t *px, int32_t stride_px, int32_t w, int32_t h) {
	if (t->identity) return;
	for (int32_t y = 0; y < h; y++) {
		uint16_t *row = px + (int64_t)y * stride_px;
		int32_t x = 0;
		if (((uintptr_t)row & 2) && w > 0) row[x++] = tint1(t, row[0]);
		uint32_t *wd = (uint32_t *)(void *)(row + x);
		int32_t words = (w - x) / 2, k = 0;
		for (; k + 4 <= words; k += 4) {
			uint32_t a = wd[k], b = wd[k + 1], c = wd[k + 2], d = wd[k + 3];
			wd[k] = tint2(t, a);
			wd[k + 1] = tint2(t, b);
			wd[k + 2] = tint2(t, c);
			wd[k + 3] = tint2(t, d);
		}
		for (; k < words; k++) wd[k] = tint2(t, wd[k]);
		for (x += 2 * words; x < w; x++) row[x] = tint1(t, row[x]);
	}
}

/* The source table (colours as made) and the flush's; one of the two is always the identity. */
static nighttint_t src, flush;
static int src_warmth, flush_warmth;
static bool built;
static int mode = -1; /* -1: R1_NIGHT_FLUSH not read yet; 1: the flush tints */

static void ensure(void) {
	if (mode < 0) {
		const char *e = getenv("R1_NIGHT_FLUSH");
		mode = e && strcmp(e, "1") == 0;
	}
	if (!built) {
		nighttint_build(&src, src_warmth);
		nighttint_build(&flush, flush_warmth);
		built = true;
	}
}

const nighttint_t *nighttint_current(void) {
	ensure();
	return &flush;
}

int nighttint_warmth(void) {
	ensure();
	return src_warmth;
}

void nighttint_set(int warmth) {
	ensure();
	if (warmth < 0) warmth = 0;
	if (warmth > 100) warmth = 100;
	int s = mode ? 0 : warmth, f = mode ? warmth : 0;
	if (s != src_warmth) nighttint_build(&src, src_warmth = s);
	if (f != flush_warmth) {
		nighttint_build(&flush, flush_warmth = f);
		/* The flush tints only what is drawn again, so the whole frame is drawn again under the new table. */
		if (lv_display_get_default()) {
			lv_obj_invalidate(lv_screen_active());
			lv_obj_invalidate(lv_layer_top());
		}
	}
}

void nighttint_flush_mode_for_test(bool on) {
	ensure();
	nighttint_set(0);
	mode = on;
}

uint16_t nighttint_px(uint32_t rgb) {
	ensure();
	return tint1(&src, lv_color_to_u16(lv_color_hex(rgb)));
}

uint32_t nighttint_rgb(uint32_t rgb) {
	ensure();
	if (src.identity) return rgb & 0xFFFFFF; /* night off (or the flush's): the colour exactly as before */
	uint16_t p = nighttint_px(rgb);
	uint32_t r = p >> 11, g = (p >> 5) & 63, b = p & 31;
	return (r << 3 | r >> 2) << 16 | (g << 2 | g >> 4) << 8 | (b << 3 | b >> 2);
}

lv_color_t nighttint_color(uint32_t rgb) {
	return lv_color_hex(nighttint_rgb(rgb));
}

void nighttint_buf(uint16_t *px, int32_t stride_px, int32_t w, int32_t h) {
	ensure();
	nighttint_apply(&src, px, stride_px, w, h);
}

void nighttint_scales(uint32_t scale[3]) {
	ensure();
	int gs, bs;
	scales(src_warmth, &gs, &bs);
	scale[0] = 4096;
	scale[1] = (uint32_t)(gs * 4096 + 5000) / 10000;
	scale[2] = (uint32_t)(bs * 4096 + 5000) / 10000;
}
