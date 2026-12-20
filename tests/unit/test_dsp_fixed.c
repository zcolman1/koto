#include "src/engine/dsp.h"
#include "src/engine/dsp_fixed.h"
#include "test.h"

#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* The fixed-point kernel against double, over the whole range the settings
 * allow: every filter type at hz x gain x Q x rate, designed with dsp.c's
 * formulas. The bars are the user's (the spec's B2, with rulings R4 and R5):
 * every filter of the strict region (Q <= 4, hz >= 40, rate <= 96 kHz) runs
 * in integer within 0.05 dB, any other integer filter within 0.1 dB, and the
 * rest in the delta form (dsp_sv_block) within 0.01 dB and no noisier than the
 * double filter it replaced; the DF1's noise below -120 dBFS;
 * silence back to exact zero no later than 0.5 s after the double filter
 * would be under 16 steps; saturation without wrapping. */

#define FS ((double)(1 << DSP_Q)) /* Q27 full scale */

static const uint32_t RATES[] = {44100, 48000, 88200, 96000, 176400, 192000, 352800, 384000};
static const uint16_t HZ[] = {20, 25, 40, 63, 100, 250, 1000, 4000, 10000, 16000, 20000};
static const int16_t GAIN_TDB[] = {-120, -60, -1, 1, 60, 120};
static const uint16_t Q_X100[] = {10, 50, 71, 141, 400, 1000};
#define N_OF(a) (sizeof a / sizeof a[0])
#define GRID_MAX (3 * N_OF(HZ) * N_OF(GAIN_TDB) * N_OF(Q_X100) * N_OF(RATES))

typedef struct {
	dsp_eq_band_t b;
	uint32_t rate;
} filt_t;

/* Every filter of the grid that dsp.c's effective() keeps (hz below 0.45 x
 * rate), in a static array; the count. */
static bool dsp_full(void) {
	const char *e = getenv("R1_DSP_FULL");
	return e && e[0] && strcmp(e, "0") != 0;
}

static size_t grid(const filt_t **out) {
	static filt_t g[GRID_MAX];
	static size_t n;
	if (!n) {
		bool full = dsp_full();
		for (int t = DSP_EQ_PEAK; t <= DSP_EQ_HIGH_SHELF; t++)
			for (size_t h = 0; h < N_OF(HZ); h++) {
				if (!full && (h != 0 && h != 2 && h != 5 && h != 6 && h != 9)) continue;
				for (size_t a = 0; a < N_OF(GAIN_TDB); a++) {
					if (!full && (a != 0 && a != 2 && a != 5)) continue;
					for (size_t q = 0; q < N_OF(Q_X100); q++) {
						if (!full && (q != 0 && q != 2 && q != 4 && q != 5)) continue;
						for (size_t r = 0; r < N_OF(RATES); r++) {
							if (!full && (r != 0 && r != 3 && r != 7)) continue;
							if ((uint64_t)HZ[h] * 100 < (uint64_t)RATES[r] * 45)
								g[n++] = (filt_t){{true, (dsp_eq_type_t)t, HZ[h], GAIN_TDB[a], Q_X100[q]}, RATES[r]};
						}
					}
				}
			}
	}
	*out = g;
	return n;
}

/* The region with the tighter response bar. */
static bool strict(const filt_t *f) {
	return f->b.q_x100 <= 400 && f->b.hz >= 40 && f->rate <= 96000;
}

/* A filter near the integer kernel's worst cases, low, sharp and boosted or
 * cut at any rate (at the high rates most of them run in the delta form):
 * test_fq_noise runs every one that runs in integer. */
static bool near_worst(const filt_t *f) {
	return f->b.hz <= 40 && f->b.q_x100 >= 141 && abs(f->b.gain_tdb) >= 60;
}

static void describe(const filt_t *f) {
	static const char *type[] = {"peak", "low shelf", "high shelf"};
	fprintf(stderr, "%s %u Hz %+.1f dB Q %.2f at %u Hz", type[f->b.type], f->b.hz, f->b.gain_tdb / 10.0,
			f->b.q_x100 / 100.0, f->rate);
}

/* dsp.c's design(), copied: the cookbook's coefficients b0 b1 b2 a1 a2 (a0
 * = 1), with its Q-based alpha for the shelves too. */
static void design(const dsp_eq_band_t *b, uint32_t rate, double c[5]) {
	double A = pow(10, b->gain_tdb / 400.0), w0 = 2 * M_PI * b->hz / rate;
	double cw = cos(w0), alpha = sin(w0) / (2 * (b->q_x100 / 100.0)), sa = 2 * sqrt(A) * alpha;
	double b0, b1, b2, a0, a1, a2;
	switch (b->type) {
	case DSP_EQ_PEAK:
		b0 = 1 + alpha * A, b1 = -2 * cw, b2 = 1 - alpha * A;
		a0 = 1 + alpha / A, a1 = -2 * cw, a2 = 1 - alpha / A;
		break;
	case DSP_EQ_LOW_SHELF:
		b0 = A * ((A + 1) - (A - 1) * cw + sa), b1 = 2 * A * ((A - 1) - (A + 1) * cw);
		b2 = A * ((A + 1) - (A - 1) * cw - sa);
		a0 = (A + 1) + (A - 1) * cw + sa, a1 = -2 * ((A - 1) + (A + 1) * cw), a2 = (A + 1) + (A - 1) * cw - sa;
		break;
	default:
		b0 = A * ((A + 1) + (A - 1) * cw + sa), b1 = -2 * A * ((A - 1) + (A + 1) * cw);
		b2 = A * ((A + 1) + (A - 1) * cw - sa);
		a0 = (A + 1) - (A - 1) * cw + sa, a1 = 2 * ((A - 1) - (A + 1) * cw), a2 = (A + 1) - (A - 1) * cw - sa;
		break;
	}
	c[0] = b0 / a0, c[1] = b1 / a0, c[2] = b2 / a0, c[3] = a1 / a0, c[4] = a2 / a0;
}

/* f's design, and whether it runs in integer: its quantized coefficients. */
static bool quantized(const filt_t *f, double c[5], dsp_fq_t *q) {
	design(&f->b, f->rate, c);
	return dsp_fq_quantize(c, f->rate, q);
}

/* q's coefficients as doubles (exact). */
static void fq_double(const dsp_fq_t *q, double c[5]) {
	const int32_t v[5] = {q->b0, q->b1, q->b2, q->a1, q->a2};
	for (int k = 0; k < 5; k++) c[k] = ldexp(v[k], -DSP_CQ);
}

/* |H|^2 at hz, in the cookbook's sin^2(w/2) form (as dsp_power_at),
 * which keeps its precision at low frequencies. */
static double power(const double c[5], double hz, double rate) {
	double s = sin(M_PI * hz / rate), phi = s * s;
	double nb = c[0] + c[1] + c[2], na = 1 + c[3] + c[4];
	return (nb * nb - 4 * (c[0] * c[1] + 4 * c[0] * c[2] + c[1] * c[2]) * phi + 16 * c[0] * c[2] * phi * phi) /
		   (na * na - 4 * (c[3] + 4 * c[4] + c[3] * c[4]) * phi + 16 * c[4] * phi * phi);
}

/* The double DF1 reference, in place on Q27 values held as doubles. */
typedef struct {
	double x1, x2, y1, y2;
} ref_state_t;

static void ref_block(const double c[5], ref_state_t *s, double *x, long n) {
	for (long i = 0; i < n; i++) {
		double y = c[0] * x[i] + c[1] * s->x1 + c[2] * s->x2 - c[3] * s->y1 - c[4] * s->y2;
		s->x2 = s->x1, s->x1 = x[i], s->y2 = s->y1, s->y1 = y;
		x[i] = y;
	}
}

static uint32_t xorshift(uint32_t *s) {
	*s ^= *s << 13, *s ^= *s >> 17, *s ^= *s << 5;
	return *s;
}

/* Seeded white noise at -6 dBFS (uniform, peak half of full scale), Q27. */
static void fill_noise(int32_t *x, long n, uint32_t seed) {
	for (long i = 0; i < n; i++) x[i] = (int32_t)(xorshift(&seed) >> 5) - (1 << 26);
}

static void fill_sine(int32_t *x, long n, double hz, uint32_t rate, double amp) {
	for (long i = 0; i < n; i++) x[i] = (int32_t)lrint(amp * FS * sin(2 * M_PI * hz * i / rate));
}

static void test_fq_quantize_whole_range(void) {
	const filt_t *g;
	size_t n = grid(&g);
	int failures = test_failures;
	CHECK(n > (dsp_full() ? 9000u : 400u));
	/* The filters turned down for the delta form, by frequency, rate and Q. */
	size_t fallback = 0, by_hz[N_OF(HZ)] = {0}, by_rate[N_OF(RATES)] = {0}, by_q[N_OF(Q_X100)] = {0};
	for (size_t i = 0; i < n; i++) {
		double c[5];
		dsp_fq_t q;
		if (quantized(&g[i], c, &q)) continue;
		if (strict(&g[i])) {
			fprintf(stderr, "dsp_fq_quantize refuses a strict-region filter: ");
			describe(&g[i]);
			fprintf(stderr, "\n");
			CHECK(false);
		}
		fallback++;
		for (size_t k = 0; k < N_OF(HZ); k++) by_hz[k] += HZ[k] == g[i].b.hz;
		for (size_t k = 0; k < N_OF(RATES); k++) by_rate[k] += RATES[k] == g[i].rate;
		for (size_t k = 0; k < N_OF(Q_X100); k++) by_q[k] += Q_X100[k] == g[i].b.q_x100;
	}
	if (fallback >= n / 4 || test_failures > failures) {
		fprintf(stderr, "dsp_fixed: %zu of %zu grid filters run in the delta form; by Hz", fallback, n);
		for (size_t k = 0; k < N_OF(HZ); k++)
			if (by_hz[k]) fprintf(stderr, " %u:%zu", HZ[k], by_hz[k]);
		fprintf(stderr, "; by rate");
		for (size_t k = 0; k < N_OF(RATES); k++)
			if (by_rate[k]) fprintf(stderr, " %u:%zu", RATES[k], by_rate[k]);
		fprintf(stderr, "; by Q");
		for (size_t k = 0; k < N_OF(Q_X100); k++)
			if (by_q[k]) fprintf(stderr, " %.2f:%zu", Q_X100[k] / 100.0, by_q[k]);
		fprintf(stderr, "\n");
	}
	CHECK(fallback < n / 4);
	/* Its refusals: a coefficient out of +-8, poles on or outside the unit
	 * circle, NaN, a response Q3.28 cannot hold, poles too close to the
	 * circle for the error feedback. */
	dsp_fq_t q;
	CHECK(!dsp_fq_quantize((const double[5]){8, 0, 0, 0, 0}, 48000, &q));
	CHECK(!dsp_fq_quantize((const double[5]){1, -8.5, 0, 0, 0}, 48000, &q));
	CHECK(!dsp_fq_quantize((const double[5]){1, 0, 0, 0, 1}, 48000, &q));
	CHECK(!dsp_fq_quantize((const double[5]){1, 0, 0, -1.5, 0.5}, 48000, &q));
	CHECK(!dsp_fq_quantize((const double[5]){NAN, 0, 0, 0, 0}, 48000, &q));
	double c[5];
	CHECK(!quantized(&(filt_t){{true, DSP_EQ_HIGH_SHELF, 20, -120, 1000}, 384000}, c, &q));
	CHECK(!quantized(&(filt_t){{true, DSP_EQ_LOW_SHELF, 20, 120, 1000}, 352800}, c, &q));
	CHECK(dsp_fq_quantize((const double[5]){1, 0, 0, 0, 0}, 48000, &q));
	CHECK(q.b0 == 1 << DSP_CQ && q.b1 == 0 && q.b2 == 0 && q.a1 == 0 && q.a2 == 0);
}

/* A sine of hz through q, measured over the last of 4 s (a whole number of
 * cycles: hz is whole): the gain in dB. */
static double sine_gain_db(const dsp_fq_t *q, double hz, uint32_t rate) {
	long n = 4 * (long)rate;
	int32_t *x = malloc(sizeof *x * n);
	CHECK(x != NULL);
	if (!x) return 0;
	fill_sine(x, n, hz, rate, 0.5);
	double in = 0, out = 0;
	for (long i = n - rate; i < n; i++) in += (double)x[i] * x[i];
	dsp_fstate_t s = {0};
	dsp_fq_block(q, &s, x, n);
	for (long i = n - rate; i < n; i++) out += (double)x[i] * x[i];
	free(x);
	return 10 * log10(out / in);
}

static void test_fq_response(void) {
	const filt_t *g;
	size_t n = grid(&g);
	/* The worst deviation per region: its size, filter and frequency. */
	double worst[2] = {0, 0}, worst_hz[2] = {0, 0};
	size_t worst_i[2] = {0, 0}, over[2] = {0, 0};
	const double bar[2] = {0.1, 0.05};
	for (size_t i = 0; i < n; i++) {
		double c[5], cq[5];
		dsp_fq_t q;
		if (!quantized(&g[i], c, &q)) continue;
		fq_double(&q, cq);
		int r = strict(&g[i]);
		double top = 0.45 * g[i].rate, w = 0, w_hz = 0;
		for (int k = 0; k < 64; k++) {
			double hz = 20 * pow(top / 20, k / 63.0);
			double d = fabs(10 * log10(power(cq, hz, g[i].rate) / power(c, hz, g[i].rate)));
			if (d > w) w = d, w_hz = hz;
		}
		if (w > bar[r]) over[r]++;
		if (w > worst[r]) worst[r] = w, worst_hz[r] = w_hz, worst_i[r] = i;
	}
	for (int r = 0; r < 2; r++)
		if (worst[r] > bar[r]) {
			fprintf(stderr, "response: %zu filters over %.2f dB, the worst %.3f dB at %.1f Hz: ", over[r], bar[r],
					worst[r], worst_hz[r]);
			describe(&g[worst_i[r]]);
			fprintf(stderr, "\n");
		}
	CHECK(worst[1] <= 0.05);
	CHECK(worst[0] <= 0.1);

	/* The analytic response is the block's: sines through dsp_fq_block on
	 * each region's worst filter and two fixed ones, at its frequency and at
	 * its worst one. */
	const filt_t fixed[] = {
		{{true, DSP_EQ_PEAK, 1000, 120, 71}, 48000},
		{{true, DSP_EQ_PEAK, 40, 120, 400}, 96000},
		{{true, DSP_EQ_HIGH_SHELF, 250, 120, 141}, 384000},
	};
	const filt_t *pick[] = {&g[worst_i[0]], &g[worst_i[1]], &fixed[0], &fixed[1], &fixed[2]};
	const double pick_hz[] = {worst_hz[0], worst_hz[1], 3000, 45, 300};
	for (size_t p = 0; p < N_OF(pick); p++) {
		const filt_t *f = pick[p];
		double c[5], cq[5];
		dsp_fq_t q;
		CHECK(quantized(f, c, &q));
		fq_double(&q, cq);
		const double hz[2] = {f->b.hz, round(pick_hz[p])};
		for (int k = 0; k < 2; k++) {
			double got = sine_gain_db(&q, hz[k], f->rate);
			double designed = 10 * log10(power(c, hz[k], f->rate));
			double model = 10 * log10(power(cq, hz[k], f->rate));
			CHECK(fabs(got - model) < 0.01);
			if (fabs(got - designed) > bar[strict(f)]) {
				fprintf(stderr, "response: a %.0f Hz sine is %.3f dB off through ", hz[k], got - designed);
				describe(f);
				fprintf(stderr, "\n");
			}
			CHECK(fabs(got - designed) <= bar[strict(f)]);
		}
	}
}

/* The RMS (dBFS) of dsp_fq_block's output minus the double DF1 of the same
 * quantized coefficients, in in, after the first 0.5 s; x is n of scratch. */
static double noise_dbfs(const dsp_fq_t *q, const int32_t *in, int32_t *x, long n, uint32_t rate) {
	double c[5];
	fq_double(q, c);
	memcpy(x, in, sizeof *x * n);
	dsp_fstate_t s = {0};
	dsp_fq_block(q, &s, x, n);
	double x1 = 0, x2 = 0, y1 = 0, y2 = 0, sum = 0; /* ref_block's, in registers */
	for (long i = 0; i < n; i++) {
		double y = c[0] * in[i] + c[1] * x1 + c[2] * x2 - c[3] * y1 - c[4] * y2;
		x2 = x1, x1 = in[i], y2 = y1, y1 = y;
		if (i >= rate / 2) sum += (x[i] - y) * (x[i] - y);
	}
	return 10 * log10(sum / (n - rate / 2) / (FS * FS) + 1e-300);
}

/* Over every integer filter among the worst cases, and a sample of the
 * rest, on four inputs: a -60 dBFS sine, -6 dBFS noise, the noise with three
 * zero samples every 0.25 s, and quiet 16-bit noise (+-2 of its steps). */
static void test_fq_noise(void) {
	const filt_t *g;
	size_t n = grid(&g);
	enum { INPUTS = 4 };
	static const char *name[INPUTS] = {"sine", "noise", "gapped noise", "quiet noise"};
	int32_t *in[N_OF(RATES)][INPUTS];
	for (size_t r = 0; r < N_OF(RATES); r++) {
		long len = 2 * (long)RATES[r];
		for (int k = 0; k < INPUTS; k++) {
			in[r][k] = malloc(sizeof *in[r][k] * len);
			CHECK(in[r][k] != NULL);
			if (!in[r][k]) return;
		}
		fill_sine(in[r][0], len, 997, RATES[r], 0.001); /* -60 dBFS */
		fill_noise(in[r][1], len, 2026);
		memcpy(in[r][2], in[r][1], sizeof *in[r][2] * len);
		for (long i = 0; i + 3 <= len; i += RATES[r] / 4) in[r][2][i] = in[r][2][i + 1] = in[r][2][i + 2] = 0;
		uint32_t seed = 7;
		for (long i = 0; i < len; i++) in[r][3][i] = ((int32_t)(xorshift(&seed) % 5) - 2) * (1 << (DSP_Q - 15));
	}
	int32_t *x = malloc(sizeof *x * 2 * RATES[N_OF(RATES) - 1]);
	CHECK(x != NULL);
	if (!x) return;
	size_t over = 0, ran = 0;
	for (size_t i = 0; i < n; i++) {
		if (!near_worst(&g[i]) && i % 41) continue;
		double c[5];
		dsp_fq_t q;
		if (!quantized(&g[i], c, &q)) continue;
		size_t r = 0;
		while (RATES[r] != g[i].rate) r++;
		long len = 2 * (long)RATES[r];
		ran++;
		for (int k = 0; k < INPUTS; k++) {
			double e = noise_dbfs(&q, in[r][k], x, len, g[i].rate);
			if (e < -120) continue;
			over++;
			fprintf(stderr, "noise: %.1f dBFS (%s) through ", e, name[k]);
			describe(&g[i]);
			fprintf(stderr, "\n");
		}
	}
	CHECK(ran > (dsp_full() ? 400u : 20u));
	CHECK(over == 0);
	free(x);
	for (size_t r = 0; r < N_OF(RATES); r++)
		for (int k = 0; k < INPUTS; k++) free(in[r][k]);
}

/* A filter's run into silence: 1 s of the noise, then zeros, through
 * dsp_fq_block and through the double DF1 of the same coefficients. */
typedef struct {
	bool integer;          /* dsp_fq_quantize took it (else nothing below is set) */
	double zero_at;        /* s into the zeros: the integer output is zero from here on (INFINITY: not by 12 s) */
	double deadline;       /* 0.5 s after the double output is last 16 steps or more */
	double tail_rms_dbfs;  /* integer minus double while the double is 16 steps or more */
	double tail_peak_dbfs; /* (-INFINITY: never) */
} tail_t;

/* Every grid filter's tail, run once for the tests that read them. The
 * zeros run until the integer history is zero (its output is then zero for
 * good) and the double output has been under 16 steps for 1/8 s, more than
 * a period of any of the filters' poles, so it decays from there; or 12 s. */
static const tail_t *tails(void) {
	static tail_t *t;
	if (t) return t;
	const filt_t *g;
	size_t n = grid(&g);
	t = calloc(n, sizeof *t);
	int32_t *noise[N_OF(RATES)];
	CHECK(t != NULL);
	for (size_t r = 0; r < N_OF(RATES); r++) {
		noise[r] = malloc(sizeof *noise[r] * RATES[r]);
		CHECK(noise[r] != NULL);
		if (!noise[r]) abort();
		fill_noise(noise[r], RATES[r], 1999);
	}
	enum { CHUNK = 4096, CAP_S = 12 };
	static int32_t x[CHUNK];
	for (size_t i = 0; i < n; i++) {
		double c[5], cq[5];
		dsp_fq_t q;
		if (!(t[i].integer = quantized(&g[i], c, &q))) continue;
		fq_double(&q, cq);
		size_t r = 0;
		while (RATES[r] != g[i].rate) r++;
		long rate = g[i].rate, k;
		dsp_fstate_t s = {0};
		double x1 = 0, x2 = 0, y1 = 0, y2 = 0; /* the double DF1 */
		for (k = 0; k < rate; k += CHUNK) {
			long m = rate - k < CHUNK ? rate - k : CHUNK;
			memcpy(x, noise[r] + k, sizeof *x * m);
			dsp_fq_block(&q, &s, x, m);
			for (long j = 0; j < m; j++) {
				double in = noise[r][k + j], y = cq[0] * in + cq[1] * x1 + cq[2] * x2 - cq[3] * y1 - cq[4] * y2;
				x2 = x1, x1 = in, y2 = y1, y1 = y;
			}
		}
		/* In the zeros: the last nonzero integer output, the last double one
		 * of 16 steps or more, and their difference until then. */
		long last = -1, last_d = -1, tail_n = 0;
		double sum = 0, peak = 0;
		for (k = 0; k < CAP_S * rate;) {
			if (!(s.x1 || s.x2 || s.y1 || s.y2) && k - last_d > rate / 8) break;
			long m = 256;
			memset(x, 0, sizeof *x * m);
			dsp_fq_block(&q, &s, x, m);
			for (long j = 0; j < m; j++) {
				double y = cq[1] * x1 + cq[2] * x2 - cq[3] * y1 - cq[4] * y2;
				x2 = x1, x1 = 0, y2 = y1, y1 = y;
				if (fabs(y) >= 16) {
					double d = fabs(x[j] - y);
					last_d = k + j, tail_n++, sum += d * d;
					if (d > peak) peak = d;
				}
				if (x[j]) last = k + j;
			}
			k += m;
		}
		bool zero = !(s.x1 || s.x2 || s.y1 || s.y2);
		t[i].zero_at = zero ? (last + 1) / (double)rate : INFINITY;
		t[i].deadline = (last_d + 1) / (double)rate + 0.5;
		t[i].tail_rms_dbfs = tail_n ? 10 * log10(sum / tail_n / (FS * FS)) : -INFINITY;
		t[i].tail_peak_dbfs = tail_n ? 20 * log10(peak / FS + 1e-300) : -INFINITY;
	}
	for (size_t r = 0; r < N_OF(RATES); r++) free(noise[r]);
	return t;
}

/* Every integer filter, after 1 s of noise, is at exact zero for good no
 * later than 0.5 s after the double filter is last 16 steps or more. */
static void test_fq_no_limit_cycles(void) {
	const filt_t *g;
	size_t n = grid(&g), over = 0, late_i = 0;
	const tail_t *t = tails();
	double late = -INFINITY; /* the most a filter overran (or beat) its deadline by */
	for (size_t i = 0; i < n; i++) {
		if (!t[i].integer) continue;
		if (t[i].zero_at > t[i].deadline) over++;
		if (t[i].zero_at - t[i].deadline > late) late = t[i].zero_at - t[i].deadline, late_i = i;
	}
	if (over) {
		fprintf(stderr, "silence: %zu filters reach zero after their deadline, the latest by %.3f s: ", over, late);
		describe(&g[late_i]);
		fprintf(stderr, "\n");
	}
	CHECK(over == 0);
}

/* While a tail into silence is above 16 steps, the integer filter follows
 * the double one: the difference under -120 dBFS RMS and -100 dBFS peak. */
static void test_fq_tail_fidelity(void) {
	const filt_t *g;
	size_t n = grid(&g), over = 0;
	const tail_t *t = tails();
	for (size_t i = 0; i < n; i++) {
		if (!t[i].integer || (t[i].tail_rms_dbfs < -120 && t[i].tail_peak_dbfs < -100)) continue;
		over++;
		fprintf(stderr, "tail: %.1f dBFS RMS, %.1f dBFS peak off the double through ", t[i].tail_rms_dbfs,
				t[i].tail_peak_dbfs);
		describe(&g[i]);
		fprintf(stderr, "\n");
	}
	CHECK(over == 0);
}

/* --- the delta form ------------------------------------------------------- */

/* f's design, and its delta form where dsp_fq_quantize turns it down; false
 * for a filter the DF1 runs. Every one turned down must have a delta form. */
static bool delta_form(const filt_t *f, double c[5], dsp_sv_t *q) {
	dsp_fq_t fq;
	if (quantized(f, c, &fq)) return false;
	bool ok = dsp_sv_design(c, q);
	if (!ok) {
		fprintf(stderr, "no form takes ");
		describe(f);
		fprintf(stderr, "\n");
	}
	CHECK(ok);
	return ok;
}

/* What the delta form replaced: the DF1 of c in double, each output rounded
 * to nearest. */
static void double_block(const double c[5], ref_state_t *s, int32_t *x, long n) {
	for (long i = 0; i < n; i++) {
		double y = x[i];
		ref_block(c, s, &y, 1);
		x[i] = dsp_sat32(llrint(y));
	}
}

/* |H| in dB of q at hz, by a sine over the last of 4 s. */
static double sv_sine_gain_db(const dsp_sv_t *q, double hz, uint32_t rate) {
	long n = 4 * (long)rate;
	int32_t *x = malloc(sizeof *x * n);
	CHECK(x != NULL);
	if (!x) return 0;
	fill_sine(x, n, hz, rate, 0.5);
	double in = 0, out = 0;
	for (long i = n - rate; i < n; i++) in += (double)x[i] * x[i];
	dsp_svstate_t s = {0};
	dsp_sv_block(q, &s, x, n);
	for (long i = n - rate; i < n; i++) out += (double)x[i] * x[i];
	free(x);
	return 10 * log10(out / in);
}

/* The delta form's coefficients are within 0.01 dB of the design from 20 Hz
 * to 0.45 x rate, for every filter turned down; and sines through the block
 * say the same. */
static void test_sv_response(void) {
	const filt_t *g;
	size_t n = grid(&g), ran = 0, worst_i = 0;
	double worst = 0, worst_hz = 20;
	for (size_t i = 0; i < n; i++) {
		double c[5], cq[5];
		dsp_sv_t q;
		if (!delta_form(&g[i], c, &q)) continue;
		ran++;
		dsp_sv_coefs(&q, cq);
		for (int k = 0; k < 128; k++) {
			double hz = 20 * pow(0.45 * g[i].rate / 20, k / 127.0);
			double d = fabs(10 * log10(power(cq, hz, g[i].rate) / power(c, hz, g[i].rate)));
			if (d > worst) worst = d, worst_hz = hz, worst_i = i;
		}
	}
	CHECK(ran > (dsp_full() ? 800u : 40u));
	if (worst >= 0.01) {
		fprintf(stderr, "delta form: %.4f dB off at %.1f Hz through ", worst, worst_hz);
		describe(&g[worst_i]);
		fprintf(stderr, "\n");
	}
	CHECK(worst < 0.01);

	const filt_t f[] = {
		{{true, DSP_EQ_HIGH_SHELF, 20, -120, 1000}, 384000}, {{true, DSP_EQ_PEAK, 20, 120, 1000}, 352800},
		{{true, DSP_EQ_LOW_SHELF, 20, 120, 1000}, 352800},   {{true, DSP_EQ_HIGH_SHELF, 20, -120, 1000}, 96000},
		{{true, DSP_EQ_LOW_SHELF, 32, 31, 71}, 384000},      {{true, DSP_EQ_PEAK, 25, 60, 200}, 192000},
		{{true, DSP_EQ_PEAK, 63, 120, 10}, 384000},
	};
	for (size_t i = 0; i < N_OF(f); i++) {
		double c[5];
		dsp_sv_t q;
		CHECK(delta_form(&f[i], c, &q));
		const double hz[] = {f[i].b.hz, round(f[i].b.hz * 1.3), 1000};
		for (size_t k = 0; k < N_OF(hz); k++) {
			double got = sv_sine_gain_db(&q, hz[k], f[i].rate), designed = 10 * log10(power(c, hz[k], f[i].rate));
			if (fabs(got - designed) >= 0.01) {
				fprintf(stderr, "delta form: a %.0f Hz sine is %.4f dB off through ", hz[k], got - designed);
				describe(&f[i]);
				fprintf(stderr, "\n");
			}
			CHECK(fabs(got - designed) < 0.01);
		}
	}
	/* What it is not for: a pole on the circle, a high filter, NaN. */
	dsp_sv_t q;
	CHECK(!dsp_sv_design((const double[5]){1, -2, 1, -2, 1}, &q));
	CHECK(!dsp_sv_design((const double[5]){1, 0, 0, 0, 0}, &q));
	CHECK(!dsp_sv_design((const double[5]){NAN, 0, 0, -1.999, 0.9991}, &q));
}

/* The delta form's error against its own coefficients in long double, next to
 * that of the double DF1 it replaced against the design, on the inputs of
 * test_fq_noise and a quiet sine where the filter is: never more than 0.3 dB
 * above it (both are the rounding of the output, -173 dBFS). */
static void test_sv_noise(void) {
	const filt_t *g;
	size_t n = grid(&g), ran = 0, over = 0;
	enum { INPUTS = 4 };
	static const char *name[INPUTS] = {"sine", "noise", "quiet noise", "quiet sine at its frequency"};
	for (size_t i = 0, k = 0; i < n; i++) {
		double c[5], cq[5];
		dsp_sv_t q;
		if (!delta_form(&g[i], c, &q)) continue;
		if (k++ % (dsp_full() ? 3 : 7)) continue;
		ran++;
		dsp_sv_coefs(&q, cq);
		const uint32_t rate = g[i].rate;
		const long len = rate;
		int32_t *in = malloc(sizeof *in * len), *a = malloc(sizeof *a * len), *b = malloc(sizeof *b * len);
		CHECK(in && a && b);
		if (!in || !a || !b) return;
		for (int kind = 0; kind < INPUTS; kind++) {
			uint32_t seed = 7;
			if (kind == 0) fill_sine(in, len, 997, rate, 0.001);
			else if (kind == 1) fill_noise(in, len, 2026);
			else if (kind == 3) fill_sine(in, len, g[i].b.hz, rate, 0.0001);
			else
				for (long j = 0; j < len; j++) in[j] = ((int32_t)(xorshift(&seed) % 5) - 2) * (1 << (DSP_Q - 15));
			memcpy(a, in, sizeof *a * len);
			memcpy(b, in, sizeof *b * len);
			dsp_svstate_t s = {0};
			ref_state_t d = {0};
			dsp_sv_block(&q, &s, a, len);
			double_block(c, &d, b, len);
			long double h[2][4] = {{0}}, e[2] = {0};
			for (long j = 0; j < len; j++)
				for (int w = 0; w < 2; w++) {
					const double *u = w ? c : cq;
					long double x = in[j], *z = h[w];
					long double y = u[0] * x + u[1] * z[0] + u[2] * z[1] - u[3] * z[2] - u[4] * z[3];
					z[1] = z[0], z[0] = x, z[3] = z[2], z[2] = y;
					long double off = (w ? b[j] : a[j]) - y;
					if (j >= len / 8) e[w] += off * off;
				}
			const double of = (double)(len - len / 8) * FS * FS;
			double got = 10 * log10((double)e[0] / of), was = 10 * log10((double)e[1] / of);
			if (got < was + 0.3 && got < -172) continue;
			over++;
			fprintf(stderr, "delta form: %.2f dBFS of noise (%s), the double DF1 %.2f, through ", got, name[kind], was);
			describe(&g[i]);
			fprintf(stderr, "\n");
		}
		free(in), free(a), free(b);
	}
	CHECK(ran > 5);
	CHECK(over == 0);
}

/* Into silence after 1 s of noise: exact zero for good, no later than 0.1 s
 * after the double DF1 it replaced. */
static void test_sv_silence(void) {
	const filt_t *g;
	size_t n = grid(&g), late = 0;
	for (size_t i = 0, k = 0; i < n; i++) {
		double c[5];
		dsp_sv_t q;
		if (!delta_form(&g[i], c, &q)) continue;
		if (k++ % (dsp_full() ? 3 : 5)) continue;
		const long rate = g[i].rate;
		int32_t *a = malloc(sizeof *a * rate), *b = malloc(sizeof *b * rate);
		CHECK(a && b);
		if (!a || !b) return;
		dsp_svstate_t s = {0};
		ref_state_t d = {0};
		fill_noise(a, rate, 1999);
		memcpy(b, a, sizeof *a * rate);
		dsp_sv_block(&q, &s, a, rate);
		double_block(c, &d, b, rate);
		long last[2] = {-1, -1};
		for (long t = 0; t < 12; t++) {
			memset(a, 0, sizeof *a * rate);
			memset(b, 0, sizeof *b * rate);
			dsp_sv_block(&q, &s, a, rate);
			double_block(c, &d, b, rate);
			for (long j = 0; j < rate; j++) {
				if (a[j]) last[0] = t * rate + j;
				if (b[j]) last[1] = t * rate + j;
			}
			if (t - 2 > last[0] / rate && t - 2 > last[1] / rate) break;
		}
		if (last[0] > last[1] + rate / 10 || last[0] >= 11 * rate) {
			late++;
			fprintf(stderr, "delta form: sounds for %.2f s of silence, the double DF1 %.2f, through ",
					(double)last[0] / rate, (double)last[1] / rate);
			describe(&g[i]);
			fprintf(stderr, "\n");
		}
		free(a), free(b);
	}
	CHECK(late == 0);
}

/* The loudest input there is: rails in the signs of the filter's response
 * backwards, which drives s1 to the sum of that response's magnitudes, and
 * then rails at random. The samples match the same arithmetic in 128 bits, so
 * neither state wrapped, with a tenth of the range to spare; and the outputs
 * reach both rails on their own side. */
static void test_sv_rails(void) {
	const filt_t *g;
	size_t n = grid(&g), differ = 0, ran = 0;
	double worst = 0;
	for (size_t i = 0, k = 0; i < n; i++) {
		double c[5], cq[5];
		dsp_sv_t q;
		if (!delta_form(&g[i], c, &q)) continue;
		/* The sharp boosted shelves reach the furthest. */
		bool far = g[i].b.type != DSP_EQ_PEAK && g[i].b.q_x100 >= 400 && g[i].b.gain_tdb == 120;
		if (!dsp_full() && !far && k++ % 4) continue;
		ran++;
		dsp_sv_coefs(&q, cq);
		const long up = 2 * (long)g[i].rate, len = up + g[i].rate / 4;
		int32_t *x = malloc(sizeof *x * len), *y = malloc(sizeof *y * len);
		CHECK(x && y);
		if (!x || !y) return;
		double n1 = ldexp(q.n1, -q.f), n0 = ldexp(q.n0, -q.f - q.g), k1 = 2 + cq[3], k0 = ldexp(q.k0, -32 - q.g);
		double s1 = 0, s2 = 0;
		for (long j = up - 1, in = 1; j >= 0; j--, in = 0) {
			double t = s1 + s2 + n1 * in - k1 * s1;
			s2 += n0 * in - k0 * s1, s1 = t;
			x[j] = s1 < 0 ? INT32_MIN : INT32_MAX;
		}
		uint32_t seed = 11;
		for (long j = up; j < len; j++) x[j] = xorshift(&seed) & 1 ? INT32_MAX : INT32_MIN;
		memcpy(y, x, sizeof *y * len);
		dsp_svstate_t s = {0};
		dsp_sv_block(&q, &s, y, len);
		__int128 w1 = 0, w2 = 0, top1 = 0, top2 = 0;
		uint32_t r = 0;
		long bad = 0;
		for (long j = 0; j < len; j++) {
			r += (uint32_t)w1;
			__int128 v = (w1 >> 32) + (r < (uint32_t)w1), out = w1 + (__int128)q.b0 * x[j] + (1 << (q.f - 1));
			__int128 t = out < 0 ? -out : out;
			if (t > top1) top1 = t;
			out >>= q.f;
			bad += y[j] != (out > INT32_MAX ? INT32_MAX : out < INT32_MIN ? INT32_MIN : (int32_t)out);
			w1 += (w2 >> q.g) + (__int128)q.n1 * x[j] - q.k1 * v;
			w2 += (__int128)q.n0 * x[j] - q.k0 * v;
			t = w1 < 0 ? -w1 : w1;
			if (t > top1) top1 = t;
			t = w2 < 0 ? -w2 : w2;
			if (t > top2) top2 = t;
		}
		double reach = fmax((double)top1, (double)top2) / 0x1p63;
		if (reach > worst) worst = reach;
		if (bad || reach > 0.9) {
			differ++;
			fprintf(stderr, "delta form: %ld samples wrong, states at %.3f of their range, through ", bad, reach);
			describe(&g[i]);
			fprintf(stderr, "\n");
		}
		free(x), free(y);
	}
	CHECK(ran > 10);
	CHECK(worst > 0.3); /* it does drive them */
	CHECK(differ == 0);
}

/* A change while playing: carried to another gain, frequency, Q and headroom,
 * the delta form goes on as a double DF1 whose history was carried the same
 * way (which is what it did before), and carried to itself it goes on as if
 * nothing had happened. */
static void test_sv_carry(void) {
	static const dsp_eq_band_t band[] = {
		{true, DSP_EQ_PEAK, 25, 60, 200},       {true, DSP_EQ_PEAK, 25, -120, 200},    {true, DSP_EQ_PEAK, 40, 120, 1000},
		{true, DSP_EQ_PEAK, 40, 120, 10},       {true, DSP_EQ_LOW_SHELF, 32, 31, 71},  {true, DSP_EQ_LOW_SHELF, 50, 120, 1000},
		{true, DSP_EQ_HIGH_SHELF, 20, 120, 71}, {true, DSP_EQ_HIGH_SHELF, 32, -120, 1000},
	};
	static const double ratio[] = {1, 0.25, 2};
	enum { RATE = 384000, N = RATE / 2 };
	static int32_t in[2 * N], a[2 * N], b[2 * N];
	int ran = 0;
	fill_noise(in, 2 * N, 5);
	for (long i = 0; i < 2 * N; i++) in[i] = in[i] / 8 + (int32_t)lrint(0.2 * FS * sin(2 * M_PI * 31.0 * i / RATE));
	for (size_t i = 0; i < N_OF(band); i++)
		for (size_t j = 0; j < N_OF(band); j++)
			for (size_t k = 0; k < N_OF(ratio); k++) {
				if (band[i].type != band[j].type) continue; /* dsp.c starts a new type from silence */
				double c[2][5], cq[2][5], peak = 0, loud = 0;
				dsp_sv_t q[2];
				CHECK(delta_form(&(filt_t){band[i], RATE}, c[0], &q[0]));
				CHECK(delta_form(&(filt_t){band[j], RATE}, c[1], &q[1]));
				dsp_sv_coefs(&q[0], cq[0]), dsp_sv_coefs(&q[1], cq[1]);
				for (long t = 0; t < 2 * N; t++) a[t] = b[t] = t < N ? in[t] : (int32_t)lrint(in[t] * ratio[k]);
				dsp_svstate_t s = {0}, to;
				ref_state_t d = {0};
				dsp_sv_block(&q[0], &s, a, N);
				double_block(cq[0], &d, b, N);
				dsp_sv_carry(&q[0], &s, &q[1], ratio[k], &to);
				d = (ref_state_t){d.x1 * ratio[k], d.x2 * ratio[k], d.y1 * ratio[k], d.y2 * ratio[k]};
				dsp_sv_block(&q[1], &to, a + N, N);
				double_block(cq[1], &d, b + N, N);
				for (long t = 0; t < 2 * N; t++)
					peak = fmax(peak, fabs((double)a[t] - b[t])), loud = fmax(loud, fabs((double)b[t]));
				/* A shelf from +12 to -12 dB at one go rings to the rails in
				 * the DF1; the delta form may start that one from silence. */
				if (loud > 8 * FS) continue;
				ran++;
				if (peak > 4) {
					fprintf(stderr, "carry: %.0f steps off, times %g from ", peak, ratio[k]);
					describe(&(filt_t){band[i], RATE});
					fprintf(stderr, " to ");
					describe(&(filt_t){band[j], RATE});
					fprintf(stderr, "\n");
				}
				CHECK(peak <= 4); /* -150 dBFS */
			}
	CHECK(ran > 30);
	/* A history no chain makes: silence, not a wrap. */
	double c[5];
	dsp_sv_t q;
	CHECK(delta_form(&(filt_t){band[0], RATE}, c, &q));
	dsp_svstate_t s = {INT64_MAX, 0, 0, 0, 0}, to;
	dsp_sv_carry(&q, &s, &q, 8, &to);
	CHECK(!to.s1 && !to.s2 && !to.x1 && !to.x2);
}

static void test_fq_saturates(void) {
	/* A +18 dBFS square (8 x full scale) through a +12 dB peak: outputs clip
	 * at the int32 rails, each with the input's sign, and otherwise follow
	 * the double DF1 that clips the same way. */
	const filt_t f = {{true, DSP_EQ_PEAK, 100, 120, 71}, 48000};
	double c[5], cq[5];
	dsp_fq_t q;
	CHECK(quantized(&f, c, &q));
	fq_double(&q, cq);
	enum { N = 48000, HALF = 2400 }; /* 10 Hz */
	static int32_t x[N];
	for (long i = 0; i < N; i++) x[i] = (i / HALF) % 2 ? -8 * (1 << DSP_Q) : 8 * (1 << DSP_Q);
	dsp_fstate_t s = {0};
	dsp_fq_block(&q, &s, x, N);
	ref_state_t rs = {0};
	long high = 0, low = 0, wrong_sign = 0;
	double far = 0;
	for (long i = 0; i < N; i++) {
		double in = (i / HALF) % 2 ? -8 * FS : 8 * FS, y = in;
		ref_block(cq, &rs, &y, 1);
		y = fmin(fmax(y, INT32_MIN), INT32_MAX), rs.y1 = y;
		if (x[i] == INT32_MAX) high++, wrong_sign += in < 0;
		if (x[i] == INT32_MIN) low++, wrong_sign += in > 0;
		if (fabs(x[i] - y) > far) far = fabs(x[i] - y);
	}
	CHECK(high > 0 && low > 0);
	CHECK(wrong_sign == 0);
	CHECK(far < FS / 65536); /* no wrap: within -96 dBFS of the clipping double DF1 */
	/* Silence after outputs at both rails (a hot tone near Nyquist): the next
	 * output, -a1 x 16 + a2 x 16, some 48, saturates too. */
	s = (dsp_fstate_t){0, 0, INT32_MAX, INT32_MIN, 0, 0};
	int32_t z[3] = {0, 0, 0};
	dsp_fq_block(&q, &s, z, 3);
	CHECK(z[0] == INT32_MAX);

	CHECK(dsp_gain_mul(15 << 27, dsp_gain_q(4.0)) == INT32_MAX);
	CHECK(dsp_gain_mul(-(15 << 27), dsp_gain_q(4.0)) == INT32_MIN);
	CHECK(dsp_gain_q(1e9) == INT32_MAX && dsp_gain_q(-1e9) == INT32_MIN);
	CHECK(dsp_q_to_s32((1 << 27) * 2) == INT32_MAX);
	CHECK(dsp_q_to_s32(-(1 << 27) * 2) == INT32_MIN);
	CHECK(dsp_q_to_s32(1 << 27) == INT32_MAX);
	CHECK(dsp_q_to_s32(-(1 << 27)) == INT32_MIN);
	CHECK(dsp_q_to_s32(INT32_MAX) == INT32_MAX && dsp_q_to_s32(INT32_MIN) == INT32_MIN);
}

/* Rail inputs (+-16) through every integer filter whose coefficients could
 * take the 64-bit accumulator past 2^63 (|b0| + ... + |a2| of 16 or more):
 * random rails, and runs at Nyquist with phase flips. The outputs match the
 * same arithmetic in 128 bits, which also gives the largest accumulator. */
static double acc_worst; /* in 2^63 */

static void test_fq_accumulator(void) {
	const filt_t *g;
	size_t n = grid(&g), ran = 0;
	enum { N = 20000 };
	static int32_t x[N], in[N];
	for (size_t i = 0; i < n; i++) {
		double c[5];
		dsp_fq_t q;
		if (!quantized(&g[i], c, &q)) continue;
		const int32_t v[5] = {q.b0, q.b1, q.b2, q.a1, q.a2};
		double mag = 0;
		for (int k = 0; k < 5; k++) mag += fabs((double)v[k]);
		if (mag < 0x1p32) continue; /* mag x 2^31 + the remainder < 2^63 */
		ran++;
		uint32_t seed = 7;
		for (long j = 0; j < N; j++) {
			uint32_t u = xorshift(&seed);
			bool high = (j / 64) % 2 ? ((j + (u % 97 == 0)) & 1) : (u & 1);
			x[j] = in[j] = high ? INT32_MAX : INT32_MIN;
		}
		dsp_fstate_t s = {0};
		dsp_fq_block(&q, &s, x, N);
		__int128 e = 0;
		int32_t x1 = 0, x2 = 0, y1 = 0, y2 = 0;
		long differ = 0;
		for (long j = 0; j < N; j++) {
			__int128 acc = e + (__int128)q.b0 * in[j] + (__int128)q.b1 * x1 + (__int128)q.b2 * x2 -
						   (__int128)q.a1 * y1 - (__int128)q.a2 * y2;
			double m = fabs((double)acc) / 0x1p63;
			if (m > acc_worst) acc_worst = m;
			__int128 hi = acc >> DSP_CQ;
			int32_t y = hi > INT32_MAX ? INT32_MAX : hi < INT32_MIN ? INT32_MIN : (int32_t)hi;
			e = y == hi ? acc - hi * ((__int128)1 << DSP_CQ) : 0;
			x2 = x1, x1 = in[j], y2 = y1, y1 = y;
			differ += x[j] != y;
		}
		if (differ) {
			fprintf(stderr, "accumulator: %ld outputs differ from 128 bits through ", differ);
			describe(&g[i]);
			fprintf(stderr, "\n");
		}
		CHECK(differ == 0);
	}
	CHECK(ran > 0);
	CHECK(acc_worst < 1);
}

static void test_fq_helpers(void) {
	static const int32_t xs[] = {0, 1, -1, 16, -16, 12345, -98765, 1 << 26, -(1 << 26), (1 << 27) - 1,
								 -(1 << 27), 3 << 28, -(3 << 28), INT32_MAX, INT32_MIN};
	for (size_t i = 0; i < N_OF(xs); i++) {
		int32_t v = (int32_t)((uint32_t)xs[i] & ~15u); /* a multiple of 16 */
		CHECK(dsp_q_to_s32(dsp_q_from_s32(v)) == v);
		CHECK(dsp_q_from_s32(v) == v / 16);
		CHECK(dsp_gain_mul(xs[i], 1 << 27) == xs[i]);
	}
	CHECK(dsp_gain_q(1.0) == 1 << 27);
	CHECK(dsp_gain_q(0.5) == 1 << 26 && dsp_gain_q(-1.0) == -(1 << 27) && dsp_gain_q(0) == 0);
	CHECK(dsp_gain_mul(3, 1 << 26) == 2);  /* 1.5 rounds up */
	CHECK(dsp_gain_mul(-3, 1 << 26) == -1); /* -1.5 rounds up */
	CHECK(dsp_q_to_float(1 << 27) == 1.0f && dsp_q_to_float(-(1 << 26)) == -0.5f);
	static const int32_t ab[][2] = {{0, 0}, {0, 1 << 27}, {-(1 << 27), 1 << 27}, {INT32_MIN, INT32_MAX},
									 {INT32_MAX, INT32_MIN}, {12345, -678}, {7, 8}};
	for (size_t i = 0; i < N_OF(ab); i++) {
		int32_t a = ab[i][0], b = ab[i][1];
		CHECK(dsp_q_mix(a, b, 0) == a);
		CHECK(dsp_q_mix(a, b, 1 << 27) == b);
		double mid = dsp_q_mix(a, b, 1 << 26), avg = ((double)a + b) / 2;
		CHECK(fabs(mid - avg) <= 1);
	}
}

/* The speed stage's conversions against the float ones sonic made: the same
 * 16 bits but for a sample that float rounds onto the next step, and the
 * exact s32 to within 2. */
static void test_fq_sonic_forms(void) {
	long other = 0, far = 0, n = 0;
	for (int64_t v = INT32_MIN; v <= INT32_MAX; v += 3571, n++) {
		float x = (float)v / (float)(1 << DSP_Q);
		x = x > 1 ? 1 : x < -1 ? -1 : x;
		int was = (short)(x * 32767.0f), got = dsp_q_to_sonic((int32_t)v);
		other += got != was, far += abs(got - was) > 1;
		CHECK(fabs(got - fmax(-1, fmin(1, v / FS)) * 32767) < 1);
	}
	CHECK(far == 0);
	CHECK(other < n / 1000);
	CHECK(dsp_q_to_sonic(1 << DSP_Q) == 32767 && dsp_q_to_sonic(-(1 << DSP_Q)) == -32767);
	CHECK(dsp_q_to_sonic(4096) == 0 && dsp_q_to_sonic(-4096) == 0 && dsp_q_to_sonic(0) == 0);
	CHECK(dsp_s32_from_sonic(INT16_MIN) == INT32_MIN);
	for (int s = -32767; s <= 32767; s++) CHECK(fabs(dsp_s32_from_sonic((int16_t)s) - s * (0x1p31 / 32767)) <= 2);
}

/* The gain forms steady() runs: to the bit what dsp_gain_mul and dsp_q_to_s32
 * make, at the ends of the ranges and at random. The saturating one over any
 * sample and any gain; the other over what it is for. */
static void test_fq_gain_forms(void) {
	uint32_t r = 0x7654321u;
	static const int32_t ends[] = {INT32_MIN,      INT32_MIN + 1, -(1 << 27) - 1, -(1 << 27), -(1 << 27) + 1, -1, 0, 1,
								   (1 << 27) - 1, 1 << 27,        (1 << 27) + 1,  INT32_MAX - 1, INT32_MAX};
	long bad_to = 0, bad_fit = 0;
	long iters = dsp_full() ? 4000000 : 100000;
	for (long i = 0; i < iters; i++) {
		r ^= r << 13, r ^= r >> 17, r ^= r << 5;
		int32_t x = i % 3 ? (int32_t)r : ends[r % N_OF(ends)];
		r ^= r << 13, r ^= r >> 17, r ^= r << 5;
		int32_t g = i % 5 ? (int32_t)r : ends[r % N_OF(ends)];
		bad_to += dsp_gain_to_s32(x, g) != dsp_q_to_s32(dsp_gain_mul(x, g));
		/* A headroom on any sample; a gain on one from s32. */
		int32_t pre = (int32_t)((uint32_t)g % ((1u << DSP_Q) + 1));
		bad_fit += dsp_gain_mul_fit(x, pre) != dsp_gain_mul(x, pre);
		int32_t pos = g < 0 ? (g == INT32_MIN ? INT32_MAX : -g) : g, xs = dsp_q_from_s32(x);
		bad_fit += dsp_gain_mul_fit(xs, pos) != dsp_gain_mul(xs, pos);
		int32_t under = pos & ((1 << 30) - 1);
		bad_fit += dsp_gain_from_s32(x, under * 2) != dsp_gain_mul(xs, under);
	}
	CHECK(bad_to == 0);
	CHECK(bad_fit == 0);
}

void run_dsp_fixed_tests(void) {
	RUN(test_fq_quantize_whole_range);
	RUN(test_fq_response);
	RUN(test_fq_noise);
	RUN(test_fq_no_limit_cycles);
	RUN(test_fq_tail_fidelity);
	RUN(test_sv_response);
	RUN(test_sv_noise);
	RUN(test_sv_silence);
	RUN(test_sv_rails);
	RUN(test_sv_carry);
	RUN(test_fq_saturates);
	RUN(test_fq_accumulator);
	RUN(test_fq_helpers);
	RUN(test_fq_gain_forms);
	RUN(test_fq_sonic_forms);
}
