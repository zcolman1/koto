#include "src/decoders/decoder_priv.h"

#include <fdk-aac/aacdecoder_lib.h>

#include <stdlib.h>
#include <string.h>

/* Raw AAC in ADTS frames, as a station sends it, through fdk-aac's own ADTS
 * transport, which finds the frames in the bytes it is given and gives one
 * frame of 16-bit PCM at a time. Only a source's kind reaches it (MEDIA_ADTS:
 * no extension, no sniff), so it has no length and no seeking: ADTS has no
 * index, and a stream is a stream.
 *
 * HE-AAC is implicit in ADTS (the headers say AAC-LC at the core rate), so it
 * shows only once the first frame is decoded: that happens at the open, and
 * fixes the output format. Nothing is trimmed: ADTS carries no gapless
 * information, and a station's start is not a track's. */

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

typedef struct {
	FILE *f;
	HANDLE_AACDECODER h;
	UCHAR in[READ_BYTES];
	UINT in_len, in_left;                /* bytes in `in`, and those of them fdk has not taken */
	INT_PCM *pcm;                        /* the last decoded frame */
	uint32_t rate, channels, frame_size; /* fdk's output, fixed by the first frame */
	uint32_t buf_pos, buf_len;           /* frames of pcm consumed, and held */
	uint32_t bad_run;                    /* bad frames in a row */
	bool done;                           /* the stream ended, or broke */
	bool err_pending;                    /* a decode error follows the frames returned */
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

/* Decodes the next frame into pcm. 1: decoded, or concealed; 0: the stream
 * ended, a partial frame at its end left out; -1: it is broken (MAX_BAD_FRAMES
 * bad frames in a row).
 *
 * A bad frame is one fdk rejects, or one that changes the stream's shape. Its
 * frame is fdk's concealment (given along with a decode error, or made on
 * request, AACDEC_CONCEAL), else silence, so the time keeps going. */
static int decode_frame(adts_t *a) {
	for (;;) {
		AAC_DECODER_ERROR r = aacDecoder_DecodeFrame(a->h, a->pcm, PCM_SAMPLES, 0);
		if (r == AAC_DEC_NOT_ENOUGH_BITS) {
			if (!feed(a))
				return 0;
			continue;
		}
		if (r != AAC_DEC_OK || !frame_shape_ok(a)) {
			if (++a->bad_run >= MAX_BAD_FRAMES)
				return -1;
			if (!a->rate)
				continue;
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
}

static void adts_close(void *impl) {
	adts_t *a = impl;
	if (a->h)
		aacDecoder_Close(a->h);
	free(a->pcm);
	free(a);
}

static void *adts_open(FILE *f, audio_format_t *fmt, bool live, char *err, size_t errlen) {
	(void)live;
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
	/* The settings' reasons are dec_aac.c's: no delay from a limiter, none
	 * from the concealment. */
	a->h = aacDecoder_Open(TT_MP4_ADTS, 1);
	if (!a->h || aacDecoder_SetParam(a->h, AAC_PCM_LIMITER_ENABLE, 0) != AAC_DEC_OK ||
	    aacDecoder_SetParam(a->h, AAC_CONCEAL_METHOD, 1) != AAC_DEC_OK) {
		decoder_set_err(err, errlen, "unsupported AAC configuration");
		goto fail;
	}
	/* The first frame fixes the output format. It stays buffered for the
	 * first read. */
	if (decode_frame(a) != 1) {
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
			int r = decode_frame(a);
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

/* ADTS has no index to seek by. (decoder_seek refuses a live track first.) */
static bool adts_seek(void *impl, uint64_t frame) {
	(void)impl, (void)frame;
	return false;
}

const struct decoder_ops dec_adts_ops = {adts_open, adts_read, adts_seek, adts_close, NULL};
