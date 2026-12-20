/* bench: the USB/Bluetooth DAC relay's EQ (dacpump.c) at the relay's rates.
 *
 *   relay_bench chain [seconds]  what dacpump_step runs on each 10 ms block (dsp_process in place,
 *                                then pcm_quantize to 24 bits) for an EQ at 44.1-384 kHz: CPU % of one
 *                                core (CPU time over the audio's time), and how many of its filters
 *                                run in the delta form (dsp_fq_quantize turned them down)
 *   relay_bench bands [seconds]  one biquad per line (a +3 dB peak, Q 0.71, at 20-10000 Hz), 10 ms
 *                                stereo blocks: the DF1 (dsp_fq_block), the delta form (dsp_sv_block),
 *                                and a double DF1 (what the delta form replaced), float DF1 and TDF2
 *                                for comparison, CPU % of one core each, and the float forms' error
 *                                against double (dBFS RMS
 *                                on a -6 dBFS noise + 31 Hz sine)
 *
 * The EQs: "focal" (the owner's: shelves at 32 and 105 Hz), "ten" (dsp_bench's ten filters, a shelf
 * at 80 Hz) and "sub" (focal with a +6 dB peak at 20 Hz and 25 Hz, Q 2 added: the worst a person can
 * set, four filters under 110 Hz). The filters are designed as dsp.c's design() does (the cookbook). */
#include "src/engine/dsp.h"
#include "src/engine/dsp_fixed.h"
#include "src/engine/pcm.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MAX_BLOCK (384000 / 100)

static double cpu_now(void) {
	struct timespec t;
	clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t);
	return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

static const unsigned RATES[] = {44100, 48000, 96000, 192000, 352800, 384000};
#define NRATES (sizeof RATES / sizeof *RATES)

static const struct {
	const char *name, *text;
} EQS[] = {
	{"focal", "eq=custom peq=1:ls:32:3.1:0.71;1:ls:105:5.5:0.71;1:peak:570:2.2:0.80;1:peak:1350:-3.0:1.70;"
			  "1:hs:1800:6.0:0.71;1:peak:3030:-2.9:2.80;1:peak:3600:-2.2:4.80;1:peak:5900:-5.3:6.00;"
			  "1:peak:7000:2.0:1.00;1:hs:10000:-5.0:0.71"},
	{"ten", "eq=custom peq=1:ls:80:4.0:0.71;1:peak:160:-3.0:4.00;1:peak:320:2.0:2.00;1:peak:640:-2.0:8.00;"
			"1:peak:1250:3.0:1.41;1:peak:2500:-4.0:6.00;1:peak:5000:2.5:3.00;1:peak:8000:-3.0:8.00;"
			"1:peak:12000:2.0:2.00;1:hs:10000:3.0:0.71"},
	{"sub", "eq=custom peq=1:peak:20:6.0:2.00;1:peak:25:6.0:2.00;1:ls:32:3.1:0.71;1:ls:105:5.5:0.71;"
			"1:peak:570:2.2:0.80;1:peak:1350:-3.0:1.70;1:hs:1800:6.0:0.71;1:peak:3030:-2.9:2.80;"
			"1:peak:5900:-5.3:6.00;1:hs:10000:-5.0:0.71"},
};
#define NEQS (sizeof EQS / sizeof *EQS)

/* dsp.c's design(): the cookbook, a0 = 1. */
static void design(dsp_eq_type_t type, double hz, double gain_db, double q, double rate, double c[5]) {
	double A = pow(10, gain_db / 40), w0 = 2 * M_PI * hz / rate;
	double cw = cos(w0), alpha = sin(w0) / (2 * q), sa = 2 * sqrt(A) * alpha;
	double b0, b1, b2, a0, a1, a2;
	if (type == DSP_EQ_PEAK) {
		b0 = 1 + alpha * A, b1 = -2 * cw, b2 = 1 - alpha * A;
		a0 = 1 + alpha / A, a1 = -2 * cw, a2 = 1 - alpha / A;
	} else if (type == DSP_EQ_LOW_SHELF) {
		b0 = A * ((A + 1) - (A - 1) * cw + sa), b1 = 2 * A * ((A - 1) - (A + 1) * cw);
		b2 = A * ((A + 1) - (A - 1) * cw - sa);
		a0 = (A + 1) + (A - 1) * cw + sa, a1 = -2 * ((A - 1) + (A + 1) * cw), a2 = (A + 1) + (A - 1) * cw - sa;
	} else {
		b0 = A * ((A + 1) + (A - 1) * cw + sa), b1 = -2 * A * ((A - 1) + (A + 1) * cw);
		b2 = A * ((A + 1) + (A - 1) * cw - sa);
		a0 = (A + 1) - (A - 1) * cw + sa, a1 = 2 * ((A - 1) - (A + 1) * cw), a2 = (A + 1) - (A - 1) * cw - sa;
	}
	c[0] = b0 / a0, c[1] = b1 / a0, c[2] = b2 / a0, c[3] = a1 / a0, c[4] = a2 / a0;
}

/* -6 dBFS: white noise at -12 dBFS plus a 31 Hz sine at -9 dBFS, 24-bit in s32. */
static void make_signal(int32_t *s, long frames, unsigned rate, uint32_t *rng, long *t) {
	for (long i = 0; i < frames; i++, (*t)++) {
		double sine = 0.35 * sin(2 * M_PI * 31 * (double)*t / rate);
		for (int ch = 0; ch < 2; ch++) {
			*rng = *rng * 1664525u + 1013904223u;
			double v = sine + 0.25 * ((double)(int32_t)*rng / 2147483648.0);
			s[2 * i + ch] = (int32_t)lrint(v * 8388607) * 256;
		}
	}
}

/* --- chain: what dacpump_step does ------------------------------------------- */

static int run_chain(double seconds) {
	static int32_t buf[MAX_BLOCK * 2], src[MAX_BLOCK * 2];
	printf("relay chain: dsp_process + pcm_quantize(24) on 10 ms blocks, %.0f s of audio each\n", seconds);
	printf("%-6s %8s %10s %8s\n", "eq", "rate", "delta", "cpu %");
	for (size_t q = 0; q < NEQS; q++) {
		dsp_settings_t s;
		if (!dsp_settings_parse(EQS[q].text, &s)) {
			fprintf(stderr, "relay_bench: bad EQ %s\n", EQS[q].name);
			return 1;
		}
		for (size_t r = 0; r < NRATES; r++) {
			unsigned rate = RATES[r];
			int deltas = 0, on = 0;
			for (int b = 0; b < DSP_EQ_BANDS; b++) {
				const dsp_eq_band_t *x = &s.eq.bands[b];
				if (!x->enabled || !x->gain_tdb || (uint64_t)x->hz * 100 >= (uint64_t)rate * 45) continue;
				double c[5];
				dsp_fq_t fq;
				design(x->type, x->hz, x->gain_tdb / 10.0, x->q_x100 / 100.0, rate, c);
				on++;
				deltas += !dsp_fq_quantize(c, rate, &fq);
			}
			dsp_t *d = dsp_create();
			if (!d || !dsp_configure(d, rate, &s)) {
				printf("%-6s %8u refused\n", EQS[q].name, rate);
				dsp_destroy(d);
				continue;
			}
			long block = (long)(rate + 99) / 100, t = 0, frames = 0, total = (long)(seconds * rate);
			uint32_t rng = 12345, qrng = 1;
			make_signal(src, block, rate, &rng, &t);
			double cpu = 0;
			while (frames < total) {
				memcpy(buf, src, (size_t)block * 2 * sizeof *buf);
				double t0 = cpu_now();
				if (dsp_active(d) && dsp_process(d, buf, block, buf, block) == block)
					pcm_quantize(buf, block * 2, 24, &qrng);
				cpu += cpu_now() - t0;
				frames += block;
				if ((frames / block) % 50 == 0) make_signal(src, block, rate, &rng, &t); /* fresh content now and then */
			}
			printf("%-6s %8u %5d of %-2d %8.1f\n", EQS[q].name, rate, deltas, on, cpu / ((double)frames / rate) * 100);
			fflush(stdout);
			dsp_destroy(d);
		}
	}
	return 0;
}

/* What the delta form (dsp_sv_block) replaced: a DF1 in double, the exact
 * history kept and each output rounded to nearest and saturated. */
typedef struct {
	double x1, x2, y1, y2;
} dbl_t;

static void dbl_block(const double c[5], dbl_t *s, int32_t *x, long n) {
	const double b0 = c[0], b1 = c[1], b2 = c[2], a1 = c[3], a2 = c[4];
	const double magic = 6755399441055744.0; /* 1.5 * 2^52: rounds to an integer */
	double x1 = s->x1, x2 = s->x2, y1 = s->y1, y2 = s->y2;
	for (long i = 0; i < n; i++) {
		double in = x[i] + 1e-20 * (1 << DSP_Q); /* no denormals in silence */
		double y = b0 * in + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2;
		x2 = x1, x1 = in, y2 = y1, y1 = y;
		x[i] = !(y < 2147483647.0) ? INT32_MAX : y <= -2147483648.0 ? INT32_MIN : (int32_t)((y + magic) - magic);
	}
	*s = (dbl_t){x1, x2, y1, y2};
}

/* --- bands: one filter's paths ------------------------------------------------ */

typedef struct {
	float x1, x2, y1, y2;
} f_df1_t;

static void float_df1(const float c[5], f_df1_t *s, float *x, long n) {
	float x1 = s->x1, x2 = s->x2, y1 = s->y1, y2 = s->y2;
	for (long i = 0; i < n; i++) {
		float in = x[i];
		float y = c[0] * in + c[1] * x1 + c[2] * x2 - c[3] * y1 - c[4] * y2;
		x2 = x1, x1 = in, y2 = y1, y1 = y;
		x[i] = y;
	}
	*s = (f_df1_t){x1, x2, y1, y2};
}

static void float_tdf2(const float c[5], float st[2], float *x, long n) {
	float s1 = st[0], s2 = st[1];
	for (long i = 0; i < n; i++) {
		float in = x[i], y = c[0] * in + s1;
		s1 = c[1] * in - c[3] * y + s2;
		s2 = c[2] * in - c[4] * y;
		x[i] = y;
	}
	st[0] = s1, st[1] = s2;
}

static const double HZ[] = {20, 31, 32, 50, 63, 80, 105, 160, 250, 1000, 10000};
#define NHZ (sizeof HZ / sizeof *HZ)

/* The time one path takes over seconds of stereo audio at rate, as % of one core. kind: 0 fixed,
 * 1 double, 2 float DF1, 3 float TDF2, 4 the delta form (NAN: not a low filter). */
static double time_path(int kind, const double c[5], const dsp_fq_t *fq, unsigned rate, double seconds) {
	static int32_t q[2][MAX_BLOCK], q0[2][MAX_BLOCK];
	static float f[2][MAX_BLOCK];
	long block = (long)(rate + 99) / 100, frames = 0, total = (long)(seconds * rate), t = 0;
	uint32_t rng = 777;
	static int32_t il[MAX_BLOCK * 2];
	make_signal(il, block, rate, &rng, &t);
	for (int ch = 0; ch < 2; ch++)
		for (long i = 0; i < block; i++) q0[ch][i] = dsp_q_from_s32(il[2 * i + ch]) / 2; /* -6 dB of headroom */
	dsp_fstate_t fs[2] = {{0}};
	dbl_t ds[2] = {{0}};
	dsp_sv_t sv;
	dsp_svstate_t svs[2] = {{0}};
	if (kind == 4 && !dsp_sv_design(c, &sv)) return NAN;
	f_df1_t f1[2] = {{0}};
	float f2[2][2] = {{0}};
	const float cf[5] = {(float)c[0], (float)c[1], (float)c[2], (float)c[3], (float)c[4]};
	double cpu = 0;
	while (frames < total) {
		for (int ch = 0; ch < 2; ch++) memcpy(q[ch], q0[ch], (size_t)block * sizeof **q);
		double t0 = cpu_now();
		for (int ch = 0; ch < 2; ch++) {
			if (kind == 0) {
				dsp_fq_block(fq, &fs[ch], q[ch], block);
			} else if (kind == 1) {
				dbl_block(c, &ds[ch], q[ch], block);
			} else if (kind == 4) {
				dsp_sv_block(&sv, &svs[ch], q[ch], block);
			} else { /* as a float chain would: Q27 in, float through the filter, Q27 out */
				for (long i = 0; i < block; i++) f[ch][i] = dsp_q_to_float(q[ch][i]);
				if (kind == 2) float_df1(cf, &f1[ch], f[ch], block);
				else float_tdf2(cf, f2[ch], f[ch], block);
				for (long i = 0; i < block; i++) q[ch][i] = (int32_t)lrintf(f[ch][i] * (float)(1 << DSP_Q));
			}
		}
		cpu += cpu_now() - t0;
		frames += block;
	}
	return cpu / ((double)frames / rate) * 100;
}

/* The float forms' error against double on 2 s of the signal (after 1 s to settle), dBFS RMS. */
static void float_error(const double c[5], unsigned rate, double *e_df1, double *e_tdf2) {
	long n = (long)rate * 3, t = 0;
	uint32_t rng = 99;
	int32_t *il = malloc((size_t)n * 2 * sizeof *il), *qd = malloc((size_t)n * sizeof *qd);
	float *a = malloc((size_t)n * sizeof *a), *b = malloc((size_t)n * sizeof *b);
	if (!il || !qd || !a || !b) {
		*e_df1 = *e_tdf2 = NAN;
		free(il), free(qd), free(a), free(b);
		return;
	}
	make_signal(il, n, rate, &rng, &t);
	for (long i = 0; i < n; i++) {
		qd[i] = dsp_q_from_s32(il[2 * i]) / 2;
		a[i] = b[i] = dsp_q_to_float(qd[i]);
	}
	dbl_t ds = {0};
	dbl_block(c, &ds, qd, n);
	f_df1_t f1 = {0};
	float f2[2] = {0};
	const float cf[5] = {(float)c[0], (float)c[1], (float)c[2], (float)c[3], (float)c[4]};
	float_df1(cf, &f1, a, n);
	float_tdf2(cf, f2, b, n);
	double s1 = 0, s2 = 0;
	for (long i = rate; i < n; i++) {
		double ref = dsp_q_to_float(qd[i]);
		s1 += (a[i] - ref) * (a[i] - ref);
		s2 += (b[i] - ref) * (b[i] - ref);
	}
	*e_df1 = 10 * log10(s1 / (double)(n - rate) + 1e-30);
	*e_tdf2 = 10 * log10(s2 / (double)(n - rate) + 1e-30);
	free(il), free(qd), free(a), free(b);
}

static int run_bands(double seconds) {
	printf("one biquad (peak +3 dB, Q 0.71), stereo, 10 ms blocks, %.0f s of audio each: CPU %% of one core\n", seconds);
	printf("%8s %6s %6s %8s %8s %8s %8s %8s %10s %10s\n", "rate", "hz", "path", "df1", "delta", "double", "f-df1", "f-tdf2",
		   "err-df1", "err-tdf2");
	for (size_t r = 0; r < NRATES; r++) {
		unsigned rate = RATES[r];
		if (rate != 48000 && rate != 192000 && rate != 384000 && rate != 44100) continue;
		for (size_t h = 0; h < NHZ; h++) {
			double c[5];
			design(DSP_EQ_PEAK, HZ[h], 3.0, 0.71, rate, c);
			dsp_fq_t fq;
			bool fixed = dsp_fq_quantize(c, rate, &fq);
			double tf = fixed ? time_path(0, c, &fq, rate, seconds) : NAN;
			double ts = time_path(4, c, &fq, rate, seconds);
			double td = time_path(1, c, &fq, rate, seconds);
			double t1 = time_path(2, c, &fq, rate, seconds), t2 = time_path(3, c, &fq, rate, seconds);
			double e1, e2;
			float_error(c, rate, &e1, &e2);
			printf("%8u %6.0f %6s %8.2f %8.2f %8.2f %8.2f %8.2f %10.1f %10.1f\n", rate, HZ[h], fixed ? "df1" : "delta",
				   tf, ts, td, t1, t2, e1, e2);
			fflush(stdout);
		}
	}
	return 0;
}

int main(int argc, char **argv) {
	double seconds = argc > 2 ? atof(argv[2]) : 5;
	if (seconds <= 0) seconds = 5;
	if (argc > 1 && strcmp(argv[1], "bands") == 0) return run_bands(seconds);
	if (argc > 1 && strcmp(argv[1], "chain") == 0) return run_chain(seconds);
	fprintf(stderr, "usage: relay_bench chain|bands [seconds]\n");
	return 2;
}
