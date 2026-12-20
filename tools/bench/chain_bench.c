/* bench: the engine's per-pass chain for PCM with the DSP on (ReplayGain, a
 * ten-filter EQ, dither to the container, the pack), now against the same
 * chain as of a base commit (old_*: tools/bench/old_objs.sh), and a check
 * that both make the same samples.
 *   chain_bench [seconds]        both chains on 1024-frame passes of 16-bit
 *                                content at 44.1 kHz: CPU % of one core
 *   chain_bench verify [rounds]  both over random settings, gains, signals,
 *                                pass sizes and reconfigures: any sample that
 *                                differs is reported (exit 1)
 *   chain_bench one old|new [seconds]  one chain alone (for an instruction
 *                                count under an emulator) */
#include "src/engine/dsp.h"
#include "src/engine/dsp_fixed.h"
#include "src/engine/pcm.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

dsp_t *old_dsp_create(void);
void old_dsp_destroy(dsp_t *d);
bool old_dsp_settings_parse(const char *text, dsp_settings_t *s);
bool old_dsp_configure(dsp_t *d, uint32_t rate, const dsp_settings_t *s);
void old_dsp_set_gain(dsp_t *d, const media_gain_t *g);
bool old_dsp_active(const dsp_t *d);
long old_dsp_process(dsp_t *d, const int32_t *in, long frames, int32_t *out, long cap);
long old_dsp_flush(dsp_t *d, int32_t *out, long cap);
void old_dsp_reset(dsp_t *d);
void old_pcm_quantize(int32_t *s, long samples, int container_bits, uint32_t *rng);
void old_pcm_pack(const int32_t *in, void *out, long samples, int container_bits);

typedef struct {
	const char *name;
	dsp_t *(*create)(void);
	void (*destroy)(dsp_t *);
	bool (*configure)(dsp_t *, uint32_t, const dsp_settings_t *);
	void (*set_gain)(dsp_t *, const media_gain_t *);
	bool (*active)(const dsp_t *);
	long (*process)(dsp_t *, const int32_t *, long, int32_t *, long);
	long (*flush)(dsp_t *, int32_t *, long);
	void (*reset)(dsp_t *);
	void (*quantize)(int32_t *, long, int, uint32_t *);
	void (*pack)(const int32_t *, void *, long, int);
} chain_t;

static const chain_t chains[2] = {
	{"old", old_dsp_create, old_dsp_destroy, old_dsp_configure, old_dsp_set_gain, old_dsp_active, old_dsp_process,
	 old_dsp_flush, old_dsp_reset, old_pcm_quantize, old_pcm_pack},
	{"new", dsp_create, dsp_destroy, dsp_configure, dsp_set_gain, dsp_active, dsp_process, dsp_flush, dsp_reset,
	 pcm_quantize, pcm_pack},
};

#define TEN                                                                                                         \
	"rg=album eq=custom peq=1:ls:80:4.0:0.71;1:peak:160:-3.0:4.00;1:peak:320:2.0:2.00;1:peak:640:-2.0:8.00;1:peak:" \
	"1250:3.0:1.41;1:peak:2500:-4.0:6.00;1:peak:5000:2.5:3.00;1:peak:8000:-3.0:8.00;1:peak:12000:2.0:2.00;1:hs:"    \
	"10000:3.0:0.71"

static double cpu_now(void) {
	struct timespec t;
	clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t);
	return t.tv_sec + t.tv_nsec / 1e9;
}

static uint64_t rng_state = 0x243f6a8885a308d3ull;
static uint32_t rnd(void) {
	rng_state ^= rng_state << 13, rng_state ^= rng_state >> 7, rng_state ^= rng_state << 17;
	return (uint32_t)(rng_state >> 16);
}
static int rnd_in(int lo, int hi) { return lo + (int)(rnd() % (uint32_t)(hi - lo + 1)); }

/* --- timing ----------------------------------------------------------------- */

#define PASS 1024
#define RATE 44100

/* One second of 16-bit music-like content (three tones and some noise), as a
 * decoder hands it over (s32). */
static void make_content(int32_t *s, long frames) {
	for (long i = 0; i < frames; i++) {
		double t = (double)i / RATE;
		double v = 0.3 * sin(2 * M_PI * 110 * t) + 0.2 * sin(2 * M_PI * 1234.5 * t) + 0.1 * sin(2 * M_PI * 6000 * t);
		for (int ch = 0; ch < 2; ch++) {
			double n = ((int)(rnd() % 2001) - 1000) / 1000.0 * 0.05;
			long q = lround((v + n) * (ch ? 0.9 : 1.0) * 32767);
			s[2 * i + ch] = (int32_t)(q * 65536);
		}
	}
}

/* secs of audio through c's chain; returns the CPU seconds and a hash of the
 * packed output. */
static double run_chain(const chain_t *c, const int32_t *content, double secs, uint32_t *hash) {
	dsp_settings_t s;
	if (!dsp_settings_parse(TEN, &s)) exit(2);
	dsp_t *d = c->create();
	if (!c->configure(d, RATE, &s)) exit(2);
	media_gain_t g = {-6.2f, 0.98f, -7.4f, 0.99f};
	c->set_gain(d, &g);
	static int32_t buf[PASS * 2];
	static int16_t out[PASS * 2];
	uint32_t rng = 0, h = 2166136261u;
	long passes = (long)(secs * RATE / PASS), pos = 0;
	double t0 = cpu_now();
	for (long k = 0; k < passes; k++) {
		if (pos + PASS > RATE) pos = 0;
		memcpy(buf, content + 2 * pos, sizeof buf); /* what the decoder writes */
		pos += PASS;
		if (c->process(d, buf, PASS, buf, PASS) != PASS) exit(3);
		c->quantize(buf, PASS * 2, 16, &rng);
		c->pack(buf, out, PASS * 2, 16);
		h = (h ^ (uint32_t)out[k % (PASS * 2)]) * 16777619u ^ (uint32_t)out[(k * 7) % (PASS * 2)];
	}
	double t = cpu_now() - t0;
	c->destroy(d);
	*hash = h;
	return t;
}

static int bench(double secs) {
	static int32_t content[RATE * 2];
	make_content(content, RATE);
	double best[2] = {1e9, 1e9};
	uint32_t hash[2];
	printf("%d Hz, %d-frame passes, %.0f s of audio a run: ReplayGain album, ten-filter EQ, dither to 16 bits, pack\n",
		   RATE, PASS, secs);
	for (int round = 0; round < 3; round++)
		for (int v = 0; v < 2; v++) {
			double t = run_chain(&chains[v], content, secs, &hash[v]);
			printf("  %s: %6.3f s CPU = %5.2f%% of one core, %.3f ms a pass\n", chains[v].name, t, t / secs * 100,
				   t / (secs * RATE / PASS) * 1e3);
			if (t < best[v]) best[v] = t;
		}
	printf("best: old %.2f%%, new %.2f%% of one core (%.0f%% of old's time)%s\n", best[0] / secs * 100,
		   best[1] / secs * 100, best[1] / best[0] * 100, hash[0] == hash[1] ? "" : "  OUTPUT DIFFERS");
	return hash[0] == hash[1] ? 0 : 1;
}

/* --- verify ----------------------------------------------------------------- */

static const char *presets[] = {"eq=quiet", "eq=bass", "eq=off", ""};
static const char *types[] = {"peak", "ls", "hs"};

/* Random settings text: a preset, or a custom EQ of 1..10 random slots (some
 * extreme), and random ReplayGain, preamp, balance and now and then speed. */
static void random_settings(char *buf, size_t n, bool speed) {
	int len = 0;
	static const char *rg[] = {"off", "track", "album"};
	len += snprintf(buf + len, n - len, "rg=%s preamp=%.1f balance=%d", rg[rnd() % 3], rnd_in(-24, 24) * 0.5,
					rnd() % 3 ? 0 : rnd_in(-20, 20));
	if (speed && rnd() % 6 == 0) len += snprintf(buf + len, n - len, " speed=%.2f", rnd_in(10, 60) * 0.05);
	if (rnd() % 5 == 0) {
		snprintf(buf + len, n - len, " %s", presets[rnd() % 4]);
		return;
	}
	len += snprintf(buf + len, n - len, " eq=custom peq=");
	int slots = rnd_in(1, 10);
	for (int i = 0; i < slots; i++) {
		int hz = rnd() % 4 == 0 ? (rnd() % 2 ? 20 : 20000) : (int)lround(20 * pow(1000, rnd() % 10001 / 10000.0));
		if (hz > 20000) hz = 20000;
		double gain = rnd() % 5 == 0 ? (rnd() % 2 ? 12.0 : -12.0) : rnd_in(-120, 120) / 10.0;
		double q = rnd() % 5 == 0 ? (rnd() % 2 ? 0.1 : 10.0) : rnd_in(10, 1000) / 100.0;
		len += snprintf(buf + len, n - len, "%s%d:%s:%d:%.1f:%.2f", i ? ";" : "", rnd() % 8 ? 1 : 0, types[rnd() % 3],
						hz, gain, q);
	}
}

static media_gain_t random_gain(void) {
	if (rnd() % 6 == 0) return media_gain_unknown();
	media_gain_t g;
	float *f[4] = {&g.track_db, &g.track_peak, &g.album_db, &g.album_peak};
	for (int i = 0; i < 4; i += 2) {
		int k = rnd() % 8;
		*f[i] = k == 0 ? NAN : k == 1 ? 24.0f : k == 2 ? -40.0f : rnd_in(-200, 150) / 10.0f;
		k = rnd() % 6;
		*f[i + 1] = k == 0 ? NAN : k == 1 ? 0.05f : k == 2 ? 2.0f : rnd_in(1, 1200) / 1000.0f;
	}
	return g;
}

/* n frames of a random kind of signal: full-range noise, 16-bit or 24-bit
 * content, rail squares, exact silence with or without sparse clicks, tiny
 * values, a sine. */
static void random_signal(int32_t *s, long n, int kind, long *phase) {
	for (long i = 0; i < n; i++, ++*phase)
		for (int ch = 0; ch < 2; ch++) {
			int32_t v;
			switch (kind) {
			case 0: v = (int32_t)rnd(); break;
			case 1: v = (int32_t)(rnd() & 0xffff0000u); break;
			case 2: v = (int32_t)(rnd() & 0xffffff00u); break;
			case 3: v = (*phase / (1 + ch * 3)) % 64 < 32 ? INT32_MAX : INT32_MIN; break;
			case 4: v = 0; break;
			case 5: v = rnd() % 3000 == 0 ? (int32_t)rnd() : 0; break;
			case 6: v = (int32_t)(rnd() % 64) - 32; break;
			case 7: v = (*phase & 1) ? INT32_MIN : INT32_MAX; break;
			default: v = (int32_t)lround(sin(*phase * (0.001 + ch * 0.03)) * 2147483000.0); break;
			}
			s[2 * i + ch] = v;
		}
}

static long mismatches;

static void compare(const char *what, const int32_t *a, const int32_t *b, long n, const char *settings) {
	for (long i = 0; i < n; i++)
		if (a[i] != b[i]) {
			if (mismatches++ < 10)
				printf("MISMATCH %s at %ld: old %ld new %ld (%s)\n", what, i, (long)a[i], (long)b[i], settings);
			return;
		}
}

static long verify_fq(long rounds);

static int verify(long rounds) {
	long fq = verify_fq(rounds * 20);
	printf("verify: dsp_fq_block against dsp_fq_block_c: %ld filters, %ld samples\n", rounds * 20, fq);
	enum { CAP = 8 * DSP_MAX_FRAMES };
	static int32_t in[2 * DSP_MAX_FRAMES], buf[2][2 * CAP];
	static uint8_t packed[2][4 * 2 * CAP];
	static const uint32_t rates[] = {8000, 22050, 44100, 48000, 88200, 96000, 176400, 192000, 384000};
	long frames_total = 0, passes_total = 0;
	for (long r = 0; r < rounds; r++) {
		char text[1024];
		dsp_settings_t s;
		do random_settings(text, sizeof text, true);
		while (!dsp_settings_parse(text, &s));
		uint32_t rate = rates[rnd() % (sizeof rates / sizeof *rates)];
		dsp_t *d[2] = {old_dsp_create(), dsp_create()};
		bool ok[2] = {old_dsp_configure(d[0], rate, &s), dsp_configure(d[1], rate, &s)};
		if (ok[0] != ok[1]) {
			mismatches++;
			printf("MISMATCH configure (%s)\n", text);
		}
		if (!ok[0]) goto next;
		media_gain_t g = random_gain();
		old_dsp_set_gain(d[0], &g), dsp_set_gain(d[1], &g);
		uint32_t rng[2] = {rnd(), 0};
		rng[1] = rng[0];
		int bits = rnd() % 2 ? 16 : 24;
		long phase = 0;
		int kind = rnd() % 9;
		for (int p = 0, np = rnd_in(4, 60); p < np; p++) {
			if (rnd() % 4 == 0) kind = rnd() % 9;
			long n = rnd() % 5 == 0 ? rnd_in(1, 16) : rnd_in(1, DSP_MAX_FRAMES);
			random_signal(in, n, kind, &phase);
			if (rnd() % 12 == 0) { /* another EQ or gain mid-stream: a fade or a ramp */
				dsp_settings_t t;
				char t_text[1024];
				do random_settings(t_text, sizeof t_text, false);
				while (!dsp_settings_parse(t_text, &t));
				t.speed_x100 = s.speed_x100;
				bool a = old_dsp_configure(d[0], rate, &t), b = dsp_configure(d[1], rate, &t);
				if (a != b) mismatches++, printf("MISMATCH reconfigure (%s)\n", t_text);
			}
			if (rnd() % 25 == 0) {
				media_gain_t h = random_gain();
				old_dsp_set_gain(d[0], &h), dsp_set_gain(d[1], &h);
			}
			if (rnd() % 30 == 0) old_dsp_reset(d[0]), dsp_reset(d[1]);
			if (old_dsp_active(d[0]) != dsp_active(d[1])) mismatches++, printf("MISMATCH active (%s)\n", text);
			bool inplace = s.speed_x100 == 100 && rnd() % 2;
			long w[2];
			for (int v = 0; v < 2; v++) {
				int32_t *o = buf[v];
				if (inplace) memcpy(o, in, (size_t)n * 2 * sizeof *in);
				w[v] = chains[v].process(d[v], inplace ? o : in, n, o, CAP);
			}
			if (w[0] != w[1]) {
				mismatches++;
				printf("MISMATCH frames %ld %ld (%s)\n", w[0], w[1], text);
				break;
			}
			if (w[0] < 0) break;
			compare("process", buf[0], buf[1], 2 * w[0], text);
			for (int v = 0; v < 2; v++) {
				chains[v].quantize(buf[v], 2 * w[v], bits, &rng[v]);
				chains[v].pack(buf[v], packed[v], 2 * w[v], bits);
			}
			compare("quantize", buf[0], buf[1], 2 * w[0], text);
			if (rng[0] != rng[1]) mismatches++, printf("MISMATCH rng (%s)\n", text);
			if (memcmp(packed[0], packed[1], (size_t)w[0] * 2 * (bits == 16 ? 2 : 4)))
				mismatches++, printf("MISMATCH pack (%s)\n", text);
			frames_total += n;
			passes_total++;
		}
		long f[2] = {old_dsp_flush(d[0], buf[0], CAP), dsp_flush(d[1], buf[1], CAP)};
		if (f[0] != f[1]) mismatches++, printf("MISMATCH flush (%s)\n", text);
		else if (f[0] > 0) compare("flush", buf[0], buf[1], 2 * f[0], text);
	next:
		old_dsp_destroy(d[0]), dsp_destroy(d[1]);
	}
	/* pcm_quantize and pcm_pack alone, at every container, over random and
	 * extreme samples. */
	for (long r = 0; r < rounds; r++) {
		static const int bits[] = {16, 24, 32, 8, 20};
		int b = bits[rnd() % 5];
		long n = rnd_in(1, 2 * DSP_MAX_FRAMES);
		random_signal(in, n / 2 + 1, rnd() % 9, &(long){0});
		for (long i = 0; i < n; i++)
			if (rnd() % 50 == 0) in[i] = rnd() % 2 ? INT32_MAX - (int32_t)(rnd() % 70000) : INT32_MIN + (int32_t)(rnd() % 70000);
		uint32_t rng[2] = {rnd() % 10 == 0 ? 0 : rnd(), 0};
		rng[1] = rng[0];
		memcpy(buf[0], in, (size_t)n * sizeof *in), memcpy(buf[1], in, (size_t)n * sizeof *in);
		old_pcm_quantize(buf[0], n, b, &rng[0]), pcm_quantize(buf[1], n, b, &rng[1]);
		compare("pcm_quantize", buf[0], buf[1], n, "alone");
		if (rng[0] != rng[1]) mismatches++, printf("MISMATCH rng alone (%d bits)\n", b);
		if (b == 16 || b == 24) {
			old_pcm_pack(in, packed[0], n, b), pcm_pack(in, packed[1], n, b);
			if (memcmp(packed[0], packed[1], (size_t)n * (b == 16 ? 2 : 4))) mismatches++, printf("MISMATCH pack alone\n");
		}
	}
	printf("verify: %ld chains, %ld passes, %ld frames; %ld mismatches\n", rounds, passes_total, frames_total,
		   mismatches);
	return mismatches ? 1 : 0;
}

/* dsp_fq_block (on the R1, the assembly) against dsp_fq_block_c over random
 * filters: real designs, and raw coefficients up to the bounds the
 * accumulator allows (|b0| + ... + |a2| under 16, |a1| under 2), unstable
 * ones included, which saturate; random states; blocks of every length from
 * 0, of the same signals as verify's. */
static long verify_fq(long rounds) {
	static int32_t a[2 * 4096 + 4], b[2 * 4096 + 4];
	long samples = 0;
	for (long r = 0; r < rounds; r++) {
		dsp_fq_t q;
		if (rnd() % 2) {
			double c[5], w = M_PI * (20 + rnd() % 20000) / 48000.0, A = pow(10, rnd_in(-120, 120) / 400.0);
			double al = sin(w) / (2 * rnd_in(10, 1000) / 100.0), cw = cos(w), a0 = 1 + al / A;
			c[0] = (1 + al * A) / a0, c[1] = -2 * cw / a0, c[2] = (1 - al * A) / a0, c[3] = -2 * cw / a0,
			c[4] = (1 - al / A) / a0;
			if (!dsp_fq_quantize(c, 48000, &q)) continue;
		} else {
			double budget = 15.99 * (1 << DSP_CQ);
			int32_t v[5];
			for (int k = 0; k < 5; k++) {
				double lim = k == 3 ? 1.999 * (1 << DSP_CQ) : budget / (5 - k);
				int m = rnd() % 4;
				double f = m == 0 ? 1.0 : m == 1 ? -1.0 : (rnd() / 4294967296.0) * 2 - 1;
				v[k] = (int32_t)(f * lim);
				budget -= fabs((double)v[k]);
			}
			q = (dsp_fq_t){v[0], v[1], v[2], v[3], v[4]};
		}
		dsp_fstate_t s0;
		switch (rnd() % 3) {
		case 0: s0 = (dsp_fstate_t){0, 0, 0, 0, 0, 0}; break;
		case 1:
			s0 = (dsp_fstate_t){(int32_t)rnd(), (int32_t)rnd(), (int32_t)rnd(), (int32_t)rnd(),
								rnd() & ((1u << DSP_CQ) - 1), rnd() % 2 ? rnd() % DSP_GATE_RUN : 0};
			break;
		default:
			s0 = (dsp_fstate_t){0, 0, (int32_t)(rnd() % 61) - 30, (int32_t)(rnd() % 61) - 30,
								rnd() & ((1u << DSP_CQ) - 1), DSP_GATE_RUN - 1 - rnd() % 8};
			break;
		}
		dsp_fstate_t sa = s0, sb = s0;
		for (int blk = 0, nb = rnd_in(1, 6); blk < nb; blk++) {
			long n = rnd() % 4 == 0 ? (long)(rnd() % 8) : rnd_in(0, 2 * 4096);
			long ph = rnd();
			random_signal(a, n / 2 + 1, rnd() % 9, &ph);
			memcpy(b, a, (size_t)n * sizeof *a);
			dsp_fq_block_c(&q, &sa, a, n);
			dsp_fq_block(&q, &sb, b, n);
			samples += n;
			if (memcmp(a, b, (size_t)n * sizeof *a) || sa.x1 != sb.x1 || sa.x2 != sb.x2 || sa.y1 != sb.y1 ||
				sa.y2 != sb.y2 || sa.e != sb.e || sa.quiet != sb.quiet) {
				if (mismatches++ < 10)
					printf("MISMATCH dsp_fq_block n %ld {%ld %ld %ld %ld %ld}: state %ld %ld %ld %ld %lld %lu vs %ld %ld "
						   "%ld %ld %lld %lu\n",
						   n, (long)q.b0, (long)q.b1, (long)q.b2, (long)q.a1, (long)q.a2, (long)sa.x1, (long)sa.x2,
						   (long)sa.y1, (long)sa.y2, (long long)sa.e, (unsigned long)sa.quiet, (long)sb.x1, (long)sb.x2,
						   (long)sb.y1, (long)sb.y2, (long long)sb.e, (unsigned long)sb.quiet);
				break;
			}
		}
	}
	return samples;
}

int main(int argc, char **argv) {
	if (argc > 1 && strcmp(argv[1], "verify") == 0) {
		if (argc > 3) rng_state ^= strtoull(argv[3], NULL, 0) * 0x9e3779b97f4a7c15ull;
		return verify(argc > 2 ? atol(argv[2]) : 200);
	}
	if (argc > 2 && strcmp(argv[1], "one") == 0) {
		static int32_t content[RATE * 2];
		make_content(content, RATE);
		uint32_t h;
		double t = run_chain(&chains[strcmp(argv[2], "new") == 0], content, argc > 3 ? atof(argv[3]) : 10, &h);
		printf("%s: %.3f s CPU, hash %08x\n", argv[2], t, (unsigned)h);
		return 0;
	}
	return bench(argc > 1 ? atof(argv[1]) : 10);
}
