#ifndef R1_ENGINE_XFADE_H
#define R1_ENGINE_XFADE_H

#include <stdbool.h>
#include <stdint.h>

/* Crossfade, the pure part: when a fade happens, how long it is, and the
 * equal-power mix. No I/O, no threads, no floating point per frame. Samples
 * are interleaved left-justified int32 stereo (pcm.h). */

#define XFADE_MAX_MS 12000
#define XFADE_MIN_MS 500

typedef struct {
	uint32_t setting_ms;            /* CMD_SET_CROSSFADE's */
	uint16_t speed_x100;            /* the outgoing track's */
	bool repeat_one, shuffle;
	const char *out_path, *in_path; /* the album rule: everything before the last '/', then the name's leading number */
	bool out_dsd, in_dsd;
	uint32_t out_rate, in_rate;     /* in_rate 0: the incoming is not open yet */
	int out_channels, in_channels;  /* after the mono upmix both are 2; 0: not open yet */
	uint64_t out_frames, in_frames; /* total_frames; 0 unknown (in_frames 0: no clamp by it) */
} xfade_ask_t;

/* The fade's length in frames at out_rate, or 0 for no fade (spec section 2). With in_rate 0 the rules that need
 * the incoming open (rate, channels, its DSD, its length) are not applied: a first look before opening it. */
uint64_t xfade_frames(const xfade_ask_t *a);

/* Q31 gains for frame k of a fade of n frames: fading cos, incoming sin of (pi/2)*k/n; k >= n gives 0 and
 * INT32_MAX. */
void xfade_gains(uint64_t k, uint64_t n, int32_t *fading_g, int32_t *incoming_g);

/* Mixes n stereo frames in place: dst[i] = sat32(fading[i]*g_f + dst[i]*g_i), the gains of frame k0 + i/2 of
 * total. */
void xfade_mix(int32_t *dst, const int32_t *fading, long n, uint64_t k0, uint64_t total);

#endif
