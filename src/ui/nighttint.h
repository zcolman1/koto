/* Night mode's tint (spec 6c): a warm colour table. Colours take it where they are made (styles, and the pixels the
 * app builds: covers, blurs, gradients), through the source table; the display's flush applies nothing. Under
 * R1_NIGHT_FLUSH=1 the two swap, as before 2026-11: sources untinted, every frame tinted on its way to the panel. */
#ifndef R1_UI_NIGHTTINT_H
#define R1_UI_NIGHTTINT_H

#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"

typedef struct {
	uint8_t g[64], b[32];
	uint16_t gb[2048]; /* G and B (the low 11 bits) through both tables at once: 4 KB, one lookup a pixel */
	bool identity;
} nighttint_t;

void nighttint_build(nighttint_t *t, int warmth); /* 0: identity; 1: g x0.945, b x0.87; 100: g x0.67, b x0.22; linear */
void nighttint_apply(const nighttint_t *t, uint16_t *px, int32_t stride_px, int32_t w, int32_t h); /* RGB565 in place */
void nighttint_set(int warmth);             /* 0 off; the source table's, or the flush's under R1_NIGHT_FLUSH=1 */
const nighttint_t *nighttint_current(void); /* what the flush applies: the identity unless R1_NIGHT_FLUSH=1 */
int nighttint_warmth(void);                 /* the source table's warmth (0: sources untinted) */
uint16_t nighttint_px(uint32_t rgb);        /* 0xRRGGBB as RGB565, through the source table */
uint32_t nighttint_rgb(uint32_t rgb);       /* nighttint_px widened to 0xRRGGBB (bits replicated: LVGL's 565 gives it back); rgb itself when off */
lv_color_t nighttint_color(uint32_t rgb);   /* nighttint_rgb as an lv_color_t */
void nighttint_buf(uint16_t *px, int32_t stride_px, int32_t w, int32_t h); /* RGB565 in place, source table */
/* The source table's as factors of 4096 for R, G and B (4096 4096 4096 when off), for pixels tinted before their
 * dither (the album pages' backdrop): finer than the table, which maps levels to levels. */
void nighttint_scales(uint32_t scale[3]);
void nighttint_flush_mode_for_test(bool on); /* in place of reading R1_NIGHT_FLUSH */

#endif
