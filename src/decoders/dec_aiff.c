#include "src/decoders/decoder_priv.h"

#include <stdlib.h>
#include <string.h>

/* AIFF files can pass 2 GiB: the build must define _FILE_OFFSET_BITS=64. */
_Static_assert(sizeof(off_t) >= 8, "build needs -D_FILE_OFFSET_BITS=64");

#define AIFF_CHUNK_FRAMES 1024
#define AIFF_MAX_CHANNELS 8

typedef struct {
	FILE *f;
	unsigned channels;
	unsigned bytes; /* per sample: 1, 2, 3 or 4 */
	bool little;    /* AIFF-C 'sowt' */
	uint64_t total; /* frames */
	uint64_t pos;   /* next frame */
	off_t data_off;
} aiff_t;

static uint32_t rd32(const uint8_t *p) {
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static uint16_t rd16(const uint8_t *p) {
	return (uint16_t)(p[0] << 8 | p[1]);
}

/* An 80-bit IEEE extended number (sign and 15-bit exponent, then a 64-bit
 * mantissa with an explicit leading bit) as whole Hz; 0 when it is not a
 * positive rate that fits 32 bits. */
static uint32_t rd_rate(const uint8_t *p) {
	unsigned e = rd16(p) & 0x7FFF;
	uint64_t m = (uint64_t)rd32(p + 2) << 32 | rd32(p + 6);
	if (rd16(p) & 0x8000 || !(m >> 63) || e < 16383 || e > 16383 + 31)
		return 0;
	return (uint32_t)(m >> (16383 + 63 - e));
}

static void *aiff_open(FILE *f, audio_format_t *fmt, bool live, char *err, size_t errlen) {
	(void)live;
	uint8_t hdr[12];
	if (fread(hdr, 1, 12, f) != 12 || memcmp(hdr, "FORM", 4) || (memcmp(hdr + 8, "AIFF", 4) && memcmp(hdr + 8, "AIFC", 4))) {
		decoder_set_err(err, errlen, "not an AIFF file");
		return NULL;
	}
	bool aifc = memcmp(hdr + 8, "AIFC", 4) == 0;
	bool have_comm = false, have_ssnd = false, little = false;
	unsigned channels = 0, bits = 0;
	uint32_t rate = 0;
	uint64_t nframes = 0, ssnd_size = 0;
	off_t data_off = 0;
	for (;;) {
		uint8_t ch[8];
		if (fread(ch, 1, 8, f) != 8)
			break;
		uint32_t size = rd32(ch + 4);
		if (!memcmp(ch, "COMM", 4)) {
			uint8_t b[22];
			size_t need = aifc ? 22 : 18;
			if (size < need || fread(b, 1, need, f) != need) {
				decoder_set_err(err, errlen, "bad AIFF COMM chunk");
				return NULL;
			}
			channels = rd16(b);
			nframes = rd32(b + 2);
			bits = rd16(b + 6);
			rate = rd_rate(b + 8);
			if (aifc) {
				if (!memcmp(b + 18, "sowt", 4)) {
					little = true;
				} else if (memcmp(b + 18, "NONE", 4) && memcmp(b + 18, "twos", 4)) {
					decoder_set_err(err, errlen, "unsupported AIFF compression");
					return NULL;
				}
			}
			if (bits != 8 && bits != 16 && bits != 24 && bits != 32) {
				decoder_set_err(err, errlen, "unsupported AIFF bit depth");
				return NULL;
			}
			if (channels < 1 || channels > AIFF_MAX_CHANNELS || rate == 0) {
				decoder_set_err(err, errlen, "bad AIFF COMM chunk");
				return NULL;
			}
			have_comm = true;
			if (fseeko(f, (off_t)((uint64_t)(size - need) + (size & 1)), SEEK_CUR) != 0)
				break;
		} else if (!memcmp(ch, "SSND", 4)) {
			uint8_t b[8];
			if (size < 8 || fread(b, 1, 8, f) != 8) {
				decoder_set_err(err, errlen, "bad AIFF SSND chunk");
				return NULL;
			}
			uint64_t skip = rd32(b); /* offset to the first sample */
			if (skip > size - 8)
				skip = size - 8;
			data_off = ftello(f) + (off_t)skip;
			ssnd_size = size - 8 - skip;
			have_ssnd = true;
			if (have_comm)
				break;
			if (fseeko(f, (off_t)((uint64_t)(size - 8) + (size & 1)), SEEK_CUR) != 0)
				break;
		} else if (have_comm && have_ssnd) {
			break;
		} else if (fseeko(f, (off_t)((uint64_t)size + (size & 1)), SEEK_CUR) != 0) {
			break;
		}
	}
	if (!have_comm || !have_ssnd) {
		decoder_set_err(err, errlen, have_comm ? "AIFF has no SSND chunk" : "AIFF has no COMM chunk");
		return NULL;
	}
	aiff_t *a = calloc(1, sizeof *a);
	if (!a) {
		decoder_set_err(err, errlen, "out of memory");
		return NULL;
	}
	a->f = f;
	a->channels = channels;
	a->bytes = bits / 8;
	a->little = little;
	a->data_off = data_off;
	uint64_t avail = ssnd_size;
	/* Streamed or truncated files: clamp the declared size to the file. */
	if (fseeko(f, 0, SEEK_END) == 0) {
		off_t end = ftello(f);
		if (end >= data_off && (uint64_t)(end - data_off) < avail)
			avail = (uint64_t)(end - data_off);
	}
	if (fseeko(f, data_off, SEEK_SET) != 0) {
		decoder_set_err(err, errlen, "cannot seek AIFF file");
		free(a);
		return NULL;
	}
	a->total = avail / ((uint64_t)channels * a->bytes);
	/* The frame count in COMM (0 when written to a pipe) caps it. */
	if (nframes && nframes < a->total)
		a->total = nframes;
	fmt->rate = rate;
	fmt->channels = (uint8_t)channels;
	fmt->bits = (uint8_t)bits;
	fmt->total_frames = a->total;
	return a;
}

static long aiff_read(void *impl, int32_t *out, long frames) {
	aiff_t *a = impl;
	if (a->pos >= a->total)
		return 0;
	if ((uint64_t)frames > a->total - a->pos)
		frames = (long)(a->total - a->pos);
	uint8_t raw[AIFF_CHUNK_FRAMES * AIFF_MAX_CHANNELS * 4];
	unsigned fsz = a->channels * a->bytes;
	long done = 0;
	while (done < frames) {
		long want = frames - done;
		if (want > AIFF_CHUNK_FRAMES)
			want = AIFF_CHUNK_FRAMES;
		size_t got = fread(raw, fsz, (size_t)want, a->f);
		size_t ns = got * a->channels;
		const uint8_t *p = raw;
		int32_t *o = out + done * a->channels;
		for (size_t i = 0; i < ns; i++, p += a->bytes) {
			uint32_t v = 0;
			for (unsigned k = 0; k < a->bytes; k++)
				v = v << 8 | p[a->little ? a->bytes - 1 - k : k];
			o[i] = (int32_t)(v << (32 - 8 * a->bytes));
		}
		done += (long)got;
		a->pos += got;
		if ((long)got < want) {
			/* Shorter than the header claimed (clean EOF), or an I/O error that
			 * decoder_read reports via ferror(). */
			if (!ferror(a->f))
				a->total = a->pos;
			break;
		}
	}
	return done;
}

static bool aiff_seek(void *impl, uint64_t frame) {
	aiff_t *a = impl;
	if (frame > a->total)
		return false;
	if (fseeko(a->f, a->data_off + (off_t)(frame * ((uint64_t)a->channels * a->bytes)), SEEK_SET) != 0)
		return false;
	a->pos = frame;
	return true;
}

static void aiff_close(void *impl) {
	free(impl);
}

const struct decoder_ops dec_aiff_ops = {aiff_open, aiff_read, aiff_seek, aiff_close, NULL};
