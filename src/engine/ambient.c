#include "src/engine/ambient.h"

#include <math.h>
#include <string.h>

#include "src/engine/xfade.h"

/* The noises start from xorshift32, a uniform int32 per sample, whose RMS is
 * 2^31 / sqrt 3. Each colour's scale takes its loudness to AMB_NOISE_LUFS,
 * so that a change of colour does not jump in level (equal RMS made white
 * and pink far louder than brown): its RMS is AMB_NOISE_LUFS less its
 * loudness at 0 dBFS RMS (ambient.h), from the uniform's RMS as follows:
 *
 * - white: the uniform values as they are;
 * - pink: Paul Kellet's refined filter, whose output RMS is 3.0525 times its
 *   input's (the root of the sum of its impulse response squared);
 * - brown: a leaky integrator, b = leak b + sqrt(1 - leak^2) w, which keeps
 *   the input's RMS. leak puts the corner at 15 Hz at any rate (0.998 at
 *   44100 is 14 Hz). */
#define PINK_GAIN 3.0525
#define BROWN_CORNER_HZ 15.0

/* All in integers (the R1's FPU takes some thirty cycles over a multiply and
 * add): each pole b = a b + g w runs as b += g w - (1 - a) b with both gains in
 * Q32, so one 64-bit sum's top word is the step. The colour's scale is folded
 * into the gains on w. The states hold a half of pink's parts and 1/32 of
 * brown, which keeps them inside an int32 whatever the uniform values do. */
#define BROWN_SHIFT 5

/* Pink's parts (Paul Kellet's): 1 - a of its first five poles, and the gains
 * on w. The sixth pole is negative and runs the plain way; the last two gains
 * are the direct part's and the one-sample delay's. */
#define Q32(v) ((int32_t)((v) * 0x1p32 + 0.5))
static const int32_t PINK_LEAK[5] = {Q32(0.00114), Q32(0.00668), Q32(0.03100), Q32(0.13350), Q32(0.45000)};
#define PINK_B5 ((int32_t)(0.7616 * 0x1p31 + 0.5)) /* Q31 */
static const double PINK_G[8] = {0.0555179, 0.0750759, 0.1538520, 0.3104856, 0.5329522, 0.0168980, 0.5362, 0.115926};

/* A different, never zero, start for each channel from one seed. */
static uint32_t seed_for(uint32_t seed, int c) {
	uint32_t z = seed + 0x9E3779B9u * (uint32_t)(c + 1);
	z = (z ^ (z >> 16)) * 0x85EBCA6Bu;
	z = (z ^ (z >> 13)) * 0xC2B2AE35u;
	z ^= z >> 16;
	return z ? z : 1;
}

void amb_noise_init(amb_noise_t *g, amb_kind_t kind, uint32_t rate, uint32_t seed) {
	memset(g, 0, sizeof *g);
	g->kind = kind;
	for (int c = 0; c < 2; c++) g->rng[c] = seed_for(seed, c);
	double lu0 = kind == AMB_PINK ? AMB_PINK_LU0 : kind == AMB_BROWN ? AMB_BROWN_LU0 : AMB_WHITE_LU0;
	double scale = pow(10, (AMB_NOISE_LUFS - lu0) / 20.0) * sqrt(3.0);
	if (kind == AMB_PINK) scale /= PINK_GAIN;
	double leak = exp(-2 * M_PI * BROWN_CORNER_HZ / (rate ? rate : AMB_NOISE_RATE));
	g->leak = (int32_t)lrint((1 - leak) * 0x1p32);
	if (kind == AMB_PINK)
		for (int i = 0; i < 8; i++) g->k[i] = (int32_t)lrint(PINK_G[i] * scale / 2 * 0x1p32);
	else
		g->k[0] = (int32_t)lrint(scale * (kind == AMB_BROWN ? sqrt(1 - leak * leak) / (1 << BROWN_SHIFT) : 1) * 0x1p32);
}

static int32_t sat32(int64_t v) {
	return v > INT32_MAX ? INT32_MAX : v < INT32_MIN ? INT32_MIN : (int32_t)v;
}

/* The top word of v, rounded. */
static inline int32_t top(int64_t v) {
	return (int32_t)((v + ((int64_t)1 << 31)) >> 32);
}

static inline uint32_t rng_next(uint32_t x) {
	x ^= x << 13, x ^= x >> 17, x ^= x << 5;
	return x;
}

static uint32_t render_pink(const int32_t k[8], int32_t b[7], uint32_t x, int32_t *out, long frames) {
	int32_t b0 = b[0], b1 = b[1], b2 = b[2], b3 = b[3], b4 = b[4], b5 = b[5], b6 = b[6];
	for (long i = 0; i < frames; i++) {
		x = rng_next(x);
		const int64_t w = (int32_t)x;
		b0 += top(w * k[0] - (int64_t)b0 * PINK_LEAK[0]);
		b1 += top(w * k[1] - (int64_t)b1 * PINK_LEAK[1]);
		b2 += top(w * k[2] - (int64_t)b2 * PINK_LEAK[2]);
		b3 += top(w * k[3] - (int64_t)b3 * PINK_LEAK[3]);
		b4 += top(w * k[4] - (int64_t)b4 * PINK_LEAK[4]);
		b5 = -top(w * k[5] + (int64_t)b5 * PINK_B5 * 2);
		const int64_t y = (int64_t)b0 + b1 + b2 + b3 + b4 + b5 + b6 + top(w * k[6]);
		b6 = top(w * k[7]);
		out[2 * i] = sat32(y * 2);
	}
	b[0] = b0, b[1] = b1, b[2] = b2, b[3] = b3, b[4] = b4, b[5] = b5, b[6] = b6;
	return x;
}

static uint32_t render_brown(int32_t gain, int32_t leak, int32_t *state, uint32_t x, int32_t *out, long frames) {
	int32_t b = *state;
	for (long i = 0; i < frames; i++) {
		x = rng_next(x);
		b += top((int64_t)(int32_t)x * gain - (int64_t)b * leak);
		out[2 * i] = sat32((int64_t)b * (1 << BROWN_SHIFT));
	}
	*state = b;
	return x;
}

static uint32_t render_white(int32_t gain, uint32_t x, int32_t *out, long frames) {
	for (long i = 0; i < frames; i++) {
		x = rng_next(x);
		out[2 * i] = top((int64_t)(int32_t)x * gain);
	}
	return x;
}

void amb_noise_render(amb_noise_t *g, int32_t *out, long frames) {
	for (int c = 0; c < 2; c++) {
		uint32_t *x = &g->rng[c];
		if (g->kind == AMB_PINK) *x = render_pink(g->k, g->st[c], *x, out + c, frames);
		else if (g->kind == AMB_BROWN) *x = render_brown(g->k[0], g->leak, g->st[c], *x, out + c, frames);
		else *x = render_white(g->k[0], *x, out + c, frames);
	}
}

/* The converter walks the input in steps of in_rate / out_rate frames. The
 * place is exact: a whole part, the frames taken, and ph in 1 / out_rate of a
 * frame, so the same output comes whatever the calls. Each output lies
 * between win[1] and win[2], ph of the way; win[0] and win[3] are its outer
 * points. Moving on a frame drops win[0] and takes the next input as win[3].
 * The window starts on silence, so the first input frame comes out 3 frames
 * in. */
void amb_conv_init(amb_conv_t *c, uint32_t in_rate, uint32_t out_rate) {
	memset(c, 0, sizeof *c);
	c->in_rate = in_rate;
	c->out_rate = out_rate;
	/* 2^31 / out_rate, with as many bits below it as an uint32 takes. */
	while (c->shift < 30 && ((uint64_t)1 << (32 + c->shift)) / (out_rate ? out_rate : 1) <= UINT32_MAX) c->shift++;
	c->inv = (uint32_t)(((uint64_t)1 << (31 + c->shift)) / (out_rate ? out_rate : 1));
}

long amb_conv_need(const amb_conv_t *c, long out_frames) {
	if (c->in_rate == c->out_rate) return out_frames;
	return (long)((c->ph + (uint64_t)out_frames * c->in_rate) / c->out_rate);
}

void amb_conv_process(amb_conv_t *c, const int32_t *in, int32_t *out, long out_frames) {
	if (c->in_rate == c->out_rate) {
		memcpy(out, in, (size_t)out_frames * 2 * sizeof *out);
		return;
	}
	int32_t(*w)[2] = c->win;
	for (long i = 0; i < out_frames; i++) {
		const int32_t t = (int32_t)(((uint64_t)c->ph * c->inv) >> c->shift); /* Q31, under 1 */
		for (int ch = 0; ch < 2; ch++) {
			/* p1 + t/2 (p2 - p0 + t (2 p0 - 5 p1 + 4 p2 - p3 + t (3 (p1 - p2) +
			 * p3 - p0))), everything in the brackets over 16 so that it fits
			 * an int32 (the largest, the second, is 12 times a sample). */
			const int32_t p0 = w[0][ch] >> 4, p1 = w[1][ch] >> 4, p2 = w[2][ch] >> 4, p3 = w[3][ch] >> 4;
			int32_t y = 3 * (p1 - p2) + p3 - p0;
			y = 2 * p0 - 5 * p1 + 4 * p2 - p3 + 2 * top((int64_t)y * t);
			y = p2 - p0 + 2 * top((int64_t)y * t);
			out[2 * i + ch] = sat32(w[1][ch] + (int64_t)top((int64_t)y * t) * 16);
		}
		c->ph += c->in_rate;
		while (c->ph >= c->out_rate) {
			c->ph -= c->out_rate;
			for (int ch = 0; ch < 2; ch++) w[0][ch] = w[1][ch], w[1][ch] = w[2][ch], w[2][ch] = w[3][ch], w[3][ch] = in[ch];
			in += 2;
		}
	}
}

int32_t amb_db10_q31(int db10) {
	if (db10 >= 0) return INT32_MAX;
	if (db10 <= AMB_GAIN_MIN_DB * 10) return 0;
	return (int32_t)lrint(pow(10, db10 / 200.0) * 2147483647.0);
}

void amb_gain_init(amb_gain_t *g, uint32_t rate) {
	memset(g, 0, sizeof *g);
	g->rate = rate;
}

/* The ramp's step is truncated, so the ramp falls short and never passes the
 * target; its last frame lands on it. */
void amb_gain_to(amb_gain_t *g, int32_t target_q31, uint32_t ms) {
	long n = (long)((uint64_t)ms * g->rate / 1000);
	g->target = target_q31;
	g->left = n;
	if (n == 0) {
		g->cur = target_q31;
		return;
	}
	g->acc = (int64_t)g->cur * 65536;
	g->step = ((int64_t)target_q31 - g->cur) * 65536 / n;
}

bool amb_gain_quiet(const amb_gain_t *g) {
	return g->cur == 0 && g->left == 0;
}

/* The ramp a frame on. */
static inline void gain_tick(amb_gain_t *g) {
	if (g->left) {
		if (--g->left == 0) {
			g->cur = g->target;
		} else {
			g->acc += g->step;
			g->cur = (int32_t)(g->acc >> 16);
		}
	}
}

bool amb_gain_unity(const amb_gain_t *g) {
	return g->cur == INT32_MAX && g->left == 0;
}

void amb_scale(int32_t *p, long frames, amb_gain_t *g) {
	for (long i = 0; i < frames && !amb_gain_unity(g); i++) {
		gain_tick(g);
		int64_t gain = g->cur;
		p[2 * i] = (int32_t)(((int64_t)p[2 * i] * gain) >> 31);
		p[2 * i + 1] = (int32_t)(((int64_t)p[2 * i + 1] * gain) >> 31);
	}
}

void amb_mix(int32_t *dst, const int32_t *amb, long frames, amb_gain_t *g) {
	for (long i = 0; i < frames; i++) {
		gain_tick(g);
		int64_t gain = g->cur;
		if (gain == 0) continue;
		dst[2 * i] = sat32(dst[2 * i] + (((int64_t)amb[2 * i] * gain) >> 31));
		dst[2 * i + 1] = sat32(dst[2 * i + 1] + (((int64_t)amb[2 * i + 1] * gain) >> 31));
	}
}

void amb_add(int32_t *dst, const int32_t *amb, long frames) {
	for (long i = 0; i < 2 * frames; i++) dst[i] = sat32((int64_t)dst[i] + amb[i]);
}

long amb_blend_frames(uint64_t total_frames, uint32_t rate) {
	if (total_frames == 0) return 0;
	if (total_frames * 1000 < (uint64_t)AMB_MIN_LOOP_MS * rate) return -1;
	uint64_t n = (uint64_t)AMB_BLEND_MS * rate / 1000, quarter = total_frames / 4;
	return (long)(quarter < n ? quarter : n);
}

/* xfade_mix gives each frame xfade_gains' pair, with one division a call. */
void amb_blend(int32_t *out, const int32_t *tail, const int32_t *head, long frames, uint64_t k0, uint64_t n) {
	if (out != head) memmove(out, head, (size_t)frames * 2 * sizeof *out);
	xfade_mix(out, tail, frames, k0, n);
}
