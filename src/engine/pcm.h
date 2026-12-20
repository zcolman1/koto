#ifndef R1_ENGINE_PCM_H
#define R1_ENGINE_PCM_H

#include <stdint.h>

/* Packs left-justified int32 samples for the sound card. container_bits 16
 * writes int16 (x >> 16); 24 writes int32 holding x >> 8 (arithmetic shift),
 * which is S24_LE in a 32-bit word. Both are exact for sources of that depth
 * or less. */
void pcm_pack(const int32_t *in, void *out, long samples, int container_bits);

/* Duplicates each mono sample into a left/right pair. in and out must not
 * overlap. */
void pcm_mono_to_stereo(const int32_t *in, int32_t *out, long frames);

/* Quantizes left-justified int32 samples in place to a container of
 * container_bits (16 or 24), with TPDF dither: the sum of two uniform values
 * in [-0.5, 0.5) LSB of the container, from xorshift32 on *rng (a zero state
 * is replaced). Rounds to the nearest container LSB, saturates, and leaves
 * the low 32 - container_bits bits zero. */
void pcm_quantize(int32_t *s, long samples, int container_bits, uint32_t *rng);

#endif
