#define _GNU_SOURCE /* fopencookie */
#include "src/decoders/decoder_priv.h"
#include "src/decoders/ogg.h"

/* The declarations only; the implementation is in vendor_impl.c. */
#define STB_VORBIS_NO_PUSHDATA_API
#define STB_VORBIS_HEADER_ONLY
#include "third_party/stb/stb_vorbis.c"

#include <stdlib.h>
#include <string.h>

#define CHUNK_FRAMES 1024

/* stb_vorbis allocates all its setup from one block (stb_vorbis_alloc)
 * instead of malloc. A damaged setup header then cannot leak the pieces that
 * its failure paths forget to free, nor ask for gigabytes: it runs out of
 * block and the open fails. The block is SETUP_BYTES for the setup proper
 * (codebooks, floors, window tables: a few hundred KB in a real file, and
 * the pages it leaves untouched cost nothing) plus room for the comment
 * header, which stb copies into the block whole. Those copies are written,
 * so they would stay resident while the track is open (an embedded cover of
 * 3 MB costs 3 MB, twice at a gapless join, with about 19 MB free on the R1
 * while it plays), though nothing reads them: so a file's comments are
 * hidden from stb (bare_file, below). Where they cannot be, comments that
 * would need more than COMMENTS_MAX refuse the file. */
#define SETUP_BYTES (4 * 1024 * 1024)
#define COMMENTS_MAX (2 * 1024 * 1024)

/* A live stream's way in (see below). */
typedef struct chain chain_t;

typedef struct {
	stb_vorbis *v;
	void *setup;
	chain_t *chain;  /* live: v reads from this, through in; else NULL */
	FILE *in;
	uint8_t channels;
	uint32_t rate;
	uint64_t length; /* frames, 0 if unknown */
	uint64_t pos;    /* frames delivered since the last seek */
	bool dead;       /* the track has ended (or failed): reads give 0 */
	bool fail_next;  /* frames were returned before a decode error: report it next */
} vorbis_t;

static bool no_comment(void *ctx, const char *k, size_t kl, const char *v, size_t vl) {
	(void)ctx, (void)k, (void)kl, (void)v, (void)vl;
	return true;
}

/* What stb's copy of the comment header takes of the block: the vendor
 * string, the array of comment pointers and each comment, every one with a
 * terminating NUL and rounded up to 8 bytes (setup_malloc). At most, so that
 * it need not know each comment's length. */
static uint64_t comments_need(const ogg_comment_sizes_t *s) {
	return (uint64_t)s->vendor + 8 + (uint64_t)s->count * sizeof(char *) + 7 + s->bytes + (uint64_t)s->count * 8;
}

/* --- live: one logical stream at a time ------------------------------------ */

/* stb_vorbis moves its FILE as it opens (an ftell, and an fseek past each
 * header's end), and the comment check before it goes back to the start; and
 * it reads on through the end of a logical stream into the next's headers.
 * So a live stream reaches it through a FILE of its own, over the source's:
 * the pages of one logical stream, whole, with every byte since its start
 * kept until the open is done so that those seeks can land. A seek forward
 * reads on. The page that begins the next logical stream (a station sends
 * each song as one) ends this FILE, and waits for the next. */
#define PAGE_HEADER 27
#define PAGE_MAX (PAGE_HEADER + 255 + 255 * 255)
#define PAGE_BOS 2 /* the header type's flag: first page of a logical stream */
/* A station's headers are a few KiB: comments, and the setup. More than this
 * is not one, and is not kept. */
#define CHAIN_KEPT_MAX (1024 * 1024)
#define CHAIN_SKIP_BYTES 4096

struct chain {
	FILE *src;
	uint8_t page[PAGE_MAX]; /* the page being handed out */
	size_t page_len, page_at;
	uint32_t serial;
	bool started;    /* serial is this logical stream's */
	bool ended;      /* page is the next logical stream's first */
	bool keeping;    /* the open is not done: bytes handed out go to kept too */
	uint8_t *kept;   /* the bytes from pos 0, for a seek back; freed once passed */
	size_t kept_len, kept_cap;
	uint64_t pos;    /* of the FILE, from this logical stream's start */
};

static uint32_t page_serial(const uint8_t *p) {
	return (uint32_t)p[14] | (uint32_t)p[15] << 8 | (uint32_t)p[16] << 16 | (uint32_t)p[17] << 24;
}

/* Reads a whole page from the source. False at its end, a page cut short, or
 * what is not a page: the stream ends there, cleanly. */
static bool chain_read_page(chain_t *c) {
	uint8_t *p = c->page;
	if (fread(p, 1, PAGE_HEADER, c->src) != PAGE_HEADER || memcmp(p, "OggS", 4) != 0 || p[4] != 0)
		return false;
	size_t nseg = p[26], body = 0;
	if (fread(p + PAGE_HEADER, 1, nseg, c->src) != nseg)
		return false;
	for (size_t i = 0; i < nseg; i++)
		body += p[PAGE_HEADER + i];
	if (fread(p + PAGE_HEADER + nseg, 1, body, c->src) != body)
		return false;
	c->page_len = PAGE_HEADER + nseg + body;
	c->page_at = 0;
	return true;
}

/* The next page of this logical stream; pages of another are dropped. False
 * at its end: the source's, or the next one's first page, left waiting. */
static bool chain_next_page(chain_t *c) {
	for (;;) {
		if (!chain_read_page(c)) {
			c->page_len = c->page_at = 0;
			return false;
		}
		if (c->started && (c->page[5] & PAGE_BOS)) {
			c->ended = true;
			return false;
		}
		if (!c->started) {
			c->serial = page_serial(c->page);
			c->started = true;
		}
		if (page_serial(c->page) == c->serial)
			return true;
	}
}

static bool chain_keep(chain_t *c, const uint8_t *p, size_t n) {
	if (c->kept_len + n > CHAIN_KEPT_MAX)
		return false;
	if (c->kept_len + n > c->kept_cap) {
		size_t cap = c->kept_cap ? c->kept_cap : 64 * 1024;
		while (cap < c->kept_len + n)
			cap *= 2;
		uint8_t *kept = realloc(c->kept, cap);
		if (!kept)
			return false;
		c->kept = kept;
		c->kept_cap = cap;
	}
	memcpy(c->kept + c->kept_len, p, n);
	c->kept_len += n;
	return true;
}

static ssize_t chain_read(void *cookie, char *buf, size_t n) {
	chain_t *c = cookie;
	if (c->pos < c->kept_len) { /* come back over by a seek */
		size_t k = c->kept_len - (size_t)c->pos < n ? c->kept_len - (size_t)c->pos : n;
		memcpy(buf, c->kept + c->pos, k);
		c->pos += k;
		return (ssize_t)k;
	}
	if (!c->keeping && c->kept) {
		free(c->kept);
		c->kept = NULL;
		c->kept_len = c->kept_cap = 0;
	}
	if (c->ended || (c->page_at == c->page_len && !chain_next_page(c)))
		return 0;
	size_t k = c->page_len - c->page_at < n ? c->page_len - c->page_at : n;
	if (c->keeping && !chain_keep(c, c->page + c->page_at, k))
		return 0; /* the open fails, on what it was given */
	memcpy(buf, c->page + c->page_at, k);
	c->page_at += k;
	c->pos += k;
	return (ssize_t)k;
}

static int chain_seek(void *cookie, off64_t *off, int whence) {
	chain_t *c = cookie;
	off64_t to = whence == SEEK_SET ? *off : whence == SEEK_CUR ? (off64_t)c->pos + *off : -1;
	if (to < 0 || (to < (off64_t)c->pos && !c->keeping))
		return -1;
	if (to <= (off64_t)c->pos) {
		c->pos = (uint64_t)to;
	} else {
		char skip[CHAIN_SKIP_BYTES];
		for (off64_t left; (left = to - (off64_t)c->pos) > 0;) {
			ssize_t got = chain_read(c, skip, left < (off64_t)sizeof skip ? (size_t)left : sizeof skip);
			if (got <= 0)
				return -1;
		}
	}
	*off = (off64_t)c->pos;
	return 0;
}

/* A FILE over the logical stream the chain is at the start of. */
static FILE *chain_file(chain_t *c) {
	cookie_io_functions_t io = {.read = chain_read, .seek = chain_seek};
	c->keeping = true;
	return fopencookie(c, "rb", io);
}

/* The open is done: the bytes it left unread (they may be kept ones) still
 * come, and nothing goes back over them. */
static void chain_opened(chain_t *c) {
	c->keeping = false;
}

/* Moves on to the logical stream whose first page waits. */
static void chain_begin_next(chain_t *c) {
	c->serial = page_serial(c->page);
	c->ended = false;
	c->kept_len = 0;
	c->pos = 0;
}

static void chain_free(chain_t *c) {
	if (c) {
		free(c->kept);
		free(c);
	}
}

/* --- a file: its comments hidden from stb ----------------------------------- */

/* A file reaches stb through a FILE of its own over f, in which the comment
 * header's vendor length and comment count read as 0, and the byte after them
 * (which stb then takes for the framing bit) has its low bit set: stb skips
 * the rest of the packet and copies no comment. A real file has them where
 * comment_fields looks: the comment header starts the stream's second page,
 * whose first segment holds all 16 bytes. The page CRC is not checked by stb
 * there. Any other layout reaches stb as it is. */
typedef struct {
	FILE *f;
	off64_t pos;  /* of this FILE */
	off64_t fpos; /* of f */
	off64_t at;   /* the vendor length's offset */
} bare_t;

#define BARE_PATCHED 9

static ssize_t bare_read(void *cookie, char *buf, size_t n) {
	bare_t *b = cookie;
	if (b->pos != b->fpos) {
		if (fseeko(b->f, b->pos, SEEK_SET) != 0)
			return -1;
		b->fpos = b->pos;
	}
	size_t got = fread(buf, 1, n, b->f);
	if (got == 0)
		return ferror(b->f) ? -1 : 0;
	for (off64_t k = 0; k < BARE_PATCHED; k++) {
		off64_t o = b->at + k - b->pos;
		if (o >= 0 && o < (off64_t)got)
			buf[o] = k < 8 ? 0 : (char)(buf[o] | 1);
	}
	b->pos += (off64_t)got;
	b->fpos = b->pos;
	return (ssize_t)got;
}

static int bare_seek(void *cookie, off64_t *off, int whence) {
	bare_t *b = cookie;
	off64_t to = *off;
	if (whence == SEEK_CUR) {
		to += b->pos;
	} else if (whence == SEEK_END) {
		if (fseeko(b->f, 0, SEEK_END) != 0 || (b->fpos = ftello(b->f)) < 0)
			return -1;
		to += b->fpos;
	}
	if (to < 0)
		return -1;
	*off = b->pos = to;
	return 0;
}

static int bare_close(void *cookie) {
	free(cookie);
	return 0;
}

/* Where f's comment header has its vendor length (see above); false when f is
 * not laid out so. */
static bool comment_fields(FILE *f, off64_t *at) {
	uint8_t h[PAGE_HEADER + 255], serial[4];
	off64_t pos = 0;
	for (int page = 0; page < 2; page++) {
		if (fseeko(f, pos, SEEK_SET) != 0 || fread(h, 1, PAGE_HEADER, f) != PAGE_HEADER || memcmp(h, "OggS", 4) != 0)
			return false;
		size_t nseg = h[26], body = 0;
		if (fread(h + PAGE_HEADER, 1, nseg, f) != nseg)
			return false;
		for (size_t i = 0; i < nseg; i++)
			body += h[PAGE_HEADER + i];
		if (page == 0) {
			memcpy(serial, h + 14, 4);
			pos += (off64_t)(PAGE_HEADER + nseg + body);
			continue;
		}
		uint8_t id[7];
		if (memcmp(h + 14, serial, 4) != 0 || (h[5] & 3) || nseg == 0 || h[PAGE_HEADER] < 16 ||
			fread(id, 1, sizeof id, f) != sizeof id || memcmp(id, "\x03vorbis", 7) != 0)
			return false;
		*at = pos + (off64_t)(PAGE_HEADER + nseg + sizeof id);
	}
	return true;
}

/* f with its comments hidden, as above; NULL when they cannot be (or no
 * memory): stb then reads f itself. */
static FILE *bare_file(FILE *f) {
	off64_t at;
	bare_t *b = comment_fields(f, &at) ? malloc(sizeof *b) : NULL;
	if (!b)
		return NULL;
	*b = (bare_t){f, 0, -1, at};
	cookie_io_functions_t io = {.read = bare_read, .seek = bare_seek, .close = bare_close};
	FILE *g = fopencookie(b, "rb", io);
	if (!g)
		free(b);
	return g;
}

/* Checks f's headers and opens stb_vorbis on it, from its start, or on bare
 * (bare_file's view of f) when not NULL; the first frame is decoded. NULL,
 * with a message in err, for what it will not play. */
static stb_vorbis *open_stb(FILE *f, FILE *bare, bool live, void **setup_out, stb_vorbis_info *info, char *err,
							size_t errlen) {
	/* stb_vorbis trusts the comment header's counts and lengths: a damaged
	 * one makes it allocate absurd sizes and then free what it never set up
	 * (a crash). ogg_read_comments bounds every count and length by the
	 * packet's real size, so a header it refuses is never handed over, and
	 * measures it for the block. */
	ogg_comment_sizes_t sizes;
	if (!ogg_read_comments(f, "\x03vorbis", 7, no_comment, NULL, &sizes) || fseeko(f, 0, SEEK_SET) != 0) {
		decoder_set_err(err, errlen, "not a valid Ogg Vorbis file");
		return NULL;
	}
	if (bare)
		sizes = (ogg_comment_sizes_t){0}; /* what stb sees */
	uint64_t need = comments_need(&sizes);
	if (need > COMMENTS_MAX) {
		decoder_set_err(err, errlen, "Vorbis comments too large");
		return NULL;
	}
	size_t bytes = SETUP_BYTES + (size_t)need;
	void *setup = malloc(bytes);
	if (!setup) {
		decoder_set_err(err, errlen, "out of memory");
		return NULL;
	}
	stb_vorbis_alloc alloc = {(char *)setup, (int)bytes};
	int e = 0;
	/* (close_handle_on_close 0: decoder.c closes f. A live stream's length,
	 * which nothing will use, is not looked for at its end.) */
	stb_vorbis *v = live ? stb_vorbis_open_file_section(f, 0, &e, &alloc, 0x7fffffff)
	                     : stb_vorbis_open_file(bare ? bare : f, 0, &e, &alloc);
	if (!v) {
		decoder_set_err(err, errlen, "not a valid Ogg Vorbis file");
		free(setup);
		return NULL;
	}
	*info = stb_vorbis_get_info(v);
	if (info->channels < 1 || info->channels > 2 || info->sample_rate == 0) {
		decoder_set_err(err, errlen, "unsupported Vorbis format");
		stb_vorbis_close(v);
		free(setup);
		return NULL;
	}
	*setup_out = setup;
	return v;
}

static void vorbis_close(void *impl) {
	vorbis_t *d = impl;
	if (d->v)
		stb_vorbis_close(d->v);
	free(d->setup);
	if (d->in)
		fclose(d->in);
	chain_free(d->chain);
	free(d);
}

static void *vorbis_open(FILE *f, audio_format_t *fmt, bool live, char *err, size_t errlen) {
	vorbis_t *d = calloc(1, sizeof *d);
	if (!d) {
		decoder_set_err(err, errlen, "out of memory");
		return NULL;
	}
	if (live) {
		d->chain = calloc(1, sizeof *d->chain);
		if (d->chain) {
			d->chain->src = f;
			d->in = chain_file(d->chain);
		}
		if (!d->in) {
			decoder_set_err(err, errlen, "out of memory");
			vorbis_close(d);
			return NULL;
		}
	}
	if (!live)
		d->in = bare_file(f); /* (NULL: f as it is) */
	stb_vorbis_info info;
	d->v = live ? open_stb(d->in, NULL, true, &d->setup, &info, err, errlen)
	            : open_stb(f, d->in, false, &d->setup, &info, err, errlen);
	if (!d->v) {
		vorbis_close(d);
		return NULL;
	}
	d->channels = (uint8_t)info.channels;
	d->rate = info.sample_rate;
	if (live) {
		chain_opened(d->chain);
	} else {
		d->length = stb_vorbis_stream_length_in_samples(d->v);
		/* The length scan moved the stream; start again from the first packet. */
		if (!stb_vorbis_seek_start(d->v)) {
			decoder_set_err(err, errlen, "not a valid Ogg Vorbis file");
			vorbis_close(d);
			return NULL;
		}
	}
	fmt->rate = info.sample_rate;
	fmt->channels = d->channels;
	fmt->bits = 16; /* lossy: 16-bit output, as AAC and MP3 */
	fmt->total_frames = d->length;
	return d;
}

/* Live: this logical stream has ended and the next waits. It takes over if it
 * opens and has the same channels and rate; otherwise the track ends here
 * (the output format is fixed at open), with d->v NULL. */
static bool vorbis_next_stream(vorbis_t *d) {
	stb_vorbis_close(d->v);
	d->v = NULL;
	free(d->setup);
	d->setup = NULL;
	fclose(d->in);
	chain_begin_next(d->chain);
	d->in = chain_file(d->chain);
	stb_vorbis_info info;
	d->v = d->in ? open_stb(d->in, NULL, true, &d->setup, &info, NULL, 0) : NULL;
	if (!d->v)
		return false;
	if (info.channels != d->channels || info.sample_rate != d->rate) {
		stb_vorbis_close(d->v);
		d->v = NULL;
		return false;
	}
	chain_opened(d->chain);
	return true;
}

/* The end of the stream is its last page's granule position: stb_vorbis
 * trims the final block there, and the length caps what is delivered. A
 * damaged packet in the middle ends the track with one -1; a stream that
 * just stops (a truncated copy) is a clean end. Live, the next logical stream
 * carries on from there. */
static long vorbis_read(void *impl, int32_t *out, long frames) {
	vorbis_t *d = impl;
	if (d->fail_next) {
		d->fail_next = false;
		d->dead = true;
		return -1;
	}
	if (d->dead)
		return 0;
	long want = frames;
	if (d->length) {
		uint64_t left = d->length > d->pos ? d->length - d->pos : 0;
		if ((uint64_t)want > left)
			want = (long)left;
	}
	long done = 0;
	while (done < want) {
		short buf[CHUNK_FRAMES * 2];
		long n = want - done < CHUNK_FRAMES ? want - done : CHUNK_FRAMES;
		int got = stb_vorbis_get_samples_short_interleaved(d->v, d->channels, buf, (int)(n * d->channels));
		if (got <= 0 && d->chain && d->chain->ended) {
			if (vorbis_next_stream(d))
				continue;
			d->dead = true;
			d->pos += (uint64_t)done;
			return done;
		}
		if (got <= 0)
			break;
		for (long i = 0; i < (long)got * d->channels; i++)
			out[done * d->channels + i] = (int32_t)((uint32_t)(int32_t)buf[i] << 16);
		done += got;
	}
	d->pos += (uint64_t)done;
	if (done < want) {
		int e = stb_vorbis_get_error(d->v);
		if (e == VORBIS__no_error || e == VORBIS_need_more_data || e == VORBIS_unexpected_eof) {
			d->dead = true;
		} else if (done > 0) {
			d->fail_next = true;
		} else {
			d->dead = true;
			return -1;
		}
	}
	return done;
}

/* The most frames a seek reads to reach its frame from the start of the
 * block that holds it: a block returns (3 * 8192 - 64) / 4 at most. */
#define SEEK_DISCARD_MAX 8192

/* Not stb_vorbis_seek: it moves its read pointer into the decoded block by
 * what the page granules say, with only a compiled-out assert that the block
 * is that long. A damaged file whose granules disagree with its packets then
 * has the next read copy from before the block and write before our buffer.
 * Here the block that holds the frame is found (stb_vorbis_seek_frame),
 * decoded, and read up to the frame like any other samples, so whatever the
 * granules say every write stays within the buffer given. */
static bool vorbis_seek(void *impl, uint64_t frame) {
	vorbis_t *d = impl;
	if (d->length && frame > d->length)
		return false;
	if (frame >= UINT32_MAX || !stb_vorbis_seek_frame(d->v, (unsigned int)frame))
		return false;
	/* -1 (no position known) reads as UINT_MAX, past any frame */
	unsigned int at = (unsigned int)stb_vorbis_get_sample_offset(d->v);
	if (at > frame || frame - at > SEEK_DISCARD_MAX)
		return false;
	/* Decoded now, so that what the last read left of the block before the
	 * seek is not delivered first. A block of no samples (stb's first-frame
	 * discard) or the end is left to the reads below. */
	stb_vorbis_get_frame_float(d->v, NULL, NULL);
	for (unsigned int skip = (unsigned int)(frame - at); skip > 0;) {
		short buf[CHUNK_FRAMES * 2];
		unsigned int n = skip < CHUNK_FRAMES ? skip : CHUNK_FRAMES;
		int got = stb_vorbis_get_samples_short_interleaved(d->v, d->channels, buf, (int)n * d->channels);
		if (got <= 0)
			return false;
		skip -= (unsigned int)got;
	}
	d->pos = frame;
	d->dead = false;
	d->fail_next = false;
	return true;
}

const struct decoder_ops dec_vorbis_ops = {vorbis_open, vorbis_read, vorbis_seek, vorbis_close, NULL};
