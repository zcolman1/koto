/* src/engine/btsrc.c as it was when each output's place was a 64-bit division and both channels went
 * through one pass over the taps (7efd993e), renamed: what test_output_bt.c holds the converter to,
 * sample for sample. Not to be kept up with btsrc.c; included by that test only. */

#include <math.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

/* A rational polyphase FIR: in_rate is taken up by L = out/g and down by
 * M = in/g (g their gcd). The prototype low-pass, at L x in_rate, is a Kaiser
 * windowed sinc (beta REF_BETA, about 90 dB down) from REF_FP x the lower rate to the
 * lower rate less that, cut into L phases of `taps` taps; each phase is scaled
 * to a DC gain of exactly 1 and kept as Q14: a phase's taps sum in absolute
 * value to under 3.96 (about 2.2 near the Nyquist), plus under taps / 2 of
 * rounding (at most 384 in Q14), so an int32 holds a full-scale sum
 * ((3.96 x 2^14 + 384) x 2^15 < 2^31, |x| <= 32768). Both channels go through one pass over the
 * taps. */

#define REF_MAX_CHANNELS 2
/* Every rate of 8 to 192 kHz to every link of 16 to 48 kHz: 1280 phases at
 * 11025 -> 32000, 740 taps at 192000 -> 16000. The largest table is 11025 ->
 * 32000's, 1280 x 64 taps (160 KiB; the design's doubles, 640 KiB, only while
 * it is made); 192000 -> 44100 is 147 x 268 (77 KiB). No table may be larger
 * (REF_MAX_TABLE taps), nor the input faster than REF_MAX_IN_RATE: a damaged header's
 * rate (551285 -> 44100 is 1260 x 768) would take 10 MB and a second of the
 * engine thread to design. */
#define REF_MAX_PHASES 1280
#define REF_MAX_TAPS 768
#define REF_MAX_TABLE (1280 * 64)
#define REF_MAX_IN_RATE 768000u
#define REF_BLOCK 1024     /* input frames taken into the history at a time */
#define REF_BETA 9.0
#define REF_ATTEN_DB 90.0
#define REF_FP 0.4535      /* the passband's edge: 20 kHz of 44.1 */
#define REF_Q 14           /* the taps' fraction bits */

typedef struct refsrc refsrc_t;
static void refsrc_destroy(refsrc_t *s);
static void refsrc_reset(refsrc_t *s);

struct refsrc {
	int channels;
	uint32_t in_rate, out_rate;
	long L, M;     /* up, down */
	int taps;
	int16_t *tab;  /* L phases x taps, each reversed (oldest input first) */
	int16_t *buf;  /* (taps + REF_BLOCK) frames of history and new input */
	long have;     /* frames in buf */
	int64_t pos;   /* the next output's index at L x in_rate, from buf[0] */
	int64_t fed, made; /* input and output frames since the reset */
};

static long ref_gcd(long a, long b) {
	while (b) {
		long t = a % b;
		a = b;
		b = t;
	}
	return a;
}

/* The zeroth-order modified Bessel function, for the Kaiser window. */
static double ref_bessel_i0(double x) {
	double sum = 1.0, term = 1.0;
	for (int k = 1; k < 50; k++) {
		term *= (x / (2.0 * k)) * (x / (2.0 * k));
		sum += term;
		if (term < 1e-12 * sum) break;
	}
	return sum;
}

static bool ref_design(refsrc_t *s) {
	double low = (double)(s->in_rate < s->out_rate ? s->in_rate : s->out_rate);
	double fp = REF_FP * low, fs = low - fp;              /* Hz */
	double proto = (double)s->L * (double)s->in_rate; /* the prototype's rate */
	double dw = 2.0 * M_PI * (fs - fp) / proto;
	long total = (long)ceil((REF_ATTEN_DB - 8.0) / (2.285 * dw));
	long taps = (total + s->L - 1) / s->L;
	taps = (taps + 3) & ~3L;
	if (taps > REF_MAX_TAPS || taps * s->L > REF_MAX_TABLE) return false;
	s->taps = (int)taps;
	long n = taps * s->L;
	double fc = (fp + fs) / 2.0 / proto; /* cycles per prototype sample */
	double mid = (double)(n - 1) / 2.0, i0b = ref_bessel_i0(REF_BETA);
	double *h = malloc((size_t)n * sizeof *h);
	s->tab = malloc((size_t)n * sizeof *s->tab);
	if (!h || !s->tab) {
		free(h);
		return false;
	}
	for (long j = 0; j < n; j++) {
		double t = (double)j - mid, r = t / mid;
		double sinc = t == 0.0 ? 2.0 * fc : sin(2.0 * M_PI * fc * t) / (M_PI * t);
		h[j] = sinc * ref_bessel_i0(REF_BETA * sqrt(1.0 - r * r > 0.0 ? 1.0 - r * r : 0.0)) / i0b;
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
			double v = h[p + k * s->L] / sum * scale * (double)(1 << REF_Q);
			long q = lrint(v);
			c[taps - 1 - k] = (int16_t)(q > 32767 ? 32767 : q < -32768 ? -32768 : q);
		}
	}
	free(h);
	return true;
}

static refsrc_t *refsrc_create(int channels, uint32_t in_rate, uint32_t out_rate) {
	if (channels < 1 || channels > REF_MAX_CHANNELS || in_rate == 0 || in_rate > REF_MAX_IN_RATE || out_rate == 0) return NULL;
	refsrc_t *s = calloc(1, sizeof *s);
	if (!s) return NULL;
	s->channels = channels;
	s->in_rate = in_rate;
	s->out_rate = out_rate;
	long g = ref_gcd((long)in_rate, (long)out_rate);
	s->L = (long)out_rate / g;
	s->M = (long)in_rate / g;
	if (s->L > REF_MAX_PHASES || !ref_design(s) ||
		!(s->buf = malloc((size_t)(s->taps + REF_BLOCK) * (size_t)channels * sizeof *s->buf))) {
		refsrc_destroy(s);
		return NULL;
	}
	refsrc_reset(s);
	return s;
}

static void refsrc_destroy(refsrc_t *s) {
	if (!s) return;
	free(s->tab);
	free(s->buf);
	free(s);
}

static void refsrc_reset(refsrc_t *s) {
	/* taps/2 frames of silence ahead of the input, and the first output's
	 * window ending at the last of them: output 0 is centred on input 0. */
	long pad = s->taps / 2;
	memset(s->buf, 0, (size_t)pad * (size_t)s->channels * sizeof *s->buf);
	s->have = pad;
	s->pos = (int64_t)(s->taps - 1) * s->L;
	s->fed = s->made = 0;
}

static inline int16_t ref_sat16(int32_t v) {
	v >>= REF_Q;
	return (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
}

/* Outputs while buf holds a whole window, at most out_cap frames (limit:
 * total outputs, -1 for none); then drops the history no window needs. */
static long ref_run(refsrc_t *s, int16_t *out, long out_cap, int64_t limit) {
	const int taps = s->taps, ch = s->channels;
	long n = 0;
	while (n < out_cap && (limit < 0 || s->made < limit)) {
		int64_t i = s->pos / s->L; /* the window's newest frame */
		if (i >= s->have) break;
		const int16_t *c = s->tab + (s->pos % s->L) * taps;
		const int16_t *x = s->buf + (i - taps + 1) * ch;
		if (ch == 2) {
			int32_t l = 1 << (REF_Q - 1), r = 1 << (REF_Q - 1);
			for (int t = 0; t < taps; t++) {
				l += c[t] * x[2 * t];
				r += c[t] * x[2 * t + 1];
			}
			out[2 * n] = ref_sat16(l);
			out[2 * n + 1] = ref_sat16(r);
		} else {
			int32_t m = 1 << (REF_Q - 1);
			for (int t = 0; t < taps; t++) m += c[t] * x[t];
			out[n] = ref_sat16(m);
		}
		n++;
		s->made++;
		s->pos += s->M;
	}
	/* Keep from the oldest frame the next window needs. */
	int64_t keep_from = s->pos / s->L - taps + 1;
	if (keep_from > s->have) keep_from = s->have;
	if (keep_from > 0) {
		memmove(s->buf, s->buf + keep_from * ch, (size_t)(s->have - keep_from) * (size_t)ch * sizeof *s->buf);
		s->have -= (long)keep_from;
		s->pos -= keep_from * s->L;
	}
	return n;
}

static long refsrc_process(refsrc_t *s, const int32_t *in, long in_frames, long *used, int16_t *out, long out_cap) {
	const int ch = s->channels;
	long done = 0, written = 0;
	for (;;) {
		written += ref_run(s, out + written * ch, out_cap - written, -1);
		if (done >= in_frames || written >= out_cap) break;
		long room = s->taps + REF_BLOCK - s->have;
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

static long refsrc_flush(refsrc_t *s, int16_t *out, long out_cap) {
	/* The outputs the input calls for in all, the rest made over silence. */
	int64_t total = (s->fed * s->out_rate + s->in_rate - 1) / s->in_rate;
	long written = 0;
	while (s->made < total && written < out_cap) {
		long room = s->taps + REF_BLOCK - s->have;
		memset(s->buf + s->have * s->channels, 0, (size_t)room * (size_t)s->channels * sizeof *s->buf);
		s->have += room;
		long n = ref_run(s, out + written * s->channels, out_cap - written, total);
		written += n;
		if (n == 0) break;
	}
	/* Forgotten once all of it is out: a short out_cap leaves the rest for
	 * the next call. */
	if (s->made >= total || written == 0) refsrc_reset(s);
	return written;
}
