#include "src/decoders/mp4.h"
#include "src/core/utf8.h"
#include "src/decoders/decoder_priv.h"

#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

_Static_assert(sizeof(off_t) == 8, "build with -D_FILE_OFFSET_BITS=64");

/* Refuse files whose tables would need more than this. A moov's sample sizes
 * stay on disk (MP4_WINDOW): a 100-hour book holds about 130 KB. A fragmented
 * file's are held, a little over 2 bytes a sample: about 4 M samples, 26
 * hours of 44.1 kHz AAC-LC (24 at 48 kHz), less with short fragments (12 bytes
 * a fragment). The R1 has about 19 MB free while it plays, and two tracks are
 * open at a gapless join. */
#define MP4_MAX_ALLOC (8u << 20)
/* A moov's samples at most: 64 M is over 400 hours of 44.1 kHz AAC. */
#define MP4_MAX_SAMPLES (64u << 20)
/* From this many samples on (12 minutes of 44.1 kHz AAC, a 128 KB stsz) the sizes are not read at open: a 22-hour
 * book's are 7 MB, 0.3 s from the card. Its samples are found through their chunk instead (by_chunk). That needs the
 * chunks' layout in memory, 12 bytes a change of samples per chunk, and at most MP4_MAX_PER_CHUNK sizes read to place
 * a sample in its chunk (ffmpeg puts 1 MB in a chunk); a file past either limit is read whole, as a short one is. */
#define MP4_CHUNKED_SAMPLES 32768
#define MP4_MAX_LAYOUT 16384
#define MP4_MAX_PER_CHUNK 16384
/* Boxes visited in mp4_open, against files made of millions of tiny boxes. A
 * fragmented file visits about 8 a fragment: this allows 125000 fragments, 35
 * hours of 1 s ones. */
#define MP4_MAX_BOXES 1000000
#define MP4_MAX_TRAKS 32
#define MP4_MAX_CHAPTERS 1024
#define MP4_ASC_MAX 64
/* ALAC's cookie: the 24-byte ALACSpecificConfig, and its channel layout
 * after it when present. */
#define MP4_COOKIE_MAX 64
/* A running byte total is kept every 2^MP4_PREFIX_SHIFT samples, so locating a
 * sample adds at most 127 sizes; every 2^MP4_DISK_SHIFT when the sizes stay
 * on disk, read MP4_WINDOW at a time (aligned, so one read serves a total's
 * span; a 32-bit stsz's window is 16 KiB of the file). */
#define MP4_PREFIX_SHIFT 7
#define MP4_DISK_SHIFT 10
#define MP4_WINDOW 4096
/* Table entries are read in blocks of this many bytes. */
#define MP4_BLOCK 4096

#define FOURCC(a, b, c, d) ((uint32_t)(a) << 24 | (uint32_t)(b) << 16 | (uint32_t)(c) << 8 | (uint32_t)(d))

/* A box: payload [body, end). */
typedef struct {
	uint32_t type;
	uint64_t body;
	uint64_t end;
} box_t;

/* Where a trak's boxes are, found by the walk before anything is loaded. */
typedef struct {
	uint32_t id;
	uint32_t handler;
	uint32_t timescale;
	uint64_t duration; /* mdhd's, in timescale units (0: unknown) */
	box_t stsd, stts, stsc, stsz, stz2, stco, co64, elst, chap; /* end == 0: absent */
} trak_info_t;

typedef struct {
	uint32_t first_sample;
	uint32_t delta;
	uint64_t first_time;
} stts_run_t;

/* A stretch of chunks with the same samples per chunk (0: none of the track's, left out of the count). */
typedef struct {
	uint32_t first_chunk; /* 0-based */
	uint32_t per;
	uint32_t first_sample;
} layout_run_t;

/* A track's sample tables. Sample i is at run_base[r] + prefix(i) (mod 2^64)
 * for the last run r with run_first[r] <= i: a run is a stretch of chunks laid
 * out back to back, so one base serves all of its samples. With layout (a long
 * moov track: MP4_CHUNKED_SAMPLES), there are no runs and no prefix: sample i
 * is at its chunk's offset, read from the stco or co64, plus the sizes of the
 * chunk's samples before it. */
typedef struct {
	uint32_t count;      /* samples the stsz, stts and chunks all cover */
	uint32_t n_sizes;    /* entries in sizes, or on disk (stsz's count) */
	uint32_t const_size; /* nonzero: every sample is this size and sizes is NULL */
	uint16_t *sizes;
	uint64_t *prefix; /* prefix[b]: bytes in samples [0, b << shift) */
	uint8_t shift;    /* MP4_PREFIX_SHIFT, or MP4_DISK_SHIFT with field */
	uint8_t field;    /* nonzero: the sizes stay on disk, field bits each from at (sizes is NULL) */
	uint64_t at;
	uint16_t *win;    /* field: entries [win_first, win_first + win_n) */
	uint32_t win_first, win_n;
	uint32_t memo_i;  /* field: prefix(memo_i) is memo_sum (UINT32_MAX: none); with layout, from the chunk's first sample */
	uint64_t memo_sum;
	layout_run_t *layout;
	uint32_t n_layout, cap_layout;
	uint8_t co_size;  /* layout: bytes an entry of the chunk offset table at co_at */
	uint64_t co_at;
	uint32_t memo_chunk; /* layout: the chunk at memo_off (UINT32_MAX: none) */
	uint64_t memo_off;
	uint32_t max_size;
	stts_run_t *stts;
	uint32_t n_stts, cap_stts;
	uint64_t duration;
	uint32_t *run_first;
	uint64_t *run_base;
	uint32_t n_runs, cap_first, cap_base;
} table_t;

/* The boxes are read through blocks of their own, by pread, rather than
 * through f's stdio buffer: glibc fills that whole buffer at every seek out of
 * it (and at a seek to the end), and sizes it by st_blksize, which an exFAT
 * card gives as its cluster size, often 128 KiB, or as the decoder set it. The
 * tags of a track with its moov first lie in about four 4 KiB blocks. */
#define TAGS_BLOCK 4096
#define TAGS_BLOCKS 8

typedef struct {
	int fd;
	uint64_t tick;
	uint64_t at[TAGS_BLOCKS];   /* each slot's block: its offset in the file */
	uint64_t used[TAGS_BLOCKS]; /* when the slot was last used; 0: empty */
	size_t len[TAGS_BLOCKS];    /* bytes held (fewer at the end of the file) */
	uint8_t data[TAGS_BLOCKS][TAGS_BLOCK];
} blocks_t;

struct mp4 {
	FILE *f;
	blocks_t *blocks; /* while opening, and in the tag readers: f is read through these */
	int fd;           /* f's, -1 for a stream without one (read through f alone) */
	uint64_t file_size;
	uint64_t fpos; /* where f is, while fpos_known */
	bool fpos_known;
	size_t bytes, peak;
	unsigned boxes;
	char msg[160];

	table_t t;
	uint32_t timescale, channels;
	mp4_codec_t codec;
	uint8_t asc[MP4_ASC_MAX];
	size_t asc_len;
	uint8_t cookie[MP4_COOKIE_MAX];
	size_t cookie_len;
	mp4_trim_t trim;
	bool playing;      /* mp4_open's, not a tag reader's */
	media_gain_t gain; /* playing: udta's ReplayGain */
	bool gain_ok;      /* and every udta was read to its end, its tags with it */
	mp4_chapter_t *chapters;
	size_t n_chapters;
};

/* --- helpers ----------------------------------------------------------------- */

static uint16_t be16(const uint8_t *p) {
	return (uint16_t)(p[0] << 8 | p[1]);
}

static uint32_t be32(const uint8_t *p) {
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static uint64_t be64(const uint8_t *p) {
	return (uint64_t)be32(p) << 32 | be32(p + 4);
}

static void fail(mp4_t *m, const char *fmt, ...) {
	if (m->msg[0])
		return; /* the first error is the cause */
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(m->msg, sizeof m->msg, fmt, ap);
	va_end(ap);
}

static void fourcc_str(uint32_t t, char out[5]) {
	for (int k = 0; k < 4; k++) {
		char c = (char)(t >> (24 - 8 * k));
		out[k] = c >= 0x20 && c < 0x7f ? c : '?';
	}
	out[4] = '\0';
}

/* Tracked allocations: every byte the demuxer holds goes through these. */
static void *m_realloc(mp4_t *m, void *p, size_t old, size_t n) {
	if (n > MP4_MAX_ALLOC || m->bytes - old > MP4_MAX_ALLOC - n) {
		fail(m, "sample tables too large (over %u MB)", MP4_MAX_ALLOC >> 20);
		return NULL;
	}
	void *q = realloc(p, n ? n : 1);
	if (!q) {
		fail(m, "out of memory");
		return NULL;
	}
	m->bytes = m->bytes - old + n;
	if (m->bytes > m->peak)
		m->peak = m->bytes;
	return q;
}

static void *m_alloc(mp4_t *m, size_t count, size_t size) {
	if (size && count > SIZE_MAX / size) {
		fail(m, "sample tables too large");
		return NULL;
	}
	return m_realloc(m, NULL, 0, count * size);
}

static void m_free(mp4_t *m, void *p, size_t n) {
	if (!p)
		return;
	free(p);
	m->bytes -= n;
}

static bool blocks_rd(blocks_t *b, uint64_t pos, uint8_t *buf, size_t n);

/* Read n bytes at pos, seeking only when f is not already there. A short read
 * at the end of the file clears f's end-of-file flag; an I/O error stays
 * flagged on f (until the caller's clearerr), so that a caller can tell a
 * failing card from a truncated file: decoder.c reports the first as an
 * error, while the second just ends the track. */
static bool rd(mp4_t *m, uint64_t pos, void *buf, size_t n) {
	if (pos > (uint64_t)INT64_MAX || n > (uint64_t)INT64_MAX - pos)
		return false;
	if (m->blocks)
		return blocks_rd(m->blocks, pos, buf, n);
	if (!m->fpos_known || m->fpos != pos) {
		if (fseeko(m->f, (off_t)pos, SEEK_SET) != 0) {
			m->fpos_known = false;
			return false;
		}
	}
	if (n && fread(buf, 1, n, m->f) != n) {
		if (!ferror(m->f))
			clearerr(m->f);
		m->fpos_known = false;
		return false;
	}
	m->fpos = pos + n;
	m->fpos_known = true;
	return true;
}

/* n bytes at pos straight from the file, into *got as far as it goes. False on a read error. */
static bool pread_all(int fd, uint64_t pos, uint8_t *buf, size_t n, size_t *got) {
	size_t have = 0;
	while (have < n) {
		ssize_t r = pread(fd, buf + have, n - have, (off_t)(pos + have));
		if (r < 0 && errno == EINTR)
			continue;
		if (r < 0)
			return false;
		if (r == 0)
			break; /* the end of the file */
		have += (size_t)r;
	}
	*got = have;
	return true;
}

/* rd for the tables left on disk, between the samples f gives: from the file itself, so that f's buffer stays where
 * the samples are (a seek to the tables and back refills it twice). A read that fails is tried again through f, which
 * flags the error as rd's callers expect. */
static bool rd_table(mp4_t *m, uint64_t pos, uint8_t *buf, size_t n) {
	size_t got;
	if (m->blocks || m->fd < 0 || pos > (uint64_t)INT64_MAX || n > (uint64_t)INT64_MAX - pos ||
		!pread_all(m->fd, pos, buf, n, &got))
		return rd(m, pos, buf, n);
	return got == n;
}

/* The slot holding the block at `at`, read in when no slot holds it (into the
 * least recently used); -1 on a read error. */
static int block_slot(blocks_t *b, uint64_t at) {
	int lru = 0;
	for (int k = 0; k < TAGS_BLOCKS; k++) {
		if (b->used[k] && b->at[k] == at) {
			b->used[k] = ++b->tick;
			return k;
		}
		if (b->used[k] < b->used[lru])
			lru = k;
	}
	size_t got;
	b->used[lru] = 0; /* (its bytes go) */
	if (!pread_all(b->fd, at, b->data[lru], TAGS_BLOCK, &got))
		return -1;
	b->at[lru] = at;
	b->len[lru] = got;
	b->used[lru] = ++b->tick;
	return lru;
}

/* rd through the blocks: false when the bytes run past the end of the file
 * or cannot be read. A block's worth or more (the sample tables) goes
 * straight to buf. */
static bool blocks_rd(blocks_t *b, uint64_t pos, uint8_t *buf, size_t n) {
	if (n >= TAGS_BLOCK) {
		size_t got;
		return pread_all(b->fd, pos, buf, n, &got) && got == n;
	}
	while (n) {
		uint64_t at = pos - pos % TAGS_BLOCK;
		int k = block_slot(b, at);
		if (k < 0)
			return false;
		size_t off = (size_t)(pos - at);
		if (off >= b->len[k])
			return false;
		size_t take = b->len[k] - off < n ? b->len[k] - off : n;
		memcpy(buf, b->data[k] + off, take);
		buf += take;
		pos += take;
		n -= take;
	}
	return true;
}

/* The box at pos inside a parent ending at end. Returns 1 with *b filled, 0
 * when no box fits (fewer than 8 bytes left), -1 on a malformed box and -2 on
 * one that runs past end (with b->type set). */
static int box_at(mp4_t *m, uint64_t pos, uint64_t end, box_t *b) {
	if (pos >= end || end - pos < 8)
		return 0;
	if (++m->boxes > MP4_MAX_BOXES) {
		fail(m, "too many boxes");
		return -1;
	}
	uint8_t h[16];
	if (!rd(m, pos, h, 8)) {
		fail(m, "read error");
		return -1;
	}
	uint64_t size = be32(h);
	uint64_t hdr = 8;
	b->type = be32(h + 4);
	if (size == 1) {
		if (end - pos < 16 || !rd(m, pos + 8, h + 8, 8)) {
			fail(m, "truncated box header");
			return -1;
		}
		size = be64(h + 8);
		hdr = 16;
	} else if (size == 0) {
		size = end - pos; /* to the end of the parent (the file, for a trailing mdat) */
	}
	if (size < hdr) {
		char s[5];
		fourcc_str(b->type, s);
		fail(m, "malformed '%s' box", s);
		return -1;
	}
	b->body = pos + hdr;
	b->end = size > end - pos ? end : pos + size;
	return size > end - pos ? -2 : 1;
}

/* Walk the children of [pos, end). Each step returns 1 and fills *b until the
 * children run out (0) or one is malformed (-1, message set). */
static int next_child(mp4_t *m, uint64_t *pos, uint64_t end, box_t *b) {
	int r = box_at(m, *pos, end, b);
	if (r == -2) {
		char s[5];
		fourcc_str(b->type, s);
		fail(m, "'%s' box runs past its parent (truncated or malformed file)", s);
		return -1;
	}
	if (r == 1)
		*pos = b->end;
	return r;
}

/* Bytes of a box's payload, with room checks: false when shorter than n. */
static bool body_read(mp4_t *m, const box_t *b, uint64_t off, void *buf, size_t n) {
	if (b->end < b->body || off > b->end - b->body || n > b->end - b->body - off)
		return false;
	return rd(m, b->body + off, buf, n);
}

/* --- the box walk ------------------------------------------------------------ */

static bool walk_stbl(mp4_t *m, const box_t *stbl, trak_info_t *ti) {
	uint64_t pos = stbl->body;
	box_t b;
	int r;
	while ((r = next_child(m, &pos, stbl->end, &b)) == 1) {
		switch (b.type) {
		case FOURCC('s', 't', 's', 'd'): ti->stsd = b; break;
		case FOURCC('s', 't', 't', 's'): ti->stts = b; break;
		case FOURCC('s', 't', 's', 'c'): ti->stsc = b; break;
		case FOURCC('s', 't', 's', 'z'): ti->stsz = b; break;
		case FOURCC('s', 't', 'z', '2'): ti->stz2 = b; break;
		case FOURCC('s', 't', 'c', 'o'): ti->stco = b; break;
		case FOURCC('c', 'o', '6', '4'): ti->co64 = b; break;
		default: break;
		}
	}
	return r == 0;
}

/* trak > {tkhd, edts > elst, tref > chap, mdia > {mdhd, hdlr, minf > stbl}}.
 * Only mdia's hdlr names the track's kind: a QuickTime minf has a data handler
 * hdlr of its own. */
static bool walk_trak(mp4_t *m, const box_t *parent, uint32_t parent_type, trak_info_t *ti) {
	uint64_t pos = parent->body;
	box_t b;
	int r;
	while ((r = next_child(m, &pos, parent->end, &b)) == 1) {
		uint8_t h[8];
		uint32_t in = parent_type;
		bool ok = true;
		if (in == FOURCC('t', 'r', 'a', 'k') && b.type == FOURCC('t', 'k', 'h', 'd')) {
			if (body_read(m, &b, 0, h, 1))
				ti->id = body_read(m, &b, h[0] == 1 ? 20 : 12, h + 4, 4) ? be32(h + 4) : 0;
		} else if (in == FOURCC('t', 'r', 'a', 'k') &&
				   (b.type == FOURCC('e', 'd', 't', 's') || b.type == FOURCC('t', 'r', 'e', 'f') ||
					b.type == FOURCC('m', 'd', 'i', 'a'))) {
			ok = walk_trak(m, &b, b.type, ti);
		} else if (in == FOURCC('m', 'd', 'i', 'a') && b.type == FOURCC('m', 'i', 'n', 'f')) {
			ok = walk_trak(m, &b, b.type, ti);
		} else if (in == FOURCC('m', 'i', 'n', 'f') && b.type == FOURCC('s', 't', 'b', 'l')) {
			ok = walk_stbl(m, &b, ti);
		} else if (in == FOURCC('e', 'd', 't', 's') && b.type == FOURCC('e', 'l', 's', 't') && !ti->elst.end) {
			ti->elst = b;
		} else if (in == FOURCC('t', 'r', 'e', 'f') && b.type == FOURCC('c', 'h', 'a', 'p') && !ti->chap.end) {
			ti->chap = b;
		} else if (in == FOURCC('m', 'd', 'i', 'a') && b.type == FOURCC('m', 'd', 'h', 'd')) {
			if (body_read(m, &b, 0, h, 1)) {
				bool v1 = h[0] == 1;
				ti->timescale = body_read(m, &b, v1 ? 20 : 12, h + 4, 4) ? be32(h + 4) : 0;
				/* (all ones: unknown) */
				if (v1 && body_read(m, &b, 24, h, 8))
					ti->duration = be64(h) == UINT64_MAX ? 0 : be64(h);
				else if (!v1 && body_read(m, &b, 16, h, 4))
					ti->duration = be32(h) == UINT32_MAX ? 0 : be32(h);
			}
		} else if (in == FOURCC('m', 'd', 'i', 'a') && b.type == FOURCC('h', 'd', 'l', 'r')) {
			if (body_read(m, &b, 8, h, 4))
				ti->handler = be32(h);
		}
		if (!ok)
			return false;
	}
	return r == 0;
}

/* The fields of an iTunSMPB value: " 00000000 PPPPPPPP QQQQQQQQ VVVVVVVVVVVVVVVV ..." */
static bool parse_smpb(const char *s, uint64_t *priming, uint64_t *padding, uint64_t *valid) {
	uint64_t v[4] = {0};
	int n = 0;
	while (n < 4) {
		while (*s == ' ')
			s++;
		int digits = 0;
		uint64_t x = 0;
		for (;; s++, digits++) {
			int d = *s >= '0' && *s <= '9'   ? *s - '0'
					: *s >= 'a' && *s <= 'f' ? *s - 'a' + 10
					: *s >= 'A' && *s <= 'F' ? *s - 'A' + 10
											 : -1;
			if (d < 0)
				break;
			if (digits >= 16)
				return false;
			x = x << 4 | (uint64_t)d;
		}
		if (!digits)
			return false;
		v[n++] = x;
	}
	*priming = v[1];
	*padding = v[2];
	*valid = v[3];
	return true;
}

typedef struct {
	bool found;
	uint64_t priming, padding, valid;
} smpb_t;

/* A text value (data type 1 UTF-8 or 2 UTF-16; any other read as UTF-8),
 * cleaned up as src/core/utf8.h does. Values longer than the buffer are cut:
 * none of the fields holds a quarter of it. */
static void tag_text(mp4_t *m, const box_t *data, uint32_t type, char *out, size_t cap) {
	uint8_t buf[1024];
	uint64_t len = data->end - data->body - 8;
	size_t n = len < sizeof buf ? (size_t)len : sizeof buf;
	if (!body_read(m, data, 8, buf, n))
		return;
	if (type == 2)
		utf8_from_utf16(buf, n, 1, out, cap);
	else
		utf8_sanitize((const char *)buf, n, out, cap);
}

/* A tag item: ilst > <key> > data { version 0 and a 24-bit type, a 32-bit
 * locale, the value }. The first data box holds the value; in covr, the first
 * image (type 13 JPEG, 14 PNG, or an untyped one that starts like either).
 * Text fills a field only while it is empty (the first item wins), except a
 * ©gen, which wins over a gnre. ©lyr's text goes to tags_lyrics_text; ©mvn,
 * ©mvi and ©grp to the series sources (tags_series_name). */
static bool read_tag(mp4_t *m, const box_t *item, media_tags_t *t) {
	char *field = NULL;
	size_t cap = 0;
	switch (item->type) {
	case FOURCC(0xa9, 'n', 'a', 'm'): field = t->title; cap = sizeof t->title; break;
	case FOURCC(0xa9, 'A', 'R', 'T'): field = t->artist; cap = sizeof t->artist; break;
	case FOURCC('a', 'A', 'R', 'T'): field = t->album_artist; cap = sizeof t->album_artist; break;
	case FOURCC(0xa9, 'a', 'l', 'b'): field = t->album; cap = sizeof t->album; break;
	case FOURCC(0xa9, 'g', 'e', 'n'):
	case FOURCC(0xa9, 'd', 'a', 'y'):
	case FOURCC('t', 'r', 'k', 'n'):
	case FOURCC('d', 'i', 's', 'k'):
	case FOURCC('g', 'n', 'r', 'e'):
	case FOURCC('c', 'o', 'v', 'r'):
	case FOURCC(0xa9, 'l', 'y', 'r'):
	case FOURCC(0xa9, 'm', 'v', 'n'):
	case FOURCC(0xa9, 'm', 'v', 'i'):
	case FOURCC(0xa9, 'g', 'r', 'p'): break;
	default: return true;
	}
	uint64_t pos = item->body;
	box_t d;
	int r;
	while ((r = next_child(m, &pos, item->end, &d)) == 1) {
		uint8_t h[8];
		if (d.type != FOURCC('d', 'a', 't', 'a') || !body_read(m, &d, 0, h, 8))
			continue;
		uint32_t type = be32(h) & 0xffffff;
		uint64_t len = d.end - d.body - 8;
		switch (item->type) {
		case FOURCC(0xa9, 'g', 'e', 'n'): {
			char g[sizeof t->genre] = "";
			tag_text(m, &d, type, g, sizeof g);
			if (g[0])
				memcpy(t->genre, g, sizeof g);
			break;
		}
		case FOURCC(0xa9, 'd', 'a', 'y'): {
			char y[16] = ""; /* "2006", "2006-09-01", "2006-09-01T07:00:00Z" */
			tag_text(m, &d, type, y, sizeof y);
			int year = 0, k = 0;
			for (; k < 4 && y[k] >= '0' && y[k] <= '9'; k++)
				year = year * 10 + (y[k] - '0');
			if (k == 4 && !t->year)
				t->year = year;
			break;
		}
		case FOURCC('t', 'r', 'k', 'n'):
		case FOURCC('d', 'i', 's', 'k'): /* 16 bits reserved, the number, the total */
			if (len >= 4 && body_read(m, &d, 8, h, 4)) {
				int *n = item->type == FOURCC('t', 'r', 'k', 'n') ? &t->track : &t->disc;
				if (!*n)
					*n = be16(h + 2);
			}
			break;
		case FOURCC('g', 'n', 'r', 'e'): /* the ID3v1 genre + 1 */
			if (len >= 2 && body_read(m, &d, 8, h, 2) && !t->genre[0]) {
				const char *g = be16(h) ? tags_id3v1_genre(be16(h) - 1u) : NULL;
				if (g)
					snprintf(t->genre, sizeof t->genre, "%s", g);
			}
			break;
		case FOURCC('c', 'o', 'v', 'r'): {
			const char *mime = type == 13 ? "image/jpeg" : type == 14 ? "image/png" : NULL;
			if (!mime && type == 0 && len >= 4 && body_read(m, &d, 8, h, 4))
				mime = h[0] == 0xff && h[1] == 0xd8 ? "image/jpeg"
					   : memcmp(h, "\x89PNG", 4) == 0 ? "image/png"
													  : NULL;
			if (!mime || len == 0 || len > UINT32_MAX)
				continue; /* not an image: try the next data box */
			if (!t->cover_length) {
				t->cover_offset = d.body + 8;
				t->cover_length = (uint32_t)len;
				snprintf(t->cover_mime, sizeof t->cover_mime, "%s", mime);
			}
			break;
		}
		case FOURCC(0xa9, 'l', 'y', 'r'): { /* the lyrics: only as much as tags_lyrics_text can use */
			size_t want = tags_lyrics_want(t, 2);
			size_t n = len < want ? (size_t)len : want;
			uint8_t small[1024];
			uint8_t *buf = n <= sizeof small ? small : malloc(n);
			if (n && buf && body_read(m, &d, 8, buf, n))
				tags_lyrics_text(t, 2, buf, n, type == 2 ? LYRICS_UTF16BE : LYRICS_UTF8, n < len);
			if (buf != small)
				free(buf);
			break;
		}
		case FOURCC(0xa9, 'm', 'v', 'n'): /* a book's series: the movement name, else the grouping */
		case FOURCC(0xa9, 'g', 'r', 'p'): {
			char s[sizeof t->series] = "";
			tag_text(m, &d, type, s, sizeof s);
			tags_series_name(t, item->type == FOURCC(0xa9, 'm', 'v', 'n') ? 0 : 2, s, strlen(s));
			break;
		}
		case FOURCC(0xa9, 'm', 'v', 'i'): { /* its number: an integer (type 21, 16 bits), kept as decimal text */
			char s[sizeof t->series_part] = "";
			if (type == 21 || type == 0) {
				uint64_t v = 0;
				if (len < 1 || len > 8 || !body_read(m, &d, 8, h, (size_t)len))
					break;
				for (size_t k = 0; k < (size_t)len; k++)
					v = v << 8 | h[k];
				snprintf(s, sizeof s, "%llu", (unsigned long long)v);
			} else {
				tag_text(m, &d, type, s, sizeof s);
			}
			tags_series_part(t, 0, s, strlen(s));
			break;
		}
		default:
			if (!field[0])
				tag_text(m, &d, type, field, cap);
			break;
		}
		return true;
	}
	return r == 0;
}

/* ilst > '----' { mean, name, data <text> }: iTunSMPB gapless trim (only under
 * the mean "com.apple.iTunes"), and with tags non-NULL, ReplayGain and a book's
 * SERIES and SERIES-PART (the name in any case) under any mean (taggers use
 * others, such as "org.hydrogenaudio.replaygain") and the other tag items. A
 * mean too long to read is simply not Apple's. A malformed tag item ends the
 * walk; in mp4_open it costs only the gain (as it costs mp4_read_gain's),
 * not a trim after it. */
static bool walk_ilst(mp4_t *m, const box_t *ilst, smpb_t *smpb, media_tags_t *tags) {
	uint64_t pos = ilst->body;
	box_t item;
	int r;
	while ((r = next_child(m, &pos, ilst->end, &item)) == 1) {
		if (item.type != FOURCC('-', '-', '-', '-')) {
			if (tags && !read_tag(m, &item, tags)) {
				if (!m->playing)
					return false;
				m->gain_ok = false;
				m->msg[0] = '\0';
			}
			continue;
		}
		bool apple = false;
		char name[64] = "";
		char text[256] = "";
		uint64_t p2 = item.body;
		box_t c;
		int r2;
		while ((r2 = next_child(m, &p2, item.end, &c)) == 1) {
			char v[64];
			uint64_t len = c.end - c.body;
			/* (some taggers add a NUL to the mean and name strings) */
			if (c.type == FOURCC('m', 'e', 'a', 'n') && (len == 4 + 16 || len == 4 + 17) &&
				body_read(m, &c, 4, v, (size_t)len - 4))
				apple = memcmp(v, "com.apple.iTunes", 16) == 0 && (len == 4 + 16 || v[16] == '\0');
			else if (c.type == FOURCC('n', 'a', 'm', 'e') && len > 4 && len - 4 < sizeof name &&
					 body_read(m, &c, 4, name, (size_t)len - 4))
				name[len - 4] = '\0';
			else if (c.type == FOURCC('d', 'a', 't', 'a') && len > 8) {
				size_t n = len - 8 < sizeof text - 1 ? (size_t)(len - 8) : sizeof text - 1;
				if (body_read(m, &c, 8, text, n))
					text[n] = '\0';
			}
		}
		if (r2 < 0)
			return false;
		if (apple && strcmp(name, "iTunSMPB") == 0 &&
			parse_smpb(text, &smpb->priming, &smpb->padding, &smpb->valid))
			smpb->found = true;
		if (tags) {
			tags_set_replaygain(&tags->gain, name, text);
			if (strcasecmp(name, "SERIES") == 0) /* a book's series, under any mean */
				tags_series_name(tags, 1, text, strlen(text));
			else if (strcasecmp(name, "SERIES-PART") == 0)
				tags_series_part(tags, 1, text, strlen(text));
		}
	}
	return r == 0;
}

static bool walk_udta(mp4_t *m, const box_t *udta, box_t *chpl, smpb_t *smpb, media_tags_t *tags) {
	uint64_t pos = udta->body;
	box_t b;
	int r;
	while ((r = next_child(m, &pos, udta->end, &b)) == 1) {
		if (b.type == FOURCC('c', 'h', 'p', 'l') && !chpl->end) {
			*chpl = b;
		} else if (b.type == FOURCC('m', 'e', 't', 'a')) {
			/* An ISO meta is a full box (4 bytes of version and flags); a
			 * QuickTime one starts with its first child. */
			uint8_t h[8];
			uint64_t p2 = b.body;
			if (body_read(m, &b, 0, h, 8) && be32(h + 4) != FOURCC('h', 'd', 'l', 'r'))
				p2 += 4;
			box_t c;
			int r2;
			while ((r2 = next_child(m, &p2, b.end, &c)) == 1)
				if (c.type == FOURCC('i', 'l', 's', 't') && !walk_ilst(m, &c, smpb, tags))
					return false;
			if (r2 < 0)
				return false;
		}
	}
	return r == 0;
}

/* --- sample tables ----------------------------------------------------------- */

/* Entry i (< n_sizes) of a size table left on disk, through the window.
 * False on a read error, or a size over 65535: any of the window's in a track
 * read through at open, entry i's alone in one with a layout. */
static bool disk_size(mp4_t *m, table_t *t, uint32_t i, uint32_t *size) {
	if (i - t->win_first >= t->win_n) {
		uint32_t first = i & ~(uint32_t)(MP4_WINDOW - 1);
		uint32_t n = t->n_sizes - first < MP4_WINDOW ? t->n_sizes - first : MP4_WINDOW;
		uint32_t per = t->field == 4 ? MP4_BLOCK * 2 : MP4_BLOCK / (t->field / 8u);
		uint64_t pos = t->at + (uint64_t)first * t->field / 8;
		uint8_t buf[MP4_BLOCK];
		t->win_n = 0;
		for (uint32_t k = 0; k < n;) {
			uint32_t c = n - k < per ? n - k : per;
			size_t bytes = ((size_t)c * t->field + 7) / 8;
			if (!rd_table(m, pos, buf, bytes)) {
				fail(m, "read error in the sample size table");
				return false;
			}
			pos += bytes;
			for (uint32_t j = 0; j < c; j++, k++) {
				uint32_t s = t->field == 32   ? be32(buf + 4 * j)
							 : t->field == 16 ? be16(buf + 2 * j)
							 : t->field == 8  ? buf[j]
											  : (uint32_t)(j & 1 ? buf[j / 2] & 15 : buf[j / 2] >> 4);
				if (s > UINT16_MAX && !t->layout) {
					fail(m, "sample too large (sample %u is %u bytes, over 65535)", first + k, s);
					return false;
				}
				t->win[k] = s < UINT16_MAX ? (uint16_t)s : UINT16_MAX;
			}
		}
		t->win_first = first;
		t->win_n = n;
	}
	*size = t->win[i - t->win_first];
	if (*size == UINT16_MAX && t->layout) {
		fail(m, "sample too large (sample %u is 65535 bytes or more)", i);
		return false;
	}
	return true;
}

/* The last of layout's entries with first_sample <= i: one with samples, for i < count. */
static const layout_run_t *layout_of(const table_t *t, uint32_t i) {
	uint32_t lo = 0, hi = t->n_layout;
	while (hi - lo > 1) {
		uint32_t mid = lo + (hi - lo) / 2;
		if (t->layout[mid].first_sample <= i)
			lo = mid;
		else
			hi = mid;
	}
	return &t->layout[lo];
}

/* Where sample i (< count) is in the file, and its size, of a table with a
 * layout: its chunk's offset, and the sizes before it in the chunk, added on
 * from the last sample asked for. False on a read error. */
static bool by_chunk(mp4_t *m, table_t *t, uint32_t i, uint64_t *at, uint32_t *size) {
	const layout_run_t *r = layout_of(t, i);
	uint32_t in = (i - r->first_sample) / r->per, c = r->first_chunk + in;
	if (c != t->memo_chunk) {
		uint8_t b[8];
		if (!rd_table(m, t->co_at + (uint64_t)c * t->co_size, b, t->co_size)) {
			fail(m, "read error in the chunk offset table");
			return false;
		}
		t->memo_chunk = c;
		t->memo_off = t->co_size == 4 ? be32(b) : be64(b);
		t->memo_i = UINT32_MAX;
	}
	uint32_t k = r->first_sample + in * r->per;
	uint64_t sum = 0;
	if (t->memo_i <= i)
		k = t->memo_i, sum = t->memo_sum;
	for (uint32_t s; k < i; k++) {
		if (!disk_size(m, t, k, &s))
			return false;
		sum += s;
	}
	t->memo_i = i;
	t->memo_sum = sum;
	*at = t->memo_off + sum;
	return disk_size(m, t, i, size);
}

/* The bytes in samples [0, i) to *before, and sample i's size to *size (if
 * not NULL; i < count then). False on a read error. */
static bool sample_at(mp4_t *m, table_t *t, uint32_t i, uint64_t *before, uint32_t *size) {
	if (t->const_size) {
		*before = (uint64_t)i * t->const_size;
		if (size)
			*size = t->const_size;
		return true;
	}
	uint32_t b = i >> t->shift, k = b << t->shift;
	uint64_t sum = t->prefix[b];
	if (!t->field) {
		for (; k < i; k++)
			sum += t->sizes[k];
		*before = sum;
		if (size)
			*size = t->sizes[i];
		return true;
	}
	/* On disk: on from the last sample asked for, in the same span (playback asks for each in turn). */
	if (t->memo_i <= i && t->memo_i >> t->shift == b)
		k = t->memo_i, sum = t->memo_sum;
	for (uint32_t s; k < i; k++) {
		if (!disk_size(m, t, k, &s))
			return false;
		sum += s;
	}
	t->memo_i = i;
	t->memo_sum = sum;
	*before = sum;
	return !size || disk_size(m, t, i, size);
}

/* The entry count of a full box holding `count` entries of esz bytes after
 * `head` bytes, or false when the box is too short for them. */
static bool table_fits(const box_t *b, uint64_t head, uint32_t count, uint64_t esz) {
	uint64_t len = b->end - b->body;
	return len >= head && count <= (len - head) / esz;
}

static void table_free(mp4_t *m, table_t *t) {
	m_free(m, t->sizes, (size_t)t->n_sizes * sizeof *t->sizes);
	m_free(m, t->prefix, t->prefix ? ((size_t)(t->n_sizes >> t->shift) + 1) * sizeof *t->prefix : 0);
	m_free(m, t->win, MP4_WINDOW * sizeof *t->win);
	m_free(m, t->layout, (size_t)t->cap_layout * sizeof *t->layout);
	m_free(m, t->stts, (size_t)t->cap_stts * sizeof *t->stts);
	m_free(m, t->run_first, (size_t)t->cap_first * sizeof *t->run_first);
	m_free(m, t->run_base, (size_t)t->cap_base * sizeof *t->run_base);
	memset(t, 0, sizeof *t);
}

/* stsz or stz2: one constant size, or where the sizes are (see load_chunks). */
static bool load_sizes(mp4_t *m, const trak_info_t *ti, table_t *t) {
	uint8_t h[12];
	uint32_t count, field; /* field: bits per entry, 0 for a constant size */
	uint64_t head;
	const box_t *b;
	if (ti->stsz.end) {
		b = &ti->stsz;
		if (!body_read(m, b, 0, h, 12)) {
			fail(m, "truncated stsz");
			return false;
		}
		count = be32(h + 8);
		t->const_size = be32(h + 4);
		field = t->const_size ? 0 : 32;
		head = 12;
	} else {
		b = &ti->stz2;
		if (!body_read(m, b, 0, h, 12)) {
			fail(m, "truncated stz2");
			return false;
		}
		field = h[7];
		count = be32(h + 8);
		head = 12;
		if (field != 4 && field != 8 && field != 16) {
			fail(m, "bad stz2 field size %u", field);
			return false;
		}
	}
	if (count == 0) {
		fail(m, "the audio track has no samples");
		return false;
	}
	if (count > MP4_MAX_SAMPLES) {
		fail(m, "too many samples (%u, over %u)", count, MP4_MAX_SAMPLES);
		return false;
	}
	uint64_t need = ((uint64_t)count * field + 7) / 8;
	if (b->end - b->body < head || need > b->end - b->body - head) {
		fail(m, "truncated sample size table");
		return false;
	}
	t->count = count;
	if (!field) {
		if (t->const_size > UINT16_MAX) {
			fail(m, "sample too large (%u bytes, over 65535)", t->const_size);
			return false;
		}
		t->max_size = t->const_size;
		return true;
	}
	/* Left on disk: read once by load_chunks, for the running totals, but
	 * for a long track's (load_layout). */
	t->field = (uint8_t)field;
	t->at = b->body + head;
	t->n_sizes = count;
	t->shift = MP4_DISK_SHIFT;
	t->memo_i = UINT32_MAX;
	t->prefix = m_alloc(m, (size_t)(count >> MP4_DISK_SHIFT) + 1, sizeof *t->prefix);
	t->win = m_alloc(m, MP4_WINDOW, sizeof *t->win);
	return t->prefix && t->win;
}

/* Make room for index `used` in an array of esz-byte entries that holds *cap,
 * doubling from 16. Memory so follows the entries kept (merged runs), never a
 * count read from the file. The allocation cap stops the doubling long before
 * size_t could wrap. Where doubling would pass the cap, the array grows by a
 * quarter, or to all the room left: a fragmented file's sizes (2 bytes each)
 * would otherwise stop at 2 M samples, half what the cap holds, and the slack
 * is room the runs and the prefix sums still need. */
static bool grow(mp4_t *m, void **p, uint32_t *cap, uint32_t used, size_t esz) {
	if (used < *cap)
		return true;
	if (*cap > UINT32_MAX / 2) {
		fail(m, "sample tables too large");
		return false;
	}
	uint32_t n = *cap ? *cap * 2 : 16;
	size_t others = m->bytes - (size_t)*cap * esz; /* what the other tables hold */
	if (others < MP4_MAX_ALLOC && (size_t)n * esz > MP4_MAX_ALLOC - others) {
		size_t room = (MP4_MAX_ALLOC - others) / esz; /* < 2^32: the cap is 8 MiB */
		uint32_t quarter = *cap + *cap / 4;
		n = quarter <= room ? quarter : (uint32_t)room;
		if (n <= used)
			n = used + 1; /* no room left: m_realloc says so */
	}
	void *q = m_realloc(m, *p, (size_t)*cap * esz, (size_t)n * esz);
	if (!q)
		return false;
	*p = q;
	*cap = n;
	return true;
}

/* stts as runs of equal durations, merged as they are read, covering at most
 * t->count samples (which shrinks to what stts covers). */
static bool load_stts(mp4_t *m, const trak_info_t *ti, table_t *t) {
	uint8_t buf[MP4_BLOCK];
	if (!body_read(m, &ti->stts, 0, buf, 8)) {
		fail(m, "truncated stts");
		return false;
	}
	uint32_t n = be32(buf + 4);
	if (!table_fits(&ti->stts, 8, n, 8)) {
		fail(m, "truncated stts");
		return false;
	}
	uint32_t used = 0, sample = 0;
	uint64_t time = 0, pos = ti->stts.body + 8;
	for (uint32_t e = 0; e < n && sample < t->count;) {
		uint32_t k = n - e < MP4_BLOCK / 8 ? n - e : MP4_BLOCK / 8;
		if (!rd(m, pos, buf, (size_t)k * 8)) {
			fail(m, "read error in stts");
			return false;
		}
		pos += (uint64_t)k * 8;
		for (uint32_t j = 0; j < k && sample < t->count; j++, e++) {
			uint32_t cnt = be32(buf + 8 * j), delta = be32(buf + 8 * j + 4);
			if (cnt > t->count - sample)
				cnt = t->count - sample;
			if (!cnt)
				continue;
			if (!used || t->stts[used - 1].delta != delta) {
				void *p = t->stts;
				if (!grow(m, &p, &t->cap_stts, used, sizeof *t->stts))
					return false;
				t->stts = p;
				t->stts[used++] = (stts_run_t){sample, delta, time};
			}
			sample += cnt;
			time += (uint64_t)cnt * delta; /* < 2^64: count and delta are 32-bit */
		}
	}
	if (sample == 0) {
		fail(m, "empty stts");
		return false;
	}
	/* Give back the doubling's slack. */
	stts_run_t *s = m_realloc(m, t->stts, (size_t)t->cap_stts * sizeof *t->stts, (size_t)used * sizeof *t->stts);
	if (!s)
		return false;
	t->stts = s;
	t->n_stts = t->cap_stts = used;
	t->count = sample;
	return true;
}

static bool add_run(mp4_t *m, table_t *t, uint32_t first, uint64_t base) {
	if (t->n_runs && t->run_base[t->n_runs - 1] == base)
		return true; /* this chunk follows the previous one */
	if (t->n_runs == t->cap_first) {
		if (t->cap_first > UINT32_MAX / 2)
			return false;
		/* (the allocation cap stops the doubling long before size_t could wrap) */
		uint32_t cap = t->cap_first ? t->cap_first * 2 : 16;
		uint32_t *rf = m_realloc(m, t->run_first, (size_t)t->cap_first * sizeof *rf, (size_t)cap * sizeof *rf);
		if (!rf)
			return false;
		t->run_first = rf;
		t->cap_first = cap;
	}
	if (t->n_runs == t->cap_base) {
		uint32_t cap = t->cap_first;
		uint64_t *rb = m_realloc(m, t->run_base, (size_t)t->cap_base * sizeof *rb, (size_t)cap * sizeof *rb);
		if (!rb)
			return false;
		t->run_base = rb;
		t->cap_base = cap;
	}
	t->run_first[t->n_runs] = first;
	t->run_base[t->n_runs] = base;
	t->n_runs++;
	return true;
}

/* The layout (table_t) of a long track from its n stsc entries, sc's
 * {first chunk (1-based), samples per chunk}, and its n_chunks chunks; t->count
 * shrinks to the samples they cover. Nothing of the stsz, the stco or the co64
 * is read here: the largest sample is any a uint16_t holds. */
static bool load_layout(mp4_t *m, table_t *t, const uint32_t *sc, uint32_t n, uint32_t n_chunks) {
	t->layout = m_alloc(m, n, sizeof *t->layout);
	if (!t->layout)
		return false;
	t->cap_layout = n;
	uint64_t sample = 0;
	for (uint32_t e = 0; e < n && sc[2 * e] <= n_chunks && sample < t->count; e++) {
		uint32_t first = sc[2 * e] - 1, per = sc[2 * e + 1];
		uint32_t end = e + 1 < n && sc[2 * e + 2] - 1 < n_chunks ? sc[2 * e + 2] - 1 : n_chunks;
		t->layout[t->n_layout++] = (layout_run_t){first, per, (uint32_t)sample};
		sample += (uint64_t)(end - first) * per;
	}
	if (!sample) {
		fail(m, "no chunks in the audio track");
		return false;
	}
	if (sample < t->count)
		t->count = (uint32_t)sample;
	m_free(m, t->prefix, ((size_t)(t->n_sizes >> t->shift) + 1) * sizeof *t->prefix);
	t->prefix = NULL;
	t->memo_chunk = UINT32_MAX;
	t->max_size = UINT16_MAX;
	return true;
}

/* stsc + stco/co64 → runs of back-to-back chunks; t->count shrinks to the
 * samples the chunks cover. The sizes on disk are read through once, for the
 * running totals and the largest. With chunked, a long track's are not: it
 * gets a layout instead (MP4_CHUNKED_SAMPLES). */
static bool load_chunks(mp4_t *m, const trak_info_t *ti, table_t *t, bool chunked) {
	uint8_t buf[MP4_BLOCK];
	if (!body_read(m, &ti->stsc, 0, buf, 8)) {
		fail(m, "truncated stsc");
		return false;
	}
	uint32_t n_stsc = be32(buf + 4);
	if (!table_fits(&ti->stsc, 8, n_stsc, 12)) {
		fail(m, "truncated stsc");
		return false;
	}
	/* stsc entries {first_chunk, samples_per_chunk}, merged as they are read
	 * (an entry with the previous one's samples_per_chunk adds nothing). */
	uint32_t *sc = NULL, sc_cap = 0, used = 0, prev_first = 0, max_per = 0;
	uint64_t pos = ti->stsc.body + 8;
	bool ok = true;
	for (uint32_t e = 0; e < n_stsc && ok;) {
		uint32_t k = n_stsc - e < MP4_BLOCK / 12 ? n_stsc - e : MP4_BLOCK / 12;
		if (!rd(m, pos, buf, (size_t)k * 12)) {
			fail(m, "read error in stsc");
			ok = false;
			break;
		}
		pos += (uint64_t)k * 12;
		for (uint32_t j = 0; j < k; j++, e++) {
			uint32_t first = be32(buf + 12 * j), per = be32(buf + 12 * j + 4);
			if (first <= prev_first) { /* 1-based and increasing */
				fail(m, "malformed stsc");
				ok = false;
				break;
			}
			prev_first = first;
			if (per > max_per)
				max_per = per;
			if (used && sc[2 * (used - 1) + 1] == per)
				continue;
			void *p = sc;
			if (!grow(m, &p, &sc_cap, used, 2 * sizeof *sc)) {
				ok = false;
				break;
			}
			sc = p;
			sc[2 * used] = first;
			sc[2 * used + 1] = per;
			used++;
		}
	}

	const box_t *co = ti->stco.end ? &ti->stco : &ti->co64;
	uint32_t esz = ti->stco.end ? 4 : 8, n_chunks = 0;
	if (ok && !body_read(m, co, 0, buf, 8)) {
		fail(m, "truncated chunk offset table");
		ok = false;
	}
	if (ok) {
		n_chunks = be32(buf + 4);
		if (!table_fits(co, 8, n_chunks, esz)) {
			fail(m, "truncated chunk offset table");
			ok = false;
		}
	}
	if (ok && chunked && t->field && t->count >= MP4_CHUNKED_SAMPLES && used <= MP4_MAX_LAYOUT &&
		max_per <= MP4_MAX_PER_CHUNK) {
		t->co_size = (uint8_t)esz;
		t->co_at = co->body + 8;
		ok = load_layout(m, t, sc, used, n_chunks);
		m_free(m, sc, (size_t)sc_cap * 2 * sizeof *sc);
		return ok;
	}
	/* Walk the chunks in order, keeping the first sample of each and the bytes
	 * before it. */
	uint32_t sample = 0, e = 0, per = 0;
	uint64_t bytes = 0;
	pos = co->body + 8;
	for (uint32_t c = 0; ok && c < n_chunks && sample < t->count;) {
		uint32_t k = n_chunks - c < MP4_BLOCK / esz ? n_chunks - c : MP4_BLOCK / esz;
		if (!rd(m, pos, buf, (size_t)k * esz)) {
			fail(m, "read error in the chunk offset table");
			ok = false;
			break;
		}
		pos += (uint64_t)k * esz;
		for (uint32_t j = 0; j < k && sample < t->count; j++, c++) {
			while (e < used && sc[2 * e] <= c + 1) /* stsc chunks are 1-based */
				per = sc[2 * e++ + 1];
			if (!per)
				continue;
			uint64_t off = esz == 4 ? be32(buf + 4 * j) : be64(buf + 8 * j);
			if (!add_run(m, t, sample, off - bytes)) {
				ok = false;
				break;
			}
			uint32_t n = per < t->count - sample ? per : t->count - sample;
			if (t->const_size)
				bytes += (uint64_t)n * t->const_size;
			for (uint32_t s = sample, size; t->field && ok && s < sample + n; s++) {
				if ((s & ((1u << t->shift) - 1)) == 0)
					t->prefix[s >> t->shift] = bytes;
				if (!(ok = disk_size(m, t, s, &size)))
					break;
				bytes += size;
				if (size > t->max_size)
					t->max_size = size;
			}
			if (!ok)
				break;
			sample += n;
		}
	}
	m_free(m, sc, (size_t)sc_cap * 2 * sizeof *sc);
	if (ok && t->field && (sample & ((1u << t->shift) - 1)) == 0)
		t->prefix[sample >> t->shift] = bytes;
	if (!ok)
		return false;
	if (sample == 0) {
		fail(m, "no chunks in the audio track");
		return false;
	}
	t->count = sample;
	return true;
}

static uint32_t stts_run_of(const table_t *t, uint32_t i) {
	uint32_t lo = 0, hi = t->n_stts; /* last run with first_sample <= i */
	while (hi - lo > 1) {
		uint32_t mid = lo + (hi - lo) / 2;
		if (t->stts[mid].first_sample <= i)
			lo = mid;
		else
			hi = mid;
	}
	return lo;
}

static uint64_t time_of(const table_t *t, uint32_t i) {
	const stts_run_t *r = &t->stts[stts_run_of(t, i)];
	return r->first_time + (uint64_t)(i - r->first_sample) * r->delta;
}

static bool load_table(mp4_t *m, const trak_info_t *ti, table_t *t, bool chunked) {
	if (!ti->stts.end || !ti->stsc.end || (!ti->stsz.end && !ti->stz2.end) || (!ti->stco.end && !ti->co64.end)) {
		fail(m, "incomplete sample table");
		return false;
	}
	if (!load_sizes(m, ti, t) || !load_stts(m, ti, t) || !load_chunks(m, ti, t, chunked))
		return false;
	while (t->n_stts > 1 && t->stts[t->n_stts - 1].first_sample >= t->count)
		t->n_stts--; /* runs past the samples the chunks hold */
	t->duration = time_of(t, t->count);
	return true;
}

/* The samples the stbl's stsz or stz2 counts (0: none, or neither box). */
static uint32_t stbl_count(mp4_t *m, const trak_info_t *ti) {
	uint8_t h[12];
	const box_t *b = ti->stsz.end ? &ti->stsz : &ti->stz2;
	return b->end && body_read(m, b, 0, h, 12) ? be32(h + 8) : 0;
}

/* --- fragments --------------------------------------------------------------- */

/* A fragmented file (moov > mvex) keeps its samples, or those after the
 * moov's own, in top-level moof boxes: moof > traf > {tfhd, trun...}, each
 * trun a run of samples back to back in the file. They are appended to the
 * table in file order and play back to back (tfdt's decode times are not
 * read). */

/* A track's trex: the defaults its samples take where neither the tfhd nor
 * the trun gives them. */
typedef struct {
	uint32_t id, duration, size;
} trex_t;

/* A traf's tfhd: its track, its base data offset and its defaults. */
typedef struct {
	uint32_t id, duration, size;
	uint64_t base;
} tfhd_t;

typedef struct {
	trex_t trex[MP4_MAX_TRAKS];
	int n_trex;
	uint32_t audio_id;
	uint64_t bytes, time; /* the audio samples so far: their bytes, where they end */
} frag_t;

/* mvex > trex { version and flags, track_ID, default_sample_description_index,
 * default_sample_duration, default_sample_size, default_sample_flags }. */
static bool read_trex(mp4_t *m, const box_t *mvex, frag_t *fr) {
	uint64_t pos = mvex->body;
	box_t b;
	int r;
	while ((r = next_child(m, &pos, mvex->end, &b)) == 1) {
		uint8_t h[20];
		if (b.type != FOURCC('t', 'r', 'e', 'x') || fr->n_trex == MP4_MAX_TRAKS || !body_read(m, &b, 0, h, 20))
			continue;
		fr->trex[fr->n_trex++] = (trex_t){be32(h + 4), be32(h + 12), be32(h + 16)};
	}
	return r == 0;
}

/* mvex > mehd { version and flags, fragment_duration (64-bit in version 1) }:
 * the whole movie's duration, fragments and all, in the movie timescale (0:
 * none, or unknown). */
static uint64_t mehd_duration(mp4_t *m, const box_t *mvex) {
	uint64_t pos = mvex->body;
	box_t b;
	while (next_child(m, &pos, mvex->end, &b) == 1) {
		uint8_t h[12];
		if (b.type != FOURCC('m', 'e', 'h', 'd') || !body_read(m, &b, 0, h, 4))
			continue;
		if (h[0] == 1)
			return body_read(m, &b, 4, h + 4, 8) && be64(h + 4) != UINT64_MAX ? be64(h + 4) : 0;
		return body_read(m, &b, 4, h + 4, 4) && be32(h + 4) != UINT32_MAX ? be32(h + 4) : 0;
	}
	m->msg[0] = '\0'; /* a malformed mvex child is read again by read_trex */
	return 0;
}

/* Ready the table for samples added one at a time: the sizes as an array
 * (n_sizes then being its capacity), no prefix sums until frag_end, and the
 * bytes and time at which the moov's own samples end. */
static bool frag_begin(mp4_t *m, table_t *t, frag_t *fr) {
	if (!t->count)
		return true;
	if (!sample_at(m, t, t->count, &fr->bytes, NULL))
		return false;
	fr->time = time_of(t, t->count);
	if (t->field) { /* the moov's sizes, held from here on */
		uint16_t *sizes = m_alloc(m, t->count, sizeof *sizes);
		for (uint32_t i = 0, size; sizes && i < t->count; i++) {
			if (!disk_size(m, t, i, &size)) {
				m_free(m, sizes, (size_t)t->count * sizeof *sizes);
				return false;
			}
			sizes[i] = (uint16_t)size;
		}
		if (!sizes)
			return false;
		m_free(m, t->prefix, ((size_t)(t->n_sizes >> t->shift) + 1) * sizeof *t->prefix);
		m_free(m, t->win, MP4_WINDOW * sizeof *t->win);
		t->prefix = NULL;
		t->win = NULL;
		t->field = 0;
		t->sizes = sizes;
		t->n_sizes = t->count;
	} else if (t->const_size) {
		t->sizes = m_alloc(m, t->count, sizeof *t->sizes);
		if (!t->sizes)
			return false;
		for (uint32_t i = 0; i < t->count; i++)
			t->sizes[i] = (uint16_t)t->const_size;
		t->n_sizes = t->count;
		t->const_size = 0;
	} else {
		m_free(m, t->prefix, ((size_t)(t->n_sizes >> t->shift) + 1) * sizeof *t->prefix);
		t->prefix = NULL;
	}
	return true;
}

static bool add_sample(mp4_t *m, table_t *t, uint32_t size, uint32_t delta, frag_t *fr) {
	if (size > UINT16_MAX) {
		fail(m, "sample too large (sample %u is %u bytes, over 65535)", t->count, size);
		return false;
	}
	void *p = t->sizes;
	if (!grow(m, &p, &t->n_sizes, t->count, sizeof *t->sizes))
		return false;
	t->sizes = p;
	if (!t->n_stts || t->stts[t->n_stts - 1].delta != delta) {
		p = t->stts;
		if (!grow(m, &p, &t->cap_stts, t->n_stts, sizeof *t->stts))
			return false;
		t->stts = p;
		t->stts[t->n_stts++] = (stts_run_t){t->count, delta, fr->time};
	}
	t->sizes[t->count++] = (uint16_t)size;
	if (size > t->max_size)
		t->max_size = size;
	fr->bytes += size;
	fr->time += delta; /* < 2^63: under 2^31 samples of 32-bit deltas */
	return true;
}

/* Give back the doubling's slack and build the prefix sums. */
static bool frag_end(mp4_t *m, table_t *t, const frag_t *fr) {
	if (!t->count) {
		fail(m, "the audio track has no samples");
		return false;
	}
	uint16_t *s = m_realloc(m, t->sizes, (size_t)t->n_sizes * sizeof *s, (size_t)t->count * sizeof *s);
	if (!s)
		return false;
	t->sizes = s;
	t->n_sizes = t->count;
	t->shift = MP4_PREFIX_SHIFT;
	t->prefix = m_alloc(m, (size_t)(t->count >> MP4_PREFIX_SHIFT) + 1, sizeof *t->prefix);
	if (!t->prefix)
		return false;
	uint64_t total = 0;
	for (uint32_t i = 0;; i++) {
		if ((i & ((1u << MP4_PREFIX_SHIFT) - 1)) == 0)
			t->prefix[i >> MP4_PREFIX_SHIFT] = total;
		if (i == t->count)
			break;
		total += t->sizes[i];
	}
	stts_run_t *r = m_realloc(m, t->stts, (size_t)t->cap_stts * sizeof *r, (size_t)t->n_stts * sizeof *r);
	if (!r)
		return false;
	t->stts = r;
	t->cap_stts = t->n_stts;
	t->duration = fr->time;
	return true;
}

/* tfhd: version and flags, the track ID, then the fields the flags announce:
 * base data offset (0x1), sample description index (0x2), default sample
 * duration (0x8), size (0x10) and flags (0x20). Without a base data offset
 * the base is the moof (default-base-is-moof, 0x20000) or `next`: the moof
 * for its first traf, else where the previous traf's data ended. */
static bool parse_tfhd(mp4_t *m, const box_t *b, uint64_t moof_at, uint64_t next, const frag_t *fr, tfhd_t *tf) {
	uint8_t h[32];
	uint64_t len = b->end - b->body;
	if (len < 8 || !body_read(m, b, 0, h, len < sizeof h ? (size_t)len : sizeof h)) {
		fail(m, "truncated tfhd");
		return false;
	}
	uint32_t flags = be32(h) & 0xffffff;
	uint64_t need = 8 + (flags & 0x1 ? 8 : 0) + (flags & 0x2 ? 4 : 0) + (flags & 0x8 ? 4 : 0) + (flags & 0x10 ? 4 : 0) +
					(flags & 0x20 ? 4 : 0);
	if (len < need) {
		fail(m, "truncated tfhd");
		return false;
	}
	tf->id = be32(h + 4);
	tf->duration = tf->size = 0;
	for (int k = 0; k < fr->n_trex; k++)
		if (fr->trex[k].id == tf->id) {
			tf->duration = fr->trex[k].duration;
			tf->size = fr->trex[k].size;
			break;
		}
	size_t at = 8;
	if (flags & 0x1) {
		tf->base = be64(h + at);
		at += 8;
	} else {
		tf->base = flags & 0x20000 ? moof_at : next;
	}
	if (flags & 0x2)
		at += 4;
	if (flags & 0x8) {
		tf->duration = be32(h + at);
		at += 4;
	}
	if (flags & 0x10)
		tf->size = be32(h + at);
	return true;
}

/* trun: version and flags, a sample count, the data offset (0x1, from the
 * base) and the first sample's flags (0x4) when the flags announce them, then
 * per sample its duration (0x100), size (0x200), flags (0x400) and
 * composition offset (0x800) as announced. Its samples start at the base plus
 * its data offset, or without one at *data (where the previous run's data
 * ended, or the base for a traf's first run); *data is left where they end.
 * The audio track's samples (t non-NULL) are added to its table. */
static bool parse_trun(mp4_t *m, const box_t *b, const tfhd_t *tf, uint64_t *data, table_t *t, frag_t *fr) {
	uint8_t buf[MP4_BLOCK];
	if (!body_read(m, b, 0, buf, 8)) {
		fail(m, "truncated trun");
		return false;
	}
	uint32_t flags = be32(buf) & 0xffffff, count = be32(buf + 4);
	uint64_t head = 8;
	if (flags & 0x1) {
		if (!body_read(m, b, head, buf, 4)) {
			fail(m, "truncated trun");
			return false;
		}
		*data = tf->base + (uint64_t)(int64_t)(int32_t)be32(buf); /* (mod 2^64, as run_base) */
		head += 4;
	}
	if (flags & 0x4)
		head += 4;
	uint32_t esz = 4 * (uint32_t)(!!(flags & 0x100) + !!(flags & 0x200) + !!(flags & 0x400) + !!(flags & 0x800));
	if (esz ? !table_fits(b, head, count, esz) : head > b->end - b->body) {
		fail(m, "truncated trun");
		return false;
	}
	if (!t && !(flags & 0x200)) { /* another track's run: only where its data ends */
		*data += (uint64_t)count * tf->size;
		return true;
	}
	if (!(flags & 0x200)) {
		/* Samples of the default size: as many as the file holds (the
		 * count is otherwise bounded by nothing in the box, 4 G samples). */
		uint64_t left = *data < m->file_size ? m->file_size - *data : 0;
		uint64_t fit = tf->size ? left / tf->size : 0;
		if (count > fit)
			count = (uint32_t)fit;
	}
	if (t && count && !add_run(m, t, t->count, *data - fr->bytes))
		return false;
	uint64_t pos = b->body + head;
	for (uint32_t i = 0; i < count;) {
		uint32_t per = esz ? MP4_BLOCK / esz : MP4_BLOCK;
		uint32_t k = count - i < per ? count - i : per;
		if (esz && !rd(m, pos, buf, (size_t)k * esz)) {
			fail(m, "read error in trun");
			return false;
		}
		pos += (uint64_t)k * esz;
		for (uint32_t j = 0; j < k; j++, i++) {
			const uint8_t *e = buf + (size_t)j * esz;
			uint32_t delta = tf->duration, size = tf->size;
			if (flags & 0x100) {
				delta = be32(e);
				e += 4;
			}
			if (flags & 0x200)
				size = be32(e);
			*data += size;
			if (t && !add_sample(m, t, size, delta, fr))
				return false;
		}
	}
	return true;
}

/* A traf: its tfhd first, then its truns. *next is the base for a tfhd that
 * names none (see parse_tfhd), and is left where this traf's data ends. */
static bool parse_traf(mp4_t *m, const box_t *traf, uint64_t moof_at, uint64_t *next, table_t *t, frag_t *fr) {
	uint64_t pos = traf->body, data = 0;
	tfhd_t tf = {0};
	bool have_tfhd = false;
	box_t b;
	int r;
	while ((r = next_child(m, &pos, traf->end, &b)) == 1) {
		if (b.type == FOURCC('t', 'f', 'h', 'd') && !have_tfhd) {
			if (!parse_tfhd(m, &b, moof_at, *next, fr, &tf))
				return false;
			have_tfhd = true;
			data = tf.base;
		} else if (b.type == FOURCC('t', 'r', 'u', 'n')) {
			if (!have_tfhd) {
				fail(m, "malformed traf (a trun before its tfhd)");
				return false;
			}
			if (!parse_trun(m, &b, &tf, &data, tf.id == fr->audio_id ? t : NULL, fr)) {
				if (tf.id == fr->audio_id)
					return false;
				m->msg[0] = '\0'; /* another track's: its data's end is simply unknown */
				return true;
			}
		}
	}
	if (have_tfhd)
		*next = data;
	return r == 0;
}

static blocks_t *blocks_new(int fd) {
	blocks_t *b = malloc(sizeof *b);
	if (b) {
		memset(b->used, 0, sizeof b->used);
		b->fd = fd;
		b->tick = 0;
	}
	return b;
}

/* The audio track's fragments (track audio_id, with mvex's trex defaults),
 * appended to t after any samples the stbl gave it. The top level is walked
 * to the end of the file; a box that runs past it is the last, cut short (a
 * truncated download): a moof cut short is dropped, while a run of samples
 * cut short reads as a truncated file does (see mp4_read_sample). A
 * top-level box that cannot be read (trailing junk, a read error, the box
 * budget spent) ends the walk the same way. */
static bool load_fragments(mp4_t *m, const box_t *mvex, uint32_t audio_id, table_t *t) {
	frag_t fr = {.audio_id = audio_id};
	if (!read_trex(m, mvex, &fr) || !frag_begin(m, t, &fr))
		return false;
	/* Through blocks, as mp4_read_tags reads (see blocks_t): the moofs lie a
	 * fragment apart, and each seek to one would refill f's whole buffer. */
	blocks_t *own = NULL;
	if (!m->blocks && fileno(m->f) >= 0 && (own = blocks_new(fileno(m->f))) != NULL)
		m->blocks = own;
	bool ok = true;
	uint64_t pos = 0;
	box_t b;
	for (;;) {
		int r = box_at(m, pos, m->file_size, &b);
		if (r < 0 && r != -2)
			m->msg[0] = '\0';
		if (r <= 0)
			break;
		if (b.type == FOURCC('m', 'o', 'o', 'f')) {
			uint64_t next = pos, p2 = b.body;
			box_t c;
			int r2 = 0;
			while (ok && (r2 = next_child(m, &p2, b.end, &c)) == 1)
				if (c.type == FOURCC('t', 'r', 'a', 'f'))
					ok = parse_traf(m, &c, pos, &next, t, &fr);
			if (!ok || r2 < 0) {
				ok = false;
				break;
			}
		}
		pos = b.end;
	}
	if (own) {
		m->blocks = NULL;
		free(own);
	}
	return ok && frag_end(m, t, &fr);
}

/* --- sample description ------------------------------------------------------ */

/* The descriptor at *p: its tag and payload length, with *p moved to the
 * payload. False when it does not fit before end. */
static bool descriptor(const uint8_t **p, const uint8_t *end, uint8_t *tag, uint32_t *len) {
	if (end - *p < 2)
		return false;
	*tag = *(*p)++;
	uint32_t n = 0;
	for (int k = 0; k < 4; k++) {
		if (*p >= end)
			return false;
		uint8_t c = *(*p)++;
		n = n << 7 | (c & 0x7f);
		if (!(c & 0x80))
			break;
		if (k == 3)
			return false;
	}
	if (n > (uint32_t)(end - *p))
		return false;
	*len = n;
	return true;
}

/* esds: ES_Descriptor (3) > DecoderConfigDescriptor (4) > DecoderSpecificInfo (5). */
static bool parse_esds(mp4_t *m, const box_t *esds) {
	uint8_t buf[1024];
	uint64_t len = esds->end - esds->body;
	if (len < 4 || len > sizeof buf || !body_read(m, esds, 0, buf, (size_t)len)) {
		fail(m, "bad esds box");
		return false;
	}
	const uint8_t *p = buf + 4, *end = buf + len;
	uint8_t tag;
	uint32_t n;
	if (!descriptor(&p, end, &tag, &n))
		goto bad;
	if (tag == 3) {
		/* ES_ID, flags, then optional fields the flags announce */
		size_t skip = 3;
		if (n < 3)
			goto bad;
		uint8_t flags = p[2];
		if (flags & 0x80)
			skip += 2;
		if (flags & 0x40) {
			if (skip >= n)
				goto bad;
			skip += 1 + (size_t)p[skip];
		}
		if (flags & 0x20)
			skip += 2;
		if (skip > n)
			goto bad;
		end = p + n;
		p += skip;
		for (;;) { /* find the DecoderConfigDescriptor */
			if (!descriptor(&p, end, &tag, &n))
				goto bad;
			if (tag == 4)
				break;
			p += n;
		}
	} else if (tag != 4) {
		goto bad;
	}
	if (n < 13)
		goto bad;
	uint8_t oti = p[0];
	if (oti != 0x40 && oti != 0x66 && oti != 0x67 && oti != 0x68) {
		fail(m, "esds object type 0x%02x is not AAC", oti);
		return false;
	}
	end = p + n;
	p += 13;
	for (;;) {
		if (!descriptor(&p, end, &tag, &n)) {
			fail(m, "esds has no AudioSpecificConfig");
			return false;
		}
		if (tag == 5)
			break;
		p += n;
	}
	if (n < 2 || n > MP4_ASC_MAX) {
		fail(m, "bad AudioSpecificConfig length %u", n);
		return false;
	}
	memcpy(m->asc, p, n);
	m->asc_len = n;
	return true;
bad:
	fail(m, "malformed esds");
	return false;
}

/* The channel configuration from the AudioSpecificConfig (0 when unknown). */
static uint32_t asc_channels(const uint8_t *a, size_t len) {
	uint64_t bits = 0;
	for (size_t k = 0; k < 8; k++)
		bits = bits << 8 | (k < len ? a[k] : 0);
	unsigned at = 5;
	if ((bits >> 59) == 31)
		at += 6;
	unsigned freq = (unsigned)(bits >> (60 - at)) & 15;
	at += 4 + (freq == 15 ? 24 : 0);
	return at + 4 <= 8 * len ? (uint32_t)(bits >> (60 - at)) & 15 : 0;
}

/* The first entry of an stsd: true with *entry filled, false (message set)
 * when there is none or the stsd is malformed. */
static bool stsd_entry(mp4_t *m, const box_t *stsd, box_t *entry) {
	uint8_t h[8];
	if (!body_read(m, stsd, 0, h, 8) || be32(h + 4) == 0 || box_at(m, stsd->body + 8, stsd->end, entry) != 1) {
		fail(m, "malformed stsd");
		return false;
	}
	return true;
}

static mp4_codec_t codec_of(uint32_t entry_type) {
	return entry_type == FOURCC('m', 'p', '4', 'a')   ? MP4_CODEC_AAC
	       : entry_type == FOURCC('a', 'l', 'a', 'c') ? MP4_CODEC_ALAC
	                                                  : MP4_CODEC_NONE;
}

/* ALAC's 'alac' box: version and flags, then the cookie. */
static bool parse_alac_box(mp4_t *m, const box_t *b) {
	uint64_t len = b->end - b->body;
	if (len < 4 + 24) {
		fail(m, "ALAC config box too short");
		return false;
	}
	len -= 4;
	if (len > sizeof m->cookie)
		len = sizeof m->cookie;
	if (!body_read(m, b, 4, m->cookie, (size_t)len)) {
		fail(m, "read error in the ALAC config box");
		return false;
	}
	m->cookie_len = (size_t)len;
	return true;
}

/* The audio sample entry: the codec, the channel count and the codec's
 * configuration box (esds, or ALAC's 'alac'; either may sit inside a
 * QuickTime 'wave'). */
static bool parse_stsd(mp4_t *m, const box_t *stsd) {
	box_t entry;
	if (!stsd_entry(m, stsd, &entry))
		return false;
	char name[5];
	fourcc_str(entry.type, name);
	m->codec = codec_of(entry.type);
	if (m->codec == MP4_CODEC_NONE) {
		fail(m, "unsupported codec '%s' (not AAC or ALAC)", name);
		return false;
	}
	uint8_t e[28];
	if (!body_read(m, &entry, 0, e, 28)) {
		fail(m, "malformed %s sample entry", name);
		return false;
	}
	/* QuickTime sound description versions 1 and 2 add fields before the
	 * child boxes; version 2 moves the channel count. */
	uint16_t version = be16(e + 8);
	uint64_t kids = version == 1 ? 44 : version == 2 ? 64 : 28;
	m->channels = be16(e + 16);
	if (version == 2) {
		uint8_t c[4];
		m->channels = body_read(m, &entry, 40, c, 4) ? be32(c) : 0;
	}
	if (kids > entry.end - entry.body) {
		fail(m, "malformed %s sample entry", name);
		return false;
	}
	/* (mp4a's 0: the AudioSpecificConfig says) */
	if (m->channels > 8 || (m->channels == 0 && m->codec != MP4_CODEC_AAC)) {
		fail(m, "%s sample entry with %u channels", name, m->channels);
		return false;
	}
	const uint32_t want = m->codec == MP4_CODEC_AAC ? FOURCC('e', 's', 'd', 's') : FOURCC('a', 'l', 'a', 'c');
	uint64_t pos = entry.body + kids;
	box_t b;
	int r;
	while ((r = next_child(m, &pos, entry.end, &b)) == 1) {
		const box_t *found = NULL;
		box_t c;
		if (b.type == want) {
			found = &b;
		} else if (b.type == FOURCC('w', 'a', 'v', 'e')) { /* QuickTime: inside wave */
			uint64_t p2 = b.body;
			while (!found && next_child(m, &p2, b.end, &c) == 1)
				if (c.type == want)
					found = &c;
		}
		if (found)
			return m->codec == MP4_CODEC_AAC ? parse_esds(m, found) : parse_alac_box(m, found);
	}
	fail(m, "%s sample entry has no %s", name, m->codec == MP4_CODEC_AAC ? "esds" : "ALAC config");
	return false;
}

/* --- trim and chapters ------------------------------------------------------- */

/* v * to / from, rounded, without overflowing for v < 2^64 and 32-bit scales. */
static uint64_t rescale(uint64_t v, uint32_t to, uint32_t from) {
	uint64_t q = v / from, r = v % from;
	if (q > UINT64_MAX / to)
		return UINT64_MAX;
	return q * to + (r * to + from / 2) / from;
}

static mp4_trim_t find_trim(mp4_t *m, const trak_info_t *ti, uint32_t movie_ts, const smpb_t *smpb) {
	const uint64_t total = m->t.duration;
	bool edit = false;
	uint64_t media_time = 0, seg = 0;
	uint8_t h[8];
	if (ti->elst.end && body_read(m, &ti->elst, 0, h, 8)) {
		uint32_t n = be32(h + 4);
		uint32_t esz = h[0] == 1 ? 20 : 12;
		for (uint32_t k = 0; k < n && k < 16; k++) {
			uint8_t e[20];
			if (!body_read(m, &ti->elst, 8 + (uint64_t)k * esz, e, esz))
				break;
			int64_t mt = esz == 20 ? (int64_t)be64(e + 8) : (int64_t)(int32_t)be32(e + 4);
			if (mt < 0)
				continue; /* an empty edit (a delay): not a trim */
			media_time = (uint64_t)mt;
			seg = esz == 20 ? be64(e) : be32(e);
			edit = true;
			break;
		}
	}
	mp4_trim_t tr = {0, 0};
	if (edit && media_time > 0) {
		tr.priming = media_time;
		tr.valid = movie_ts ? rescale(seg, m->timescale, movie_ts) : 0;
	} else if (smpb->found && (smpb->priming || smpb->valid)) {
		tr.priming = smpb->priming;
		tr.valid = smpb->valid;
		if (!tr.valid && total > smpb->priming && total - smpb->priming > smpb->padding)
			tr.valid = total - smpb->priming - smpb->padding;
	} else if (edit && movie_ts) {
		uint64_t v = rescale(seg, m->timescale, movie_ts);
		tr.valid = v < total ? v : 0; /* a duration short of the track trims padding */
	}
	if (tr.priming >= total)
		return (mp4_trim_t){0, 0};
	if (tr.valid > total - tr.priming)
		tr.valid = total - tr.priming;
	return tr;
}

/* Copy n bytes of UTF-8 into a title, stopping at a NUL and cutting at a
 * character boundary. */
static void title_utf8(char *dst, size_t cap, const uint8_t *src, size_t n) {
	size_t len = 0;
	while (len < n && src[len])
		len++;
	if (len > cap - 1) {
		len = cap - 1;
		while (len > 0 && (src[len] & 0xc0) == 0x80)
			len--;
	}
	memcpy(dst, src, len);
	dst[len] = '\0';
}

/* UTF-16 (big-endian unless le) to a UTF-8 title, whole characters only. */
static void title_utf16(char *dst, size_t cap, const uint8_t *src, size_t n, bool le) {
	size_t o = 0;
	for (size_t k = 0; k + 1 < n; k += 2) {
		uint32_t u = le ? (uint32_t)(src[k + 1] << 8 | src[k]) : be16(src + k);
		if (u >= 0xd800 && u < 0xdc00 && k + 3 < n) {
			uint32_t lo = le ? (uint32_t)(src[k + 3] << 8 | src[k + 2]) : be16(src + k + 2);
			if (lo >= 0xdc00 && lo < 0xe000) {
				u = 0x10000 + ((u - 0xd800) << 10) + (lo - 0xdc00);
				k += 2;
			}
		}
		if (u == 0)
			break;
		if (u >= 0xd800 && u < 0xe000)
			u = 0xfffd;
		uint8_t c[4];
		size_t w;
		if (u < 0x80) {
			c[0] = (uint8_t)u;
			w = 1;
		} else if (u < 0x800) {
			c[0] = (uint8_t)(0xc0 | u >> 6);
			c[1] = (uint8_t)(0x80 | (u & 0x3f));
			w = 2;
		} else if (u < 0x10000) {
			c[0] = (uint8_t)(0xe0 | u >> 12);
			c[1] = (uint8_t)(0x80 | (u >> 6 & 0x3f));
			c[2] = (uint8_t)(0x80 | (u & 0x3f));
			w = 3;
		} else {
			c[0] = (uint8_t)(0xf0 | u >> 18);
			c[1] = (uint8_t)(0x80 | (u >> 12 & 0x3f));
			c[2] = (uint8_t)(0x80 | (u >> 6 & 0x3f));
			c[3] = (uint8_t)(0x80 | (u & 0x3f));
			w = 4;
		}
		if (o + w > cap - 1)
			break;
		memcpy(dst + o, c, w);
		o += w;
	}
	dst[o] = '\0';
}

/* Nero chpl: version, flags, then (version 1) 4 more bytes and a count, which
 * writers lay out as either a reserved byte and a 32-bit count or 4 reserved
 * bytes and an 8-bit count (identical below 256 entries); version 0 has an
 * 8-bit count right after the flags. Each entry: a 64-bit start in 100 ns, an
 * 8-bit title length, the title. The layout whose entries fill the box is
 * taken. */
static size_t parse_chpl(mp4_t *m, const box_t *chpl, mp4_chapter_t **out) {
	uint8_t h[9] = {0};
	uint64_t len = chpl->end - chpl->body;
	if (len < 5 || !body_read(m, chpl, 0, h, len < 9 ? (size_t)len : 9))
		return 0;
	typedef struct {
		uint64_t head;
		uint32_t count;
	} layout_t;
	const layout_t wide = {9, be32(h + 5)}, narrow = {5, h[4]};
	layout_t lay[2] = {wide, narrow};
	if (h[0] == 0) {
		lay[0] = narrow;
		lay[1] = wide;
	}
	int pick = -1;
	for (int pass = 0; pass < 2 && pick < 0; pass++)
		for (int l = 0; l < 2 && pick < 0; l++) {
			if (lay[l].head > len || lay[l].count == 0)
				continue;
			uint64_t pos = lay[l].head;
			uint32_t k = 0;
			for (; k < lay[l].count && pos + 9 <= len; k++) {
				uint8_t t;
				if (!body_read(m, chpl, pos + 8, &t, 1))
					break;
				pos += 9 + (uint64_t)t;
			}
			/* first pass: the entries end exactly at the box's end; second:
			 * they fit */
			if (k == lay[l].count && (pass ? pos <= len : pos == len))
				pick = l;
		}
	if (pick < 0)
		return 0;
	size_t n = lay[pick].count < MP4_MAX_CHAPTERS ? lay[pick].count : MP4_MAX_CHAPTERS;
	mp4_chapter_t *ch = m_alloc(m, n, sizeof *ch);
	if (!ch)
		return 0;
	uint64_t pos = lay[pick].head;
	for (size_t k = 0; k < n; k++) {
		uint8_t e[9 + 255];
		if (!body_read(m, chpl, pos, e, 9) || !body_read(m, chpl, pos + 9, e + 9, e[8])) {
			m_free(m, ch, n * sizeof *ch);
			return 0;
		}
		ch[k].start_ms = be64(e) / 10000;
		title_utf8(ch[k].title, sizeof ch[k].title, e + 9, e[8]);
		pos += 9 + (uint64_t)e[8];
	}
	*out = ch;
	return n;
}

static bool read_from(mp4_t *m, table_t *t, uint32_t i, uint8_t *buf, size_t cap, size_t *len);

/* The QuickTime chapter track: each sample is a 16-bit length and the title
 * (UTF-8, or UTF-16 after a byte order mark), maybe followed by atoms. With
 * n_nero chapters, as many as chpl gave, only their count is returned: the
 * titles lie all over the file, and chpl's are the ones used. */
static size_t parse_qt_chapters(mp4_t *m, const trak_info_t *ti, size_t n_nero, mp4_chapter_t **out) {
	if (!ti->timescale)
		return 0;
	table_t t = {0};
	size_t n = 0;
	mp4_chapter_t *ch = NULL;
	uint8_t *buf = NULL;
	if (!load_table(m, ti, &t, false))
		goto done;
	n = t.count < MP4_MAX_CHAPTERS ? t.count : MP4_MAX_CHAPTERS;
	if (n == n_nero)
		goto done;
	ch = m_alloc(m, n, sizeof *ch);
	buf = m_alloc(m, t.max_size ? t.max_size : 1, 1);
	if (!ch || !buf) {
		m_free(m, ch, n * sizeof *ch);
		ch = NULL;
		n = 0;
		goto done;
	}
	for (uint32_t i = 0; i < n; i++) {
		uint64_t start = time_of(&t, i);
		ch[i].start_ms = rescale(start, 1000, ti->timescale);
		ch[i].title[0] = '\0';
		size_t len;
		if (!read_from(m, &t, i, buf, t.max_size, &len) || len < 2)
			continue;
		size_t tl = be16(buf);
		if (tl > len - 2)
			tl = len - 2;
		const uint8_t *s = buf + 2;
		if (tl >= 2 && s[0] == 0xfe && s[1] == 0xff)
			title_utf16(ch[i].title, sizeof ch[i].title, s + 2, tl - 2, false);
		else if (tl >= 2 && s[0] == 0xff && s[1] == 0xfe)
			title_utf16(ch[i].title, sizeof ch[i].title, s + 2, tl - 2, true);
		else
			title_utf8(ch[i].title, sizeof ch[i].title, s, tl);
	}
	*out = ch;
done:
	m_free(m, buf, buf ? (t.max_size ? t.max_size : 1) : 0);
	table_free(m, &t);
	m->msg[0] = '\0'; /* a broken chapter track is not an error */
	return n;
}

static void find_chapters(mp4_t *m, const trak_info_t *audio, const trak_info_t *traks, int n_traks,
						  const box_t *chpl) {
	mp4_chapter_t *nero = NULL, *qt = NULL;
	size_t n_nero = chpl->end ? parse_chpl(m, chpl, &nero) : 0;
	size_t n_qt = 0;
	uint8_t id[4];
	/* (as many as there are tracks at most: each names one whose tables are read, and the box may hold millions) */
	for (uint64_t off = 0; audio->chap.end && !n_qt && off < 4 * MP4_MAX_TRAKS && body_read(m, &audio->chap, off, id, 4);
		 off += 4) {
		uint32_t want = be32(id);
		for (int k = 0; want && k < n_traks; k++)
			if (traks[k].id == want && &traks[k] != audio) {
				n_qt = parse_qt_chapters(m, &traks[k], n_nero, &qt);
				break;
			}
	}
	m->msg[0] = '\0';
	bool use_nero = n_nero && (!n_qt || n_nero == n_qt);
	if (use_nero) {
		m_free(m, qt, qt ? n_qt * sizeof *qt : 0);
		m->chapters = nero;
		m->n_chapters = n_nero;
	} else {
		m_free(m, nero, n_nero * sizeof *nero);
		m->chapters = qt;
		m->n_chapters = n_qt;
	}
}

/* --- open -------------------------------------------------------------------- */

/* What the moov walk found. audio points into traks. */
typedef struct {
	trak_info_t traks[MP4_MAX_TRAKS];
	int n_traks;
	const trak_info_t *audio;
	uint32_t movie_ts;
	box_t chpl;
	box_t mvex; /* end == 0: not a fragmented file */
	smpb_t smpb;
} moov_t;

/* Find the moov and walk it: where each track's boxes are, udta's chpl and
 * iTunSMPB (and its tags, when tags is non-NULL), and which track is the
 * audio (w->audio, with its stsd and timescale). Nothing is parsed inside
 * the stsd and no sample table is loaded. */
static bool find_audio(mp4_t *m, moov_t *w, media_tags_t *tags) {
	off_t size = -1;
	struct stat st;
	if (m->blocks) {
		if (fstat(m->blocks->fd, &st) == 0)
			size = st.st_size;
	} else if (fseeko(m->f, 0, SEEK_END) == 0) {
		size = ftello(m->f);
	}
	if (size < 0) {
		fail(m, "cannot seek");
		return false;
	}
	m->file_size = (uint64_t)size;

	/* Top level: find the moov. A box that runs past the end of the file is
	 * the last one (a truncated mdat), unless it is the moov. */
	box_t moov = {0}, b;
	uint64_t pos = 0;
	for (;;) {
		int r = box_at(m, pos, m->file_size, &b);
		if (r < 0 && r != -2) {
			fail(m, "not an MP4 file");
			return false;
		}
		if (r == 0)
			break;
		if (b.type == FOURCC('m', 'o', 'o', 'v')) {
			if (r == -2) {
				fail(m, "the moov box runs past the end of the file (truncated)");
				return false;
			}
			moov = b;
			break;
		}
		if (r == -2)
			break;
		pos = b.end;
	}
	if (!moov.end) {
		fail(m, "no moov box: not an MP4 file, or its index is missing");
		return false;
	}

	/* A malformed box in a track of another kind (chapters, text, video) or
	 * in udta (tags, chpl) costs only what it holds: that track, or the tags,
	 * chapters and iTunSMPB trim not yet found; the file still plays. In the
	 * audio track (the first 'soun' one) it is fatal. A track that breaks
	 * before its hdlr is skipped too: if no audio track turns up, its error
	 * is the reason given. */
	memset(w, 0, sizeof *w);
	char skipped[sizeof m->msg] = ""; /* why the first broken track was skipped */
	bool have_audio = false;
	pos = moov.body;
	int r;
	while ((r = next_child(m, &pos, moov.end, &b)) == 1) {
		if (b.type == FOURCC('m', 'v', 'h', 'd')) {
			uint8_t h[24];
			if (body_read(m, &b, 0, h, 1))
				w->movie_ts = body_read(m, &b, h[0] == 1 ? 20 : 12, h + 4, 4) ? be32(h + 4) : 0;
		} else if (b.type == FOURCC('t', 'r', 'a', 'k') && w->n_traks < MP4_MAX_TRAKS) {
			trak_info_t *ti = &w->traks[w->n_traks];
			memset(ti, 0, sizeof *ti);
			bool sound = false;
			if (walk_trak(m, &b, b.type, ti)) {
				w->n_traks++;
				sound = ti->handler == FOURCC('s', 'o', 'u', 'n');
			} else if (ti->handler == FOURCC('s', 'o', 'u', 'n') && !have_audio) {
				return false;
			} else {
				if (!skipped[0])
					memcpy(skipped, m->msg, sizeof skipped);
				m->msg[0] = '\0';
			}
			have_audio |= sound;
		} else if (b.type == FOURCC('u', 'd', 't', 'a')) {
			if (!walk_udta(m, &b, &w->chpl, &w->smpb, tags)) {
				m->gain_ok = false;
				m->msg[0] = '\0';
			}
		} else if (b.type == FOURCC('m', 'v', 'e', 'x') && !w->mvex.end) {
			w->mvex = b;
		}
	}
	if (r < 0)
		return false;

	const trak_info_t *audio = NULL;
	for (int k = 0; k < w->n_traks && !audio; k++)
		if (w->traks[k].handler == FOURCC('s', 'o', 'u', 'n'))
			audio = &w->traks[k];
	if (!audio) {
		fail(m, MP4_NO_AUDIO "%s%s", skipped[0] ? " (a track skipped: " : "", skipped[0] ? skipped : "");
		if (skipped[0] && strlen(m->msg) + 1 < sizeof m->msg) strcat(m->msg, ")");
		return false;
	}
	if (!audio->stsd.end || !audio->timescale) {
		fail(m, "the audio track has no sample description or timescale");
		return false;
	}
	w->audio = audio;
	return true;
}

/* find_audio, then the audio track's timescale and sample description. */
static bool walk_moov(mp4_t *m, moov_t *w, media_tags_t *tags) {
	if (!find_audio(m, w, tags))
		return false;
	m->timescale = w->audio->timescale;
	if (!parse_stsd(m, &w->audio->stsd))
		return false;
	if (!m->channels)
		m->channels = asc_channels(m->asc, m->asc_len);
	return true;
}

/* The audio track's sample table: its stbl's, then a fragmented file's
 * moofs' (whose stbl may be empty). */
static bool load_audio(mp4_t *m, const moov_t *w, table_t *t) {
	if (!w->mvex.end)
		return load_table(m, w->audio, t, true);
	if (stbl_count(m, w->audio) && !load_table(m, w->audio, t, false))
		return false;
	return load_fragments(m, &w->mvex, w->audio->id, t);
}

static bool open_moov(mp4_t *m) {
	moov_t w;
	/* The tags are read for ReplayGain alone, here so that the engine need not open the file again for it. */
	media_tags_t *tags = calloc(1, sizeof *tags);
	if (tags)
		tags->gain = media_gain_unknown();
	m->gain_ok = tags != NULL;
	bool ok = walk_moov(m, &w, tags);
	m->gain = tags && m->gain_ok ? tags->gain : media_gain_unknown();
	free(tags);
	if (!ok || !load_audio(m, &w, &m->t))
		return false;
	uint64_t start = 0;
	uint32_t size;
	if (m->t.layout ? !by_chunk(m, &m->t, 0, &start, &size) : (start = m->t.run_base[0], false))
		return false;
	if (start >= m->file_size) {
		fail(m, "the sample data starts past the end of the file");
		return false;
	}
	m->trim = find_trim(m, w.audio, w.movie_ts, &w.smpb);
	find_chapters(m, w.audio, w.traks, w.n_traks, &w.chpl);
	return true;
}

/* m reads f, through blocks for now; a stream with no file descriptor (or no memory for them) through stdio. */
static void attach(mp4_t *m, FILE *f) {
	m->f = f;
	m->fd = fileno(f);
	if (m->fd >= 0)
		m->blocks = blocks_new(m->fd);
}

mp4_t *mp4_open(FILE *f, char *err, size_t errlen) {
	mp4_t *m = calloc(1, sizeof *m);
	if (!m) {
		if (err && errlen)
			snprintf(err, errlen, "out of memory");
		return NULL;
	}
	attach(m, f);
	m->playing = true;
	m->bytes = m->peak = sizeof *m;
	bool ok = open_moov(m);
	free(m->blocks);
	m->blocks = NULL;
	if (!ok) {
		if (err && errlen)
			snprintf(err, errlen, "%s", m->msg[0] ? m->msg : "not an MP4 file");
		mp4_close(m);
		return NULL;
	}
	/* An I/O error in a box the audio does not need was let go above; it
	 * must not be taken later for one in the audio (see rd). */
	clearerr(f);
	return m;
}

bool mp4_read_tags(FILE *f, media_tags_t *t, char *err, size_t errlen) {
	mp4_t *m = calloc(1, sizeof *m);
	moov_t *w = malloc(sizeof *w);
	bool ok = m && w;
	if (!ok) {
		if (err && errlen)
			snprintf(err, errlen, "out of memory");
	} else {
		attach(m, f);
		m->bytes = m->peak = sizeof *m;
		/* The trim as mp4_open finds it, over the mdhd's duration instead of
		 * the sample table's (the two agree in a well-formed file). A
		 * fragmented file's mdhd counts only the moov's own samples (if any):
		 * its mehd gives the whole (the longest track's: trusted only with
		 * the audio track alone; some writers leave out the priming that the
		 * trim then takes off again, 1024 or 2048 frames), else its moofs
		 * are read for their samples, a fragment apart all through the
		 * file. */
		ok = walk_moov(m, w, t);
		uint64_t whole = ok && w->mvex.end && w->n_traks == 1 ? mehd_duration(m, &w->mvex) : 0;
		if (whole && w->movie_ts)
			m->t.duration = rescale(whole, m->timescale, w->movie_ts);
		else if (ok && w->mvex.end)
			ok = load_audio(m, w, &m->t);
		else if (ok)
			m->t.duration = w->audio->duration;
		if (!ok && err && errlen)
			snprintf(err, errlen, "%s", m->msg[0] ? m->msg : "not an MP4 file");
	}
	if (ok) {
		mp4_trim_t tr = find_trim(m, w->audio, w->movie_ts, &w->smpb);
		uint64_t frames = tr.valid ? tr.valid : m->t.duration - tr.priming;
		t->duration_ms = rescale(frames, 1000, m->timescale);
		t->rate = m->timescale;
		if (m->codec == MP4_CODEC_ALAC) {
			/* (the cookie's bitDepth and numChannels) */
			t->bits = m->cookie[5];
			t->channels = m->cookie[9];
			snprintf(t->codec, sizeof t->codec, "ALAC");
		} else {
			t->bits = 0;
			t->channels = m->channels > UINT8_MAX ? UINT8_MAX : (uint8_t)m->channels;
			snprintf(t->codec, sizeof t->codec, "AAC");
		}
	}
	clearerr(f);
	free(w);
	if (m) {
		table_free(m, &m->t);
		free(m->blocks);
	}
	free(m);
	return ok;
}

void mp4_close(mp4_t *m) {
	if (!m)
		return;
	table_free(m, &m->t);
	m_free(m, m->chapters, m->n_chapters * sizeof *m->chapters);
	free(m);
}

/* --- queries ----------------------------------------------------------------- */

mp4_codec_t mp4_codec(const mp4_t *m) {
	return m->codec;
}

const uint8_t *mp4_asc(const mp4_t *m, size_t *len) {
	*len = m->asc_len;
	return m->asc;
}

const uint8_t *mp4_alac_cookie(const mp4_t *m, size_t *len) {
	*len = m->cookie_len;
	return m->cookie;
}

uint32_t mp4_timescale(const mp4_t *m) {
	return m->timescale;
}

uint32_t mp4_channels(const mp4_t *m) {
	return m->channels;
}

uint32_t mp4_sample_count(const mp4_t *m) {
	return m->t.count;
}

uint32_t mp4_sample_duration(const mp4_t *m, uint32_t i) {
	if (i >= m->t.count)
		return 0;
	return m->t.stts[stts_run_of(&m->t, i)].delta;
}

uint64_t mp4_sample_time(const mp4_t *m, uint32_t i) {
	return i >= m->t.count ? m->t.duration : time_of(&m->t, i);
}

uint32_t mp4_sample_at_time(const mp4_t *m, uint64_t t) {
	const table_t *tb = &m->t;
	if (t >= tb->duration)
		return tb->count;
	uint32_t lo = 0, hi = tb->n_stts; /* last run starting at or before t */
	while (hi - lo > 1) {
		uint32_t mid = lo + (hi - lo) / 2;
		if (tb->stts[mid].first_time <= t)
			lo = mid;
		else
			hi = mid;
	}
	const stts_run_t *r = &tb->stts[lo];
	uint32_t end = lo + 1 < tb->n_stts ? tb->stts[lo + 1].first_sample : tb->count;
	if (!r->delta)
		return end - 1;
	uint64_t i = r->first_sample + (t - r->first_time) / r->delta;
	return i < end ? (uint32_t)i : end - 1;
}

size_t mp4_max_sample_size(const mp4_t *m) {
	return m->t.max_size;
}

static bool read_from(mp4_t *m, table_t *t, uint32_t i, uint8_t *buf, size_t cap, size_t *len) {
	if (i >= t->count)
		return false;
	uint64_t at;
	uint32_t size;
	if (t->layout) {
		if (!by_chunk(m, t, i, &at, &size))
			return false;
		*len = size;
		return size <= cap && rd(m, at, buf, size);
	}
	uint32_t lo = 0, hi = t->n_runs; /* last run with run_first <= i */
	while (hi - lo > 1) {
		uint32_t mid = lo + (hi - lo) / 2;
		if (t->run_first[mid] <= i)
			lo = mid;
		else
			hi = mid;
	}
	if (!sample_at(m, t, i, &at, &size))
		return false;
	at += t->run_base[lo];
	*len = size;
	return size <= cap && rd(m, at, buf, size);
}

bool mp4_read_sample(mp4_t *m, uint32_t i, uint8_t *buf, size_t cap, size_t *len) {
	size_t n = 0;
	bool ok = read_from(m, &m->t, i, buf, cap, &n);
	if (len)
		*len = n;
	return ok;
}

mp4_trim_t mp4_trim(const mp4_t *m) {
	return m->trim;
}

size_t mp4_chapters(const mp4_t *m, const mp4_chapter_t **out) {
	*out = m->chapters;
	return m->n_chapters;
}

size_t mp4_chapters_frames(const mp4_t *m, uint32_t rate, uint64_t *start_frames, char (*titles)[128], size_t cap) {
	const mp4_chapter_t *ch = m->chapters;
	size_t n = m->n_chapters;
	for (size_t i = 0; i < n && i < cap; i++) {
		if (start_frames)
			start_frames[i] = (ch[i].start_ms * rate + 500) / 1000;
		if (titles) {
			memcpy(titles[i], ch[i].title, sizeof titles[i]);
			titles[i][sizeof titles[i] - 1] = '\0';
		}
	}
	return n;
}

size_t mp4_bytes_allocated(const mp4_t *m) {
	return m->peak;
}

/* ReplayGain lookup does not need an audio track or its stream facts. */
bool mp4_read_gain(FILE *f, media_gain_t *gain) {
	*gain = media_gain_unknown();
	mp4_t *m = calloc(1, sizeof *m);
	if (!m)
		return false;
	attach(m, f);
	struct stat st;
	bool ok = fstat(fileno(f), &st) == 0 && st.st_size >= 0;
	media_tags_t tags = {0};
	tags.gain = media_gain_unknown();
	if (ok) {
		m->file_size = (uint64_t)st.st_size;
		uint64_t pos = 0;
		box_t b;
		int r;
		bool found = false;
		while ((r = next_child(m, &pos, m->file_size, &b)) == 1) {
			if (b.type != FOURCC('m', 'o', 'o', 'v'))
				continue;
			found = true;
			uint64_t p = b.body;
			box_t c, chpl = {0};
			smpb_t smpb = {0};
			int inner;
			while ((inner = next_child(m, &p, b.end, &c)) == 1) {
				if (c.type == FOURCC('u', 'd', 't', 'a') && !walk_udta(m, &c, &chpl, &smpb, &tags)) {
					ok = false;
					break;
				}
			}
			ok = ok && inner == 0;
			break;
		}
		ok = ok && found && r >= 0 && !ferror(f);
	}
	if (ok)
		*gain = tags.gain;
	free(m->blocks);
	free(m);
	return ok;
}

media_gain_t mp4_gain(const mp4_t *m) {
	return m->gain;
}
