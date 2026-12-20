#include "src/decoders/decoder_priv.h"
#include "src/decoders/mp4.h"

#include <fdk-aac/aacdecoder_lib.h>

#include <stdlib.h>
#include <string.h>

/* AAC in MP4 (.m4a/.m4b) through fdk-aac's raw access unit interface: the
 * demuxer (mp4.c) hands out one access unit per MP4 sample, and fdk decodes
 * it to one frame of 16-bit PCM.
 *
 * Two clocks: the MP4 tables and the gapless trim are in the media timescale;
 * fdk's output, and every position this backend reports, is in frames of
 * fdk's output rate. They differ for implicit-SBR HE-AAC muxed with the core
 * rate as its timescale (output = 2 x timescale), so conversions go through
 * to_out() and to_media(). */

/* Output buffer, in samples: fdk's largest frame (4096, USAC) for 8 channels,
 * so a stream we go on to reject still fits. */
#define PCM_SAMPLES (4096 * 8)

/* Bad access units in a row at which the stream counts as broken and the read
 * fails. Fewer are concealed (fdk's substitute frame, else silence), so one
 * damaged frame in a 20-hour book costs 23-46 ms of sound, not the rest of the
 * file; 8 (0.2-0.4 s) is about where a run stops being a glitch. */
#define MAX_BAD_UNITS 8

/* fmt.bits is 16 and samples are shifted << 16: fdk must be built for 16-bit
 * output (its default; the stock R1 library and the host's both are). */
_Static_assert(sizeof(INT_PCM) == 2, "fdk-aac with 16-bit PCM output expected");

typedef struct {
	mp4_t *m;
	HANDLE_AACDECODER h;
	uint8_t *au; /* one access unit, mp4_max_sample_size bytes */
	size_t au_cap;
	INT_PCM *pcm; /* the last decoded frame */
	uint32_t rate, channels, frame_size; /* fdk's output, fixed at open */
	uint32_t timescale, count;
	uint32_t preroll;      /* units decoded before a seek target's unit */
	uint32_t next;         /* next access unit to decode */
	uint32_t buf_pos;      /* frames of pcm already consumed */
	uint32_t buf_len;      /* frames in pcm */
	uint64_t skip;         /* decoded frames to drop before the next output */
	uint64_t pos;          /* output position of the next frame returned */
	uint64_t priming;      /* trim, in output frames */
	uint64_t end;          /* trimmed length in output frames */
	bool done;             /* no more units (end of the samples or an error) */
	bool err_pending;      /* a decode error follows the frames returned */
	uint32_t bad_run;      /* bad units in a row just before `next` */
} aac_t;

static uint64_t to_out(const aac_t *a, uint64_t t) {
	if (a->rate == a->timescale)
		return t;
	return (t * a->rate + a->timescale / 2) / a->timescale;
}

static uint64_t to_media(const aac_t *a, uint64_t frames) {
	if (a->rate == a->timescale)
		return frames;
	return frames * a->timescale / a->rate;
}

/* Whether fdk's last frame has a usable shape: the one the first unit fixed,
 * or (before that) any that fits pcm. */
static bool frame_shape_ok(const aac_t *a) {
	const CStreamInfo *si = aacDecoder_GetStreamInfo(a->h);
	if (!si || si->frameSize <= 0 || si->numChannels <= 0 || si->sampleRate <= 0 ||
	    (int64_t)si->frameSize * si->numChannels > PCM_SAMPLES)
		return false;
	return !a->rate || ((uint32_t)si->sampleRate == a->rate && (uint32_t)si->numChannels == a->channels &&
	                    (uint32_t)si->frameSize == a->frame_size);
}

/* Decode access unit i into pcm. 1: decoded, or concealed; 0: no such unit
 * or it cannot be read in full: the end of a truncated file, or an I/O error,
 * which mp4.c leaves flagged on the stream so that decoder.c turns the short
 * read into -1; -1: the stream is broken (MAX_BAD_UNITS bad units in a row,
 * or a bad first unit, before the format is known).
 *
 * A bad unit is one fdk rejects, or one that changes the stream's shape. Its
 * frame is fdk's concealment (which fdk gives along with a decode error, or
 * makes on request, AACDEC_CONCEAL), else silence, so the timeline holds. */
static int decode_unit(aac_t *a, uint32_t i) {
	size_t len = 0;
	if (!a->h) /* a failed seek could not re-create it */
		return -1;
	if (i >= a->count || !mp4_read_sample(a->m, i, a->au, a->au_cap, &len))
		return 0;
	UCHAR *in = a->au;
	UINT size = (UINT)len, left = (UINT)len;
	AAC_DECODER_ERROR r = AAC_DEC_UNKNOWN;
	if (aacDecoder_Fill(a->h, &in, &size, &left) == AAC_DEC_OK && left == 0)
		r = aacDecoder_DecodeFrame(a->h, a->pcm, PCM_SAMPLES, 0);
	if (r == AAC_DEC_OK && frame_shape_ok(a)) {
		a->bad_run = 0;
	} else {
		if (!a->rate || ++a->bad_run >= MAX_BAD_UNITS)
			return -1;
		if (!IS_OUTPUT_VALID(r)) {
			/* No frame came out: drop what is left of the unit and ask
			 * for a substitute. */
			aacDecoder_SetParam(a->h, AAC_TPDEC_CLEAR_BUFFER, 1);
			r = aacDecoder_DecodeFrame(a->h, a->pcm, PCM_SAMPLES, AACDEC_CONCEAL);
		}
		if (!IS_OUTPUT_VALID(r) || !frame_shape_ok(a))
			memset(a->pcm, 0, (size_t)a->frame_size * a->channels * sizeof *a->pcm);
	}
	if (!a->rate) {
		const CStreamInfo *si = aacDecoder_GetStreamInfo(a->h);
		a->rate = (uint32_t)si->sampleRate;
		a->channels = (uint32_t)si->numChannels;
		a->frame_size = (uint32_t)si->frameSize;
	}
	a->next = i + 1;
	a->buf_pos = 0;
	a->buf_len = a->frame_size;
	return 1;
}

/* (Re)create fdk's decoder from the AudioSpecificConfig, in the state it has
 * at open: nothing decoded yet.
 *
 * Timing: with these two settings fdk's output lines up sample for sample
 * with ffmpeg's native decoder (measured on the fixtures), so the trim from
 * the file applies as is and fdk's outputDelay needs no compensation. Left at
 * fdk's defaults they would each delay the output: the limiter by its 15 ms
 * look-ahead (661 frames at 44.1 kHz) and the default concealment (energy
 * interpolation) by one frame. What remains of outputDelay is SBR's analysis
 * delay (962 frames for HE-AAC), which the encoders' priming already counts,
 * as ffmpeg's decoder assumes too. Noise substitution conceals without
 * delay; no limiter also leaves loud passages as encoded. */
static bool aac_configure(aac_t *a) {
	if (a->h) {
		aacDecoder_Close(a->h);
		a->h = NULL;
	}
	size_t asc_len = 0;
	const uint8_t *asc = mp4_asc(a->m, &asc_len);
	UCHAR *conf = (UCHAR *)asc;
	UINT conf_len = (UINT)asc_len;
	if (!asc_len)
		return false;
	a->h = aacDecoder_Open(TT_MP4_RAW, 1);
	return a->h && aacDecoder_ConfigRaw(a->h, &conf, &conf_len) == AAC_DEC_OK &&
	       aacDecoder_SetParam(a->h, AAC_PCM_LIMITER_ENABLE, 0) == AAC_DEC_OK &&
	       aacDecoder_SetParam(a->h, AAC_CONCEAL_METHOD, 1) == AAC_DEC_OK;
}

static void aac_close(void *impl) {
	aac_t *a = impl;
	if (!a)
		return;
	if (a->h)
		aacDecoder_Close(a->h);
	if (a->m)
		mp4_close(a->m);
	free(a->au);
	free(a->pcm);
	free(a);
}

static void *aac_open(FILE *f, audio_format_t *fmt, bool live, char *err, size_t errlen) {
	(void)live;
	mp4_t *m = mp4_open(f, err, errlen);
	return m ? dec_aac_open_mp4(m, fmt, err, errlen) : NULL;
}

void *dec_aac_open_mp4(mp4_t *m, audio_format_t *fmt, char *err, size_t errlen) {
	aac_t *a = calloc(1, sizeof *a);
	if (!a) {
		mp4_close(m);
		decoder_set_err(err, errlen, "out of memory");
		return NULL;
	}
	a->m = m;
	a->timescale = mp4_timescale(a->m);
	a->count = mp4_sample_count(a->m);
	if (!a->timescale || !a->count) {
		decoder_set_err(err, errlen, "MP4 track has no audio samples");
		goto fail;
	}
	a->au_cap = mp4_max_sample_size(a->m);
	a->au = malloc(a->au_cap ? a->au_cap : 1);
	a->pcm = malloc(PCM_SAMPLES * sizeof *a->pcm);
	if (!a->au || !a->pcm) {
		decoder_set_err(err, errlen, "out of memory");
		goto fail;
	}

	if (!aac_configure(a)) {
		decoder_set_err(err, errlen, "unsupported AAC configuration");
		goto fail;
	}

	/* The first unit fixes the output format: implicit SBR only shows here
	 * (the AudioSpecificConfig says AAC-LC at the core rate). It stays
	 * buffered for the first read. */
	if (decode_unit(a, 0) != 1) {
		decoder_set_err(err, errlen, "cannot decode the first AAC frame");
		goto fail;
	}
	if (a->channels > 2) {
		char msg[64];
		snprintf(msg, sizeof msg, "%u-channel AAC is not supported (stereo at most)", (unsigned)a->channels);
		decoder_set_err(err, errlen, msg);
		goto fail;
	}

	/* Seek pre-roll: the unit before the target's, for the overlap-add, plus
	 * enough to cover fdk's output delay (SBR's 962 frames: the target's
	 * frames may come from the previous unit), plus one for SBR's own state
	 * (envelopes coded as differences to the previous frame, the QMF
	 * analysis history). */
	uint32_t delay = aacDecoder_GetStreamInfo(a->h)->outputDelay;
	a->preroll = 1 + (delay + a->frame_size - 1) / a->frame_size + (delay ? 1 : 0);

	mp4_trim_t trim = mp4_trim(a->m);
	uint64_t decoded = (uint64_t)a->count * a->frame_size;
	a->priming = to_out(a, trim.priming);
	if (a->priming > decoded)
		a->priming = decoded;
	a->end = decoded - a->priming;
	if (trim.valid && to_out(a, trim.valid) < a->end)
		a->end = to_out(a, trim.valid);
	a->skip = a->priming;

	fmt->rate = a->rate;
	fmt->channels = (uint8_t)a->channels;
	fmt->bits = 16;
	fmt->total_frames = a->end;
	return a;

fail:
	aac_close(a);
	return NULL;
}

static long aac_read(void *impl, int32_t *out, long frames) {
	aac_t *a = impl;
	if (a->err_pending) {
		a->err_pending = false;
		return -1;
	}
	long got = 0;
	while (got < frames && a->pos < a->end) {
		if (a->buf_pos == a->buf_len) {
			if (a->done)
				break;
			int r = decode_unit(a, a->next);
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
		const INT_PCM *src = a->pcm + (size_t)a->buf_pos * a->channels;
		int32_t *dst = out + (size_t)got * a->channels;
		for (size_t k = 0; k < n * a->channels; k++)
			dst[k] = (int32_t)src[k] * 65536;
		a->buf_pos += (uint32_t)n;
		a->pos += n;
		got += (long)n;
	}
	return got;
}

/* Land on output frame `frame`: decode from `preroll` units before the one
 * that holds it and drop the frames before the target. Unless that is the
 * first unit, only fdk's input buffer is cleared, as ffmpeg's libfdk wrapper
 * does: AACDEC_INTR and
 * AACDEC_CLRHIST would also drop the SBR header, leaving HE-AAC as plain
 * upsampled AAC-LC until the stream repeats its header. The pre-roll's output
 * (which still mixes in the old position's state) is discarded. */
static bool aac_seek(void *impl, uint64_t frame) {
	aac_t *a = impl;
	if (frame > a->end)
		return false;
	uint64_t decoded = a->priming + frame; /* on the untrimmed decode */
	uint32_t j = mp4_sample_at_time(a->m, to_media(a, decoded));
	if (j >= a->count)
		j = a->count - 1;
	uint32_t start = j > a->preroll ? j - a->preroll : 0;
	uint64_t start_frame = to_out(a, mp4_sample_time(a->m, start));
	if (start_frame > decoded)
		return false;
	/* From the first unit there is no pre-roll to absorb the old position's
	 * state (overlap-add, SBR and QMF history), so start over from a fresh
	 * decoder, exactly as at open. */
	bool ok;
	if (start == 0 || !a->h)
		ok = aac_configure(a);
	else
		ok = aacDecoder_SetParam(a->h, AAC_TPDEC_CLEAR_BUFFER, 1) == AAC_DEC_OK;
	if (!ok) {
		a->done = true;
		a->buf_pos = a->buf_len = 0;
		return false;
	}
	a->err_pending = false;
	a->done = false;
	a->bad_run = 0;
	a->buf_pos = a->buf_len = 0;
	a->pos = frame;
	a->skip = decoded - start_frame;
	if (frame == a->end)
		return true;
	if (decode_unit(a, start) != 1) {
		a->done = true;
		return false;
	}
	return true;
}

static size_t aac_chapters(void *impl, uint64_t *start_frames, char (*titles)[128], size_t cap) {
	aac_t *a = impl;
	return mp4_chapters_frames(a->m, a->rate, start_frames, titles, cap);
}

const struct decoder_ops dec_aac_ops = {aac_open, aac_read, aac_seek, aac_close, aac_chapters};
