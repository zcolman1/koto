/* The recap's cover wall: album covers tiled into one RGB565 picture and shaded, for a year's opening card (the
 * stories' background) and the Recap page's year hero. No LVGL: the callers show the pixels. */
#ifndef R1_UI_RECAPWALL_H
#define R1_UI_RECAPWALL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define RECAPWALL_MAX_TILES 28
#define RECAPWALL_MAX_W 512

typedef enum { RECAPWALL_STORIES, RECAPWALL_HERO } recapwall_shade_t;

/* What is done to a part of the picture after it is shaded (the night tint: nighttint_buf), in place. */
typedef void (*recapwall_tint_fn)(uint16_t *px, int32_t stride_px, int32_t w, int32_t h);

/* A wall: the caller sets everything above `missing`; recapwall_draw sets missing. */
typedef struct {
	int w, h;       /* the picture (w <= RECAPWALL_MAX_W), stride w */
	int tile, cols; /* tile px squares (at most 160), cols across */
	int x0, y0;     /* the first tile's corner; either may be negative (that edge cut) */
	size_t ntiles;  /* at most RECAPWALL_MAX_TILES, row by row */
	char keys[RECAPWALL_MAX_TILES][17]; /* each tile's cover key (16 hex) */
	uint16_t fill;  /* a tile without its thumbnail yet, and what the tiles leave */
	recapwall_shade_t shade;
	recapwall_tint_fn tint; /* NULL: none */
	bool missing[RECAPWALL_MAX_TILES]; /* waiting for a thumbnail that may still come */
} recapwall_t;

typedef struct {
	int x1, y1, x2, y2; /* in the picture, x2 and y2 excluded */
} recapwall_rect_t;

/* The whole picture into dst: fill, then each tile from its 160 px thumbnail (thumbs_copy, which queues one not
 * cached yet; such a tile keeps the fill and is missing, unless thumbs_failed says it never comes). Then shaded, with
 * a 4x4 ordered dither: STORIES darkens by height (x0.65 at the top, x0.45 at 40 % down, black from 78 % down, linear
 * between), HERO by the tiles' width (x0.35 at their left edge to x0.70 at their right); then tint. True when
 * complete (no tile missing). */
bool recapwall_draw(recapwall_t *wl, uint16_t *dst);
/* The missing tiles whose thumbnails are cached now pasted into dst, each shaded and tinted as recapwall_draw does (the
 * same pixels); those that will never come stop being missing (their fill stays). How many tiles changed dst, and
 * their bounding box in *changed; 0 (dst untouched) when none. */
int recapwall_update(recapwall_t *wl, uint16_t *dst, recapwall_rect_t *changed);
bool recapwall_complete(const recapwall_t *wl);

#endif
