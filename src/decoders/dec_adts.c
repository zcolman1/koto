#include "src/decoders/decoder_priv.h"

#include <fdk-aac/aacdecoder_lib.h>

#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* Raw AAC in ADTS frames, through fdk-aac's own ADTS transport, which gives
 * one frame of 16-bit PCM at a time.
 *
 * Live (a station's stream), fdk finds the frames in the bytes as they come:
 * there is no length and no seeking.
 *
 * A file (.aac) has both, and ADTS has no index, so the open walks the frames'
 * headers from the first to the last (adts_walk), counts them and keeps a
 * sparse index. fdk is then handed one frame of the walk at a time, and each
 * raw data block the headers announce gives exactly one frame of output, good
 * or concealed: so the length is what is decoded, and a seek knows which block
 * holds its target. The walk reads the whole file (about 22 MB/s on the R1's
 * card, docs/device-notes.md), so the last file's index is kept for the next
 * open of it.
 *
 * HE-AAC is implicit in ADTS (the headers say AAC-LC at the core rate), so it
 * shows only once the first frame is decoded: that happens at the open, and
 * fixes the output format. Nothing is trimmed: ADTS carries no gapless
 * information, and a station's start is not a track's. */

/* An ADTS header without its CRC, and the longest frame (a 13-bit length). */
#define HEADER_BYTES 7
#define FRAME_MAX 8191

#define READ_BYTES 4096
/* Output buffer, in samples: fdk's largest frame (4096, USAC) for 8 channels,
 * so a stream we go on to reject still fits. */
#define PCM_SAMPLES (4096 * 8)
/* Bad frames in a row at which the stream counts as broken. Fewer are
 * concealed, as in dec_aac.c; before the first good one (a stream joined part
 * way, or not AAC at all) they are only passed over. */
#define MAX_BAD_FRAMES 8

/* As dec_aac.c: fmt.bits is 16 and samples are shifted << 16. */
_Static_assert(sizeof(INT_PCM) == 2, "fdk-aac with 16-bit PCM output expected");

bool adts_frame_parse(const uint8_t *h, adts_frame_t *fr) {
	static const uint32_t rates[13] = {96000, 88200, 64000, 48000, 44100, 32000, 24000,
									   22050, 16000, 12000, 11025, 8000,  7350};
	unsigned sr = (h[2] >> 2) & 15;
	uint32_t bytes = (uint32_t)(h[3] & 3) << 11 | (uint32_t)h[4] << 3 | h[5] >> 5;
	if (h[0] != 0xff || (h[1] & 0xf6) != 0xf0 || sr >= sizeof rates / sizeof *rates ||
		bytes <= (h[1] & 1 ? HEADER_BYTES : HEADER_BYTES + 2))
		return false;
	fr->mpeg2 = h[1] & 8;
	fr->profile = h[2] >> 6;
	fr->channel_config = (uint8_t)((h[2] & 1) << 2 | h[3] >> 6);
	fr->rate = rates[sr];
	fr->bytes = bytes;
	fr->blocks = (h[6] & 3) + 1u;
	return true;
}

bool adts_same_stream(const adts_frame_t *a, const adts_frame_t *b) {
	return a->mpeg2 == b->mpeg2 && a->profile == b->profile && a->rate == b->rate &&
		   a->channel_config == b->channel_config;
}

/* --- the walk over a file's frames ----------------------------------------- */

#define WINDOW_BYTES (64 * 1024)
/* How far past the tags the first frame may start: a recording cut from a
 * stream starts part way through a frame. */
#define FIRST_MAX (64 * 1024)
#define NO_FRAME UINT64_MAX

typedef struct {
	FILE *f;
	uint64_t size;
	uint64_t next; /* the next frame's offset (a header like `first` is there), or NO_FRAME */
	adts_frame_t first;
	uint64_t base; /* buf holds the len bytes of the file from here; f stands just past them */
	size_t len;
	uint8_t buf[WINDOW_BYTES];
} walk_t;

typedef struct {
	uint64_t at;
	uint32_t bytes, blocks;
} frame_t;

/* The bytes at pos, at most FRAME_MAX of them: *n is set to how many are there
 * (fewer at the end of the file, or on a read error, flagged on f). They hold
 * until the next call. The last FRAME_MAX bytes before pos stay in the window,
 * so that looking a frame ahead (maybe past the window's end) and coming back
 * reads nothing twice. */
static const uint8_t *peek(walk_t *w, uint64_t pos, size_t *n) {
	if (pos < w->base || pos > w->base + w->len + FRAME_MAX) {
		w->base = pos;
		w->len = 0;
		if (fseeko(w->f, (off_t)pos, SEEK_SET) != 0) {
			*n = 0;
			return w->buf;
		}
	}
	if (pos + *n > w->base + w->len && w->base + w->len < w->size) {
		if (pos - w->base > FRAME_MAX) {
			size_t drop = (size_t)(pos - w->base) - FRAME_MAX;
			w->len -= drop;
			w->base += drop;
			memmove(w->buf, w->buf + drop, w->len);
		}
		w->len += fread(w->buf + w->len, 1, sizeof w->buf - w->len, w->f);
	}
	size_t held = pos < w->base + w->len ? (size_t)(w->base + w->len - pos) : 0;
	if (*n > held)
		*n = held;
	return held ? w->buf + (pos - w->base) : w->buf;
}

static bool header_at(walk_t *w, uint64_t pos, adts_frame_t *fr) {
	size_t n = HEADER_BYTES;
	const uint8_t *h = peek(w, pos, &n);
	return n == HEADER_BYTES && adts_frame_parse(h, fr);
}

/* A frame of fr's stream, or the end of the file, is at pos. */
static bool follows(walk_t *w, uint64_t pos, const adts_frame_t *fr) {
	adts_frame_t next;
	return pos == w->size || (header_at(w, pos, &next) && adts_same_stream(&next, fr));
}

/* The first frame that starts in [from, to): a header (like `first`, once that
 * is known) that another of its stream or the end of the file follows, as 12
 * bits of sync alone turn up in any data. NO_FRAME when there is none. */
static uint64_t find_frame(walk_t *w, uint64_t from, uint64_t to, adts_frame_t *fr) {
	while (from < to) {
		size_t n = 4096;
		const uint8_t *b = peek(w, from, &n);
		if (n < HEADER_BYTES)
			break;
		size_t i = 0, last = n - HEADER_BYTES;
		while (i <= last && !(b[i] == 0xff && adts_frame_parse(b + i, fr) &&
							  (!w->first.bytes || adts_same_stream(fr, &w->first))))
			i++;
		from += i;
		if (i <= last) {
			if (from < to && follows(w, from + fr->bytes, fr))
				return from;
			from++;
		}
	}
	return NO_FRAME;
}

/* The next frame into *fr. False when there are no more: a frame cut short at
 * the end of the file is not one.
 *
 * Frames follow each other. Where one does not, something else is there (junk
 * between frames, or the tags at the end, which need no more care than this)
 * and the next frame is searched for, from inside this one: found there, this
 * one has lost bytes, or never was a frame, and is left out. */
static bool next_frame(walk_t *w, frame_t *fr) {
	while (w->next != NO_FRAME) {
		adts_frame_t h, found;
		uint64_t at = w->next;
		w->next = NO_FRAME;
		if (!header_at(w, at, &h))
			return false;
		uint64_t end = at + h.bytes;
		if (end < w->size && follows(w, end, &h))
			w->next = end;
		else if (end != w->size)
			w->next = find_frame(w, at + HEADER_BYTES, w->size, &found);
		if (end <= w->size && w->next >= end) {
			*fr = (frame_t){at, h.bytes, h.blocks};
			return true;
		}
	}
	return false;
}

/* --- the index ------------------------------------------------------------- */

/* Points the index holds, 16 bytes each: one at every frame of a track of up
 * to 95 s, and evenly further apart in a longer one (1.5 s in an hour's at
 * 44.1 kHz), so that a seek walks few headers. */
#define INDEX_POINTS 4096

typedef struct {
	uint64_t at;    /* a frame's offset */
	uint64_t block; /* the raw data blocks before it */
} point_t;

typedef struct {
	point_t *v;
	size_t n;
	uint64_t blocks; /* in the whole file */
} index_t;

/* Walks w, from its first frame, to the end. False when out of memory or on a
 * read error (flagged on w->f). */
static bool index_build(index_t *x, walk_t *w) {
	*x = (index_t){.v = malloc(INDEX_POINTS * sizeof *x->v)};
	if (!x->v)
		return false;
	uint64_t frames = 0, step = 1;
	frame_t fr;
	while (next_frame(w, &fr)) {
		if (frames % step == 0 && x->n == INDEX_POINTS) { /* full: every other point goes */
			x->n /= 2;
			for (size_t k = 0; k < x->n; k++)
				x->v[k] = x->v[2 * k];
			step *= 2;
		}
		if (frames % step == 0)
			x->v[x->n++] = (point_t){fr.at, x->blocks};
		frames++;
		x->blocks += fr.blocks;
	}
	if (ferror(w->f)) {
		free(x->v);
		x->v = NULL;
		return false;
	}
	point_t *less = realloc(x->v, (x->n ? x->n : 1) * sizeof *x->v);
	if (less)
		x->v = less;
	return true;
}

/* The index of the last file opened, for its next open (a pause that let the
 * decoder go, Previous, Now Playing's tags). The file is known by its inode,
 * size and time. */
static struct {
	pthread_mutex_t mu;
	dev_t dev;
	ino_t ino;
	off_t size;
	struct timespec mtim;
	index_t x; /* v NULL: none */
} kept = {.mu = PTHREAD_MUTEX_INITIALIZER};

static bool index_copy(index_t *to, const index_t *from) {
	point_t *v = malloc(from->n * sizeof *v);
	if (!v)
		return false;
	memcpy(v, from->v, from->n * sizeof *v);
	*to = (index_t){v, from->n, from->blocks};
	return true;
}

static bool index_kept(index_t *x, const struct stat *st) {
	pthread_mutex_lock(&kept.mu);
	bool ok = kept.x.v && kept.dev == st->st_dev && kept.ino == st->st_ino && kept.size == st->st_size &&
			  kept.mtim.tv_sec == st->st_mtim.tv_sec && kept.mtim.tv_nsec == st->st_mtim.tv_nsec &&
			  index_copy(x, &kept.x);
	pthread_mutex_unlock(&kept.mu);
	return ok;
}

static void index_keep(const index_t *x, const struct stat *st) {
	index_t copy;
	if (!index_copy(&copy, x))
		return;
	pthread_mutex_lock(&kept.mu);
	free(kept.x.v);
	kept.x = copy;
	kept.dev = st->st_dev;
	kept.ino = st->st_ino;
	kept.size = st->st_size;
	kept.mtim = st->st_mtim;
	pthread_mutex_unlock(&kept.mu);
}

/* --- decoding -------------------------------------------------------------- */

typedef struct {
	FILE *f;
	HANDLE_AACDECODER h;
	UCHAR in[READ_BYTES];                /* live: the stream's bytes */
	UINT in_len, in_left;                /* bytes in `in`, and those of them fdk has not taken */
	INT_PCM *pcm;                        /* the last decoded frame */
	uint32_t rate, channels, frame_size; /* fdk's output, fixed by the first frame */
	uint32_t buf_pos, buf_len;           /* frames of pcm consumed, and held */
	uint32_t bad_run;                    /* bad frames in a row */
	bool done;                           /* the stream ended, or broke */
	bool err_pending;                    /* a decode error follows the frames returned */
	/* A file's: */
	walk_t *w;                           /* NULL: live */
	index_t x;
	uint32_t blocks_left;                /* blocks of the frame fdk holds that are not decoded yet */
	bool intact;                         /* fdk took that frame, and every block of it so far was good */
	uint32_t preroll;                    /* blocks decoded before a seek target's */
	bool bad_passed;                     /* blocks were passed over before the first good one */
	uint32_t skip;                       /* decoded frames to drop before the next output */
} adts_t;

/* Whether fdk's last frame has a usable shape: the one the first fixed, or
 * (before that) any that fits pcm. */
static bool frame_shape_ok(const adts_t *a) {
	const CStreamInfo *si = aacDecoder_GetStreamInfo(a->h);
	if (!si || si->frameSize <= 0 || si->numChannels <= 0 || si->sampleRate <= 0 ||
	    (int64_t)si->frameSize * si->numChannels > PCM_SAMPLES)
		return false;
	return !a->rate || ((uint32_t)si->sampleRate == a->rate && (uint32_t)si->numChannels == a->channels &&
	                    (uint32_t)si->frameSize == a->frame_size);
}

/* Gives fdk more of the stream, reading some if nothing is waiting. False at
 * its end (a read error stays flagged on f, for decoder.c). */
static bool feed(adts_t *a) {
	if (a->in_left == 0) {
		size_t n = fread(a->in, 1, sizeof a->in, a->f);
		if (n == 0)
			return false;
		a->in_len = a->in_left = (UINT)n;
	}
	UCHAR *in = a->in + (a->in_len - a->in_left);
	UINT size = a->in_left;
	return aacDecoder_Fill(a->h, &in, &size, &a->in_left) == AAC_DEC_OK;
}

/* Takes what fdk gave (r) as the next frame of output. 1: pcm holds it; 0: a
 * bad frame before the first good one, passed over; -1: the stream is broken
 * (MAX_BAD_FRAMES bad frames in a row).
 *
 * A bad frame is one fdk rejects, or one that changes the stream's shape. Its
 * frame is fdk's concealment (given along with a decode error, or made on
 * request, AACDEC_CONCEAL), else silence, so the time keeps going. */
static int take_frame(adts_t *a, AAC_DECODER_ERROR r) {
	if (r != AAC_DEC_OK || !frame_shape_ok(a)) {
		if (++a->bad_run >= MAX_BAD_FRAMES)
			return -1;
		if (!a->rate)
			return 0;
		if (!IS_OUTPUT_VALID(r))
			r = aacDecoder_DecodeFrame(a->h, a->pcm, PCM_SAMPLES, AACDEC_CONCEAL);
		if (!IS_OUTPUT_VALID(r) || !frame_shape_ok(a))
			memset(a->pcm, 0, (size_t)a->frame_size * a->channels * sizeof *a->pcm);
	} else {
		a->bad_run = 0;
	}
	if (!a->rate) {
		const CStreamInfo *si = aacDecoder_GetStreamInfo(a->h);
		a->rate = (uint32_t)si->sampleRate;
		a->channels = (uint32_t)si->numChannels;
		a->frame_size = (uint32_t)si->frameSize;
	}
	a->buf_pos = 0;
	a->buf_len = a->frame_size;
	return 1;
}

/* Decodes a live stream's next frame into pcm. 1: decoded, or concealed; 0:
 * the stream ended, a partial frame at its end left out; -1: it is broken
 * (take_frame). */
static int decode_frame(adts_t *a) {
	for (;;) {
		AAC_DECODER_ERROR r = aacDecoder_DecodeFrame(a->h, a->pcm, PCM_SAMPLES, 0);
		if (r == AAC_DEC_NOT_ENOUGH_BITS) {
			if (!feed(a))
				return 0;
			continue;
		}
		int got = take_frame(a, r);
		if (got)
			return got;
	}
}

static bool fill(adts_t *a, const uint8_t *p, size_t n) {
	UCHAR *in = (UCHAR *)p;
	UINT size = (UINT)n, left = (UINT)n;
	return aacDecoder_Fill(a->h, &in, &size, &left) == AAC_DEC_OK && left == 0;
}

/* Hands fdk one whole frame of the file, in an empty buffer. Before each raw
 * data block of several fdk waits for as many bytes as the whole frame has, as
 * a stream would bring them: zeros after the frame stand in for the next. */
static void load_frame(adts_t *a, const frame_t *fr) {
	static const uint8_t zeros[FRAME_MAX];
	size_t n = fr->bytes;
	const uint8_t *p = peek(a->w, fr->at, &n);
	a->blocks_left = fr->blocks;
	a->intact = n == fr->bytes && aacDecoder_SetParam(a->h, AAC_TPDEC_CLEAR_BUFFER, 1) == AAC_DEC_OK &&
				fill(a, p, n) && (fr->blocks == 1 || fill(a, zeros, n));
}

/* decode_frame for a file: its next raw data block. One that fdk does not give
 * (the frame is damaged, here or in a block before) is a bad frame like any
 * other, so the blocks and the output keep step. */
static int decode_block(adts_t *a) {
	for (;;) {
		if (!a->h) /* a failed seek could not re-create it */
			return -1;
		if (!a->blocks_left) {
			frame_t fr;
			if (!next_frame(a->w, &fr))
				return 0;
			load_frame(a, &fr);
			if (ferror(a->f)) /* (decoder.c makes the short read a -1) */
				return 0;
		}
		a->blocks_left--;
		AAC_DECODER_ERROR r = AAC_DEC_UNKNOWN;
		if (a->intact)
			r = aacDecoder_DecodeFrame(a->h, a->pcm, PCM_SAMPLES, 0);
		if (r != AAC_DEC_OK) {
			a->intact = false;
			aacDecoder_SetParam(a->h, AAC_TPDEC_CLEAR_BUFFER, 1);
		}
		int got = take_frame(a, r);
		if (got)
			return got;
		a->bad_passed = true;
	}
}

/* A new fdk decoder, nothing decoded yet. The settings' reasons are
 * dec_aac.c's: no delay from a limiter, none from the concealment. */
static bool configure(adts_t *a) {
	if (a->h)
		aacDecoder_Close(a->h);
	a->h = aacDecoder_Open(TT_MP4_ADTS, 1);
	return a->h && aacDecoder_SetParam(a->h, AAC_PCM_LIMITER_ENABLE, 0) == AAC_DEC_OK &&
		   aacDecoder_SetParam(a->h, AAC_CONCEAL_METHOD, 1) == AAC_DEC_OK;
}

static void adts_close(void *impl) {
	adts_t *a = impl;
	if (a->h)
		aacDecoder_Close(a->h);
	free(a->x.v);
	free(a->w);
	free(a->pcm);
	free(a);
}

/* A file's walk, at its first frame, and its index. False with a message. */
static bool open_file(adts_t *a, char *err, size_t errlen) {
	walk_t *w = a->w = calloc(1, sizeof *w);
	if (!w) {
		decoder_set_err(err, errlen, "out of memory");
		return false;
	}
	w->f = a->f;
	uint64_t start = tags_id3v2_end(a->f);
	off_t size = fseeko(a->f, 0, SEEK_END) == 0 ? ftello(a->f) : -1;
	if (size >= 0) {
		w->size = (uint64_t)size;
		w->base = w->size; /* (where f is) */
		adts_frame_t first;
		uint64_t at = find_frame(w, start, start + FIRST_MAX, &first);
		if (at == NO_FRAME && !ferror(a->f)) {
			decoder_set_err(err, errlen, "not a valid AAC stream");
			return false;
		}
		w->first = first;
		w->next = at;
		struct stat st;
		int fd = fileno(a->f);
		bool stat_ok = fd >= 0 && fstat(fd, &st) == 0;
		bool ok = !ferror(a->f) && ((stat_ok && index_kept(&a->x, &st)) || index_build(&a->x, w));
		if (ok) {
			if (stat_ok)
				index_keep(&a->x, &st);
			w->next = at;
			return true;
		}
		if (!ferror(a->f)) {
			decoder_set_err(err, errlen, "out of memory");
			return false;
		}
	}
	decoder_set_err(err, errlen, strerror(EIO));
	return false;
}

/* Land on output frame `frame`: decode from `preroll` blocks before the one
 * that holds it (from the start of the ADTS frame that holds that one) and
 * drop what comes before the target. fdk is started anew at the first block,
 * and else has only its input cleared (load_frame), as in aac_seek (dec_aac.c).
 * (decoder_seek refuses a live track first.) */
static bool adts_seek(void *impl, uint64_t frame) {
	adts_t *a = impl;
	if (!a->w || frame > a->x.blocks * a->frame_size)
		return false;
	a->err_pending = false;
	a->bad_run = 0;
	a->buf_pos = a->buf_len = 0;
	a->blocks_left = 0;
	a->skip = 0;
	a->done = true;
	uint64_t block = frame / a->frame_size;
	if (block == a->x.blocks)
		return true;
	uint64_t want = block > a->preroll ? block - a->preroll : 0;
	size_t lo = 0, hi = a->x.n; /* the last point at or before want is in [lo, hi) */
	while (hi - lo > 1) {
		size_t mid = lo + (hi - lo) / 2;
		if (a->x.v[mid].block <= want)
			lo = mid;
		else
			hi = mid;
	}
	a->w->next = a->x.v[lo].at;
	uint64_t at = a->x.v[lo].block;
	frame_t fr;
	for (;;) {
		if (!next_frame(a->w, &fr))
			return false;
		if (at + fr.blocks > want)
			break;
		at += fr.blocks;
	}
	if ((at == 0 || !a->h) && !configure(a))
		return false;
	load_frame(a, &fr);
	if (ferror(a->f))
		return false;
	a->skip = (uint32_t)(frame - at * a->frame_size);
	a->done = false;
	return true;
}

static void *adts_open(FILE *f, audio_format_t *fmt, bool live, char *err, size_t errlen) {
	adts_t *a = calloc(1, sizeof *a);
	if (!a) {
		decoder_set_err(err, errlen, "out of memory");
		return NULL;
	}
	a->f = f;
	a->pcm = malloc(PCM_SAMPLES * sizeof *a->pcm);
	if (!a->pcm) {
		decoder_set_err(err, errlen, "out of memory");
		goto fail;
	}
	if (!live && !open_file(a, err, errlen))
		goto fail;
	if (!configure(a)) {
		decoder_set_err(err, errlen, "unsupported AAC configuration");
		goto fail;
	}
	/* The first frame fixes the output format. It stays buffered for the
	 * first read. */
	if ((live ? decode_frame(a) : decode_block(a)) != 1) {
		decoder_set_err(err, errlen, "not a valid AAC stream");
		goto fail;
	}
	if (a->channels > 2) {
		char msg[64];
		snprintf(msg, sizeof msg, "%u-channel AAC is not supported (stereo at most)", (unsigned)a->channels);
		decoder_set_err(err, errlen, msg);
		goto fail;
	}
	fmt->rate = a->rate;
	fmt->channels = (uint8_t)a->channels;
	fmt->bits = 16;
	fmt->total_frames = 0;
	if (!live) {
		/* dec_aac.c's pre-roll, for the same reasons. */
		uint32_t delay = aacDecoder_GetStreamInfo(a->h)->outputDelay;
		a->preroll = 1 + (delay + a->frame_size - 1) / a->frame_size + (delay ? 1 : 0);
		fmt->total_frames = a->x.blocks * a->frame_size;
		/* Bad frames passed over before the first good one count in the
		 * index: now that the format is known, start over and give their
		 * time as silence. */
		if (a->bad_passed && !adts_seek(a, 0)) {
			decoder_set_err(err, errlen, "cannot seek AAC file");
			goto fail;
		}
	}
	return a;

fail:
	adts_close(a);
	return NULL;
}

static long adts_read(void *impl, int32_t *out, long frames) {
	adts_t *a = impl;
	if (a->err_pending) {
		a->err_pending = false;
		return -1;
	}
	long got = 0;
	while (got < frames) {
		if (a->buf_pos == a->buf_len) {
			if (a->done)
				break;
			int r = a->w ? decode_block(a) : decode_frame(a);
			if (r <= 0) {
				a->done = true;
				if (r < 0) {
					if (got)
						a->err_pending = true;
					return got ? got : -1;
				}
				break;
			}
		}
		uint32_t n = a->buf_len - a->buf_pos;
		if (a->skip) {
			uint32_t drop = a->skip < n ? a->skip : n;
			a->buf_pos += drop;
			a->skip -= drop;
			continue;
		}
		if ((long)n > frames - got)
			n = (uint32_t)(frames - got);
		const INT_PCM *src = a->pcm + (size_t)a->buf_pos * a->channels;
		int32_t *dst = out + (size_t)got * a->channels;
		for (size_t k = 0; k < (size_t)n * a->channels; k++)
			dst[k] = (int32_t)src[k] * 65536;
		a->buf_pos += n;
		got += (long)n;
	}
	return got;
}

const struct decoder_ops dec_adts_ops = {adts_open, adts_read, adts_seek, adts_close, NULL};
