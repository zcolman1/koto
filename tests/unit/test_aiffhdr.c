/* AIFF headers as the world writes them (the chunks in either order, sizes that lie), and those to refuse with a
 * reason; the sound of whole files is test_decoders.c's. */
#include "src/decoders/decoder.h"
#include "tests/unit/test.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static uint8_t a[512];
static size_t an;

static void put(const void *p, size_t n) {
	memcpy(a + an, p, n);
	an += n;
}

static void be(uint32_t v, int bytes) {
	while (bytes-- > 0) a[an++] = (uint8_t)(v >> 8 * bytes);
}

static void chunk(const char *id, uint32_t size) {
	put(id, 4);
	be(size, 4);
}

static void start(const char *form) {
	an = 0;
	chunk("FORM", 0);
	put(form, 4);
}

/* COMM at 44.1 kHz (an 80-bit float); kind: AIFC's compression, NULL for AIFF. */
static void comm(unsigned channels, uint32_t frames, unsigned bits, const char *kind) {
	chunk("COMM", kind ? 22 : 18);
	be(channels, 2), be(frames, 4), be(bits, 2);
	put("\x40\x0E\xAC\x44\0\0\0\0\0\0", 10);
	if (kind) put(kind, 4);
}

/* Two stereo 16-bit frames, 1, 2, 3, 4, after offset bytes of filler. */
static void ssnd(uint32_t size, uint32_t offset) {
	chunk("SSND", size);
	be(offset, 4), be(0, 4);
	for (uint32_t i = 0; i < offset; i++) a[an++] = 0xEE;
	for (unsigned v = 1; v <= 4; v++) be(v, 2);
}

/* What was put together, opened from a file; NULL with err's reason. */
static decoder_t *opened(audio_format_t *f, char *err, size_t n) {
	char path[] = "/tmp/r1aiffhdr-XXXXXX.aiff";
	int fd = mkstemps(path, 5);
	CHECK(fd >= 0 && write(fd, a, an) == (ssize_t)an);
	close(fd);
	err[0] = '\0';
	decoder_t *d = decoder_open(path, f, err, n);
	unlink(path);
	return d;
}

/* It opens as 44.1/16 stereo and its sound is the first frames of the two and no more. */
static bool plays(long frames) {
	audio_format_t f;
	char err[128];
	decoder_t *d = opened(&f, err, sizeof err);
	if (!d) return false;
	int32_t s[16] = {0};
	bool ok = f.rate == 44100 && f.channels == 2 && f.bits == 16 && f.total_frames == (uint64_t)frames;
	ok = decoder_read(d, s, 8) == frames && ok;
	for (int i = 0; i < 2 * frames; i++) ok = ok && s[i] == (i + 1) * 65536;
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

static void test_aiffhdr_chunks(void) {
	start("AIFF"), comm(2, 2, 16, NULL), ssnd(16, 0);
	CHECK(plays(2));
	start("AIFF"), ssnd(16, 0), comm(2, 2, 16, NULL); /* the sound first */
	CHECK(plays(2));
	start("AIFF"), chunk("NAME", 3), put("abc", 4), comm(2, 2, 16, NULL), ssnd(16, 0); /* an odd chunk's pad byte */
	CHECK(plays(2));
	start("AIFF"), comm(2, 2, 16, NULL), ssnd(22, 6); /* the sound starts further on */
	CHECK(plays(2));
	start("AIFC"), comm(2, 2, 16, "NONE"), ssnd(16, 0);
	CHECK(plays(2));
}

static void test_aiffhdr_sizes(void) {
	start("AIFF"), comm(2, 0, 16, NULL), ssnd(0xFFFFFFFF, 0); /* written to a pipe: what is there plays */
	CHECK(plays(2));
	start("AIFF"), comm(2, 1, 16, NULL), ssnd(16, 0); /* COMM's count is the sound's */
	CHECK(plays(1));
	start("AIFF"), comm(2, 99, 16, NULL), ssnd(16, 0);
	CHECK(plays(2));
}

static void test_aiffhdr_refused(void) {
	start("AIFC"), comm(2, 2, 16, "ulaw"), ssnd(16, 0);
	CHECK(refused("unsupported AIFF compression"));
	start("AIFF"), comm(2, 2, 12, NULL), ssnd(16, 0);
	CHECK(refused("unsupported AIFF bit depth"));
	start("AIFF"), comm(0, 2, 16, NULL), ssnd(16, 0);
	CHECK(refused("bad AIFF COMM chunk"));
	start("AIFF"), comm(2, 2, 16, NULL);
	CHECK(refused("AIFF has no SSND chunk"));
	start("AIFF"), ssnd(16, 0);
	CHECK(refused("AIFF has no COMM chunk"));
	start("AIFF"), comm(2, 2, 16, NULL), ssnd(16, 0);
	for (size_t n = 12; n < 54; n++) { /* a header cut anywhere */
		an = n;
		CHECK(refused("AIFF"));
	}
}

void run_aiffhdr_tests(void) {
	RUN(test_aiffhdr_chunks);
	RUN(test_aiffhdr_sizes);
	RUN(test_aiffhdr_refused);
}
