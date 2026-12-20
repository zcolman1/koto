#ifndef R1_BTSINK_H
#define R1_BTSINK_H
#include <stddef.h>
#include <stdint.h>

/* A Bluetooth sender's decoded audio, with BlueALSA software volume enabled, read from bluealsa's ALSA plugin. */
typedef struct btsink btsink_t;

/* The sender addr's sink PCM through bluealsa, capture, non-blocking, S16_LE stereo at rate. NULL when it
 * cannot open (the reason printed). R1_BT_SINK=<dir> (host builds): reads "<dir>/<addr>.pcm", a FIFO of
 * S16_LE stereo frames, instead. */
btsink_t *btsink_open(const char *addr, uint32_t rate);
/* Up to max_frames frames as left-justified int32 into frames: how many, 0 for none now, -1 when the PCM has
 * gone (it is not reopened here). An overrun (-EPIPE) is recovered (snd_pcm_prepare) and counts as 0. */
long btsink_read(btsink_t *s, int32_t *frames, long max_frames);
uint32_t btsink_rate(const btsink_t *s);
void btsink_close(btsink_t *s); /* NULL is ignored */
/* samples S16 values to left-justified int32 (in and out may not overlap). */
void btsink_widen(const int16_t *in, int32_t *out, size_t samples);

#endif
