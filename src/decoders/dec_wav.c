#include "src/decoders/decoder_priv.h"

#include <stdlib.h>
#include <string.h>

/* WAVs can pass 2 GiB: the build must define _FILE_OFFSET_BITS=64. */
_Static_assert(sizeof(off_t) >= 8, "build needs -D_FILE_OFFSET_BITS=64");

#define WAV_CHUNK_FRAMES 1024
#define WAV_MAX_CHANNELS 8

typedef struct {
	FILE *f;
	unsigned channels;
	unsigned bytes; /* per sample: 2, 3 or 4 */
	uint64_t total; /* frames */
	uint64_t pos;   /* next frame */
	off_t data_off;
} wav_t;

static uint32_t rd32(const uint8_t *p) {
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint16_t rd16(const uint8_t *p) {
	return (uint16_t)(p[0] | p[1] << 8);
}

/* PCM subformat GUID tail (after the 2-byte format code): 00 00 00 00 10 00 80 00 00 AA 00 38 9B 71 */
static const uint8_t pcm_guid_tail[14] = {0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x80,
										  0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71};

static void *wav_open(FILE *f, audio_format_t *fmt, bool live, char *err, size_t errlen) {
	(void)live;
	uint8_t hdr[12];
	if (fread(hdr, 1, 12, f) != 12 || memcmp(hdr, "RIFF", 4) || memcmp(hdr + 8, "WAVE", 4)) {
		decoder_set_err(err, errlen, "not a WAV file");
		return NULL;
	}
	bool have_fmt = false;
	unsigned channels = 0, bits = 0, depth = 0; /* bits: the container's; depth: the bits that carry the sound */
	uint32_t rate = 0;
	for (;;) {
		uint8_t ch[8];
		if (fread(ch, 1, 8, f) != 8) {
			decoder_set_err(err, errlen, have_fmt ? "WAV has no data chunk" : "WAV has no fmt chunk");
			return NULL;
		}
		uint32_t size = rd32(ch + 4);
		if (!memcmp(ch, "fmt ", 4)) {
			uint8_t b[40];
			if (size < 16 || fread(b, 1, size < sizeof b ? size : sizeof b, f) != (size < sizeof b ? size : sizeof b)) {
				decoder_set_err(err, errlen, "bad WAV fmt chunk");
				return NULL;
			}
			if (size > sizeof b && fseeko(f, (off_t)(size - sizeof b), SEEK_CUR) != 0) {
				decoder_set_err(err, errlen, "bad WAV fmt chunk");
				return NULL;
			}
			unsigned tag = rd16(b);
			channels = rd16(b + 2);
			rate = rd32(b + 4);
			bits = depth = rd16(b + 14);
			if (tag == 0xFFFE) {
				if (size < 40 || rd16(b + 16) < 22 || memcmp(b + 26, pcm_guid_tail, 14) != 0 || rd16(b + 24) != 1) {
					decoder_set_err(err, errlen, "unsupported WAV encoding");
					return NULL;
				}
				/* wValidBitsPerSample: 24 bits in a 32-bit word are 24-bit sound (bit-perfect, not dithered). */
				unsigned valid = rd16(b + 18);
				if (valid >= 1 && valid < bits) depth = valid;
			} else if (tag != 1) {
				decoder_set_err(err, errlen, "unsupported WAV encoding");
				return NULL;
			}
			if (bits != 16 && bits != 24 && bits != 32) {
				decoder_set_err(err, errlen, "unsupported WAV bit depth");
				return NULL;
			}
			if (channels < 1 || channels > WAV_MAX_CHANNELS || rate == 0) {
				decoder_set_err(err, errlen, "bad WAV fmt chunk");
				return NULL;
			}
			have_fmt = true;
			if (size & 1)
				fseeko(f, 1, SEEK_CUR);
		} else if (!memcmp(ch, "data", 4)) {
			if (!have_fmt) {
				decoder_set_err(err, errlen, "WAV data before fmt chunk");
				return NULL;
			}
			wav_t *w = calloc(1, sizeof *w);
			if (!w) {
				decoder_set_err(err, errlen, "out of memory");
				return NULL;
			}
			w->f = f;
			w->channels = channels;
			w->bytes = bits / 8;
			w->data_off = ftello(f);
			uint64_t avail = size;
			/* Streamed or truncated files: clamp the declared size to the file. */
			if (fseeko(f, 0, SEEK_END) == 0) {
				off_t end = ftello(f);
				if (end >= w->data_off && (uint64_t)(end - w->data_off) < avail)
					avail = (uint64_t)(end - w->data_off);
				if (fseeko(f, w->data_off, SEEK_SET) != 0) {
					decoder_set_err(err, errlen, "cannot seek WAV file");
					free(w);
					return NULL;
				}
			}
			w->total = avail / ((uint64_t)channels * w->bytes);
			fmt->rate = rate;
			fmt->channels = (uint8_t)channels;
			fmt->bits = (uint8_t)depth;
			fmt->total_frames = w->total;
			return w;
		} else {
			if (fseeko(f, (off_t)((uint64_t)size + (size & 1)), SEEK_CUR) != 0) {
				decoder_set_err(err, errlen, "truncated WAV file");
				return NULL;
			}
		}
	}
}

static long wav_read(void *impl, int32_t *out, long frames) {
	wav_t *w = impl;
	if (w->pos >= w->total)
		return 0;
	if ((uint64_t)frames > w->total - w->pos)
		frames = (long)(w->total - w->pos);
	uint8_t raw[WAV_CHUNK_FRAMES * WAV_MAX_CHANNELS * 4];
	unsigned fsz = w->channels * w->bytes;
	long done = 0;
	while (done < frames) {
		long want = frames - done;
		if (want > WAV_CHUNK_FRAMES)
			want = WAV_CHUNK_FRAMES;
		size_t got = fread(raw, fsz, (size_t)want, w->f);
		size_t ns = got * w->channels;
		const uint8_t *p = raw;
		int32_t *o = out + done * w->channels;
		for (size_t i = 0; i < ns; i++, p += w->bytes) {
			uint32_t v;
			if (w->bytes == 2)
				v = (uint32_t)p[0] << 16 | (uint32_t)p[1] << 24;
			else if (w->bytes == 3)
				v = (uint32_t)p[0] << 8 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 24;
			else
				v = rd32(p);
			o[i] = (int32_t)v;
		}
		done += (long)got;
		w->pos += got;
		if ((long)got < want) {
			/* Shorter than the header claimed (clean EOF), or an I/O error that
			 * decoder_read reports via ferror(). */
			if (!ferror(w->f))
				w->total = w->pos;
			break;
		}
	}
	return done;
}

static bool wav_seek(void *impl, uint64_t frame) {
	wav_t *w = impl;
	if (frame > w->total)
		return false;
	if (fseeko(w->f, w->data_off + (off_t)(frame * ((uint64_t)w->channels * w->bytes)), SEEK_SET) != 0)
		return false;
	w->pos = frame;
	return true;
}

static void wav_close(void *impl) {
	free(impl);
}

const struct decoder_ops dec_wav_ops = {wav_open, wav_read, wav_seek, wav_close, NULL};
