/* A Bluetooth headset through bluealsa behind output_t (output.h). The
 * workarounds are for this stack (bluealsa 4.1.1 on the R1):
 *   - the PCM is a private plug over "bluealsa:DEV=…,PROFILE=a2dp" at the
 *     rate fixed at connect (output_bt_config), opened with
 *     snd_pcm_open_lconf: bluealsa is never asked to renegotiate;
 *   - a track at another rate is converted here (btsrc), not by the plug,
 *     whose converter is linear interpolation: a dull top and aliases of the
 *     treble (stock's player converts before ALSA too);
 *   - opened non-blocking, retrying what bluealsa gives while the transport
 *     comes up (output_bt_retryable), since the plugin can otherwise block
 *     with no deadline;
 *   - one poll() per wait instead of snd_pcm_wait, whose loop over the
 *     plugin's extra fds spins on the single core;
 *   - no snd_pcm_drop and no prepare mid-stream: a drop releases the
 *     transport and prepare does not get it back. A stream that has ended (a
 *     drain, an underrun) is opened again instead. */

#include <alsa/asoundlib.h>
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "src/engine/btsrc.h"
#include "src/engine/output.h"
#include "src/engine/pcm.h"

#define BUFFER_US 500000u
/* How often the engine is woken to write. R1_BT_PERIOD_MS (10 to 250) asks for another, for an A/B on the
 * R1: 21 to 25 ms would be one or two of the engine's passes a wake instead of four or five, against four
 * times the wakes of the plugin's thread, which hands bluealsa a period at a time. Not measured, so not
 * the default; the buffer stays what it is either way. */
#define PERIOD_US 100000u
#define CHUNK_FRAMES 4096 /* packed per writei batch; matches the engine's chunk */
#define MAX_CHANNELS 2
#define MAX_FDS 8
#define OPEN_RETRY_MS 50
#define OPEN_GIVE_UP_MS 8000
#define WRITE_STALL_MS 2000 /* a write gives up after this long without progress */
#define DRAIN_STALL_MS 200
#define DRAIN_MAX_MS 3000
#define NOT_ROOM_SLEEP_MS 5

typedef struct {
	output_t base;
	pthread_mutex_t mu; /* guards addr, sink_rate and gen */
	char addr[18];      /* "" when cleared */
	uint32_t sink_rate;
	unsigned gen;       /* bumped by every output_bt_set_device */

	/* The engine thread's. */
	snd_pcm_t *pcm;     /* NULL when closed */
	out_format_t fmt;
	uint32_t dev_rate;  /* the PCM's: fmt.rate, or the link's when src converts */
	btsrc_t *src;       /* fmt.rate to dev_rate; NULL when they match */
	uint32_t src_in, src_out; /* the rates src was made for */
	int src_ch;
	long ring_frames;   /* the PCM's buffer, in dev_rate frames */
	bool ended;         /* drained: the next write opens the stream again */
	long failed;        /* a failure after frames were written, for the next write */
	int16_t *scratch;   /* CHUNK_FRAMES of packed samples */
} bt_out_t;

static int64_t now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void sleep_ms(int ms) {
	struct timespec ts = {ms / 1000, (long)(ms % 1000) * 1000000L};
	nanosleep(&ts, NULL);
}

static unsigned device_gen(bt_out_t *b) {
	pthread_mutex_lock(&b->mu);
	unsigned g = b->gen;
	pthread_mutex_unlock(&b->mu);
	return g;
}

static void close_pcm(bt_out_t *b) {
	if (b->pcm) snd_pcm_close(b->pcm);
	b->pcm = NULL;
	b->ended = false;
	b->failed = 0;
}

/* The global config with ours added: the plug's slave is resolved in the
 * config given to snd_pcm_open_lconf, so it needs bluealsa's definition too. */
static int make_config(const char *text, snd_config_t **out) {
	snd_config_t *top = NULL, *conf = NULL;
	int err = snd_config_update_ref(&top);
	if (err < 0) return err;
	err = snd_config_copy(&conf, top);
	snd_config_unref(top);
	if (err < 0) return err;
	snd_input_t *in = NULL;
	err = snd_input_buffer_open(&in, text, (ssize_t)strlen(text));
	if (err >= 0) {
		err = snd_config_load(conf, in);
		snd_input_close(in);
	}
	if (err < 0) {
		snd_config_delete(conf);
		return err;
	}
	*out = conf;
	return 0;
}

static unsigned wanted_period_us(void) {
	const char *env = getenv("R1_BT_PERIOD_MS");
	int ms = env ? atoi(env) : 0;
	return ms >= 10 && ms <= 250 ? (unsigned)ms * 1000u : PERIOD_US;
}

/* One attempt: open the plug non-blocking (and keep it so) and set it up for
 * f. Returns 0, or the error with what failed in *what; *refused when it was
 * the format, channel count or rate, refused with EINVAL. */
static int open_once(bt_out_t *b, snd_config_t *conf, const out_format_t *f, uint32_t rate, const char **what,
					 bool *refused) {
	snd_pcm_t *pcm = NULL;
	snd_pcm_hw_params_t *hw;
	snd_pcm_hw_params_alloca(&hw);
	*what = "open";
	int err = snd_pcm_open_lconf(&pcm, OUTPUT_BT_PCM, SND_PCM_STREAM_PLAYBACK, SND_PCM_NONBLOCK, conf);
	if (err < 0) return err;
	*what = "hw_params_any";
	if ((err = snd_pcm_hw_params_any(pcm, hw)) < 0) goto fail;
	*what = "access";
	if ((err = snd_pcm_hw_params_set_access(pcm, hw, SND_PCM_ACCESS_RW_INTERLEAVED)) < 0) goto fail;
	*what = "format";
	if ((err = snd_pcm_hw_params_set_format(pcm, hw, SND_PCM_FORMAT_S16_LE)) < 0) goto refuse;
	*what = "channels";
	if ((err = snd_pcm_hw_params_set_channels(pcm, hw, f->channels)) < 0) goto refuse;
	*what = "rate";
	if ((err = snd_pcm_hw_params_set_rate(pcm, hw, rate, 0)) < 0) goto refuse;
	unsigned buffer_us = BUFFER_US, period_us = wanted_period_us();
	int dir = 0;
	*what = "period_time";
	if ((err = snd_pcm_hw_params_set_period_time_near(pcm, hw, &period_us, &dir)) < 0) goto fail;
	dir = 0;
	*what = "buffer_time";
	if ((err = snd_pcm_hw_params_set_buffer_time_near(pcm, hw, &buffer_us, &dir)) < 0) goto fail;
	*what = "hw_params";
	if ((err = snd_pcm_hw_params(pcm, hw)) < 0) goto fail;
	snd_pcm_uframes_t buffer_frames = 0, period_frames = 0;
	snd_pcm_hw_params_get_buffer_size(hw, &buffer_frames);
	snd_pcm_hw_params_get_period_size(hw, &period_frames, &dir);
	fprintf(stderr, "bt: %u Hz (from %u Hz) %u ch buffer %lu period %lu\n", (unsigned)rate, (unsigned)f->rate,
			(unsigned)f->channels, (unsigned long)buffer_frames, (unsigned long)period_frames);
	b->pcm = pcm;
	b->ring_frames = (long)buffer_frames;
	return 0;
refuse:
	*refused = err == -EINVAL;
fail:
	snd_pcm_close(pcm);
	return err;
}

/* The converter for b->fmt to rate (none when they match), made again only
 * when the rates change; reset for a new stream (fresh), kept for a reopen
 * of the same one (after an underrun or a drain): what it holds was reported
 * written. False when it cannot be made (the ratio, or no memory). */
static bool sync_src(bt_out_t *b, uint32_t rate, bool fresh) {
	const out_format_t *f = &b->fmt;
	b->dev_rate = rate;
	if (rate == f->rate) {
		btsrc_destroy(b->src);
		b->src = NULL;
		return true;
	}
	if (b->src && b->src_in == f->rate && b->src_out == rate && b->src_ch == (int)f->channels) {
		if (fresh) btsrc_reset(b->src);
		return true;
	}
	btsrc_destroy(b->src);
	b->src = btsrc_create((int)f->channels, f->rate, rate);
	b->src_in = f->rate;
	b->src_out = rate;
	b->src_ch = (int)f->channels;
	return b->src != NULL;
}

/* Opens the stream for b->fmt (fresh: a new stream, see sync_src), retrying
 * every OPEN_RETRY_MS for up to OPEN_GIVE_UP_MS while the error is retryable
 * and the device unchanged. OUT_EFORMAT when the plug refused the format
 * (EINVAL); OUT_EGONE when there is no device, it changed meanwhile or the
 * retries ran out; else OUT_EDEVICE. */
static out_open_t open_stream(bt_out_t *b, bool fresh) {
	const out_format_t *f = &b->fmt;
	pthread_mutex_lock(&b->mu);
	char addr[sizeof b->addr];
	memcpy(addr, b->addr, sizeof addr);
	uint32_t sink = b->sink_rate;
	unsigned gen = b->gen;
	pthread_mutex_unlock(&b->mu);
	uint32_t rate = sink ? sink : f->rate; /* the link's: no renegotiation */
	if (!sync_src(b, rate, fresh)) {
		fprintf(stderr, "bt: no converter for %u -> %u Hz: the plug converts\n", (unsigned)f->rate, (unsigned)rate);
		rate = f->rate;
		sync_src(b, rate, fresh);
	}
	char text[160];
	if (output_bt_config(text, sizeof text, addr, sink) < 0) {
		fprintf(stderr, "bt: no device\n");
		return OUT_EGONE; /* cleared: the device went */
	}
	snd_config_t *conf = NULL;
	int err = make_config(text, &conf);
	if (err < 0) {
		fprintf(stderr, "bt: config: %s\n", snd_strerror(err));
		return OUT_EDEVICE;
	}
	int64_t give_up = now_ms() + OPEN_GIVE_UP_MS;
	const char *what = "open";
	int tries = 0;
	bool refused = false;
	for (;;) {
		tries++;
		if ((err = open_once(b, conf, f, rate, &what, &refused)) == 0) break;
		if (!output_bt_retryable(err) || now_ms() >= give_up || device_gen(b) != gen) break;
		sleep_ms(OPEN_RETRY_MS);
	}
	snd_config_delete(conf);
	if (err < 0) {
		fprintf(stderr, "bt: %s (%s, %u Hz, %u ch, %d tries): %s\n", what, addr, (unsigned)f->rate,
				(unsigned)f->channels, tries, snd_strerror(err));
		if (refused) return OUT_EFORMAT;
		/* Changed or cleared meanwhile, or never ready: the device went. */
		return device_gen(b) != gen || output_bt_retryable(err) ? OUT_EGONE : OUT_EDEVICE;
	}
	b->ended = false;
	return OUT_OK;
}

/* S16_LE only, so that the engine retries a 24-bit format as 16-bit; any
 * rate (btsrc converts); never DoP, which a headset cannot decode (the engine
 * plays the DSD as PCM). A failure past the format is the device's,
 * unless the plug refuses the format with EINVAL (open_stream). */
static out_open_t bt_open(output_t *o, const out_format_t *f) {
	bt_out_t *b = (bt_out_t *)o;
	close_pcm(b);
	if (f->dop || f->container_bits != 16 || f->channels < 1 || f->channels > MAX_CHANNELS || f->rate == 0)
		return OUT_EFORMAT;
	b->fmt = *f;
	return open_stream(b, true);
}

/* Waits for room with one poll() on the PCM's fds, until at most `until`.
 * Readiness that is not room (the plugin's other fds) sleeps
 * NOT_ROOM_SLEEP_MS rather than polling again at once. */
static void wait_room(bt_out_t *b, int64_t until) {
	struct pollfd fds[MAX_FDS];
	int n = snd_pcm_poll_descriptors_count(b->pcm);
	if (n <= 0 || n > MAX_FDS || (n = snd_pcm_poll_descriptors(b->pcm, fds, (unsigned)n)) <= 0) {
		sleep_ms(NOT_ROOM_SLEEP_MS);
		return;
	}
	int64_t left = until - now_ms();
	int timeout = left < 1 ? 1 : left > 100 ? 100 : (int)left;
	if (poll(fds, (nfds_t)n, timeout) <= 0) return;
	unsigned short revents = 0;
	if (snd_pcm_poll_descriptors_revents(b->pcm, fds, (unsigned)n, &revents) < 0 ||
		!(revents & (POLLOUT | POLLERR)))
		sleep_ms(NOT_ROOM_SLEEP_MS);
}

/* Closes and opens the stream again (after a drain or an underrun); the
 * converter carries on. */
static bool reopen(bt_out_t *b) {
	close_pcm(b);
	return open_stream(b, false) == OUT_OK;
}

/* Writes every frame of one packed chunk: 0, -1 on a failure, or
 * OUT_WRITE_GONE when the device has gone (no progress for WRITE_STALL_MS,
 * an error of output_bt_gone, or a reopen that failed). An underrun (or
 * suspend) opens the stream again, once per chunk. */
static long write_chunk(bt_out_t *b, const int16_t *p, long frames, long *written) {
	int64_t stall = now_ms() + WRITE_STALL_MS;
	bool reopened = false;
	while (frames > 0) {
		snd_pcm_sframes_t w = snd_pcm_writei(b->pcm, p, (snd_pcm_uframes_t)frames);
		if (w > 0) {
			p += (size_t)w * b->fmt.channels;
			frames -= w;
			*written += w;
			stall = now_ms() + WRITE_STALL_MS;
			continue;
		}
		if (w == 0 || w == -EAGAIN) {
			if (now_ms() >= stall) {
				fprintf(stderr, "bt: writei: no progress for %d ms\n", WRITE_STALL_MS);
				return OUT_WRITE_GONE;
			}
			wait_room(b, stall);
			continue;
		}
		if (w == -EINTR) continue;
		if (output_bt_gone((int)w)) {
			fprintf(stderr, "bt: writei: %s: the device has gone\n", snd_strerror((int)w));
			return OUT_WRITE_GONE;
		}
		if (reopened || (w != -EPIPE && w != -ESTRPIPE)) {
			fprintf(stderr, "bt: writei: %s\n", snd_strerror((int)w));
			return -1;
		}
		fprintf(stderr, "bt: writei: %s: opening again\n", snd_strerror((int)w));
		reopened = true;
		if (!reopen(b)) return OUT_WRITE_GONE;
		stall = now_ms() + WRITE_STALL_MS;
	}
	return 0;
}

static long bt_write(output_t *o, const int32_t *frames, long n) {
	bt_out_t *b = (bt_out_t *)o;
	if (b->failed) return b->failed;
	if (!b->pcm || n < 0) return -1;
	if (b->ended && !reopen(b)) return OUT_WRITE_GONE;
	int ch = b->fmt.channels;
	long done = 0;
	while (done < n) {
		long k = n - done < CHUNK_FRAMES ? n - done : CHUNK_FRAMES;
		long r;
		if (b->src) {
			/* Input frames are reported in proportion to what was written. */
			long used = 0, w = 0;
			long m = btsrc_process(b->src, frames + done * ch, k, &used, b->scratch, CHUNK_FRAMES);
			r = write_chunk(b, b->scratch, m, &w);
			done += r < 0 && m > 0 ? used * w / m : used;
		} else {
			pcm_pack(frames + done * ch, b->scratch, k * ch, 16);
			r = write_chunk(b, b->scratch, k, &done);
		}
		if (r < 0) {
			/* What was written is reported, so the point heard stays
			 * right; the failure is the next write's. */
			if (done == 0) return r;
			b->failed = r;
			return done;
		}
	}
	return done;
}

/* Includes the A2DP latency bluealsa reports, so the point heard is; in
 * the track's frames, with what the converter holds. */
static long bt_delay(output_t *o) {
	bt_out_t *b = (bt_out_t *)o;
	if (!b->pcm || b->ended) return 0;
	snd_pcm_sframes_t d = 0;
	if (snd_pcm_delay(b->pcm, &d) < 0 || d < 0) return 0;
	if (!b->src) return (long)d;
	return (long)((int64_t)d * b->fmt.rate / b->dev_rate) + btsrc_latency(b->src);
}

/* What the ring and the converter hold, without the A2DP latency delay has (engine_pace: the latency
 * alone, 150 ms on AirPods, sits at its floor). snd_pcm_avail asks the plugin where its thread is. */
static long bt_queued(output_t *o) {
	bt_out_t *b = (bt_out_t *)o;
	if (!b->pcm || b->ended) return 0;
	snd_pcm_sframes_t room = snd_pcm_avail(b->pcm);
	if (room < 0) return 0;
	return output_bt_queued_frames(b->ring_frames - (long)room, b->fmt.rate, b->dev_rate,
	                               b->src ? btsrc_latency(b->src) : 0);
}

/* Nothing: what is queued plays out (see the top); the converter's held
 * frames are forgotten. */
static void bt_drop(output_t *o) {
	bt_out_t *b = (bt_out_t *)o;
	if (b->src) btsrc_reset(b->src);
}

/* Writes the converter's tail (a chunk at a time: 8 -> 48 kHz holds more
 * than one), then waits for what is queued to be heard, giving up after
 * DRAIN_STALL_MS without progress or DRAIN_MAX_MS in all; then the stream is
 * ended (the next write opens it again). */
static void bt_drain(output_t *o) {
	bt_out_t *b = (bt_out_t *)o;
	if (!b->pcm || b->ended) return;
	for (long m; b->src && !b->failed && (m = btsrc_flush(b->src, b->scratch, CHUNK_FRAMES)) > 0;) {
		long w = 0;
		if (write_chunk(b, b->scratch, m, &w) < 0) {
			fprintf(stderr, "bt: drain: the converter's tail was lost\n");
			btsrc_reset(b->src);
			break;
		}
	}
	if (!b->pcm) return; /* a reopen in the tail's write failed */
	int64_t start = now_ms(), progress = start;
	snd_pcm_sframes_t last = -1;
	while (snd_pcm_state(b->pcm) == SND_PCM_STATE_RUNNING) {
		snd_pcm_sframes_t d = 0;
		if (snd_pcm_delay(b->pcm, &d) < 0 || d <= 0) break;
		int64_t t = now_ms();
		if (last < 0 || d < last) {
			last = d;
			progress = t;
		} else if (t - progress >= DRAIN_STALL_MS) {
			fprintf(stderr, "bt: drain: no progress for %d ms, %ld frames left\n", DRAIN_STALL_MS, (long)d);
			break;
		}
		if (t - start >= DRAIN_MAX_MS) {
			fprintf(stderr, "bt: drain: gave up after %d ms, %ld frames left\n", DRAIN_MAX_MS, (long)d);
			break;
		}
		sleep_ms(NOT_ROOM_SLEEP_MS);
	}
	snd_pcm_drop(b->pcm);
	b->ended = true;
}

static void bt_close(output_t *o) {
	close_pcm((bt_out_t *)o);
}

static void bt_destroy(output_t *o) {
	bt_out_t *b = (bt_out_t *)o;
	if (!b) return;
	close_pcm(b);
	btsrc_destroy(b->src);
	pthread_mutex_destroy(&b->mu);
	free(b->scratch);
	free(b);
}

/* No DAC pop to avoid: closed as soon as it is idle. */
static uint32_t bt_pause_close_ms(output_t *o) {
	(void)o;
	return 0;
}

static const struct output_ops bt_ops = {
	.open = bt_open,
	.write = bt_write,
	.delay = bt_delay,
	.queued = bt_queued,
	.drop = bt_drop,
	.drain = bt_drain,
	.close = bt_close,
	.destroy = bt_destroy,
	.pause_close_ms = bt_pause_close_ms,
};

output_t *output_bt_create(void) {
	bt_out_t *b = calloc(1, sizeof *b);
	if (!b) return NULL;
	b->scratch = malloc((size_t)CHUNK_FRAMES * MAX_CHANNELS * sizeof *b->scratch);
	if (!b->scratch) {
		free(b);
		return NULL;
	}
	pthread_mutex_init(&b->mu, NULL);
	b->base.ops = &bt_ops;
	return &b->base;
}

void output_bt_set_device(output_t *o, const char *addr, uint32_t sink_rate) {
	bt_out_t *b = (bt_out_t *)o;
	pthread_mutex_lock(&b->mu);
	/* Too long to be an address: kept as none, which output_bt_config refuses. */
	if (addr && strlen(addr) < sizeof b->addr)
		memcpy(b->addr, addr, strlen(addr) + 1);
	else
		b->addr[0] = '\0';
	b->sink_rate = sink_rate;
	b->gen++;
	pthread_mutex_unlock(&b->mu);
}
