#include "src/engine/ambient.h"
#include "test.h"

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define FS 2147483648.0 /* full scale of a left-justified int32 sample */

static const amb_kind_t COLOURS[] = {AMB_WHITE, AMB_PINK, AMB_BROWN};
static const char *const NAMES[] = {"white", "pink", "brown"};

/* Renders frames of a fresh generator after settle frames (malloc'd). */
static int32_t *noise(amb_kind_t kind, uint32_t rate, long settle, long frames) {
	amb_noise_t g;
	amb_noise_init(&g, kind, rate, 12345);
	int32_t *buf = malloc((size_t)(settle > frames ? settle : frames) * 2 * sizeof *buf);
	if (settle) amb_noise_render(&g, buf, settle);
	amb_noise_render(&g, buf, frames);
	return buf;
}

/* In place, n a power of two. */
static void fft(double *re, double *im, long n) {
	for (long i = 1, j = 0; i < n; i++) {
		long bit = n >> 1;
		for (; j & bit; bit >>= 1) j ^= bit;
		j ^= bit;
		if (i < j) {
			double t = re[i]; re[i] = re[j]; re[j] = t;
			t = im[i]; im[i] = im[j]; im[j] = t;
		}
	}
	for (long len = 2; len <= n; len <<= 1) {
		double a = -2 * M_PI / len;
		for (long i = 0; i < n; i += len)
			for (long k = 0; k < len / 2; k++) {
				double wr = cos(a * k), wi = sin(a * k);
				double *ur = &re[i + k], *ui = &im[i + k], *vr = &re[i + k + len / 2], *vi = &im[i + k + len / 2];
				double xr = *vr * wr - *vi * wi, xi = *vr * wi + *vi * wr;
				*vr = *ur - xr, *vi = *ui - xi;
				*ur += xr, *ui += xi;
			}
	}
}

/* BS.1770's K-weighting at rate: the high shelf, then the RLB high-pass, as
 * two biquads (b0 b1 b2 a1 a2) from the standard's analogue prototypes (the
 * derivation libebur128 uses; at 48000 they are the published values). */
static void k_weighting(double rate, double shelf[5], double hp[5]) {
	double f0 = 1681.974450955533, g = 3.999843853973347, q = 0.7071752369554196;
	double k = tan(M_PI * f0 / rate), vh = pow(10, g / 20), vb = pow(vh, 0.4996667741545416);
	double a0 = 1 + k / q + k * k;
	shelf[0] = (vh + vb * k / q + k * k) / a0;
	shelf[1] = 2 * (k * k - vh) / a0;
	shelf[2] = (vh - vb * k / q + k * k) / a0;
	shelf[3] = 2 * (k * k - 1) / a0;
	shelf[4] = (1 - k / q + k * k) / a0;
	f0 = 38.13547087602444, q = 0.5003270373238773;
	k = tan(M_PI * f0 / rate);
	a0 = 1 + k / q + k * k;
	hp[0] = 1, hp[1] = -2, hp[2] = 1;
	hp[3] = 2 * (k * k - 1) / a0;
	hp[4] = (1 - k / q + k * k) / a0;
}

/* Ungated loudness of n frames of s (the noise is stationary): BS.1770's
 * -0.691 + 10 log10(ms_L + ms_R) of the K-weighted signal, full scale 1. */
static double loudness(const int32_t *s, long n, double rate) {
	double f[2][5], ms = 0;
	k_weighting(rate, f[0], f[1]);
	for (int c = 0; c < 2; c++) {
		double z[2][2] = {{0}}; /* each stage's state, transposed direct form II */
		double sum = 0;
		for (long i = 0; i < n; i++) {
			double x = s[2 * i + c] / FS;
			for (int st = 0; st < 2; st++) {
				const double *b = f[st];
				double y = b[0] * x + z[st][0];
				z[st][0] = b[1] * x - b[3] * y + z[st][1];
				z[st][1] = b[2] * x - b[4] * y;
				x = y;
			}
			sum += x * x;
		}
		ms += sum / n;
	}
	return -0.691 + 10 * log10(ms);
}

/* The filters at 48000 are the standard's published ones. */
static void test_k_weighting(void) {
	static const double shelf48[5] = {1.53512485958697, -2.69169618940638, 1.19839281085285, -1.69065929318241,
									  0.73248077421585};
	static const double hp48[5] = {1, -2, 1, -1.99004745483398, 0.99007225036621};
	double shelf[5], hp[5];
	k_weighting(48000, shelf, hp);
	bool same = true;
	for (int i = 0; i < 5; i++) same &= fabs(shelf[i] - shelf48[i]) < 1e-9 && fabs(hp[i] - hp48[i]) < 1e-9;
	CHECK(same);
}

/* Each colour's loudness is AMB_NOISE_LUFS, within 0.5 LU, over 10 s after
 * 1 s of settling (the filters' and brown's), at 48000 and 44100. */
static void test_noise_loudness(void) {
	static const uint32_t rates[] = {48000, 44100};
	for (int r = 0; r < 2; r++)
		for (int k = 0; k < 3; k++) {
			long n = 10L * rates[r];
			int32_t *s = noise(COLOURS[k], rates[r], rates[r], n);
			double lufs = loudness(s, n, rates[r]);
			if (fabs(lufs - AMB_NOISE_LUFS) > 0.5)
				fprintf(stderr, "%s at %u: %.2f LUFS\n", NAMES[k], (unsigned)rates[r], lufs);
			CHECK(fabs(lufs - AMB_NOISE_LUFS) <= 0.5);
			free(s);
		}
}

/* Welch: 20 s at 48000, Hann segments of 4096 overlapping by half, both
 * channels. The level at each octave centre is the mean power over its third
 * of an octave, which keeps a 1/f slope's step per octave. Pink falls 3 dB an
 * octave, brown 6; white is flat. */
#define SEG 4096
static void test_noise_slope(void) {
	static const double centres[] = {250, 500, 1000, 2000, 4000};
	const uint32_t rate = 48000;
	const long n = 20L * rate;
	static double re[SEG], im[SEG], psd[SEG / 2], win[SEG];
	for (int i = 0; i < SEG; i++) win[i] = 0.5 - 0.5 * cos(2 * M_PI * i / SEG);
	for (int k = 0; k < 3; k++) {
		int32_t *s = noise(COLOURS[k], rate, rate, n);
		memset(psd, 0, sizeof psd);
		for (long at = 0; at + SEG <= n; at += SEG / 2)
			for (int c = 0; c < 2; c++) {
				for (int i = 0; i < SEG; i++) re[i] = s[2 * (at + i) + c] / FS * win[i], im[i] = 0;
				fft(re, im, SEG);
				for (int i = 0; i < SEG / 2; i++) psd[i] += re[i] * re[i] + im[i] * im[i];
			}
		double db[5];
		for (int b = 0; b < 5; b++) {
			int lo = (int)ceil(centres[b] * pow(2, -1.0 / 6) * SEG / rate);
			int hi = (int)floor(centres[b] * pow(2, 1.0 / 6) * SEG / rate);
			double sum = 0;
			for (int i = lo; i <= hi; i++) sum += psd[i];
			db[b] = 10 * log10(sum / (hi - lo + 1));
		}
		double want = k == 0 ? 0 : k == 1 ? 3 : 6, tol = k == 2 ? 1.5 : 1;
		double mean = 0;
		for (int b = 0; b < 5; b++) mean += db[b] / 5;
		for (int b = 0; b < 5; b++) {
			bool ok = k == 0 ? fabs(db[b] - mean) <= 1 : b == 0 || fabs(db[b - 1] - db[b] - want) <= tol;
			if (!ok) fprintf(stderr, "%s: %.0f Hz at %.2f dB (%.2f below the octave under)\n", NAMES[k], centres[b],
					db[b], b ? db[b - 1] - db[b] : 0);
			CHECK(ok);
		}
		free(s);
	}
}

/* corr(left, right) of s, or of its steps from frame to frame. */
static double corr(const int32_t *s, long n, bool steps) {
	double lr = 0, ll = 0, rr = 0;
	for (long i = steps; i < n; i++) {
		double l = s[2 * i], r = s[2 * i + 1];
		if (steps) l -= s[2 * i - 2], r -= s[2 * i - 1];
		lr += l * r, ll += l * l, rr += r * r;
	}
	return lr / sqrt(ll * rr);
}

/* Left and right are uncorrelated: over 5 s at 48000, every colour. Pink and
 * brown wander slowly, so over 5 s their plain correlation depends on the
 * seed (it passes 0.02 for about one seed in four for pink, two in three for
 * brown); this seed's is under 0.01. Their steps do not wander: under 0.01
 * for any seed, so that check holds whatever the seed. */
static void test_noise_uncorrelated(void) {
	const long n = 5L * 48000;
	for (int k = 0; k < 3; k++) {
		int32_t *s = noise(COLOURS[k], 48000, 48000, n);
		double plain = corr(s, n, false), steps = corr(s, n, true);
		if (fabs(plain) >= 0.02 || fabs(steps) >= 0.02)
			fprintf(stderr, "%s: corr %.4f, of the steps %.4f\n", NAMES[k], plain, steps);
		CHECK(fabs(plain) < 0.02);
		CHECK(fabs(steps) < 0.02);
		free(s);
	}
}

/* Brown's integrator stays bounded: 60 s never reaches either rail. */
static void test_noise_bounded(void) {
	amb_noise_t g;
	amb_noise_init(&g, AMB_BROWN, 48000, 7);
	static int32_t buf[2 * 4800];
	bool rail = false;
	for (int chunk = 0; chunk < 600; chunk++) {
		amb_noise_render(&g, buf, 4800);
		for (int i = 0; i < 2 * 4800; i++) rail |= buf[i] == INT32_MAX || buf[i] == INT32_MIN;
	}
	CHECK(!rail);
}

/* Runs n output frames through a fresh converter in calls of the given sizes
 * (cycled). Returns the input frames taken. */
static long convert(uint32_t in_rate, uint32_t out_rate, const int32_t *in, int32_t *out, long n, const long *sizes,
		int nsizes) {
	amb_conv_t c;
	amb_conv_init(&c, in_rate, out_rate);
	long taken = 0, done = 0;
	for (int i = 0; done < n; i++) {
		long k = sizes[i % nsizes];
		if (k > n - done) k = n - done;
		long need = amb_conv_need(&c, k);
		amb_conv_process(&c, in + 2 * taken, out + 2 * done, k);
		taken += need;
		done += k;
	}
	return taken;
}

/* A 1 kHz sine at half scale through three conversions, by an FFT of 32768
 * output frames (Blackman-Harris) from 0.1 s in: the sine's level is 0.5, and
 * below 0.4 of the lower rate nothing else comes within 40 dB of it. */
#define AN 32768
static void test_conv_sine(void) {
	static const uint32_t pairs[][2] = {{44100, 48000}, {48000, 44100}, {22050, 96000}};
	static double re[AN], im[AN], win[AN];
	double wsum = 0;
	for (int i = 0; i < AN; i++) {
		double x = 2 * M_PI * i / AN;
		win[i] = 0.35875 - 0.48829 * cos(x) + 0.14128 * cos(2 * x) - 0.01168 * cos(3 * x);
		wsum += win[i];
	}
	for (int p = 0; p < 3; p++) {
		uint32_t ir = pairs[p][0], orate = pairs[p][1];
		long skip = orate / 10, n = skip + AN, in_n = (long)((double)n * ir / orate) + 16;
		int32_t *in = malloc((size_t)in_n * 2 * sizeof *in), *out = malloc((size_t)n * 2 * sizeof *out);
		for (long i = 0; i < in_n; i++) in[2 * i] = in[2 * i + 1] = (int32_t)lrint(0.5 * FS * sin(2 * M_PI * 1000 * i / ir));
		long sizes[] = {n};
		CHECK(convert(ir, orate, in, out, n, sizes, 1) <= in_n);
		for (int c = 0; c < 2; c++) {
			/* The sine's level at exactly 1 kHz, by Goertzel through the same window. */
			double sr = 0, si = 0;
			for (long i = 0; i < AN; i++) {
				double v = out[2 * (skip + i) + c] / FS * win[i], a = 2 * M_PI * 1000 * i / orate;
				sr += v * cos(a), si -= v * sin(a);
			}
			double level = 2 * sqrt(sr * sr + si * si) / wsum;
			for (long i = 0; i < AN; i++) re[i] = out[2 * (skip + i) + c] / FS * win[i], im[i] = 0;
			fft(re, im, AN);
			double top = ir < orate ? ir : orate, worst = 0, at = 0;
			for (long b = 1; b < AN / 2 && (double)b * orate / AN < 0.4 * top; b++) {
				double hz = (double)b * orate / AN;
				if (fabs(hz - 1000) < 100) continue;
				double a = 2 * sqrt(re[b] * re[b] + im[b] * im[b]) / wsum;
				if (a > worst) worst = a, at = hz;
			}
			double below = 20 * log10(level / (worst + 1e-30));
			if (fabs(level - 0.5) > 0.01 || below <= 40)
				fprintf(stderr, "%u to %u: level %.4f, worst %.1f dB below at %.0f Hz\n", (unsigned)ir,
						(unsigned)orate, level, below, at);
			CHECK(fabs(level - 0.5) <= 0.01);
			CHECK(below > 40);
		}
		free(in);
		free(out);
	}
}

/* One call or calls of 1, 7 and 4096 frames: the same output, the same
 * input taken. */
static void test_conv_split(void) {
	static const uint32_t pairs[][2] = {{44100, 48000}, {48000, 44100}, {22050, 96000}, {96000, 44100}};
	enum { N = 20000 };
	static int32_t in[2 * 3 * N], one[2 * N], split[2 * N];
	uint32_t x = 99;
	for (long i = 0; i < 2 * 3 * N; i++) {
		x ^= x << 13, x ^= x >> 17, x ^= x << 5;
		in[i] = (int32_t)(x & 0xFFFFFF00u) >> 1;
	}
	for (int p = 0; p < 4; p++) {
		long whole[] = {N}, parts[] = {1, 7, 4096};
		long a = convert(pairs[p][0], pairs[p][1], in, one, N, whole, 1);
		long b = convert(pairs[p][0], pairs[p][1], in, split, N, parts, 3);
		CHECK(a == b);
		CHECK(memcmp(one, split, sizeof one) == 0);
		CHECK(a <= 3 * N);
	}
}

/* The same rate copies, every bit. */
static void test_conv_same_rate(void) {
	enum { N = 1000 };
	static int32_t in[2 * N], out[2 * N];
	for (long i = 0; i < 2 * N; i++) in[i] = (int32_t)(i * 2654435761u);
	in[0] = INT32_MIN, in[1] = INT32_MAX;
	long sizes[] = {1, 7, 333};
	CHECK(convert(48000, 48000, in, out, N, sizes, 3) == N);
	CHECK(memcmp(in, out, sizeof in) == 0);
}

/* A level change: 20 ms at 48000 is 960 frames, rising every frame, at the
 * target on the 960th; 2 s is 96000. */
static void test_gain_ramp(void) {
	CHECK(amb_db10_q31(0) == INT32_MAX);
	CHECK(fabs(amb_db10_q31(-400) / (INT32_MAX * 0.01) - 1) < 0.001);
	CHECK(amb_db10_q31(-60) < amb_db10_q31(-55));
	CHECK(amb_db10_q31(AMB_GAIN_MIN_DB * 10) == 0 && amb_db10_q31(-880) > 0);

	amb_gain_t g;
	amb_gain_init(&g, 48000);
	CHECK(amb_gain_quiet(&g) && g.cur == 0);
	const int32_t target = amb_db10_q31(-180);
	amb_gain_to(&g, target, AMB_RAMP_MS);
	CHECK(!amb_gain_quiet(&g));
	int32_t one[2] = {INT32_MAX, INT32_MAX}, dst[2], prev = 0;
	for (int f = 1; f <= 960; f++) {
		dst[0] = dst[1] = 0;
		amb_mix(dst, one, 1, &g);
		CHECK(g.cur >= prev);
		CHECK(dst[0] == (int32_t)(((int64_t)INT32_MAX * g.cur) >> 31));
		if (f < 960) CHECK(g.cur < target);
		prev = g.cur;
	}
	CHECK(g.cur == target && g.left == 0);

	/* Down over 2 s: 96000 frames, falling every frame, then quiet. */
	int32_t zero[2] = {0, 0}, buf[2] = {0, 0};
	amb_gain_to(&g, 0, AMB_FADE_MS);
	long frames = 0;
	prev = g.cur;
	bool falls = true;
	while (!amb_gain_quiet(&g) && frames < 200000) {
		amb_mix(buf, zero, 1, &g);
		frames++;
		falls &= g.cur <= prev;
		prev = g.cur;
	}
	CHECK(falls);
	CHECK(frames == 96000);

	/* 0 ms: at once. */
	amb_gain_to(&g, INT32_MAX, 0);
	CHECK(g.cur == INT32_MAX && g.left == 0 && !amb_gain_quiet(&g));
}

/* The sum saturates; a quiet gain changes nothing. */
static void test_mix_saturates(void) {
	amb_gain_t g;
	amb_gain_init(&g, 48000);
	int32_t dst[4] = {INT32_MAX - 10, INT32_MIN + 10, 5, -5};
	const int32_t amb[4] = {INT32_MAX, INT32_MIN, 1 << 20, -(1 << 20)};
	amb_mix(dst, amb, 2, &g);
	CHECK(dst[0] == INT32_MAX - 10 && dst[1] == INT32_MIN + 10 && dst[2] == 5 && dst[3] == -5);
	amb_gain_to(&g, INT32_MAX, 0);
	amb_mix(dst, amb, 2, &g);
	CHECK(dst[0] == INT32_MAX && dst[1] == INT32_MIN);
	CHECK(dst[2] == 5 + (1 << 20) - 1 && dst[3] == -5 - (1 << 20)); /* x (1 - 2^-31), rounded down */
}

static void test_blend_frames(void) {
	CHECK(amb_blend_frames(10ULL * 60 * 44100, 44100) == 132300);
	CHECK(amb_blend_frames(8ULL * 44100, 44100) == 88200);
	CHECK(amb_blend_frames(2ULL * 44100, 44100) == 22050);
	CHECK(amb_blend_frames(87759, 44100) == -1); /* 1.99 s */
	CHECK(amb_blend_frames(0, 44100) == 0);
}

/* A 1 kHz sine whose length is not whole cycles, looped twice through the
 * blend: the stream has no step larger than twice the sine's own. Looped
 * plainly it would. */
static void test_blend_join(void) {
	const uint32_t rate = 44100;
	const long len = 5 * 44100 + 17;
	long n = amb_blend_frames((uint64_t)len, rate);
	CHECK(n == len / 4);
	int32_t *file = malloc((size_t)len * 2 * sizeof *file);
	for (long i = 0; i < len; i++)
		file[2 * i] = file[2 * i + 1] = (int32_t)lrint(0.5 * FS * sin(2 * M_PI * 1000 * i / rate));
	long own = 0;
	for (long i = 1; i < len; i++) {
		long d = labs((long)file[2 * i] - file[2 * i - 2]);
		if (d > own) own = d;
	}
	CHECK(labs((long)file[0] - file[2 * (len - 1)]) > 2 * own); /* the plain loop's click */

	/* The stream: the file up to its tail, then for each loop the blend (in
	 * chunks of 1000) and the file from n up to its tail again. */
	long body = len - 2 * n, total = (len - n) + 2 * (n + body);
	int32_t *s = malloc((size_t)total * 2 * sizeof *s);
	long w = 0;
	memcpy(s, file, (size_t)(len - n) * 2 * sizeof *s);
	w = len - n;
	for (int loop = 0; loop < 2; loop++) {
		for (long k = 0; k < n; k += 1000) {
			long m = n - k < 1000 ? n - k : 1000;
			amb_blend(s + 2 * (w + k), file + 2 * (len - n + k), file + 2 * k, m, (uint64_t)k, (uint64_t)n);
		}
		w += n;
		memcpy(s + 2 * w, file + 2 * n, (size_t)body * 2 * sizeof *s);
		w += body;
	}
	CHECK(w == total);
	long worst = 0;
	for (long i = 1; i < total; i++)
		for (int c = 0; c < 2; c++) {
			long d = labs((long)s[2 * i + c] - s[2 * (i - 1) + c]);
			if (d > worst) worst = d;
		}
	if (worst > 2 * own) fprintf(stderr, "blend: step %ld, the sine's %ld\n", worst, own);
	CHECK(worst <= 2 * own);
	free(s);
	free(file);
}

void run_ambient_tests(void) {
	RUN(test_k_weighting);
	RUN(test_noise_loudness);
	RUN(test_noise_slope);
	RUN(test_noise_uncorrelated);
	RUN(test_noise_bounded);
	RUN(test_conv_sine);
	RUN(test_conv_split);
	RUN(test_conv_same_rate);
	RUN(test_gain_ramp);
	RUN(test_mix_saturates);
	RUN(test_blend_frames);
	RUN(test_blend_join);
}
