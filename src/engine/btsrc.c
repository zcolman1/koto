#include "src/engine/btsrc.h"

#include <math.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

/* A rational polyphase FIR: in_rate is taken up by L = out/g and down by
 * M = in/g (g their gcd). The prototype low-pass, at L x in_rate, is a Kaiser
 * windowed sinc (beta BETA, about 90 dB down) from FP x the lower rate to the
 * lower rate less that, cut into L phases of `taps` taps; each phase is scaled
 * to a DC gain of exactly 1 and kept as Q14: a phase's taps sum in absolute
 * value to under 3.96 (about 2.2 near the Nyquist), plus under taps / 2 of
 * rounding (at most 384 in Q14), so an int32 holds a full-scale sum
 * ((3.96 x 2^14 + 384) x 2^15 < 2^31, |x| <= 32768). Each channel has its own pass over the taps: MIPS32 has
 * one multiply-accumulate register, so two sums in one pass spill it at every tap, while a pass with one
 * sum is two loads and a madd a tap. */

#define MAX_CHANNELS 2
/* Every rate of 8 to 192 kHz to every link of 16 to 48 kHz: 1280 phases at
 * 11025 -> 32000, 740 taps at 192000 -> 16000. The largest table is 11025 ->
 * 32000's, 1280 x 64 taps (160 KiB; the design's doubles, 640 KiB, only while
 * it is made); 192000 -> 44100 is 147 x 268 (77 KiB). No table may be larger
 * (MAX_TABLE taps), nor the input faster than MAX_IN_RATE: a damaged header's
 * rate (551285 -> 44100 is 1260 x 768) would take 10 MB and a second of the
 * engine thread to design. */
#define MAX_PHASES 1280
#define MAX_TAPS 768
#define MAX_TABLE (1280 * 64)
#define MAX_IN_RATE 768000u
#define BLOCK 1024     /* input frames taken into the history at a time */
#define BETA 9.0
#define ATTEN_DB 90.0
#define FP 0.4535      /* the passband's edge: 20 kHz of 44.1 */
#define Q 14           /* the taps' fraction bits */

struct btsrc {
	int channels;
	uint32_t in_rate, out_rate;
	long L, M;     /* up, down */
	int taps;
	int16_t *tab;  /* L phases x taps, each reversed (oldest input first) */
	int16_t *buf;  /* (taps + BLOCK) frames of history and new input */
	long have;     /* frames in buf */
	/* Where the next output is, at L x in_rate from buf[0]: at x L + phase, phase < L. Stepped by M (its
	 * quotient and remainder by L) rather than divided anew: a 64-bit division is a library call here. */
	long at, phase;
	long step, rem;
	int64_t fed, made; /* input and output frames since the reset */
};

static long gcd(long a, long b) {
	while (b) {
		long t = a % b;
		a = b;
		b = t;
	}
	return a;
}

/* The zeroth-order modified Bessel function, for the Kaiser window. */
static double bessel_i0(double x) {
	double sum = 1.0, term = 1.0;
	for (int k = 1; k < 50; k++) {
		term *= (x / (2.0 * k)) * (x / (2.0 * k));
		sum += term;
		if (term < 1e-12 * sum) break;
	}
	return sum;
}

static bool design(btsrc_t *s) {
	double low = (double)(s->in_rate < s->out_rate ? s->in_rate : s->out_rate);
	double fp = FP * low, fs = low - fp;              /* Hz */
	double proto = (double)s->L * (double)s->in_rate; /* the prototype's rate */
	double dw = 2.0 * M_PI * (fs - fp) / proto;
	long total = (long)ceil((ATTEN_DB - 8.0) / (2.285 * dw));
	long taps = (total + s->L - 1) / s->L;
	taps = (taps + 3) & ~3L;
	if (taps > MAX_TAPS || taps * s->L > MAX_TABLE) return false;
	s->taps = (int)taps;
	long n = taps * s->L;
	double fc = (fp + fs) / 2.0 / proto; /* cycles per prototype sample */
	double mid = (double)(n - 1) / 2.0, i0b = bessel_i0(BETA);
	double *h = malloc((size_t)n * sizeof *h);
	s->tab = malloc((size_t)n * sizeof *s->tab);
	if (!h || !s->tab) {
		free(h);
		return false;
	}
	for (long j = 0; j < n; j++) {
		double t = (double)j - mid, r = t / mid;
		double sinc = t == 0.0 ? 2.0 * fc : sin(2.0 * M_PI * fc * t) / (M_PI * t);
		h[j] = sinc * bessel_i0(BETA * sqrt(1.0 - r * r > 0.0 ? 1.0 - r * r : 0.0)) / i0b;
	}
	/* Phase p's tap k (input i - k) is h[p + k L]; stored reversed, scaled to
	 * a DC gain of 1. */
	for (long p = 0; p < s->L; p++) {
		double sum = 0.0, abs_sum = 0.0;
		for (long k = 0; k < taps; k++) sum += h[p + k * s->L];
		for (long k = 0; k < taps; k++) abs_sum += fabs(h[p + k * s->L] / sum);
		double scale = abs_sum < 3.96 ? 1.0 : 3.96 / abs_sum; /* never so far: the int32 sum's bound */
		int16_t *c = s->tab + p * taps;
		for (long k = 0; k < taps; k++) {
			double v = h[p + k * s->L] / sum * scale * (double)(1 << Q);
			long q = lrint(v);
			c[taps - 1 - k] = (int16_t)(q > 32767 ? 32767 : q < -32768 ? -32768 : q);
		}
	}
	free(h);
	return true;
}

btsrc_t *btsrc_create(int channels, uint32_t in_rate, uint32_t out_rate) {
	if (channels < 1 || channels > MAX_CHANNELS || in_rate == 0 || in_rate > MAX_IN_RATE || out_rate == 0) return NULL;
	btsrc_t *s = calloc(1, sizeof *s);
	if (!s) return NULL;
	s->channels = channels;
	s->in_rate = in_rate;
	s->out_rate = out_rate;
	long g = gcd((long)in_rate, (long)out_rate);
	s->L = (long)out_rate / g;
	s->M = (long)in_rate / g;
	s->step = s->M / s->L;
	s->rem = s->M % s->L;
	if (s->L > MAX_PHASES || !design(s) ||
		!(s->buf = malloc((size_t)(s->taps + BLOCK) * (size_t)channels * sizeof *s->buf))) {
		btsrc_destroy(s);
		return NULL;
	}
	btsrc_reset(s);
	return s;
}

void btsrc_destroy(btsrc_t *s) {
	if (!s) return;
	free(s->tab);
	free(s->buf);
	free(s);
}

void btsrc_reset(btsrc_t *s) {
	/* taps/2 frames of silence ahead of the input, and the first output's
	 * window ending at the last of them: output 0 is centred on input 0. */
	long pad = s->taps / 2;
	memset(s->buf, 0, (size_t)pad * (size_t)s->channels * sizeof *s->buf);
	s->have = pad;
	s->at = s->taps - 1;
	s->phase = 0;
	s->fed = s->made = 0;
}

long btsrc_out_frames(const btsrc_t *s, long in_frames) {
	return (long)(((int64_t)in_frames * s->out_rate + s->in_rate - 1) / s->in_rate) + 1;
}

static inline int16_t sat16(int32_t v) {
	v >>= Q;
	return (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
}

/* A phase's taps over one channel of the window (x: its oldest sample, the
 * next one ch on), from the rounding's half. -funroll-loops unrolls it (the
 * Makefile); by hand, GCC splits the sum and spills it again. */
static inline __attribute__((always_inline)) int32_t fir(const int16_t *c, const int16_t *x, int taps, const int ch) {
	int32_t sum = 1 << (Q - 1);
	for (int t = 0; t < taps; t++) sum += c[t] * x[t * ch];
	return sum;
}

/* Outputs while buf holds a whole window, at most out_cap frames (limit:
 * total outputs, -1 for none); then drops the history no window needs. */
static long run(btsrc_t *s, int16_t *out, long out_cap, int64_t limit) {
	const int taps = s->taps, ch = s->channels;
	const long have = s->have, L = s->L, step = s->step, rem = s->rem;
	long at = s->at, phase = s->phase; /* at: the window's newest frame */
	long n = 0;
	if (limit >= 0 && limit - s->made < out_cap) out_cap = (long)(limit - s->made);
	while (n < out_cap && at < have) {
		const int16_t *c = s->tab + phase * taps;
		const int16_t *x = s->buf + (at - taps + 1) * ch;
		if (ch == 2) {
			out[2 * n] = sat16(fir(c, x, taps, 2));
			out[2 * n + 1] = sat16(fir(c, x + 1, taps, 2));
		} else {
			out[n] = sat16(fir(c, x, taps, 1));
		}
		n++;
		at += step;
		if ((phase += rem) >= L) {
			phase -= L;
			at++;
		}
	}
	s->made += n;
	/* Keep from the oldest frame the next window needs. */
	long keep_from = at - taps + 1;
	if (keep_from > have) keep_from = have;
	if (keep_from > 0) {
		memmove(s->buf, s->buf + keep_from * ch, (size_t)(have - keep_from) * (size_t)ch * sizeof *s->buf);
		s->have -= keep_from;
		at -= keep_from;
	}
	s->at = at;
	s->phase = phase;
	return n;
}

long btsrc_process(btsrc_t *s, const int32_t *in, long in_frames, long *used, int16_t *out, long out_cap) {
	const int ch = s->channels;
	long done = 0, written = 0;
	for (;;) {
		written += run(s, out + written * ch, out_cap - written, -1);
		if (done >= in_frames || written >= out_cap) break;
		long room = s->taps + BLOCK - s->have;
		long k = in_frames - done < room ? in_frames - done : room;
		const int32_t *p = in + done * ch;
		int16_t *d = s->buf + s->have * ch;
		for (long j = 0; j < k * ch; j++) d[j] = (int16_t)(p[j] >> 16);
		s->have += k;
		s->fed += k;
		done += k;
	}
	*used = done;
	return written;
}

long btsrc_flush(btsrc_t *s, int16_t *out, long out_cap) {
	/* The outputs the input calls for in all, the rest made over silence. */
	int64_t total = (s->fed * s->out_rate + s->in_rate - 1) / s->in_rate;
	long written = 0;
	while (s->made < total && written < out_cap) {
		long room = s->taps + BLOCK - s->have;
		memset(s->buf + s->have * s->channels, 0, (size_t)room * (size_t)s->channels * sizeof *s->buf);
		s->have += room;
		long n = run(s, out + written * s->channels, out_cap - written, total);
		written += n;
		if (n == 0) break;
	}
	/* Forgotten once all of it is out: a short out_cap leaves the rest for
	 * the next call. */
	if (s->made >= total || written == 0) btsrc_reset(s);
	return written;
}

long btsrc_latency(const btsrc_t *s) {
	int64_t heard = s->made * s->in_rate / s->out_rate;
	return s->fed > heard ? (long)(s->fed - heard) : 0;
}
