#ifndef R1_LIBRARY_THUMB_SQUARE_H
#define R1_LIBRARY_THUMB_SQUARE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* An image's centred square, made from its rows as they are decoded: copied,
 * or averaged into a smaller square, so that the image is never held whole.
 * The colours are averaged as they are (no gamma).
 *
 * The crop is the centred s x s square at (left, top). Copied (s == n) or
 * averaged (s > n) into the n x n output: in units of 1/n crop pixel, output
 * o spans [o*s, (o+1)*s) and crop pixel i spans [i*n, (i+1)*n), so i lies in
 * output at[i] with weight wt[i] and in at[i] + 1 with n - wt[i] (n <= s: at
 * most two), and an output's weights sum to s, each axis. */
typedef struct {
	int n, s;
	uint32_t left, top;
	uint8_t *out;      /* n x n RGB */
	uint16_t *at, *wt; /* [s] */
	uint32_t *h;       /* [3n]: a row's sums along it, each output column's */
	/* Rows coming in order: the sums of output rows cur and cur + 1, in 32
	 * bits where the largest (255 s s) fits them (narrow), else in 64. */
	uint32_t *acc32;   /* [2][3n] */
	uint64_t *acc64;
	int cur;
	uint32_t mul;      /* narrow: the division by s s as a multiplication (emit_row) */
	int shift;
	/* Interlaced (rows of every output row come in each pass): each output
	 * pixel's mean so far in 1/256 levels, the pixels' shares rounded (two
	 * roundings a row, under 2/256 of a level); r1 = 2^40 / s and
	 * r2 = 2^32 / s make the shares without a division. */
	uint16_t *cells;   /* [n][n][3] */
	uint32_t r1, r2;
	size_t held;       /* its memory besides out */
} square_t;

/* Starts the square of a w x h image, averaged to max_side (at most 1000: the
 * sums' bounds) where its shorter side is larger. False when memory runs out;
 * square_free either way. */
bool square_init(square_t *q, uint32_t w, uint32_t h, int max_side, bool interlaced);
/* Image row y (one pass's pixels of it when interlaced): bpp bytes a pixel,
 * RGB, or with 4 the colours times the fourth (alpha flattened over black; an
 * Adobe JPEG's inverted CMYK made RGB). Not interlaced, the rows come in
 * order, each once. */
void square_row(square_t *q, const uint8_t *row, int bpp, uint32_t y, int pass, bool interlaced);
/* After the last row: q->out (malloc'd) is the picture, the caller's to take. */
void square_finish(square_t *q);
/* Frees what is left (out too, unless taken and set NULL). */
void square_free(square_t *q);

#endif
