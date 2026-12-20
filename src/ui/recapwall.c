#include "src/ui/recapwall.h"

#include <stdlib.h>
#include <string.h>

#include "src/ui/pxscale.h"
#include "src/ui/thumbs.h"

#define THUMB 160 /* the thumbnails the tiles are scaled from */

static const uint8_t bayer[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};

/* p's channels times k / 256, the dither's d (0 .. 255) added before the cut. */
static inline uint16_t shade_px(uint16_t p, unsigned k, unsigned d) {
	unsigned r = ((p >> 11) * k + d) >> 8, g = (((p >> 5) & 63) * k + d) >> 8, b = ((p & 31) * k + d) >> 8;
	return (uint16_t)(r << 11 | g << 5 | b);
}

/* STORIES: row y's darkening, in 256ths. */
static unsigned row_k(int y, int h) {
	int y40 = h * 40 / 100, y78 = h * 78 / 100, k1000;
	if (y < y40) k1000 = 650 - 200 * y / (y40 ? y40 : 1);
	else if (y < y78) k1000 = 450 - 450 * (y - y40) / (y78 - y40);
	else k1000 = 0;
	return (unsigned)(k1000 * 256 / 1000);
}

/* HERO: column x's darkening, in 256ths, over the tiles' span. */
static unsigned col_k(const recapwall_t *wl, int x) {
	int span = wl->cols * wl->tile - 1, t = x - wl->x0;
	t = t < 0 ? 0 : t > span ? span : t;
	return (unsigned)((350 + 350 * t / (span ? span : 1)) * 256 / 1000);
}

/* r of dst shaded (a function of each pixel and its place only, so any split of the picture gives the same pixels),
 * then tinted. */
static void finish_rect(const recapwall_t *wl, uint16_t *dst, const recapwall_rect_t *r) {
	int n = r->x2 - r->x1;
	if (wl->shade == RECAPWALL_STORIES) {
		for (int y = r->y1; y < r->y2; y++) {
			uint16_t *row = dst + (size_t)y * (size_t)wl->w;
			unsigned k = row_k(y, wl->h);
			if (!k) {
				memset(row + r->x1, 0, (size_t)n * sizeof *row);
				continue;
			}
			for (int x = r->x1; x < r->x2; x++) row[x] = shade_px(row[x], k, bayer[y & 3][x & 3] * 16u + 8u);
		}
	} else {
		uint16_t k[RECAPWALL_MAX_W];
		for (int x = r->x1; x < r->x2; x++) k[x] = (uint16_t)col_k(wl, x);
		for (int y = r->y1; y < r->y2; y++) {
			uint16_t *row = dst + (size_t)y * (size_t)wl->w;
			for (int x = r->x1; x < r->x2; x++) row[x] = shade_px(row[x], k[x], bayer[y & 3][x & 3] * 16u + 8u);
		}
	}
	if (wl->tint) wl->tint(dst + (size_t)r->y1 * (size_t)wl->w + r->x1, wl->w, n, r->y2 - r->y1);
}

static bool valid(const recapwall_t *wl) {
	return wl->w > 0 && wl->w <= RECAPWALL_MAX_W && wl->h > 0 && wl->tile > 0 && wl->tile <= THUMB && wl->cols > 0 &&
		wl->ntiles <= RECAPWALL_MAX_TILES;
}

/* Tile i's part of the picture; false when none. */
static bool tile_rect(const recapwall_t *wl, size_t i, recapwall_rect_t *r) {
	int tx = wl->x0 + (int)(i % (size_t)wl->cols) * wl->tile, ty = wl->y0 + (int)(i / (size_t)wl->cols) * wl->tile;
	r->x1 = tx > 0 ? tx : 0;
	r->x2 = tx + wl->tile < wl->w ? tx + wl->tile : wl->w;
	r->y1 = ty > 0 ? ty : 0;
	r->y2 = ty + wl->tile < wl->h ? ty + wl->tile : wl->h;
	return r->x1 < r->x2 && r->y1 < r->y2;
}

/* The scratch for pasting: one block, the 160 px thumbnail then the tile scaled from it; `scaled` is whose. */
typedef struct {
	uint16_t *thumb, *tile;
	char scaled[17];
} scratch_t;

/* Tile i (its part r) from its thumbnail into dst, unshaded; false when the thumbnail is not cached (or no memory). */
static bool paste(const recapwall_t *wl, uint16_t *dst, size_t i, const recapwall_rect_t *r, scratch_t *sc) {
	const char *key = wl->keys[i];
	if (!key[0]) return false;
	if (strcmp(sc->scaled, key) != 0) { /* a repeated cover is scaled once */
		if (!sc->thumb) {
			sc->thumb = malloc(((size_t)THUMB * THUMB + (size_t)wl->tile * (size_t)wl->tile) * sizeof *sc->thumb);
			if (!sc->thumb) return false;
			sc->tile = sc->thumb + THUMB * THUMB;
		}
		if (!thumbs_copy(key, THUMB, sc->thumb)) return false;
		pxscale_565(sc->thumb, THUMB, sc->tile, wl->tile);
		memcpy(sc->scaled, key, sizeof sc->scaled);
	}
	int tx = wl->x0 + (int)(i % (size_t)wl->cols) * wl->tile, ty = wl->y0 + (int)(i / (size_t)wl->cols) * wl->tile;
	for (int y = r->y1; y < r->y2; y++)
		memcpy(dst + (size_t)y * (size_t)wl->w + r->x1, sc->tile + (size_t)(y - ty) * (size_t)wl->tile + (r->x1 - tx),
			(size_t)(r->x2 - r->x1) * sizeof *dst);
	return true;
}

bool recapwall_complete(const recapwall_t *wl) {
	for (size_t i = 0; i < wl->ntiles && i < RECAPWALL_MAX_TILES; i++)
		if (wl->missing[i]) return false;
	return true;
}

bool recapwall_draw(recapwall_t *wl, uint16_t *dst) {
	memset(wl->missing, 0, sizeof wl->missing);
	if (!valid(wl)) return true;
	for (size_t i = 0; i < (size_t)wl->w * (size_t)wl->h; i++) dst[i] = wl->fill;
	scratch_t sc = {0};
	for (size_t i = 0; i < wl->ntiles; i++) {
		recapwall_rect_t r;
		if (tile_rect(wl, i, &r) && !paste(wl, dst, i, &r, &sc))
			wl->missing[i] = !thumbs_failed(wl->keys[i], THUMB); /* off the picture, or never coming: not waited for */
	}
	free(sc.thumb);
	recapwall_rect_t all = {0, 0, wl->w, wl->h};
	finish_rect(wl, dst, &all);
	return recapwall_complete(wl);
}

int recapwall_update(recapwall_t *wl, uint16_t *dst, recapwall_rect_t *changed) {
	if (!valid(wl)) return 0;
	scratch_t sc = {0};
	int n = 0;
	for (size_t i = 0; i < wl->ntiles; i++) {
		recapwall_rect_t r;
		if (!wl->missing[i] || !tile_rect(wl, i, &r)) continue;
		if (paste(wl, dst, i, &r, &sc)) {
			finish_rect(wl, dst, &r);
			wl->missing[i] = false;
			if (!n++) *changed = r;
			if (r.x1 < changed->x1) changed->x1 = r.x1;
			if (r.y1 < changed->y1) changed->y1 = r.y1;
			if (r.x2 > changed->x2) changed->x2 = r.x2;
			if (r.y2 > changed->y2) changed->y2 = r.y2;
		} else if (thumbs_failed(wl->keys[i], THUMB)) {
			wl->missing[i] = false; /* its fill stays */
		}
	}
	free(sc.thumb);
	return n;
}
