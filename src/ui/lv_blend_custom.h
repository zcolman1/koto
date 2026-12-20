/* The R1's RGB565 blenders, in place of LVGL's: LV_DRAW_SW_ASM_CUSTOM_INCLUDE (lv_conf.h), used by
 * lv_draw_sw_blend_to_rgb565.c. Each fills in one of its hooks and gives the very pixels LVGL's own loop gives
 * (lv_color_16_16_mix), in fewer instructions.
 *
 * LVGL mixes in 32 steps, m = (alpha + 4) >> 3, on a pixel spread to 0x07E0F81F (green up, red and blue down, 5 free
 * bits over each), as (((fg - bg) * m) >> 5) + bg. That is the floor of (bg * (32 - m) + fg * m) / 32 in each channel:
 * m = 0 gives bg and m = 32 gives fg exactly, so neither needs a test of its own, and the same sum holds for two
 * pixels of one word, taken as two groups of three channels. */
#ifndef R1_UI_LV_BLEND_CUSTOM_H
#define R1_UI_LV_BLEND_CUSTOM_H

#include <stdint.h>
#include <string.h>

#include "src/draw/sw/blend/lv_draw_sw_blend_private.h"
#include "src/misc/lv_color.h"

#if LV_DRAW_SW_SUPPORT_RGB565_SWAPPED
#error "LVGL calls the RGB565 image hooks for byte-swapped sources too, which these do not swap"
#endif

#define R1_BLEND_SPREAD 0x07E0F81Fu /* one pixel spread; of two in a word: green 1, red 0, blue 0 */
#define R1_BLEND_REST 0x07C0F83Fu   /* of two in a word, shifted down by 5: red 1, blue 1, green 0 */

/* Two pixels or four mask bytes as one word (GCC: may alias the uint16_t and uint8_t they are elsewhere). */
typedef uint32_t __attribute__((may_alias)) r1_blend_word;

static inline uint32_t r1_blend_spread(uint32_t c) {
	return (c | (c << 16)) & R1_BLEND_SPREAD;
}

/* fg (spread) over bg, m of 32 parts. */
static inline uint16_t r1_blend_mix(uint32_t fg, uint32_t bg, uint32_t m) {
	bg = r1_blend_spread(bg);
	uint32_t r = ((((fg - bg) * m) >> 5) + bg) & R1_BLEND_SPREAD;
	return (uint16_t)(r | (r >> 16));
}

static inline uint32_t r1_blend_steps(uint32_t alpha) {
	return (alpha + 4) >> 3;
}

static inline void *r1_blend_row(void *p, int32_t stride) {
	return (uint8_t *)p + stride;
}

/* One colour at one opacity over everything: the scrims, the pressed rows. */
static inline lv_result_t r1_blend_color_opa(const lv_draw_sw_blend_fill_dsc_t *dsc) {
	const int32_t w = dsc->dest_w;
	const uint32_t color = lv_color_to_u16(dsc->color);
	const uint32_t m = r1_blend_steps(dsc->opa), keep = 32 - m;
	const uint32_t fg = r1_blend_spread(color), fg2 = color | (color << 16);
	const uint32_t add_a = (fg2 & R1_BLEND_SPREAD) * m, add_b = ((fg2 >> 5) & R1_BLEND_REST) * m;
	uint16_t *dst = dsc->dest_buf;

	if (m == 0) return LV_RESULT_OK;
	for (int32_t y = dsc->dest_h; y > 0; y--, dst = r1_blend_row(dst, dsc->dest_stride)) {
		uint16_t *d = dst, *const end = dst + w;
		if (((uintptr_t)d & 3) && d < end) {
			*d = r1_blend_mix(fg, *d, m);
			d++;
		}
		if (color == 0) {
			for (; end - d >= 2; d += 2) {
				const uint32_t p = *(r1_blend_word *)d;
				*(r1_blend_word *)d = ((((p & R1_BLEND_SPREAD) * keep) >> 5) & R1_BLEND_SPREAD) |
						      ((((p >> 5) & R1_BLEND_REST) * keep) & (R1_BLEND_REST << 5));
			}
		} else {
			for (; end - d >= 2; d += 2) {
				const uint32_t p = *(r1_blend_word *)d;
				*(r1_blend_word *)d = ((((p & R1_BLEND_SPREAD) * keep + add_a) >> 5) & R1_BLEND_SPREAD) |
						      ((((p >> 5) & R1_BLEND_REST) * keep + add_b) & (R1_BLEND_REST << 5));
			}
		}
		if (d < end) *d = r1_blend_mix(fg, *d, m);
	}
	return LV_RESULT_OK;
}

/* One colour through a mask: text, rounded corners, icons. Most of a glyph's box is 0 or 255. */
static inline lv_result_t r1_blend_color_mask(const lv_draw_sw_blend_fill_dsc_t *dsc) {
	const int32_t w = dsc->dest_w;
	const uint16_t color = lv_color_to_u16(dsc->color);
	const uint32_t fg = r1_blend_spread(color);
	const uint8_t *mask_row = dsc->mask_buf;
	uint16_t *dst = dsc->dest_buf;

	for (int32_t y = dsc->dest_h; y > 0; y--, dst = r1_blend_row(dst, dsc->dest_stride), mask_row += dsc->mask_stride) {
		uint16_t *d = dst, *const end = dst + w;
		const uint8_t *k = mask_row;
		for (; d < end && ((uintptr_t)k & 3); d++, k++) *d = r1_blend_mix(fg, *d, r1_blend_steps(*k));
		for (; end - d >= 4; d += 4, k += 4) {
			const uint32_t k4 = *(const r1_blend_word *)k;
			if (k4 == 0) continue;
			if (k4 == 0xFFFFFFFFu) {
				d[0] = color;
				d[1] = color;
				d[2] = color;
				d[3] = color;
				continue;
			}
			d[0] = r1_blend_mix(fg, d[0], r1_blend_steps(k[0]));
			d[1] = r1_blend_mix(fg, d[1], r1_blend_steps(k[1]));
			d[2] = r1_blend_mix(fg, d[2], r1_blend_steps(k[2]));
			d[3] = r1_blend_mix(fg, d[3], r1_blend_steps(k[3]));
		}
		for (; d < end; d++, k++) *d = r1_blend_mix(fg, *d, r1_blend_steps(*k));
	}
	return LV_RESULT_OK;
}

/* One colour through a mask at an opacity (under LV_OPA_MAX: LVGL calls the one above from there up): dimmed text,
 * shadows. */
static inline lv_result_t r1_blend_color_mask_opa(const lv_draw_sw_blend_fill_dsc_t *dsc) {
	const int32_t w = dsc->dest_w;
	const uint32_t opa = dsc->opa;
	const uint32_t fg = r1_blend_spread(lv_color_to_u16(dsc->color));
	const uint32_t m_full = r1_blend_steps(LV_OPA_MIX2(255u, opa));
	const uint8_t *mask_row = dsc->mask_buf;
	uint16_t *dst = dsc->dest_buf;

	for (int32_t y = dsc->dest_h; y > 0; y--, dst = r1_blend_row(dst, dsc->dest_stride), mask_row += dsc->mask_stride) {
		uint16_t *d = dst, *const end = dst + w;
		const uint8_t *k = mask_row;
		for (; d < end && ((uintptr_t)k & 3); d++, k++) *d = r1_blend_mix(fg, *d, r1_blend_steps(LV_OPA_MIX2(*k, opa)));
		for (; end - d >= 4; d += 4, k += 4) {
			const uint32_t k4 = *(const r1_blend_word *)k;
			if (k4 == 0) continue;
			if (k4 == 0xFFFFFFFFu) {
				d[0] = r1_blend_mix(fg, d[0], m_full);
				d[1] = r1_blend_mix(fg, d[1], m_full);
				d[2] = r1_blend_mix(fg, d[2], m_full);
				d[3] = r1_blend_mix(fg, d[3], m_full);
				continue;
			}
			d[0] = r1_blend_mix(fg, d[0], r1_blend_steps(LV_OPA_MIX2(k[0], opa)));
			d[1] = r1_blend_mix(fg, d[1], r1_blend_steps(LV_OPA_MIX2(k[1], opa)));
			d[2] = r1_blend_mix(fg, d[2], r1_blend_steps(LV_OPA_MIX2(k[2], opa)));
			d[3] = r1_blend_mix(fg, d[3], r1_blend_steps(LV_OPA_MIX2(k[3], opa)));
		}
		for (; d < end; d++, k++) *d = r1_blend_mix(fg, *d, r1_blend_steps(LV_OPA_MIX2(*k, opa)));
	}
	return LV_RESULT_OK;
}

/* An RGB565 image through a mask: a rounded cover's corner rows, which are copied but for the few pixels of the edge. */
static inline lv_result_t r1_blend_image_mask(const lv_draw_sw_blend_image_dsc_t *dsc) {
	const int32_t w = dsc->dest_w;
	const uint8_t *mask_row = dsc->mask_buf;
	const uint8_t *src_row = dsc->src_buf;
	uint16_t *dst = dsc->dest_buf;

	for (int32_t y = dsc->dest_h; y > 0; y--, dst = r1_blend_row(dst, dsc->dest_stride), src_row += dsc->src_stride,
		     mask_row += dsc->mask_stride) {
		const uint16_t *s = (const uint16_t *)(const void *)src_row;
		const uint8_t *k = mask_row;
		int32_t x = 0;
		for (; x < w && ((uintptr_t)(k + x) & 3); x++) dst[x] = r1_blend_mix(r1_blend_spread(s[x]), dst[x], r1_blend_steps(k[x]));
		while (w - x >= 4) {
			const uint32_t k4 = *(const r1_blend_word *)(k + x);
			if (k4 == 0xFFFFFFFFu) {
				const int32_t from = x;
				do {
					x += 4;
				} while (w - x >= 4 && *(const r1_blend_word *)(k + x) == 0xFFFFFFFFu);
				memcpy(dst + from, s + from, (size_t)(x - from) * 2);
				continue;
			}
			if (k4 != 0) {
				for (int32_t i = x; i < x + 4; i++)
					dst[i] = r1_blend_mix(r1_blend_spread(s[i]), dst[i], r1_blend_steps(k[i]));
			}
			x += 4;
		}
		for (; x < w; x++) dst[x] = r1_blend_mix(r1_blend_spread(s[x]), dst[x], r1_blend_steps(k[x]));
	}
	return LV_RESULT_OK;
}

#define LV_DRAW_SW_COLOR_BLEND_TO_RGB565_WITH_OPA(dsc) r1_blend_color_opa(dsc)
#define LV_DRAW_SW_COLOR_BLEND_TO_RGB565_WITH_MASK(dsc) r1_blend_color_mask(dsc)
#define LV_DRAW_SW_COLOR_BLEND_TO_RGB565_MIX_MASK_OPA(dsc) r1_blend_color_mask_opa(dsc)
#define LV_DRAW_SW_RGB565_BLEND_NORMAL_TO_RGB565_WITH_MASK(dsc) r1_blend_image_mask(dsc)

#endif
