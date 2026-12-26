/* WAV headers as the world writes them (odd chunks, sizes that lie), and those to refuse with a reason; the sound of
 * whole files is test_decoders.c's. */
#include "src/decoders/decoder.h"
#include "tests/unit/test.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static uint8_t w[512];
static size_t wn;

static void put(const void *p, size_t n) {
	memcpy(w + wn, p, n);
	wn += n;
}

static void le(uint32_t v, int bytes) {
	for (; bytes > 0; bytes--, v >>= 8) w[wn++] = (uint8_t)v;
}

static void chunk(const char *id, uint32_t size) {
	put(id, 4);
	le(size, 4);
}

static void start(void) {
	wn = 0;
	chunk("RIFF", 0);
	put("WAVE", 4);
}

/* A fmt chunk of size bytes: PCM's 16, and zeros past them. */
static void fmt_chunk(uint32_t size, unsigned tag, unsigned channels, uint32_t rate, unsigned bits) {
	chunk("fmt ", size);
	le(tag, 2), le(channels, 2), le(rate, 4), le(rate * channels * bits / 8, 4), le(channels * bits / 8, 2), le(bits, 2);
	for (uint32_t i = 16; i < size + (size & 1); i++) w[wn++] = 0;
}

/* Two stereo 16-bit frames: 1, 2, 3, 4. */
static void data_chunk(uint32_t size) {
	chunk("data", size);
	for (unsigned v = 1; v <= 4; v++) le(v, 2);
}

/* What was put together, opened from a file; NULL with err's reason. */
static decoder_t *opened(audio_format_t *f, char *err, size_t n) {
	char path[] = "/tmp/r1wavhdr-XXXXXX.wav";
	int fd = mkstemps(path, 4);
	CHECK(fd >= 0 && write(fd, w, wn) == (ssize_t)wn);
	close(fd);
	err[0] = '\0';
	decoder_t *d = decoder_open(path, f, err, n);
	unlink(path);
	return d;
}

/* It opens as 44.1/16 stereo and its sound is the two frames and no more. */
static bool plays(void) {
	audio_format_t f;
	char err[128];
	decoder_t *d = opened(&f, err, sizeof err);
	if (!d) return false;
	int32_t s[16] = {0};
	bool ok = f.rate == 44100 && f.channels == 2 && f.bits == 16 && f.total_frames == 2;
	ok = decoder_read(d, s, 8) == 2 && ok;
	for (int i = 0; i < 4; i++) ok = ok && s[i] == (i + 1) * 65536;
	ok = decoder_read(d, s, 8) == 0 && ok;
	decoder_close(d);
	return ok;
}

static bool refused(const char *why) {
	audio_format_t f;
	char err[128];
	decoder_t *d = opened(&f, err, sizeof err);
	if (d) decoder_close(d);
	return !d && strstr(err, why);
}

static void test_wavhdr_chunks(void) {
	start(), fmt_chunk(16, 1, 2, 44100, 16), data_chunk(8);
	CHECK(plays());
	start(), chunk("LIST", 3), put("abc", 4); /* an odd chunk's pad byte */
	fmt_chunk(18, 1, 2, 44100, 16), chunk("fact", 4), le(2, 4), data_chunk(8);
	CHECK(plays());
	start(), fmt_chunk(17, 1, 2, 44100, 16), data_chunk(8);
	CHECK(plays());
	start(), fmt_chunk(60, 1, 2, 44100, 16), data_chunk(8);
	CHECK(plays());
	start(), fmt_chunk(16, 1, 2, 44100, 16), data_chunk(8), chunk("LIST", 4), put("tags", 4); /* tags are not sound */
	CHECK(plays());
}

/* A recorder that was cut off, or a stream, says more than there is: what is there plays. */
static void test_wavhdr_data_size(void) {
	start(), fmt_chunk(16, 1, 2, 44100, 16), data_chunk(0xFFFFFFFF);
	CHECK(plays());
	start(), fmt_chunk(16, 1, 2, 44100, 16), data_chunk(12), le(9, 2); /* and half a frame */
	CHECK(plays());
}

/* WAVE_FORMAT_EXTENSIBLE, with 24 bits of sound in 32. */
static void extensible(unsigned valid, unsigned sub, uint8_t tail) {
	start(), fmt_chunk(16, 0xFFFE, 2, 48000, 32);
	w[16] = 40;
	le(22, 2), le(valid, 2), le(3, 4), le(sub, 2);
	put("\0\0\0\0\x10\0\x80\0\0\xAA\0\x38\x9B", 13), le(tail, 1);
	chunk("data", 8), le(0x12345600, 4), le(0xFFFFFF00, 4);
}

static void test_wavhdr_extensible(void) {
	audio_format_t f;
	char err[128];
	int32_t s[4] = {0};
	extensible(24, 1, 0x71);
	decoder_t *d = opened(&f, err, sizeof err);
	CHECK(d && f.bits == 24 && f.rate == 48000 && f.total_frames == 1);
	if (d) {
		CHECK(decoder_read(d, s, 2) == 1 && s[0] == 0x12345600 && s[1] == -256);
		decoder_close(d);
	}
	extensible(0, 1, 0x71); /* not said: the container's */
	d = opened(&f, err, sizeof err);
	CHECK(d && f.bits == 32);
	if (d) decoder_close(d);
	extensible(32, 3, 0x71); /* floating point */
	CHECK(refused("unsupported WAV encoding"));
	extensible(24, 1, 0x72); /* no PCM GUID */
	CHECK(refused("unsupported WAV encoding"));
}

static void test_wavhdr_refused(void) {
	start(), fmt_chunk(16, 3, 2, 44100, 32), data_chunk(8);
	CHECK(refused("unsupported WAV encoding"));
	start(), fmt_chunk(16, 1, 2, 44100, 8), data_chunk(8);
	CHECK(refused("unsupported WAV bit depth"));
	start(), fmt_chunk(16, 1, 0, 44100, 16), data_chunk(8);
	CHECK(refused("bad WAV fmt chunk"));
	start(), fmt_chunk(16, 1, 9, 44100, 16), data_chunk(8);
	CHECK(refused("bad WAV fmt chunk"));
	start(), fmt_chunk(16, 1, 2, 0, 16), data_chunk(8);
	CHECK(refused("bad WAV fmt chunk"));
	start(), chunk("fmt ", 14), wn += 14, data_chunk(8);
	CHECK(refused("bad WAV fmt chunk"));
	start(), data_chunk(8), fmt_chunk(16, 1, 2, 44100, 16);
	CHECK(refused("WAV data before fmt chunk"));
	start(), fmt_chunk(16, 1, 2, 44100, 16);
	CHECK(refused("WAV has no data chunk"));
	start();
	CHECK(refused("WAV has no fmt chunk"));
	start(), fmt_chunk(16, 1, 2, 44100, 16), chunk("LIST", 0xFFFFFFFF), data_chunk(8); /* past the end */
	CHECK(refused("WAV has no data chunk"));
	/* a header cut anywhere is refused, never read past */
	start(), fmt_chunk(16, 1, 2, 44100, 16), data_chunk(8);
	for (size_t n = 12; n < 44; n++) {
		wn = n;
		CHECK(refused("WAV"));
	}
}

void run_wavhdr_tests(void) {
	RUN(test_wavhdr_chunks);
	RUN(test_wavhdr_data_size);
	RUN(test_wavhdr_extensible);
	RUN(test_wavhdr_refused);
}
