#define _GNU_SOURCE /* syncfs */
#include "src/library/thumb.h"

#include "src/core/uigate.h"
#include "src/library/thumb_jpeg.h"
#include "src/library/thumb_png.h"
#include "src/library/thumb_square.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* The pixels go to the file as they are in memory: little-endian RGB565. */
#if !defined(__BYTE_ORDER__) || __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "thumb.c writes .r1t pixels in host order: little-endian hosts only"
#endif

const int thumb_sizes[THUMB_SIZES] = {64, 160, 220, 400};
#define THUMB_MAX 400

/* The most bytes a JPEG may have; a PNG may have THUMB_PNG_MAX_BYTES. Neither
 * has a pixel limit: each is read as it decodes and averaged row by row into
 * its 400, a JPEG scaled by its DCT first (thumb_jpeg, up to a shorter side of
 * 8000; thumb_png, up to 8000 a side). */
#define MAX_BYTES (8u << 20)

static void set_err(char *err, size_t errlen, const char *msg) {
	if (err && errlen)
		snprintf(err, errlen, "%s", msg);
}

static int64_t now_us(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

/* Adds the time since start to *field (when times is not NULL); returns
 * now, for the next. */
static int64_t lap_us(int64_t *field, int64_t start) {
	int64_t t = now_us();
	if (field)
		*field += t - start;
	return t;
}

/* --- scaling: an s x s RGB square to n x n --------------------------------- */

/* Area average (s >= n): each output pixel is the mean of the source area it
 * covers (thumb_square, which the decoders average their rows with too). */
static bool scale_area(const uint8_t *src, int s, int n, uint8_t **dst) {
	square_t q;
	bool ok = square_init(&q, (uint32_t)s, (uint32_t)s, n, false);
	for (int y = 0; ok && y < s; y++) {
		if (y % 32 == 0)
			uigate_wait(THUMB_GATE_MS);
		square_row(&q, src + (size_t)y * (size_t)s * 3, 3, (uint32_t)y, 0, false);
	}
	if (ok) {
		square_finish(&q);
		*dst = q.out;
		q.out = NULL;
	}
	square_free(&q);
	return ok;
}

/* Bilinear (s < n), sampling at pixel centres; 8 fractional bits. */
static void scale_bilinear(const uint8_t *src, int s, int n, uint8_t *dst) {
	const size_t stride = (size_t)s * 3;
	int idx[THUMB_MAX], frac[THUMB_MAX];
	for (int o = 0; o < n; o++) {
		int pos = (2 * o + 1) * s * 256 / (2 * n) - 128;
		pos = pos < 0 ? 0 : pos;
		idx[o] = pos >> 8;
		frac[o] = pos & 255;
		if (idx[o] >= s - 1)
			idx[o] = s - 1, frac[o] = 0;
	}
	for (int oy = 0; oy < n; oy++) {
		const uint8_t *r0 = src + (size_t)idx[oy] * stride;
		const uint8_t *r1 = frac[oy] ? r0 + stride : r0;
		uint32_t fy = (uint32_t)frac[oy];
		for (int ox = 0; ox < n; ox++) {
			size_t x0 = (size_t)idx[ox] * 3, x1 = frac[ox] ? x0 + 3 : x0;
			uint32_t fx = (uint32_t)frac[ox];
			for (int c = 0; c < 3; c++) {
				uint32_t top = r0[x0 + c] * (256 - fx) + r0[x1 + c] * fx;
				uint32_t bot = r1[x0 + c] * (256 - fx) + r1[x1 + c] * fx;
				dst[((size_t)oy * n + ox) * 3 + c] = (uint8_t)((top * (256 - fy) + bot * fy + 32768) >> 16);
			}
		}
	}
}

/* --- dominant colour ------------------------------------------------------ */

/* The mean colour of the heaviest of 4096 buckets (the top 4 bits of R, G
 * and B), where a pixel weighs its chroma (max - min) + 16: vivid colours win
 * over greys. Near-black and near-white pixels are left out, unless fewer
 * than 10% of the pixels would be left. */
static bool dominant(const uint8_t *rgb, size_t pixels, uint32_t *color) {
	struct bucket {
		uint32_t weight, count, r, g, b;
	} *bk = calloc(4096, sizeof *bk);
	if (!bk)
		return false;
	size_t kept = 0;
	for (int pass = 0; pass < 2; pass++) {
		bool skip_dull = kept * 10 >= pixels; /* (pass 1) */
		for (size_t i = 0; i < pixels; i++) {
			const uint8_t *p = rgb + 3 * i;
			unsigned mx = p[0] > p[1] ? p[0] : p[1], mn = p[0] < p[1] ? p[0] : p[1];
			mx = p[2] > mx ? p[2] : mx;
			mn = p[2] < mn ? p[2] : mn;
			bool dull = mx < 24 || mn > 232;
			if (pass == 0) {
				kept += !dull;
				continue;
			}
			if (dull && skip_dull)
				continue;
			struct bucket *b = &bk[(p[0] >> 4) << 8 | (p[1] >> 4) << 4 | p[2] >> 4];
			b->weight += mx - mn + 16;
			b->count++;
			b->r += p[0];
			b->g += p[1];
			b->b += p[2];
		}
	}
	const struct bucket *best = &bk[0];
	for (int k = 1; k < 4096; k++)
		if (bk[k].weight > best->weight)
			best = &bk[k];
	uint32_t n = best->count ? best->count : 1;
	*color = (best->r + n / 2) / n << 16 | (best->g + n / 2) / n << 8 | (best->b + n / 2) / n;
	free(bk);
	return true;
}

/* ------------------------------------------------------------------------- */

static void pack565(const uint8_t *rgb, size_t pixels, uint16_t *px) {
	for (size_t i = 0; i < pixels; i++, rgb += 3)
		px[i] = (uint16_t)(((rgb[0] * 31u + 127) / 255) << 11 | ((rgb[1] * 63u + 127) / 255) << 5 |
						   (rgb[2] * 31u + 127) / 255);
}

/* --- blocks ----------------------------------------------------------------- */

/* A 565 colour's channels in 8 bits. */
static void expand565(uint16_t c, int rgb[3]) {
	int r = c >> 11, g = c >> 5 & 63, b = c & 31;
	rgb[0] = r << 3 | r >> 2;
	rgb[1] = g << 2 | g >> 4;
	rgb[2] = b << 3 | b >> 2;
}

static int clamp255(int v) {
	return v < 0 ? 0 : v > 255 ? 255 : v;
}

/* 8-bit channels to 565, as pack565 rounds them. */
static uint16_t to565(const int rgb[3]) {
	unsigned r = (unsigned)clamp255(rgb[0]), g = (unsigned)clamp255(rgb[1]), b = (unsigned)clamp255(rgb[2]);
	return (uint16_t)((r * 31u + 127) / 255 << 11 | (g * 63u + 127) / 255 << 5 | (b * 31u + 127) / 255);
}

/* The four colours of a block, in 565 (the decoder's) and in 8 bits. */
static void palette(uint16_t c0, uint16_t c1, uint16_t pal[4]) {
	unsigned r0 = c0 >> 11, g0 = c0 >> 5 & 63, b0 = c0 & 31, r1 = c1 >> 11, g1 = c1 >> 5 & 63, b1 = c1 & 31;
	pal[0] = c0;
	pal[1] = c1;
	pal[2] = (uint16_t)((2 * r0 + r1 + 1) / 3 << 11 | (2 * g0 + g1 + 1) / 3 << 5 | (2 * b0 + b1 + 1) / 3);
	pal[3] = (uint16_t)((r0 + 2 * r1 + 1) / 3 << 11 | (g0 + 2 * g1 + 1) / 3 << 5 | (b0 + 2 * b1 + 1) / 3);
}

/* Each pixel's index by its place along c0 -> c1 (a third of the way rounds
 * to the mix nearer it), into *idx; returns the block's squared error against
 * the colours the decoder will show. */
static uint32_t pick(const int px[16][3], uint16_t c0, uint16_t c1, uint32_t *idx) {
	static const unsigned order[4] = {0, 2, 3, 1}; /* thirds along the line -> index */
	uint16_t pal[4];
	int col[4][3], d[3];
	palette(c0, c1, pal);
	for (int j = 0; j < 4; j++)
		expand565(pal[j], col[j]);
	int32_t len2 = 0; /* (at most 3 x 255 x 255, as is a dot product: 32 bits do) */
	for (int k = 0; k < 3; k++) {
		d[k] = col[1][k] - col[0][k];
		len2 += d[k] * d[k];
	}
	uint32_t err = 0, out = 0; /* (not *idx in the loop: it may alias px) */
	for (int i = 0; i < 16; i++) {
		/* round(3 dot / len2) by comparisons: no division per pixel */
		int32_t dot6 = 0;
		for (int k = 0; k < 3; k++)
			dot6 += (px[i][k] - col[0][k]) * d[k];
		dot6 *= 6;
		unsigned t = (dot6 >= len2) + (dot6 >= 3 * len2) + (dot6 >= 5 * len2);
		unsigned j = len2 ? order[t] : 0;
		out |= (uint32_t)j << (2 * i);
		for (int k = 0; k < 3; k++)
			err += (uint32_t)((px[i][k] - col[j][k]) * (px[i][k] - col[j][k]));
	}
	*idx = out;
	return err;
}

/* The coder's effort, measured on the R1 (a noisy 400 px photo, the worst
 * case: 82 ms; 8 rounds and 2 refinements took 115 ms for 0.2 dB more). */
#define AXIS_ROUNDS 3  /* of power iteration */
#define REFINES 1	   /* least-squares refinements of the endpoints */
#define REFINE_ABOVE 432 /* a block's squared error (16 x 3 x 9: 3 levels a channel) */

/* One block: endpoints from the colours' principal axis, then least-squares
 * refinements of them, each kept when it lowers the error. */
static void encode_block(const uint16_t *src, int stride, uint8_t out[8]) {
	int px[16][3], sum[3] = {0, 0, 0};
	bool flat = true;
	for (int i = 0; i < 16; i++) {
		uint16_t c = src[(i / 4) * stride + i % 4];
		flat = flat && c == src[0];
		expand565(c, px[i]);
		for (int k = 0; k < 3; k++)
			sum[k] += px[i][k];
	}
	uint16_t c0 = src[0], c1 = src[0];
	uint32_t idx = 0;
	if (!flat) {
		/* The covariance (x 16), then the axis by power iteration. */
		int32_t cov[6] = {0}; /* (at most 16 x 4080 x 4080) */
		for (int i = 0; i < 16; i++) {
			int d[3];
			for (int k = 0; k < 3; k++)
				d[k] = 16 * px[i][k] - sum[k];
			cov[0] += d[0] * d[0], cov[1] += d[0] * d[1], cov[2] += d[0] * d[2];
			cov[3] += d[1] * d[1], cov[4] += d[1] * d[2], cov[5] += d[2] * d[2];
		}
		/* It starts from the covariance's column of the widest channel: never
		 * at right angles to the spread, as (1, 1, 1) is to red against blue.
		 * Integers alone: the R1 has no FPU, and emulated floats made a cover's
		 * coding take 40 times as long as on a PC. */
		static const int col[3][3] = {{0, 1, 2}, {1, 3, 4}, {2, 4, 5}};
		int wide = cov[0] >= cov[3] && cov[0] >= cov[5] ? 0 : cov[3] >= cov[5] ? 1 : 2;
		/* The covariance scaled below 2^18 and the axis below 2^11, so that
		 * their products fit 32 bits (64-bit arithmetic is a library call on
		 * MIPS32). */
		uint32_t m = 0;
		for (int k = 0; k < 6; k++)
			m |= (uint32_t)(cov[k] < 0 ? -cov[k] : cov[k]);
		int cshift = 32 - __builtin_clz(m) - 18;
		for (int k = 0; cshift > 0 && k < 6; k++)
			cov[k] >>= cshift;
		int32_t ax[3];
		for (int k = 0; k < 3; k++)
			ax[k] = cov[col[wide][k]];
		for (int it = 0;; it++) {
			uint32_t am = 0;
			for (int k = 0; k < 3; k++)
				am |= (uint32_t)(ax[k] < 0 ? -ax[k] : ax[k]);
			int shift = am ? 32 - __builtin_clz(am) - 11 : 0;
			for (int k = 0; shift > 0 && k < 3; k++)
				ax[k] >>= shift;
			if (it == AXIS_ROUNDS || !am)
				break;
			int32_t n[3];
			for (int k = 0; k < 3; k++)
				n[k] = cov[col[k][0]] * ax[0] + cov[col[k][1]] * ax[1] + cov[col[k][2]] * ax[2];
			memcpy(ax, n, sizeof ax);
		}
		/* t: 16 times each colour's offset from the mean, along the axis, now
		 * below 2^7 so that the endpoints' sums below fit 32 bits too. */
		for (int k = 0; k < 3; k++)
			ax[k] /= 16;
		int32_t lo = 0, hi = 0, a2 = ax[0] * ax[0] + ax[1] * ax[1] + ax[2] * ax[2];
		for (int i = 0; i < 16; i++) {
			int32_t t = 0;
			for (int k = 0; k < 3; k++)
				t += (16 * px[i][k] - sum[k]) * ax[k];
			lo = i == 0 || t < lo ? t : lo;
			hi = i == 0 || t > hi ? t : hi;
		}
		int e0[3], e1[3];
		for (int k = 0; k < 3; k++) {
			/* mean + ax * (t / 16) / a2, rounded */
			int32_t den = 16 * (a2 ? a2 : 1), p = sum[k] * (den / 16) + ax[k] * hi, q = sum[k] * (den / 16) + ax[k] * lo;
			e0[k] = (int)((2 * p + (p < 0 ? -den : den)) / (2 * den));
			e1[k] = (int)((2 * q + (q < 0 ? -den : den)) / (2 * den));
		}
		c0 = to565(e0);
		c1 = to565(e1);
		uint32_t best = pick(px, c0, c1, &idx);
		/* Least squares: given the indices, the endpoints minimising the error,
		 * in thirds (w is c0's weight, 3 - w c1's). */
		static const int w0[4] = {3, 0, 2, 1};
		for (int it = 0; it < REFINES && best > REFINE_ABOVE; it++) {
			int32_t aa = 0, ab = 0, bb = 0, as[3] = {0, 0, 0}, bs[3] = {0, 0, 0}; /* (small: 32 bits do) */
			for (int i = 0; i < 16; i++) {
				int w = w0[idx >> (2 * i) & 3], v = 3 - w;
				aa += w * w, ab += w * v, bb += v * v;
				for (int k = 0; k < 3; k++)
					as[k] += w * px[i][k], bs[k] += v * px[i][k];
			}
			int32_t det = aa * bb - ab * ab;
			if (!det)
				break;
			int n0[3], n1[3];
			for (int k = 0; k < 3; k++) {
				int32_t p = 3 * (as[k] * bb - bs[k] * ab), q = 3 * (bs[k] * aa - as[k] * ab);
				n0[k] = (int)((2 * p + (p < 0 ? -det : det)) / (2 * det)); /* (det > 0) */
				n1[k] = (int)((2 * q + (q < 0 ? -det : det)) / (2 * det));
			}
			uint16_t d0 = to565(n0), d1 = to565(n1);
			uint32_t di;
			uint32_t e = pick(px, d0, d1, &di);
			if (e >= best)
				break;
			best = e, c0 = d0, c1 = d1, idx = di;
		}
	}
	out[0] = (uint8_t)c0, out[1] = (uint8_t)(c0 >> 8);
	out[2] = (uint8_t)c1, out[3] = (uint8_t)(c1 >> 8);
	for (int k = 0; k < 4; k++)
		out[4 + k] = (uint8_t)(idx >> (8 * k));
}

void thumb_bc1_encode(const uint16_t *px, int n, uint8_t *out) {
	for (int by = 0; by < n; by += 4) {
		if (by % 16 == 0) /* (a 400's 16 rows take the R1 about 3 ms) */
			uigate_wait(THUMB_GATE_MS);
		for (int bx = 0; bx < n; bx += 4, out += 8)
			encode_block(px + (size_t)by * n + bx, n, out);
	}
}

void thumb_bc1_decode(const uint8_t *in, int n, uint16_t *px) {
	for (int by = 0; by < n; by += 4) {
		uint16_t *r0 = px + (size_t)by * n;
		uint16_t *r1 = r0 + n;
		uint16_t *r2 = r1 + n;
		uint16_t *r3 = r2 + n;
		for (int bx = 0; bx < n; bx += 4, in += 8) {
			uint16_t c0 = (uint16_t)(in[0] | in[1] << 8);
			uint16_t c1 = (uint16_t)(in[2] | in[3] << 8);
			uint16_t pal[4] = {c0, c1, c0, c0};
			if (c0 != c1) {
				unsigned r0c = c0 >> 11, g0c = (c0 >> 5) & 63, b0c = c0 & 31;
				unsigned r1c = c1 >> 11, g1c = (c1 >> 5) & 63, b1c = c1 & 31;
				/* (x * 683) >> 11 is exact x / 3 for all x in 0..682 (max here is 190). */
				pal[2] = (uint16_t)((((2 * r0c + r1c + 1) * 683u) >> 11) << 11 |
									(((2 * g0c + g1c + 1) * 683u) >> 11) << 5 |
									(((2 * b0c + b1c + 1) * 683u) >> 11));
				pal[3] = (uint16_t)((((r0c + 2 * r1c + 1) * 683u) >> 11) << 11 |
									(((g0c + 2 * g1c + 1) * 683u) >> 11) << 5 |
									(((b0c + 2 * b1c + 1) * 683u) >> 11));
			}
			uint32_t idx = (uint32_t)in[4] | (uint32_t)in[5] << 8 | (uint32_t)in[6] << 16 | (uint32_t)in[7] << 24;
			r0[bx] = pal[idx & 3];
			r0[bx + 1] = pal[(idx >> 2) & 3];
			r0[bx + 2] = pal[(idx >> 4) & 3];
			r0[bx + 3] = pal[(idx >> 6) & 3];
			idx >>= 8;
			r1[bx] = pal[idx & 3];
			r1[bx + 1] = pal[(idx >> 2) & 3];
			r1[bx + 2] = pal[(idx >> 4) & 3];
			r1[bx + 3] = pal[(idx >> 6) & 3];
			idx >>= 8;
			r2[bx] = pal[idx & 3];
			r2[bx + 1] = pal[(idx >> 2) & 3];
			r2[bx + 2] = pal[(idx >> 4) & 3];
			r2[bx + 3] = pal[(idx >> 6) & 3];
			idx >>= 8;
			r3[bx] = pal[idx & 3];
			r3[bx + 1] = pal[(idx >> 2) & 3];
			r3[bx + 2] = pal[(idx >> 4) & 3];
			r3[bx + 3] = pal[(idx >> 6) & 3];
		}
	}
}

/* ------------------------------------------------------------------------- */

/* n bytes from fd at off, whatever the short reads: 0, the errno of a failed
 * read, or -1 at the file's end. */
static int pread_all(int fd, void *buf, size_t n, uint64_t off) {
	uint8_t *p = buf;
	while (n) {
		ssize_t r = pread(fd, p, n, (off_t)off);
		if (r < 0 && errno == EINTR)
			continue;
		if (r <= 0)
			return r < 0 ? errno : -1;
		p += r;
		n -= (size_t)r;
		off += (uint64_t)r;
	}
	return 0;
}

bool thumb_make(const uint8_t *data, size_t len, thumb_t out[THUMB_SIZES], char *err, size_t errlen) {
	return thumb_make_timed(data, len, NULL, out, NULL, err, errlen);
}

static bool is_png(const uint8_t *p, size_t n) {
	return p && n >= 8 && memcmp(p, "\x89PNG\r\n\x1a\n", 8) == 0;
}

/* img (s x s) made n x n, malloc'd; NULL when memory runs out. */
static uint8_t *scaled(const uint8_t *img, int s, int n) {
	uint8_t *dst = NULL;
	if (s >= n)
		return scale_area(img, s, n, &dst) ? dst : NULL;
	if ((dst = malloc((size_t)n * n * 3)))
		scale_bilinear(img, s, n, dst);
	return dst;
}

/* The four sizes from img, the centred s x s RGB square a decoder made, at
 * most THUMB_MAX (freed here); t0 is when the decode ended. A THUMB_MAX one is
 * the largest size itself, and the smaller ones are made from it; a smaller
 * cover gives every size itself. */
static bool make_sizes(uint8_t *img, int s, thumb_t out[THUMB_SIZES], thumb_times_t *times, int64_t t0, char *err,
					   size_t errlen) {
	uint32_t color = 0;
	bool ok = true;
	for (int k = 0; ok && k < THUMB_SIZES; k++) {
		int n = thumb_sizes[k];
		uigate_wait(THUMB_GATE_MS);
		uint8_t *rgb = n == s ? img : scaled(img, s, n);
		out[k].size = n;
		out[k].px = rgb ? malloc((size_t)n * n * sizeof *out[k].px) : NULL;
		ok = out[k].px != NULL;
		if (ok && k == 0) /* (thumb_sizes[0] is the 64) */
			ok = dominant(rgb, (size_t)n * n, &color);
		if (ok)
			pack565(rgb, (size_t)n * n, out[k].px);
		if (rgb != img)
			free(rgb);
	}
	free(img);
	lap_us(times ? &times->scale_us : NULL, t0);
	if (!ok) {
		thumb_free(out);
		set_err(err, errlen, "out of memory");
		return false;
	}
	for (int k = 0; k < THUMB_SIZES; k++)
		out[k].color = color;
	return true;
}

/* The cover at src, of either kind by its first bytes (head, n of them),
 * decoded and made into the sizes: what thumb_make_timed and thumb_make_file
 * share. out is empty and err "" so far. */
static bool make_src(const thumb_src_t *src, const uint8_t *head, size_t n, const char *spill_dir,
					 const atomic_bool *cancel, thumb_t out[THUMB_SIZES], thumb_times_t *times, char *err,
					 size_t errlen) {
	const bool jpeg = n >= 2 && head[0] == 0xff && head[1] == 0xd8, png = is_png(head, n);
	if (src->len > (png ? (uint64_t)THUMB_PNG_MAX_BYTES : MAX_BYTES)) {
		set_err(err, errlen, "too large");
		return false;
	}
	if (!jpeg && !png) {
		set_err(err, errlen, "not an image");
		return false;
	}
	int64_t t0 = now_us();
	uint8_t *img;
	int s, read_errno;
	const char *why = NULL;
	if (png) {
		switch (thumb_png_decode(src, THUMB_MAX, cancel, &img, &s, &read_errno)) {
		case THUMB_PNG_OK: break;
		case THUMB_PNG_NOT_IMAGE: why = "not an image"; break;
		case THUMB_PNG_CANNOT_DECODE: why = "cannot decode"; break;
		case THUMB_PNG_TOO_LARGE: why = "too large"; break;
		case THUMB_PNG_NO_MEMORY: why = "out of memory"; break;
		case THUMB_PNG_CANNOT_READ: why = "cannot read"; break;
		case THUMB_PNG_CANCELLED: why = "cancelled"; break;
		}
	} else {
		switch (thumb_jpeg_decode(src, THUMB_MAX, THUMB_MAX, THUMB_JPEG_RAM, spill_dir, cancel, &img, &s,
								  &read_errno)) {
		case THUMB_JPEG_OK: break;
		case THUMB_JPEG_NOT_IMAGE: why = "not an image"; break;
		case THUMB_JPEG_CANNOT_DECODE: why = "cannot decode"; break;
		case THUMB_JPEG_TOO_LARGE: why = "too large"; break;
		case THUMB_JPEG_NO_MEMORY: why = "out of memory"; break;
		case THUMB_JPEG_CANNOT_READ: why = "cannot read"; break;
		case THUMB_JPEG_CANCELLED: why = "cancelled"; break;
		}
	}
	t0 = lap_us(times ? &times->decode_us : NULL, t0);
	if (why && read_errno && err && errlen)
		snprintf(err, errlen, "%s: %s", why, strerror(read_errno));
	else if (why)
		set_err(err, errlen, why);
	return !why && make_sizes(img, s, out, times, t0, err, errlen);
}

bool thumb_make_timed(const uint8_t *data, size_t len, const char *spill_dir, thumb_t out[THUMB_SIZES],
					  thumb_times_t *times, char *err, size_t errlen) {
	memset(out, 0, THUMB_SIZES * sizeof *out);
	set_err(err, errlen, "");
	return make_src(&(thumb_src_t){.data = data, .len = data ? len : 0}, data, data ? len : 0, spill_dir, NULL, out,
					times, err, errlen);
}

bool thumb_make_file(int fd, uint64_t offset, uint64_t length, const char *spill_dir, const atomic_bool *cancel,
					 thumb_t out[THUMB_SIZES], thumb_times_t *times, char *err, size_t errlen) {
	memset(out, 0, THUMB_SIZES * sizeof *out);
	set_err(err, errlen, "");
	struct stat st;
	uint8_t head[8];
	int e = fstat(fd, &st) == 0 ? 0 : errno;
	if (!e && length == 0) {
		set_err(err, errlen, "empty");
		return false;
	}
	if (!e && (offset > (uint64_t)st.st_size || length > (uint64_t)st.st_size - offset))
		e = -1;
	const size_t n = length < sizeof head ? (size_t)length : sizeof head;
	if (!e)
		e = pread_all(fd, head, n, offset); /* (-1: the file shrank since its size was read) */
	if (e) {
		if (e == -1)
			set_err(err, errlen, "cut short");
		else if (err && errlen)
			snprintf(err, errlen, "cannot read: %s", strerror(e));
		return false;
	}
	/* (a file that shrinks from here on is one that cannot be decoded) */
	return make_src(&(thumb_src_t){.fd = fd, .offset = offset, .len = length}, head, n, spill_dir, cancel, out, times,
					err, errlen);
}

void thumb_free(thumb_t out[THUMB_SIZES]) {
	for (int k = 0; k < THUMB_SIZES; k++) {
		free(out[k].px);
		out[k].px = NULL;
		out[k].size = 0;
	}
}

/* --- .r1c files ------------------------------------------------------------ */

#define HEADER 16

_Static_assert(HEADER + 400 * 400 / 2 + 220 * 220 / 2 + 160 * 160 / 2 + 64 * 64 * 2 == THUMB_FILE_BYTES,
			   "a .r1c's length");

static void put16(uint8_t *p, uint32_t v) {
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v) {
	put16(p, v);
	put16(p + 2, v >> 16);
}

/* thumb_sizes[k]'s place in a .r1c: the 64 (k 0) raw, the others in blocks,
 * the largest first. Its length goes to *len. */
static size_t slot_at(int k, size_t *len) {
	size_t at = HEADER;
	for (int j = THUMB_SIZES - 1; j >= k; j--) {
		size_t n = (size_t)thumb_sizes[j] * (size_t)thumb_sizes[j];
		*len = j == 0 ? n * 2 : n / 2;
		at += j > k ? *len : 0;
	}
	return at;
}

/* The k of a size, or -1. */
static int size_index(int size) {
	for (int k = 0; k < THUMB_SIZES; k++)
		if (thumb_sizes[k] == size)
			return k;
	return -1;
}

/* n bytes to fd, whatever the short writes. */
static bool write_all(int fd, const void *buf, size_t n) {
	const uint8_t *p = buf;
	while (n) {
		ssize_t w = write(fd, p, n);
		if (w < 0 && errno == EINTR)
			continue;
		if (w <= 0)
			return false;
		p += w;
		n -= (size_t)w;
	}
	return true;
}

/* n bytes from fd at off, whatever the short reads; false at the end. */
static bool read_all_at(int fd, void *buf, size_t n, off_t off) {
	return pread_all(fd, buf, n, (uint64_t)off) == 0;
}

/* A slot's bytes (n, a multiple of 4) as a 16-bit sum, never 0; seeded with the cover's colour, so that the header's is
 * covered too. Not against tampering: against the parts of a file a power cut
 * left unwritten. */
static uint32_t slot_sum(const uint8_t *p, size_t n, uint32_t color) {
	uint32_t h = 2166136261u ^ color;
	for (size_t i = 0; i < n; i += 4) {
		uint32_t w;
		memcpy(&w, p + i, 4); /* (little-endian, as the file) */
		h = (h ^ w) * 16777619u;
		h ^= h >> 15;
	}
	h = (h ^ h >> 16) & 0xffff;
	return h ? h : 1;
}

static uint32_t get32(const uint8_t *p) {
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* Slot k, whole at p, is what the header's sum says. A file from before the
 * sums has zeros there: each was synced before it got its name, and is taken
 * as it is. */
static bool slot_good(const uint8_t hdr[HEADER], int k, const uint8_t *p, size_t n) {
	const uint32_t want = (uint32_t)hdr[8 + 2 * k] | (uint32_t)hdr[9 + 2 * k] << 8;
	if (want == 0)
		return get32(hdr + 8) == 0 && get32(hdr + 12) == 0;
	return slot_sum(p, n, get32(hdr + 4)) == want;
}

/* buf's n bytes to path: through "<path>.tmp", then renamed; synced between
 * the two when sync. False (errno set) leaves no .tmp. */
static bool write_file(const char *path, const uint8_t *buf, size_t n, bool sync, thumb_times_t *times) {
	char tmp[1100];
	if (snprintf(tmp, sizeof tmp, "%s.tmp", path) >= (int)sizeof tmp) {
		errno = ENAMETOOLONG;
		return false;
	}
	int64_t t0 = now_us();
	int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	bool ok = fd >= 0 && write_all(fd, buf, n);
	t0 = lap_us(times ? &times->write_us : NULL, t0);
	if (ok && sync) {
		ok = fsync(fd) == 0;
		if (times)
			times->syncs++;
		t0 = lap_us(times ? &times->sync_us : NULL, t0);
	}
	if (fd >= 0 && close(fd) != 0 && ok)
		ok = false;
	if (ok && rename(tmp, path) != 0)
		ok = false;
	if (!ok) {
		int e = errno;
		unlink(tmp); /* (ENOENT when it was never made) */
		errno = e;
	}
	lap_us(times ? &times->write_us : NULL, t0);
	return ok;
}

static bool write_set(const char *covers_dir, uint64_t key, const thumb_t t[THUMB_SIZES], bool sync,
					  thumb_times_t *times) {
	for (int k = 0; k < THUMB_SIZES; k++) {
		if (!t[k].px || t[k].size != thumb_sizes[k]) {
			errno = EINVAL;
			return false;
		}
	}
	char path[1080];
	thumb_path(path, sizeof path, covers_dir, key);
	if (strlen(path) + 1 >= sizeof path) {
		errno = ENAMETOOLONG;
		return false;
	}
	uint8_t *buf = malloc(THUMB_FILE_BYTES);
	if (!buf) {
		errno = ENOMEM;
		return false;
	}
	int64_t t0 = now_us();
	memset(buf, 0, HEADER);
	memcpy(buf, "R1C1", 4);
	put32(buf + 4, t[0].color);
	for (int k = 0; k < THUMB_SIZES; k++) {
		size_t len, at = slot_at(k, &len);
		if (k == 0)
			memcpy(buf + at, t[k].px, len); /* (little-endian, as the file) */
		else
			thumb_bc1_encode(t[k].px, t[k].size, buf + at);
		put16(buf + 8 + 2 * k, slot_sum(buf + at, len, t[0].color));
	}
	lap_us(times ? &times->encode_us : NULL, t0);
	uigate_wait(THUMB_GATE_MS);
	bool ok = write_file(path, buf, THUMB_FILE_BYTES, sync, times);
	int e = errno;
	free(buf);
	errno = e;
	return ok;
}

bool thumb_write_set(const char *covers_dir, uint64_t key, const thumb_t t[THUMB_SIZES], thumb_times_t *times) {
	return write_set(covers_dir, key, t, false, times);
}

bool thumb_sync(const char *covers_dir, thumb_times_t *times) {
	int64_t t0 = now_us();
	int fd = open(covers_dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	bool ok = fd >= 0 && syncfs(fd) == 0;
	int e = errno;
	if (fd >= 0)
		close(fd);
	if (times)
		times->syncs++;
	lap_us(times ? &times->sync_us : NULL, t0);
	errno = e;
	return ok;
}

bool thumb_write_test(const char *covers_dir, uint64_t key, const thumb_t *t) {
	int at = size_index(t->size);
	thumb_t set[THUMB_SIZES];
	bool ok = at >= 0;
	for (int k = 0; k < THUMB_SIZES; k++) {
		int n = thumb_sizes[k];
		set[k] = (thumb_t){n, t->color, k == at ? t->px : calloc((size_t)n * n, sizeof *t->px)};
		ok = ok && set[k].px;
	}
	ok = ok && thumb_write_set(covers_dir, key, set, NULL);
	for (int k = 0; k < THUMB_SIZES; k++)
		if (k != at)
			free(set[k].px);
	return ok;
}

/* What reading a .r1c gave: damaged is the file's own fault (its length, its
 * magic, a sum), which reading it again will not mend; unread, a read (or
 * memory) that failed. */
typedef enum { R1C_GOOD, R1C_DAMAGED, R1C_UNREAD } r1c_t;

static r1c_t open_r1c(int fd, uint8_t hdr[HEADER], struct stat *st) {
	if (fstat(fd, st) != 0)
		return R1C_UNREAD;
	if (st->st_size != THUMB_FILE_BYTES)
		return R1C_DAMAGED;
	if (!read_all_at(fd, hdr, HEADER, 0))
		return R1C_UNREAD;
	return memcmp(hdr, "R1C1", 4) == 0 ? R1C_GOOD : R1C_DAMAGED;
}

/* Deletes the damaged file at path, so that the cover is made again: a pass
 * takes a file that is there for a cover that is. Not one that took its place
 * since it was opened (st). */
static void remove_damaged(const char *path, const struct stat *st) {
	struct stat now;
	if (stat(path, &now) == 0 && now.st_ino == st->st_ino && now.st_size == st->st_size && now.st_mtime == st->st_mtime)
		unlink(path);
}

bool thumb_read(const char *path, int size, uint16_t *px, uint32_t *color) {
	int k = size_index(size);
	if (k < 0)
		return false;
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return false;
	struct stat st;
	uint8_t hdr[HEADER];
	r1c_t r = open_r1c(fd, hdr, &st);
	if (r == R1C_GOOD && px) {
		size_t len, at = slot_at(k, &len);
		uint8_t *b = k == 0 ? (uint8_t *)px : malloc(len); /* (the 64 is stored as it is) */
		if (!b || !read_all_at(fd, b, len, (off_t)at))
			r = R1C_UNREAD;
		else if (!slot_good(hdr, k, b, len))
			r = R1C_DAMAGED;
		else if (k != 0)
			thumb_bc1_decode(b, size, px);
		if (k != 0)
			free(b);
	}
	close(fd);
	if (r == R1C_DAMAGED)
		remove_damaged(path, &st);
	if (r == R1C_GOOD && color)
		*color = get32(hdr + 4);
	return r == R1C_GOOD;
}

bool thumb_check(const char *path, uint32_t *color) {
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return false;
	struct stat st;
	uint8_t hdr[HEADER];
	r1c_t r = open_r1c(fd, hdr, &st);
	const bool sums = r == R1C_GOOD && (get32(hdr + 8) || get32(hdr + 12));
	uint8_t *b = sums ? malloc(THUMB_FILE_BYTES) : NULL;
	if (sums && (!b || !read_all_at(fd, b, THUMB_FILE_BYTES, 0)))
		r = R1C_UNREAD;
	for (int k = 0; sums && r == R1C_GOOD && k < THUMB_SIZES; k++) {
		size_t len, at = slot_at(k, &len);
		if (!slot_good(hdr, k, b + at, len))
			r = R1C_DAMAGED;
	}
	free(b);
	close(fd);
	if (r == R1C_DAMAGED)
		remove_damaged(path, &st);
	if (r == R1C_GOOD && color)
		*color = get32(hdr + 4);
	return r == R1C_GOOD;
}

/* --- the old files ---------------------------------------------------------- */

bool thumb_old_write(const char *path, const thumb_t *t) {
	if (!t->px || t->size <= 0 || t->size > 0xffff)
		return false;
	size_t n = (size_t)t->size * (size_t)t->size * sizeof *t->px;
	uint8_t *buf = malloc(HEADER + n);
	if (!buf)
		return false;
	memset(buf, 0, HEADER);
	memcpy(buf, "R1T1", 4);
	put16(buf + 4, (uint32_t)t->size);
	put16(buf + 6, (uint32_t)t->size);
	put32(buf + 8, t->color);
	memcpy(buf + HEADER, t->px, n);
	bool ok = write_file(path, buf, HEADER + n, false, NULL);
	free(buf);
	return ok;
}

bool thumb_old_read(const char *path, int size, uint16_t *px, uint32_t *color) {
	FILE *f = fopen(path, "rb");
	if (!f)
		return false;
	size_t n = size > 0 ? (size_t)size * (size_t)size : 0;
	uint8_t hdr[HEADER];
	struct stat st;
	bool ok = n && fstat(fileno(f), &st) == 0 && (uint64_t)st.st_size == HEADER + n * 2 &&
			  fread(hdr, 1, HEADER, f) == HEADER && memcmp(hdr, "R1T1", 4) == 0 &&
			  (hdr[4] | hdr[5] << 8) == size && (hdr[6] | hdr[7] << 8) == size;
	if (ok && px)
		ok = fread(px, sizeof *px, n, f) == n;
	fclose(f);
	if (ok && color)
		*color = (uint32_t)hdr[8] | (uint32_t)hdr[9] << 8 | (uint32_t)hdr[10] << 16 | (uint32_t)hdr[11] << 24;
	return ok;
}

void thumb_old_path(char *buf, size_t cap, const char *covers_dir, uint64_t key, int size) {
	snprintf(buf, cap, "%s/%016" PRIx64 "-%d.r1t", covers_dir, key, size);
}

bool thumb_convert(const char *covers_dir, uint64_t key, uint32_t *color, thumb_times_t *times) {
	thumb_t t[THUMB_SIZES];
	char path[THUMB_SIZES][1100];
	memset(t, 0, sizeof t);
	bool ok = true;
	for (int k = 0; ok && k < THUMB_SIZES; k++) {
		int n = thumb_sizes[k];
		thumb_old_path(path[k], sizeof path[k], covers_dir, key, n);
		t[k] = (thumb_t){n, 0, malloc((size_t)n * n * sizeof *t[k].px)};
		if (!t[k].px) {
			errno = ENOMEM;
			ok = false;
		} else if (!thumb_old_read(path[k], n, t[k].px, &t[k].color)) {
			errno = access(path[k], F_OK) == 0 ? EINVAL : ENOENT;
			ok = false;
		}
	}
	ok = ok && write_set(covers_dir, key, t, true, times); /* (on the card before they go) */
	int e = errno;
	if (ok) {
		*color = t[0].color;
		for (int k = 0; k < THUMB_SIZES; k++)
			unlink(path[k]);
	}
	thumb_free(t);
	errno = e;
	return ok;
}

/* --- names ---------------------------------------------------------------- */

/* FNV-1a, 64 bits. */
static uint64_t fnv(uint64_t h, const void *data, size_t n) {
	const uint8_t *p = data;
	for (size_t i = 0; i < n; i++)
		h = (h ^ p[i]) * 0x100000001b3ull;
	return h;
}

/* v as n little-endian bytes. */
static uint64_t fnv_le(uint64_t h, uint64_t v, int n) {
	uint8_t b[8];
	for (int i = 0; i < n; i++)
		b[i] = (uint8_t)(v >> (8 * i));
	return fnv(h, b, (size_t)n);
}

uint64_t thumb_key(const char *rel_path, uint64_t offset, uint32_t length, int64_t mtime, int64_t size) {
	uint64_t h = fnv(0xcbf29ce484222325ull, rel_path, strlen(rel_path) + 1); /* with its NUL */
	h = fnv_le(h, offset, 8);
	h = fnv_le(h, length, 4);
	h = fnv_le(h, (uint64_t)mtime, 8);
	return fnv_le(h, (uint64_t)size, 8);
}

void thumb_path(char *buf, size_t cap, const char *covers_dir, uint64_t key) {
	snprintf(buf, cap, "%s/%016" PRIx64 ".r1c", covers_dir, key);
}
