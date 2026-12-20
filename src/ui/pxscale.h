/* Downscaling square RGB565 pixels by area average, and rounding their corners. Pure. */
#ifndef R1_UI_PXSCALE_H
#define R1_UI_PXSCALE_H

#include <stdint.h>

enum { PXSCALE_MAX = 400 }; /* the largest thumbnail */

/* Scales src (s x s) into dst (n x n), 0 < n <= s <= PXSCALE_MAX: each output
 * pixel is the mean of the source area it covers, per channel, rounded half
 * up. n == s copies. */
void pxscale_565(const uint16_t *src, int s, uint16_t *dst, int n);
/* Rounds the corners of px (size x size) in place, anti-aliased: each pixel of a corner's
 * radius x radius square is blended with the background by how much of it lies outside the
 * arc (8 x 8 samples a pixel), the top two corners with bg_top and the bottom two with
 * bg_bottom. So a cover drawn on that background shows round corners without LVGL clipping it.
 * The radius is held to size / 2; 0 or less changes nothing. */
void pxscale_round_565(uint16_t *px, int size, int radius, uint16_t bg_top, uint16_t bg_bottom);
/* The same on a background that varies: bg gives the colour behind each corner pixel, at (x, y) in px. */
typedef uint16_t (*pxscale_bg_fn)(int x, int y, void *ud);
void pxscale_round_565_over(uint16_t *px, int size, int radius, pxscale_bg_fn bg, void *ud);

#endif
