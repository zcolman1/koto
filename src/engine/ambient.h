#ifndef R1_ENGINE_AMBIENT_H
#define R1_ENGINE_AMBIENT_H

#include <stdbool.h>
#include <stdint.h>

/* Ambient sound, the pure part: the noises, the rate converter for a card
 * file, the gain's ramps, the mix under the music and the loop's blend. No
 * I/O, no threads, no allocation: callers embed the structs. Samples are
 * interleaved left-justified int32 stereo (pcm.h). */

typedef enum { AMB_OFF, AMB_WHITE, AMB_PINK, AMB_BROWN, AMB_FILE } amb_kind_t;

#define AMB_LEVEL_DEFAULT_DB (-18)
/* The gain's floor, which is silence: the app's Level goes to -40 dB, an
 * Independent volume to -88 dB (the curve's span, volume.h). */
#define AMB_GAIN_MIN_DB (-96)
#define AMB_NOISE_LUFS (-23) /* every colour's loudness (BS.1770) */
/* Each colour's loudness at 0 dBFS RMS: its RMS is AMB_NOISE_LUFS less this.
 * Measured as test_noise_loudness does (K-weighted, ungated, stereo), the
 * mean of 44100 and 48000, which differ by 0.1 LU at most. */
#define AMB_WHITE_LU0 6.14
#define AMB_PINK_LU0 2.60
#define AMB_BROWN_LU0 (-4.81)
#define AMB_RAMP_MS 20
#define AMB_FADE_MS 2000
#define AMB_BLEND_MS 3000
#define AMB_MIN_LOOP_MS 2000
#define AMB_NOISE_RATE 48000 /* a noise's output rate when no track is loaded */

/* A noise generator. Left and right have their own state, so they are
 * uncorrelated. */
typedef struct amb_noise {
	amb_kind_t kind;
	uint32_t rng[2]; /* xorshift32, never 0 */
	int32_t st[2][7]; /* pink: the filter's poles; brown: st[c][0] the integrator */
	int32_t k[8];     /* the gains on the uniform values (ambient.c: PINK_G), Q32 */
	int32_t leak;     /* brown: 1 less its pole, Q32 */
} amb_noise_t;

/* kind is AMB_WHITE, AMB_PINK or AMB_BROWN. The same seed gives the same
 * noise. */
void amb_noise_init(amb_noise_t *g, amb_kind_t kind, uint32_t rate, uint32_t seed);
void amb_noise_render(amb_noise_t *g, int32_t *out, long frames);

/* A rate converter: 4-point cubic (Catmull-Rom), stereo, any ratio,
 * no anti-alias filter. The output does not depend on how the input is split
 * into calls. */
typedef struct amb_conv {
	uint32_t in_rate, out_rate;
	uint32_t ph;     /* the next output's place between win[1] and win[2], in 1 / out_rate */
	uint32_t inv;    /* ph x inv >> shift is that place as Q31 */
	int shift;
	int32_t win[4][2]; /* the last 4 input frames, oldest first */
} amb_conv_t;

void amb_conv_init(amb_conv_t *c, uint32_t in_rate, uint32_t out_rate);
/* The input frames the next amb_conv_process of out_frames takes. */
long amb_conv_need(const amb_conv_t *c, long out_frames);
/* Takes exactly amb_conv_need(c, out_frames) frames from in. */
void amb_conv_process(amb_conv_t *c, const int32_t *in, int32_t *out, long out_frames);

/* A gain in Q31 that ramps linearly to a target. */
typedef struct amb_gain {
	uint32_t rate;
	int32_t cur, target;
	int64_t acc, step; /* cur in Q47 while ramping, and its step per frame */
	long left;         /* frames to the target */
} amb_gain_t;

/* A gain in tenths of a dB: 0 and above is INT32_MAX, AMB_GAIN_MIN_DB and
 * below 0. */
int32_t amb_db10_q31(int db10);
/* At 0. */
void amb_gain_init(amb_gain_t *g, uint32_t rate);
/* A linear ramp from where the gain is to target_q31 over ms (0: at once). */
void amb_gain_to(amb_gain_t *g, int32_t target_q31, uint32_t ms);
/* At 0 with no ramp under way. */
bool amb_gain_quiet(const amb_gain_t *g);
/* dst = sat(dst + amb x g), frame by frame, the ramp moving on a frame at a
 * time. */
void amb_mix(int32_t *dst, const int32_t *amb, long frames, amb_gain_t *g);
/* p = p x g, frame by frame, the ramp moving on a frame at a time: the music's
 * gain under ambient. Nothing while g is at 1 (INT32_MAX) with no ramp. */
void amb_scale(int32_t *p, long frames, amb_gain_t *g);
/* At 1 (INT32_MAX) with no ramp under way. */
bool amb_gain_unity(const amb_gain_t *g);
/* dst = sat(dst + amb), frame by frame: amb_mix of what amb_mix put into a
 * silent dst, so that mixing in two steps gives the same samples. */
void amb_add(int32_t *dst, const int32_t *amb, long frames);

/* The loop's blend for a file of total_frames at rate: min(3 s, total / 4);
 * -1 for a file under 2 s (too short to loop); 0 when total is 0 (the length
 * is not known). */
long amb_blend_frames(uint64_t total_frames, uint32_t rate);
/* Frames k0 .. k0 + frames - 1 of a blend of n: out = tail x fading + head x
 * incoming (xfade_gains), saturated. out may be head, not tail. */
void amb_blend(int32_t *out, const int32_t *tail, const int32_t *head, long frames, uint64_t k0, uint64_t n);

#endif
