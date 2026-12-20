#include "src/library/thumb.h"
#include "src/library/thumb_png.h"
#include "test.h"
#include "third_party/stb/stb_image.h"

#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* PNG covers through thumb_png: the fixtures are made here, by a small
 * encoder over miniz (built into the library for libspng), and checked
 * against stb_image's whole decode (tests/unit/stb_image_ref.c), averaged as
 * thumb.c's scale_area averages. */

/* miniz's (third_party/miniz), declared here rather than through miniz.h. */
unsigned long mz_crc32(unsigned long crc, const unsigned char *ptr, size_t buf_len);
int mz_compress2(unsigned char *dst, unsigned long *dst_len, const unsigned char *src, unsigned long src_len,
				 int level);
unsigned long mz_compressBound(unsigned long src_len);

/* --- an encoder --------------------------------------------------------- */

typedef struct {
	uint32_t w, h;
	int depth, ctype; /* PNG's: 0 grey, 2 RGB, 3 palette, 4 grey + alpha, 6 RGBA */
	bool interlace;   /* (depth 8 or 16 only) */
	const uint8_t *plte; /* ctype 3: nplte RGB entries */
	int nplte;
	const uint8_t *trns; /* ntrns bytes, as the chunk holds them; NULL: none */
	int ntrns;
	const char *extra; /* "name": an ancillary chunk of extra_len bytes before IDAT (NULL: none) */
	size_t extra_len;
} spec_t;

/* A spec_t: width, height, depth, colour type, then any other fields. */
#define SPEC(W, H, D, T, ...) (&(spec_t){.w = (W), .h = (H), .depth = (D), .ctype = (T), __VA_ARGS__})

static int channels(int ctype) {
	return ctype == 0 || ctype == 3 ? 1 : ctype == 2 ? 3 : ctype == 4 ? 2 : 4;
}

static size_t row_bytes(const spec_t *sp, uint32_t w) {
	return ((size_t)w * (size_t)channels(sp->ctype) * (size_t)sp->depth + 7) / 8;
}

static void be32(uint8_t *p, uint32_t v) {
	p[0] = (uint8_t)(v >> 24), p[1] = (uint8_t)(v >> 16), p[2] = (uint8_t)(v >> 8), p[3] = (uint8_t)v;
}

typedef struct {
	uint8_t *p;
	size_t n, cap;
} buf_t;

static bool put(buf_t *b, const void *data, size_t n) {
	if (b->n + n > b->cap) {
		size_t cap = (b->n + n) * 2;
		uint8_t *p = realloc(b->p, cap);
		if (!p)
			return false;
		b->p = p, b->cap = cap;
	}
	if (data)
		memcpy(b->p + b->n, data, n);
	else
		memset(b->p + b->n, 0, n);
	b->n += n;
	return true;
}

static bool chunk(buf_t *b, const char *type, const uint8_t *data, size_t n) {
	uint8_t head[8], crc[4];
	be32(head, (uint32_t)n);
	memcpy(head + 4, type, 4);
	size_t at = b->n + 4;
	if (!put(b, head, 8) || !put(b, data, n))
		return false;
	be32(crc, (uint32_t)mz_crc32(0, b->p + at, n + 4));
	return put(b, crc, 4);
}

static int paeth(int a, int b, int c) {
	int p = a + b - c, pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
	return pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
}

/* One (sub)image's rows, filtered (each row's filter its index mod 5) after
 * the filter bytes, into f. */
static void filter_rows(const uint8_t *raw, size_t rb, uint32_t rows, size_t bpp, buf_t *f) {
	for (uint32_t y = 0; y < rows; y++) {
		const uint8_t *r = raw + (size_t)y * rb, *u = y ? r - rb : NULL;
		uint8_t ft = (uint8_t)(y % 5);
		if (!put(f, &ft, 1) || !put(f, NULL, rb))
			return;
		uint8_t *o = f->p + f->n - rb;
		for (size_t i = 0; i < rb; i++) {
			int a = i >= bpp ? r[i - bpp] : 0, b = u ? u[i] : 0, c = u && i >= bpp ? u[i - bpp] : 0;
			int pred = ft == 0 ? 0 : ft == 1 ? a : ft == 2 ? b : ft == 3 ? (a + b) / 2 : paeth(a, b, c);
			o[i] = (uint8_t)(r[i] - pred);
		}
	}
}

static const uint8_t adam7[7][4] = {{0, 0, 8, 8}, {4, 0, 8, 8}, {0, 4, 4, 8}, {2, 0, 4, 4},
									{0, 2, 2, 4}, {1, 0, 2, 2}, {0, 1, 1, 2}}; /* x0, y0, dx, dy */

/* The PNG of raw (sp->h rows of row_bytes(sp, w), the PNG's own sample
 * layout), malloc'd. idat_max: the largest IDAT chunk (the stream is split
 * into several). */
static uint8_t *encode(const spec_t *sp, const uint8_t *raw, size_t idat_max, size_t *len) {
	buf_t b = {0}, f = {0};
	put(&b, "\x89PNG\r\n\x1a\n", 8);
	uint8_t ihdr[13];
	be32(ihdr, sp->w), be32(ihdr + 4, sp->h);
	ihdr[8] = (uint8_t)sp->depth, ihdr[9] = (uint8_t)sp->ctype, ihdr[10] = 0, ihdr[11] = 0;
	ihdr[12] = sp->interlace;
	chunk(&b, "IHDR", ihdr, 13);
	if (sp->plte)
		chunk(&b, "PLTE", sp->plte, (size_t)sp->nplte * 3);
	if (sp->trns)
		chunk(&b, "tRNS", sp->trns, (size_t)sp->ntrns);
	if (sp->extra) {
		uint8_t *x = calloc(1, sp->extra_len + 1);
		if (x)
			chunk(&b, sp->extra, x, sp->extra_len);
		free(x);
	}
	const size_t rb = row_bytes(sp, sp->w);
	const size_t bpp = sp->depth >= 8 ? (size_t)channels(sp->ctype) * (size_t)sp->depth / 8 : 1; /* (the filters') */
	if (!sp->interlace) {
		filter_rows(raw, rb, sp->h, bpp ? bpp : 1, &f);
	} else {
		for (int p = 0; p < 7; p++) {
			uint32_t x0 = adam7[p][0], y0 = adam7[p][1], dx = adam7[p][2], dy = adam7[p][3];
			uint32_t pw = sp->w > x0 ? (sp->w - x0 + dx - 1) / dx : 0, ph = sp->h > y0 ? (sp->h - y0 + dy - 1) / dy : 0;
			if (!pw || !ph)
				continue;
			size_t prb = pw * bpp;
			uint8_t *sub = malloc(prb * ph);
			if (!sub)
				continue;
			for (uint32_t y = 0; y < ph; y++)
				for (uint32_t x = 0; x < pw; x++)
					memcpy(sub + y * prb + x * bpp, raw + (size_t)(y0 + y * dy) * rb + (size_t)(x0 + x * dx) * bpp, bpp);
			filter_rows(sub, prb, ph, bpp, &f);
			free(sub);
		}
	}
	unsigned long zn = mz_compressBound((unsigned long)f.n);
	uint8_t *z = malloc(zn);
	/* (stored blocks for the largest: compressing 27 MB under ASan takes seconds) */
	if (z && mz_compress2(z, &zn, f.p, (unsigned long)f.n, f.n > (4u << 20) ? 0 : 1) == 0)
		for (size_t at = 0; at < zn; at += idat_max)
			chunk(&b, "IDAT", z + at, zn - at < idat_max ? zn - at : idat_max);
	free(z);
	free(f.p);
	chunk(&b, "IEND", NULL, 0);
	*len = b.n;
	return b.p;
}

/* A sample of the test picture at (x, y), channel c, in 0..max: gradients,
 * a few hard edges and noise, so that averaging and every filter matter. */
static unsigned sample(uint32_t x, uint32_t y, int c, unsigned max) {
	uint32_t hsh = (x * 73856093u) ^ (y * 19349663u) ^ ((uint32_t)c * 83492791u);
	hsh = (hsh ^ (hsh >> 13)) * 0x5bd1e995u;
	unsigned v = (x * 7 + y * 3 + (unsigned)c * 50) % 256;
	if ((x / 97 + y / 61) % 3 == 0)
		v = 255 - v;
	v = (v * 3 + (hsh >> 24)) / 4;
	return max == 255 ? v : v * 257 + (hsh >> 8 & 0xff);
}

/* The test picture in sp's layout (palette images: index = the first
 * channel's sample mod nplte; grey: the first channel; alpha its own). */
static uint8_t *picture(const spec_t *sp) {
	const size_t rb = row_bytes(sp, sp->w);
	uint8_t *raw = calloc(sp->h, rb);
	if (!raw)
		return NULL;
	const int ch = channels(sp->ctype);
	for (uint32_t y = 0; y < sp->h; y++) {
		uint8_t *r = raw + (size_t)y * rb;
		for (uint32_t x = 0; x < sp->w; x++)
			for (int c = 0; c < ch; c++) {
				size_t i = (size_t)x * (size_t)ch + (size_t)c;
				if (sp->depth == 16) {
					unsigned v = sample(x, y, c, 65535);
					r[2 * i] = (uint8_t)(v >> 8), r[2 * i + 1] = (uint8_t)v;
				} else if (sp->depth == 8) {
					r[i] = (uint8_t)(sp->ctype == 3 ? sample(x, y, 0, 255) % (unsigned)sp->nplte : sample(x, y, c, 255));
				} else {
					unsigned levels = 1u << sp->depth;
					unsigned v = sp->ctype == 3 ? sample(x, y, 0, 255) % (unsigned)sp->nplte : sample(x, y, c, 255) * levels / 256;
					size_t bit = i * (size_t)sp->depth;
					r[bit / 8] |= (uint8_t)(v << (8 - sp->depth - bit % 8));
				}
			}
	}
	return raw;
}

/* --- the reference: stb's decode, flattened, cropped and averaged ------- */

/* The centred square of the PNG at data as stb decodes it (alpha flattened
 * over black, as thumb.c did before thumb_png), averaged to n when larger,
 * exactly as scale_area does: *side gets its side. */
static uint8_t *reference(const uint8_t *data, size_t len, int n, int *side) {
	int w, h, comp;
	*side = 0;
	if (!stbi_info_from_memory(data, (int)len, &w, &h, &comp))
		return NULL;
	int want = comp == 2 || comp == 4 ? 4 : 3;
	uint8_t *img = stbi_load_from_memory(data, (int)len, &w, &h, &comp, want);
	if (!img)
		return NULL;
	const int s = w < h ? w : h, left = (w - s) / 2, top = (h - s) / 2;
	n = s < n ? s : n;
	uint8_t *out = malloc((size_t)n * n * 3);
	uint64_t *acc = calloc((size_t)n * 3, sizeof *acc);
	for (int oy = 0; out && acc && oy < n; oy++) {
		memset(acc, 0, (size_t)n * 3 * sizeof *acc);
		for (int y = oy * s / n; y < s && (uint64_t)y * n < (uint64_t)(oy + 1) * s; y++) {
			uint64_t ylo = (uint64_t)y * n > (uint64_t)oy * s ? (uint64_t)y * n : (uint64_t)oy * s;
			uint64_t yhi = (uint64_t)(y + 1) * n < (uint64_t)(oy + 1) * s ? (uint64_t)(y + 1) * n : (uint64_t)(oy + 1) * s;
			for (int ox = 0; ox < n; ox++)
				for (int x = ox * s / n; x < s && (uint64_t)x * n < (uint64_t)(ox + 1) * s; x++) {
					uint64_t xlo = (uint64_t)x * n > (uint64_t)ox * s ? (uint64_t)x * n : (uint64_t)ox * s;
					uint64_t xhi =
						(uint64_t)(x + 1) * n < (uint64_t)(ox + 1) * s ? (uint64_t)(x + 1) * n : (uint64_t)(ox + 1) * s;
					const uint8_t *p = img + ((size_t)(top + y) * (size_t)w + (size_t)(left + x)) * (size_t)want;
					for (int c = 0; c < 3; c++) {
						unsigned v = want == 4 ? (p[c] * p[3] + 127u) / 255 : p[c];
						acc[(size_t)ox * 3 + (size_t)c] += v * (xhi - xlo) * (yhi - ylo);
					}
				}
		}
		const uint64_t total = n == s ? 1 : (uint64_t)s * (uint64_t)s;
		for (int k = 0; k < n * 3; k++)
			out[(size_t)oy * n * 3 + (size_t)k] =
				(uint8_t)(n == s ? acc[k] / ((uint64_t)n * n) : (acc[k] + total / 2) / total);
	}
	free(acc);
	stbi_image_free(img);
	*side = n;
	return out;
}

static thumb_png_result_t decode_mem(const uint8_t *data, size_t len, uint8_t **rgb, int *side) {
	return thumb_png_decode(&(thumb_src_t){.data = data, .len = len}, 400, NULL, rgb, side, NULL);
}

/* The largest |a - b| over n bytes, and their mean into *mean. */
static int max_diff(const uint8_t *a, const uint8_t *b, size_t n, double *mean) {
	int most = 0;
	uint64_t sum = 0;
	for (size_t i = 0; i < n; i++) {
		int d = abs(a[i] - b[i]);
		most = d > most ? d : most;
		sum += (uint64_t)d;
	}
	*mean = (double)sum / (double)n;
	return most;
}

/* sp's picture encoded, decoded by thumb_png and by the reference: the two
 * must agree within tolerance (0: the same bytes). The decoder's peak memory
 * into *peak (unless NULL). */
static void check_against_stb(const spec_t *sp, int tolerance, size_t *peak) {
	uint8_t *raw = picture(sp);
	size_t len = 0;
	uint8_t *png = raw ? encode(sp, raw, 1 << 16, &len) : NULL;
	CHECK(png != NULL);
	uint8_t *got = NULL, *want = NULL;
	int side = 0, want_side = 0;
	thumb_png_result_t r = png ? decode_mem(png, len, &got, &side) : THUMB_PNG_NO_MEMORY;
	if (peak)
		*peak = thumb_png_peak();
	want = png ? reference(png, len, 400, &want_side) : NULL;
	CHECK(r == THUMB_PNG_OK && want != NULL && side == want_side);
	if (r == THUMB_PNG_OK && want && side == want_side) {
		double mean;
		int most = max_diff(got, want, (size_t)side * side * 3, &mean);
		if (most > tolerance || mean > 0.25)
			fprintf(stderr, "thumb_png %ux%u depth %d type %d%s: max diff %d, mean %.3f\n", sp->w, sp->h, sp->depth,
					sp->ctype, sp->interlace ? " interlaced" : "", most, mean);
		CHECK(most <= tolerance && mean <= 0.25);
	}
	free(got);
	free(want);
	free(png);
	free(raw);
}

/* --- the tests ------------------------------------------------------------- */

static void test_png_formats_match_stb(void) {
	/* Under 400 (copied as they are) and over (averaged), every colour type */
	static const uint8_t plte[16 * 3] = {0,   0,   0,   255, 0,   0,   0,   255, 0,   0,   0,  255, 255, 255, 0,  255,
										 0,   255, 0,   255, 255, 255, 255, 255, 128, 128, 128, 64,  32,  16,  10, 200,
										 100, 50,  150, 250, 30,  60,  90,  120, 150, 180, 210, 240, 20,  220, 70, 170};
	static const uint8_t ptrns[5] = {0, 128, 255, 64, 10};      /* palette alpha */
	static const uint8_t gtrns[2] = {0, 77}, g16trns[2] = {0x4d, 0x07}; /* a grey key */
	static const uint8_t rgbtrns[6] = {0, 10, 0, 20, 0, 30};
	const uint32_t w = 120, h = 80;
	check_against_stb(SPEC(w, h, 8, 2), 0, NULL);
	check_against_stb(SPEC(w, h, 8, 6), 0, NULL);
	check_against_stb(SPEC(w, h, 8, 0), 0, NULL);
	check_against_stb(SPEC(w, h, 8, 4), 0, NULL);
	check_against_stb(SPEC(w, h, 16, 2), 0, NULL);
	check_against_stb(SPEC(w, h, 16, 6), 0, NULL);
	check_against_stb(SPEC(w, h, 8, 3, .plte = plte, .nplte = 16, .trns = ptrns, .ntrns = 5), 0, NULL);
	check_against_stb(SPEC(w, h, 4, 3, .plte = plte, .nplte = 16), 0, NULL);
	check_against_stb(SPEC(w, h, 1, 0), 0, NULL);
	check_against_stb(SPEC(w, h, 2, 0), 0, NULL);
	check_against_stb(SPEC(w, h, 8, 0, .trns = gtrns, .ntrns = 2), 0, NULL);
	check_against_stb(SPEC(w, h, 16, 0, .trns = g16trns, .ntrns = 2), 0, NULL);
	check_against_stb(SPEC(w, h, 8, 2, .trns = rgbtrns, .ntrns = 6), 0, NULL);
	/* Downscaling (> 400): representative 8-bit RGB and 16-bit RGBA */
	check_against_stb(SPEC(601, 451, 8, 2), 0, NULL);
	check_against_stb(SPEC(601, 451, 16, 6), 0, NULL);
}

static void test_png_interlaced(void) {
	/* Copied (under 400): the same bytes as stb's; averaged, within a level
	 * (the passes' shares are rounded) */
	check_against_stb(SPEC(300, 200, 8, 2, .interlace = true), 0, NULL);
	check_against_stb(SPEC(37, 5, 8, 6, .interlace = true), 0, NULL); /* some passes empty */
	check_against_stb(SPEC(803, 611, 8, 2, .interlace = true), 1, NULL);
	check_against_stb(SPEC(601, 650, 16, 6, .interlace = true), 1, NULL);
}

static int64_t now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* sp's picture as a PNG, malloc'd. */
static uint8_t *make_png(const spec_t *sp, size_t *len) {
	uint8_t *raw = picture(sp);
	uint8_t *png = raw ? encode(sp, raw, 1 << 16, len) : NULL;
	free(raw);
	CHECK(png != NULL);
	return png;
}

static void test_png_3000_bounded(void) {
	/* 3000 x 3000 (27 MB of pixels, which stb held twice over): under 256 KB
	 * beside the 400; interlaced, the 400's cells (2 bytes a channel) and
	 * under 256 KB more, and within a level of the other */
	uint8_t *rgb[2] = {NULL, NULL};
	size_t peak[2] = {0, 0};
	int64_t ms[2] = {0, 0};
	const spec_t *sp[2] = {SPEC(1600, 1600, 8, 2), SPEC(1600, 1600, 8, 2, .interlace = true)};
	uint8_t *raw = picture(sp[0]);
	CHECK(raw != NULL);
	for (int i = 0; raw && i < 2; i++) {
		size_t len = 0;
		uint8_t *png = encode(sp[i], raw, 1 << 16, &len);
		int side = 0;
		int64_t t0 = now_ms();
		CHECK(png && decode_mem(png, len, &rgb[i], &side) == THUMB_PNG_OK && side == 400);
		ms[i] = now_ms() - t0;
		peak[i] = thumb_png_peak();
		free(png);
	}
	free(raw);
	CHECK(peak[0] < (256 << 10));
	CHECK(peak[1] > 400 * 400 * 6 && peak[1] < 400 * 400 * 6 + (256 << 10));
	double mean = 0;
	CHECK(rgb[0] && rgb[1] && max_diff(rgb[0], rgb[1], 400 * 400 * 3, &mean) <= 1 && mean < 0.25);
	printf("thumb_png: 3000 x 3000 RGB in %lld ms, %zu KB; interlaced %lld ms, %zu KB (ASan, libspng at -O1)\n",
		   (long long)ms[0], peak[0] >> 10, (long long)ms[1], peak[1] >> 10);
	free(rgb[0]);
	free(rgb[1]);
}

/* Finds chunk type's header (its length's first byte) in png, or NULL. */
static uint8_t *find_chunk(uint8_t *png, size_t len, const char *type) {
	for (size_t at = 8; at + 12 <= len;) {
		uint32_t n = (uint32_t)png[at] << 24 | (uint32_t)png[at + 1] << 16 | (uint32_t)png[at + 2] << 8 | png[at + 3];
		if (memcmp(png + at + 4, type, 4) == 0)
			return png + at;
		at += 12 + (size_t)n;
	}
	return NULL;
}

static void test_png_damaged(void) {
	size_t len = 0;
	uint8_t *png = make_png(SPEC(500, 500, 8, 2), &len);
	if (!png)
		return;
	uint8_t *rgb;
	int side;
	CHECK(decode_mem(png, len, &rgb, &side) == THUMB_PNG_OK && side == 400);
	uint8_t *whole = rgb;
	/* Cut short anywhere: no image before the IHDR is whole, cannot decode
	 * after (a cut in the IEND alone loses nothing) */
	const size_t cuts[] = {0, 4, 8, 20, 33, 40, len / 2, len - 40};
	for (size_t i = 0; i < sizeof cuts / sizeof *cuts; i++) {
		thumb_png_result_t r = decode_mem(png, cuts[i], &rgb, &side);
		CHECK(r == (cuts[i] < 33 ? THUMB_PNG_NOT_IMAGE : THUMB_PNG_CANNOT_DECODE) && rgb == NULL);
	}
	/* CRCs are not checked (stb did not): a bad one in IHDR or IDAT decodes */
	uint8_t *ihdr = find_chunk(png, len, "IHDR"), *idat = find_chunk(png, len, "IDAT");
	CHECK(ihdr && idat);
	if (ihdr && idat) {
		ihdr[8 + 13] ^= 0xff;
		uint32_t n = (uint32_t)idat[0] << 24 | (uint32_t)idat[1] << 16 | (uint32_t)idat[2] << 8 | idat[3];
		idat[8 + n] ^= 0xff;
		CHECK(decode_mem(png, len, &rgb, &side) == THUMB_PNG_OK && whole && memcmp(rgb, whole, 400 * 400 * 3) == 0);
		free(rgb);
		/* A damaged deflate stream cannot */
		memset(idat + 8 + n / 2, 0xff, 64);
		CHECK(decode_mem(png, len, &rgb, &side) == THUMB_PNG_CANNOT_DECODE);
		/* Nor a bad IHDR value: no image */
		ihdr[8 + 8] = 7; /* depth 7 */
		CHECK(decode_mem(png, len, &rgb, &side) == THUMB_PNG_NOT_IMAGE);
	}
	free(whole);
	free(png);
	/* An unknown critical chunk is refused, an unknown ancillary one skipped */
	png = make_png(SPEC(50, 50, 8, 2, .extra = "abCD", .extra_len = 10), &len);
	CHECK(png && decode_mem(png, len, &rgb, &side) == THUMB_PNG_OK);
	free(rgb);
	free(png);
	png = make_png(SPEC(50, 50, 8, 2, .extra = "ABCD", .extra_len = 10), &len);
	CHECK(png && decode_mem(png, len, &rgb, &side) == THUMB_PNG_CANNOT_DECODE);
	free(png);
	/* Not a PNG at all */
	CHECK(decode_mem((const uint8_t *)"\x89PNG\r\n\x1a", 7, &rgb, &side) == THUMB_PNG_NOT_IMAGE);
	CHECK(decode_mem((const uint8_t *)"GIF89a\0\0\0\0", 10, &rgb, &side) == THUMB_PNG_NOT_IMAGE);
}

/* Sets a chunk's CRC right after its bytes changed. */
static void fix_crc(uint8_t *c) {
	uint32_t n = (uint32_t)c[0] << 24 | (uint32_t)c[1] << 16 | (uint32_t)c[2] << 8 | c[3];
	be32(c + 8 + n, (uint32_t)mz_crc32(0, c + 4, (size_t)n + 4));
}

static void test_png_limits(void) {
	uint8_t *rgb;
	int side;
	/* 8001 a side: too large, before any row */
	size_t len = 0;
	uint8_t *png = make_png(SPEC(8001, 8, 8, 0), &len);
	CHECK(png && decode_mem(png, len, &rgb, &side) == THUMB_PNG_TOO_LARGE && thumb_png_peak() < (64 << 10));
	free(png);
	/* 8000 x 8000 declared with a 1 x 1's data: cannot decode, at once, the
	 * rows' buffers aside */
	png = make_png(SPEC(1, 1, 8, 2), &len);
	uint8_t *ihdr = png ? find_chunk(png, len, "IHDR") : NULL;
	if (ihdr) {
		be32(ihdr + 8, 8000), be32(ihdr + 12, 8000);
		fix_crc(ihdr);
		int64_t t0 = now_ms();
		CHECK(decode_mem(png, len, &rgb, &side) == THUMB_PNG_CANNOT_DECODE);
		CHECK(now_ms() - t0 < 1000 && thumb_png_peak() < (256 << 10));
		/* 8000 x 8000 at 16 bits RGBA: 512 MB of rows, over THUMB_PNG_MAX_RAW */
		ihdr[8 + 8] = 16, ihdr[8 + 9] = 6;
		fix_crc(ihdr);
		CHECK(decode_mem(png, len, &rgb, &side) == THUMB_PNG_TOO_LARGE);
	}
	free(png);
	/* A 1 x 1 whose stream inflates to 16 MiB of zeros past the pixel: only
	 * the pixel is inflated */
	buf_t b = {0};
	png = make_png(SPEC(1, 1, 8, 2), &len);
	uint8_t *idat = png ? find_chunk(png, len, "IDAT") : NULL;
	if (idat) {
		/* the same 1 x 1, its IDAT replaced: a stored block of the pixel, then
		 * a fixed-code block of a literal 0 and 258-byte copies of it */
		put(&b, png, (size_t)(idat - png));
		const size_t copies = (16u << 20) / 258;
		size_t zn = 2 + 5 + 4 + (3 + 8 + copies * 13 + 7 + 7) / 8 + 4;
		uint8_t *z = calloc(1, zn);
		if (z) {
			z[0] = 0x78, z[1] = 0x01;
			z[2] = 0x00, z[3] = 4, z[4] = 0, z[5] = 0xfb, z[6] = 0xff; /* stored, not last: 4 bytes */
			memcpy(z + 7, "\0\x30\x60\xc0", 4);                        /* filter 0, a blue pixel */
			size_t bit = 11 * 8;
#define BIT(v) (z[bit / 8] |= (uint8_t)((v) << (bit % 8)), bit++)
			BIT(1), BIT(1), BIT(0); /* last, fixed codes */
			for (int i = 7; i >= 0; i--)
				BIT((0x30 >> i) & 1); /* literal 0 */
			for (size_t c = 0; c < copies; c++) {
				for (int i = 7; i >= 0; i--)
					BIT((0xc5 >> i) & 1); /* length 258 */
				for (int i = 4; i >= 0; i--)
					BIT(0); /* distance 1 */
			}
			for (int i = 0; i < 7; i++)
				BIT(0); /* end of block */
#undef BIT
			chunk(&b, "IDAT", z, zn);
			chunk(&b, "IEND", NULL, 0);
			int64_t t0 = now_ms();
			CHECK(decode_mem(b.p, b.n, &rgb, &side) == THUMB_PNG_OK && side == 1);
			CHECK(rgb && rgb[0] == 0x30 && rgb[1] == 0x60 && rgb[2] == 0xc0);
			CHECK(now_ms() - t0 < 1000 && thumb_png_peak() < (256 << 10));
			free(rgb);
		}
		free(z);
	}
	free(b.p);
	free(png);
	/* A large ancillary chunk is skipped, never read or held */
	png = make_png(SPEC(64, 64, 8, 2, .extra = "iTXt", .extra_len = 2u << 20), &len);
	CHECK(png && decode_mem(png, len, &rgb, &side) == THUMB_PNG_OK && side == 64 && thumb_png_peak() < (128 << 10));
	free(rgb);
	free(png);
}

/* fixture: a temporary file holding pad bytes, the PNG, then pad bytes;
 * its fd (or -1) and the PNG's offset. */
static int padded_file(const uint8_t *png, size_t len, size_t pad, char *path, uint64_t *offset) {
	strcpy(path, "/tmp/r1pngXXXXXX");
	int fd = mkstemp(path);
	CHECK(fd >= 0);
	if (fd < 0)
		return -1;
	uint8_t *junk = malloc(pad);
	for (size_t i = 0; junk && i < pad; i++)
		junk[i] = (uint8_t)(i * 31 + 7);
	bool ok = junk && write(fd, junk, pad) == (ssize_t)pad && write(fd, png, len) == (ssize_t)len &&
			  write(fd, junk, pad) == (ssize_t)pad;
	CHECK(ok);
	free(junk);
	*offset = pad;
	return fd;
}

static void test_png_from_file(void) {
	/* An embedded cover: the PNG in the middle of a file, read a window at a
	 * time, gives what it gives from memory */
	size_t len = 0;
	uint8_t *png = make_png(SPEC(900, 900, 8, 6, .extra = "zTXt", .extra_len = 100000), &len);
	if (!png)
		return;
	char path[32];
	uint64_t off;
	int fd = padded_file(png, len, 100003, path, &off);
	uint8_t *a = NULL, *b = NULL;
	int sa = 0, sb = 0;
	CHECK(decode_mem(png, len, &a, &sa) == THUMB_PNG_OK);
	CHECK(fd >= 0 && thumb_png_decode(&(thumb_src_t){.fd = fd, .offset = off, .len = len}, 400, NULL, &b, &sb,
									  NULL) == THUMB_PNG_OK);
	CHECK(a && b && sa == 400 && sb == 400 && memcmp(a, b, 400 * 400 * 3) == 0);
	free(b);
	/* thumb_make_file: the same thumbnails as thumb_make */
	thumb_t m[THUMB_SIZES], f[THUMB_SIZES];
	char err[64];
	CHECK(thumb_make(png, len, m, err, sizeof err));
	CHECK(fd >= 0 && thumb_make_file(fd, off, len, NULL, NULL, f, NULL, err, sizeof err));
	for (int k = 0; k < THUMB_SIZES; k++)
		CHECK(m[k].px && f[k].px && m[k].color == f[k].color &&
			  memcmp(m[k].px, f[k].px, (size_t)thumb_sizes[k] * thumb_sizes[k] * 2) == 0);
	thumb_free(m);
	thumb_free(f);
	/* Past the file's end: cut short; empty; cancelled */
	CHECK(!thumb_make_file(fd, off + 2 * 100003, len, NULL, NULL, f, NULL, err, sizeof err));
	CHECK(strcmp(err, "cut short") == 0 && f[0].px == NULL);
	CHECK(!thumb_make_file(fd, off, 0, NULL, NULL, f, NULL, err, sizeof err) && strcmp(err, "empty") == 0);
	atomic_bool cancel = true;
	CHECK(!thumb_make_file(fd, off, len, NULL, &cancel, f, NULL, err, sizeof err) && strcmp(err, "cancelled") == 0);
	/* A file that cannot be read */
	CHECK(!thumb_make_file(-1, 0, len, NULL, NULL, f, NULL, err, sizeof err) &&
		  strncmp(err, "cannot read", 11) == 0);
	free(a);
	free(png);
	if (fd >= 0)
		close(fd);
	unlink(path);
}

void run_thumb_png_tests(void) {
	RUN(test_png_formats_match_stb);
	RUN(test_png_interlaced);
	RUN(test_png_3000_bounded);
	RUN(test_png_damaged);
	RUN(test_png_limits);
	RUN(test_png_from_file);
}
