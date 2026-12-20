/* bench: dsp_configure time for a ten-filter EQ, and dsp_process cost. */
#include "src/engine/dsp.h"
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
static double now(void) { struct timespec t; clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t); return t.tv_sec + t.tv_nsec / 1e9; }
#define TEN "eq=custom peq=1:ls:80:4.0:0.71;1:peak:160:-3.0:4.00;1:peak:320:2.0:2.00;1:peak:640:-2.0:8.00;1:peak:1250:3.0:1.41;1:peak:2500:-4.0:6.00;1:peak:5000:2.5:3.00;1:peak:8000:-3.0:8.00;1:peak:12000:2.0:2.00;1:hs:10000:3.0:0.71"
#define TEN2 "eq=custom peq=1:ls:80:4.5:0.71;1:peak:160:-3.0:4.00;1:peak:320:2.0:2.00;1:peak:640:-2.0:8.00;1:peak:1250:3.0:1.41;1:peak:2500:-4.0:6.00;1:peak:5000:2.5:3.00;1:peak:8000:-3.0:8.00;1:peak:12000:2.0:2.00;1:hs:10000:3.0:0.71"
int main(void) {
	const char *sets[] = {TEN, TEN2, "eq=quiet", "eq=bass", "balance=6", "speed=1.5", "eq=quiet speed=1.5"};
	unsigned rates[] = {44100, 96000};
	static int32_t in[1024 * 2], out[65536 * 2];
	for (int i = 0; i < 2048; i++) in[i] = (int32_t)((rand() - RAND_MAX / 2) * 300.0);
	for (int r = 0; r < 2; r++) {
		dsp_t *d = dsp_create();
		dsp_settings_t a, b;
		dsp_settings_parse(TEN, &a); dsp_settings_parse(TEN2, &b);
		for (int k = 0; k < 4; k++) {
			double t0 = now();
			if (!dsp_configure(d, rates[r], k % 2 ? &b : &a)) return 1;
			printf("%u Hz ten-filter configure %d: %.1f ms, gain %.2f dB\n", rates[r], k, (now() - t0) * 1e3, dsp_gain_db(d));
		}
		dsp_destroy(d);
		for (size_t s = 0; s < sizeof sets / sizeof *sets; s++) {
			d = dsp_create(); dsp_settings_t x; dsp_settings_parse(sets[s], &x);
			if (!dsp_configure(d, rates[r], &x)) { printf("%s: refused\n", sets[s]); continue; }
			long frames = 0; double t0 = now();
			for (int it = 0; frames < (long)rates[r] * 5; it++) { if (dsp_process(d, in, 1024, out, 65536) < 0) return 2; frames += 1024; }
			double sec = now() - t0;
			printf("%u Hz %-24s %5.1f%% of one core (5 s of audio in %.2f s)\n", rates[r], s < 2 ? (s ? "ten-filter b" : "ten-filter") : sets[s], sec / 5 * 100, sec);
			dsp_destroy(d);
		}
	}
	return 0;
}
