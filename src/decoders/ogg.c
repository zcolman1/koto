#include "src/decoders/ogg.h"

#include <stdlib.h>
#include <string.h>

/* A comment longer than this is skipped, not read (a picture). */
#define COMMENT_MAX (64 * 1024)
#define PAGE_HEADER 27
#define TAIL_WINDOW (64 * 1024)

static uint32_t le32(const uint8_t *p) {
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint64_t le64(const uint8_t *p) {
	return (uint64_t)le32(p) | (uint64_t)le32(p + 4) << 32;
}

/* The bytes of one logical stream's packets, read page by page. */
typedef struct {
	FILE *f;
	uint32_t serial;
	bool have_serial;
	uint8_t lace[255]; /* the current page's segment table */
	int nseg, seg;     /* its length, and the next segment to take */
	uint32_t left;     /* bytes of the current segment not yet consumed */
	bool final;        /* the current segment ends its packet (< 255) */
	bool ended;        /* the current packet has been consumed whole */
} reader_t;

/* The next page of our stream; pages of other streams are skipped over. */
static bool next_page(reader_t *r) {
	for (;;) {
		uint8_t h[PAGE_HEADER];
		if (fread(h, 1, sizeof h, r->f) != sizeof h || memcmp(h, "OggS", 4) != 0 || h[4] != 0)
			return false;
		uint32_t serial = le32(h + 14);
		int nseg = h[26];
		if (fread(r->lace, 1, (size_t)nseg, r->f) != (size_t)nseg)
			return false;
		if (!r->have_serial) {
			r->serial = serial;
			r->have_serial = true;
		}
		if (serial == r->serial) {
			r->nseg = nseg;
			r->seg = 0;
			return true;
		}
		uint64_t body = 0;
		for (int i = 0; i < nseg; i++)
			body += r->lace[i];
		if (fseeko(r->f, (off_t)body, SEEK_CUR) != 0)
			return false;
	}
}

/* Move to the next segment (the next page when the table is used up). */
static bool next_seg(reader_t *r) {
	while (r->seg >= r->nseg)
		if (!next_page(r))
			return false;
	r->left = r->lace[r->seg++];
	r->final = r->left < 255;
	if (r->left == 0 && r->final)
		r->ended = true;
	return true;
}

/* Consume n bytes of the current packet into buf, or skip them when buf is
 * NULL. False when the packet or the file ends first. */
static bool take(reader_t *r, void *buf, uint64_t n) {
	uint8_t *out = buf;
	while (n) {
		if (r->left == 0) {
			if (r->ended || !next_seg(r))
				return false;
			continue;
		}
		uint32_t k = r->left < n ? r->left : (uint32_t)n;
		if (out) {
			if (fread(out, 1, k, r->f) != k)
				return false;
			out += k;
		} else if (fseeko(r->f, (off_t)k, SEEK_CUR) != 0) {
			return false;
		}
		r->left -= k;
		n -= k;
		if (r->left == 0 && r->final)
			r->ended = true;
	}
	return true;
}

/* Skip what is left of the current packet; the next one begins. */
static bool end_packet(reader_t *r) {
	while (!r->ended) {
		if (r->left == 0) {
			if (!next_seg(r))
				return false;
			continue;
		}
		if (!take(r, NULL, r->left))
			return false;
	}
	r->ended = false;
	return true;
}

static bool take_le32(reader_t *r, uint32_t *v) {
	uint8_t b[4];
	if (!take(r, b, 4))
		return false;
	*v = le32(b);
	return true;
}

bool ogg_read_comments(FILE *f, const char *magic, size_t mlen, ogg_comment_fn fn, void *ctx,
					   ogg_comment_sizes_t *sizes) {
	if (sizes)
		*sizes = (ogg_comment_sizes_t){0};
	if (!f || !fn || mlen > 16 || fseeko(f, 0, SEEK_SET) != 0)
		return false;
	reader_t r = {.f = f};
	if (!end_packet(&r))
		return false; /* the first packet: the identification header */
	uint8_t m[16];
	if (!take(&r, m, mlen) || memcmp(m, magic, mlen) != 0)
		return false;
	uint32_t vendor, count;
	if (!take_le32(&r, &vendor) || !take(&r, NULL, vendor) || !take_le32(&r, &count))
		return false;
	char *buf = malloc(COMMENT_MAX);
	if (!buf)
		return false;
	ogg_comment_sizes_t s = {vendor, count, 0, 0};
	bool ok = true, calling = true;
	for (uint32_t i = 0; i < count && ok; i++) {
		uint32_t n = 0;
		if (!take_le32(&r, &n)) {
			ok = false;
		} else if (n > COMMENT_MAX || !calling) {
			off_t from = ftello(f);
			ok = take(&r, NULL, n);
			off_t to = ftello(f);
			if (ok && n > COMMENT_MAX && from >= 0 && to > from)
				s.skipped += (uint64_t)(to - from);
		} else if (!take(&r, buf, n)) {
			ok = false;
		} else {
			const char *eq = memchr(buf, '=', n);
			if (eq && !fn(ctx, buf, (size_t)(eq - buf), eq + 1, n - (size_t)(eq - buf) - 1)) {
				calling = false;
				if (!sizes)
					break;
			}
		}
		s.bytes += n;
	}
	free(buf);
	if (sizes)
		*sizes = s;
	return ok;
}

bool ogg_last_granule(FILE *f, uint32_t serial, uint64_t *granule) {
	if (!f || !granule || fseeko(f, 0, SEEK_END) != 0)
		return false;
	off_t size = ftello(f);
	if (size < PAGE_HEADER)
		return false;
	size_t n = size < TAIL_WINDOW ? (size_t)size : TAIL_WINDOW;
	uint8_t *tail = malloc(n);
	if (!tail)
		return false;
	bool found = false;
	if (fseeko(f, size - (off_t)n, SEEK_SET) == 0 && fread(tail, 1, n, f) == n) {
		for (size_t i = n - PAGE_HEADER + 1; i-- > 0 && !found;) {
			const uint8_t *p = tail + i;
			if (memcmp(p, "OggS", 4) != 0 || p[4] != 0 || le32(p + 14) != serial)
				continue;
			uint64_t g = le64(p + 6);
			if (g != UINT64_MAX) { /* -1: no packet ends on this page */
				*granule = g;
				found = true;
			}
		}
	}
	free(tail);
	return found;
}
