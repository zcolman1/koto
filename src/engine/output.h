#ifndef R1_ENGINE_OUTPUT_H
#define R1_ENGINE_OUTPUT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "src/decoders/decoder.h"

/* What the sound card is opened with. container_bits is 16 (S16_LE) or 24
 * (S24_LE in a 32-bit word). dop: the samples are DoP words (24-bit), which
 * the DAC must be told to decode as DSD; an output that cannot refuses the
 * open with OUT_EFORMAT. */
typedef struct {
	uint32_t rate;
	uint8_t channels;
	uint8_t container_bits;
	bool dop;
} out_format_t;

/* Keeps the rate and dop, picks 16 when bits <= 16 and 24 otherwise, and
 * outputs two channels for a mono source. */
out_format_t output_format_for(const audio_format_t *src);
bool out_format_equal(const out_format_t *a, const out_format_t *b);

/* Why an open failed. OUT_EFORMAT: the device is there but refuses this
 * rate, channel count or sample size. OUT_EDEVICE: it cannot be opened at all
 * (busy, missing, no memory). OUT_EGONE: the device went while the open
 * waited for it (cleared or changed, or never ready): the engine pauses at
 * the point heard, as for OUT_WRITE_GONE. Only output_bt returns it. */
typedef enum { OUT_OK, OUT_EFORMAT, OUT_EDEVICE, OUT_EGONE } out_open_t;

/* What a write returns when the device itself has gone (a headset switched
 * off or out of range), rather than failed: the engine pauses at the point
 * heard instead of stopping. Only output_bt returns it. */
#define OUT_WRITE_GONE (-2L)

/* A PCM sink. Samples are interleaved, left-justified int32 (see pcm.h). */
typedef struct output output_t;
struct output_ops {
	out_open_t (*open)(output_t *, const out_format_t *);
	/* Blocks; returns frames written, -1, or OUT_WRITE_GONE. */
	long (*write)(output_t *, const int32_t *frames, long n);
	long (*delay)(output_t *);                                /* frames queued but not yet heard */
	long (*queued)(output_t *); /* optional: of those, what this end still holds, with no link's latency in it. NULL: not known, so the engine does not pace (engine_pace) */
	void (*drop)(output_t *);                                 /* discard what is queued */
	void (*drain)(output_t *);                                /* play out what is queued */
	void (*close)(output_t *);
	void (*destroy)(output_t *);
	/* Optional (NULL: engine_config_t's pause_close_ms): how long the engine
	 * keeps this output open, idle, after a pause, a stop or the queue's end. */
	uint32_t (*pause_close_ms)(output_t *);
	/* Optional (NULL: it cannot): pulls back all but the first `keep` frames
	 * of what is queued and not yet heard, the stream running on with no
	 * gap, so that the next write follows those. Returns the frames pulled
	 * back, never more than delay reported, and delay counts them out; 0
	 * when it cannot (nothing past keep, or not in a state to). */
	long (*rewind)(output_t *, long keep);
	/* Optional (NULL: it cannot): a drop's place where what follows is another
	 * point of the music at the same format (a seek, a skip). True: what was
	 * queued fades out within about 60 ms, the stream runs on behind it with
	 * silence for as long as the next write takes to come (a file being
	 * opened), and that write fades in as soon as it can be heard; delay
	 * counts only what is written from here on. A drop, a drain or a close
	 * before that write discards what is left, which is silence. Again before
	 * it, nothing more. False: not now, and the caller must drop (the queue
	 * may be part gone). */
	bool (*splice)(output_t *);
	/* Optional (NULL: delay): the frames until the last one written is heard,
	 * with any silence ahead of it that delay leaves out. */
	long (*latency)(output_t *);
};
struct output {
	const struct output_ops *ops;
};

/* Capture sink for tests: records every frame written, across all opens, and
 * never touches a sound card. All functions below may be called from any
 * thread, except that the pointer returned by output_capture_frames is only
 * valid while no write is in progress (call it once the writer has finished or
 * is blocked on the gate). */
output_t *output_capture_create(void);

/* Everything written so far; *channels is that of the most recent open. */
const int32_t *output_capture_frames(output_t *o, size_t *frames, int *channels);
int output_capture_opens(output_t *o);  /* successful opens */
int output_capture_closes(output_t *o); /* closes of an open sink */
int output_capture_drains(output_t *o); /* drains, open or not */
int output_capture_drained_closes(output_t *o); /* closes with nothing written or dropped since a drain */
out_format_t output_capture_format(output_t *o, int open_index);

/* Writes block once max_frames total would be exceeded: a write delivers
 * frames up to the limit, then waits for output_capture_release, or for a
 * later call that raises the limit. */
void output_capture_set_gate(output_t *o, size_t max_frames);
/* Blocks until a writer is parked waiting on the gate, then returns true;
 * returns false after timeout_ms. A write that ends exactly on the limit
 * returns normally and never parks, so this (not the frame count) is how a test
 * knows the writer is stuck. */
bool output_capture_wait_blocked(output_t *o, int timeout_ms);
/* Lets everything through from now on and wakes a blocked writer. */
void output_capture_release(output_t *o);
/* Makes open fail (OUT_EFORMAT) for this container size, like a DAC refusing a format.
 * Calls add up: reject 24 and then 16 to refuse both. */
void output_capture_reject_bits(output_t *o, int container_bits);
/* While on, a DoP open fails (OUT_EFORMAT), like a DAC with no DOP_EN control. */
void output_capture_reject_dop(output_t *o, bool on);
/* Makes open fail for this sample rate, like a DAC refusing it. Calls add up. */
void output_capture_reject_rate(output_t *o, uint32_t rate);
/* While on, open fails with OUT_EDEVICE, like a busy or missing card. */
void output_capture_fail_device(output_t *o, bool on);
/* While on, open fails with OUT_EGONE, like a headset that went while it opened. */
void output_capture_gone_device(output_t *o, bool on);
/* While on, write fails (-1), like a card that goes away mid-stream. A write
 * already in progress (parked on the gate) is not affected. */
void output_capture_fail_writes(output_t *o, bool on);
/* The same, but write returns OUT_WRITE_GONE, like a headset that went away. */
void output_capture_gone_writes(output_t *o, bool on);
/* Simulates a device queue of `frames` (default 0): delay() reports
 * min(frames, written since the last open/drop/drain), drop() removes those
 * frames from the record (they were never heard) and drain() keeps them.
 * rewind(keep) removes all but keep of them from the record, leaves keep
 * queued, and paces on as if the frames removed had never been written. */
void output_capture_set_delay(output_t *o, long frames);
/* While on, rewind pulls nothing back (returns 0), like an output that cannot. */
void output_capture_reject_rewind(output_t *o, bool on);
/* While on, splice works: the queue goes from the record as a drop would take
 * it, with no fades and no silence. Off (the default) it is refused. */
void output_capture_set_splice(output_t *o, bool on);
int output_capture_splices(output_t *o); /* splices made, those with nothing written since the last included */
int output_capture_drops(output_t *o);   /* drops of an open sink */
int output_capture_delay_calls(output_t *o); /* calls of delay() since the sink was made */
int output_capture_rewinds(output_t *o); /* rewinds that pulled frames back */
/* While on, writes take as long as the frames last at the open's rate, as a
 * card: a write returns once the frames written since the last open, drop or
 * drain (or this call), less the delay set, have played since then. */
void output_capture_set_pace(output_t *o, bool on);

/* The sound card (output_alsa.c, links against alsa-lib). device NULL means
 * $R1_PCM, else "hw:0,0" on the target and "default" on the host. The card is
 * opened RW_INTERLEAVED as S16_LE or S24_LE only (never S32, never mmap), at
 * the exact source rate with ALSA's rate resampling disabled. Every open
 * first sets the CS43131's DOP_EN mixer control on the device's own card: 1
 * for a DoP format, 0 for any other (else PCM would be decoded as DSD). A
 * card without the control takes no DoP (OUT_EFORMAT) and plays PCM as it is
 * (the host's card, a USB DAC); a control that cannot be written refuses DoP
 * (OUT_EFORMAT: the engine plays it as PCM) and fails a PCM open
 * (OUT_EDEVICE). Nothing is opened until ops->open. On the R1 the headphone amp
 * is powered down before anything stops the stream and up after the first
 * write, so a stop or a close does not pop: a drop, a drain or a close takes
 * about 70 ms more, silent from its start, and the first write about 120 ms
 * more (silence). rewind (snd_pcm_rewind) works only on a running stream with
 * the amp on, and never pulls back the silence the amp's wake queued. splice
 * works there too, for PCM on the R1's own DAC (R1_NO_SPLICE=1 turns it off:
 * an A/B): the amp and the clocks stay on. NULL on allocation failure. */
output_t *output_alsa_create(const char *device);
/* The same with the ALSA buffer and period asked for (output_alsa_create: 500 ms and 20 ms; 24-bit,
 * about 42 ms, as the DMA takes fewer periods there).
 * A short buffer keeps the delay low for a live source (the USB DAC: 80 ms and 20 ms). */
output_t *output_alsa_create_latency(const char *device, uint32_t buffer_us, uint32_t period_us);
/* The same with the codec's register file at regs (for the tests: on the R1 it is found by itself). */
output_t *output_alsa_create_regs(const char *device, const char *regs);

/* Writes to buf (NUL-terminated, at most n bytes) which of 8000 11025 12000
 * 16000 22050 24000 32000 44100 48000 64000 88200 96000 176400 192000 352800
 * 384000 Hz the device accepts at S16_LE and S24_LE, stereo, and whether its
 * card has a DOP_EN control. Returns the length, or -1 (with the reason in
 * buf) if the device cannot be opened. device as for output_alsa_create. */
int output_alsa_describe(const char *device, char *buf, size_t n);

/* A Bluetooth headset through bluealsa (output_bt.c, links against
 * alsa-lib): "bluealsa:DEV=<addr>,PROFILE=a2dp" behind a private plug that
 * converts to the rate the device fixed at connect, so bluealsa is never
 * asked to renegotiate. S16_LE only (24 bits, or a format, channel count or
 * rate the plug refuses with EINVAL, is OUT_EFORMAT: the engine retries
 * 24 bits as 16 and skips the rest), at any rate; DoP is OUT_EFORMAT (the
 * engine plays the DSD as PCM). Open retries busy or
 * not-yet-ready errors (output_bt_retryable) every 50 ms for up to 8 s, and
 * stops retrying once the device is changed or cleared (the bound is on the
 * retries: a single plugin call can take longer); an open that ends so, or
 * finds no device, is OUT_EGONE. Writes and drains are
 * bounded (2 s without progress; a drain 200 ms without progress or 3 s in
 * all). A write returns OUT_WRITE_GONE when the device has gone: no progress
 * for 2 s, an error of output_bt_gone, or a reopen (after an underrun) that
 * failed. drop is a no-op: dropping releases the A2DP transport, and
 * prepare does not get it back, so a seek lets the queue (under 700 ms)
 * play out; nor is there a rewind. pause_close_ms is 0: there is no DAC pop
 * to avoid. NULL on allocation failure. */
output_t *output_bt_create(void);
/* The device the next open uses, from any thread: addr "XX:XX:XX:XX:XX:XX"
 * and the sampling rate its PCM reported: a track at another rate is
 * converted to it (btsrc.h) before bluealsa (0: the plug converts to whatever
 * the PCM accepts). NULL clears it: open then fails with OUT_EGONE. On a
 * switch to the DAC, or when the device disconnects, the app clears it
 * (output_bt_set_device(bt, NULL, 0)) before CMD_REOPEN, so that an open
 * still retrying ends at once. */
void output_bt_set_device(output_t *o, const char *addr, uint32_t sink_rate);

/* The pure parts of output_bt (output_bt_conf.c, no alsa-lib). The private
 * ALSA config, written to buf (NUL-terminated, at most n bytes):
 *   pcm.r1bt { type plug slave { pcm "bluealsa:DEV=<addr>,PROFILE=a2dp" rate <sink_rate> } }
 * with no rate for sink_rate 0. Returns its length, or -1 when addr is not
 * six colon-separated hex pairs or the text does not fit. */
int output_bt_config(char *buf, size_t n, const char *addr, uint32_t sink_rate);
#define OUTPUT_BT_PCM "r1bt" /* the PCM output_bt_config defines */
/* Whether an open that failed with err (an errno, either sign: alsa-lib's
 * are negated) is worth retrying: EBUSY, EAGAIN, ENODEV, EIO, ETIMEDOUT and
 * ECONNREFUSED, which bluealsa gives while the transport comes up. */
bool output_bt_retryable(int err);
/* Whether a write that failed with err (either sign) means the device has
 * gone: ENODEV, ENOTCONN, ECONNRESET, ESHUTDOWN, EIO and EBADFD. */
bool output_bt_gone(int err);
/* What the plug's ring holds (ring frames at the link's dev_rate, from snd_pcm_avail) in the track's
 * frames, with what the converter holds: output_bt's queued, for the engine's pacing. Never the
 * link's latency. 0 with no dev_rate (not open); a negative ring (an error) counts as empty. */
long output_bt_queued_frames(long ring, uint32_t track_rate, uint32_t dev_rate, long src_held);

#endif
