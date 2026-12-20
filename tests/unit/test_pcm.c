#include "src/decoders/decoder.h"
#include "src/engine/output.h"
#include "src/engine/pcm.h"
#include "test.h"

#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static void test_pack16_is_exact_for_16bit_sources(void) {
	int32_t in[3] = {0x7fff << 16, -32768 * 65536, -1 * 65536};
	int16_t out[3];
	pcm_pack(in, out, 3, 16);
	CHECK(out[0] == 32767 && out[1] == -32768 && out[2] == -1);
}

static void test_pack24_keeps_sign_in_32bit_container(void) {
	int32_t in[2] = {0x7fffff << 8, (int32_t)0x80000000};
	int32_t out[2];
	pcm_pack(in, out, 2, 24);
	CHECK(out[0] == 0x7fffff && out[1] == (int32_t)0xff800000);
}

static void test_format_for_sources(void) {
	audio_format_t a = {48000, 2, 16, 0, false};
	audio_format_t b = {44100, 2, 24, 0, false};
	audio_format_t c = {48000, 2, 32, 0, false};
	audio_format_t d = {44100, 1, 16, 0, false};
	out_format_t o = output_format_for(&a);
	CHECK(o.rate == 48000 && o.channels == 2 && o.container_bits == 16);
	o = output_format_for(&b);
	CHECK(o.rate == 44100 && o.channels == 2 && o.container_bits == 24);
	o = output_format_for(&c);
	CHECK(o.rate == 48000 && o.channels == 2 && o.container_bits == 24);
	o = output_format_for(&d);
	CHECK(o.rate == 44100 && o.channels == 2 && o.container_bits == 16 && !o.dop);
	b.dop = true;
	o = output_format_for(&b);
	CHECK(o.rate == 44100 && o.container_bits == 24 && o.dop);
}

static void test_format_equal(void) {
	out_format_t a = {48000, 2, 16, false};
	out_format_t b = a;
	CHECK(out_format_equal(&a, &b));
	b.container_bits = 24;
	CHECK(!out_format_equal(&a, &b));
	b = a;
	b.rate = 44100;
	CHECK(!out_format_equal(&a, &b));
	b = a;
	b.channels = 1;
	CHECK(!out_format_equal(&a, &b));
	b = a;
	b.dop = true; /* DoP to PCM between tracks reopens */
	CHECK(!out_format_equal(&a, &b));
}

static void test_mono_to_stereo_duplicates(void) {
	int32_t in[3] = {1, 2, 3};
	int32_t out[6];
	int32_t want[6] = {1, 1, 2, 2, 3, 3};
	pcm_mono_to_stereo(in, out, 3);
	for (int i = 0; i < 6; i++) CHECK(out[i] == want[i]);
}

static void test_capture_records_frames_and_opens(void) {
	output_t *o = output_capture_create();
	out_format_t f1 = {48000, 2, 16, false};
	out_format_t f2 = {44100, 2, 24, false};
	int32_t buf[8] = {1, 2, 3, 4, 5, 6, 7, 8};
	size_t frames;
	int channels;

	CHECK(o->ops->open(o, &f1) == OUT_OK);
	CHECK(o->ops->write(o, buf, 4) == 4);
	CHECK(o->ops->delay(o) == 0);
	o->ops->close(o);
	CHECK(o->ops->open(o, &f2) == OUT_OK);
	CHECK(o->ops->write(o, buf, 2) == 2);

	const int32_t *got = output_capture_frames(o, &frames, &channels);
	CHECK(frames == 6 && channels == 2);
	CHECK(got[0] == 1 && got[7] == 8 && got[8] == 1 && got[11] == 4);
	CHECK(output_capture_opens(o) == 2);
	CHECK(output_capture_closes(o) == 1);
	CHECK(output_capture_format(o, 0).rate == 48000);
	CHECK(output_capture_format(o, 0).container_bits == 16);
	CHECK(output_capture_format(o, 1).rate == 44100);
	CHECK(output_capture_format(o, 1).container_bits == 24);
	o->ops->close(o);
	o->ops->destroy(o);
}

static void test_capture_write_when_closed_fails(void) {
	output_t *o = output_capture_create();
	int32_t buf[2] = {0, 0};
	CHECK(o->ops->write(o, buf, 1) == -1);
	o->ops->destroy(o);
}

static void test_capture_reject_bits(void) {
	output_t *o = output_capture_create();
	out_format_t f24 = {48000, 2, 24, false};
	out_format_t f16 = {48000, 2, 16, false};
	output_capture_reject_bits(o, 24);
	CHECK(o->ops->open(o, &f24) == OUT_EFORMAT);
	CHECK(output_capture_opens(o) == 0);
	CHECK(o->ops->open(o, &f16) == OUT_OK);
	CHECK(output_capture_opens(o) == 1);
	o->ops->close(o);
	/* DoP: taken (and reported) until refused */
	out_format_t dop = {176400, 2, 24, true}, pcm = {176400, 2, 24, false};
	output_t *d = output_capture_create();
	CHECK(d->ops->open(d, &dop) == OUT_OK && output_capture_format(d, 0).dop);
	output_capture_reject_dop(d, true);
	CHECK(d->ops->open(d, &dop) == OUT_EFORMAT);
	CHECK(d->ops->open(d, &pcm) == OUT_OK && !output_capture_format(d, 1).dop);
	d->ops->close(d);
	d->ops->destroy(d);
	o->ops->destroy(o);
}

static void test_capture_reject_rate_and_fail_device(void) {
	output_t *o = output_capture_create();
	out_format_t a = {44100, 2, 16, false};
	out_format_t b = {48000, 2, 16, false};
	out_format_t c = {96000, 2, 16, false};
	output_capture_reject_rate(o, 44100);
	output_capture_reject_rate(o, 96000); /* calls add up */
	CHECK(o->ops->open(o, &a) == OUT_EFORMAT);
	CHECK(o->ops->open(o, &c) == OUT_EFORMAT);
	CHECK(o->ops->open(o, &b) == OUT_OK);
	o->ops->close(o);
	output_capture_fail_device(o, true);
	CHECK(o->ops->open(o, &b) == OUT_EDEVICE);
	output_capture_fail_device(o, false);
	CHECK(o->ops->open(o, &b) == OUT_OK);
	CHECK(output_capture_opens(o) == 2);
	o->ops->close(o);
	o->ops->destroy(o);
}

struct writer {
	output_t *o;
	long result;
	int32_t buf[10];
};

static void *writer_main(void *arg) {
	struct writer *w = arg;
	w->result = w->o->ops->write(w->o, w->buf, 5);
	return NULL;
}

static void test_capture_gate_blocks_until_release(void) {
	output_t *o = output_capture_create();
	out_format_t f = {48000, 2, 16, false};
	struct writer w = {.o = o, .result = -2};
	size_t frames;
	int channels;
	pthread_t t;

	for (int i = 0; i < 10; i++) w.buf[i] = i + 1;
	CHECK(o->ops->open(o, &f) == OUT_OK);
	output_capture_set_gate(o, 3);
	CHECK(pthread_create(&t, NULL, writer_main, &w) == 0);

	/* The writer can deliver only 3 of its 5 frames, then parks on the gate. */
	CHECK(output_capture_wait_blocked(o, 1000));
	output_capture_frames(o, &frames, &channels);
	CHECK(frames == 3);
	CHECK(w.result == -2); /* still inside write */

	output_capture_release(o);
	pthread_join(t, NULL);
	CHECK(w.result == 5);
	const int32_t *got = output_capture_frames(o, &frames, &channels);
	CHECK(frames == 5);
	for (int i = 0; i < 10; i++) CHECK(got[i] == i + 1);

	/* After release, further writes pass straight through. */
	CHECK(o->ops->write(o, w.buf, 5) == 5);
	output_capture_frames(o, &frames, &channels);
	CHECK(frames == 10);
	o->ops->close(o);
	o->ops->destroy(o);
}

static void test_capture_wait_blocked_times_out_when_not_blocked(void) {
	output_t *o = output_capture_create();
	CHECK(!output_capture_wait_blocked(o, 20));
	o->ops->destroy(o);
}

static void test_pcm_quantize_unbiased(void) {
	enum { N = 100000 };
	static int32_t s[N];
	uint32_t rng = 1;
	for (int i = 0; i < N; i++) s[i] = (int32_t)(0.3 * 65536);
	pcm_quantize(s, N, 16, &rng);
	double sum = 0;
	for (int i = 0; i < N; i++) {
		CHECK((s[i] & 0xffff) == 0);
		sum += s[i] / 65536.0;
	}
	double mean = sum / N;
	CHECK(mean > 0.28 && mean < 0.32);
}

static void test_pcm_quantize_silence_bounded(void) {
	enum { N = 20000 };
	static int32_t s[N];
	uint32_t rng = 12345;
	pcm_quantize(s, N, 16, &rng);
	for (int i = 0; i < N; i++)
		CHECK(s[i] == 0 || s[i] == 65536 || s[i] == -65536);
}

static void test_pcm_quantize_saturates(void) {
	int32_t s[64];
	uint32_t rng = 7;
	for (int i = 0; i < 64; i += 2) { s[i] = INT32_MAX; s[i + 1] = INT32_MIN; }
	pcm_quantize(s, 64, 16, &rng);
	for (int i = 0; i < 64; i += 2) {
		/* Dither may land one LSB inside the rail, never wrap past it. */
		CHECK(s[i] >= 0x7ffe0000 && (s[i] & 0xffff) == 0);
		CHECK(s[i + 1] <= INT32_MIN + 65536 && (s[i + 1] & 0xffff) == 0);
	}
	for (int i = 0; i < 64; i += 2) { s[i] = INT32_MAX; s[i + 1] = INT32_MIN; }
	pcm_quantize(s, 64, 24, &rng);
	for (int i = 0; i < 64; i += 2) {
		CHECK(s[i] >= 0x7ffffe00 && (s[i] & 0xff) == 0);
		CHECK(s[i + 1] <= INT32_MIN + 256 && (s[i + 1] & 0xff) == 0);
	}
}

static void test_pcm_quantize_24(void) {
	enum { N = 5000 };
	static int32_t s[N];
	uint32_t rng = 99;
	for (int i = 0; i < N; i++) s[i] = (int32_t)(i * 4001 - 9000000);
	pcm_quantize(s, N, 24, &rng);
	for (int i = 0; i < N; i++) {
		CHECK((s[i] & 0xff) == 0);
		CHECK(abs(s[i] / 256 - (i * 4001 - 9000000) / 256) <= 2);
	}
}

/* pcm_quantize as first written, in 64-bit arithmetic: the definition its
 * 32-bit form must match to the bit. */
static void quantize_64(int32_t *s, long samples, int container_bits, uint32_t *rng) {
	int shift = 32 - container_bits;
	int64_t lsb = (int64_t)1 << shift;
	int64_t max = ((int64_t)1 << (container_bits - 1)) - 1, min = -max - 1;
	uint32_t x = *rng ? *rng : 0x9e3779b9u;
	for (long i = 0; i < samples; i++) {
		x ^= x << 13; x ^= x >> 17; x ^= x << 5;
		uint32_t r1 = x;
		x ^= x << 13; x ^= x >> 17; x ^= x << 5;
		int64_t noise = ((int64_t)r1 + (int64_t)x - ((int64_t)1 << 32)) * lsb >> 32;
		int64_t q = (s[i] + noise + lsb / 2) >> shift;
		if (q > max) q = max;
		if (q < min) q = min;
		s[i] = (int32_t)(q * lsb);
	}
	*rng = x;
}

/* Over random samples and states, the rails and every value next to a
 * container step or a rail, at both containers and a few others (zero rng state
 * included). */
static void test_pcm_quantize_matches_64bit(void) {
	enum { N = 4096 };
	static int32_t a[N], b[N];
	static const int bits[] = {16, 24, 8, 20, 32};
	uint32_t seed = 0x1234567u;
	for (int round = 0; round < 2000; round++) {
		int c = bits[round % 5];
		for (int i = 0; i < N; i++) {
			seed ^= seed << 13, seed ^= seed >> 17, seed ^= seed << 5;
			int32_t v = (int32_t)seed;
			switch (seed >> 29) {
			case 0: v = INT32_MAX - (int32_t)(seed & 0x1ffff); break;
			case 1: v = INT32_MIN + (int32_t)(seed & 0x1ffff); break;
			case 2: v = (int32_t)(seed & 0xffff0000u) + (int32_t)(seed % 3) - 1; break;
			case 3: v = (int32_t)(seed & 0xffffff00u) + (int32_t)(seed % 3) - 1; break;
			default: break;
			}
			a[i] = b[i] = v;
		}
		uint32_t ra = round % 17 ? seed : 0, rb = ra;
		quantize_64(a, N, c, &ra);
		pcm_quantize(b, N, c, &rb);
		CHECK(ra == rb);
		CHECK(memcmp(a, b, sizeof a) == 0);
	}
}

void run_pcm_tests(void) {
	RUN(test_pack16_is_exact_for_16bit_sources);
	RUN(test_pack24_keeps_sign_in_32bit_container);
	RUN(test_format_for_sources);
	RUN(test_format_equal);
	RUN(test_mono_to_stereo_duplicates);
	RUN(test_capture_records_frames_and_opens);
	RUN(test_capture_write_when_closed_fails);
	RUN(test_capture_reject_bits);
	RUN(test_capture_reject_rate_and_fail_device);
	RUN(test_capture_gate_blocks_until_release);
	RUN(test_capture_wait_blocked_times_out_when_not_blocked);
	RUN(test_pcm_quantize_unbiased);
	RUN(test_pcm_quantize_silence_bounded);
	RUN(test_pcm_quantize_saturates);
	RUN(test_pcm_quantize_24);
	RUN(test_pcm_quantize_matches_64bit);
}
