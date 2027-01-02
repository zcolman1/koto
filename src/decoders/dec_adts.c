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
 * A file (.aac) has both, and ADTS has no index, so the file's frames are
 * walked from header to header, which gives a sparse index of where they are
 * and when they play. fdk is then handed one frame of the walk at a time, and
 * each raw data block the headers announce gives its time in output, good or
 * concealed: so the length is what is decoded, and a seek knows which block
 * holds its target.
 *
 * The walk reads the file (about 22 MB/s on the R1's card,
 * docs/device-notes.md), and the open runs on the engine's playback thread,
 * maybe with a song playing and 500 ms of it in the output's buffer. So only a
 * file of up to EXACT_BYTES is walked to its end by the open. A longer one's
 * length is estimated from samples of it (audio_format_t.total_estimated), and
 * its index grows as it plays, or as a seek goes further than it: the places
 * are exact all the same. The last files' indexes are kept for their next
 * open.
 *
 * One file may hold several formats (recordings joined, a station that changed
 * its stream): the one that lasts longest is the output's, and the others
 * are converted to it (mono and stereo), or are silence of their length when
 * they cannot be (another rate).
 *
 * HE-AAC is implicit in ADTS (the headers say AAC-LC at the core rate), so it
 * shows only once a frame is decoded: that happens at the open, and fixes the
 * output format. Nothing is trimmed: ADTS carries no gapless information, and
 * a station's start is not a track's. */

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

/* Time in a file is counted in ticks, whatever the formats in it. A raw data
 * block is 1024 samples at its header's rate, and lasts TICKS / rate of them:
 * TICKS is the rates' least common multiple, so that is a whole number. */
#define TICKS 28224000u

typedef struct {
	FILE *f;
	uint64_t size;
	uint64_t next; /* the next frame's offset (a header is there), or NO_FRAME */
	uint64_t t;    /* that frame's time, in ticks */
	uint64_t base; /* buf holds the len bytes of the file from here; f stands just past them */
	size_t len;
	uint8_t buf[WINDOW_BYTES];
} walk_t;

typedef struct {
	uint64_t at, t;
	adts_frame_t h;
} frame_t;

static uint32_t block_ticks(const adts_frame_t *h) {
	return TICKS / h->rate;
}

static uint64_t frame_end(const frame_t *fr) {
	return fr->t + (uint64_t)fr->h.blocks * block_ticks(&fr->h);
}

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

/* The first frame that starts in [from, to): a header that another of its
 * stream or the end of the file follows, as 12 bits of sync alone turn up in
 * any data. NO_FRAME when there is none. */
static uint64_t find_frame(walk_t *w, uint64_t from, uint64_t to, adts_frame_t *fr) {
	while (from < to) {
		size_t n = 4096;
		const uint8_t *b = peek(w, from, &n);
		if (n < HEADER_BYTES)
			break;
		size_t i = 0, last = n - HEADER_BYTES;
		while (i <= last && !(b[i] == 0xff && adts_frame_parse(b + i, fr)))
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

/* The next frame into *fr, its time w->t, which moves on past it. False when
 * there are no more: a frame cut short at the end of the file is not one.
 *
 * Frames follow each other. Where one does not, something else is there (junk
 * between frames, frames of another format, or the tags at the end, which need
 * no more care than this) and the next frame is searched for, from inside this
 * one: found there, this one has lost bytes, or never was a frame, and is left
 * out. */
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
			*fr = (frame_t){at, w->t, h};
			w->t = frame_end(fr);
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
/* The longest file (without its tags) the open walks to the end: 0.25 s on the
 * R1 with nothing cached (8 MB took 0.47 s, all but the output's 500 ms). */
#define EXACT_BYTES (4u << 20)
/* A longer one's samples, each a window of it, evenly apart: 0.16 s, and still
 * in time while a scan reads the card, where 64 of them broke off the song
 * before. More would be little closer: 16 are within 0.1 % at a steady bit
 * rate, and a few % where it varies wildly, as 64 are. */
#define SAMPLES 16
/* Formats told apart in one file when looking for its main one. */
#define KINDS 4

typedef struct {
	uint64_t at, t; /* a frame's offset and time */
} point_t;

typedef struct {
	point_t *v;            /* INDEX_POINTS of them, n in use */
	size_t n;
	uint64_t frames, step; /* frames walked, and from one point to the next */
	uint64_t next, t;      /* how far the walk has got: the next frame, and its time (the file's length, once complete) */
	bool complete;
	uint64_t estimate;     /* the file's length in ticks, as the open gives it until the index is complete */
	adts_frame_t main;     /* the format that lasts longest, and its first frame found */
	uint64_t main_at;
	uint32_t slowest;      /* the longest block of any format found, in ticks */
	bool mixed;            /* more than one format was found */
} index_t;

/* next_frame, extending the index where the walk is at its end. */
static bool walk(walk_t *w, index_t *x, frame_t *fr) {
	bool edge = !x->complete && w->next == x->next;
	bool ok = next_frame(w, fr);
	if (!edge || ferror(w->f)) /* (a failed read looks like the end) */
		return ok;
	if (ok) {
		if (x->frames % x->step == 0 && x->n == INDEX_POINTS) { /* full: every other point goes */
			x->n /= 2;
			for (size_t k = 0; k < x->n; k++)
				x->v[k] = x->v[2 * k];
			x->step *= 2;
		}
		if (x->frames % x->step == 0)
			x->v[x->n++] = (point_t){fr->at, fr->t};
		x->frames++;
		x->next = w->next;
		x->t = w->t;
	}
	x->complete = !ok || w->next == NO_FRAME;
	return ok;
}

typedef struct {
	adts_frame_t h;
	uint64_t at, t; /* its first frame, and how long it lasts */
} kind_t;

static void tally(kind_t *kinds, size_t *n, const frame_t *fr) {
	size_t k = 0;
	while (k < *n && !adts_same_stream(&kinds[k].h, &fr->h))
		k++;
	if (k == KINDS)
		return;
	if (k == *n)
		kinds[(*n)++] = (kind_t){fr->h, fr->at, 0};
	kinds[k].t += frame_end(fr) - fr->t;
}

/* The index of w's file, whose first frame is at first: whole for a file of up
 * to EXACT_BYTES, else not begun, with the estimate. False when out of memory
 * or on a read error (flagged on w->f). */
static bool index_build(index_t *x, walk_t *w, uint64_t first) {
	*x = (index_t){.v = malloc(INDEX_POINTS * sizeof *x->v), .step = 1, .next = first};
	if (!x->v)
		return false;
	kind_t kinds[KINDS];
	size_t n = 0;
	frame_t fr;
	w->next = first;
	w->t = 0;
	if (w->size - first <= EXACT_BYTES) {
		while (walk(w, x, &fr))
			tally(kinds, &n, &fr);
		x->estimate = x->t;
	} else {
		double rate = 0; /* ticks for a byte, summed over the samples */
		for (int k = 0; k < SAMPLES && !ferror(w->f); k++) {
			/* (after the first, where f's own buffer starts one of its reads,
			 * so that a sample takes one: decoder.c) */
			uint64_t from = first + (w->size - first) / SAMPLES * (uint64_t)k;
			if (k)
				from -= from % WINDOW_BYTES;
			adts_frame_t h;
			w->next = find_frame(w, from, from + WINDOW_BYTES / 2, &h);
			if (w->next == NO_FRAME) /* none for a while: junk, which takes no time */
				continue;
			uint64_t start = w->next, end = start;
			w->t = 0;
			/* (to the window's end, less the frame after the last) */
			while (w->next != NO_FRAME && w->next + 2 * FRAME_MAX < w->base + w->len && next_frame(w, &fr)) {
				tally(kinds, &n, &fr);
				end = w->next == NO_FRAME ? fr.at + fr.h.bytes : w->next;
			}
			if (end > start)
				rate += (double)w->t / (double)(end - start);
		}
		x->estimate = (uint64_t)((double)(w->size - first) * rate / SAMPLES);
	}
	if (ferror(w->f) || !n) {
		free(x->v);
		x->v = NULL;
		return false;
	}
	size_t most = 0;
	for (size_t k = 0; k < n; k++) {
		if (kinds[k].t > kinds[most].t)
			most = k;
		if (block_ticks(&kinds[k].h) > x->slowest)
			x->slowest = block_ticks(&kinds[k].h);
	}
	x->mixed = n > 1;
	x->main = kinds[most].h;
	x->main_at = kinds[most].at;
	return true;
}

/* The indexes of the last two files opened (the one that plays and the one
 * opened to follow it), for their next open: a pause that let the decoder go,
 * Previous, Now Playing's details. A file is known by its inode, size and
 * time. */
typedef struct {
	dev_t dev;
	ino_t ino;
	off_t size;
	struct timespec mtim;
	index_t x; /* v NULL: none */
} kept_t;

static pthread_mutex_t kept_mu = PTHREAD_MUTEX_INITIALIZER;
static kept_t kept[2]; /* the last used first */

static bool index_copy(index_t *to, const index_t *from) {
	point_t *v = malloc(INDEX_POINTS * sizeof *v);
	if (!v)
		return false;
	memcpy(v, from->v, from->n * sizeof *v);
	*to = *from;
	to->v = v;
	return true;
}

/* kept[0] is st's file, moved there if it was kept. (kept_mu held) */
static bool kept_first(const struct stat *st) {
	for (size_t k = 0; k < sizeof kept / sizeof *kept; k++) {
		kept_t e = kept[k];
		if (e.x.v && e.dev == st->st_dev && e.ino == st->st_ino && e.size == st->st_size &&
			e.mtim.tv_sec == st->st_mtim.tv_sec && e.mtim.tv_nsec == st->st_mtim.tv_nsec) {
			memmove(kept + 1, kept, k * sizeof *kept);
			kept[0] = e;
			return true;
		}
	}
	return false;
}

static bool index_kept(index_t *x, const struct stat *st) {
	pthread_mutex_lock(&kept_mu);
	bool ok = kept_first(st) && index_copy(x, &kept[0].x);
	pthread_mutex_unlock(&kept_mu);
	return ok;
}

/* Keeps a copy of x, unless the file's kept one has got further. */
static void index_keep(const index_t *x, const struct stat *st) {
	index_t copy;
	if (!index_copy(&copy, x))
		return;
	pthread_mutex_lock(&kept_mu);
	if (!kept_first(st)) {
		free(kept[1].x.v);
		kept[1] = kept[0];
		kept[0] = (kept_t){st->st_dev, st->st_ino, st->st_size, st->st_mtim, copy};
	} else if (x->t > kept[0].x.t || x->complete) {
		free(kept[0].x.v);
		kept[0].x = copy;
	} else {
		free(copy.v);
	}
	pthread_mutex_unlock(&kept_mu);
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
	bool estimated;                      /* the open gave x's estimate as the length */
	struct stat st;                      /* the file, when stat_ok */
	bool stat_ok;
	uint64_t kept_t;                     /* how far the index had got when last kept */
	adts_frame_t loaded;                 /* the frame fdk holds, or held last (bytes 0: none yet) */
	uint64_t block_t;                    /* the time of its next block */
	uint32_t blocks_left;                /* its blocks that are not decoded yet */
	bool intact;                         /* fdk took it, and every block of it so far was good */
	uint64_t preroll;                    /* ticks decoded before a seek's target */
	uint64_t skip;                       /* decoded frames to drop before the next output */
	bool quiet;                          /* the block held is silence, whatever is in pcm */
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

/* A new fdk decoder, nothing decoded yet. The settings' reasons are
 * dec_aac.c's: no delay from a limiter, none from the concealment. */
static bool configure(adts_t *a) {
	if (a->h)
		aacDecoder_Close(a->h);
	a->h = aacDecoder_Open(TT_MP4_ADTS, 1);
	return a->h && aacDecoder_SetParam(a->h, AAC_PCM_LIMITER_ENABLE, 0) == AAC_DEC_OK &&
		   aacDecoder_SetParam(a->h, AAC_CONCEAL_METHOD, 1) == AAC_DEC_OK;
}

/* Hands fdk one whole frame of the file, in an empty buffer; a frame of another
 * format than the last starts it anew. Before each raw data block of several
 * fdk waits for as many bytes as the whole frame has, as a stream would bring
 * them: zeros after the frame stand in for the next. */
static void load_frame(adts_t *a, const frame_t *fr) {
	static const uint8_t zeros[FRAME_MAX];
	size_t n = fr->h.bytes;
	bool ready = a->h && a->loaded.bytes && adts_same_stream(&a->loaded, &fr->h);
	if (!ready)
		ready = configure(a);
	const uint8_t *p = peek(a->w, fr->at, &n);
	a->loaded = fr->h;
	a->block_t = fr->t;
	a->blocks_left = fr->h.blocks;
	a->intact = ready && n == fr->h.bytes && aacDecoder_SetParam(a->h, AAC_TPDEC_CLEAR_BUFFER, 1) == AAC_DEC_OK &&
				fill(a, p, n) && (fr->h.blocks == 1 || fill(a, zeros, n));
}

/* Decodes the loaded frame's next raw data block into pcm. One that fdk does
 * not give (the frame is damaged, here or in a block before) is an error, so
 * that the blocks and the time keep step. */
static AAC_DECODER_ERROR next_block(adts_t *a) {
	a->blocks_left--;
	a->block_t += block_ticks(&a->loaded);
	AAC_DECODER_ERROR r = a->intact ? aacDecoder_DecodeFrame(a->h, a->pcm, PCM_SAMPLES, 0) : AAC_DEC_UNKNOWN;
	if (r != AAC_DEC_OK) {
		a->intact = false;
		aacDecoder_SetParam(a->h, AAC_TPDEC_CLEAR_BUFFER, 1);
	}
	return r;
}

/* The output frame that time t is at. */
static uint64_t out_at(const adts_t *a, uint64_t t) {
	return t * a->frame_size / block_ticks(&a->x.main);
}

/* Whether fdk's last frame can be output as `frames` frames. */
static bool block_fits(const adts_t *a, uint32_t frames) {
	const CStreamInfo *si = aacDecoder_GetStreamInfo(a->h);
	return si && (uint32_t)si->sampleRate == a->rate && (uint32_t)si->frameSize == frames &&
		   (si->numChannels == 1 || si->numChannels == 2);
}

/* pcm's n frames to the output's channels: mono on both, or the mean of two. */
static void to_channels(adts_t *a, uint32_t n) {
	uint32_t have = (uint32_t)aacDecoder_GetStreamInfo(a->h)->numChannels;
	INT_PCM *p = a->pcm;
	if (have == 1 && a->channels == 2) {
		for (uint32_t k = n; k-- > 0;)
			p[2 * k] = p[2 * k + 1] = p[k];
	} else if (have == 2 && a->channels == 1) {
		for (uint32_t k = 0; k < n; k++)
			p[k] = (INT_PCM)((p[2 * k] + p[2 * k + 1]) / 2);
	}
}

/* decode_frame for a file: its next raw data block, which takes its time
 * whatever becomes of it. A bad one is concealed, or else silence, as in
 * take_frame; so is one of another format than the main one that does not fit
 * the output, but only the main one's count towards a broken stream. */
static int decode_block(adts_t *a) {
	if (!a->blocks_left) {
		frame_t fr;
		if (!walk(a->w, &a->x, &fr))
			return 0;
		load_frame(a, &fr);
		if (ferror(a->f)) /* (decoder.c makes the short read a -1) */
			return 0;
	}
	if (!a->h) /* it could not be made again */
		return -1;
	uint64_t from = out_at(a, a->block_t);
	AAC_DECODER_ERROR r = next_block(a);
	uint32_t len = (uint32_t)(out_at(a, a->block_t) - from);
	bool fits = IS_OUTPUT_VALID(r) && block_fits(a, len);
	if (r == AAC_DEC_OK && fits) {
		a->bad_run = 0;
	} else {
		if (adts_same_stream(&a->loaded, &a->x.main) && ++a->bad_run >= MAX_BAD_FRAMES)
			return -1;
		if (!IS_OUTPUT_VALID(r))
			fits = IS_OUTPUT_VALID(aacDecoder_DecodeFrame(a->h, a->pcm, PCM_SAMPLES, AACDEC_CONCEAL)) &&
				   block_fits(a, len);
	}
	if (fits)
		to_channels(a, len);
	a->quiet = !fits;
	a->buf_pos = 0;
	a->buf_len = len;
	return 1;
}

/* Decodes the main format's first good block, which fixes the output format.
 * False when there is none among its first MAX_BAD_FRAMES. */
static bool probe(adts_t *a) {
	frame_t fr;
	a->w->next = a->x.main_at;
	a->w->t = 0; /* (not its time: only the output's format is wanted) */
	while (next_frame(a->w, &fr)) {
		if (!adts_same_stream(&fr.h, &a->x.main))
			continue;
		load_frame(a, &fr);
		while (a->h && a->blocks_left) {
			int got = take_frame(a, next_block(a));
			if (got)
				return got > 0;
		}
	}
	return false;
}

static void adts_close(void *impl) {
	adts_t *a = impl;
	if (a->x.v && a->stat_ok && a->x.t > a->kept_t) /* what playing it has added */
		index_keep(&a->x, &a->st);
	if (a->h)
		aacDecoder_Close(a->h);
	free(a->x.v);
	free(a->w);
	free(a->pcm);
	free(a);
}

/* Land on output frame `frame`: decode from `preroll` before it (from the
 * start of the ADTS frame that plays then) and drop what comes before the
 * target. fdk is started anew at the file's start and where the format
 * changes, and else has only its input cleared (load_frame), as in aac_seek
 * (dec_aac.c). Past what the index has, the walk goes on from its end. A place
 * past the file's end is refused, unless its length was a guess: then it is
 * the end. (decoder_seek refuses a live track first.) */
static bool adts_seek(void *impl, uint64_t frame) {
	adts_t *a = impl;
	if (!a->w || (!a->estimated && frame > out_at(a, a->x.t)))
		return false;
	a->err_pending = false;
	a->bad_run = 0;
	a->buf_pos = a->buf_len = 0;
	a->blocks_left = 0;
	a->skip = 0;
	a->done = true;
	if (a->x.complete && frame >= out_at(a, a->x.t))
		return true;
	if (frame > UINT64_MAX / TICKS) /* (only past a guessed end) */
		frame = UINT64_MAX / TICKS;
	uint64_t want = frame * block_ticks(&a->x.main) / a->frame_size;
	want = want > a->preroll ? want - a->preroll : 0;
	const index_t *x = &a->x;
	if (!x->n || (!x->complete && x->t <= want)) {
		a->w->next = x->next;
		a->w->t = x->t;
	} else {
		size_t lo = 0, hi = x->n; /* the last point at or before want is in [lo, hi) */
		while (hi - lo > 1) {
			size_t mid = lo + (hi - lo) / 2;
			if (x->v[mid].t <= want)
				lo = mid;
			else
				hi = mid;
		}
		a->w->next = x->v[lo].at;
		a->w->t = x->v[lo].t;
	}
	frame_t fr;
	do {
		if (!walk(a->w, &a->x, &fr))
			return a->estimated && !ferror(a->f);
	} while (frame_end(&fr) <= want);
	if (fr.t == 0)
		a->loaded.bytes = 0;
	load_frame(a, &fr);
	if (ferror(a->f) || !a->h)
		return false;
	a->skip = frame - out_at(a, fr.t);
	a->done = false;
	return true;
}

/* A file's index, its output format and its length, ready to play from its
 * start. False with a message. */
static bool open_file(adts_t *a, audio_format_t *fmt, char *err, size_t errlen) {
	walk_t *w = a->w = calloc(1, sizeof *w);
	const char *why = w ? NULL : "out of memory";
	uint64_t start = w ? tags_id3v2_end(a->f) : 0, first;
	off_t size = w && fseeko(a->f, 0, SEEK_END) == 0 ? ftello(a->f) : -1;
	if (!w)
		goto fail;
	if (size < 0) {
		why = strerror(EIO);
		goto fail;
	}
	w->f = a->f;
	w->size = (uint64_t)size;
	w->base = w->size; /* (where f is) */
	adts_frame_t h;
	why = "not a valid AAC stream";
	first = find_frame(w, start, start + FIRST_MAX, &h);
	if (first == NO_FRAME || ferror(a->f))
		goto fail;
	int fd = fileno(a->f);
	a->stat_ok = fd >= 0 && fstat(fd, &a->st) == 0;
	if (!(a->stat_ok && index_kept(&a->x, &a->st))) {
		if (!index_build(&a->x, w, first)) {
			why = "out of memory";
			goto fail;
		}
		if (a->stat_ok)
			index_keep(&a->x, &a->st);
	}
	a->kept_t = a->x.t;
	if (!probe(a))
		goto fail;
	/* dec_aac.c's pre-roll, for the same reasons; with other formats about, at
	 * least HE-AAC's, as one of them may be that. */
	uint32_t delay = aacDecoder_GetStreamInfo(a->h)->outputDelay;
	uint32_t blocks = 1 + (delay + a->frame_size - 1) / a->frame_size + (delay ? 1 : 0);
	a->preroll = (uint64_t)(a->x.mixed && blocks < 3 ? 3 : blocks) * a->x.slowest;
	a->estimated = !a->x.complete;
	fmt->total_estimated = a->estimated;
	fmt->total_frames = out_at(a, a->estimated && a->x.estimate > a->x.t ? a->x.estimate : a->x.t);
	if (adts_seek(a, 0))
		return true;
	why = "cannot seek AAC file";
fail:
	decoder_set_err(err, errlen, ferror(a->f) ? strerror(EIO) : why);
	return false;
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
	/* A stream's first frame fixes the output format. It stays buffered for
	 * the first read. */
	if (live) {
		if (!configure(a)) {
			decoder_set_err(err, errlen, "unsupported AAC configuration");
			goto fail;
		}
		if (decode_frame(a) != 1) {
			decoder_set_err(err, errlen, "not a valid AAC stream");
			goto fail;
		}
		fmt->total_frames = 0;
	} else if (!open_file(a, fmt, err, errlen)) {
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
			uint32_t drop = a->skip < n ? (uint32_t)a->skip : n;
			a->buf_pos += drop;
			a->skip -= drop;
			continue;
		}
		if ((long)n > frames - got)
			n = (uint32_t)(frames - got);
		const INT_PCM *src = a->pcm + (size_t)a->buf_pos * a->channels;
		int32_t *dst = out + (size_t)got * a->channels;
		if (a->quiet)
			memset(dst, 0, (size_t)n * a->channels * sizeof *dst);
		else
			for (size_t k = 0; k < (size_t)n * a->channels; k++)
				dst[k] = (int32_t)src[k] * 65536;
		a->buf_pos += n;
		got += (long)n;
	}
	return got;
}

const struct decoder_ops dec_adts_ops = {adts_open, adts_read, adts_seek, adts_close, NULL};
