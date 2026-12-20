#include "src/library/thumb_png.h"

#include "src/core/uigate.h"
#include "src/library/thumb_square.h"
#include "third_party/spng/spng.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* --- memory: libspng's (and miniz's, through it) capped, ours counted ---- */

/* What libspng holds on this thread, the most it may (THUMB_PNG_LIB_RAM),
 * and whether it asked past that; ours, and the peak of both. Each block of
 * libspng's carries its size in the HEAD bytes before it (which keep
 * malloc's alignment). */
#define HEAD 16
static _Thread_local size_t lib_held, own_held, peak;
static _Thread_local bool over;

size_t thumb_png_peak(void) {
	return peak;
}

static void note_peak(void) {
	if (lib_held + own_held > peak)
		peak = lib_held + own_held;
}

static bool lib_fits(size_t n) {
	if (n > SIZE_MAX - HEAD || n > THUMB_PNG_LIB_RAM || lib_held > THUMB_PNG_LIB_RAM - n) {
		over = true;
		return false;
	}
	return true;
}

static void *lib_malloc(size_t n) {
	unsigned char *p = lib_fits(n) ? malloc(n + HEAD) : NULL;
	if (!p)
		return NULL;
	*(size_t *)p = n;
	lib_held += n;
	note_peak();
	return p + HEAD;
}

static void *lib_calloc(size_t count, size_t size) {
	if (size && count > SIZE_MAX / size) {
		over = true;
		return NULL;
	}
	void *p = lib_malloc(count * size);
	if (p)
		memset(p, 0, count * size);
	return p;
}

static void lib_free(void *q) {
	if (!q)
		return;
	unsigned char *p = (unsigned char *)q - HEAD;
	lib_held -= *(size_t *)p;
	free(p);
}

static void *lib_realloc(void *q, size_t n) {
	if (!q)
		return lib_malloc(n);
	unsigned char *p = (unsigned char *)q - HEAD;
	size_t old = *(size_t *)p;
	if (!lib_fits(n)) /* (old is in lib_held: both count, as realloc may hold both) */
		return NULL;
	unsigned char *r = realloc(p, n + HEAD);
	if (!r)
		return NULL;
	*(size_t *)r = n;
	lib_held = lib_held - old + n;
	note_peak();
	return r + HEAD;
}

/* Ours: plain malloc, counted. */
static void *own_alloc(size_t n) {
	void *p = malloc(n);
	if (p) {
		own_held += n;
		note_peak();
	}
	return p;
}

static void own_free(void *p, size_t n) {
	if (p) {
		free(p);
		own_held -= n;
	}
}

/* --- the input, and the chunks libspng is shown -------------------------- */

#define WINDOW (32 << 10) /* a file is read this much at a time */

typedef struct {
	thumb_src_t src;
	uint64_t pos;        /* the next byte of the PNG to read: 0..src.len */
	uint8_t *win;        /* a file's bytes [win_pos, win_pos + win_n) of the PNG */
	uint64_t win_pos;
	size_t win_n;
	int err;             /* a failed read's errno */
	bool cut;            /* the file ended before src.len */
	/* The filter: the bytes of a chunk (or the signature) still to hand over
	 * unchanged, after its header's head[head_at..head_n). */
	uint64_t keep;
	uint8_t head[8];
	unsigned head_at, head_n;
} reader_t;

/* n bytes of the PNG at r->pos into dst: 0, or SPNG_IO_EOF at its end (or
 * the file's), SPNG_IO_ERROR when the file cannot be read. */
static int take(reader_t *r, uint8_t *dst, size_t n) {
	if (n > r->src.len - r->pos)
		return SPNG_IO_EOF;
	if (r->src.data) {
		memcpy(dst, r->src.data + r->pos, n);
		r->pos += n;
		return 0;
	}
	while (n) {
		if (r->pos < r->win_pos || r->pos >= r->win_pos + r->win_n) {
			uint64_t want = r->src.len - r->pos < WINDOW ? r->src.len - r->pos : WINDOW;
			ssize_t got;
			do
				got = pread(r->src.fd, r->win, (size_t)want, (off_t)(r->src.offset + r->pos));
			while (got < 0 && errno == EINTR);
			if (got < 0) {
				r->err = errno;
				return SPNG_IO_ERROR;
			}
			if (got == 0) {
				r->cut = true;
				return SPNG_IO_EOF;
			}
			r->win_pos = r->pos;
			r->win_n = (size_t)got;
		}
		size_t at = (size_t)(r->pos - r->win_pos), k = r->win_n - at < n ? r->win_n - at : n;
		memcpy(dst, r->win + at, k);
		dst += k;
		n -= k;
		r->pos += k;
	}
	return 0;
}

/* libspng's read callback: the PNG with every ancillary chunk but tRNS left
 * out (skipped, not read). The critical ones (an unknown one too: libspng
 * refuses it) are handed over whole. */
static int read_fn(spng_ctx *ctx, void *user, void *dst, size_t length) {
	(void)ctx;
	reader_t *r = user;
	uint8_t *d = dst;
	while (length) {
		if (r->head_at < r->head_n) {
			size_t k = r->head_n - r->head_at < length ? r->head_n - r->head_at : length;
			memcpy(d, r->head + r->head_at, k);
			r->head_at += k, d += k, length -= k;
			continue;
		}
		if (r->keep) {
			size_t k = r->keep < length ? (size_t)r->keep : length;
			int e = take(r, d, k);
			if (e)
				return e;
			r->keep -= k, d += k, length -= k;
			continue;
		}
		uint8_t h[8];
		int e = take(r, h, 8);
		if (e)
			return e;
		uint64_t body = ((uint64_t)h[0] << 24 | (uint64_t)h[1] << 16 | (uint64_t)h[2] << 8 | h[3]) + 4; /* + CRC */
		if (!(h[4] & 0x20) || memcmp(h + 4, "tRNS", 4) == 0) {
			memcpy(r->head, h, 8);
			r->head_at = 0, r->head_n = 8;
			r->keep = body;
		} else {
			r->pos = body < r->src.len - r->pos ? r->pos + body : r->src.len;
		}
	}
	return 0;
}

/* --- the decode ----------------------------------------------------------- */

static const uint8_t signature[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};

/* The result of a libspng error e, given the reader's and the allocator's
 * state; before (true) an IHDR was read, a damaged file is no image. */
static thumb_png_result_t failure(int e, const reader_t *r, bool before) {
	if (e == SPNG_IO_ERROR && r->err)
		return THUMB_PNG_CANNOT_READ;
	if (e == SPNG_EUSER_WIDTH || e == SPNG_EUSER_HEIGHT || e == SPNG_ECHUNK_LIMITS || (e == SPNG_EMEM && over))
		return THUMB_PNG_TOO_LARGE;
	if (e == SPNG_EMEM)
		return THUMB_PNG_NO_MEMORY;
	return before ? THUMB_PNG_NOT_IMAGE : THUMB_PNG_CANNOT_DECODE;
}

static thumb_png_result_t decode(spng_ctx *ctx, reader_t *r, square_t *q, int max_side, const atomic_bool *cancel,
								 uint8_t **row, size_t *row_cap) {
	if (spng_set_png_stream(ctx, read_fn, r) || spng_set_image_limits(ctx, THUMB_PNG_MAX_SIDE, THUMB_PNG_MAX_SIDE) ||
		spng_set_chunk_limits(ctx, 64 << 10, 256 << 10) || spng_set_crc_action(ctx, SPNG_CRC_USE, SPNG_CRC_USE))
		return THUMB_PNG_NO_MEMORY;
	struct spng_ihdr ihdr;
	int e = spng_get_ihdr(ctx, &ihdr);
	if (e)
		return failure(e, r, true);
	static const unsigned channels[7] = {1, 0, 3, 1, 2, 0, 4};
	uint64_t row_bytes = ((uint64_t)ihdr.width * channels[ihdr.color_type % 7] * ihdr.bit_depth + 7) / 8;
	if ((uint64_t)ihdr.height * (row_bytes + 1) > THUMB_PNG_MAX_RAW)
		return THUMB_PNG_TOO_LARGE;
	struct spng_trns trns;
	bool alpha = ihdr.color_type == SPNG_COLOR_TYPE_GRAYSCALE_ALPHA ||
				 ihdr.color_type == SPNG_COLOR_TYPE_TRUECOLOR_ALPHA;
	e = alpha ? 0 : spng_get_trns(ctx, &trns); /* (reads the chunks up to the first IDAT) */
	if (e && e != SPNG_ECHUNKAVAIL)
		return failure(e, r, false);
	alpha = alpha || !e;
	const int fmt = alpha ? SPNG_FMT_RGBA8 : SPNG_FMT_RGB8, bpp = alpha ? 4 : 3;
	const bool interlaced = ihdr.interlace_method != SPNG_INTERLACE_NONE;
	*row_cap = (size_t)ihdr.width * (size_t)bpp;
	if (!(*row = own_alloc(*row_cap)) || !square_init(q, ihdr.width, ihdr.height, max_side, interlaced))
		return THUMB_PNG_NO_MEMORY;
	own_held += q->held; /* (the decode's state ends with this count) */
	note_peak();
	e = spng_decode_image(ctx, NULL, 0, fmt, SPNG_DECODE_TRNS | SPNG_DECODE_PROGRESSIVE);
	if (e)
		return failure(e, r, false);
	for (unsigned rows = 1;; rows++) {
		struct spng_row_info ri;
		e = spng_get_row_info(ctx, &ri);
		if (e == SPNG_EOI)
			break;
		if (!e)
			e = spng_decode_scanline(ctx, *row, *row_cap);
		if (e && e != SPNG_EOI)
			return failure(e, r, false);
		square_row(q, *row, bpp, ri.row_num, ri.pass, interlaced);
		if (e == SPNG_EOI)
			break;
		if (rows % 16 == 0) {
			if (cancel && atomic_load(cancel))
				return THUMB_PNG_CANCELLED;
			uigate_wait(THUMB_GATE_MS);
		}
	}
	square_finish(q);
	return THUMB_PNG_OK;
}

thumb_png_result_t thumb_png_decode(const thumb_src_t *src, int max_side, const atomic_bool *cancel,
									uint8_t **rgb, int *side, int *read_errno) {
	*rgb = NULL;
	*side = 0;
	if (read_errno)
		*read_errno = 0;
	lib_held = own_held = peak = 0;
	over = false;
	reader_t r = {.src = *src, .keep = 8};
	uint8_t sig[8];
	if (!src->data)
		r.win = own_alloc(WINDOW);
	if (!src->data && !r.win)
		return THUMB_PNG_NO_MEMORY;
	int e = take(&r, sig, sizeof sig);
	thumb_png_result_t res = THUMB_PNG_NOT_IMAGE;
	if (e == SPNG_IO_ERROR) {
		res = THUMB_PNG_CANNOT_READ;
	} else if (!e && memcmp(sig, signature, 8) == 0) {
		r.pos = 0;
		struct spng_alloc alloc = {lib_malloc, lib_realloc, lib_calloc, lib_free};
		spng_ctx *ctx = spng_ctx_new2(&alloc, 0);
		square_t q = {0};
		uint8_t *row = NULL;
		size_t row_cap = 0;
		res = ctx ? decode(ctx, &r, &q, max_side, cancel, &row, &row_cap) : THUMB_PNG_NO_MEMORY;
		spng_ctx_free(ctx);
		own_free(row, row_cap);
		if (res == THUMB_PNG_OK) {
			*rgb = q.out;
			*side = q.n;
			q.out = NULL;
		}
		square_free(&q);
	}
	if (res == THUMB_PNG_CANNOT_READ && read_errno)
		*read_errno = r.err;
	own_free(r.win, WINDOW);
	return res;
}
