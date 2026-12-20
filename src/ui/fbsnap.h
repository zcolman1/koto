/* Pictures of what is on the screen already, taken by copying the visible framebuffer instead of drawing the objects
 * again. On the R1 lv_snapshot of a full page costs a frame or several (docs/device-notes.md), a copy a small part of
 * one. The picture holds the same pixels: the display draws RGB565 in DIRECT mode, so the buffer on the panel is the
 * page as last drawn, and what changed since (LVGL's invalidated areas) is drawn again into the copy. */
#ifndef R1_UI_FBSNAP_H
#define R1_UI_FBSNAP_H

#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"

/* The buffer the panel shows, 480 x 800 RGB565 (*stride_px in pixels); NULL when its pixels are not what LVGL drew or
 * it cannot be told which it is: not DIRECT, another size or format, a frame being drawn, or the flush tinting it
 * (R1_NIGHT_FLUSH=1, or a colour preview: a copy would be tinted twice). */
const uint16_t *fbsnap_visible(lv_display_t *d, int32_t *stride_px);

/* dst holds the part `map` of the screen (its first pixel map's top left, stride_px pixels a row; map may reach over
 * the screen's edges). Fills `area` of it with root as it looks now: copied from the panel, then what is due a redraw
 * and the n rects of `redraw` (which may lie outside `area`, inside map) drawn again from root.
 * false, with dst of no use, when only a whole snapshot will do: no buffer to read, root hidden or something shown
 * over it in `area`, or most of `area` due a redraw anyway. root's parents are not drawn, as with lv_snapshot. */
bool fbsnap_take(lv_obj_t *root, uint16_t *dst, int32_t stride_px, const lv_area_t *map, const lv_area_t *area,
	const lv_area_t *redraw, int n);

#endif
