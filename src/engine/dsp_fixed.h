#ifndef R1_DSP_FIXED_H
#define R1_DSP_FIXED_H

#include <math.h>
#include <stdbool.h>
#include <stdint.h>

/* The DSP chain's fixed-point arithmetic, inline for its hot loops (the R1's
 * FPU is slow). Samples are Q27: full scale is 1 << DSP_Q, so a sample holds
 * +-16.0, 24 dB of headroom over the s32 input. Biquad coefficients are
 * Q3.28; each term is a 32 x 32 -> 64-bit multiply-accumulate (madd on the
 * R1). A filter Q3.28 cannot hold (dsp_fq_quantize says which) runs in another
 * form on the same samples (dsp_sv_block), fixed point too. Only the
 * functions that design or carry a filter, once per configure, use double. */

#define DSP_Q 27  /* samples: full scale = 1 << DSP_Q */
#define DSP_CQ 28 /* coefficient fraction bits (Q3.28: |c| < 8) */

/* A biquad's coefficients; a0 = 1. */
typedef struct {
	int32_t b0, b1, b2, a1, a2;
} dsp_fq_t;

/* A biquad's DF1 history. e is the error-feedback remainder: the bits the
 * last output's shift dropped, added into the next accumulator, in
 * [0, 1 << DSP_CQ). quiet counts the silence gate's run (see dsp_fq_block).
 * All zero is silence. */
typedef struct {
	int32_t x1, x2, y1, y2;
	int64_t e;
	uint32_t quiet;
} dsp_fstate_t;

/* The silence gate: after DSP_GATE_RUN samples in a row of exact-zero input
 * and an output under DSP_GATE_LSB steps, dsp_fq_block zeroes the filter's
 * state. Error feedback can hold a filter a few steps off zero for good in
 * silence (a limit cycle at a sharp filter's frequency, or a slow drift at a
 * low one); the gate ends both. It only acts on a tail already under 32
 * steps (-132 dBFS), so the error it makes is bounded there, and it never
 * touches audio: any nonzero input sample restarts the run (4096 samples:
 * 93 ms at 44.1 kHz, 11 ms at 384 kHz). */
#define DSP_GATE_LSB 32
#define DSP_GATE_RUN 4096

static inline int32_t dsp_sat32(int64_t v) {
	return v > INT32_MAX ? INT32_MAX : v < INT32_MIN ? INT32_MIN : (int32_t)v;
}

/* v rounded to the nearest integer, halves away from zero; |v| < 2^62. */
static inline int64_t dsp_round64(double v) {
	return v >= 0 ? (int64_t)(v + 0.5) : -(int64_t)(-v + 0.5);
}

/* |H|^2 of a biquad c (b0 b1 b2 a1 a2, a0 = 1) at w = pi f / rate, given phi =
 * sin^2(w): the cookbook's sin^2(w/2) form, which keeps its precision at low
 * frequencies. The six numbers it takes from c are worked out once for all the
 * frequencies (thousands a configure). */
typedef struct {
	double n0, n1, n2, d0, d1, d2;
} dsp_power_t;

static inline dsp_power_t dsp_power_of(const double c[5]) {
	double nb = c[0] + c[1] + c[2], na = 1 + c[3] + c[4];
	return (dsp_power_t){nb * nb, 4 * (c[0] * c[1] + 4 * c[0] * c[2] + c[1] * c[2]), 16 * c[0] * c[2],
						 na * na, 4 * (c[3] + 4 * c[4] + c[3] * c[4]),               16 * c[4]};
}

static inline double dsp_power_at(const dsp_power_t *p, double phi) {
	return (p->n0 - p->n1 * phi + p->n2 * phi * phi) / (p->d0 - p->d1 * phi + p->d2 * phi * phi);
}

/* The points dsp_fq_quantize checks the response at (log-spaced, 20 Hz to
 * 0.45 x rate), and how far it may stray: 0.1 dB, as a power ratio. */
#define DSP_FQ_POINTS 256
#define DSP_FQ_MAX_DB 0.1

/* Those points' phi (dsp_power_at). */
static inline void dsp_fq_points(double rate, double phi[DSP_FQ_POINTS]) {
	const double step = pow(0.45 * rate / 20, 1.0 / (DSP_FQ_POINTS - 1));
	double f = 20;
	for (int k = 0; k < DSP_FQ_POINTS; k++, f *= step) {
		double s = sin(M_PI * f / rate);
		phi[k] = s * s;
	}
}

/* The poles dsp_fq_quantize takes, by measurement: 1 - a2 (about twice
 * their distance from the unit circle) and 1 + a1 + a2 (about their
 * frequency squared, w^2: this bound is w at 1/4200 of the rate) at least
 * these. The error feedback's residual, (1 - z^-1) / A(z), peaks at the
 * poles, the higher the nearer and lower they are; on smooth signals (a
 * tail into silence, quiet 16-bit content) the remainders are correlated
 * and that error passes -120 dBFS. Over the grid these bounds leave it
 * under -122 dBFS on tails and -120.3 on quiet content (the worst: a 20 Hz
 * peak, +12 dB Q 4 at 48 kHz, which they do not touch). */
#define DSP_FQ_MIN_POLE_GAP 2e-4
#define DSP_FQ_MIN_POLE_W2 2.2e-6

/* c (b0 b1 b2 a1 a2, a0 = 1), designed for a rate, as Q3.28; phi is that
 * rate's dsp_fq_points, the same for all its filters. False if a
 * coefficient is not within +-8 (or NaN), the quantized poles are not inside
 * the unit circle, or the quantized response is more than DSP_FQ_MAX_DB off
 * the design anywhere from 20 Hz to 0.45 x rate, or its poles are within
 * too close to the unit circle or too low (DSP_FQ_MIN_POLE_GAP,
 * DSP_FQ_MIN_POLE_W2): such a filter runs in the delta form (dsp_sv_block). Over the
 * settings' range that is about a fifth of the filters, all under 100 Hz and
 * nearly all at 88.2 kHz and up; at 176.4 kHz and up 1 + a1 + a2 (~w0^2) of
 * a 20 Hz filter is a few dozen Q3.28 steps, and half a step moves the
 * resonance.
 *
 * A low filter at a high rate has coefficients near (1, -2, 1), and its
 * response hangs on their small sums: b0 + b1 + b2 and 1 + a1 + a2 (the gain
 * at DC, ~w0^2), b1 + 2 b2 and a1 + 2 a2 (~w0). Rounding each coefficient on
 * its own lets three rounding errors pile up in those sums, so the sums are
 * what is rounded, and the coefficients follow from them exactly: every sum
 * is then within half a step of the design. */
static inline bool dsp_fq_quantize_at(const double c[5], const double phi[DSP_FQ_POINTS], dsp_fq_t *q) {
	for (int k = 0; k < 5; k++)
		if (!(c[k] > -8 && c[k] < 8)) return false;
	const double one = (double)(1 << DSP_CQ);
	int64_t nb = dsp_round64((c[0] + c[1] + c[2]) * one), d1 = dsp_round64((c[1] + 2 * c[2]) * one);
	int64_t na = dsp_round64((1 + c[3] + c[4]) * one), e1 = dsp_round64((c[3] + 2 * c[4]) * one);
	int64_t b2 = dsp_round64(c[2] * one), b1 = d1 - 2 * b2, b0 = nb - d1 + b2;
	int64_t a2 = (1 << DSP_CQ) - na + e1, a1 = e1 - 2 * a2;
	const int64_t v[5] = {b0, b1, b2, a1, a2};
	for (int k = 0; k < 5; k++)
		if (v[k] > INT32_MAX || v[k] < INT32_MIN) return false;
	const int64_t unit = (int64_t)1 << DSP_CQ;
	if (!(a2 < unit && -a2 < unit && a1 < unit + a2 && -a1 < unit + a2)) return false;
	double cq[5];
	for (int k = 0; k < 5; k++) cq[k] = (double)v[k] / one;
	if (1 - cq[4] < DSP_FQ_MIN_POLE_GAP || 1 + cq[3] + cq[4] < DSP_FQ_MIN_POLE_W2) return false;
	const double hi = pow(10, DSP_FQ_MAX_DB / 10), lo = 1 / hi;
	const dsp_power_t pq = dsp_power_of(cq), pc = dsp_power_of(c);
	for (int k = 0; k < DSP_FQ_POINTS; k++) {
		double r = dsp_power_at(&pq, phi[k]) / dsp_power_at(&pc, phi[k]);
		if (!(r >= lo && r <= hi)) return false;
	}
	*q = (dsp_fq_t){(int32_t)b0, (int32_t)b1, (int32_t)b2, (int32_t)a1, (int32_t)a2};
	return true;
}

/* One filter alone. */
static inline bool dsp_fq_quantize(const double c[5], double rate, dsp_fq_t *q) {
	double phi[DSP_FQ_POINTS];
	dsp_fq_points(rate, phi);
	return dsp_fq_quantize_at(c, phi, q);
}

/* n Q27 samples through the biquad, in place: DF1, 64-bit accumulation, and
 * first-order error feedback (the remainder of each output's shift is added
 * into the next one, which keeps low filters at high rates quiet). Each
 * output saturates to int32 (+-16.0) and then drops its remainder. The
 * 64-bit accumulator holds inputs up to the rails (+-16): with |b0| + ... +
 * |a2| under 16 it cannot overflow, and the boosted shelves over that, driven
 * with rail inputs (random, and Nyquist runs), reach 0.93 x 2^63 at most
 * (test_fq_accumulator). Then the silence gate (DSP_GATE_RUN).
 *
 * This is the portable form, and the definition: on the R1 dsp_fq_block runs
 * the same arithmetic in assembly (below), which makes the same samples and
 * state (chain_bench verify checks it there). */
static inline void dsp_fq_block_c(const dsp_fq_t *q, dsp_fstate_t *s, int32_t *x, long n) {
	const int32_t b0 = q->b0, b1 = q->b1, b2 = q->b2, a1 = q->a1, a2 = q->a2;
	int32_t x1 = s->x1, x2 = s->x2, y1 = s->y1, y2 = s->y2;
	int64_t e = s->e;
	uint32_t quiet = s->quiet;
	for (long i = 0; i < n; i++) {
		int32_t in = x[i];
		int64_t acc = e + (int64_t)b0 * in + (int64_t)b1 * x1 + (int64_t)b2 * x2 - (int64_t)a1 * y1 -
					  (int64_t)a2 * y2;
		int64_t hi = acc >> DSP_CQ;
		int32_t y = (int32_t)hi; /* one compare for the in-range case */
		if (__builtin_expect(y == hi, 1)) e = acc & (((int64_t)1 << DSP_CQ) - 1);
		else y = hi > 0 ? INT32_MAX : INT32_MIN, e = 0;
		x2 = x1, x1 = in, y2 = y1, y1 = y;
		x[i] = y;
		if (__builtin_expect(!in && (uint32_t)y + (DSP_GATE_LSB - 1) < 2 * DSP_GATE_LSB - 1, 0)) {
			if (++quiet == DSP_GATE_RUN) x1 = x2 = y1 = y2 = 0, e = 0, quiet = 0;
		} else {
			quiet = 0;
		}
	}
	*s = (dsp_fstate_t){x1, x2, y1, y2, e, quiet};
}

#if defined(__mips__) && defined(__mips_isa_rev) && __mips_isa_rev >= 2 && !defined(DSP_FQ_PORTABLE)
/* The usual block, out of line for the rest. */
__attribute__((noinline, unused)) static void dsp_fq_block_gated(const dsp_fq_t *q, dsp_fstate_t *s, int32_t *x, long n) {
	dsp_fq_block_c(q, s, x, n);
}

/* dsp_fq_block_c's arithmetic for MIPS32r2, in the form gcc does not find: 15
 * instructions a sample, against 30.
 *
 * The silence gate stays in dsp_fq_block_c, which takes every block it can
 * act in. A block whose last input is not zero ends with quiet = 0; and if
 * quiet + n <= DSP_GATE_RUN the run cannot reach DSP_GATE_RUN before that
 * sample, so the gate does nothing but that.
 *
 * The accumulator stays in HI/LO from one sample to the next. Its remainder e
 * is acc - (y << DSP_CQ), so the next sample's -a1 y1 term and that
 * subtraction are one msub by a1 + 2^DSP_CQ (|a1| < 2: dsp_fq_quantize's
 * stability check): HI/LO carries e + (y1 << DSP_CQ) between samples, and a
 * saturated output (e = 0) loads y << DSP_CQ. The sums are mod 2^64, which
 * ends on the same accumulator as dsp_fq_block_c's exact one.
 *
 * Samples go in pairs whose halves swap the roles of the two history
 * registers, so nothing moves; an odd count enters at the second half. */
static inline void dsp_fq_block(const dsp_fq_t *q, dsp_fstate_t *s, int32_t *x, long n) {
	if (n <= 0) return;
	if (s->quiet + (uint32_t)n > DSP_GATE_RUN || !x[n - 1]) {
		dsp_fq_block_gated(q, s, x, n);
		return;
	}
	int32_t x1 = s->x1, x2 = s->x2, y1 = s->y1, y2 = s->y2, yn = s->y1;
	int32_t e = (int32_t)s->e, h, l;
	const int32_t one = 1 << DSP_CQ, ak = q->a1 + one;
	const long odd = n & 1;
	if (odd) { /* the second half's roles */
		int32_t t = x1;
		x1 = x2, x2 = t;
		t = y1, y1 = y2, y2 = t;
	}
	/* Byte addresses: an odd count's pairs start one sample early. */
	uintptr_t p = (uintptr_t)x - (uintptr_t)odd * 4, last = (uintptr_t)(x + n) - 8;
	__asm__ volatile(".set push\n\t"
					 ".set noreorder\n\t"
					 "mtlo  %[e]\n\t"
					 "mthi  $0\n\t"
					 "madd  %[yn], %[one]\n\t"
					 "bnez  %[odd], 2f\n\t"
					 "nop\n"
					 /* first half: x1 y1 newest; the input goes to x2, the output to y2 */
					 "1:\n\t"
					 "madd  %[x2], %[b2]\n\t"
					 "lw    %[x2], 0(%[p])\n\t"
					 "madd  %[x1], %[b1]\n\t"
					 "msub  %[y1], %[ak]\n\t"
					 "msub  %[y2], %[a2]\n\t"
					 "madd  %[x2], %[b0]\n\t"
					 "mfhi  %[h]\n\t"
					 "mflo  %[l]\n\t"
					 "srl   %[y2], %[l], 28\n\t"
					 "ins   %[y2], %[h], 4, 28\n\t"
					 "sra   %[h], %[h], 27\n\t"
					 "sra   %[l], %[y2], 31\n\t"
					 "bne   %[h], %[l], 5f\n\t"
					 "sw    %[y2], 0(%[p])\n"
					 /* second half: x2 y2 newest; the input goes to x1, the output to y1 */
					 "2:\n\t"
					 "madd  %[x1], %[b2]\n\t"
					 "lw    %[x1], 4(%[p])\n\t"
					 "madd  %[x2], %[b1]\n\t"
					 "msub  %[y2], %[ak]\n\t"
					 "msub  %[y1], %[a2]\n\t"
					 "madd  %[x1], %[b0]\n\t"
					 "mfhi  %[h]\n\t"
					 "mflo  %[l]\n\t"
					 "srl   %[y1], %[l], 28\n\t"
					 "ins   %[y1], %[h], 4, 28\n\t"
					 "sra   %[h], %[h], 27\n\t"
					 "sra   %[l], %[y1], 31\n\t"
					 "bne   %[h], %[l], 7f\n\t"
					 "sw    %[y1], 4(%[p])\n"
					 "8:\n\t"
					 "bne   %[p], %[last], 1b\n\t"
					 "addiu %[p], %[p], 8\n\t"
					 /* the remainder: acc - (y1 << DSP_CQ) */
					 "msub  %[y1], %[one]\n\t"
					 "b     9f\n\t"
					 "mflo  %[e]\n"
					 /* first half saturated: the rail, and e = 0 */
					 "5:\n\t"
					 "srl   %[l], %[h], 31\n\t"
					 "lui   %[y2], 0x7fff\n\t"
					 "ori   %[y2], %[y2], 0xffff\n\t"
					 "addu  %[y2], %[y2], %[l]\n\t"
					 "sw    %[y2], 0(%[p])\n\t"
					 "b     2b\n\t"
					 "mult  %[y2], %[one]\n"
					 /* second half saturated */
					 "7:\n\t"
					 "srl   %[l], %[h], 31\n\t"
					 "lui   %[y1], 0x7fff\n\t"
					 "ori   %[y1], %[y1], 0xffff\n\t"
					 "addu  %[y1], %[y1], %[l]\n\t"
					 "sw    %[y1], 4(%[p])\n\t"
					 "b     8b\n\t"
					 "mult  %[y1], %[one]\n"
					 "9:\n\t"
					 ".set pop"
					 : [p] "+r"(p), [x1] "+r"(x1), [x2] "+r"(x2), [y1] "+r"(y1), [y2] "+r"(y2), [e] "+r"(e),
					   [h] "=&r"(h), [l] "=&r"(l)
					 : [last] "r"(last), [b0] "r"(q->b0), [b1] "r"(q->b1), [b2] "r"(q->b2), [ak] "r"(ak),
					   [a2] "r"(q->a2), [one] "r"(one), [yn] "r"(yn), [odd] "r"(odd)
					 : "hi", "lo", "memory");
	*s = (dsp_fstate_t){x1, x2, y1, y2, (uint32_t)e, 0};
}
#else
static inline void dsp_fq_block(const dsp_fq_t *q, dsp_fstate_t *s, int32_t *x, long n) {
	dsp_fq_block_c(q, s, x, n);
}
#endif

/* A filter dsp_fq_quantize turns down: the delta form, two integrators with d
 * = z - 1 in place of z. With H = b0 + (n1 d + n0) / (d^2 + k1 d + k0), one
 * sample is
 *
 *     y = b0 x + s1,  s1 += s2 + n1 x - k1 s1,  s2 += n0 x - k0 s1
 *
 * the same five multiplies as the DF1, but by the small numbers themselves:
 * k1 = 2 + a1 (~w0 / Q) and k0 = 1 + a1 + a2 (~w0^2: 5e-8 for a 20 Hz shelf at
 * 384 kHz), which Q3.28 coefficients only hold as the difference of large
 * ones, keep 15 bits or more here. f and g are the states' scales. */
typedef struct {
	int32_t b0, n1, n0, k1, k0;
	int32_t f, g;
} dsp_sv_t;

/* s1 has f bits of fraction under a Q27 step, s2 has f + g. r is what the
 * last 32-bit view of s1 left out, added into the next one. x1 and x2 are the
 * last two inputs, which no sample needs: dsp_sv_carry does. All zero is
 * silence. */
typedef struct {
	int64_t s1, s2;
	uint32_t r;
	int32_t x1, x2;
} dsp_svstate_t;

/* c (b0 b1 b2 a1 a2, a0 = 1) in the delta form. False for a filter it is not
 * for: the poles must be low and inside the unit circle, as those of every
 * filter of the settings' range that dsp_fq_quantize turns down are.
 *
 * The scales keep both states inside 64 bits whatever the input is, so the
 * loop has nothing to check but its output. s1 is the output less b0 x: at
 * most 2^31 (a rail) times the sum of that response's magnitudes, its L1. p
 * is about the response's peak: L1 + b0 is under 8 where p < 4 and b0 < 2 (29
 * bits of fraction), under 16 where p < 5 (28), and under 43 at the worst, a
 * 12 dB shelf with Q 10 (26). s2 is under (k1 + sqrt(k0)) times as much, and
 * g makes up for that factor. test_sv_rails plays each filter of the grid
 * the input that reaches its L1. */
static inline bool dsp_sv_design(const double c[5], dsp_sv_t *q) {
	const double k1 = 2 + c[3], k0 = 1 + c[3] + c[4];
	const double n1 = c[1] - c[0] * c[3], n0 = c[0] + c[1] + c[2] - c[0] * k0;
	if (!(k0 > 0 && k1 > k0 && fabs(c[0]) < 4.5)) return false; /* k1 > k0 is a2 < 1 */
	const double w = sqrt(k0), top = k1 + w;
	if (!(top < 0.125 && top > 0x1p-20)) return false;
	const double p = fabs(n0) / k0 * (k1 < w ? w / k1 : 1) + fabs(n1) / k1;
	if (!(p < 48)) return false;
	const int f = p < 4 && fabs(c[0]) < 2 ? 29 : p < 5 ? 28 : 26;
	int g = 3;
	while (ldexp(top, g + 1) <= 1) g++;
	*q = (dsp_sv_t){(int32_t)dsp_round64(ldexp(c[0], f)), (int32_t)dsp_round64(ldexp(n1, f)),
					(int32_t)dsp_round64(ldexp(n0, f + g)), (int32_t)dsp_round64(ldexp(k1, 32)),
					(int32_t)dsp_round64(ldexp(k0, 32 + g)), f, g};
	return true;
}

/* The biquad q runs (b0 b1 b2 a1 a2, a0 = 1). */
static inline void dsp_sv_coefs(const dsp_sv_t *q, double c[5]) {
	const double b0 = ldexp(q->b0, -q->f), n1 = ldexp(q->n1, -q->f), n0 = ldexp(q->n0, -q->f - q->g);
	const double k1 = ldexp(q->k1, -32), k0 = ldexp(q->k0, -32 - q->g);
	c[0] = b0, c[3] = k1 - 2, c[4] = 1 - k1 + k0;
	c[1] = n1 + b0 * c[3], c[2] = n0 - n1 + b0 * c[4];
}

/* n Q27 samples through q, in place, each output rounded to nearest and
 * saturated to int32; the states keep the exact values, so a clipped output
 * leaves nothing behind.
 *
 * k1 and k0 multiply a 32-bit view of s1, its top word (8 to 64 sample
 * steps): what the view leaves out goes into the next one, so its error is
 * shaped by 1 - z^-1 and, after the poles, adds under 0.3 dB to the output's
 * rounding (test_sv_noise).
 *
 * This is the portable form, and the definition: on the R1 dsp_sv_block runs
 * the same arithmetic in assembly. */
static inline void dsp_sv_block_c(const dsp_sv_t *q, dsp_svstate_t *s, int32_t *x, long n) {
	if (n <= 0) return;
	const int32_t last = x[n - 1], prev = n > 1 ? x[n - 2] : s->x1;
	const int32_t b0 = q->b0, n1 = q->n1, n0 = q->n0, k1 = q->k1, k0 = q->k0;
	const int f = q->f, g = q->g;
	const int64_t half = (int64_t)1 << (f - 1);
	int64_t s1 = s->s1, s2 = s->s2;
	uint32_t r = s->r;
	for (long i = 0; i < n; i++) {
		const int32_t in = x[i];
		r += (uint32_t)s1;
		const int32_t v = (int32_t)(s1 >> 32) + (r < (uint32_t)s1);
		x[i] = dsp_sat32((s1 + (int64_t)b0 * in + half) >> f);
		s1 += (s2 >> g) + (int64_t)n1 * in - (int64_t)k1 * v;
		s2 += (int64_t)n0 * in - (int64_t)k0 * v;
	}
	*s = (dsp_svstate_t){s1, s2, r, last, prev};
}

#if defined(__mips__) && defined(__mips_isa_rev) && __mips_isa_rev >= 2 && !defined(DSP_FQ_PORTABLE)
/* dsp_sv_block_c's arithmetic for MIPS32r2: 39 instructions a sample. */
static inline void dsp_sv_block(const dsp_sv_t *q, dsp_svstate_t *s, int32_t *x, long n) {
	if (n <= 0) return;
	const int32_t in1 = x[n - 1], in2 = n > 1 ? x[n - 2] : s->x1;
	int32_t s1h = (int32_t)(s->s1 >> 32), s2h = (int32_t)(s->s2 >> 32);
	uint32_t s1l = (uint32_t)s->s1, s2l = (uint32_t)s->s2, r = s->r;
	int32_t in, v, h, l, t;
	int32_t *p = x, *const last = x + n - 1;
	/* sllv takes its count mod 32, so -f is 32 - f. */
	__asm__ volatile(".set push\n\t"
					 ".set noreorder\n"
					 "1:\n\t"
					 "lw    %[in], 0(%[p])\n\t"
					 /* the output: s1 + b0 x, rounded, >> f */
					 "mtlo  %[s1l]\n\t"
					 "mthi  %[s1h]\n\t"
					 "madd  %[in], %[b0]\n\t"
					 "madd  %[half], %[one]\n\t"
					 /* the view of s1 */
					 "addu  %[r], %[r], %[s1l]\n\t"
					 "sltu  %[t], %[r], %[s1l]\n\t"
					 "addu  %[v], %[s1h], %[t]\n\t"
					 "mfhi  %[h]\n\t"
					 "mflo  %[l]\n\t"
					 "mtlo  %[s1l]\n\t"
					 "mthi  %[s1h]\n\t"
					 "madd  %[in], %[n1]\n\t"
					 "msub  %[v], %[k1]\n\t"
					 "srlv  %[l], %[l], %[f]\n\t"
					 "sllv  %[t], %[h], %[nf]\n\t"
					 "or    %[l], %[l], %[t]\n\t"
					 "srav  %[h], %[h], %[f1]\n\t"
					 "sra   %[t], %[l], 31\n\t"
					 "bne   %[h], %[t], 5f\n\t"
					 "sw    %[l], 0(%[p])\n"
					 "2:\n\t"
					 /* s1 += s2 >> g */
					 "mflo  %[s1l]\n\t"
					 "mfhi  %[s1h]\n\t"
					 "mtlo  %[s2l]\n\t"
					 "mthi  %[s2h]\n\t"
					 "madd  %[in], %[n0]\n\t"
					 "msub  %[v], %[k0]\n\t"
					 "srlv  %[l], %[s2l], %[g]\n\t"
					 "sllv  %[t], %[s2h], %[ng]\n\t"
					 "or    %[l], %[l], %[t]\n\t"
					 "srav  %[h], %[s2h], %[g]\n\t"
					 "addu  %[s1l], %[s1l], %[l]\n\t"
					 "sltu  %[t], %[s1l], %[l]\n\t"
					 "addu  %[s1h], %[s1h], %[h]\n\t"
					 "addu  %[s1h], %[s1h], %[t]\n\t"
					 "mflo  %[s2l]\n\t"
					 "mfhi  %[s2h]\n\t"
					 "bne   %[p], %[last], 1b\n\t"
					 "addiu %[p], %[p], 4\n\t"
					 "b     9f\n\t"
					 "nop\n"
					 /* out of range: the rail of h's sign */
					 "5:\n\t"
					 "srl   %[t], %[h], 31\n\t"
					 "lui   %[l], 0x7fff\n\t"
					 "ori   %[l], %[l], 0xffff\n\t"
					 "addu  %[l], %[l], %[t]\n\t"
					 "b     2b\n\t"
					 "sw    %[l], 0(%[p])\n"
					 "9:\n\t"
					 ".set pop"
					 : [p] "+r"(p), [s1h] "+r"(s1h), [s1l] "+r"(s1l), [s2h] "+r"(s2h), [s2l] "+r"(s2l), [r] "+r"(r),
					   [in] "=&r"(in), [v] "=&r"(v), [h] "=&r"(h), [l] "=&r"(l), [t] "=&r"(t)
					 : [last] "r"(last), [b0] "r"(q->b0), [n1] "r"(q->n1), [n0] "r"(q->n0), [k1] "r"(q->k1),
					   [k0] "r"(q->k0), [f] "r"(q->f), [nf] "r"(-q->f), [f1] "r"(q->f - 1), [g] "r"(q->g),
					   [ng] "r"(-q->g), [half] "r"(1 << (q->f - 1)), [one] "r"(1)
					 : "hi", "lo", "memory");
	*s = (dsp_svstate_t){(int64_t)((uint64_t)(uint32_t)s1h << 32 | s1l), (int64_t)((uint64_t)(uint32_t)s2h << 32 | s2l),
						 r, in1, in2};
}
#else
static inline void dsp_sv_block(const dsp_sv_t *q, dsp_svstate_t *s, int32_t *x, long n) {
	dsp_sv_block_c(q, s, x, n);
}
#endif

/* The state q goes on from where was had got to with from, its whole past
 * (inputs and outputs) times ratio: what carrying a DF1's history over does,
 * exactly. The last two outputs come back out of was's state, and q's state
 * is the one that has those and the last two inputs behind it. */
static inline void dsp_sv_carry(const dsp_sv_t *from, const dsp_svstate_t *was, const dsp_sv_t *q, double ratio,
								dsp_svstate_t *s) {
	const double b0 = ldexp(from->b0, -from->f), n1 = ldexp(from->n1, -from->f);
	const double n0 = ldexp(from->n0, -from->f - from->g);
	const double k1 = ldexp(from->k1, -32), k0 = ldexp(from->k0, -32 - from->g), det = 1 - k1 + k0;
	const double x[2] = {was->x1, was->x2};
	double s1 = ldexp((double)was->s1, -from->f), s2 = ldexp((double)was->s2, -from->f - from->g), y[2];
	for (int i = 0; i < 2; i++) { /* a sample back: s1 and s2 as they were before input x[i] */
		const double p1 = (s1 - s2 + (n0 - n1) * x[i]) / det;
		s2 = s2 - n0 * x[i] + k0 * p1;
		s1 = p1;
		y[i] = b0 * x[i] + p1;
	}
	double c[5];
	dsp_sv_coefs(q, c);
	const double m0 = ldexp(q->n0, -q->f - q->g), l0 = ldexp(q->k0, -32 - q->g), p1 = y[0] - c[0] * x[0];
	s1 = c[1] * x[0] + c[2] * x[1] - c[3] * y[0] - c[4] * y[1];
	/* s1 = p1 + p2 + n1 x - k1 p1, where p1 and p2 are s1 and s2 from before
	 * the last input. */
	const double p2 = s1 - p1 - ldexp(q->n1, -q->f) * x[0] + ldexp(q->k1, -32) * p1;
	s2 = p2 + m0 * x[0] - l0 * p1;
	/* An eighth of the states' range (an output of 16 times full scale or
	 * more): no chain's headroom lets one so loud through, and under it the
	 * new poles' ringing and any input on top stay in range. */
	const double lim = 0x1p60, t1 = ldexp(s1 * ratio, q->f), t2 = ldexp(s2 * ratio, q->f + q->g);
	if (!(fabs(t1) < lim && fabs(t2) < lim)) {
		*s = (dsp_svstate_t){0};
		return;
	}
	*s = (dsp_svstate_t){dsp_round64(t1), dsp_round64(t2), 0, dsp_sat32(dsp_round64(x[0] * ratio)),
						 dsp_sat32(dsp_round64(x[1] * ratio))};
}

/* g as a Q4.27 gain, rounded; saturates at +-16.0. */
static inline int32_t dsp_gain_q(double g) {
	double v = g * (double)(1 << DSP_Q);
	if (v >= 2147483647.0) return INT32_MAX;
	if (v <= -2147483648.0) return INT32_MIN;
	return v == v ? (int32_t)dsp_round64(v) : 0;
}

/* x * g (g Q4.27), rounded to nearest (halves up), saturating. */
static inline int32_t dsp_gain_mul(int32_t x, int32_t g) {
	return dsp_sat32(((int64_t)x * g + (1 << (DSP_Q - 1))) >> DSP_Q);
}

/* dsp_gain_mul where the product cannot leave int32: x from dsp_q_from_s32
 * and 0 <= g <= INT32_MAX, or 0 <= g <= 1 << DSP_Q. */
static inline int32_t dsp_gain_mul_fit(int32_t x, int32_t g) {
	return (int32_t)(((int64_t)x * g + (1 << (DSP_Q - 1))) >> DSP_Q);
}

/* dsp_gain_mul_fit(dsp_q_from_s32(v), g2 / 2), for 0 <= g2 / 2 < 2^30 and g2
 * even: v without its low bits is the sample times 16 and g2 the gain times 2,
 * so the product's top word is the shifted result, and one read of it does
 * (no low word to fetch and join on). */
static inline int32_t dsp_gain_from_s32(int32_t v, int32_t g2) {
	return (int32_t)(((int64_t)(v & ~((1 << (31 - DSP_Q)) - 1)) * g2 + ((int64_t)1 << 31)) >> 32);
}

/* dsp_q_to_s32(dsp_gain_mul(x, g)), with the one test for both saturations:
 * the product's 64 bits fit a Q27 sample that fits s32 if its top ten bits are
 * its sign, as the sample's top bit then is. */
static inline int32_t dsp_gain_to_s32(int32_t x, int32_t g) {
	int64_t acc = (int64_t)x * g + (1 << (DSP_Q - 1));
	int32_t h = (int32_t)(acc >> 32), y = (int32_t)(acc >> DSP_Q);
	if (__builtin_expect(h >> (DSP_Q - 5) != y >> 31, 0)) return h < 0 ? INT32_MIN : INT32_MAX;
	return y * (1 << (31 - DSP_Q));
}

/* An s32 sample (+-1.0 full scale) as Q27. */
static inline int32_t dsp_q_from_s32(int32_t v) {
	return v >> (31 - DSP_Q);
}

/* A Q27 sample as s32, saturating. */
static inline int32_t dsp_q_to_s32(int32_t v) {
	if (v > INT32_MAX >> (31 - DSP_Q)) return INT32_MAX;
	if (v < INT32_MIN >> (31 - DSP_Q)) return INT32_MIN;
	return v * (1 << (31 - DSP_Q));
}

/* A Q27 sample as the speed stage's 16 bits, where full scale is 32767 both
 * ways: clamped to +-1.0 and truncated toward zero, as sonic's own float
 * interface does it (with four float operations a sample). */
static inline int16_t dsp_q_to_sonic(int32_t v) {
	const int32_t one = 1 << DSP_Q;
	v = v > one ? one : v < -one ? -one : v;
	return (int16_t)(((int64_t)v * (32767 << (32 - DSP_Q)) + (uint32_t)(v >> 31)) >> 32);
}

/* And back, as s32: s x 2^31 / 32767, to within 2 of its steps. */
static inline int32_t dsp_s32_from_sonic(int16_t s) {
	return s == INT16_MIN ? INT32_MIN : s * 65538;
}

/* A Q27 sample as float, 1.0 full scale. */
static inline float dsp_q_to_float(int32_t v) {
	return (float)v * (1.0f / (float)(1 << DSP_Q));
}

/* a + (b - a) * t, t Q27 in [0, 1 << 27]: a at 0, b at 1 << 27, between them
 * rounded down. */
static inline int32_t dsp_q_mix(int32_t a, int32_t b, int32_t t) {
	return (int32_t)(a + ((((int64_t)b - a) * t) >> DSP_Q));
}

#endif
