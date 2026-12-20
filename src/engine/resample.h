#ifndef R1_ENGINE_RESAMPLE_H
#define R1_ENGINE_RESAMPLE_H

#include <stdint.h>

/* Integer-ratio upsampler for sample rates the sound card refuses (22050 ->
 * 44100 and the like). A polyphase FIR low-pass at 0.45 x the input rate, 48
 * taps per phase, Kaiser window (beta 8), coefficients computed at create.
 * Samples are interleaved, left-justified int32 in and out (see pcm.h); the
 * arithmetic is single-precision float and the output saturates.
 *
 * The filter's group delay is compensated: output frame k * factor + p is the
 * input signal at time k + p / factor (frame k * factor lines up with input
 * frame k). That needs input frames up to k + RESAMPLER_LOOKAHEAD, so the
 * output of the last RESAMPLER_LOOKAHEAD frames fed is held back until more
 * input arrives (or resampler_flush). Input before the first frame fed after a
 * create or reset counts as silence.
 *
 * The output does not depend on how the input is split across calls. */

/* Input frames held back after the frame being output. */
#define RESAMPLER_LOOKAHEAD 24
/* Input frames before frame k that its output depends on. Feeding this many
 * frames before a point P (and discarding their output) makes the output from
 * P on equal that of an uninterrupted run. */
#define RESAMPLER_LOOKBEHIND 23

typedef struct resampler resampler_t;

/* factor 2, 3, 4 or 6; channels 1 or 2. NULL on a bad argument or no memory. */
resampler_t *resampler_create(int factor, int channels);

/* Feeds in_frames frames and writes the output now available: exactly
 * in_frames x factor frames once RESAMPLER_LOOKAHEAD frames have been fed since
 * the last reset, fewer before. out_cap (frames) must be at least
 * in_frames x factor. Returns the frames written, or -1 if out_cap is short. */
long resampler_process(resampler_t *r, const int32_t *in, long in_frames, int32_t *out, long out_cap);

/* Input frames fed whose output is still held back (at most
 * RESAMPLER_LOOKAHEAD). */
long resampler_pending(const resampler_t *r);

/* Writes the held-back output as if silence followed (pending x factor frames;
 * out_cap must hold them), then resets. Returns the frames written, or -1. */
long resampler_flush(resampler_t *r, int32_t *out, long out_cap);

/* Forgets all input: the next frame fed starts a new stream. */
void resampler_reset(resampler_t *r);

int resampler_factor(const resampler_t *r);
void resampler_destroy(resampler_t *r);

#endif
