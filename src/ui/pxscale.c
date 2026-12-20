#include "src/ui/pxscale.h"

#include <string.h>

/* As thumb.c's scale_area, on RGB565: in units of 1/n source pixel, output o
 * spans [o*s, (o+1)*s) and source i spans [i*n, (i+1)*n); their overlap is
 * i's weight, and an output's weights sum to s. A ratio under 2 touches at
 * most 3 source pixels per axis. The sums fit 32 bits: 63 * s * s. */
void pxscale_565(const uint16_t *src, int s, uint16_t *dst, int n) {
	if (n == s) {
		memcpy(dst, src, (size_t)s * (size_t)s * sizeof *src);
		return;
	}
	int first[PXSCALE_MAX], count[PXSCALE_MAX], at[PXSCALE_MAX];
	uint32_t wt[2 * PXSCALE_MAX];
	for (int o = 0, w = 0; o < n; o++) {
		int lo = o * s, hi = (o + 1) * s;
		first[o] = lo / n;
		count[o] = (hi - 1) / n - first[o] + 1;
		at[o] = w;
		for (int i = first[o]; i < first[o] + count[o]; i++) {
			int a = i * n > lo ? i * n : lo, b = (i + 1) * n < hi ? (i + 1) * n : hi;
			wt[w++] = (uint32_t)(b - a);
		}
	}
	/* Dividing by s * s is a multiply by its reciprocal, which is slow on the
	 * R1's MIPS: 42 fraction bits make it exact for every sum up to 63 * s * s
	 * and every s up to PXSCALE_MAX (checked exhaustively); the products fit
	 * 64 bits. */
	const uint32_t total = (uint32_t)s * (uint32_t)s;
	const uint64_t recip = ((uint64_t)1 << 42) / total + 1;
	uint32_t acc[3 * PXSCALE_MAX];
	for (int oy = 0; oy < n; oy++) {
		memset(acc, 0, (size_t)n * 3 * sizeof *acc);
		for (int j = 0; j < count[oy]; j++) {
			const uint16_t *row = src + (size_t)(first[oy] + j) * (size_t)s;
			uint32_t wy = wt[at[oy] + j];
			for (int ox = 0; ox < n; ox++) {
				const uint16_t *p = row + first[ox];
				const uint32_t *wx = wt + at[ox];
				uint32_t r = 0, g = 0, b = 0;
				for (int i = 0; i < count[ox]; i++) {
					r += (uint32_t)(p[i] >> 11) * wx[i];
					g += (uint32_t)(p[i] >> 5 & 63) * wx[i];
					b += (uint32_t)(p[i] & 31) * wx[i];
				}
				acc[3 * ox] += r * wy;
				acc[3 * ox + 1] += g * wy;
				acc[3 * ox + 2] += b * wy;
			}
		}
		uint16_t *out = dst + (size_t)oy * (size_t)n;
		for (int ox = 0; ox < n; ox++) {
			uint32_t c[3];
			for (int k = 0; k < 3; k++)
				c[k] = (uint32_t)(((uint64_t)(acc[3 * ox + k] + total / 2) * recip) >> 42);
			out[ox] = (uint16_t)(c[0] << 11 | c[1] << 5 | c[2]);
		}
	}
}

#define ROUND_SS 8 /* samples per pixel and axis: 64 levels of coverage */

/* How much of pixel (x, y) of the top-left corner lies inside the arc of radius r about (r, r),
 * in 64ths. A pixel wholly inside or outside is known from its far and near corners; an edge
 * pixel counts its samples. In half-sample units the samples sit at odd coordinates and the
 * centre and radius at 2 * r * ROUND_SS, so every test is exact in integers. */
static int coverage(int x, int y, int r) {
	int32_t fx = r - x, fy = r - y, nx = r - x - 1, ny = r - y - 1;
	if (fx * fx + fy * fy <= r * r) return ROUND_SS * ROUND_SS;
	if (nx * nx + ny * ny >= r * r) return 0;
	int32_t c = 2 * r * ROUND_SS;
	int n = 0;
	for (int j = 0; j < ROUND_SS; j++) {
		int32_t dy = 2 * (y * ROUND_SS + j) + 1 - c;
		for (int i = 0; i < ROUND_SS; i++) {
			int32_t dx = 2 * (x * ROUND_SS + i) + 1 - c;
			n += dx * dx + dy * dy <= c * c;
		}
	}
	return n;
}

/* The coverage of a corner's r x r square, made once a radius: the rows of a list round the same few radii (8, 10, 14)
 * on every bind. Four are kept, the one longest unused given up. UI thread only, as everything that rounds is. */
enum { COVER_R = 32, COVER_SETS = 4 };
typedef struct {
	int r; /* 0: empty */
	uint32_t used;
	uint8_t a[COVER_R * COVER_R]; /* r x r, 0..64 */
} cover_t;

/* The coverage for radius r, or NULL for one too large to keep. */
static const uint8_t *cover_of(int r) {
	static cover_t sets[COVER_SETS];
	static uint32_t clock;
	if (r > COVER_R) return NULL;
	cover_t *s = sets;
	for (int i = 0; i < COVER_SETS; i++) {
		if (sets[i].r == r) {
			sets[i].used = ++clock;
			return sets[i].a;
		}
		if (sets[i].used < s->used) s = &sets[i];
	}
	for (int y = 0; y < r; y++)
		for (int x = 0; x < r; x++) s->a[y * r + x] = (uint8_t)coverage(x, y, r);
	s->r = r;
	s->used = ++clock;
	return s->a;
}

/* fg over bg, a of 64, per channel, rounded half up: red and blue in one word (each product has room under the other),
 * green in another. */
static inline uint16_t blend_565(uint16_t fg, uint16_t bg, uint32_t a) {
	if (a == 0) return bg;
	uint32_t na = ROUND_SS * ROUND_SS - a;
	uint32_t rb = ((fg & 0xF81Fu) * a + (bg & 0xF81Fu) * na + (32u << 11 | 32u)) >> 6;
	uint32_t g = ((fg & 0x07E0u) * a + (bg & 0x07E0u) * na + (32u << 5)) >> 6;
	return (uint16_t)((rb & 0xF81Fu) | (g & 0x07E0u));
}

/* One coverage per pixel of the top-left square, mirrored into all four corners: they match
 * exactly, and no pixel is visited twice (radius <= size / 2). */
void pxscale_round_565(uint16_t *px, int size, int radius, uint16_t bg_top, uint16_t bg_bottom) {
	if (radius > size / 2) radius = size / 2;
	if (radius <= 0) return;
	const uint8_t *cover = cover_of(radius);
	for (int y = 0; y < radius; y++) {
		uint16_t *top = px + (size_t)y * (size_t)size, *bottom = px + (size_t)(size - 1 - y) * (size_t)size;
		for (int x = 0; x < radius; x++) {
			uint32_t a = cover ? cover[y * radius + x] : (uint32_t)coverage(x, y, radius);
			if (a == ROUND_SS * ROUND_SS) break; /* the rest of the row is nearer the centre: inside */
			int l = x, r = size - 1 - x;
			top[l] = blend_565(top[l], bg_top, a);
			top[r] = blend_565(top[r], bg_top, a);
			bottom[l] = blend_565(bottom[l], bg_bottom, a);
			bottom[r] = blend_565(bottom[r], bg_bottom, a);
		}
	}
}

void pxscale_round_565_over(uint16_t *px, int size, int radius, pxscale_bg_fn bg, void *ud) {
	if (radius > size / 2) radius = size / 2;
	if (radius <= 0) return;
	const uint8_t *cover = cover_of(radius);
	for (int y = 0; y < radius; y++) {
		int b = size - 1 - y;
		uint16_t *top = px + (size_t)y * (size_t)size, *bottom = px + (size_t)b * (size_t)size;
		for (int x = 0; x < radius; x++) {
			uint32_t a = cover ? cover[y * radius + x] : (uint32_t)coverage(x, y, radius);
			if (a == ROUND_SS * ROUND_SS) break; /* the rest of the row is nearer the centre: inside */
			int l = x, r = size - 1 - x;
			top[l] = blend_565(top[l], bg(l, y, ud), a);
			top[r] = blend_565(top[r], bg(r, y, ud), a);
			bottom[l] = blend_565(bottom[l], bg(l, b, ud), a);
			bottom[r] = blend_565(bottom[r], bg(r, b, ud), a);
		}
	}
}
