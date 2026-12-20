#include "src/decoders/alac_frame.h"
#include "src/decoders/decoder_priv.h"
#include "src/decoders/mp4.h"

#include <stdlib.h>
#include <string.h>

/* ALAC in MP4 (.m4a): the demuxer (mp4.c) hands out one packet per MP4
 * sample, and alac_frame.c (Apple's decoder) decodes it to up to the cookie's
 * frameLength frames. Positions are in the media timescale, which is the
 * sample rate (a track whose timescale is not is refused). Packets are
 * independent: no pre-roll, and no concealment either: a packet that does not
 * decode ends the track with an error (one bad byte is enough to throw a
 * lossless decode off for the rest of the packet). */

typedef struct {
	mp4_t *m;
	alac_dec_t *dec;
	uint8_t *pkt; /* one packet, mp4_max_sample_size bytes */
	size_t pkt_cap;
	int32_t *pcm; /* the last decoded packet */
	uint32_t channels, frame_length, rate, count;
	uint32_t next;     /* next packet to decode */
	uint32_t buf_pos;  /* frames of pcm already consumed */
	uint32_t buf_len;  /* frames in pcm */
	uint64_t skip;     /* decoded frames to drop before the next output */
	uint64_t pos;      /* position of the next frame returned */
	uint64_t priming;  /* trim */
	uint64_t end;      /* trimmed length */
	bool done;         /* no more packets (end of the samples or an error) */
	bool err_pending;  /* a decode error follows the frames returned */
} alac_t;

/* Decode packet i into pcm. 1: decoded; 0: no such packet, or it cannot be
 * read in full: the end of a truncated file, or an I/O error, which mp4.c
 * leaves flagged on the stream so that decoder.c turns the short read into
 * -1; -1: the packet is malformed. */
static int decode_packet(alac_t *a, uint32_t i) {
	size_t len = 0;
	if (i >= a->count || !mp4_read_sample(a->m, i, a->pkt, a->pkt_cap, &len))
		return 0;
	long n = alac_dec_decode(a->dec, a->pkt, len, a->pcm, a->frame_length);
	if (n < 0)
		return -1;
	a->next = i + 1;
	a->buf_pos = 0;
	a->buf_len = (uint32_t)n;
	return 1;
}

static void alac_close(void *impl) {
	alac_t *a = impl;
	if (!a)
		return;
	alac_dec_destroy(a->dec);
	if (a->m)
		mp4_close(a->m);
	free(a->pkt);
	free(a->pcm);
	free(a);
}

static void *alac_open(FILE *f, audio_format_t *fmt, bool live, char *err, size_t errlen) {
	(void)live;
	mp4_t *m = mp4_open(f, err, errlen);
	return m ? dec_alac_open_mp4(m, fmt, err, errlen) : NULL;
}

void *dec_alac_open_mp4(mp4_t *m, audio_format_t *fmt, char *err, size_t errlen) {
	alac_t *a = calloc(1, sizeof *a);
	if (!a) {
		mp4_close(m);
		decoder_set_err(err, errlen, "out of memory");
		return NULL;
	}
	a->m = m;
	if (mp4_codec(a->m) != MP4_CODEC_ALAC) {
		decoder_set_err(err, errlen, "MP4 track is not ALAC");
		goto fail;
	}
	a->rate = mp4_timescale(a->m);
	a->count = mp4_sample_count(a->m);
	if (!a->rate || !a->count) {
		decoder_set_err(err, errlen, "MP4 track has no audio samples");
		goto fail;
	}
	size_t cookie_len = 0;
	const uint8_t *cookie = mp4_alac_cookie(a->m, &cookie_len);
	a->dec = alac_dec_create(cookie, cookie_len, err, errlen);
	if (!a->dec)
		goto fail;
	a->channels = alac_dec_channels(a->dec);
	uint32_t cookie_rate = alac_dec_sample_rate(a->dec);
	if (cookie_rate && cookie_rate != a->rate) {
		char msg[96];
		snprintf(msg, sizeof msg, "ALAC at %u Hz in a track timed at %u Hz is not supported", (unsigned)cookie_rate,
		         (unsigned)a->rate);
		decoder_set_err(err, errlen, msg);
		goto fail;
	}
	a->frame_length = alac_dec_frame_length(a->dec);
	a->pkt_cap = mp4_max_sample_size(a->m);
	a->pkt = malloc(a->pkt_cap ? a->pkt_cap : 1);
	a->pcm = malloc((size_t)a->frame_length * a->channels * sizeof *a->pcm);
	if (!a->pkt || !a->pcm) {
		decoder_set_err(err, errlen, "out of memory");
		goto fail;
	}
	/* The first packet stays buffered for the first read. */
	if (decode_packet(a, 0) != 1) {
		decoder_set_err(err, errlen, "cannot decode the first ALAC packet");
		goto fail;
	}

	mp4_trim_t trim = mp4_trim(a->m);
	uint64_t total = mp4_sample_time(a->m, a->count);
	a->priming = trim.priming < total ? trim.priming : total;
	a->end = total - a->priming;
	if (trim.valid && trim.valid < a->end)
		a->end = trim.valid;
	a->skip = a->priming;

	fmt->rate = a->rate;
	fmt->channels = (uint8_t)a->channels;
	uint8_t depth = alac_dec_bit_depth(a->dec);
	fmt->bits = depth == 20 ? 24 : depth; /* (20 bits in a 24-bit sample) */
	fmt->total_frames = a->end;
	return a;

fail:
	alac_close(a);
	return NULL;
}

static long alac_read(void *impl, int32_t *out, long frames) {
	alac_t *a = impl;
	if (a->err_pending) {
		a->err_pending = false;
		return -1;
	}
	long got = 0;
	while (got < frames && a->pos < a->end) {
		if (a->buf_pos == a->buf_len) {
			if (a->done)
				break;
			int r = decode_packet(a, a->next);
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
		uint64_t avail = a->buf_len - a->buf_pos;
		if (a->skip) {
			uint64_t drop = a->skip < avail ? a->skip : avail;
			a->buf_pos += (uint32_t)drop;
			a->skip -= drop;
			continue;
		}
		uint64_t n = avail;
		if (n > (uint64_t)(frames - got))
			n = (uint64_t)(frames - got);
		if (n > a->end - a->pos)
			n = a->end - a->pos;
		memcpy(out + (size_t)got * a->channels, a->pcm + (size_t)a->buf_pos * a->channels,
		       (size_t)n * a->channels * sizeof *out);
		a->buf_pos += (uint32_t)n;
		a->pos += n;
		got += (long)n;
	}
	return got;
}

/* Land on `frame`: decode the packet that holds it and drop the frames
 * before it. */
static bool alac_seek(void *impl, uint64_t frame) {
	alac_t *a = impl;
	if (frame > a->end)
		return false;
	a->err_pending = false;
	a->done = false;
	a->buf_pos = a->buf_len = 0;
	a->pos = frame;
	a->skip = 0;
	if (frame == a->end)
		return true;
	uint64_t decoded = a->priming + frame; /* on the untrimmed decode */
	uint32_t j = mp4_sample_at_time(a->m, decoded);
	if (j >= a->count)
		j = a->count - 1;
	a->skip = decoded - mp4_sample_time(a->m, j);
	if (decode_packet(a, j) != 1) {
		a->done = true;
		return false;
	}
	return true;
}

static size_t alac_chapters(void *impl, uint64_t *start_frames, char (*titles)[128], size_t cap) {
	alac_t *a = impl;
	return mp4_chapters_frames(a->m, a->rate, start_frames, titles, cap);
}

const struct decoder_ops dec_alac_ops = {alac_open, alac_read, alac_seek, alac_close, alac_chapters};
