#ifndef R1_APP_DACPUMP_H
#define R1_APP_DACPUMP_H

#include <stdbool.h>
#include <stdint.h>

#include "src/engine/dsp.h"
#include "src/engine/output.h"

/* The USB DAC pump (spec §4): reads the host's audio from the node and
 * writes it to the DAC's PCM. A step function: each dacpump_step does at
 * most one read and one write of up to 10 ms (rate / 100 frames), and
 * returns how long to wait before the next. No thread and no clock of its
 * own: times are CLOCK_MONOTONIC ms, passed in; the caller (usbdac) runs the
 * steps on its thread.
 *
 * Idle, it reads every DP_IDLE_MS. A read with data starts a stream; that
 * first read is dropped (it can hold the end of the previous stream) and the
 * PCM opens at the source's rate as {rate, 2, 24}. Streaming, an empty read
 * waits DP_GAP_MS and the rate is checked every DP_RATE_CHECK_MS: a new rate
 * closes the PCM and opens it again. After DP_STOP_MS without data (a read
 * of -1, no host, counts as none) the stream has stopped: the PCM is drained
 * (on the R1's DAC, the amp powered down behind silence) and stays open
 * (HELD), closing DP_CLOSE_MS later; a stream in that window at the same
 * rate writes on. An open refused with OUT_EDEVICE (the engine may still hold
 * the card) is retried every DP_OPEN_RETRY_GAP_MS for DP_OPEN_RETRY_MS. A
 * stream that cannot be played (rate 0, OUT_EFORMAT, or OUT_EDEVICE after the
 * retries) is refused: it is still read, so the host does not stall, and
 * nothing is written; a new rate tries the open again.
 *
 * The DSP: what is written runs through the engine's chain (dsp.h) with the settings last given to
 * dacpump_set_dsp (the EQ, the preamp's cut and balance; ReplayGain off and speed 1 whatever they say: a relay has no
 * tags, so no preamp boost), configured
 * at each open and when the settings change (an EQ change crossfades as in local playback), its filters reset at
 * each new stream and after HELD. While the chain is the identity (the EQ off, no cut, balance 0) the samples go through
 * bit-perfect; else they are dithered to the 24-bit container. No memory for the chain: bit-perfect always. */

typedef struct {
	long (*read)(void *ud, int32_t *frames, long max_frames); /* as uacnode_read */
	uint32_t (*rate)(void *ud);                               /* as uacnode_rate */
	void *ud;
} dacpump_src_t;
typedef enum { DP_IDLE, DP_STREAMING, DP_HELD } dacpump_phase_t;  /* HELD: stopped, PCM open in its 30 s */
/* rate: the stream's (STREAMING), the open PCM's (HELD), 0 (IDLE). no_host:
 * the last read returned -1. refused: the stream's rate is 0, or the output
 * refused it (OUT_EFORMAT, or OUT_EDEVICE after the retries). */
typedef struct { dacpump_phase_t phase; uint32_t rate; bool refused, no_host; } dacpump_status_t;
typedef struct dacpump dacpump_t;
#define DP_IDLE_MS 100
#define DP_GAP_MS 5
#define DP_STOP_MS 1500
#define DP_CLOSE_MS 30000
#define DP_RATE_CHECK_MS 100
#define DP_OPEN_RETRY_MS 2000
#define DP_OPEN_RETRY_GAP_MS 50
#define DP_MAX_RATE 384000 /* the node's highest: the read buffer holds 10 ms of it */
dacpump_t *dacpump_create(const dacpump_src_t *src, output_t *out); /* out is not owned; NULL on allocation failure */
uint32_t dacpump_step(dacpump_t *p, uint64_t now_ms);  /* one pass; returns ms to wait before the next */
bool dacpump_changed(dacpump_t *p);                     /* the status changed since the last call */
void dacpump_status(const dacpump_t *p, dacpump_status_t *out);
void dacpump_destroy(dacpump_t *p);                     /* closes the output if open */
/* The calling thread (a mode's pump thread) at DP_NICE, ahead of the UI thread: with the EQ on, the relay takes
 * half the core at 384 kHz (22 % at 192 kHz), and at nice 0 a busy UI thread runs its 80 ms buffer dry. False
 * (logged by the caller) when not permitted. */
#define DP_NICE (-10)
bool dacpump_raise_priority(void);
/* Any thread: the DSP settings every pump runs from its next step (neutral until the first call). */
void dacpump_set_dsp(const dsp_settings_t *s);

#endif
