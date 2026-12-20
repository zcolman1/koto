#include "src/decoders/decoder_priv.h"

#include <opusfile.h>
#include <stdlib.h>

/* Opus through opusfile over our FILE*. opusfile does the Ogg framing, the
 * pre-skip, the end trim by granule position (so a track's length is exact
 * and a gapless join needs nothing from us) and the header's output gain.
 * It is built fixed point on the R1; op_read gives 16-bit samples. */

#define CHUNK_FRAMES 5760 /* 120 ms at 48 kHz, the largest Opus packet group */

typedef struct {
	OggOpusFile *of;
	uint8_t channels;
	bool live;       /* no length: reads go on to the stream's end */
	uint64_t length; /* frames of the links that have our channel count */
	uint64_t pos;    /* frames delivered since the last seek, from there */
	bool dead;       /* the track has ended (or failed): reads give 0 */
	bool fail_next;  /* frames were returned before a decode error: report it next */
	opus_int16 buf[CHUNK_FRAMES * 2];
} opus_t;

static int file_read(void *src, unsigned char *ptr, int nbytes) {
	FILE *f = src;
	size_t n = fread(ptr, 1, (size_t)nbytes, f);
	if (n == 0 && ferror(f))
		return -1;
	return (int)n;
}

static int file_seek(void *src, opus_int64 offset, int whence) {
	return fseeko(src, (off_t)offset, whence) == 0 ? 0 : -1;
}

static opus_int64 file_tell(void *src) {
	return (opus_int64)ftello(src);
}

static const OpusFileCallbacks callbacks = {file_read, file_seek, file_tell, NULL};
/* No seek: opusfile then reads in order, and never looks for the last page. */
static const OpusFileCallbacks live_callbacks = {file_read, NULL, NULL, NULL};

static void *opus_open_file(FILE *f, audio_format_t *fmt, bool live, char *err, size_t errlen) {
	if (!live && fseeko(f, 0, SEEK_SET) != 0) {
		decoder_set_err(err, errlen, "not a valid Opus file");
		return NULL;
	}
	int e = 0;
	OggOpusFile *of = op_open_callbacks(f, live ? &live_callbacks : &callbacks, NULL, 0, &e);
	if (!of) {
		decoder_set_err(err, errlen, "not a valid Opus file");
		return NULL;
	}
	const OpusHead *head = op_head(of, 0);
	if (!head || head->channel_count < 1 || head->channel_count > 2) {
		decoder_set_err(err, errlen, "unsupported Opus format");
		op_free(of);
		return NULL;
	}
	opus_t *d = calloc(1, sizeof *d);
	if (!d) {
		decoder_set_err(err, errlen, "out of memory");
		op_free(of);
		return NULL;
	}
	d->of = of;
	d->channels = (uint8_t)head->channel_count;
	d->live = live;
	/* A link with another channel count ends the track (the output format is
	 * fixed at open), so the length stops before the first such link. */
	int links = live ? 0 : op_link_count(of);
	for (int i = 0; i < links && op_channel_count(of, i) == d->channels; i++) {
		ogg_int64_t n = op_pcm_total(of, i);
		if (n < 0)
			break;
		d->length += (uint64_t)n;
	}
	fmt->rate = 48000;
	fmt->channels = d->channels;
	fmt->bits = 16; /* lossy: 16-bit output, as AAC and MP3 */
	fmt->total_frames = d->length;
	return d;
}

/* A damaged packet in the middle ends the track with one -1; a stream that
 * just stops (a truncated copy) is a clean end. A hole (data opusfile skipped
 * over to the next page) is stepped over. */
static long opus_read_frames(void *impl, int32_t *out, long frames) {
	opus_t *d = impl;
	if (d->fail_next) {
		d->fail_next = false;
		d->dead = true;
		return -1;
	}
	if (d->dead)
		return 0;
	long want = frames;
	uint64_t left = d->length > d->pos ? d->length - d->pos : 0;
	if (!d->live && (uint64_t)want > left)
		want = (long)left;
	long done = 0;
	int err = 0;
	while (done < want) {
		long n = want - done < CHUNK_FRAMES ? want - done : CHUNK_FRAMES;
		int li = 0;
		int got = op_read(d->of, d->buf, (int)(n * d->channels), &li);
		if (got == OP_HOLE)
			continue;
		if (got < 0) {
			err = got;
			break;
		}
		if (got == 0)
			break;
		if (op_channel_count(d->of, li) != d->channels) {
			d->dead = true; /* the first link of another layout */
			return done;
		}
		for (long i = 0; i < (long)got * d->channels; i++)
			out[done * d->channels + i] = (int32_t)((uint32_t)(int32_t)d->buf[i] << 16);
		done += got;
	}
	d->pos += (uint64_t)done;
	if (err) {
		if (done > 0) {
			d->fail_next = true;
			return done;
		}
		d->dead = true;
		return -1;
	}
	if (done < want)
		d->dead = true;
	return done;
}

static bool opus_seek_to(void *impl, uint64_t frame) {
	opus_t *d = impl;
	if (frame > d->length || frame > INT64_MAX)
		return false;
	/* opusfile refuses the very end (and a track that ends there has nothing to
	 * read), so stay where we are: reads are cut at the length. */
	if (frame < d->length && op_pcm_seek(d->of, (ogg_int64_t)frame) != 0) {
		d->dead = true; /* the position is unspecified: reads end until a seek works */
		return false;
	}
	d->pos = frame;
	d->dead = false;
	d->fail_next = false;
	return true;
}

static void opus_close_file(void *impl) {
	opus_t *d = impl;
	op_free(d->of); /* (no close callback: decoder.c closes the FILE) */
	free(d);
}

const struct decoder_ops dec_opus_ops = {opus_open_file, opus_read_frames, opus_seek_to, opus_close_file, NULL};
