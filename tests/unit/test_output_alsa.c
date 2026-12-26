#include "src/device/volume.h"
#include "src/engine/output.h"
#include "tests/unit/test.h"

#include "src/engine/engine.h"

#include <alsa/asoundlib.h>
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* A real null PCM with failed card/control lookups. DOP_EN is hardware state,
 * so a fresh output object cannot assume a lookup failure means PCM is safe. */
static int lookup_failure;
static char fake_control;
static int ctl_opens, ctl_closes;

int __real_snd_pcm_info(snd_pcm_t *, snd_pcm_info_t *);
int __wrap_snd_pcm_info(snd_pcm_t *pcm, snd_pcm_info_t *info) {
	if (lookup_failure == 1) return -EIO;
	return __real_snd_pcm_info(pcm, info);
}

int __real_snd_pcm_info_get_card(const snd_pcm_info_t *);
int __wrap_snd_pcm_info_get_card(const snd_pcm_info_t *info) {
	return lookup_failure >= 2 ? 0 : __real_snd_pcm_info_get_card(info);
}

int __real_snd_ctl_open(snd_ctl_t **, const char *, int);
int __wrap_snd_ctl_open(snd_ctl_t **ctl, const char *name, int mode) {
	if (lookup_failure == 2) return -EMFILE;
	if (lookup_failure >= 3) {
		ctl_opens++;
		*ctl = (snd_ctl_t *)&fake_control;
		return 0;
	}
	return __real_snd_ctl_open(ctl, name, mode);
}

int __real_snd_ctl_close(snd_ctl_t *);
int __wrap_snd_ctl_close(snd_ctl_t *ctl) {
	if (ctl == (snd_ctl_t *)&fake_control) ctl_closes++;
	return ctl == (snd_ctl_t *)&fake_control ? 0 : __real_snd_ctl_close(ctl);
}

int __real_snd_ctl_elem_info(snd_ctl_t *, snd_ctl_elem_info_t *);
int __wrap_snd_ctl_elem_info(snd_ctl_t *ctl, snd_ctl_elem_info_t *info) {
	if (ctl == (snd_ctl_t *)&fake_control && lookup_failure == 5) {
		/* There, an integer with one value: the kernel's struct snd_ctl_elem_info, after its 64-byte id. */
		int *raw = (int *)(void *)((char *)info + 64);
		raw[0] = SND_CTL_ELEM_TYPE_INTEGER;
		raw[2] = 1;
		return 0;
	}
	if (ctl == (snd_ctl_t *)&fake_control) return lookup_failure == 4 ? -ENOENT : -EIO;
	return __real_snd_ctl_elem_info(ctl, info);
}

/* The mixer's writes while ctl_fake (a fake card): the opens and closes, and
 * the name and value of each write; ctl_fail writes fail from here on. */
static bool ctl_fake;
static int ctl_writes, ctl_fail;
static long ctl_left, ctl_right;

int __real_snd_ctl_elem_write(snd_ctl_t *, snd_ctl_elem_value_t *);
int __wrap_snd_ctl_elem_write(snd_ctl_t *ctl, snd_ctl_elem_value_t *v) {
	if (!ctl_fake) return __real_snd_ctl_elem_write(ctl, v);
	ctl_writes++;
	if (ctl_fail > 0) {
		ctl_fail--;
		return -ENODEV;
	}
	const char *name = snd_ctl_elem_value_get_name(v);
	if (strcmp(name, "Left Playback Volume") == 0) ctl_left = snd_ctl_elem_value_get_integer(v, 0);
	if (strcmp(name, "Right Playback Volume") == 0) ctl_right = snd_ctl_elem_value_get_integer(v, 0);
	return 0;
}

/* The mixer is opened once for any number of steps, and again when a write
 * fails on the handle kept; a card that stays away fails the call, and the next
 * one tries again. */
static void test_volume_keeps_the_mixer_open(void) {
	ctl_fake = true;
	lookup_failure = 3; /* snd_ctl_open gives the fake */
	ctl_opens = ctl_closes = ctl_writes = ctl_fail = 0;
	for (int v = 10; v <= 60; v += 10) CHECK(volume_set(v));
	CHECK(ctl_opens == 1 && ctl_writes == 12 && ctl_left == volume_to_raw(60) && ctl_right == ctl_left);
	ctl_fail = 2; /* the handle kept has gone stale */
	CHECK(volume_set(30));
	CHECK(ctl_opens == 2 && ctl_closes == 1 && ctl_left == volume_to_raw(30) && ctl_right == ctl_left);
	ctl_fail = 100; /* no card */
	CHECK(!volume_set(40));
	CHECK(ctl_opens == 3 && ctl_closes == 3);
	CHECK(!volume_set(40));
	CHECK(ctl_opens == 4 && ctl_closes == 4); /* a fresh one is not tried twice */
	ctl_fail = 0;
	CHECK(volume_reapply() && ctl_left == volume_to_raw(40) && ctl_right == ctl_left);
	ctl_fail = 100;
	volume_set(40); /* closed: the fake is not left for another test */
	ctl_fail = 0;
	ctl_fake = false;
	lookup_failure = 0;
}

static void test_alsa_pcm_lookup_failure_refuses_fresh_output(void) {
	for (int stage = 1; stage <= 3; stage++) {
		output_t *o = output_alsa_create("null");
		CHECK(o != NULL);
		if (!o) continue;
		lookup_failure = stage;
		out_format_t f = {.rate = 176400, .channels = 2, .container_bits = 24};
		CHECK(o->ops->open(o, &f) == OUT_EDEVICE);
		f.dop = true;
		CHECK(o->ops->open(o, &f) == OUT_EFORMAT);
		lookup_failure = 4;
		f.dop = false;
		CHECK(o->ops->open(o, &f) == OUT_OK); /* a confirmed absent control */
		o->ops->close(o);
		lookup_failure = 0;
		/* A confirmed cardless sink still accepts PCM and refuses DoP. */
		f.dop = false;
		CHECK(o->ops->open(o, &f) == OUT_OK);
		o->ops->close(o);
		f.dop = true;
		CHECK(o->ops->open(o, &f) == OUT_EFORMAT);
		o->ops->destroy(o);
	}
}

/* A card in memory, while sim.on: a buffer the size the null PCM granted, a DMA that plays it as the test
 * moves its clock (sim_play), and the position it reports, which as on the R1 moves only once a period, so that a
 * rewind can land behind the DMA (late). heard is every frame played, as left-justified int32. */
static struct {
	bool on;
	pthread_mutex_t mu;
	pthread_cond_t cv;
	int bits;
	long buffer, period;
	uint8_t *data;
	uint64_t appl, hw;
	snd_pcm_state_t state;
	int32_t *heard;
	size_t nheard, cap;
	int underruns, late, drops;
	long short_by; /* the next rewind takes back this much less than asked */
} sim = {.mu = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER};

static void sim_start(int bits, long buffer, long period) {
	sim.on = true;
	sim.bits = bits;
	sim.buffer = buffer;
	sim.period = period;
	sim.data = calloc((size_t)buffer * 2, 4);
	sim.appl = sim.hw = 0;
	sim.state = SND_PCM_STATE_PREPARED;
	sim.heard = NULL;
	sim.nheard = sim.cap = 0;
	sim.underruns = sim.late = sim.drops = 0;
	sim.short_by = 0;
}

static void sim_stop(void) {
	sim.on = false;
	free(sim.data);
	free(sim.heard);
}

/* mu held: queued by what the card reports. */
static long sim_queued(void) {
	return (long)(sim.appl - (sim.hw - sim.hw % (uint64_t)sim.period));
}

static void sim_play(long frames) {
	pthread_mutex_lock(&sim.mu);
	while (frames-- > 0 && sim.state == SND_PCM_STATE_RUNNING) {
		if (sim.hw >= sim.appl) {
			sim.underruns++;
			sim.state = SND_PCM_STATE_XRUN;
			break;
		}
		if (sim.nheard == sim.cap) {
			sim.cap = sim.cap ? sim.cap * 2 : 65536;
			sim.heard = realloc(sim.heard, sim.cap * 2 * sizeof *sim.heard);
		}
		size_t at = (size_t)(sim.hw++ % (uint64_t)sim.buffer);
		for (int c = 0; c < 2; c++) {
			sim.heard[2 * sim.nheard + (size_t)c] =
				sim.bits == 24 ? (int32_t)((uint32_t)((int32_t *)(void *)sim.data)[2 * at + (size_t)c] << 8)
							   : (int32_t)((uint32_t)((int16_t *)(void *)sim.data)[2 * at + (size_t)c] << 16);
		}
		sim.nheard++;
	}
	pthread_cond_broadcast(&sim.cv);
	pthread_mutex_unlock(&sim.mu);
}

static snd_pcm_sframes_t sim_write(const void *p, long n) {
	const size_t fb = sim.bits == 24 ? 8 : 4;
	pthread_mutex_lock(&sim.mu);
	for (long done = 0; done < n;) {
		if (sim.state == SND_PCM_STATE_XRUN) {
			pthread_mutex_unlock(&sim.mu);
			return done ? done : -EPIPE;
		}
		if (sim_queued() >= sim.buffer) {
			pthread_cond_wait(&sim.cv, &sim.mu);
			continue;
		}
		memcpy(sim.data + (size_t)(sim.appl % (uint64_t)sim.buffer) * fb, (const uint8_t *)p + (size_t)done * fb, fb);
		sim.appl++;
		done++;
		sim.state = SND_PCM_STATE_RUNNING;
	}
	pthread_mutex_unlock(&sim.mu);
	return n;
}

snd_pcm_sframes_t __real_snd_pcm_avail_update(snd_pcm_t *);
snd_pcm_sframes_t __wrap_snd_pcm_avail_update(snd_pcm_t *pcm) {
	if (!sim.on) return __real_snd_pcm_avail_update(pcm);
	pthread_mutex_lock(&sim.mu);
	long n = sim.buffer - sim_queued();
	pthread_mutex_unlock(&sim.mu);
	return n;
}

int __real_snd_pcm_prepare(snd_pcm_t *);
int __wrap_snd_pcm_prepare(snd_pcm_t *pcm) {
	if (!sim.on) return __real_snd_pcm_prepare(pcm);
	pthread_mutex_lock(&sim.mu);
	sim.appl = sim.hw = 0;
	sim.state = SND_PCM_STATE_PREPARED;
	pthread_mutex_unlock(&sim.mu);
	return 0;
}

static snd_pcm_sframes_t sim_rewind(long n) {
	pthread_mutex_lock(&sim.mu);
	if (n > sim.short_by) n -= sim.short_by;
	sim.short_by = 0;
	sim.appl -= (uint64_t)n;
	if (sim.appl < sim.hw) sim.late++;
	pthread_mutex_unlock(&sim.mu);
	return n;
}

/* What reaches the codec and the PCM, in order, while `logging`. */
#define EVENTS 64
static char events[EVENTS][16];
static int nevents;
static bool logging, amp_only; /* amp_only: not the writes */

static void event(const char *what, size_t n) {
	if (!logging || nevents >= EVENTS) return;
	snprintf(events[nevents++], sizeof events[0], "%.*s", (int)n, what);
}

ssize_t __real_pwrite64(int, const void *, size_t, off_t);
ssize_t __wrap_pwrite64(int fd, const void *p, size_t n, off_t off) {
	event(p, n);
	return __real_pwrite64(fd, p, n, off);
}

snd_pcm_sframes_t __real_snd_pcm_writei(snd_pcm_t *, const void *, snd_pcm_uframes_t);
snd_pcm_sframes_t __wrap_snd_pcm_writei(snd_pcm_t *pcm, const void *p, snd_pcm_uframes_t n) {
	if (!amp_only) event("write", 5);
	if (sim.on) return sim_write(p, (long)n);
	return __real_snd_pcm_writei(pcm, p, n);
}

int __real_snd_pcm_drop(snd_pcm_t *);
int __wrap_snd_pcm_drop(snd_pcm_t *pcm) {
	event("drop", 4);
	if (sim.on) {
		pthread_mutex_lock(&sim.mu);
		sim.state = SND_PCM_STATE_SETUP;
		sim.drops++;
		pthread_mutex_unlock(&sim.mu);
		return 0;
	}
	return __real_snd_pcm_drop(pcm);
}

int __real_snd_pcm_close(snd_pcm_t *);
int __wrap_snd_pcm_close(snd_pcm_t *pcm) {
	event("close", 5);
	return __real_snd_pcm_close(pcm);
}

/* Whether the events since the last call hold these, in this order. */
static bool saw(const char *const *want, int n) {
	int i = 0;
	for (int e = 0; e < nevents && i < n; e++)
		if (strcmp(events[e], want[i]) == 0) i++;
	nevents = 0;
	return i == n;
}
#define SAW(...) saw((const char *const[]){__VA_ARGS__}, (int)(sizeof((const char *const[]){__VA_ARGS__}) / sizeof(char *)))

/* The pop: the amp must be off and muted before anything stops the stream, and
 * wake only behind silence, with the stream started. */
static void test_alsa_amp_order(void) {
	static const int32_t music[8] = {0};
	out_format_t f = {.rate = 44100, .channels = 2, .container_bits = 16};
	nevents = 0;
	logging = true;
	output_t *o = output_alsa_create_regs("null", "/dev/null");
	CHECK(o != NULL);
	if (!o) {
		logging = false;
		return;
	}
	CHECK(SAW("90003 93", "70002 a3", "20000 be")); /* the table, before any open */
	CHECK(o->ops->open(o, &f) == OUT_OK);
	CHECK(o->ops->write(o, music, 4) == 4);
	CHECK(SAW("write", "20000 ae", "90003 90", "70002 a0", "write")); /* the music last */

	CHECK(o->ops->write(o, music, 4) == 4);
	nevents = 0;
	o->ops->drop(o);
	CHECK(SAW("90003 93", "70002 a3", "20000 be", "drop"));
	o->ops->drop(o); /* the amp is off already */
	CHECK(!SAW("90003 93"));

	CHECK(o->ops->write(o, music, 4) == 4); /* a stop wakes again */
	CHECK(SAW("20000 ae", "90003 90"));
	o->ops->drain(o);
	CHECK(SAW("write", "90003 93", "20000 be", "drop")); /* silence after the tail */

	CHECK(o->ops->write(o, music, 4) == 4);
	nevents = 0;
	o->ops->close(o);
	CHECK(SAW("90003 93", "70002 a3", "20000 be", "close"));

	CHECK(o->ops->open(o, &f) == OUT_OK);
	CHECK(o->ops->write(o, music, 4) == 4); /* so does a reopen */
	CHECK(SAW("20000 ae", "90003 90"));
	o->ops->destroy(o);
	CHECK(SAW("90003 93", "20000 be", "close"));
	logging = false;
}

/* The rewind's view of a running stream, while `faking` (the null PCM plays
 * everything at once, so has nothing to rewind): its delay, what it says can
 * be rewound, and what it was asked for. */
static bool faking;
static snd_pcm_state_t fake_state;
static snd_pcm_sframes_t fake_delay, fake_rewindable, fake_asked;

snd_pcm_state_t __real_snd_pcm_state(snd_pcm_t *);
snd_pcm_state_t __wrap_snd_pcm_state(snd_pcm_t *pcm) {
	if (sim.on) {
		pthread_mutex_lock(&sim.mu);
		snd_pcm_state_t st = sim.state;
		pthread_mutex_unlock(&sim.mu);
		return st;
	}
	return faking ? fake_state : __real_snd_pcm_state(pcm);
}

int __real_snd_pcm_delay(snd_pcm_t *, snd_pcm_sframes_t *);
int __wrap_snd_pcm_delay(snd_pcm_t *pcm, snd_pcm_sframes_t *d) {
	if (sim.on) {
		pthread_mutex_lock(&sim.mu);
		*d = sim_queued();
		pthread_mutex_unlock(&sim.mu);
		return 0;
	}
	if (!faking) return __real_snd_pcm_delay(pcm, d);
	*d = fake_delay;
	return 0;
}

snd_pcm_sframes_t __real_snd_pcm_rewindable(snd_pcm_t *);
snd_pcm_sframes_t __wrap_snd_pcm_rewindable(snd_pcm_t *pcm) {
	if (sim.on) {
		snd_pcm_sframes_t d;
		__wrap_snd_pcm_delay(pcm, &d);
		return d;
	}
	return faking ? fake_rewindable : __real_snd_pcm_rewindable(pcm);
}

snd_pcm_sframes_t __real_snd_pcm_rewind(snd_pcm_t *, snd_pcm_uframes_t);
snd_pcm_sframes_t __wrap_snd_pcm_rewind(snd_pcm_t *pcm, snd_pcm_uframes_t n) {
	if (sim.on) return sim_rewind((long)n);
	if (!faking) return __real_snd_pcm_rewind(pcm, n);
	fake_asked = (snd_pcm_sframes_t)n;
	fake_delay -= (snd_pcm_sframes_t)n;
	fake_rewindable -= (snd_pcm_sframes_t)n;
	return (snd_pcm_sframes_t)n;
}

/* Sets the fake stream: running, this much queued and rewindable. */
static void fake_running(snd_pcm_sframes_t delay, snd_pcm_sframes_t rewindable) {
	faking = true;
	fake_state = SND_PCM_STATE_RUNNING;
	fake_delay = delay;
	fake_rewindable = rewindable;
	fake_asked = 0;
}

/* rewind pulls back all but keep of the queue (no more than can be), and
 * delay counts it out; never the silence the amp's wake queued ahead of the
 * music; nothing with the amp off, the stream not running, or nothing past
 * keep. Without a codec file there is no amp to mind. */
static void test_alsa_rewind(void) {
	static int32_t music[4096 * 2];
	out_format_t f = {.rate = 44100, .channels = 2, .container_bits = 16};
	output_t *o = output_alsa_create_regs("null", "/dev/null");
	CHECK(o != NULL);
	if (!o) return;
	CHECK(o->ops->open(o, &f) == OUT_OK);
	fake_running(22040, 22040);
	CHECK(o->ops->rewind(o, 2205) == 0 && fake_asked == 0); /* the amp is off until the first write */
	faking = false;
	for (int i = 0; i < 6; i++) CHECK(o->ops->write(o, music, 4096) == 4096); /* 24576 frames */
	fake_running(22040, 22140);
	CHECK(o->ops->rewind(o, 2205) == 22040 - 2205 && fake_asked == 22040 - 2205);
	CHECK(o->ops->delay(o) == 2205);
	/* 24576 - 19835 frames of music are left: a queue of more is silence before them. */
	fake_running(22040, 22040);
	CHECK(o->ops->rewind(o, 2205) == 24576 - 19835);
	CHECK(o->ops->delay(o) == 0);
	fake_running(2000, 2000);
	CHECK(o->ops->rewind(o, 2205) == 0);
	fake_running(22040, 22040);
	fake_state = SND_PCM_STATE_XRUN;
	CHECK(o->ops->rewind(o, 2205) == 0 && fake_asked == 0);
	faking = false;
	CHECK(o->ops->write(o, music, 4096) == 4096);
	o->ops->drop(o); /* the amp goes off */
	fake_running(22040, 22040);
	CHECK(o->ops->rewind(o, 2205) == 0 && fake_asked == 0);
	faking = false;
	o->ops->destroy(o);

	o = output_alsa_create("null");
	CHECK(o != NULL);
	if (!o) return;
	CHECK(o->ops->open(o, &f) == OUT_OK);
	fake_running(22040, 30000);
	CHECK(o->ops->rewind(o, 2205) == 22040 - 2205);
	faking = false;
	o->ops->destroy(o);
}

/* --- the splice, on the card in memory ---------------------------------------- */

#define SR 44100
#define SIM_BUFFER 22050 /* what the null PCM grants at 44.1 kHz */
#define SIM_PERIOD(bits) ((bits) == 24 ? 1837 : 882)
#define MS(ms) ((long)SR * (ms) / 1000)
#define FADE_IN MS(6)

/* Frame i of a tone (hz, level of full scale), quantized to bits. */
static int32_t tone(double hz, double level, long i, int bits) {
	long long v = llrint(level * 2147483647.0 * sin(2.0 * M_PI * hz * (double)i / SR));
	long long lsb = 1ll << (32 - bits);
	return (int32_t)(v / lsb * lsb);
}

/* n frames of it from frame at, in passes as the engine writes them; what it
 * cannot hold is waited for, so the card plays on meanwhile. */
static void write_tone(output_t *o, double hz, double level, long at, long n, int bits) {
	static int32_t buf[1024 * 2];
	while (n > 0) {
		long k = n < 1024 ? n : 1024;
		for (long i = 0; i < k; i++) buf[2 * i] = buf[2 * i + 1] = tone(hz, level, at + i, bits);
		long over = o->ops->latency(o) + k - sim.buffer; /* 0 in a gap: the write takes the silence's place */
		if (over > 0) sim_play(over + sim.period);
		CHECK(o->ops->write(o, buf, k) == k);
		at += k;
		n -= k;
	}
}

/* The largest step between one frame heard and the next, of full scale, from
 * frame `from` on: a click is one far over the tone's own. */
static double max_step(size_t from) {
	double most = 0;
	for (size_t i = from + 1; i < sim.nheard; i++) {
		double d = fabs((double)sim.heard[2 * i] - (double)sim.heard[2 * i - 2]) / 2147483648.0;
		if (d > most) most = d;
	}
	return most;
}

/* A tone's largest step, and what the fades add to it: 1.5 / their length. */
static double step_allowed(double hz, double level) {
	return level * (2.0 * M_PI * hz / SR + 1.5 / (double)FADE_IN) * 1.05 + 2.0 / 32768.0;
}

/* Where the tone from its frame at is first heard, n frames of it unaltered
 * from there: searched from frame `from`. SIZE_MAX: nowhere. */
static size_t find_tone(size_t from, double hz, double level, long at, long n, int bits) {
	for (size_t s = from; s + (size_t)n <= sim.nheard; s++) {
		long i = 0;
		while (i < n && sim.heard[2 * (s + (size_t)i)] == tone(hz, level, at + i, bits)) i++;
		if (i == n) return s;
	}
	return SIZE_MAX;
}

/* An output on the card in memory, with ms of a 220 Hz tone written and some
 * of it played. */
static output_t *splice_start(int bits, long ms) {
	out_format_t f = {.rate = SR, .channels = 2, .container_bits = (uint8_t)bits};
	sim_start(bits, SIM_BUFFER, SIM_PERIOD(bits));
	output_t *o = output_alsa_create_regs("null", "/dev/null");
	CHECK(o && o->ops->open(o, &f) == OUT_OK);
	write_tone(o, 220, 0.7, 0, MS(ms), bits);
	sim_play(MS(140)); /* past the amp's silence */
	return o;
}

/* A seek at any point of a period, at either depth: the old music fades, the new one fades in within 70 ms of
 * the splice, the steps between are no more than the tones' and the fades', the new music is whole and as
 * written past its fade, delay counts only it, and the amp and the stream are never touched. */
static void test_alsa_splice_is_seamless(void) {
	static const long phases[] = {0, 211, 617, 881};
	for (int bits = 16; bits <= 24; bits += 8) {
		for (size_t p = 0; p < sizeof phases / sizeof *phases; p++) {
			output_t *o = splice_start(bits, 600);
			sim_play(phases[p]);
			nevents = 0;
			logging = true;
			size_t cut = sim.nheard;
			CHECK(o->ops->splice(o));
			CHECK(o->ops->delay(o) == 0);
			sim_play(MS(15)); /* the decoder seeks */
			write_tone(o, 330, 0.7, 5000, MS(300), bits);
			CHECK(o->ops->delay(o) == MS(300));
			CHECK(o->ops->latency(o) > MS(300) && o->ops->latency(o) <= MS(300) + MS(80));
			sim_play(MS(300));
			logging = false;
			CHECK(!SAW("drop") && sim.drops == 0);
			for (int i = 0; i < nevents; i++) CHECK(strcmp(events[i], "write") == 0);
			CHECK(sim.underruns == 0 && sim.late == 0);
			CHECK(max_step(cut - 1000) <= step_allowed(330, 0.7));
			size_t at = find_tone(cut, 330, 0.7, 5000 + FADE_IN, 4000, bits);
			CHECK(at != SIZE_MAX && at - (size_t)FADE_IN - cut <= (size_t)MS(70));
			double loudest = 0;
			for (size_t i = cut; i < sim.nheard; i++) loudest = fmax(loudest, fabs((double)sim.heard[2 * i]));
			CHECK(loudest <= 0.7001 * 2147483648.0);
			o->ops->destroy(o);
			sim_stop();
		}
	}
}

/* Waits until the keeper has filled the buffer again: false if it does not. */
static bool topped_up(void) {
	for (int i = 0; i < 400; i++) {
		pthread_mutex_lock(&sim.mu);
		bool full = sim_queued() > sim.buffer - 2 * sim.period;
		pthread_mutex_unlock(&sim.mu);
		if (full) return true;
		usleep(5000);
	}
	return false;
}

/* A file that takes 2 s to open, four times what the buffer holds: silence all
 * the while, no underrun, and the music follows at once when it comes, not
 * behind the silence written meanwhile. */
static void test_alsa_splice_waits_for_a_slow_decoder(void) {
	output_t *o = splice_start(16, 600);
	size_t cut = sim.nheard;
	CHECK(o->ops->splice(o));
	for (int i = 0; i < 10; i++) {
		sim_play(MS(200));
		CHECK(topped_up());
	}
	size_t ready = sim.nheard;
	write_tone(o, 330, 0.7, 0, MS(300), 16);
	sim_play(MS(300));
	CHECK(sim.underruns == 0 && sim.late == 0 && sim.drops == 0);
	size_t at = find_tone(ready, 330, 0.7, FADE_IN, 4000, 16);
	CHECK(at != SIZE_MAX && at - (size_t)FADE_IN - ready <= (size_t)MS(52));
	CHECK(max_step(cut - 1000) <= step_allowed(330, 0.7));
	o->ops->destroy(o); /* the keeper ends with it */
	sim_stop();
}

/* Scrubbing: a splice after each pass or two, or before anything is written, at either depth (a pass of 24-bit is less
 * than its period). Each takes, none leaves a step, and the silence does not add up. */
static void splice_burst(int bits) {
	output_t *o = splice_start(bits, 600);
	size_t cut = sim.nheard;
	for (int i = 0; i < 40; i++) {
		bool ok = o->ops->splice(o);
		CHECK(ok);
		if (!ok) break;
		if (i % 5 == 4) CHECK(o->ops->splice(o));
		sim_play(137 * (i % 7));
		write_tone(o, i % 2 ? 220 : 330, 0.7, 1000 * i, 1024 * (1 + i % 3), bits);
		CHECK(o->ops->latency(o) - o->ops->delay(o) <= MS(70));
		sim_play(101 * (i % 11));
	}
	size_t last = sim.nheard;
	CHECK(o->ops->splice(o));
	write_tone(o, 330, 0.7, 7777, MS(300), bits);
	sim_play(MS(300));
	CHECK(sim.underruns == 0 && sim.late == 0 && sim.drops == 0);
	CHECK(max_step(cut - 1000) <= step_allowed(330, 0.7));
	CHECK(find_tone(last, 330, 0.7, 7777 + FADE_IN, 4000, bits) != SIZE_MAX);
	o->ops->destroy(o);
	sim_stop();
}

static void test_alsa_splice_burst(void) {
	splice_burst(16);
	splice_burst(24);
}

/* When a splice is refused, and the caller drops: before the amp is on, after
 * a drop, the stream stopped, a rewind that took back another
 * amount, DoP, no register file, and R1_NO_SPLICE. */
static void test_alsa_splice_refused(void) {
	out_format_t f = {.rate = SR, .channels = 2, .container_bits = 16};
	output_t *o = splice_start(16, 300);
	sim.short_by = 100;
	CHECK(!o->ops->splice(o));
	o->ops->drop(o);
	CHECK(sim.drops == 1);
	CHECK(!o->ops->splice(o)); /* the amp is off */
	write_tone(o, 220, 0.7, 0, MS(300), 16);
	sim_play(MS(1000)); /* run dry */
	CHECK(sim.underruns == 1 && !o->ops->splice(o));
	o->ops->close(o);
	CHECK(!o->ops->splice(o));
	o->ops->destroy(o);
	sim_stop();

	setenv("R1_NO_SPLICE", "1", 1);
	o = splice_start(16, 300);
	unsetenv("R1_NO_SPLICE");
	CHECK(!o->ops->splice(o));
	o->ops->destroy(o);
	sim_stop();

	sim_start(16, SIM_BUFFER, 882);
	o = output_alsa_create("null");
	CHECK(o && o->ops->open(o, &f) == OUT_OK);
	write_tone(o, 220, 0.7, 0, MS(300), 16);
	CHECK(!o->ops->splice(o));
	o->ops->destroy(o);
	sim_stop();
}

/* DoP on a card that takes it (a DOP_EN that can be set): refused, however
 * much is queued. */
static void test_alsa_splice_never_dop(void) {
	lookup_failure = 5;
	ctl_fake = true;
	sim_start(24, 88200, 7350);
	out_format_t f = {.rate = 176400, .channels = 2, .container_bits = 24, .dop = true};
	output_t *o = output_alsa_create_regs("null", "/dev/null");
	out_open_t opened = o ? o->ops->open(o, &f) : OUT_EDEVICE;
	CHECK(opened == OUT_OK);
	if (opened == OUT_OK) {
		static int32_t words[4096 * 2];
		for (int i = 0; i < 10; i++) CHECK(o->ops->write(o, words, 4096) == 4096);
		CHECK(!o->ops->splice(o));
	}
	if (o) o->ops->destroy(o);
	sim_stop();
	ctl_fake = false;
	lookup_failure = 0;
}

/* The silence behind an odd number of DoP frames goes on from their markers:
 * one repeated would take the DAC out of DoP with the amp still on. */
static void test_alsa_dop_silence_keeps_the_markers(void) {
	lookup_failure = 5;
	ctl_fake = true;
	sim_start(24, 88200, 7350);
	out_format_t f = {.rate = 176400, .channels = 2, .container_bits = 24, .dop = true};
	output_t *o = output_alsa_create_regs("null", "/dev/null");
	out_open_t opened = o ? o->ops->open(o, &f) : OUT_EDEVICE;
	CHECK(opened == OUT_OK);
	if (opened == OUT_OK) {
		enum { ODD = 1001 };
		static int32_t words[ODD * 2];
		for (int i = 0; i < ODD * 2; i++) words[i] = (int32_t)((i / 2 & 1 ? 0xFAu : 0x05u) << 24 | 0x696900u);
		CHECK(o->ops->write(o, words, ODD) == ODD);
		long music_end = (long)sim.appl;
		sim_play(15000);
		o->ops->drop(o);
		/* The buffer has not wrapped: what was written is there from its start. */
		const int32_t *q = (const int32_t *)(const void *)sim.data;
		long n = 0, repeats = 0;
		for (; n < sim.buffer && q[2 * n]; n++)
			if (n && ((q[2 * n] ^ q[2 * n - 2]) & 0xFF0000) != 0xFF0000) repeats++;
		CHECK(n > music_end);
		CHECK(repeats == 0);
	}
	if (o) o->ops->destroy(o);
	sim_stop();
	ctl_fake = false;
	lookup_failure = 0;
}

/* A gap that ends otherwise: a drain or a close has only silence to lose and
 * goes down with the amp first; the stream stopped under it all the same, and the
 * next write starts again from the amp's wake. */
static void test_alsa_splice_gap_ends(void) {
	output_t *o = splice_start(16, 600);
	CHECK(o->ops->splice(o));
	nevents = 0;
	logging = true;
	o->ops->drain(o);
	CHECK(SAW("90003 93", "20000 be", "drop"));
	write_tone(o, 330, 0.7, 0, MS(300), 16);
	CHECK(SAW("20000 ae", "90003 90", "write"));
	sim_play(MS(140));
	CHECK(o->ops->splice(o));
	pthread_mutex_lock(&sim.mu);
	sim.state = SND_PCM_STATE_XRUN;
	pthread_mutex_unlock(&sim.mu);
	write_tone(o, 330, 0.7, 0, MS(300), 16);
	CHECK(SAW("90003 93", "20000 be", "drop", "20000 ae", "90003 90", "write"));
	sim_play(MS(140));
	CHECK(o->ops->splice(o));
	nevents = 0;
	o->ops->close(o);
	CHECK(SAW("90003 93", "20000 be", "close"));
	logging = false;
	nevents = 0;
	o->ops->destroy(o);
	sim_stop();
}

/* --- the engine over it --- */

static void put_le(FILE *f, uint32_t v, int bytes) {
	for (int i = 0; i < bytes; i++) fputc((int)(v >> (8 * i)) & 0xff, f);
}

static bool tone_wav(const char *path, double hz, long frames, uint32_t rate) {
	FILE *f = fopen(path, "wb");
	if (!f) return false;
	fwrite("RIFF", 1, 4, f);
	put_le(f, (uint32_t)(36 + frames * 4), 4);
	fwrite("WAVEfmt ", 1, 8, f);
	put_le(f, 16, 4);
	put_le(f, 1, 2);
	put_le(f, 2, 2);
	put_le(f, rate, 4);
	put_le(f, rate * 4, 4);
	put_le(f, 4, 2);
	put_le(f, 16, 2);
	fwrite("data", 1, 4, f);
	put_le(f, (uint32_t)(frames * 4), 4);
	for (long i = 0; i < frames; i++)
		for (int c = 0; c < 2; c++) put_le(f, (uint32_t)(tone(hz, 0.7, i, 16) >> 16) & 0xffff, 2);
	return fclose(f) == 0;
}

/* The card's clock: it plays 1 ms for every ms slept, so a loaded machine slows both. */
static atomic_bool clock_stop;
static void *clock_main(void *arg) {
	(void)arg;
	while (!atomic_load(&clock_stop)) {
		usleep(1000);
		sim_play(MS(1));
	}
	return NULL;
}

static size_t heard_now(void) {
	pthread_mutex_lock(&sim.mu);
	size_t n = sim.nheard;
	pthread_mutex_unlock(&sim.mu);
	return n;
}

static bool wait_heard(size_t n) {
	for (int i = 0; i < 10000 && heard_now() < n; i++) usleep(2000);
	return heard_now() >= n;
}

/* Seeks, a burst of them, next, a jump and prev while playing: one stream from end to end, with no step, no underrun and
 * the amp left on; each lands on its frame and is heard within 130 ms (the passes under way, and this machine, included).
 * Then a track at another rate, which takes the old way, and a pause, which is a drop. */
static void test_engine_over_alsa_splices(void) {
	char dir[] = "/tmp/r1splice-XXXXXX", a[64], b[64], c[64];
	CHECK(mkdtemp(dir) != NULL);
	snprintf(a, sizeof a, "%s/a.wav", dir);
	snprintf(b, sizeof b, "%s/b.wav", dir);
	snprintf(c, sizeof c, "%s/c.wav", dir);
	CHECK(tone_wav(a, 220, 20 * SR, SR) && tone_wav(b, 331, 20 * SR, SR) && tone_wav(c, 331, 5 * 48000, 48000));
	const char *paths[] = {a, b, c};
	sim_start(16, SIM_BUFFER, 882);
	output_t *o = output_alsa_create_regs("null", "/dev/null");
	engine_config_t cfg = {.pause_close_ms = 30000, .position_event_ms = 1000, .pass_frames = 1024};
	engine_t *e = engine_create(o, &cfg);
	CHECK(o && e);
	pthread_t clock;
	atomic_store(&clock_stop, false);
	CHECK(pthread_create(&clock, NULL, clock_main, NULL) == 0);
	CHECK(engine_play(e, paths, 3, 0));
	CHECK(wait_heard((size_t)MS(400)));
	nevents = 0;
	logging = amp_only = true;
	static const struct {
		engine_cmd_type_t type;
		uint64_t ms;
		int times; /* sent at once, each 1 s before the next */
		double hz;
	} moves[] = {{CMD_SEEK, 5000, 1, 220}, {CMD_SEEK, 9000, 1, 220}, {CMD_SEEK, 15000, 8, 220},
				 {CMD_NEXT, 0, 1, 331},	   {CMD_SEEK, 3000, 1, 331}, {CMD_JUMP, 0, 1, 220}};
	for (size_t i = 0; i < sizeof moves / sizeof *moves; i++) {
		size_t from = heard_now();
		for (int k = moves[i].times; k > 0; k--) {
			engine_cmd_t m = {.type = moves[i].type, .ms = moves[i].ms - (uint64_t)(k - 1) * 1000};
			CHECK(engine_cmd(e, &m));
		}
		CHECK(wait_heard(from + (size_t)MS(400)));
		pthread_mutex_lock(&sim.mu);
		size_t at = find_tone(from, moves[i].hz, 0.7, MS((long)moves[i].ms) + FADE_IN, 4000, 16);
		pthread_mutex_unlock(&sim.mu);
		CHECK(at != SIZE_MAX);
		if (at != SIZE_MAX) CHECK(at - (size_t)FADE_IN - from <= (size_t)MS(130));
	}
	pthread_mutex_lock(&sim.mu);
	CHECK(sim.underruns == 0 && sim.late == 0 && sim.drops == 0);
	CHECK(max_step((size_t)MS(130)) <= step_allowed(331, 0.7));
	pthread_mutex_unlock(&sim.mu);
	CHECK(nevents == 0); /* the amp was never touched */

	engine_cmd_t to = {.type = CMD_JUMP, .pos = 2}; /* 48 kHz: closed and opened, the amp down first */
	CHECK(engine_cmd(e, &to));
	for (int i = 0; i < 1500; i++) usleep(1000);
	CHECK(SAW("90003 93", "20000 be", "drop", "close", "20000 ae", "90003 90"));
	to = (engine_cmd_t){.type = CMD_PAUSE};
	CHECK(engine_cmd(e, &to));
	for (int i = 0; i < 400; i++) usleep(1000);
	logging = amp_only = false;
	CHECK(SAW("90003 93", "20000 be", "drop"));
	engine_destroy(e);
	atomic_store(&clock_stop, true);
	pthread_join(clock, NULL);
	o->ops->destroy(o);
	sim_stop();
	unlink(a);
	unlink(b);
	unlink(c);
	rmdir(dir);
}

/* The period asked for. The R1's DMA stops, and writei fails with EIO 10 s on, with 17 periods in a
 * 24-bit stereo buffer (33 at 16-bit); the null PCM takes any count, so the test reads the request. */
static unsigned asked_period_us;
int __real_snd_pcm_hw_params_set_period_time_near(snd_pcm_t *, snd_pcm_hw_params_t *, unsigned *, int *);
int __wrap_snd_pcm_hw_params_set_period_time_near(snd_pcm_t *pcm, snd_pcm_hw_params_t *hw, unsigned *us, int *dir) {
	asked_period_us = *us;
	return __real_snd_pcm_hw_params_set_period_time_near(pcm, hw, us, dir);
}

static unsigned period_asked(output_t *o, int bits, unsigned rate) {
	out_format_t f = {.rate = rate, .channels = 2, .container_bits = bits};
	asked_period_us = 0;
	CHECK(o->ops->open(o, &f) == OUT_OK);
	o->ops->close(o);
	return asked_period_us;
}

static void test_alsa_period_fits_the_dma(void) {
	output_t *o = output_alsa_create("null");
	CHECK(o != NULL);
	if (!o) return;
	CHECK(500000 / period_asked(o, 24, 44100) <= 16);
	CHECK(500000 / period_asked(o, 24, 192000) <= 16);
	CHECK(period_asked(o, 16, 44100) == 20000); /* 16-bit keeps its short period */
	o->ops->destroy(o);
	o = output_alsa_create_latency("null", 80000, 20000); /* the DAC modes' four periods already fit */
	CHECK(o != NULL);
	if (!o) return;
	CHECK(period_asked(o, 24, 96000) == 20000);
	o->ops->destroy(o);
}

void run_output_alsa_tests(void) {
	RUN(test_alsa_pcm_lookup_failure_refuses_fresh_output);
	RUN(test_volume_keeps_the_mixer_open);
	RUN(test_alsa_amp_order);
	RUN(test_alsa_rewind);
	RUN(test_alsa_period_fits_the_dma);
	RUN(test_alsa_splice_is_seamless);
	RUN(test_alsa_splice_waits_for_a_slow_decoder);
	RUN(test_alsa_splice_burst);
	RUN(test_alsa_splice_refused);
	RUN(test_alsa_splice_never_dop);
	RUN(test_alsa_dop_silence_keeps_the_markers);
	RUN(test_alsa_splice_gap_ends);
	RUN(test_engine_over_alsa_splices);
}
