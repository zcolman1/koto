/* make check-sonic32: sonic must time-stretch the same with a 32-bit long (the
 * R1 is MIPS32) as with a 64-bit one. Writes sonic's output, for 20 s of a loud
 * 44.1 kHz music-like stereo signal at 1.5x, as raw floats to stdout; the
 * Makefile builds this natively and with -m32 -msse2 -mfpmath=sse (SSE so that
 * float rounding matches) and compares the two outputs byte for byte. Without
 * sonic's local patch (third_party/sonic/patches) the pitch search overflows
 * in the 32-bit build and the outputs differ. Quality 0 and the float API, as
 * the engine uses them. */
#include <stdint.h>
#include <stdio.h>

#include "src/engine/sonic_adapter.h"

#define RATE 44100
#define SECONDS 20
#define CHUNK 4096

/* A loud sawtooth bass under a chord of slightly detuned triangle waves, plus
 * noise; the weights sum to 1, so it peaks at 0.9. Integer phases and
 * plain float arithmetic only, so that both builds get the same input (libm
 * may differ between them). Phase increments are f * 2^32 / RATE. */
static float sample(uint32_t n, int ch, uint32_t *rng) {
	static const uint32_t inc[] = {16050127, 21474836, 26996937, 32100254, 42881499, 53993875, 64210248, 85714302};
	float v = 0.0f;
	for (int k = 0; k < 8; k++) {
		float x = (float)(n * (inc[k] + ch * inc[k] / 500)) / 4294967296.0f;
		v += (x < 0.5f ? 4.0f * x - 1.0f : 3.0f - 4.0f * x) * 0.04f;
	}
	v += ((float)(n * 5356535u) / 4294967296.0f * 2.0f - 1.0f) * 0.5f; /* 55 Hz */
	*rng = *rng * 1664525u + 1013904223u;
	v += ((float)(*rng >> 8) / 16777216.0f * 2.0f - 1.0f) * 0.18f;
	return 0.9f * v;
}

int main(void) {
	static float in[2 * CHUNK], out[2 * CHUNK];
	uint32_t rng = 1;
	sonicStream st = sonicCreateStream(RATE, 2);
	if (!st) return 1;
	sonicSetQuality(st, 0);
	sonicSetSpeed(st, 1.5f);
	for (uint32_t n = 0; n < RATE * SECONDS; n += CHUNK) {
		for (int i = 0; i < CHUNK; i++)
			for (int ch = 0; ch < 2; ch++) in[2 * i + ch] = sample(n + i, ch, &rng);
		if (!sonicWriteFloatToStream(st, in, CHUNK)) return 1;
		int got;
		while ((got = sonicReadFloatFromStream(st, out, CHUNK)) > 0)
			if (fwrite(out, sizeof out[0], 2 * (size_t)got, stdout) != 2 * (size_t)got) return 1;
	}
	if (!sonicFlushStream(st)) return 1;
	int got;
	while ((got = sonicReadFloatFromStream(st, out, CHUNK)) > 0)
		if (fwrite(out, sizeof out[0], 2 * (size_t)got, stdout) != 2 * (size_t)got) return 1;
	sonicDestroyStream(st);
	return fflush(stdout) != 0;
}
