#include "src/engine/pcm.h"
#include "src/engine/output.h"

void pcm_pack(const int32_t *in, void *out, long samples, int container_bits) {
	if (container_bits == 16) {
		int16_t *o = out;
		for (long i = 0; i < samples; i++) o[i] = (int16_t)(in[i] >> 16);
	} else {
		int32_t *o = out;
		for (long i = 0; i < samples; i++) o[i] = in[i] >> 8;
	}
}

/* pcm_quantize at a container of 32 - shift bits (8 <= shift <= 24), all in
 * 32-bit arithmetic: what quantize_any does in 64 bits, sample for sample.
 * With k = 32 - shift, its noise is floor((r1 + r2 - 2^32) / 2^k): the 33-bit
 * sum r1 + r2 is carry * 2^32 + lo, so that is (lo >> k) + carry * 2^shift -
 * 2^shift. Its sum s + noise + lsb / 2, shifted down, is (s >> shift) plus the
 * low bits' share, ((s & (lsb - 1)) + noise + lsb / 2) >> shift, which no
 * longer overflows (|noise| <= lsb). */
static inline __attribute__((always_inline)) void quantize_fixed(int32_t *s, long samples, const int shift,
																	uint32_t *rng) {
	const int32_t lsb = 1 << shift, max = (int32_t)(0x7fffffffu >> shift), min = -max - 1;
	uint32_t x = *rng ? *rng : 0x9e3779b9u;
	for (long i = 0; i < samples; i++) {
		x ^= x << 13; x ^= x >> 17; x ^= x << 5;
		uint32_t r1 = x;
		x ^= x << 13; x ^= x >> 17; x ^= x << 5;
		uint32_t lo = r1 + x;
		int32_t carry = lo < r1;
		/* noise + lsb / 2 */
		int32_t nh = (int32_t)(lo >> (32 - shift)) + (carry << shift) - lsb / 2;
		int32_t v = s[i];
		int32_t q = (v >> shift) + (((v & (lsb - 1)) + nh) >> shift);
		if (q > max) q = max;
		if (q < min) q = min;
		s[i] = (int32_t)((uint32_t)q << shift);
	}
	*rng = x;
}

static void quantize_any(int32_t *s, long samples, int container_bits, uint32_t *rng) {
	int shift = 32 - container_bits;
	int64_t lsb = (int64_t)1 << shift;
	int64_t max = ((int64_t)1 << (container_bits - 1)) - 1, min = -max - 1;
	uint32_t x = *rng ? *rng : 0x9e3779b9u;
	for (long i = 0; i < samples; i++) {
		x ^= x << 13; x ^= x >> 17; x ^= x << 5;
		uint32_t r1 = x;
		x ^= x << 13; x ^= x >> 17; x ^= x << 5;
		/* r1 + r2 over 2^32, minus 1, is the triangular value in [-1, 1) LSB;
		 * lsb x that, over 2^32, is it in units of the 32-bit sample. */
		int64_t noise = ((int64_t)r1 + (int64_t)x - ((int64_t)1 << 32)) * lsb >> 32;
		int64_t q = (s[i] + noise + lsb / 2) >> shift;
		if (q > max) q = max;
		if (q < min) q = min;
		s[i] = (int32_t)(q * lsb);
	}
	*rng = x;
}

void pcm_quantize(int32_t *s, long samples, int container_bits, uint32_t *rng) {
	if (container_bits == 16) quantize_fixed(s, samples, 16, rng);
	else if (container_bits == 24) quantize_fixed(s, samples, 8, rng);
	else quantize_any(s, samples, container_bits, rng);
}

void pcm_mono_to_stereo(const int32_t *in, int32_t *out, long frames) {
	for (long i = 0; i < frames; i++) {
		out[2 * i] = in[i];
		out[2 * i + 1] = in[i];
	}
}

out_format_t output_format_for(const audio_format_t *src) {
	out_format_t f;
	f.rate = src->rate;
	f.channels = src->channels == 1 ? 2 : src->channels;
	f.container_bits = src->bits <= 16 ? 16 : 24;
	f.dop = src->dop;
	return f;
}

bool out_format_equal(const out_format_t *a, const out_format_t *b) {
	return a->rate == b->rate && a->channels == b->channels &&
		   a->container_bits == b->container_bits && a->dop == b->dop;
}
