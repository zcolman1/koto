#include "src/engine/resample.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* Design. The prototype low-pass runs at the output rate: N = 48 x factor
 * taps h[n], n = 0..N-1, a windowed sinc centred on c = 24 x factor,
 *
 *   h[n] = sinc(2 fc (n - c)) w(n),   fc = 0.45 / factor (of the output rate),
 *   w(n) = I0(beta sqrt(1 - ((n - c) / c)^2)) / I0(beta),   beta = 8,
 *
 * a Kaiser window spanning n = 0..N, with both end taps (n = 0, and n = N,
 * which does not fit) left out: each is about 0.0023 (the window's edge) x
 * 0.014 (the sinc there) of the peak. What remains is symmetric about c, so
 * the filter is exactly linear-phase with a delay of c output frames = 24
 * input frames. Phase p (output frames k x factor + p) uses taps p, p + factor,
 * ..., 48 of them; each phase is scaled to sum to 1, which gives unity gain and
 * exact DC in every phase.
 *
 * With the zero-stuffed input x, output z[k f + p] = sum_j h[p + f j] x[k + 24
 * - j], j = 0..47: the delay is compensated by reading 24 input frames ahead,
 * and the window for frame k is x[k - 23 .. k + 24]. coef[p][i] holds
 * h[p + f (47 - i)] so the dot product runs over that window oldest first.
 *
 * The coefficients are Q30 and the products add up in 64 bits (madd on the
 * R1, whose FPU takes many times as long over a multiply and add): the
 * magnitudes of a phase's taps sum to under 2, so a window of rail samples
 * stays inside 2^62, and each output is rounded once. */

#define TAPS 48 /* a multiple of 4 (see push) */
#define KAISER_BETA 8.0
#define CUTOFF 0.45 /* of the input rate */
#define MAX_CH 2
#define COEF_Q 30

struct resampler {
	int factor, channels;
	int32_t *coef;            /* factor x TAPS, Q30: each phase sums to 1 exactly */
	int32_t hist[MAX_CH][2 * TAPS]; /* each frame stored at i and i + TAPS */
	int head;                 /* next write index, 0..TAPS-1 */
	long fed;                 /* frames fed since the reset, capped at LOOKAHEAD */
};

/* Modified Bessel function of the first kind, order 0 (power series). */
static double bessel_i0(double x) {
	double sum = 1, term = 1, q = x * x / 4;
	for (int k = 1; k < 64; k++) {
		term *= q / ((double)k * k);
		sum += term;
		if (term < sum * 1e-17) break;
	}
	return sum;
}

resampler_t *resampler_create(int factor, int channels) {
	if ((factor != 2 && factor != 3 && factor != 4 && factor != 6) || channels < 1 || channels > MAX_CH)
		return NULL;
	resampler_t *r = calloc(1, sizeof *r);
	if (!r) return NULL;
	r->coef = malloc((size_t)factor * TAPS * sizeof *r->coef);
	if (!r->coef) {
		free(r);
		return NULL;
	}
	r->factor = factor;
	r->channels = channels;
	int n = TAPS * factor;
	double c = n / 2.0, fc = CUTOFF / factor, i0b = bessel_i0(KAISER_BETA);
	double h[TAPS * 6];
	for (int i = 0; i < n; i++) {
		double t = i - c, x = 2 * fc * t, u = t / c;
		double sinc = t == 0 ? 1 : sin(M_PI * x) / (M_PI * x);
		h[i] = sinc * bessel_i0(KAISER_BETA * sqrt(1 - u * u)) / i0b;
	}
	h[0] = 0; /* the partner of the end tap left out */
	for (int p = 0; p < factor; p++) {
		double sum = 0;
		for (int j = 0; j < TAPS; j++) sum += h[p + factor * j];
		/* Rounded, with what the roundings add up to taken out of the largest tap. */
		int32_t *k = &r->coef[p * TAPS], left = 1 << COEF_Q;
		int top = 0;
		for (int i = 0; i < TAPS; i++) {
			k[i] = (int32_t)lrint(h[p + factor * (TAPS - 1 - i)] / sum * (1 << COEF_Q));
			left -= k[i];
			if (k[i] > k[top]) top = i;
		}
		k[top] += left;
	}
	return r;
}

void resampler_reset(resampler_t *r) {
	memset(r->hist, 0, sizeof r->hist);
	r->head = 0;
	r->fed = 0;
}

/* Pushes one frame (NULL: silence) and, once primed, writes its factor output
 * frames for the frame RESAMPLER_LOOKAHEAD back. Returns the frames written. */
static int push(resampler_t *r, const int32_t *in, int32_t *out) {
	int ch = r->channels, L = r->factor, h = r->head;
	for (int c = 0; c < ch; c++) r->hist[c][h] = r->hist[c][h + TAPS] = in ? in[c] : 0;
	r->head = h + 1 == TAPS ? 0 : h + 1;
	if (r->fed < RESAMPLER_LOOKAHEAD) {
		r->fed++;
		return 0;
	}
	for (int c = 0; c < ch; c++) {
		const int32_t *win = &r->hist[c][r->head]; /* oldest first */
		for (int p = 0; p < L; p++) {
			const int32_t *k = &r->coef[p * TAPS];
			int64_t acc = 1 << (COEF_Q - 1);
			for (int i = 0; i < TAPS; i += 4) {
				acc += (int64_t)k[i] * win[i];
				acc += (int64_t)k[i + 1] * win[i + 1];
				acc += (int64_t)k[i + 2] * win[i + 2];
				acc += (int64_t)k[i + 3] * win[i + 3];
			}
			acc >>= COEF_Q;
			out[p * ch + c] = acc > INT32_MAX ? INT32_MAX : acc < INT32_MIN ? INT32_MIN : (int32_t)acc;
		}
	}
	return L;
}

long resampler_process(resampler_t *r, const int32_t *in, long in_frames, int32_t *out, long out_cap) {
	if (in_frames < 0 || out_cap < in_frames * r->factor) return -1;
	long w = 0;
	for (long i = 0; i < in_frames; i++) w += push(r, in + i * r->channels, out + w * r->channels);
	return w;
}

long resampler_pending(const resampler_t *r) {
	return r->fed;
}

long resampler_flush(resampler_t *r, int32_t *out, long out_cap) {
	long pending = r->fed;
	if (out_cap < pending * r->factor) return -1;
	/* Silence after the input: a stream shorter than the lookahead first
	 * finishes priming (no output), then each further frame of silence brings
	 * out one held frame. */
	long w = 0;
	if (pending > 0)
		for (long i = 0; i < RESAMPLER_LOOKAHEAD; i++) w += push(r, NULL, out + w * r->channels);
	resampler_reset(r);
	return w;
}

int resampler_factor(const resampler_t *r) {
	return r->factor;
}

void resampler_destroy(resampler_t *r) {
	if (!r) return;
	free(r->coef);
	free(r);
}
