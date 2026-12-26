/* The R1's sound card behind output_t. Constraints (see the plan): S16_LE or
 * S24_LE only, snd_pcm_writei on RW_INTERLEAVED access, hw device with no plug
 * layer. Never S32, never mmap. DoP is S24_LE too: the CS43131's driver does
 * not detect it, so every open sets its DOP_EN control first (dop_en).
 *
 * The pop. The stock codec driver's close cuts the DAC's power pin and then
 * reset with the headphone amp on and unmuted, and its mute controls are empty
 * functions. So the amp is powered down here through the driver's register
 * file, while the stream runs (with the I2S clocks stopped the same writes
 * still pop), before anything stops the stream: amp_down. The file also
 * rewrites the table the driver loads at every prepare, so a prepare or an open
 * after amp_down leaves the amp off and muted, and the first write brings it up
 * behind silence: amp_up. The amp is never on with the clocks stopped, except
 * after an underrun. See docs/device-notes.md, "The close pop".
 *
 * The splice. A seek or a skip that stays at one format need not stop the
 * stream, which costs the amp's way down and up again (about 250 ms). What is
 * queued past the next keep_frames is pulled back, its first FADE_OUT_MS
 * written again fading to silence, and the buffer filled with silence behind
 * it (alsa_splice). The next write, once the engine has the new place decoded,
 * pulls that silence back the same way and fades in (gap_end). Between the two
 * (the gap) a thread keeps the silence topped up, so that however long a file
 * takes to open the clocks never stop under the live amp. What is to be faded
 * is read from our own copy of the buffer (ring): the card's cannot be read
 * back.
 * Where less than the fade is left past the keep (a seek just after another,
 * a pass or two written), what there is runs on mirrored: level, and fading.
 * Anything not as it should be (the amp off, no stream running, a rewind that
 * took back another amount) leaves it to a drop. DoP is never spliced: scaled,
 * its words are noise at full scale. */

#include <alsa/asoundlib.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "src/engine/output.h"
#include "src/engine/pcm.h"

#define DEFAULT_BUFFER_US 500000u
/* The period: how often the engine wakes to write. 20 ms rather than 100 so each wake decodes a
 * small pass (engine_config_t pass_frames) instead of a burst that takes a UI frame; the buffer stays 500 ms. */
#define DEFAULT_PERIOD_US 20000u
/* The R1's DMA takes only so many periods in a buffer, and says nothing when asked for more: hw_params
 * succeeds, then the DMA stops and writei fails with EIO 10 s on. 24-bit stereo plays with 16 and fails
 * with 17 (16-bit: plays with 25, fails with 33). 12 leaves room for the rounding each rate's sizes get. */
#define MAX_PERIODS_24BIT 12u
#define CHUNK_FRAMES 4096 /* packed per writei batch; matches the engine's chunk */
#define MAX_CHANNELS 8
#define DOP_EN "DOP_EN" /* the CS43131's mixer control */

#define CODEC_DEVICE "hw:0,0" /* the only PCM behind the register file */
#define CODEC_REGS "/sys/bus/i2c/devices/3-0030/write_reg_val"
#define AMP_MUTE_MS 20 /* from the mute to the amp's power-down */
#define AMP_OFF_MS 50 /* the power-down's own time, clocks running */
#define AMP_CLOCKS_MS 50 /* from the first write to clocks the amp can wake on */
#define AMP_LEAD_MS 120 /* silence ahead of the music: the clocks' wait, the wake, a margin */
#define AMP_TAIL_MS 200 /* silence after a drained tail, for the power-down */
#define AMP_STEP_MS 10

/* What a splice leaves queued ahead of what it writes. The position moves once a period, so the DMA can be a
 * period past what ALSA says: that, and KEEP_SPARE_MS to pull back and write in; never under KEEP_MS, what
 * ambient's cuts keep (engine_ambient.c), heard clean on the R1. */
#define KEEP_MS 50
#define KEEP_SPARE_MS 12
#define FADE_OUT_MS 12
#define FADE_IN_MS 6

typedef struct {
	output_t base;
	char *device;
	uint32_t buffer_us, period_us; /* the ALSA buffer and period asked for */
	snd_pcm_t *pcm;        /* NULL when closed */
	out_format_t fmt;
	bool needs_prepare;    /* after drop/drain the PCM is in SETUP */
	bool dop_seen;         /* an open found DOP_EN on this device's card */
	/* The packed samples written last, a frame of the card's buffer at its place in ours: each write
	 * packs into it and writes from it. Whole (can_splice): it holds all that can be queued. */
	uint8_t *ring;
	long ring_frames, ring_at; /* its size, and where the next frame goes */
	uint8_t *tail; /* FADE_OUT_MS of frames, where a fade out is made */
	bool can_splice;
	int codec_fd;          /* the register file; -1: not this device, or no such file */
	bool amp_off;          /* muted and powered down: the next write wakes it */
	uint64_t music_queued; /* frames written since the wake: delay excludes the silence before them */
	uint64_t idle_frames;  /* of silence this stream: with music_queued, DoP's next marker */
	snd_pcm_uframes_t buffer_frames, period_frames;

	bool no_splice;            /* R1_NO_SPLICE=1 */
	long fade_at, fade_frames; /* the fade in of the writes after a gap: frames done, and its length */
	/* The gap. mu guards gap, and while it is on, the PCM, the ring and gap_idle: the keeper writes
	 * then too. Only the engine's thread turns it on or off. */
	pthread_mutex_t mu;
	pthread_cond_t cv; /* gap or quit has changed */
	bool gap, quit;
	long gap_idle;     /* the silence at the queue's end, after the fade: a write may take its place */
	pthread_t keeper;
	bool keeper_up;
} alsa_out_t;

static const char *default_device(void) {
	const char *env = getenv("R1_PCM");
	if (env && *env) return env;
#if defined(R1_TARGET)
	return "hw:0,0";
#else
	return "default";
#endif
}

static snd_pcm_format_t format_for(int container_bits) {
	return container_bits == 24 ? SND_PCM_FORMAT_S24_LE : SND_PCM_FORMAT_S16_LE;
}

static void nap_ms(unsigned ms) {
	struct timespec t = {.tv_sec = ms / 1000, .tv_nsec = (long)(ms % 1000) * 1000000};
	nanosleep(&t, NULL);
}

/* One write of the register file: to the chip while the PCM is open, and always
 * to the table the driver loads at a prepare. It reports success either way. */
static void codec_write(alsa_out_t *a, unsigned reg, unsigned val) {
	char line[32];
	int n = snprintf(line, sizeof line, "%x %x", reg, val);
	if (pwrite(a->codec_fd, line, (size_t)n, 0) < 0) fprintf(stderr, "alsa: codec %s: %s\n", line, strerror(errno));
}

static void codec_mute(alsa_out_t *a, bool on) {
	codec_write(a, 0x090003, on ? 0x93 : 0x90); /* the PCM path */
	codec_write(a, 0x070002, on ? 0xa3 : 0xa0); /* the DSD path */
}

static size_t frame_bytes(const alsa_out_t *a) {
	return (size_t)a->fmt.channels * (a->fmt.container_bits == 24 ? 4 : 2);
}

/* Where the next *k frames are to be packed, *k cut to what is free in one
 * piece; ring_wrote once they are in the card's buffer. */
static void *ring_room(const alsa_out_t *a, long *k) {
	if (*k > CHUNK_FRAMES) *k = CHUNK_FRAMES;
	if (*k > a->ring_frames - a->ring_at) *k = a->ring_frames - a->ring_at;
	return a->ring + (size_t)a->ring_at * frame_bytes(a);
}

static void ring_wrote(alsa_out_t *a, long n) {
	a->ring_at = (a->ring_at + n) % a->ring_frames;
}

/* The last n frames written were pulled back. */
static void ring_back(alsa_out_t *a, long n) {
	a->ring_at = (a->ring_at + a->ring_frames - n % a->ring_frames) % a->ring_frames;
}

/* Up to frames of silence, as far as the buffer takes them without blocking.
 * DoP's stays DoP: its idle pattern, with the markers alternating on from the
 * music's (which may end on an odd frame). */
static void write_idle(alsa_out_t *a, long frames) {
	snd_pcm_sframes_t room = snd_pcm_state(a->pcm) == SND_PCM_STATE_RUNNING ? snd_pcm_avail_update(a->pcm)
																			 : (snd_pcm_sframes_t)a->buffer_frames;
	if (room < 0) return;
	if (frames > room) frames = (long)room;
	while (frames > 0) {
		long k = frames;
		void *p = ring_room(a, &k);
		if (a->fmt.dop) {
			int32_t *w = p;
			for (long i = 0; i < k; i++) {
				int32_t m = (a->idle_frames + a->music_queued + (uint64_t)i) & 1 ? 0xFA : 0x05;
				for (int c = 0; c < a->fmt.channels; c++) *w++ = (m << 16) | 0x6969;
			}
		} else {
			memset(p, 0, (size_t)k * frame_bytes(a));
		}
		snd_pcm_sframes_t w = snd_pcm_writei(a->pcm, p, (snd_pcm_uframes_t)k);
		if (w <= 0) return; /* the sequence goes on: it is timed, and an error stops nothing it does */
		ring_wrote(a, (long)w);
		a->idle_frames += (uint64_t)w;
		frames -= w;
	}
}

static long ms_frames(const alsa_out_t *a, unsigned ms) {
	return (long)((uint64_t)a->fmt.rate * ms / 1000);
}

/* Keeps the clocks running for ms more: the position moves only once a period,
 * so what it says is queued may have played by up to a period. */
static void hold_clocks(alsa_out_t *a, unsigned ms) {
	long want = ms_frames(a, ms) + (long)a->period_frames;
	snd_pcm_sframes_t queued = 0;
	if (snd_pcm_delay(a->pcm, &queued) < 0 || queued < 0) queued = 0;
	if (queued < want) write_idle(a, want - (long)queued);
}

/* Mutes and powers the amp down, the stream running. The mute is at once, so a
 * pause sounds immediate; what is queued plays on behind it and keeps the
 * clocks going. After an underrun they have stopped: they are started on
 * silence first. Nothing here waits for the buffer. */
static void amp_down(alsa_out_t *a) {
	if (a->codec_fd < 0 || a->amp_off) return;
	a->amp_off = true;
	if (snd_pcm_state(a->pcm) != SND_PCM_STATE_RUNNING) {
		if (snd_pcm_prepare(a->pcm) < 0) return;
		write_idle(a, ms_frames(a, AMP_CLOCKS_MS + AMP_MUTE_MS + AMP_OFF_MS) + (long)a->period_frames);
		nap_ms(AMP_CLOCKS_MS);
	}
	codec_mute(a, true);
	hold_clocks(a, AMP_MUTE_MS + AMP_OFF_MS);
	nap_ms(AMP_MUTE_MS);
	codec_write(a, 0x020000, 0xbe); /* PDN_HP: the amp off, its outputs clamped */
	hold_clocks(a, AMP_OFF_MS);
	nap_ms(AMP_OFF_MS);
}

/* The amp's way back, as mainline's cs43130 driver brings up the CS43131 (the
 * pop-free setting held around the power-up), behind silence once the clocks
 * run; then the mute goes. The music written next follows the silence. */
static void amp_up(alsa_out_t *a) {
	a->amp_off = false;
	a->music_queued = 0;
	a->idle_frames = 0;
	long lead = ms_frames(a, AMP_LEAD_MS);
	if (a->fmt.dop) lead &= ~1L; /* the engine's markers start at 0x05 */
	write_idle(a, lead);
	nap_ms(AMP_CLOCKS_MS);
	write_idle(a, lead - (long)a->idle_frames); /* a short buffer took only part */
	codec_write(a, 0x010010, 0x99);
	codec_write(a, 0x080032, 0x20);
	codec_write(a, 0x010010, 0x00);
	codec_write(a, 0x020000, 0xae);
	nap_ms(10);
	codec_write(a, 0x010010, 0x99);
	nap_ms(12);
	codec_write(a, 0x080032, 0x00);
	codec_write(a, 0x010010, 0x00);
	write_idle(a, lead - (long)a->idle_frames);
	codec_mute(a, false);
}

/* --- the splice ------------------------------------------------------------ */

static long keep_frames(const alsa_out_t *a) {
	long least = ms_frames(a, KEEP_MS), period = (long)a->period_frames + ms_frames(a, KEEP_SPARE_MS);
	return period > least ? period : least;
}

/* k packed frames at p, frames [at, at + k) of a fade of len, up or down: a
 * smooth S (no corner at either end), never over 1. */
static void fade(const alsa_out_t *a, void *p, long k, long at, long len, bool up) {
	int ch = a->fmt.channels;
	for (long i = 0; i < k; i++) {
		uint32_t x = (uint32_t)(((uint64_t)(2 * (at + i) + 1) << 14) / (uint64_t)len); /* Q15 */
		if (!up) x = 32768u - x;
		int32_t g = (int32_t)((x * x >> 15) * (3u * 32768u - 2u * x) >> 15);
		if (a->fmt.container_bits == 24) {
			int32_t *q = (int32_t *)p + i * ch;
			for (int c = 0; c < ch; c++) q[c] = (int32_t)(((int64_t)q[c] * g + (1 << 14)) >> 15);
		} else {
			int16_t *q = (int16_t *)p + i * ch;
			for (int c = 0; c < ch; c++) q[c] = (int16_t)((q[c] * g + (1 << 14)) >> 15);
		}
	}
}

/* Pulls back all but keep of the queue, but no more than most (-1: no limit).
 * The frames pulled back, 0 when there are none to, or -1 when the stream does
 * not run or did something else. */
static long pull_back(alsa_out_t *a, long keep, long most) {
	if (snd_pcm_state(a->pcm) != SND_PCM_STATE_RUNNING) return -1;
	snd_pcm_sframes_t can = snd_pcm_rewindable(a->pcm), d = 0;
	if (can < 0 || snd_pcm_delay(a->pcm, &d) < 0) return -1;
	if (can > d) can = d;
	if (can > a->ring_frames) can = a->ring_frames;
	can -= keep;
	if (most >= 0 && can > most) can = most;
	if (can <= 0) return 0;
	if (snd_pcm_rewind(a->pcm, (snd_pcm_uframes_t)can) != can) return -1;
	ring_back(a, (long)can);
	return (long)can;
}

/* mu held, the gap on: the buffer filled up with silence. */
static void fill_gap(alsa_out_t *a) {
	uint64_t before = a->idle_frames;
	write_idle(a, (long)a->buffer_frames);
	a->gap_idle += (long)(a->idle_frames - before);
}

/* Asleep but for a gap that lasts: then it tops the silence up every quarter of the buffer. A stream that has
 * stopped all the same is left for the next write to find. */
static void *keeper_main(void *arg) {
	alsa_out_t *a = arg;
	pthread_mutex_lock(&a->mu);
	while (!a->quit) {
		if (!a->gap) {
			pthread_cond_wait(&a->cv, &a->mu);
			continue;
		}
		struct timespec t;
		clock_gettime(CLOCK_MONOTONIC, &t);
		uint64_t ns = (uint64_t)t.tv_nsec + (uint64_t)a->buffer_frames * 250000000ull / a->fmt.rate;
		t.tv_sec += (time_t)(ns / 1000000000ull);
		t.tv_nsec = (long)(ns % 1000000000ull);
		if (pthread_cond_timedwait(&a->cv, &a->mu, &t) != ETIMEDOUT) continue;
		if (a->gap && !a->quit && snd_pcm_state(a->pcm) == SND_PCM_STATE_RUNNING) fill_gap(a);
	}
	pthread_mutex_unlock(&a->mu);
	return NULL;
}

static bool keeper_start(alsa_out_t *a) {
	if (a->keeper_up) return true;
	pthread_attr_t attr;
	pthread_attr_init(&attr);
	pthread_attr_setstacksize(&attr, 128 * 1024);
	int err = pthread_create(&a->keeper, &attr, keeper_main, a);
	pthread_attr_destroy(&attr);
	if (err) fprintf(stderr, "alsa: no thread for a splice: %s\n", strerror(err));
	a->keeper_up = err == 0;
	return a->keeper_up;
}

/* The gap is over, if one was on: from here the PCM is the caller's alone. */
static bool gap_off(alsa_out_t *a) {
	pthread_mutex_lock(&a->mu);
	bool was = a->gap;
	a->gap = false;
	pthread_mutex_unlock(&a->mu);
	return was;
}

/* The music follows the gap: the silence past keep_frames goes, and the writes
 * from here fade in. False when the stream has stopped or the silence could not
 * be taken back (the music would wait behind it): the caller drops. */
static bool gap_end(alsa_out_t *a) {
	gap_off(a);
	if (pull_back(a, keep_frames(a), a->gap_idle) < 0) return false;
	a->fade_at = 0;
	a->fade_frames = ms_frames(a, FADE_IN_MS);
	return true;
}

static bool alsa_splice(output_t *o) {
	alsa_out_t *a = (alsa_out_t *)o;
	if (a->gap) return true; /* already silent, and nothing written since */
	if (!a->pcm || !a->can_splice || a->no_splice || a->needs_prepare || a->codec_fd < 0 || a->amp_off || a->fmt.dop ||
		!keeper_start(a))
		return false;
	long n = pull_back(a, keep_frames(a), -1), out = ms_frames(a, FADE_OUT_MS);
	if (n < 0) return false;
	const size_t fb = frame_bytes(a);
	for (long i = 0; i < out; i++) {
		long from = a->ring_at + (i < n ? i : 2 * n - 1 - i); /* past the last frame, back from it */
		from = (from + a->ring_frames) % a->ring_frames;	  /* out is less than the ring */
		memcpy(a->tail + (size_t)i * fb, a->ring + (size_t)from * fb, fb);
	}
	fade(a, a->tail, out, 0, out, false);
	for (long done = 0; done < out;) {
		long k = out - done;
		void *p = ring_room(a, &k);
		memcpy(p, a->tail + (size_t)done * fb, (size_t)k * fb);
		/* Less than is free, so it does not block. */
		if (snd_pcm_writei(a->pcm, p, (snd_pcm_uframes_t)k) != k) return false;
		ring_wrote(a, k);
		done += k;
	}
	pthread_mutex_lock(&a->mu);
	a->gap = true;
	a->gap_idle = 0;
	fill_gap(a);
	pthread_cond_signal(&a->cv);
	pthread_mutex_unlock(&a->mu);
	a->music_queued = 0;
	return true;
}

static void release(alsa_out_t *a) {
	gap_off(a);
	if (a->pcm) amp_down(a);
	if (a->pcm) snd_pcm_close(a->pcm);
	a->pcm = NULL;
	free(a->ring);
	free(a->tail);
	a->ring = a->tail = NULL;
	a->can_splice = false;
	a->needs_prepare = false;
}

/* The DOP_EN control on the card of pcm (an open handle; a device with no
 * card behind it, such as the host's "default" through a sound server, has
 * none): looked up and, when set_on is 0 or 1,
 * every value it has set to that, as the type the driver declares (it is
 * never read back: this driver's readback is not to be trusted). Returns 1
 * when it is there (and the write, if any, worked), 0 for a cardless PCM or
 * a confirmed absent control, -1 on lookup or write failure. DOP_EN belongs
 * to the card, so even a fresh output must fail on an uncertain lookup: a
 * different output may have left it in DoP. *seen also makes a control that
 * disappears from this output an error. */
static int dop_en(snd_pcm_t *pcm, int set_on, bool *seen) {
	int none = seen && *seen ? -1 : 0;
	snd_pcm_info_t *pi;
	snd_pcm_info_alloca(&pi);
	if (snd_pcm_info(pcm, pi) < 0) return -1;
	int card = snd_pcm_info_get_card(pi);
	if (card < 0) return none;
	char name[16];
	snprintf(name, sizeof name, "hw:%d", card);
	snd_ctl_t *ctl;
	if (snd_ctl_open(&ctl, name, 0) < 0) return -1;
	snd_ctl_elem_id_t *id;
	snd_ctl_elem_info_t *info;
	snd_ctl_elem_value_t *val;
	snd_ctl_elem_id_alloca(&id);
	snd_ctl_elem_info_alloca(&info);
	snd_ctl_elem_value_alloca(&val);
	snd_ctl_elem_id_set_interface(id, SND_CTL_ELEM_IFACE_MIXER);
	snd_ctl_elem_id_set_name(id, DOP_EN);
	snd_ctl_elem_info_set_id(info, id);
	int err_info = snd_ctl_elem_info(ctl, info);
	int r = err_info == -ENOENT ? none : -1;
	if (err_info >= 0) {
		r = 1;
		if (seen) *seen = true;
		snd_ctl_elem_type_t type = snd_ctl_elem_info_get_type(info);
		unsigned count = snd_ctl_elem_info_get_count(info);
		if (set_on >= 0) {
			int err = -EINVAL;
			snd_ctl_elem_info_get_id(info, id);
			snd_ctl_elem_value_set_id(val, id);
			if (type == SND_CTL_ELEM_TYPE_BOOLEAN || type == SND_CTL_ELEM_TYPE_INTEGER ||
				type == SND_CTL_ELEM_TYPE_ENUMERATED) {
				for (unsigned i = 0; i < count; i++) {
					if (type == SND_CTL_ELEM_TYPE_ENUMERATED)
						snd_ctl_elem_value_set_enumerated(val, i, (unsigned)set_on);
					else
						snd_ctl_elem_value_set_integer(val, i, set_on);
				}
				err = snd_ctl_elem_write(ctl, val);
			}
			if (err < 0) {
				fprintf(stderr, "alsa: write %s %d: %s\n", DOP_EN, set_on, snd_strerror(err));
				r = -1;
			}
		}
	}
	snd_ctl_close(ctl);
	return r;
}

/* OUT_EDEVICE when the card cannot be opened at all (busy, missing), OUT_EFORMAT
 * when it opens but refuses the parameters, or (for DoP) has no DOP_EN that
 * could be set. */
static out_open_t alsa_open(output_t *o, const out_format_t *f) {
	alsa_out_t *a = (alsa_out_t *)o;
	if (a->pcm) release(a);
	if ((f->container_bits != 16 && f->container_bits != 24) || f->channels < 1 ||
		f->channels > MAX_CHANNELS || f->rate == 0)
		return OUT_EFORMAT;

	snd_pcm_hw_params_t *hw;
	snd_pcm_hw_params_alloca(&hw);
	snd_pcm_t *pcm = NULL;
	const char *what = "open";
	out_open_t kind = OUT_EDEVICE;
	/* Non-blocking, so a busy card fails at once instead of waiting; then
	 * back to blocking for the writes. */
	int err = snd_pcm_open(&pcm, a->device, SND_PCM_STREAM_PLAYBACK, SND_PCM_NONBLOCK);
	if (err < 0) goto fail;
	if ((err = snd_pcm_nonblock(pcm, 0)) < 0) {
		what = "nonblock";
		goto fail;
	}

	kind = OUT_EFORMAT; /* from here on the card is there and refuses */
	what = "hw_params_any";
	if ((err = snd_pcm_hw_params_any(pcm, hw)) < 0) goto fail;
	what = "access";
	if ((err = snd_pcm_hw_params_set_access(pcm, hw, SND_PCM_ACCESS_RW_INTERLEAVED)) < 0) goto fail;
	what = "format";
	if ((err = snd_pcm_hw_params_set_format(pcm, hw, format_for(f->container_bits))) < 0) goto fail;
	what = "channels";
	if ((err = snd_pcm_hw_params_set_channels(pcm, hw, f->channels)) < 0) goto fail;
	what = "rate_resample";
	if ((err = snd_pcm_hw_params_set_rate_resample(pcm, hw, 0)) < 0) goto fail;
	what = "rate";
	if ((err = snd_pcm_hw_params_set_rate(pcm, hw, f->rate, 0)) < 0) goto fail; /* exact */

	unsigned buffer_us = a->buffer_us, period_us = a->period_us;
	if (f->container_bits == 24 && period_us < buffer_us / MAX_PERIODS_24BIT) period_us = buffer_us / MAX_PERIODS_24BIT;
	int dir = 0;
	what = "period_time";
	if ((err = snd_pcm_hw_params_set_period_time_near(pcm, hw, &period_us, &dir)) < 0) goto fail;
	what = "buffer_time";
	dir = 0;
	if ((err = snd_pcm_hw_params_set_buffer_time_near(pcm, hw, &buffer_us, &dir)) < 0) goto fail;
	/* Before hw_params, where the driver prepares the stream as DSD or PCM;
	 * on every open, so that PCM never follows DoP with it still on. For DoP,
	 * a card without the control, or one whose write fails, refuses the
	 * format: the engine plays the track as PCM, through an open that writes
	 * 0 itself. For PCM a missing control is ignored (the card plays PCM as
	 * it is), but a write that fails is the device's fault: PCM to a DAC
	 * left in DoP would be full-scale noise. A failed lookup is also an
	 * error, including on a fresh output object. */
	what = DOP_EN;
	int dop = dop_en(pcm, f->dop ? 1 : 0, &a->dop_seen);
	if (dop <= 0 && (f->dop || dop < 0)) {
		err = dop == 0 ? -ENOENT : -EIO;
		if (!f->dop) kind = OUT_EDEVICE;
		goto fail;
	}
	what = "hw_params";
	if ((err = snd_pcm_hw_params(pcm, hw)) < 0) goto fail;

	unsigned got_rate = f->rate;
	snd_pcm_uframes_t buffer_frames = 0, period_frames = 0;
	snd_pcm_hw_params_get_rate(hw, &got_rate, &dir);
	snd_pcm_hw_params_get_buffer_size(hw, &buffer_frames);
	snd_pcm_hw_params_get_period_size(hw, &period_frames, &dir);
	/* The whole buffer's worth only where a splice can be (500 ms: 88 KB at 44.1 kHz, 16 bits; 768 KB at
	 * 192 kHz, 24): else, or without the memory, enough to pack a batch in. */
	long ring_frames = CHUNK_FRAMES;
	bool whole = a->codec_fd >= 0 && !f->dop && !a->no_splice;
	if (whole && (long)buffer_frames > ring_frames) ring_frames = (long)buffer_frames;
	size_t bytes = (size_t)f->channels * (f->container_bits == 24 ? 4 : 2);
	uint8_t *ring = malloc((size_t)ring_frames * bytes);
	uint8_t *tail = whole ? malloc((size_t)((uint64_t)f->rate * FADE_OUT_MS / 1000 + 1) * bytes) : NULL;
	if (whole && (!ring || !tail)) {
		free(ring);
		free(tail);
		tail = NULL;
		whole = false;
		ring_frames = CHUNK_FRAMES;
		ring = malloc((size_t)ring_frames * bytes);
	}
	if (!ring) {
		snd_pcm_close(pcm);
		return OUT_EDEVICE;
	}
	fprintf(stderr, "alsa: %s %u Hz %d-bit buffer %lu period %lu\n", a->device, got_rate, f->container_bits,
			(unsigned long)buffer_frames, (unsigned long)period_frames);
	if (dop > 0) fprintf(stderr, "alsa: %s %d\n", DOP_EN, f->dop ? 1 : 0);
	else if (dop == 0) fprintf(stderr, "alsa: no %s\n", DOP_EN);
	a->pcm = pcm;
	a->fmt = *f;
	a->ring = ring;
	a->tail = tail;
	a->ring_frames = ring_frames;
	a->ring_at = 0;
	a->can_splice = whole;
	a->fade_at = a->fade_frames = 0;
	a->needs_prepare = false; /* snd_pcm_hw_params leaves the PCM PREPARED */
	a->buffer_frames = buffer_frames;
	a->period_frames = period_frames;
	a->amp_off = a->codec_fd >= 0; /* the table it was prepared from: see output_alsa_create_latency */
	a->music_queued = 0;
	return OUT_OK;

fail:
	fprintf(stderr, "alsa: %s (%s, %u Hz, %u ch, %d bit): %s\n", what, a->device, f->rate,
			f->channels, f->container_bits, snd_strerror(err));
	if (pcm) snd_pcm_close(pcm);
	return kind;
}

/* After a drop or drain the PCM sits in SETUP and must be prepared before it
 * accepts samples again. */
static bool ensure_prepared(alsa_out_t *a) {
	if (!a->needs_prepare) return true;
	int err = snd_pcm_prepare(a->pcm);
	if (err < 0) {
		fprintf(stderr, "alsa: prepare: %s\n", snd_strerror(err));
		return false;
	}
	a->needs_prepare = false;
	return true;
}

/* Writes every frame of one packed chunk. Recovers from an underrun (or a
 * suspend) once per chunk; a second failure is an error. */
static bool write_chunk(alsa_out_t *a, const uint8_t *p, long frames) {
	bool recovered = false;
	while (frames > 0) {
		snd_pcm_sframes_t w = snd_pcm_writei(a->pcm, p, (snd_pcm_uframes_t)frames);
		if (w == -EAGAIN) {
			snd_pcm_wait(a->pcm, -1);
			continue;
		}
		if (w == -EINTR) continue;
		if (w < 0) {
			if (recovered || (w != -EPIPE && w != -ESTRPIPE)) {
				fprintf(stderr, "alsa: writei: %s\n", snd_strerror((int)w));
				return false;
			}
			recovered = true;
			fprintf(stderr, "alsa: %s; recovering\n", w == -EPIPE ? "underrun" : "suspended");
			int err = snd_pcm_recover(a->pcm, (int)w, 1);
			if (err < 0) {
				fprintf(stderr, "alsa: recover: %s\n", snd_strerror(err));
				return false;
			}
			continue;
		}
		p += (size_t)w * frame_bytes(a);
		frames -= w;
	}
	return true;
}

static void alsa_drop(output_t *o);

static long alsa_write(output_t *o, const int32_t *frames, long n) {
	alsa_out_t *a = (alsa_out_t *)o;
	if (!a->pcm || n < 0) return -1;
	if (n == 0) return 0;
	if (a->gap && !gap_end(a)) {
		fprintf(stderr, "alsa: the splice was lost: starting again\n");
		alsa_drop(o);
	}
	if (!ensure_prepared(a)) return -1;
	if (a->amp_off) amp_up(a);
	int ch = a->fmt.channels;
	long done = 0;
	while (done < n) {
		long k = n - done;
		void *p = ring_room(a, &k);
		pcm_pack(frames + done * ch, p, k * ch, a->fmt.container_bits);
		if (a->fade_at < a->fade_frames) {
			long left = a->fade_frames - a->fade_at;
			fade(a, p, k < left ? k : left, a->fade_at, a->fade_frames, true);
			a->fade_at += k < left ? k : left;
		}
		if (!write_chunk(a, p, k)) return -1;
		ring_wrote(a, k);
		done += k;
	}
	a->music_queued += (uint64_t)done;
	return done;
}

static long alsa_delay(output_t *o) {
	alsa_out_t *a = (alsa_out_t *)o;
	if (!a->pcm || a->needs_prepare || a->gap) return 0; /* the gap: a fade of what came before, and silence */
	if (snd_pcm_state(a->pcm) != SND_PCM_STATE_RUNNING) return 0;
	snd_pcm_sframes_t d = 0;
	if (snd_pcm_delay(a->pcm, &d) < 0 || d < 0) return 0;
	/* The silence amp_up queued, or a splice's fade and silence, comes first and is nobody's position. */
	return (uint64_t)d < a->music_queued || a->codec_fd < 0 ? (long)d : (long)a->music_queued;
}

static long alsa_latency(output_t *o) {
	alsa_out_t *a = (alsa_out_t *)o;
	snd_pcm_sframes_t d = 0;
	if (!a->pcm || a->needs_prepare || a->gap || snd_pcm_state(a->pcm) != SND_PCM_STATE_RUNNING ||
		snd_pcm_delay(a->pcm, &d) < 0 || d < 0)
		return 0;
	return (long)d;
}

/* Only while the stream runs with the amp on: a rewind needs a stream to pull
 * back from, and a stopped one is dropped anyway. The silence amp_up queued
 * ahead of the music is never pulled back (music_queued bounds it), so delay
 * and what the engine wrote stay in step. */
static long alsa_rewind(output_t *o, long keep) {
	alsa_out_t *a = (alsa_out_t *)o;
	if (!a->pcm || a->needs_prepare || a->gap || (a->codec_fd >= 0 && a->amp_off) || keep < 0) return 0;
	if (snd_pcm_state(a->pcm) != SND_PCM_STATE_RUNNING) return 0;
	snd_pcm_sframes_t can = snd_pcm_rewindable(a->pcm), d = 0;
	if (can <= 0 || snd_pcm_delay(a->pcm, &d) < 0 || d <= 0) return 0;
	if (can > d) can = d;
	can -= keep;
	if (a->codec_fd >= 0 && (uint64_t)can > a->music_queued) can = (snd_pcm_sframes_t)a->music_queued;
	if (can <= 0) return 0;
	snd_pcm_sframes_t r = snd_pcm_rewind(a->pcm, (snd_pcm_uframes_t)can);
	if (r <= 0) return 0;
	ring_back(a, (long)r);
	a->music_queued = (uint64_t)r < a->music_queued ? a->music_queued - (uint64_t)r : 0;
	return (long)r;
}

static void alsa_drop(output_t *o) {
	alsa_out_t *a = (alsa_out_t *)o;
	if (!a->pcm) return;
	gap_off(a);
	a->fade_at = a->fade_frames = 0;
	amp_down(a);
	snd_pcm_drop(a->pcm);
	a->needs_prepare = true;
	ensure_prepared(a); /* on failure write retries it */
}

static void alsa_drain(output_t *o) {
	alsa_out_t *a = (alsa_out_t *)o;
	if (!a->pcm) return;
	if (a->gap) { /* only silence is left */
		alsa_drop(o);
		return;
	}
	/* Only a running stream has anything to play out. PREPARED/SETUP (just
	 * dropped, or nothing written) would not hang but there is nothing to wait
	 * for; an XRUN has lost its data already. */
	if (a->codec_fd >= 0 && snd_pcm_state(a->pcm) == SND_PCM_STATE_RUNNING) {
		/* Left to end by itself, the stream would stop its clocks under a live
		 * amp: silence follows the tail and the amp goes down in it. */
		long tail = ms_frames(a, AMP_TAIL_MS);
		if (tail > (long)(a->buffer_frames - a->period_frames)) tail = (long)(a->buffer_frames - a->period_frames);
		long pending = tail;
		for (long ms = 0; pending > 0 && ms < 1000; ms += AMP_STEP_MS) {
			uint64_t before = a->idle_frames;
			write_idle(a, pending);
			pending -= (long)(a->idle_frames - before);
			if (pending > 0) nap_ms(AMP_STEP_MS);
		}
		snd_pcm_sframes_t queued = 0;
		/* The buffer's own length, and a second: what is queued cannot take longer. */
		for (uint64_t ms = 0; ms < a->buffer_frames * 1000 / a->fmt.rate + 1000; ms += AMP_STEP_MS) {
			if (snd_pcm_delay(a->pcm, &queued) < 0 || queued <= tail) break;
			nap_ms(AMP_STEP_MS);
		}
		alsa_drop(o);
	} else if (snd_pcm_state(a->pcm) == SND_PCM_STATE_RUNNING) {
		int err = snd_pcm_drain(a->pcm);
		if (err < 0) fprintf(stderr, "alsa: drain: %s\n", snd_strerror(err));
		a->needs_prepare = true;
		ensure_prepared(a);
	} else if (snd_pcm_state(a->pcm) == SND_PCM_STATE_XRUN) {
		alsa_drop(o);
	}
}

static void alsa_close(output_t *o) {
	release((alsa_out_t *)o);
}

static void alsa_destroy(output_t *o) {
	alsa_out_t *a = (alsa_out_t *)o;
	if (!a) return;
	release(a);
	if (a->keeper_up) {
		pthread_mutex_lock(&a->mu);
		a->quit = true;
		pthread_cond_signal(&a->cv);
		pthread_mutex_unlock(&a->mu);
		pthread_join(a->keeper, NULL);
	}
	pthread_cond_destroy(&a->cv);
	pthread_mutex_destroy(&a->mu);
	if (a->codec_fd >= 0) close(a->codec_fd);
	free(a->device);
	free(a);
}

static const struct output_ops alsa_ops = {
	.open = alsa_open,
	.write = alsa_write,
	.delay = alsa_delay,
	.queued = alsa_delay,
	.drop = alsa_drop,
	.drain = alsa_drain,
	.close = alsa_close,
	.destroy = alsa_destroy,
	.rewind = alsa_rewind,
	.splice = alsa_splice,
	.latency = alsa_latency,
};

static output_t *create(const char *device, uint32_t buffer_us, uint32_t period_us, const char *regs) {
	alsa_out_t *a = calloc(1, sizeof *a);
	if (!a) return NULL;
	a->buffer_us = buffer_us;
	a->period_us = period_us;
	a->device = strdup(device ? device : default_device());
	if (!a->device) {
		free(a);
		return NULL;
	}
	a->base.ops = &alsa_ops;
	pthread_mutex_init(&a->mu, NULL);
	pthread_condattr_t attr;
	pthread_condattr_init(&attr);
	pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
	pthread_cond_init(&a->cv, &attr);
	pthread_condattr_destroy(&attr);
	const char *off = getenv("R1_NO_SPLICE");
	a->no_splice = off && strcmp(off, "1") == 0;
	if (!regs && strcmp(a->device, CODEC_DEVICE) == 0) regs = CODEC_REGS;
	a->codec_fd = regs ? open(regs, O_WRONLY | O_CLOEXEC) : -1;
	if (a->codec_fd >= 0) {
		/* While no stream runs only the table changes: every open from here on
		 * finds the amp off and muted. After a clean close it is already so; this is
		 * for the first open and after a crash. koto.sh undoes it for stock. */
		codec_mute(a, true);
		codec_write(a, 0x020000, 0xbe);
	}
	return &a->base;
}

output_t *output_alsa_create_latency(const char *device, uint32_t buffer_us, uint32_t period_us) {
	return create(device, buffer_us, period_us, NULL);
}

output_t *output_alsa_create_regs(const char *device, const char *regs) {
	return create(device, DEFAULT_BUFFER_US, DEFAULT_PERIOD_US, regs);
}

output_t *output_alsa_create(const char *device) {
	return output_alsa_create_latency(device, DEFAULT_BUFFER_US, DEFAULT_PERIOD_US);
}

/* --- describe ------------------------------------------------------------- */

static const unsigned describe_rates[] = {8000, 11025, 12000, 16000, 22050, 24000, 32000, 44100,
	48000, 64000, 88200, 96000, 176400, 192000, 352800, 384000};

static void put(char *buf, size_t n, size_t *len, const char *fmt, ...) __attribute__((format(printf, 4, 5)));
static void put(char *buf, size_t n, size_t *len, const char *fmt, ...) {
	if (*len >= n) return;
	va_list ap;
	va_start(ap, fmt);
	int w = vsnprintf(buf + *len, n - *len, fmt, ap);
	va_end(ap);
	if (w < 0) return;
	*len += (size_t)w;
	if (*len >= n) *len = n - 1;
}

int output_alsa_describe(const char *device, char *buf, size_t n) {
	if (!buf || n == 0) return -1;
	buf[0] = '\0';
	if (!device) device = default_device();
	size_t len = 0;
	snd_pcm_t *pcm;
	int err = snd_pcm_open(&pcm, device, SND_PCM_STREAM_PLAYBACK, SND_PCM_NONBLOCK);
	if (err < 0) {
		put(buf, n, &len, "%s: cannot open: %s\n", device, snd_strerror(err));
		return -1;
	}
	put(buf, n, &len, "device %s\n", device);
	static const struct {
		const char *name;
		snd_pcm_format_t fmt;
	} formats[] = {{"S16_LE", SND_PCM_FORMAT_S16_LE}, {"S24_LE", SND_PCM_FORMAT_S24_LE}};
	snd_pcm_hw_params_t *hw;
	snd_pcm_hw_params_alloca(&hw);
	const size_t nrates = sizeof describe_rates / sizeof describe_rates[0];
	for (size_t i = 0; i < sizeof formats / sizeof formats[0]; i++) {
		char ok[256] = "", no[256] = "";
		size_t okl = 0, nol = 0;
		bool usable = snd_pcm_hw_params_any(pcm, hw) >= 0 &&
			snd_pcm_hw_params_set_access(pcm, hw, SND_PCM_ACCESS_RW_INTERLEAVED) >= 0 &&
			snd_pcm_hw_params_set_format(pcm, hw, formats[i].fmt) >= 0 &&
			snd_pcm_hw_params_set_channels(pcm, hw, 2) >= 0 &&
			snd_pcm_hw_params_set_rate_resample(pcm, hw, 0) >= 0;
		for (size_t r = 0; r < nrates; r++) {
			bool accepted = usable && snd_pcm_hw_params_test_rate(pcm, hw, describe_rates[r], 0) == 0;
			if (accepted) put(ok, sizeof ok, &okl, " %u", describe_rates[r]);
			else put(no, sizeof no, &nol, " %u", describe_rates[r]);
		}
		put(buf, n, &len, "%s accepted:%s\n%s refused:%s\n", formats[i].name, okl ? ok : " none",
			formats[i].name, nol ? no : " none");
	}
	/* channel counts at 44100 S16_LE */
	for (unsigned ch = 1; ch <= 2; ch++) {
		bool accepted = snd_pcm_hw_params_any(pcm, hw) >= 0 &&
			snd_pcm_hw_params_set_access(pcm, hw, SND_PCM_ACCESS_RW_INTERLEAVED) >= 0 &&
			snd_pcm_hw_params_set_format(pcm, hw, SND_PCM_FORMAT_S16_LE) >= 0 &&
			snd_pcm_hw_params_set_channels(pcm, hw, ch) >= 0 &&
			snd_pcm_hw_params_set_rate_resample(pcm, hw, 0) >= 0 &&
			snd_pcm_hw_params_test_rate(pcm, hw, 44100, 0) == 0;
		put(buf, n, &len, "%s%u ch 44100 S16_LE: %s", ch == 1 ? "channels: " : ", ", ch,
			accepted ? "accepted" : "refused");
	}
	put(buf, n, &len, "\n");
	put(buf, n, &len, "%s: %s\n", DOP_EN, dop_en(pcm, -1, NULL) > 0 ? "present" : "missing");
	snd_pcm_close(pcm);
	return (int)len;
}
