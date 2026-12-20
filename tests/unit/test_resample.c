#include "src/engine/resample.h"
#include "test.h"

#include <math.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#define FS 2147483648.0 /* full scale of a left-justified int32 sample */

static const int factors[] = {2, 3, 4, 6};

/* Runs `in` through a fresh resampler in calls of the given sizes (cycled),
 * then flushes. Returns the output (malloc'd) and its length in *frames. */
static int32_t *run(int factor, int ch, const int32_t *in, long n, const long *sizes, int nsizes, long *frames) {
	resampler_t *r = resampler_create(factor, ch);
	CHECK(r != NULL);
	if (!r) return NULL;
	long cap = n * factor;
	int32_t *out = calloc((size_t)cap * (size_t)ch, sizeof *out);
	long done = 0, w = 0;
	for (int i = 0; done < n; i++) {
		long k = sizes[i % nsizes];
		if (k > n - done) k = n - done;
		long got = resampler_process(r, in + done * ch, k, out + w * ch, cap - w);
		CHECK(got >= 0);
		if (got < 0) break;
		w += got;
		done += k;
	}
	long tail = resampler_flush(r, out + w * ch, cap - w);
	CHECK(tail == (long)RESAMPLER_LOOKAHEAD * factor);
	w += tail > 0 ? tail : 0;
	resampler_destroy(r);
	*frames = w;
	return out;
}

static int32_t sample(double v) { /* v in [-1, 1) -> 24-bit, left-justified */
	return (int32_t)lrint(v * 8388607.0) * 256;
}

/* A constant comes out the same to the bit once the window holds only real input, and
 * the length is exactly input x factor (the flush supplies the held tail). */
static void test_resample_dc_and_length(void) {
	enum { N = 1000 };
	static int32_t in[N * 2];
	for (int i = 0; i < N; i++) {
		in[2 * i] = 0x40000000;
		in[2 * i + 1] = -0x20000000;
	}
	for (size_t f = 0; f < sizeof factors / sizeof *factors; f++) {
		int L = factors[f];
		resampler_t *r = resampler_create(L, 2);
		CHECK(r != NULL);
		if (!r) continue;
		CHECK(resampler_factor(r) == L);
		static int32_t out[N * 2 * 6];
		/* Priming: nothing comes out until RESAMPLER_LOOKAHEAD frames are in. */
		CHECK(resampler_process(r, in, 10, out, 10L * L) == 0);
		CHECK(resampler_pending(r) == 10);
		long w = resampler_process(r, in, 20, out, 20L * L);
		CHECK(w == (long)(30 - RESAMPLER_LOOKAHEAD) * L);
		CHECK(resampler_pending(r) == RESAMPLER_LOOKAHEAD);
		/* Primed: exactly in x factor per call. */
		long w2 = resampler_process(r, in, N - 30, out + w * 2, (long)(N * 6) - w);
		CHECK(w2 == (long)(N - 30) * L);
		w += w2;
		/* A short buffer is refused, not overrun. */
		CHECK(resampler_process(r, in, 2, out, 2L * L - 1) == -1);
		long t = resampler_flush(r, out + w * 2, (long)(N * 6) - w);
		CHECK(t == (long)RESAMPLER_LOOKAHEAD * L);
		w += t;
		CHECK(w == (long)N * L);
		CHECK(resampler_pending(r) == 0);
		bool flat = true;
		for (long k = RESAMPLER_LOOKBEHIND; k < N - RESAMPLER_LOOKAHEAD; k++)
			for (int p = 0; p < L; p++) {
				const int32_t *o = out + (k * L + p) * 2;
				if (o[0] != 0x40000000 || o[1] != -0x20000000) flat = false;
			}
		CHECK(flat);
		resampler_destroy(r);
	}
	CHECK(resampler_create(5, 2) == NULL);
	CHECK(resampler_create(2, 3) == NULL);
}

/* The output is independent of how the input is split, and a reset starts a
 * stream afresh. */
static void test_resample_chunking_is_exact(void) {
	enum { N = 5000 };
	static int32_t in[N * 2];
	uint32_t s = 1;
	for (int i = 0; i < N * 2; i++) {
		s = s * 1664525u + 1013904223u;
		in[i] = (int32_t)(s & 0xffffff00u) / 2;
	}
	for (size_t f = 0; f < sizeof factors / sizeof *factors; f++) {
		int L = factors[f];
		long whole_n, cut_n;
		const long one[] = {N};
		const long odd[] = {1, 7, 23, 24, 25, 4096, 3};
		int32_t *whole = run(L, 2, in, N, one, 1, &whole_n);
		int32_t *cut = run(L, 2, in, N, odd, 7, &cut_n);
		CHECK(whole_n == (long)N * L && cut_n == whole_n);
		if (whole && cut && cut_n == whole_n)
			CHECK(memcmp(whole, cut, (size_t)whole_n * 2 * sizeof *whole) == 0);
		free(whole);
		free(cut);
	}
	/* Mono works the same. */
	resampler_t *r = resampler_create(2, 1);
	CHECK(r != NULL);
	if (r) {
		int32_t out[200];
		CHECK(resampler_process(r, in, 100, out, 200) == (100 - RESAMPLER_LOOKAHEAD) * 2);
		resampler_reset(r);
		CHECK(resampler_pending(r) == 0);
		CHECK(resampler_process(r, in, 10, out, 20) == 0);
		resampler_destroy(r);
	}
}

/* 1 kHz at 22050 Hz, doubled: matches the analytic sine at 44100 Hz. Output
 * frame m is the input at time m / 2 (no delay). */
static void test_resample_sine_passband(void) {
	enum { N = 22050 };
	static int32_t in[N * 2];
	const double a = 0.5, w = 2 * M_PI * 1000.0 / 22050.0;
	for (int i = 0; i < N; i++) {
		in[2 * i] = sample(a * sin(w * i));
		in[2 * i + 1] = sample(a * cos(w * i));
	}
	const long sizes[] = {4096};
	long n;
	int32_t *out = run(2, 2, in, N, sizes, 1, &n);
	CHECK(n == 2L * N);
	if (!out) return;
	double err = 0;
	long cnt = 0;
	for (long m = 200; m < 2L * N - 200; m++) {
		double t = m / 2.0;
		double el = out[2 * m] / FS - a * sin(w * t), er = out[2 * m + 1] / FS - a * cos(w * t);
		err += el * el + er * er;
		cnt += 2;
	}
	double rms = sqrt(err / (double)cnt);
	CHECK(rms < 1e-3);
	free(out);
}

/* Amplitude of frequency f (Hz) in channel 0 of x (n frames at rate fs, 2
 * channels), with a 4-term Blackman-Harris window (sidelobes below -92 dB). */
static double tone_amplitude(const int32_t *x, long n, double fs, double f) {
	double re = 0, im = 0, sw = 0;
	for (long i = 0; i < n; i++) {
		double ph = 2 * M_PI * i / (double)(n - 1);
		double win = 0.35875 - 0.48829 * cos(ph) + 0.14128 * cos(2 * ph) - 0.01168 * cos(3 * ph);
		double v = x[2 * i] / FS * win;
		re += v * cos(2 * M_PI * f * i / fs);
		im -= v * sin(2 * M_PI * f * i / fs);
		sw += win;
	}
	return 2 * sqrt(re * re + im * im) / sw;
}

/* A 10 kHz tone at 22050 Hz: the image the upsampler must remove lies at
 * 22050 - 10000 = 12050 Hz (the only one below 22050 Hz at x2). At x4 (88200
 * Hz) the images are at 12050, 32050 and 34100 Hz. Each must be under -60 dB
 * against the tone's input amplitude. */
static void test_resample_rejects_image(void) {
	enum { N = 16384 };
	static int32_t in[N * 2];
	const double a = 0.5;
	for (int i = 0; i < N; i++) in[2 * i] = in[2 * i + 1] = sample(a * sin(2 * M_PI * 10000.0 * i / 22050.0));
	const long sizes[] = {4096};
	struct { int factor; double image; } cases[] = {{2, 12050}, {4, 12050}, {4, 32050}, {4, 34100}};
	for (size_t c = 0; c < sizeof cases / sizeof *cases; c++) {
		int L = cases[c].factor;
		long n;
		int32_t *out = run(L, 2, in, N, sizes, 1, &n);
		if (!out) continue;
		long seg = 8192L * L; /* the middle, well clear of the edges */
		const int32_t *mid = out + (n / 2 - seg / 2) * 2;
		double fs = 22050.0 * L;
		double tone = tone_amplitude(mid, seg, fs, 10000), image = tone_amplitude(mid, seg, fs, cases[c].image);
		CHECK(image / a < 1e-3);
		CHECK(tone / a > 0.1); /* at the band edge, but passed */
		free(out);
	}
}

/* Rails: a constant at either stays there, and one in the signs of a phase's
 * taps, the loudest output there is, saturates on its own side. */
static void test_resample_rails(void) {
	enum { N = 200 };
	static int32_t in[N * 2], out[N * 2 * 6];
	for (size_t f = 0; f < sizeof factors / sizeof *factors; f++) {
		const int L = factors[f];
		resampler_t *r = resampler_create(L, 2);
		CHECK(r != NULL);
		if (!r) continue;
		for (int i = 0; i < N; i++) in[2 * i] = INT32_MAX, in[2 * i + 1] = INT32_MIN;
		long w = resampler_process(r, in, N, out, (long)N * L), off = 0;
		for (long i = 2L * RESAMPLER_LOOKBEHIND * L; i < 2 * w; i += 2) off += out[i] != INT32_MAX || out[i + 1] != INT32_MIN;
		CHECK(off == 0);
		/* Half way between two inputs the taps alternate in sign either
		 * side of the middle pair. */
		resampler_reset(r);
		for (int i = 0; i < N; i++) {
			int d = i < 100 ? 99 - i : i - 100; /* 0 for the pair around 99.5 */
			in[2 * i] = d % 2 ? INT32_MIN : INT32_MAX, in[2 * i + 1] = d % 2 ? INT32_MAX : INT32_MIN;
		}
		resampler_process(r, in, N, out, (long)N * L);
		if (L % 2 == 0) CHECK(out[2 * (99 * L + L / 2)] == INT32_MAX && out[2 * (99 * L + L / 2) + 1] == INT32_MIN);
		resampler_destroy(r);
	}
}

void run_resample_tests(void) {
	RUN(test_resample_dc_and_length);
	RUN(test_resample_chunking_is_exact);
	RUN(test_resample_sine_passband);
	RUN(test_resample_rejects_image);
	RUN(test_resample_rails);
}
