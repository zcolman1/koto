#include "src/library/thumb_square.h"

#include <stdlib.h>
#include <string.h>

static const uint8_t adam7_x0[7] = {0, 4, 0, 2, 0, 1, 0}, adam7_dx[7] = {8, 8, 4, 4, 2, 2, 1};

void square_free(square_t *q) {
	free(q->at);
	free(q->wt);
	free(q->h);
	free(q->acc32);
	free(q->acc64);
	free(q->cells);
	free(q->out);
	*q = (square_t){0};
}

/* malloc'd (zeroed when zero), counted in q->held. */
static void *block(square_t *q, size_t n, bool zero) {
	void *p = zero ? calloc(1, n) : malloc(n);
	if (p)
		q->held += n;
	return p;
}

bool square_init(square_t *q, uint32_t w, uint32_t h, int max_side, bool interlaced) {
	uint32_t s = w < h ? w : h;
	*q = (square_t){.s = (int)s, .n = s > (uint32_t)max_side ? max_side : (int)s};
	q->left = (w - s) / 2, q->top = (h - s) / 2;
	const size_t n = (size_t)q->n;
	if (q->n == q->s) /* copied */
		return (q->out = malloc(n * n * 3)) != NULL;
	const bool narrow = s <= 4096; /* 255 s s and the half added to round fit 32 bits */
	q->at = block(q, s * sizeof *q->at, false);
	q->wt = block(q, s * sizeof *q->wt, false);
	q->h = block(q, n * 3 * sizeof *q->h, false);
	if (interlaced)
		q->cells = block(q, n * n * 3 * sizeof *q->cells, true);
	else if (narrow)
		q->acc32 = block(q, n * 6 * sizeof *q->acc32, true);
	else
		q->acc64 = block(q, n * 6 * sizeof *q->acc64, true);
	if (!interlaced)
		q->out = malloc(n * n * 3);
	if (!q->at || !q->wt || !q->h || !(interlaced ? q->cells != NULL : (q->acc32 || q->acc64) && q->out))
		return false;
	for (uint32_t i = 0; i < s; i++) {
		uint32_t lo = i * n, o = lo / s, end = (o + 1) * s;
		q->at[i] = (uint16_t)o;
		q->wt[i] = (uint16_t)((lo + n < end ? lo + n : end) - lo);
	}
	q->r1 = (uint32_t)(((1ull << 40) + s / 2) / s);
	q->r2 = (uint32_t)(((1ull << 32) + s / 2) / s);
	if (narrow) {
		q->shift = 31 - __builtin_clz(s * s);
		q->mul = (uint32_t)(((1ull << (32 + q->shift)) - 1) / (s * s));
	}
	return true;
}

/* The pixels of a decoded row (all of it, or a pass's pixels: column
 * x0 + k * dx for its k-th) that lie in the crop: k from *k0 below *k1. False
 * when none do. */
static bool crop_span(const square_t *q, uint32_t x0, uint32_t dx, uint32_t *k0, uint32_t *k1) {
	uint32_t lo = q->left, hi = q->left + (uint32_t)q->s; /* columns [lo, hi) */
	*k0 = lo > x0 ? (lo - x0 + dx - 1) / dx : 0;
	*k1 = hi > x0 ? (hi - x0 + dx - 1) / dx : 0;
	return *k0 < *k1;
}

static inline void pixel(const uint8_t *p, int bpp, unsigned rgb[3]) {
	if (bpp == 3) {
		rgb[0] = p[0], rgb[1] = p[1], rgb[2] = p[2];
	} else {
		unsigned a = p[3];
		rgb[0] = (p[0] * a + 127) / 255;
		rgb[1] = (p[1] * a + 127) / 255;
		rgb[2] = (p[2] * a + 127) / 255;
	}
}

/* Output row cur's sums as pixels; the next row's sums move up. */
static void emit_row(square_t *q) {
	const size_t m = (size_t)q->n * 3;
	uint8_t *out = q->out + (size_t)q->cur * m;
	if (q->acc32) {
		/* (acc + total / 2) / total, exactly: mul is just under 2^(32 + shift)
		 * / total, so that v is the quotient or one less. A division is about
		 * 35 cycles on the R1, the multiplication 5. */
		const uint32_t total = (uint32_t)q->s * (uint32_t)q->s, half = total / 2, mul = q->mul;
		const int shift = q->shift;
		for (size_t k = 0; k < m; k++) {
			uint32_t x = q->acc32[k] + half, v = (uint32_t)((uint64_t)x * mul >> 32) >> shift;
			out[k] = (uint8_t)(v + (x - v * total >= total));
		}
		memcpy(q->acc32, q->acc32 + m, m * sizeof *q->acc32);
		memset(q->acc32 + m, 0, m * sizeof *q->acc32);
	} else {
		const uint64_t total = (uint64_t)q->s * (uint64_t)q->s;
		for (size_t k = 0; k < m; k++)
			out[k] = (uint8_t)((q->acc64[k] + total / 2) / total);
		memcpy(q->acc64, q->acc64 + m, m * sizeof *q->acc64);
		memset(q->acc64 + m, 0, m * sizeof *q->acc64);
	}
	q->cur++;
}

void square_row(square_t *q, const uint8_t *row, int bpp, uint32_t y, int pass, bool interlaced) {
	if (y < q->top || y >= q->top + (uint32_t)q->s)
		return;
	const uint32_t x0 = interlaced ? adam7_x0[pass] : 0, dx = interlaced ? adam7_dx[pass] : 1;
	uint32_t j = y - q->top, k0, k1;
	if (!crop_span(q, x0, dx, &k0, &k1))
		return;
	const int n = q->n;
	const uint8_t *p = row + (size_t)k0 * (size_t)bpp;
	if (n == q->s) {
		uint8_t *o = q->out + (size_t)j * (size_t)n * 3;
		for (uint32_t k = k0; k < k1; k++, p += bpp) {
			unsigned c[3];
			pixel(p, bpp, c);
			uint8_t *d = o + (size_t)(x0 + k * dx - q->left) * 3;
			d[0] = (uint8_t)c[0], d[1] = (uint8_t)c[1], d[2] = (uint8_t)c[2];
		}
		return;
	}
	uint32_t *h = q->h;
	memset(h, 0, (size_t)n * 3 * sizeof *h);
	for (uint32_t k = k0; k < k1; k++, p += bpp) {
		unsigned c[3];
		pixel(p, bpp, c);
		uint32_t i = x0 + k * dx - q->left, w = q->wt[i];
		uint32_t *a = h + (size_t)q->at[i] * 3;
		a[0] += c[0] * w, a[1] += c[1] * w, a[2] += c[2] * w;
		if (w < (uint32_t)n) {
			w = (uint32_t)n - w;
			a[3] += c[0] * w, a[4] += c[1] * w, a[5] += c[2] * w;
		}
	}
	const size_t m = (size_t)n * 3;
	const int o = q->at[j];
	const uint32_t w0 = q->wt[j], w1 = (uint32_t)n - w0;
	if (!interlaced) {
		while (q->cur < o)
			emit_row(q);
		/* (h * w: at most 255 s n, which fits 32 bits) */
		if (q->acc32) {
			uint32_t *a0 = q->acc32, *a1 = a0 + m;
			for (size_t k = 0; k < m; k++)
				a0[k] += h[k] * w0;
			for (size_t k = 0; w1 && k < m; k++)
				a1[k] += h[k] * w1;
		} else {
			uint64_t *a0 = q->acc64, *a1 = a0 + m;
			for (size_t k = 0; k < m; k++)
				a0[k] += h[k] * w0;
			for (size_t k = 0; w1 && k < m; k++)
				a1[k] += h[k] * w1;
		}
		return;
	}
	uint16_t *c0 = q->cells + (size_t)o * m, *c1 = c0 + m;
	for (size_t k = 0; k < m; k++) {
		/* hn: the row's mean along the output column so far, in 1/256 levels
		 * (h * 256 / s); its share of the output pixel, hn * w / s */
		uint32_t hn = (uint32_t)(((uint64_t)h[k] * q->r1 + (1u << 31)) >> 32);
		c0[k] = (uint16_t)(c0[k] + (uint32_t)(((uint64_t)(hn * w0) * q->r2 + (1u << 31)) >> 32));
		if (w1)
			c1[k] = (uint16_t)(c1[k] + (uint32_t)(((uint64_t)(hn * w1) * q->r2 + (1u << 31)) >> 32));
	}
}

/* The last rows' sums out, or the cells made pixels (in place: the output's
 * bytes lie before the cells they come from). */
void square_finish(square_t *q) {
	if (q->n == q->s)
		return;
	if (!q->cells) {
		while (q->cur < q->n)
			emit_row(q);
		return;
	}
	const size_t m = (size_t)q->n * q->n * 3;
	uint8_t *out = (uint8_t *)q->cells;
	for (size_t k = 0; k < m; k++) {
		unsigned v = (q->cells[k] + 128u) >> 8;
		out[k] = (uint8_t)(v > 255 ? 255 : v);
	}
	q->out = realloc(q->cells, m); /* (shrinking: the old block stands if it fails) */
	if (!q->out)
		q->out = out;
	q->cells = NULL;
}
