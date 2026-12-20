/* Albums' Cover Flow picture (coverflow.h): covers stacked down the screen, the ones above and below the centred one
 * tipped back in perspective, drawn into an RGB565 stage by the CPU alone. Pure: no LVGL. */
#ifndef R1_UI_FLOWDRAW_H
#define R1_UI_FLOWDRAW_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
	FLOW_W = 480,
	FLOW_H_MAX = 570,     /* the tallest stage a layout has (without the mini player) */
	FLOW_COVER_MAX = 384, /* the largest centred cover */
	FLOW_REACH = 3,       /* covers above and below the centre */
	FLOW_LEVELS = 3,
};

/* The layout (flow_set_layout): the stage's height (504 at first: the second cover above and below ends at its edges)
 * and the centred cover's side at rest (340 at first; a multiple of 4). The cover's neighbours keep their places in
 * proportion to it; the centred cover is in the stage's middle. */
extern int flow_h, flow_cover;
#define FLOW_H flow_h
#define FLOW_COVER flow_cover
#define FLOW_CENTRE_Y (flow_h / 2)
/* Ignored past FLOW_H_MAX or FLOW_COVER_MAX, or for a cover not a multiple of 4. */
void flow_set_layout(int h, int cover);

/* A cover made ready to draw: stored by row (the renderer walks the stage's rows), with copies half and a quarter as
 * tall for a cover tipped away (they would shimmer sampled from the whole). */
typedef struct {
	const uint16_t *px[FLOW_LEVELS];
	int w[FLOW_LEVELS]; /* rows */
	int h, levels;      /* h: pixels a row */
} flow_tex_t;

typedef struct {
	const flow_tex_t *tex;
	float p; /* places below the centre; 0 is centred */
	bool hidden; /* not drawn (the centred cover, during a hero-morph snapshot) */
} flow_card_t;

/* The bytes flow_tex_make fills for an s x s cover (s a multiple of 4). */
size_t flow_tex_bytes(int s);
void flow_tex_make(flow_tex_t *t, const uint16_t *src, int s, uint16_t *mem);
/* A cover of one colour: no memory but *px, which must outlive t. */
void flow_tex_flat(flow_tex_t *t, const uint16_t *px);
/* The whole stage (FLOW_W x FLOW_H, stride FLOW_W): n cards in any order (at most 2 * FLOW_REACH + 1) over bg. The
 * colours are drawn as given: the caller tints. */
void flow_draw(uint16_t *dst, const flow_card_t *cards, int n, uint16_t bg);
/* Which of the cards is in front at (x, y) of the stage: an index into cards, or -1. */
int flow_hit(const flow_card_t *cards, int n, int x, int y);

#endif
