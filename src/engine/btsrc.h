#ifndef R1_ENGINE_BTSRC_H
#define R1_ENGINE_BTSRC_H

#include <stdint.h>

/* The Bluetooth output's rate converter: a track's rate to the rate the
 * headset's link was fixed at (44100 -> 48000 and the like), so that the
 * plug in front of bluealsa converts nothing (its own converter is linear
 * interpolation: a dull top and aliases of the treble). A polyphase FIR in
 * integer arithmetic (btsrc.c): flat to 20 kHz of 44.1 (scaled to the lower
 * rate), about 90 dB down past it; 4.8 % of the R1's CPU at 44.1 -> 48 kHz
 * stereo (speexdsp's resampler, at the same quality, took 41 %).
 *
 * Samples in are interleaved, left-justified int32 (see pcm.h), taken as
 * their top 16 bits; out, S16 rounded and saturated. The output starts at the
 * first input frame (no leading zeros); the filter holds about btsrc_latency
 * input frames back until more input comes or btsrc_flush. */

typedef struct btsrc btsrc_t;

/* channels 1 or 2; rates above 0. NULL on a bad argument, rates whose ratio
 * needs more than 1280 phases or 768 taps (every rate of 8 to 192 kHz to a
 * link of 16 to 48 kHz fits), or no memory. */
btsrc_t *btsrc_create(int channels, uint32_t in_rate, uint32_t out_rate);
void btsrc_destroy(btsrc_t *s);

/* Converts all in_frames, writing at most out_cap frames. Returns the frames
 * written; *used is the input frames taken (fewer than in_frames only when
 * out_cap was short). */
long btsrc_process(btsrc_t *s, const int32_t *in, long in_frames, long *used, int16_t *out, long out_cap);

/* The output of the input still held, as if silence followed (the end of a
 * stream). Returns the frames written; call again until it returns 0 (a
 * short out_cap leaves the rest held). Forgets what was fed once all of it
 * is out. */
long btsrc_flush(btsrc_t *s, int16_t *out, long out_cap);

/* Input frames fed whose output is held back: the delay the filter adds. */
long btsrc_latency(const btsrc_t *s);

/* Forgets what was fed (a seek, a new stream). */
void btsrc_reset(btsrc_t *s);

/* Output frames for in_frames input frames, rounded up: room to ask for. */
long btsrc_out_frames(const btsrc_t *s, long in_frames);

#endif
