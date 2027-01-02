/* fopencookie, for the test source. */
#define _GNU_SOURCE
#include "src/engine/engine.h"
#include "src/engine/output_router.h"
#include "src/engine/playqueue.h"
#include "src/app/playpoint.h"
#include "src/decoders/decoder.h"
#include "src/decoders/mp4.h"
#include "src/decoders/source.h"
#include "src/decoders/tags.h"
#include "src/engine/dsp.h"
#include "src/engine/pcm.h"
#include "src/engine/resample.h"
#include "test.h"

#include <fcntl.h>
#include <inttypes.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define FIX "build/fixtures/"
#define NTYPES 8

/* --- helpers -------------------------------------------------------------- */

typedef struct {
	int32_t *pcm;
	long frames;
	int channels;
	uint32_t rate;
} ref_t;

/* Decode a whole fixture: the reference the engine's output is compared to.
 * dop: a DSD fixture's DoP words (marker byte 0), else what it opens as. */
static ref_t load_ref_as(const char *name, bool dop) {
	ref_t r = {0};
	audio_format_t fmt;
	char err[128];
	decoder_t *d = decoder_open(name, &fmt, err, sizeof err);
	if (!d) return r;
	if (dop && !decoder_set_dsd_output(d, DSD_OUT_DOP, &fmt)) {
		decoder_close(d);
		return r;
	}
	r.channels = fmt.channels;
	r.rate = fmt.rate;
	long cap = 0;
	for (;;) {
		if (r.frames + 4096 > cap) {
			cap = cap ? cap * 2 : 65536;
			r.pcm = realloc(r.pcm, (size_t)cap * fmt.channels * sizeof(int32_t));
		}
		long n = decoder_read(d, r.pcm + r.frames * fmt.channels, 4096);
		if (n <= 0) break;
		r.frames += n;
	}
	decoder_close(d);
	return r;
}

static ref_t load_ref(const char *name) {
	return load_ref_as(name, false);
}

static int64_t wall_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* output_capture_wait_blocked, its limit in the test's time. */
static bool blocked_within(output_t *o, int timeout_ms) {
	int64_t deadline = test_now_ms() + timeout_ms;
	while (!output_capture_wait_blocked(o, 20))
		if (test_now_ms() >= deadline) return false;
	return true;
}
#define output_capture_wait_blocked blocked_within

/* One engine on a capture sink, plus a log of every event drained so far. */
typedef struct {
	engine_t *e;
	output_t *out;
	output_t *router; /* when set, the engine's output: it owns out */
	int count[NTYPES];
	long tracks[64];
	bool track_bp[64];     /* EV_TRACK bit_perfect, per EV_TRACK */
	uint8_t track_depth[64]; /* EV_TRACK depth_bits */
	bool track_dsd[64];    /* EV_TRACK dsd */
	bool track_dop[64];    /* EV_TRACK format.dop */
	uint8_t track_factor[64]; /* EV_TRACK factor */
	float track_gain[64];  /* EV_TRACK gain_db */
	uint64_t track_ms[64]; /* EV_TRACK ms */
	int ntracks;
	engine_event_type_t seq[256]; /* every event's type but EV_QUEUE, in order */
	int nseq;
	long errors[64];
	int nerrors;
	uint64_t positions[4096];
	int npositions;
	bool position_order_ok;
	uint64_t error_total; /* individual errors plus the counts of coalesced ones */
	int coalesced;        /* coalesced errors seen (index -1) */
	engine_event_type_t last[2]; /* last[1] is the most recent event (EV_QUEUE aside) */
	engine_state_t last_state[2];
	char last_error[128]; /* message of the most recent EV_ERROR */
	int states_before_end; /* EV_STATE events seen before the first EV_QUEUE_END */
	uint64_t queue_seq;    /* the most recent EV_QUEUE's seq */
	bool amb_on;           /* the most recent EV_AMBIENT's ambient */
	char amb_msg[128];     /* and its message */
} ctx_t;

/* Nonzero: the pass size ctx_init gives an engine whose config does not set one (test_short_passes).
 * The counts in the tests are in passes of the default 4096. */
static uint32_t pass_override;

static void ctx_init(ctx_t *c, const engine_config_t *cfg) {
	memset(c, 0, sizeof *c);
	c->position_order_ok = true;
	c->out = output_capture_create();
	engine_config_t own;
	if (pass_override) {
		own = cfg ? *cfg : (engine_config_t){.pause_close_ms = 5000, .position_event_ms = 1000};
		if (!own.pass_frames) own.pass_frames = pass_override;
		cfg = &own;
	}
	c->e = engine_create(c->out, cfg);
	CHECK(c->out && c->e);
}

static void ctx_free(ctx_t *c) {
	engine_destroy(c->e);
	output_t *o = c->router ? c->router : c->out;
	o->ops->destroy(o);
}

static void record(ctx_t *c, const engine_event_t *ev) {
	if ((int)ev->type >= 0 && ev->type < NTYPES) c->count[ev->type]++;
	if (ev->type == EV_TRACK && c->ntracks < 64) {
		c->track_bp[c->ntracks] = ev->bit_perfect;
		c->track_depth[c->ntracks] = ev->depth_bits;
		c->track_dsd[c->ntracks] = ev->dsd;
		c->track_dop[c->ntracks] = ev->format.dop;
		c->track_factor[c->ntracks] = ev->factor;
		c->track_gain[c->ntracks] = ev->gain_db;
		c->track_ms[c->ntracks] = ev->ms;
		c->tracks[c->ntracks++] = ev->index;
	}
	if (ev->type == EV_AMBIENT) {
		c->amb_on = ev->ambient;
		snprintf(c->amb_msg, sizeof c->amb_msg, "%s", ev->message);
	}
	if (ev->type == EV_QUEUE) {
		/* Its own log: after every queue request, it would crowd out the
		 * order of the others. */
		c->queue_seq = ev->seq;
		return;
	}
	if (c->nseq < 256) c->seq[c->nseq++] = ev->type;
	if (ev->type == EV_ERROR && c->nerrors < 64) c->errors[c->nerrors++] = ev->index;
	if (ev->type == EV_ERROR) {
		snprintf(c->last_error, sizeof c->last_error, "%s", ev->message);
		c->error_total += ev->index < 0 ? ev->ms : 1;
		c->coalesced += ev->index < 0;
	}
	if (ev->type == EV_STATE && c->count[EV_QUEUE_END] == 0) c->states_before_end++;
	c->last[0] = c->last[1];
	c->last[1] = ev->type;
	c->last_state[0] = c->last_state[1];
	c->last_state[1] = ev->state;
	if (ev->type == EV_POSITION && c->npositions < 4096) {
		if (c->npositions && ev->ms < c->positions[c->npositions - 1]) c->position_order_ok = false;
		c->positions[c->npositions++] = ev->ms;
	}
}

/* Polls the engine's event fd and drains events until one of `type` arrives
 * (and, for EV_STATE, has state `state`; pass -1 for any). Every event is
 * logged. Returns false after timeout_ms. */
static bool wait_for_state(ctx_t *c, engine_event_type_t type, int state, int timeout_ms, engine_event_t *out) {
	int64_t deadline = test_now_ms() + timeout_ms;
	for (;;) {
		engine_event_t ev;
		while (engine_poll_event(c->e, &ev)) {
			record(c, &ev);
			if (ev.type == type && (state < 0 || (int)ev.state == state)) {
				if (out) *out = ev;
				return true;
			}
		}
		int64_t left = deadline - test_now_ms();
		if (left <= 0) return false;
		struct pollfd p = {.fd = engine_event_fd(c->e), .events = POLLIN};
		poll(&p, 1, (int)left);
	}
}

static bool wait_for(ctx_t *c, engine_event_type_t type, int timeout_ms, engine_event_t *out) {
	return wait_for_state(c, type, -1, timeout_ms, out);
}

/* Logs whatever is pending without waiting. */
static void drain(ctx_t *c) {
	engine_event_t ev;
	while (engine_poll_event(c->e, &ev)) record(c, &ev);
}

/* pos SIZE_MAX: CMD_SET_SHUFFLE keeps the current track first. */
static bool cmd(ctx_t *c, engine_cmd_type_t type, uint64_t ms, int value) {
	engine_cmd_t m = {.type = type, .ms = ms, .value = value, .pos = SIZE_MAX, .to = SIZE_MAX};
	return engine_cmd(c->e, &m);
}

static bool cmd_at(ctx_t *c, engine_cmd_type_t type, size_t pos, size_t to) {
	engine_cmd_t m = {.type = type, .pos = pos, .to = to};
	return engine_cmd(c->e, &m);
}

/* Drains until an EV_QUEUE with seq >= `seq` arrives. */
static bool wait_queue(ctx_t *c, uint64_t seq, int timeout_ms) {
	int64_t deadline = test_now_ms() + timeout_ms;
	while (c->queue_seq < seq) {
		engine_event_t ev;
		if (!wait_for(c, EV_QUEUE, (int)(deadline - test_now_ms()), &ev)) return false;
	}
	return true;
}

static bool play(ctx_t *c, const char *const *paths, size_t n, size_t start) {
	return engine_play(c->e, paths, n, start);
}

static bool restore(ctx_t *c, const char *const *paths, size_t n, size_t index, uint64_t ms) {
	return engine_restore(c->e, paths, n, index, ms, false, 0, 0, NULL, REPEAT_OFF);
}

/* True when the last `frames` captured frames equal ref frames [from, from+frames). */
static bool tail_equals(ctx_t *c, const ref_t *r, long from, long frames) {
	size_t got;
	int ch;
	const int32_t *p = output_capture_frames(c->out, &got, &ch);
	if (!p || !r->pcm || ch != r->channels || (long)got < frames || from + frames > r->frames) return false;
	return memcmp(p + (got - (size_t)frames) * (size_t)ch, r->pcm + (size_t)from * (size_t)ch,
				  (size_t)frames * (size_t)ch * sizeof(int32_t)) == 0;
}

static size_t captured(ctx_t *c) {
	size_t got;
	int ch;
	output_capture_frames(c->out, &got, &ch);
	return got;
}

/* True when captured frames [at, at+frames) equal ref frames [from, from+frames). */
static bool range_equals(ctx_t *c, size_t at, const ref_t *r, long from, long frames) {
	size_t got;
	int ch;
	const int32_t *p = output_capture_frames(c->out, &got, &ch);
	if (!p || !r->pcm || ch != r->channels || at + (size_t)frames > got || from + frames > r->frames) return false;
	return memcmp(p + at * (size_t)ch, r->pcm + (size_t)from * (size_t)ch, (size_t)frames * (size_t)ch * sizeof(int32_t)) ==
		   0;
}

/* Like range_equals, but each sample within 2 LSB of a 16-bit container:
 * upsampled output is dithered (TPDF, +-1 LSB, plus rounding). */
static bool range_near(ctx_t *c, size_t at, const ref_t *r, long from, long frames) {
	size_t got;
	int ch;
	const int32_t *p = output_capture_frames(c->out, &got, &ch);
	if (!p || !r->pcm || ch != r->channels || at + (size_t)frames > got || from + frames > r->frames) return false;
	const int32_t *q = r->pcm + (size_t)from * (size_t)ch;
	p += at * (size_t)ch;
	for (size_t i = 0; i < (size_t)frames * (size_t)ch; i++)
		if (llabs((long long)p[i] - q[i]) > 2 * 65536) return false;
	return true;
}

/* Like tail_equals, within range_near's tolerance. */
static bool tail_near(ctx_t *c, const ref_t *r, long from, long frames) {
	size_t got = captured(c);
	return got >= (size_t)frames && range_near(c, got - (size_t)frames, r, from, frames);
}

/* --- tests ---------------------------------------------------------------- */

static void test_gapless_album_equals_whole(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	ref_t whole = load_ref(FIX "album_whole.wav");
	const char *paths[] = {FIX "album_1.flac", FIX "album_2.flac", FIX "album_3.flac"};
	CHECK(play(&c, paths, 3, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(whole.frames == 132300);
	CHECK(captured(&c) == (size_t)whole.frames);
	CHECK(tail_equals(&c, &whole, 0, whole.frames));
	CHECK(output_capture_opens(c.out) == 1);
	CHECK(c.ntracks == 3 && c.tracks[0] == 0 && c.tracks[1] == 1 && c.tracks[2] == 2);
	CHECK(c.count[EV_ERROR] == 0);
	free(whole.pcm);
	ctx_free(&c);
}

static void test_format_change_reopens(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	const char *paths[] = {FIX "s16_48k.flac", FIX "s24_44k.flac"};
	CHECK(play(&c, paths, 2, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(output_capture_opens(c.out) == 2);
	CHECK(output_capture_closes(c.out) >= 1);
	if (output_capture_opens(c.out) == 2) {
		out_format_t a = output_capture_format(c.out, 0), b = output_capture_format(c.out, 1);
		CHECK(a.container_bits == 16 && a.rate == 48000 && a.channels == 2);
		CHECK(b.container_bits == 24 && b.rate == 44100 && b.channels == 2);
	}
	CHECK(captured(&c) == 48000 + 57330);
	ctx_free(&c);
}

static void test_mono_wav_plays_on_both_channels(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	ref_t mono = load_ref(FIX "mono_s16_44k.wav");
	const char *paths[] = {FIX "mono_s16_44k.wav"};
	CHECK(play(&c, paths, 1, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	size_t got;
	int ch;
	const int32_t *p = output_capture_frames(c.out, &got, &ch);
	CHECK(ch == 2 && got == 22050 && mono.frames == 22050 && mono.channels == 1);
	if (p && mono.pcm && ch == 2 && got == 22050 && mono.frames == 22050) {
		bool same = true;
		for (size_t i = 0; i < got; i++)
			if (p[2 * i] != p[2 * i + 1] || p[2 * i] != mono.pcm[i]) same = false;
		CHECK(same);
	}
	free(mono.pcm);
	ctx_free(&c);
}

static void test_pause_close_resume_is_seamless(void) {
	ctx_t c;
	engine_config_t cfg = {.pause_close_ms = 50, .position_event_ms = 1000};
	ctx_init(&c, &cfg);
	ref_t ref = load_ref(FIX "s24_44k.wav");
	output_capture_set_gate(c.out, 8192);
	const char *paths[] = {FIX "s24_44k.flac"};
	CHECK(play(&c, paths, 1, 0));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	CHECK(cmd(&c, CMD_PAUSE, 0, 0));
	output_capture_release(c.out);
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_PAUSED, 2000, NULL));
	test_sleep_ms(120);
	CHECK(output_capture_closes(c.out) >= 1);
	CHECK(cmd(&c, CMD_RESUME, 0, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(ref.frames == 57330);
	CHECK(captured(&c) == (size_t)ref.frames);
	CHECK(tail_equals(&c, &ref, 0, ref.frames));
	CHECK(output_capture_opens(c.out) == 2);
	free(ref.pcm);
	ctx_free(&c);
}

/* With a device queue, the paused point is written minus delay(): the queued
 * frames are dropped unheard and must be played again after the resume. */
static void test_pause_with_delay_resumes_seamlessly(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	ref_t ref = load_ref(FIX "s24_44k.wav");
	output_capture_set_delay(c.out, 2048);
	output_capture_set_gate(c.out, 8192);
	const char *paths[] = {FIX "s24_44k.flac"};
	CHECK(play(&c, paths, 1, 0));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	CHECK(cmd(&c, CMD_PAUSE, 0, 0));
	output_capture_release(c.out);
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_PAUSED, 2000, NULL));
	CHECK(captured(&c) == 12288 - 2048); /* what was heard */
	CHECK(cmd(&c, CMD_RESUME, 0, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(captured(&c) == 57330);
	CHECK(tail_equals(&c, &ref, 0, ref.frames));
	free(ref.pcm);
	ctx_free(&c);
}

/* Pausing while the device still holds the previous track's tail (just after
 * a gapless switch) must pause in that track, not at 0 of the next one. */
static void test_pause_after_gapless_switch_resumes_seamlessly(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	ref_t whole = load_ref(FIX "album_whole.wav"), first = load_ref(FIX "album_1.flac");
	output_capture_set_delay(c.out, 22050);
	output_capture_set_gate(c.out, (size_t)first.frames + 4096);
	const char *paths[] = {FIX "album_1.flac", FIX "album_2.flac", FIX "album_3.flac"};
	engine_event_t ev;
	CHECK(play(&c, paths, 3, 0));
	CHECK(output_capture_wait_blocked(c.out, 2000)); /* in album_2's second chunk */
	drain(&c);
	CHECK(cmd(&c, CMD_PAUSE, 0, 0));
	output_capture_release(c.out);
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_PAUSED, 2000, NULL));
	CHECK(wait_for(&c, EV_TRACK, 2000, &ev));
	CHECK(ev.index == 0); /* the track actually paused on */
	CHECK(captured(&c) < (size_t)first.frames);
	CHECK(cmd(&c, CMD_RESUME, 0, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(captured(&c) == (size_t)whole.frames);
	CHECK(tail_equals(&c, &whole, 0, whole.frames));
	free(whole.pcm);
	free(first.pcm);
	ctx_free(&c);
}

/* --- crossfade ------------------------------------------------------------ */

/* The crossfade fixtures: 4 s each at 44.1 kHz, one tone each at 0.5 of full
 * scale (a 300 Hz, a2 500 Hz, b 2000 Hz; c48 b's tone at 48 kHz; d 1000 Hz
 * but 1.5 s). a and a2 share a folder. */
#define XF FIX "xf/"
#define XF_LEN 176400
#define XF_1S 44100

static bool set_dsp(ctx_t *c, const char *text); /* the DSP path's, below */

static bool xf(ctx_t *c, uint64_t ms) {
	return cmd(c, CMD_SET_CROSSFADE, ms, 0);
}

/* The level (amplitude, of full scale) of f Hz in the left channel of the
 * captured frames [at, at + BAND_W): Goertzel. BAND_W holds whole cycles of
 * every xf tone at 44.1 kHz, so a tone's own level reads exactly. */
#define BAND_W 4410
static double band(ctx_t *c, size_t at, double f) {
	size_t got;
	int ch;
	const int32_t *p = output_capture_frames(c->out, &got, &ch);
	if (!p || at + BAND_W > got) return -1;
	double k = 2 * cos(2 * M_PI * f / 44100), s1 = 0, s2 = 0;
	for (size_t i = 0; i < BAND_W; i++) {
		double s = p[(at + i) * (size_t)ch] / 2147483648.0 + k * s1 - s2;
		s2 = s1;
		s1 = s;
	}
	return 2 * sqrt(s1 * s1 + s2 * s2 - k * s1 * s2) / BAND_W;
}

/* A band carrying more than 25 % of its full-scale energy (the tone's 0.5
 * level), or less than 0.1 % of it. */
static bool present(double level) {
	return level > 0.5 * 0.5;
}
static bool absent(double level) {
	return level >= 0 && level < 0.5 * 0.0317;
}

/* a.wav then b.wav, 1 s fade: one open, 4 + 4 - 1 s out; in the fade's middle both 300 Hz and 2000 Hz are present
 * (each band's energy > 25 % of its full-scale level), before it only 300 Hz, after it only 2000 Hz; EV_TRACK for b
 * when the fade's first frame is heard (track_ms of b's EV_TRACK is 0) */
static void test_crossfade_overlaps(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	ref_t a = load_ref(XF "a/a.wav"), b = load_ref(XF "b/b.wav");
	const size_t at = XF_LEN - XF_1S; /* the fade's first frame */
	const char *paths[] = {XF "a/a.wav", XF "b/b.wav"};
	CHECK(xf(&c, 1000));
	output_capture_set_gate(c.out, at);
	CHECK(play(&c, paths, 2, 0));
	CHECK(output_capture_wait_blocked(c.out, 2000)); /* the fade's first chunk, on its way out */
	drain(&c);
	CHECK(captured(&c) == at);
	CHECK(c.ntracks == 2 && c.tracks[0] == 0 && c.tracks[1] == 1 && c.track_ms[1] == 0);
	output_capture_release(c.out);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(a.frames == XF_LEN && b.frames == XF_LEN);
	CHECK(captured(&c) == 2 * XF_LEN - XF_1S);
	CHECK(output_capture_opens(c.out) == 1);
	CHECK(c.ntracks == 2 && c.count[EV_ERROR] == 0);
	CHECK(range_equals(&c, 0, &a, 0, (long)at)); /* before it, a as it is */
	CHECK(present(band(&c, at - BAND_W, 300)) && absent(band(&c, at - BAND_W, 2000)));
	size_t mid = at + XF_1S / 2 - BAND_W / 2;
	CHECK(present(band(&c, mid, 300)) && present(band(&c, mid, 2000)));
	CHECK(absent(band(&c, XF_LEN, 300)) && present(band(&c, XF_LEN, 2000)));
	/* Then b as it is, once the chunk the fade ended in (dithered: mixed) is out. */
	CHECK(tail_equals(&c, &b, 2 * XF_1S, XF_LEN - 2 * XF_1S));
	free(a.pcm);
	free(b.pcm);
	ctx_free(&c);
}

/* The two refs one after the other, sample-exact, through one open. */
static bool joined_gaplessly(ctx_t *c, const ref_t *x, const ref_t *y) {
	return captured(c) == (size_t)(x->frames + y->frames) && range_equals(c, 0, x, 0, x->frames) &&
		   range_equals(c, (size_t)x->frames, y, 0, y->frames) && output_capture_opens(c->out) == 1;
}

/* the same pair with crossfade 0: the gapless join, sample-exact against the two references */
static void test_crossfade_off_is_gapless(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	ref_t a = load_ref(XF "a/a.wav"), b = load_ref(XF "b/b.wav");
	const char *paths[] = {XF "a/a.wav", XF "b/b.wav"};
	CHECK(xf(&c, 1000));
	CHECK(xf(&c, 0));
	CHECK(play(&c, paths, 2, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(joined_gaplessly(&c, &a, &b));
	free(a.pcm);
	free(b.pcm);
	ctx_free(&c);
}

/* a.wav then a2.wav (one folder), shuffle off: gapless; shuffle on (seeded so a2 follows a): fades */
static void test_crossfade_album_rule(void) {
	ref_t a = load_ref(XF "a/a.wav"), a2 = load_ref(XF "a/a2.wav");
	const char *paths[] = {XF "a/a.wav", XF "a/a2.wav"};
	for (int shuffle = 0; shuffle < 2; shuffle++) {
		ctx_t c;
		ctx_init(&c, NULL);
		CHECK(xf(&c, 1000));
		/* Two tracks, the first played first: a2 follows a whatever the seed. */
		if (shuffle) CHECK(cmd(&c, CMD_SET_SHUFFLE, 1, 1));
		CHECK(play(&c, paths, 2, 0));
		CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
		CHECK(c.ntracks == 2 && c.tracks[0] == 0 && c.tracks[1] == 1);
		if (!shuffle) {
			CHECK(joined_gaplessly(&c, &a, &a2));
		} else {
			CHECK(captured(&c) == 2 * XF_LEN - XF_1S);
			size_t mid = XF_LEN - XF_1S / 2 - BAND_W / 2;
			CHECK(present(band(&c, mid, 300)) && present(band(&c, mid, 500)));
		}
		ctx_free(&c);
	}
	free(a.pcm);
	free(a2.pcm);
}

/* a.wav then c48.wav: no fade, the reopen as today (2 opens); repeat one: no fade; a skip (CMD_NEXT) mid-track: a
 * cut, no fade */
static void test_crossfade_not_on_mismatch_repeat_or_skip(void) {
	ref_t a = load_ref(XF "a/a.wav"), b = load_ref(XF "b/b.wav"), c48 = load_ref(XF "c/c48.wav");
	ctx_t c;

	ctx_init(&c, NULL);
	const char *mismatch[] = {XF "a/a.wav", XF "c/c48.wav"};
	CHECK(xf(&c, 1000));
	CHECK(play(&c, mismatch, 2, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(c48.frames == 192000);
	CHECK(output_capture_opens(c.out) == 2);
	CHECK(captured(&c) == XF_LEN + 192000);
	CHECK(range_equals(&c, 0, &a, 0, XF_LEN) && tail_equals(&c, &c48, 0, 192000));
	ctx_free(&c);

	ctx_init(&c, NULL);
	const char *pair[] = {XF "a/a.wav", XF "b/b.wav"};
	CHECK(xf(&c, 1000));
	CHECK(cmd(&c, CMD_SET_REPEAT, 0, REPEAT_ONE));
	output_capture_set_gate(c.out, 2 * XF_LEN + 4096);
	CHECK(play(&c, pair, 2, 0));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	drain(&c);
	CHECK(range_equals(&c, 0, &a, 0, XF_LEN) && range_equals(&c, XF_LEN, &a, 0, XF_LEN));
	CHECK(c.ntracks == 3 && c.tracks[1] == 0 && c.tracks[2] == 0);
	CHECK(cmd(&c, CMD_STOP, 0, 0));
	output_capture_release(c.out);
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_STOPPED, 2000, NULL));
	ctx_free(&c);

	ctx_init(&c, NULL);
	CHECK(xf(&c, 1000));
	output_capture_set_gate(c.out, XF_1S);
	CHECK(play(&c, pair, 2, 0));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	CHECK(cmd(&c, CMD_NEXT, 0, 0));
	output_capture_release(c.out);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	size_t cut = captured(&c) - XF_LEN; /* where Next took a: the chunk on the gate went out whole */
	CHECK(cut >= XF_1S && cut < XF_1S + 4096);
	CHECK(range_equals(&c, 0, &a, 0, (long)cut) && tail_equals(&c, &b, 0, XF_LEN));
	ctx_free(&c);

	free(a.pcm);
	free(b.pcm);
	free(c48.pcm);
}

/* a.wav, a missing path (in another folder), b.wav: the look at a's fade start fails quietly (no fade, no error);
 * a's end is the usual load: exactly one EV_ERROR for the missing one, then b gapless from its start */
static void test_crossfade_next_fails_to_open(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	ref_t a = load_ref(XF "a/a.wav"), b = load_ref(XF "b/b.wav");
	const char *paths[] = {XF "a/a.wav", XF "missing/none.wav", XF "b/b.wav"};
	CHECK(xf(&c, 1000));
	output_capture_set_gate(c.out, XF_LEN - XF_1S + 4096); /* past the look */
	CHECK(play(&c, paths, 3, 0));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	drain(&c);
	CHECK(c.count[EV_ERROR] == 0 && c.ntracks == 1);
	output_capture_release(c.out);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(c.nerrors == 1 && c.errors[0] == 1);
	CHECK(c.ntracks == 2 && c.tracks[0] == 0 && c.tracks[1] == 2);
	CHECK(joined_gaplessly(&c, &a, &b));
	free(a.pcm);
	free(b.pcm);
	ctx_free(&c);
}

/* 12 s setting on the 4 s pair: the fade is 2 s (half of each) */
static void test_crossfade_clamps_to_half(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	ref_t a = load_ref(XF "a/a.wav");
	const char *paths[] = {XF "a/a.wav", XF "b/b.wav"};
	CHECK(xf(&c, 12000));
	CHECK(play(&c, paths, 2, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(captured(&c) == 2 * XF_LEN - XF_LEN / 2);
	CHECK(range_equals(&c, 0, &a, 0, XF_LEN / 2));
	size_t mid = XF_LEN / 2 + XF_1S - BAND_W / 2;
	CHECK(present(band(&c, mid, 300)) && present(band(&c, mid, 2000)));
	free(a.pcm);
	ctx_free(&c);
}

/* About 1 s of VBR MP3 with no Xing header, whose length is unknown. */
#define UNKNOWN_MP3 unknown_mp3()
static const char *unknown_mp3(void) { /* this process's own */
	static char path[64];
	snprintf(path, sizeof path, XF "g/unknown%d.tmp.mp3", (int)getpid());
	return path;
}

static void make_unknown_mp3(void) {
	static char buf[30000];
	FILE *in = fopen(FIX "tone_long_vbr_noxing.mp3", "rb"), *out = fopen(UNKNOWN_MP3, "wb");
	CHECK(in && out && fread(buf, 1, sizeof buf, in) == sizeof buf && fwrite(buf, 1, sizeof buf, out) == sizeof buf);
	if (in) fclose(in);
	if (out) fclose(out);
}

/* That (its decoder gives no length) then b.wav at 1 s: nothing to place a fade by, so the
 * join is the gapless one, sample-exact */
static void test_crossfade_unknown_length_is_gapless(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	audio_format_t fmt;
	char err[128];
	make_unknown_mp3();
	decoder_t *d = decoder_open(UNKNOWN_MP3, &fmt, err, sizeof err);
	CHECK(d != NULL);
	if (d) {
		CHECK(fmt.total_frames == 0);
		decoder_close(d);
	}
	ref_t g = load_ref(UNKNOWN_MP3), b = load_ref(XF "b/b.wav");
	const char *paths[] = {UNKNOWN_MP3, XF "b/b.wav"};
	CHECK(xf(&c, 1000));
	CHECK(play(&c, paths, 2, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(c.ntracks == 2 && c.count[EV_ERROR] == 0);
	CHECK(joined_gaplessly(&c, &g, &b));
	free(g.pcm);
	free(b.pcm);
	ctx_free(&c);
	unlink(UNKNOWN_MP3);
}

/* a setting past the 12 s cap is the cap (the half-track clamp hides it on the 4 s pair, so the engine's log line) */
static void test_crossfade_setting_capped(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	char path[] = "/tmp/xf_log_XXXXXX";
	int tmp = mkstemp(path);
	CHECK(tmp >= 0);
	fflush(stderr);
	int saved = dup(2);
	dup2(tmp, 2);
	CHECK(xf(&c, 20000));
	char buf[256] = {0};
	ssize_t n = 0;
	for (int64_t end = test_now_ms() + 2000; test_now_ms() < end && n <= 0; test_sleep_ms(5)) n = pread(tmp, buf, sizeof buf - 1, 0);
	fflush(stderr);
	dup2(saved, 2);
	close(saved);
	close(tmp);
	unlink(path);
	ctx_free(&c);
	CHECK(n > 0 && strstr(buf, "engine: crossfade 12000 ms\n") != NULL);
}

/* a.wav then d.wav (1.5 s) at 1 s: the look at a's last second finds d's
 * fade only 0.75 s (half of it), so d is looked at again there and the fade
 * is that long: no longer than half the incoming track. */
static void test_crossfade_short_next_clamps(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	ref_t a = load_ref(XF "a/a.wav"), d = load_ref(XF "d/d.wav");
	const char *paths[] = {XF "a/a.wav", XF "d/d.wav"};
	const long f = 66150 / 2;
	CHECK(xf(&c, 1000));
	CHECK(play(&c, paths, 2, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(d.frames == 66150);
	CHECK(captured(&c) == (size_t)(XF_LEN + d.frames - f));
	CHECK(range_equals(&c, 0, &a, 0, XF_LEN - f));
	size_t mid = XF_LEN - (size_t)f / 2 - BAND_W / 2;
	CHECK(present(band(&c, mid, 300)) && present(band(&c, mid, 1000)));
	CHECK(output_capture_opens(c.out) == 1 && c.ntracks == 2 && c.count[EV_ERROR] == 0);
	free(a.pcm);
	free(d.pcm);
	ctx_free(&c);
}

/* The a/b pair with a fade of ms, the output gated at the fade's first frame
 * for gate_ms (0: not gated): what was captured, in *frames frames. */
static int32_t *xf_run(uint64_t ms, int gate_ms, size_t *frames) {
	ctx_t c;
	ctx_init(&c, NULL);
	const char *paths[] = {XF "a/a.wav", XF "b/b.wav"};
	CHECK(xf(&c, ms));
	if (gate_ms) output_capture_set_gate(c.out, XF_LEN - ms * 441 / 10);
	CHECK(play(&c, paths, 2, 0));
	if (gate_ms) {
		CHECK(output_capture_wait_blocked(c.out, 2000));
		test_sleep_ms(gate_ms);
		output_capture_release(c.out);
	}
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	int ch;
	const int32_t *p = output_capture_frames(c.out, frames, &ch);
	int32_t *copy = p && ch == 2 ? malloc(*frames * 2 * sizeof *copy) : NULL;
	if (copy) memcpy(copy, p, *frames * 2 * sizeof *copy);
	ctx_free(&c);
	return copy;
}

/* Review Focus 1: the output gated at the fade's start (output_capture_set_gate) for 1.5 s: after release the
 * output equals the run without the gate */
static void test_crossfade_survives_blocked_output(void) {
	size_t n0 = 0, n1 = 0;
	int32_t *free_run = xf_run(1000, 0, &n0), *gated = xf_run(1000, 200, &n1);
	CHECK(free_run && gated && n0 == 2 * XF_LEN - XF_1S && n1 == n0);
	CHECK(free_run && gated && n1 == n0 && memcmp(free_run, gated, n0 * 2 * sizeof *gated) == 0);
	free(free_run);
	free(gated);
}

/* Review Focus 3: shuffle + repeat all, a 3-track queue of different folders: each EV_TRACK index equals the order
 * pq gives; three fades, one per change (count of 2000/300/... band transitions or of EV_TRACKs with the fade) */
static void test_crossfade_shuffle_repeat_all_peek(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	const char *paths[] = {XF "a/a.wav", XF "b/b.wav", FIX "s16_44k_4s.wav"};
	const size_t step = XF_LEN - XF_1S; /* a fade of 1 s: each track starts this much after the one before */
	CHECK(xf(&c, 1000));
	CHECK(cmd(&c, CMD_SET_SHUFFLE, 99, 1));
	CHECK(cmd(&c, CMD_SET_REPEAT, 0, REPEAT_ALL));
	/* Into the queue's second round: its first track again, past the end of
	 * the fade into it (the wrap), before the next change. */
	output_capture_set_gate(c.out, 3 * step + XF_1S + 4096);
	CHECK(play(&c, paths, 3, 0));
	CHECK(wait_queue(&c, 2, 2000));
	playqueue_t q;
	CHECK(engine_queue_copy(c.e, &q, NULL) && q.n == 3 && q.shuffle);
	CHECK(output_capture_wait_blocked(c.out, 2000));
	drain(&c);
	/* Without the three fades the third track would only just have started. */
	CHECK(c.ntracks == 4);
	/* Then the round played out once more with repeat off: five changes. */
	CHECK(cmd(&c, CMD_SET_REPEAT, 0, REPEAT_OFF));
	output_capture_release(c.out);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(c.ntracks == 6);
	bool order = q.n == 3;
	for (int i = 0; order && i < c.ntracks; i++) order = c.tracks[i] == (long)q.order[i % 3];
	CHECK(order);
	CHECK(captured(&c) == 6 * XF_LEN - 5 * XF_1S); /* every change faded, each 1 s */
	CHECK(output_capture_opens(c.out) == 1 && c.count[EV_ERROR] == 0);
	pq_free(&q);
	ctx_free(&c);
}

/* The a/b pair at 2 s: the fade's first frame is b's 0 and a's 2 s (XF2), and
 * it is 2 s long. Commands below are given half a second into it (XF2_GATE),
 * with the writer parked there; once released, the chunk it was in is out
 * whole (XF2_CUT: the chunks of b run from the fade's first frame). */
#define XF2 (XF_LEN / 2)
#define XF2_GATE (XF2 + XF_1S / 2)
#define XF2_CUT (XF2 + (XF2_GATE - XF2) / 4096 * 4096 + 4096)

/* paths (a, b, ...) at 2 s, positions on, the writer parked at XF2_GATE. */
static void xf2_start(ctx_t *c, const char *const *paths, size_t n) {
	ctx_init(c, NULL);
	CHECK(xf(c, 2000));
	CHECK(cmd(c, CMD_POSITION_EVENTS, 0, 1));
	output_capture_set_gate(c->out, XF2_GATE);
	CHECK(play(c, paths, n, 0));
	CHECK(output_capture_wait_blocked(c->out, 2000));
	drain(c);
	CHECK(c->ntracks == 2 && c->tracks[1] == 1); /* in the fade: b is the track playing */
}

/* Review Focus 2: pause 0.5 s into the fade, resume: from then on only 2000 Hz (b), at b's place (EV_TRACK index b,
 * the EV_STATE PAUSED position is b's, < 1 s); no 300 Hz after the resume */
static void test_crossfade_pause_inside_keeps_incoming(void) {
	ctx_t c;
	ref_t b = load_ref(XF "b/b.wav");
	const char *paths[] = {XF "a/a.wav", XF "b/b.wav"};
	const long in_b = XF2_CUT - XF2; /* b's frames heard at the pause */
	engine_event_t ev = {0};
	xf2_start(&c, paths, 2);
	CHECK(cmd(&c, CMD_PAUSE, 0, 0));
	output_capture_release(c.out);
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_PAUSED, 2000, &ev));
	CHECK(captured(&c) == XF2_CUT);
	CHECK(ev.index == 1 && ev.ms == (uint64_t)in_b * 1000 / 44100 && ev.ms < 1000);
	int np = c.npositions;
	CHECK(cmd(&c, CMD_RESUME, 0, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(c.ntracks == 2 && c.tracks[1] == 1 && c.count[EV_ERROR] == 0);
	/* b alone at full gain from its place: as it is (nothing mixed, so not
	 * dithered). */
	CHECK(captured(&c) == (size_t)(XF2_CUT + XF_LEN - in_b));
	CHECK(range_equals(&c, XF2_CUT, &b, in_b, XF_LEN - in_b));
	CHECK(absent(band(&c, XF2_CUT, 300)));
	bool b_place = c.npositions > np;
	for (int i = np; i < c.npositions; i++) b_place = b_place && c.positions[i] >= ev.ms && c.positions[i] <= 4000;
	CHECK(b_place);
	free(b.pcm);
	ctx_free(&c);
}

/* a seek to 2 s inside the fade: b from 2 s, no 300 Hz after; CMD_NEXT inside the fade: the track after b, no 300 Hz */
static void test_crossfade_seek_or_next_inside_ends_it(void) {
	ref_t b = load_ref(XF "b/b.wav"), a2 = load_ref(XF "a/a2.wav");
	ctx_t c;

	const char *pair[] = {XF "a/a.wav", XF "b/b.wav"};
	xf2_start(&c, pair, 2);
	CHECK(cmd(&c, CMD_SEEK, 2000, 0));
	output_capture_release(c.out);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(captured(&c) == XF2_CUT + XF_LEN / 2);
	CHECK(tail_equals(&c, &b, XF_LEN / 2, XF_LEN / 2));
	CHECK(absent(band(&c, XF2_CUT, 300)));
	ctx_free(&c);

	/* a2 after b: another folder from b's, so it would fade but for the cut. */
	const char *three[] = {XF "a/a.wav", XF "b/b.wav", XF "a/a2.wav"};
	xf2_start(&c, three, 3);
	CHECK(cmd(&c, CMD_NEXT, 0, 0));
	output_capture_release(c.out);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(c.ntracks == 3 && c.tracks[2] == 2 && c.count[EV_ERROR] == 0);
	CHECK(captured(&c) == XF2_CUT + XF_LEN);
	CHECK(tail_equals(&c, &a2, 0, XF_LEN));
	CHECK(absent(band(&c, XF2_CUT, 300)));
	ctx_free(&c);

	free(b.pcm);
	free(a2.pcm);
}

/* The a/b pair at 2 s with `edit` (NULL: none) made 0.5 s into the fade: the
 * level of 300 Hz (a) 1.5 s into it, and what was captured in all. */
static double xf2_edit_run(const char *edit, size_t *frames) {
	ctx_t c;
	const char *paths[] = {XF "a/a.wav", XF "b/b.wav"};
	xf2_start(&c, paths, 2);
	if (edit) CHECK(set_dsp(&c, edit));
	output_capture_release(c.out);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	/* b announced again, as the edit made its chain active: not a new track. */
	CHECK(c.tracks[c.ntracks - 1] == 1 && c.count[EV_ERROR] == 0);
	*frames = captured(&c);
	size_t at = XF2 + 3 * XF_1S / 2 - BAND_W / 2;
	double level = band(&c, at, 300);
	CHECK(present(band(&c, at, 2000)));
	ctx_free(&c);
	return level;
}

/* Review Focus 4: an EQ edit (engine_set_dsp, a -6 dB peak at 300 Hz: a cut, as a boost would bring its own
 * automatic headroom to both lanes and leave a's band where it was) 0.5 s into the fade: the fade's 300 Hz band in
 * its second half is quieter than without the edit, and the output length is unchanged (the fade did not restart) */
static void test_crossfade_dsp_edit_reaches_the_lane(void) {
	size_t n0 = 0, n1 = 0;
	double plain = xf2_edit_run(NULL, &n0), cut = xf2_edit_run("peq=1:peak:300:-6:1.00", &n1);
	CHECK(n0 == XF_LEN + XF_LEN / 2 && n1 == n0);
	CHECK(plain > 0.1 && cut > 0 && cut < 0.7 * plain);
}

/* a pause heard before the fade's start (output_capture_set_delay longer than the fade's distance from the pause,
 * as test_pause_after_gapless_switch_resumes_seamlessly does) pauses in a, and the resume replays from there: a's
 * tail, then the fade, as in the run without the pause */
static void test_crossfade_pause_before_start_stays_in_outgoing(void) {
	size_t n0 = 0;
	int32_t *free_run = xf_run(2000, 0, &n0);
	ref_t whole = {.pcm = free_run, .frames = (long)n0, .channels = 2, .rate = 44100};
	ctx_t c;
	ctx_init(&c, NULL);
	const char *paths[] = {XF "a/a.wav", XF "b/b.wav"};
	engine_event_t ev = {0};
	CHECK(xf(&c, 2000));
	CHECK(cmd(&c, CMD_POSITION_EVENTS, 0, 1));
	output_capture_set_delay(c.out, 22050);
	output_capture_set_gate(c.out, XF2 + 2048); /* in the fade's first chunk */
	CHECK(play(&c, paths, 2, 0));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	drain(&c);
	CHECK(c.ntracks == 2 && c.tracks[1] == 1);
	CHECK(cmd(&c, CMD_PAUSE, 0, 0));
	output_capture_release(c.out);
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_PAUSED, 2000, NULL));
	CHECK(wait_for(&c, EV_TRACK, 2000, &ev));
	CHECK(ev.index == 0); /* the track actually paused on */
	CHECK(captured(&c) == XF2 + 4096 - 22050);
	CHECK(cmd(&c, CMD_RESUME, 0, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(c.ntracks == 4 && c.tracks[3] == 1 && c.count[EV_ERROR] == 0);
	/* As the run without the pause: a exact up to the fade, then within the
	 * dither (its rng went on through the fade's chunk that was dropped). */
	CHECK(free_run && n0 == XF_LEN + XF_LEN / 2 && captured(&c) == n0);
	CHECK(range_equals(&c, 0, &whole, 0, XF2));
	CHECK(range_near(&c, 0, &whole, 0, (long)n0));
	free(free_run);
	ctx_free(&c);
}

/* a speed change to 1.5x inside the fade ends it: only 2000 Hz after (and, back at 1x, nothing of a comes back: b
 * played again alone is b as it is) */
static void test_crossfade_speed_change_ends_it(void) {
	ref_t b = load_ref(XF "b/b.wav");
	ctx_t c;
	const char *pair[] = {XF "a/a.wav", XF "b/b.wav"}, *just_b[] = {XF "b/b.wav"};
	xf2_start(&c, pair, 2);
	CHECK(set_dsp(&c, "speed=1.50"));
	output_capture_release(c.out);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	size_t n = captured(&c);
	CHECK(n > XF2_CUT + 4 * BAND_W);
	/* b at 1.5x (its pitch kept), from where the change was heard. */
	CHECK(absent(band(&c, XF2_CUT + 8192, 300)) && present(band(&c, XF2_CUT + 8192, 2000)));
	CHECK(absent(band(&c, n - BAND_W, 300)));
	CHECK(set_dsp(&c, "speed=1.00"));
	CHECK(play(&c, just_b, 1, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(captured(&c) == n + XF_LEN && tail_equals(&c, &b, 0, XF_LEN));
	free(b.pcm);
	ctx_free(&c);
}

/* output_capture_fail_writes during the fade: the error stop as today, no lane left (engine_destroy clean under
 * the leak checker the tests run with; and b played next is b as it is, nothing of a mixed into it) */
static void test_crossfade_write_failure(void) {
	ref_t b = load_ref(XF "b/b.wav");
	ctx_t c;
	const char *pair[] = {XF "a/a.wav", XF "b/b.wav"}, *just_b[] = {XF "b/b.wav"};
	xf2_start(&c, pair, 2);
	output_capture_fail_writes(c.out, true);
	output_capture_release(c.out); /* the write parked goes through; the next fails */
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_STOPPED, 2000, NULL));
	CHECK(c.count[EV_ERROR] == 1 && strcmp(c.last_error, "output write failed") == 0);
	CHECK(captured(&c) == XF2_CUT);
	output_capture_fail_writes(c.out, false);
	CHECK(play(&c, just_b, 1, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(captured(&c) == XF2_CUT + XF_LEN && tail_equals(&c, &b, 0, XF_LEN));
	free(b.pcm);
	ctx_free(&c);
}

/* A sink of its own that keeps every frame, and takes one write short: the
 * first that reaches frame `at`, of which it takes 333 frames. */
typedef struct {
	output_t base;
	int32_t *pcm;
	size_t frames, cap, at;
	bool shorted;
} once_sink_t;

static out_open_t once_open(output_t *o, const out_format_t *f) {
	(void)o;
	(void)f;
	return OUT_OK;
}

static long once_write(output_t *o, const int32_t *p, long n) {
	once_sink_t *k = (once_sink_t *)o;
	if (!k->shorted && k->frames + (size_t)n > k->at) {
		k->shorted = true;
		n = 333;
	}
	if (k->frames + (size_t)n > k->cap) return -1;
	memcpy(k->pcm + k->frames * 2, p, (size_t)n * 2 * sizeof *p);
	k->frames += (size_t)n;
	return n;
}

static long once_delay(output_t *o) {
	(void)o;
	return 0;
}

static void once_nop(output_t *o) {
	(void)o;
}

static const struct output_ops once_ops = {
	.open = once_open, .write = once_write, .delay = once_delay, .drop = once_nop, .drain = once_nop,
	.close = once_nop, .destroy = once_nop};

/* a short write inside the fade (its second chunk) ends it: from what was
 * written on, b alone at full gain, as it is */
static void test_crossfade_short_write_ends_it(void) {
	const size_t at = XF_LEN - XF_1S + 4096, cut = at + 333; /* the fade's second chunk, and what of it was taken */
	once_sink_t k = {.base.ops = &once_ops, .cap = 2 * XF_LEN, .at = at};
	k.pcm = malloc(k.cap * 2 * sizeof *k.pcm);
	ref_t b = load_ref(XF "b/b.wav");
	ctx_t c;
	memset(&c, 0, sizeof c);
	c.position_order_ok = true;
	c.e = engine_create(&k.base, NULL);
	CHECK(k.pcm && c.e);
	const char *paths[] = {XF "a/a.wav", XF "b/b.wav"};
	CHECK(xf(&c, 1000));
	CHECK(play(&c, paths, 2, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(c.ntracks == 2 && c.count[EV_ERROR] == 0 && k.shorted);
	CHECK(k.frames == XF_LEN - XF_1S + XF_LEN);
	const long from = (long)(cut - (XF_LEN - XF_1S)); /* b's frame there */
	CHECK(k.frames == cut + (size_t)(XF_LEN - from) && b.pcm &&
		  memcmp(k.pcm + cut * 2, b.pcm + from * 2, (size_t)(XF_LEN - from) * 2 * sizeof *k.pcm) == 0);
	engine_destroy(c.e);
	free(k.pcm);
	free(b.pcm);
}

/* e (a cut short: it says 4 s) then b at 1 s: the fading lane runs dry inside
 * a chunk, and from its last frame b goes on alone at full gain, with no dip
 * for the rest of that chunk (within the dither: the chunk was mixed). */
static void test_crossfade_lane_ends_early(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	ref_t e = load_ref(XF "e/e.flac"), b = load_ref(XF "b/b.wav");
	const char *paths[] = {XF "e/e.flac", XF "b/b.wav"};
	const long at = XF_LEN - XF_1S, dry = e.frames - at; /* the frames the lane gives */
	CHECK(dry > 4096 && dry < XF_1S - 4096 && dry % 4096 != 0);
	CHECK(xf(&c, 1000));
	CHECK(play(&c, paths, 2, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(c.ntracks == 2 && c.count[EV_ERROR] == 0);
	CHECK(captured(&c) == (size_t)(at + XF_LEN));
	CHECK(range_equals(&c, 0, &e, 0, at));
	CHECK(present(band(&c, (size_t)(at + dry - BAND_W), 300)));
	CHECK(tail_near(&c, &b, dry, XF_LEN - dry));
	free(e.pcm);
	free(b.pcm);
	ctx_free(&c);
}

/* a, f (b's tone cut short: it says 4 s), a2 at 1 s: f, faded into, ends
 * inside the fade; the fade ends with it, and a2 follows as at any end
 * (gapless), as it is, nothing of a mixed into it */
static void test_crossfade_incoming_ends_inside(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	ref_t a = load_ref(XF "a/a.wav"), f = load_ref(XF "f/f.flac"), a2 = load_ref(XF "a/a2.wav");
	const char *paths[] = {XF "a/a.wav", XF "f/f.flac", XF "a/a2.wav"};
	const long at = XF_LEN - XF_1S;
	CHECK(f.frames > 4096 && f.frames < XF_1S - 4096);
	CHECK(xf(&c, 1000));
	CHECK(play(&c, paths, 3, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(c.ntracks == 3 && c.tracks[1] == 1 && c.tracks[2] == 2);
	CHECK(c.count[EV_ERROR] == 0); /* f ends at its cut without an error */
	CHECK(captured(&c) == (size_t)(at + f.frames + XF_LEN));
	CHECK(range_equals(&c, 0, &a, 0, at));
	CHECK(tail_equals(&c, &a2, 0, XF_LEN));
	free(a.pcm);
	free(f.pcm);
	free(a2.pcm);
	ctx_free(&c);
}

/* a, d (1.5 s), b at 1 s: the look at a's last second finds d too short and
 * is due again at d's own fade (0.75 s before a's end); d is removed before
 * then. That shorter look was d's, not b's: the fade into b starts at the
 * first pass after the edit, over what is left of a. */
static void test_crossfade_short_next_forgotten_on_edit(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	ref_t a = load_ref(XF "a/a.wav");
	const char *paths[] = {XF "a/a.wav", XF "d/d.wav", XF "b/b.wav"};
	const size_t look = XF_LEN - XF_1S, cut = look + 4096; /* the chunk read at the look */
	CHECK(xf(&c, 1000));
	output_capture_set_gate(c.out, look + 2048);
	CHECK(play(&c, paths, 3, 0));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	CHECK(cmd_at(&c, CMD_REMOVE, 1, 0));
	output_capture_release(c.out);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(c.ntracks == 2 && c.tracks[1] == 2 && c.count[EV_ERROR] == 0);
	CHECK(captured(&c) == cut + XF_LEN);
	CHECK(range_equals(&c, 0, &a, 0, (long)cut));
	size_t mid = cut + (XF_LEN - cut) / 2 - BAND_W / 2;
	CHECK(present(band(&c, mid, 300)) && present(band(&c, mid, 2000)));
	free(a.pcm);
	ctx_free(&c);
}

static void test_seek_lands_on_frame(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	ref_t ref = load_ref(FIX "s16_48k.wav");
	output_capture_set_gate(c.out, 4096);
	const char *paths[] = {FIX "s16_48k.flac"};
	CHECK(play(&c, paths, 1, 0));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	CHECK(cmd(&c, CMD_SEEK, 500, 0));
	output_capture_release(c.out);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	/* The first chunk, the one parked on the gate, then 500 ms (24000 frames) on. */
	CHECK(captured(&c) == 4096 + 4096 + 24000);
	CHECK(tail_equals(&c, &ref, 24000, 24000));
	free(ref.pcm);
	ctx_free(&c);
}

static void test_all_bad_files_end_queue(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	const char *paths[] = {FIX "garbage.flac", "/nonexistent.flac", FIX "garbage.flac"};
	engine_event_t ev;
	CHECK(play(&c, paths, 3, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 1000, &ev));
	CHECK(ev.state == ENGINE_STOPPED);
	CHECK(c.count[EV_ERROR] == 3);
	CHECK(c.nerrors == 3 && c.errors[0] == 0 && c.errors[1] == 1 && c.errors[2] == 2);
	CHECK(c.count[EV_TRACK] == 0);
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_STOPPED, 1000, NULL));
	CHECK(output_capture_opens(c.out) == 0);
	ctx_free(&c);
}

/* REPEAT_ALL never runs out by itself: the per-pass bound must end it. */
static void test_all_bad_files_end_queue_under_repeat_all(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	const char *paths[] = {FIX "garbage.flac", "/nonexistent.flac", FIX "garbage.flac"};
	CHECK(cmd(&c, CMD_SET_REPEAT, 0, REPEAT_ALL));
	CHECK(play(&c, paths, 3, 1));
	CHECK(wait_for(&c, EV_QUEUE_END, 1000, NULL));
	CHECK(c.count[EV_ERROR] == 3);
	CHECK(c.nerrors == 3 && c.errors[0] == 1 && c.errors[1] == 2 && c.errors[2] == 0);
	ctx_free(&c);
}

/* More errors than the event queue holds, with nobody draining: the excess is
 * coalesced, nothing is lost, and the queue end and final state still arrive. */
static void test_error_flood_keeps_final_events(void) {
	enum { N = 600 };
	ctx_t c;
	ctx_init(&c, NULL);
	static const char *paths[N];
	for (int i = 0; i < N; i++) paths[i] = i % 2 ? "/nonexistent.flac" : FIX "garbage.flac";
	CHECK(play(&c, paths, N, 0));
	struct pollfd p = {.fd = engine_event_fd(c.e), .events = POLLIN};
	CHECK(poll(&p, 1, 60000) == 1);
	test_sleep_ms(300); /* let the engine run through the queue with nobody draining */
	/* Free one slot, then cause one more event: it must wait behind the held
	 * ones rather than overtake them through the freed slot. */
	engine_event_t one;
	CHECK(engine_poll_event(c.e, &one));
	record(&c, &one);
	CHECK(cmd(&c, CMD_STOP, 0, 0));
	/* Two queue requests (the play's EV_QUEUE is held already): only the
	 * latest EV_QUEUE is kept, and it is delivered. */
	CHECK(cmd_at(&c, CMD_MOVE, 0, 1));
	CHECK(cmd_at(&c, CMD_REMOVE, 0, 0));
	test_sleep_ms(100);
	CHECK(wait_for(&c, EV_QUEUE_END, 2000, NULL));
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_STOPPED, 1000, NULL));
	drain(&c);
	CHECK(c.error_total == N);
	CHECK(c.coalesced >= 1);
	CHECK(c.states_before_end == 0);
	CHECK(c.last[0] == EV_QUEUE_END && c.last[1] == EV_STATE && c.last_state[1] == ENGINE_STOPPED);
	CHECK(c.queue_seq == 3);
	playqueue_t q;
	uint64_t seq = 0;
	CHECK(engine_queue_copy(c.e, &q, &seq));
	CHECK(seq == 3 && q.n == N - 1 && q.order[0] == 0 && q.order[1] == 2);
	pq_free(&q);

	/* Events flow normally afterwards. */
	const char *ok[] = {FIX "s16_48k.flac"};
	CHECK(play(&c, ok, 1, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(captured(&c) == 48000);
	ctx_free(&c);
}

/* EV_QUEUE_END says whether the queue drained (its last track played to its
 * end) or was ended another way: a Next on the last track, playing or paused,
 * or files that would not open. */
static void test_queue_end_tells_drain_from_skip(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	const char *one[] = {FIX "s16_48k.flac"};
	engine_event_t ev;
	CHECK(play(&c, one, 1, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, &ev));
	CHECK(ev.played_out && ev.index == 0);

	const char *two[] = {FIX "s16_48k.flac", FIX "s24_44k.flac"};
	CHECK(play(&c, two, 2, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, &ev));
	CHECK(ev.played_out && ev.index == 1);

	/* Next on the last track while playing. */
	output_capture_set_gate(c.out, 4096);
	CHECK(play(&c, one, 1, 0));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	CHECK(cmd(&c, CMD_NEXT, 0, 0));
	output_capture_release(c.out);
	CHECK(wait_for(&c, EV_QUEUE_END, 2000, &ev));
	CHECK(!ev.played_out && ev.index == 0);
	ctx_free(&c);

	/* Next on the last track while paused. */
	ctx_init(&c, NULL);
	CHECK(restore(&c, two, 2, 1, 500));
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_PAUSED, 2000, NULL));
	CHECK(cmd(&c, CMD_NEXT, 0, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 2000, &ev));
	CHECK(!ev.played_out && ev.index == 1);

	/* Nothing would open. */
	const char *bad[] = {FIX "garbage.flac", "/nonexistent.flac"};
	CHECK(play(&c, bad, 2, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 2000, &ev));
	CHECK(!ev.played_out);
	ctx_free(&c);
}

static void test_truncated_track_then_next_plays(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	ref_t ref = load_ref(FIX "s16_48k.wav");
	const char *paths[] = {FIX "truncated.flac", FIX "s16_48k.flac"};
	CHECK(play(&c, paths, 2, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(c.count[EV_ERROR] == 0);
	CHECK(c.count[EV_TRACK] == 2 && c.tracks[0] == 0 && c.tracks[1] == 1);
	CHECK(tail_equals(&c, &ref, 0, 48000));
	free(ref.pcm);
	ctx_free(&c);
}

static void test_command_flood_settles(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	const char *paths[] = {FIX "album_1.flac", FIX "album_2.flac", FIX "album_3.flac"};
	CHECK(play(&c, paths, 3, 0));
	CHECK(wait_for(&c, EV_TRACK, 2000, NULL));
	int accepted = 0;
	for (int i = 0; i < 1000; i++) accepted += cmd(&c, CMD_NEXT, 0, 0);
	CHECK(accepted > 0);
	/* The queue may still be full: retry the stop against a deadline. */
	int64_t deadline = test_now_ms() + 1000;
	bool stopped = false;
	while (!(stopped = cmd(&c, CMD_STOP, 0, 0)) && test_now_ms() < deadline) drain(&c);
	CHECK(stopped);
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_STOPPED, 1000, NULL));
	ctx_free(&c);
}

static void test_prev_goes_back_when_under_3s(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	output_capture_set_gate(c.out, 4096);
	const char *paths[] = {FIX "s16_48k.flac", FIX "s24_44k.flac"};
	engine_event_t ev;
	CHECK(play(&c, paths, 2, 1));
	CHECK(wait_for(&c, EV_TRACK, 2000, &ev) && ev.index == 1);
	CHECK(output_capture_wait_blocked(c.out, 2000));
	CHECK(cmd(&c, CMD_PREV, 0, 0));
	output_capture_release(c.out);
	CHECK(wait_for(&c, EV_TRACK, 2000, &ev));
	CHECK(ev.index == 0);
	ctx_free(&c);
}

static void test_prev_restarts_when_over_3s(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	output_capture_set_gate(c.out, 44100 * 32 / 10);
	const char *paths[] = {FIX "s16_48k.flac", FIX "s16_44k_4s.wav"};
	engine_event_t ev;
	CHECK(play(&c, paths, 2, 1));
	CHECK(wait_for(&c, EV_TRACK, 2000, &ev) && ev.index == 1);
	CHECK(output_capture_wait_blocked(c.out, 2000));
	CHECK(cmd(&c, CMD_PREV, 0, 0));
	output_capture_release(c.out);
	CHECK(wait_for(&c, EV_TRACK, 2000, &ev));
	CHECK(ev.index == 1);
	ctx_free(&c);
}

/* value 1 (a swipe back): the track before however far this one has played, never a restart. */
static void test_prev_always_goes_back_over_3s(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	output_capture_set_gate(c.out, 44100 * 32 / 10);
	const char *paths[] = {FIX "s16_48k.flac", FIX "s16_44k_4s.wav"};
	engine_event_t ev;
	CHECK(play(&c, paths, 2, 1));
	CHECK(wait_for(&c, EV_TRACK, 2000, &ev) && ev.index == 1);
	CHECK(output_capture_wait_blocked(c.out, 2000));
	CHECK(cmd(&c, CMD_PREV, 0, 1));
	output_capture_release(c.out);
	CHECK(wait_for(&c, EV_TRACK, 2000, &ev));
	CHECK(ev.index == 0);
	ctx_free(&c);
}

static void test_open_failure_falls_back_to_16bit(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	ref_t ref = load_ref(FIX "s24_44k.wav");
	output_capture_reject_bits(c.out, 24);
	const char *paths[] = {FIX "s24_44k.flac"};
	CHECK(play(&c, paths, 1, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(output_capture_opens(c.out) == 1);
	if (output_capture_opens(c.out) == 1) CHECK(output_capture_format(c.out, 0).container_bits == 16);
	CHECK(captured(&c) == 57330);
	/* Dithered to the 16 bits opened, not truncated: on the 16-bit grid, within a step of the source. */
	size_t got;
	int ch;
	const int32_t *p = output_capture_frames(c.out, &got, &ch);
	long off_grid = 0, beyond = 0;
	for (size_t i = 0; p && got == 57330 && i < 2 * got; i++) {
		int64_t d = (int64_t)p[i] - ref.pcm[i];
		off_grid += (p[i] & 0xffff) != 0;
		beyond += d <= -131072 || d >= 131072;
	}
	CHECK(p && off_grid == 0 && beyond == 0);
	drain(&c);
	CHECK(c.ntracks >= 1 && !c.track_bp[c.ntracks - 1] && c.track_depth[c.ntracks - 1] == 16);
	CHECK(c.count[EV_ERROR] == 0);
	free(ref.pcm);
	ctx_free(&c);
}

/* Refuses `rate` and every multiple the engine tries in its place. */
static void reject_rate_and_multiples(output_t *o, uint32_t rate) {
	static const uint32_t f[] = {1, 2, 3, 4, 6};
	for (size_t i = 0; i < sizeof f / sizeof *f; i++) output_capture_reject_rate(o, rate * f[i]);
}

/* A refused format (after the 24-bit to 16-bit retry, and at every multiple
 * of the rate) is reported and the track skipped; the next one plays. The
 * sink refuses 44.1 kHz and its multiples, which only track 0 uses. */
static void test_format_refusal_skips_to_next(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	reject_rate_and_multiples(c.out, 44100);
	const char *paths[] = {FIX "s24_44k.flac", FIX "s16_48k.flac"};
	CHECK(play(&c, paths, 2, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	drain(&c);
	CHECK(c.count[EV_ERROR] == 1);
	CHECK(c.nerrors == 1 && c.errors[0] == 0);
	CHECK(strcmp(c.last_error, "output refused 24-bit and 16-bit") == 0);
	CHECK(c.ntracks == 2 && c.tracks[0] == 0 && c.tracks[1] == 1);
	CHECK(output_capture_opens(c.out) == 1);
	CHECK(captured(&c) == 48000);
	ctx_free(&c);
}

/* The 16-bit source never tried 24 bits, so the message names only 16. */
static void test_format_refusal_message_for_16bit_source(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	reject_rate_and_multiples(c.out, 48000);
	const char *paths[] = {FIX "s16_48k.flac"};
	CHECK(play(&c, paths, 1, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	drain(&c);
	CHECK(c.count[EV_ERROR] == 1);
	CHECK(strcmp(c.last_error, "output refused 16-bit") == 0);
	ctx_free(&c);
}

/* The device itself failing to open stops the engine at once. */
static void test_device_failure_stops(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	output_capture_fail_device(c.out, true);
	const char *paths[] = {FIX "s16_48k.flac", FIX "s16_48k.flac"};
	CHECK(play(&c, paths, 2, 0));
	CHECK(wait_for(&c, EV_ERROR, 2000, NULL));
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_STOPPED, 2000, NULL));
	drain(&c);
	CHECK(c.count[EV_ERROR] == 1);
	CHECK(c.count[EV_QUEUE_END] == 0);
	CHECK(c.ntracks == 1 && c.tracks[0] == 0);
	CHECK(output_capture_opens(c.out) == 0);
	ctx_free(&c);
}

/* Every track refused: the third consecutive failure stops the engine. */
static void test_three_consecutive_output_failures_stop(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	output_capture_reject_bits(c.out, 24);
	output_capture_reject_bits(c.out, 16);
	const char *paths[] = {FIX "s16_48k.flac", FIX "s16_48k.flac", FIX "s16_48k.flac", FIX "s16_48k.flac"};
	engine_event_t ev;
	CHECK(play(&c, paths, 4, 0));
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_STOPPED, 2000, &ev));
	CHECK(ev.index == 2);
	drain(&c);
	CHECK(c.count[EV_ERROR] == 3);
	CHECK(c.nerrors == 3 && c.errors[0] == 0 && c.errors[1] == 1 && c.errors[2] == 2);
	CHECK(c.count[EV_QUEUE_END] == 0);
	CHECK(c.ntracks == 3);
	CHECK(output_capture_opens(c.out) == 0);
	ctx_free(&c);
}

/* An error stop after a restore (the device cannot be opened): the EV_ERROR
 * and the STOPPED after it still carry the track and the restored position,
 * so the app can save the place and go back to it. */
static void test_device_failure_stop_keeps_position(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	output_capture_fail_device(c.out, true);
	const char *paths[] = {FIX "s16_48k.flac", FIX "s16_44k_4s.wav"};
	engine_event_t ev;
	CHECK(restore(&c, paths, 2, 1, 1500));
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_PAUSED, 2000, NULL));
	CHECK(cmd(&c, CMD_RESUME, 0, 0));
	CHECK(wait_for(&c, EV_ERROR, 2000, &ev));
	CHECK(ev.index == 1 && ev.ms == 1500);
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_STOPPED, 2000, &ev));
	CHECK(ev.index == 1 && ev.ms == 1500);
	drain(&c);
	CHECK(c.count[EV_QUEUE_END] == 0);
	ctx_free(&c);
}

/* A write that fails mid-track: the STOPPED carries what was heard (written
 * less the device's queue), not 0. */
static void test_write_failure_stop_keeps_heard_position(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	output_capture_set_delay(c.out, 4800);
	output_capture_set_gate(c.out, 24000);
	const char *paths[] = {FIX "s16_44k_4s.wav"};
	engine_event_t ev;
	CHECK(play(&c, paths, 1, 0));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	output_capture_fail_writes(c.out, true);
	output_capture_release(c.out);
	engine_event_t err;
	CHECK(wait_for(&c, EV_ERROR, 2000, &err));
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_STOPPED, 2000, &ev));
	/* The stop dropped the device's queue: what is left is what was heard. */
	size_t heard = captured(&c);
	uint64_t heard_ms = (uint64_t)heard * 1000 / 44100;
	CHECK(heard >= 24000 - 4800);
	CHECK(err.index == 0 && err.ms == heard_ms);
	CHECK(ev.index == 0 && ev.ms == heard_ms);
	ctx_free(&c);
}

/* Writes a copy of aac_44k.m4a whose access units [first, first + n) are all
 * 0xff to a new temporary .m4a, named in path (at least 32 bytes). */
static bool write_corrupt_aac(char *path, uint32_t first, uint32_t n) {
	static uint8_t file[1 << 20], au[8192];
	FILE *src = fopen(FIX "aac_44k.m4a", "rb");
	if (!src) return false;
	size_t size = fread(file, 1, sizeof file, src);
	rewind(src);
	char err[128];
	mp4_t *m = mp4_open(src, err, sizeof err);
	bool ok = m != NULL;
	for (uint32_t i = first; ok && i < first + n; i++) {
		size_t len = 0;
		ok = mp4_read_sample(m, i, au, sizeof au, &len) && len >= 16;
		uint8_t *at = NULL;
		for (size_t k = 0; ok && !at && k + len <= size; k++)
			if (memcmp(file + k, au, len) == 0) at = file + k;
		if (at) memset(at, 0xff, len);
		ok = ok && at;
	}
	mp4_close(m);
	fclose(src);
	strcpy(path, "/tmp/r1corruptXXXXXX.m4a");
	int fd = ok ? mkstemps(path, 4) : -1;
	if (fd < 0) return false;
	ok = write(fd, file, size) == (ssize_t)size;
	close(fd);
	return ok;
}

/* A track that fails mid-way (a run of undecodable frames, as a read error
 * would): its EV_ERROR carries the position reached, which is what was heard,
 * and the queue then ends. */
static void test_read_error_reports_position(void) {
	char path[32];
	CHECK(write_corrupt_aac(path, 40, 12));
	ctx_t c;
	ctx_init(&c, NULL);
	const char *paths[] = {path};
	engine_event_t ev;
	CHECK(play(&c, paths, 1, 0));
	CHECK(wait_for(&c, EV_ERROR, 5000, &ev));
	engine_event_t end;
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, &end));
	uint64_t heard_ms = (uint64_t)captured(&c) * 1000 / 44100;
	CHECK(ev.index == 0 && ev.ms == heard_ms);
	CHECK(ev.ms > 500 && ev.ms < 1500);
	CHECK(!end.played_out); /* a read error is not its end */
	ctx_free(&c);
	unlink(path);
}

/* REPEAT_ONE, a read error, and the file gone by the time the engine reopens
 * it (a pulled card): the reopen's EV_ERROR (same index, 0 ms) must not
 * replace the place the read error reported. */
static void test_repeat_one_read_error_keeps_saved_place(void) {
	char path[32];
	CHECK(write_corrupt_aac(path, 40, 12));
	ctx_t c;
	ctx_init(&c, NULL);
	output_capture_set_gate(c.out, 4096);
	CHECK(cmd(&c, CMD_SET_REPEAT, 0, REPEAT_ONE));
	const char *paths[] = {path};
	playpoint_t p;
	playpoint_init(&p);
	CHECK(play(&c, paths, 1, 0));
	playpoint_start(&p, 0, 0);
	CHECK(output_capture_wait_blocked(c.out, 2000));
	unlink(path); /* the open decoder still reads it; a reopen fails */
	output_capture_release(c.out);
	uint64_t first_ms = 0;
	int errors = 0;
	bool ended = false;
	int64_t deadline = test_now_ms() + 5000;
	while (!ended && test_now_ms() < deadline) {
		engine_event_t ev;
		while (engine_poll_event(c.e, &ev)) {
			record(&c, &ev);
			playpoint_event(&p, &ev);
			if (ev.type == EV_ERROR && errors++ == 0) first_ms = ev.ms;
			ended |= ev.type == EV_QUEUE_END;
		}
		if (!ended) test_sleep_ms(5);
	}
	CHECK(ended && errors == 2);
	CHECK(first_ms > 500);
	CHECK(p.index == 0 && p.pos_ms == first_ms && p.resumable);
	ctx_free(&c);
}

/* Only more than two channels is refused, and before the output is touched. */
static void test_multichannel_rejected_and_skipped(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	const char *paths[] = {FIX "six_ch_48k.wav", FIX "s16_48k.flac"};
	CHECK(play(&c, paths, 2, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	drain(&c);
	CHECK(c.count[EV_ERROR] == 1);
	CHECK(c.nerrors == 1 && c.errors[0] == 0);
	CHECK(strstr(c.last_error, "6 channels") != NULL);
	CHECK(c.ntracks == 1 && c.tracks[0] == 1);
	CHECK(captured(&c) == 48000);
	ctx_free(&c);
}

/* A bad track under REPEAT_ONE must not retry itself. */
static void test_repeat_one_bad_track_does_not_retry(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	CHECK(cmd(&c, CMD_SET_REPEAT, 0, REPEAT_ONE));
	const char *paths[] = {FIX "garbage.flac", FIX "s16_48k.flac"};
	CHECK(play(&c, paths, 2, 0));
	engine_event_t ev;
	bool got = false;
	while (!got && wait_for(&c, EV_TRACK, 3000, &ev)) got = ev.index == 1;
	CHECK(got);
	CHECK(c.count[EV_ERROR] == 1);
	CHECK(c.nerrors == 1 && c.errors[0] == 0);
	CHECK(cmd(&c, CMD_STOP, 0, 0));
	ctx_free(&c);
}

static void test_position_events_only_when_enabled(void) {
	ctx_t c;
	engine_config_t cfg = {.pause_close_ms = 5000, .position_event_ms = 100};
	ctx_init(&c, &cfg);
	const char *paths[] = {FIX "s16_44k_4s.wav"};
	CHECK(play(&c, paths, 1, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(c.count[EV_POSITION] == 0); /* off by default */

	/* Gate a second in, so the test drains while the engine is mid-track. */
	output_capture_set_gate(c.out, captured(&c) + 44100);
	CHECK(cmd(&c, CMD_POSITION_EVENTS, 0, 1));
	CHECK(play(&c, paths, 1, 0));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	drain(&c);
	output_capture_release(c.out);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(c.count[EV_POSITION] >= 2);
	CHECK(c.position_order_ok);
	for (int i = 0; i < c.npositions; i++) CHECK(c.positions[i] <= 4000);

	int before = c.count[EV_POSITION];
	CHECK(cmd(&c, CMD_POSITION_EVENTS, 0, 0));
	CHECK(play(&c, paths, 1, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(c.count[EV_POSITION] == before);
	ctx_free(&c);
}

/* The events a device queue of DELAY frames gives, worked out pass by pass as
 * if the queue were asked after every write; and the queue is asked for few of
 * those passes, only once what has been written can have reached the next
 * event. */
static void test_position_events_ask_the_queue_only_when_due(void) {
	enum { PASS = 1024, TOTAL = 176400, DELAY = 8820, EVERY = 1000 };
	ctx_t c;
	engine_config_t cfg = {.pause_close_ms = 5000, .position_event_ms = EVERY, .pass_frames = PASS};
	setenv("R1_NO_PACE", "1", 1); /* the pacing asks before each pass (engine_pace): not what is counted here */
	ctx_init(&c, &cfg);
	unsetenv("R1_NO_PACE");
	output_capture_set_delay(c.out, DELAY);
	CHECK(cmd(&c, CMD_POSITION_EVENTS, 0, 1));
	const char *paths[] = {FIX "s16_44k_4s.wav"};
	/* One pass at a time, the events taken after each: at most one EV_POSITION
	 * waits in the queue (emit), so an unpaced engine ahead of a reader the
	 * machine's load holds back would skip one, and every one is counted here. */
	size_t gate = PASS;
	output_capture_set_gate(c.out, gate);
	CHECK(play(&c, paths, 1, 0));
	bool stepped = true;
	while (stepped && gate < TOTAL) {
		/* parked on the limit just set: its blocked count goes on showing the
		 * last one until the writer wakes */
		int64_t deadline = test_now_ms() + 2000;
		while ((captured(&c) < gate || !output_capture_wait_blocked(c.out, 10)) && test_now_ms() < deadline) {}
		stepped = captured(&c) == gate;
		drain(&c);
		gate += PASS;
		output_capture_set_gate(c.out, gate);
	}
	CHECK(stepped);
	output_capture_release(c.out);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	uint64_t want[16], next = 0;
	int nwant = 0;
	for (long w = PASS, passes = TOTAL / PASS + 1; passes > 0; passes--, w = w + PASS > TOTAL ? TOTAL : w + PASS) {
		long played = w < DELAY ? 0 : w - DELAY;
		uint64_t ms = (uint64_t)played * 1000 / 44100;
		if (ms >= next && nwant < 16) want[nwant++] = ms, next = ms + EVERY;
	}
	CHECK(c.npositions == nwant);
	for (int i = 0; i < nwant && i < c.npositions; i++) CHECK(c.positions[i] == want[i]);
	/* Of TOTAL / PASS passes, 173: a tenth is 200 ms of each 1000 between events. */
	int calls = output_capture_delay_calls(c.out);
	if (calls >= 80) fprintf(stderr, "%d queries of the queue\n", calls);
	CHECK(calls < 80);
	ctx_free(&c);
}

/* --- upsampling ----------------------------------------------------------- */

/* What the engine must produce for a refused rate: the whole reference run
 * through one resampler, flushed at the end. The engine dithers upsampled
 * output to the container, so it is compared within 2 LSB (range_near). */
static ref_t upsampled_ref(const char *name, int factor) {
	ref_t src = load_ref(name), r = {0};
	resampler_t *rs = resampler_create(factor, 2);
	if (!src.pcm || src.channels != 2 || !rs) {
		free(src.pcm);
		resampler_destroy(rs);
		return r;
	}
	r.channels = 2;
	r.pcm = malloc((size_t)src.frames * (size_t)factor * 2 * sizeof(int32_t));
	long cap = src.frames * factor;
	long w = resampler_process(rs, src.pcm, src.frames, r.pcm, cap);
	w += resampler_flush(rs, r.pcm + w * 2, cap - w);
	r.frames = w;
	resampler_destroy(rs);
	free(src.pcm);
	return r;
}

/* The sink refuses 22050 Hz, like the R1: the engine opens at 44100 and
 * writes exactly twice the source's frames, one uninterrupted resampler
 * run (dithered). Times stay in source time. */
static void test_engine_upsamples_refused_rate(void) {
	ctx_t c;
	engine_config_t cfg = {.pause_close_ms = 5000, .position_event_ms = 100};
	ctx_init(&c, &cfg);
	ref_t up = upsampled_ref(FIX "s16_22k.wav", 2);
	output_capture_reject_rate(c.out, 22050);
	CHECK(cmd(&c, CMD_POSITION_EVENTS, 0, 1));
	const char *paths[] = {FIX "s16_22k.flac"};
	engine_event_t ev;
	CHECK(play(&c, paths, 1, 0));
	CHECK(wait_for(&c, EV_TRACK, 2000, &ev));
	CHECK(ev.duration_ms == 2000 && ev.format.rate == 22050);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	drain(&c);
	CHECK(c.count[EV_ERROR] == 0);
	CHECK(output_capture_opens(c.out) == 1);
	if (output_capture_opens(c.out) == 1) {
		out_format_t f = output_capture_format(c.out, 0);
		CHECK(f.rate == 44100 && f.channels == 2 && f.container_bits == 16);
	}
	CHECK(up.frames == 2 * 44100);
	CHECK(captured(&c) == 2 * 44100);
	CHECK(tail_near(&c, &up, 0, up.frames));
	CHECK(c.npositions >= 2 && c.position_order_ok);
	for (int i = 0; i < c.npositions; i++) CHECK(c.positions[i] <= 2000);
	CHECK(c.npositions && c.positions[c.npositions - 1] >= 1500);
	free(up.pcm);
	ctx_free(&c);
}

/* The factor is the smallest that opens: 22050 and 44100 refused -> x3. */
static void test_engine_upsample_picks_smallest_accepted_factor(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	ref_t up = upsampled_ref(FIX "s16_22k.wav", 3);
	output_capture_reject_rate(c.out, 22050);
	output_capture_reject_rate(c.out, 44100);
	const char *paths[] = {FIX "s16_22k.flac"};
	CHECK(play(&c, paths, 1, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(output_capture_opens(c.out) == 1);
	if (output_capture_opens(c.out) == 1) CHECK(output_capture_format(c.out, 0).rate == 66150);
	CHECK(captured(&c) == 3 * 44100);
	CHECK(tail_near(&c, &up, 0, up.frames));
	free(up.pcm);
	ctx_free(&c);
}

/* Pause while upsampling, with a device queue that is not a whole number of
 * source frames (so the paused point falls inside one), long enough for the
 * output to close; the resume reopens and the result is an uninterrupted
 * run, within the dither. */
static void test_engine_upsample_pause_resume_is_seamless(void) {
	ctx_t c;
	engine_config_t cfg = {.pause_close_ms = 50, .position_event_ms = 1000};
	ctx_init(&c, &cfg);
	ref_t up = upsampled_ref(FIX "s16_22k.wav", 2);
	output_capture_reject_rate(c.out, 22050);
	output_capture_set_delay(c.out, 3001);
	output_capture_set_gate(c.out, 20000);
	const char *paths[] = {FIX "s16_22k.flac"};
	CHECK(play(&c, paths, 1, 0));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	CHECK(cmd(&c, CMD_PAUSE, 0, 0));
	output_capture_release(c.out);
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_PAUSED, 2000, NULL));
	size_t heard = captured(&c);
	CHECK(heard > 20000 - 3001 && heard % 2 == 1); /* mid source frame */
	test_sleep_ms(120);
	CHECK(output_capture_closes(c.out) >= 1);
	CHECK(cmd(&c, CMD_RESUME, 0, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(output_capture_opens(c.out) == 2);
	CHECK(captured(&c) == (size_t)up.frames);
	CHECK(tail_near(&c, &up, 0, up.frames));
	free(up.pcm);
	ctx_free(&c);
}

/* Two chapters at 22050 Hz play gapless through one open: the filter history
 * carries across the join, so the result is the whole book upsampled (dithered). */
static void test_engine_upsample_gapless_join(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	ref_t up = upsampled_ref(FIX "book_whole.wav", 2);
	output_capture_reject_rate(c.out, 22050);
	const char *paths[] = {FIX "book_1.flac", FIX "book_2.flac"};
	CHECK(play(&c, paths, 2, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	drain(&c);
	CHECK(c.ntracks == 2 && c.tracks[0] == 0 && c.tracks[1] == 1);
	CHECK(output_capture_opens(c.out) == 1);
	CHECK(up.frames == 2 * 3 * 22050);
	CHECK(captured(&c) == (size_t)up.frames);
	CHECK(tail_near(&c, &up, 0, up.frames));
	free(up.pcm);
	ctx_free(&c);
}

/* Pause just after the gapless switch, with the device still holding the end
 * of chapter 1 (and the paused point inside a source frame): it pauses in
 * chapter 1 and resumes seamlessly. */
static void test_engine_upsample_pause_after_gapless_switch(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	ref_t up = upsampled_ref(FIX "book_whole.wav", 2);
	output_capture_reject_rate(c.out, 22050);
	output_capture_set_delay(c.out, 22051);
	output_capture_set_gate(c.out, 2 * 30011 + 4096);
	const char *paths[] = {FIX "book_1.flac", FIX "book_2.flac"};
	engine_event_t ev;
	CHECK(play(&c, paths, 2, 0));
	CHECK(output_capture_wait_blocked(c.out, 2000)); /* in chapter 2's first chunk */
	drain(&c);
	CHECK(cmd(&c, CMD_PAUSE, 0, 0));
	output_capture_release(c.out);
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_PAUSED, 2000, NULL));
	CHECK(wait_for(&c, EV_TRACK, 2000, &ev));
	CHECK(ev.index == 0);
	CHECK(captured(&c) < 2 * 30011 && captured(&c) % 2 == 1);
	/* EV_TRACK ms is source time: where chapter 1 was paused. */
	CHECK(ev.ms == (uint64_t)(captured(&c) / 2) * 1000 / 22050);
	CHECK(cmd(&c, CMD_RESUME, 0, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(captured(&c) == (size_t)up.frames);
	CHECK(tail_near(&c, &up, 0, up.frames));
	free(up.pcm);
	ctx_free(&c);
}

/* A seek while upsampling lands on the source frame: from there the output
 * is the uninterrupted run's, within the dither. */
static void test_engine_upsample_seek_lands_on_frame(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	ref_t up = upsampled_ref(FIX "s16_22k.wav", 2);
	output_capture_reject_rate(c.out, 22050);
	output_capture_set_gate(c.out, 4096);
	const char *paths[] = {FIX "s16_22k.flac"};
	CHECK(play(&c, paths, 1, 0));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	CHECK(cmd(&c, CMD_SEEK, 500, 0));
	output_capture_release(c.out);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	/* The first chunk's output (4096 frames less the held 24, doubled), then
	 * from 500 ms (11025 source frames) on. */
	CHECK(captured(&c) == 2 * (4096 - RESAMPLER_LOOKAHEAD) + 2 * (44100 - 11025));
	CHECK(tail_near(&c, &up, 2 * 11025, 2 * (44100 - 11025)));
	free(up.pcm);
	ctx_free(&c);
}

/* A 22050 Hz track then a 44100 Hz one: both end up at 44100 Hz but at
 * different factors, so the first is flushed and the output reopened. */
static void test_engine_upsample_then_native_reopens(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	ref_t up = upsampled_ref(FIX "s16_22k.wav", 2), native = load_ref(FIX "s16_44k_4s.wav");
	output_capture_reject_rate(c.out, 22050);
	const char *paths[] = {FIX "s16_22k.flac", FIX "s16_44k_4s.wav"};
	CHECK(play(&c, paths, 2, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(output_capture_opens(c.out) == 2);
	CHECK(captured(&c) == (size_t)(up.frames + native.frames));
	CHECK(tail_equals(&c, &native, 0, native.frames));
	CHECK(range_near(&c, 0, &up, 0, up.frames));
	free(up.pcm);
	free(native.pcm);
	ctx_free(&c);
}

/* --- restoring a session -------------------------------------------------- */

/* Restored paused at 500 ms: EV_TRACK (ms = the position) then PAUSED, and the
 * output is never opened until the resume, which plays on from frame 24000. */
static void test_restore_paused_without_output(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	ref_t ref = load_ref(FIX "s16_48k.wav");
	const char *paths[] = {FIX "s16_48k.flac"};
	engine_event_t ev;
	CHECK(restore(&c, paths, 1, 0, 500));
	CHECK(wait_for(&c, EV_TRACK, 2000, &ev));
	CHECK(ev.index == 0 && ev.ms == 500 && ev.duration_ms == 1000 && ev.state == ENGINE_PAUSED);
	CHECK(wait_for(&c, EV_STATE, 2000, &ev));
	CHECK(ev.state == ENGINE_PAUSED && ev.index == 0 && ev.ms == 500);
	test_sleep_ms(50);
	drain(&c);
	CHECK(output_capture_opens(c.out) == 0);
	CHECK(captured(&c) == 0);
	CHECK(c.count[EV_ERROR] == 0);
	CHECK(cmd(&c, CMD_RESUME, 0, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(output_capture_opens(c.out) == 1);
	CHECK(captured(&c) == 24000);
	CHECK(tail_equals(&c, &ref, 24000, 24000));
	free(ref.pcm);
	ctx_free(&c);
}

/* A missing or unreadable track at the index: EV_ERROR, then the next track,
 * which starts at 0 (the position was the failed track's); still paused, the
 * output untouched. An out-of-range index starts at 0, as engine_play does. A
 * queue of nothing but bad tracks ends, STOPPED. */
static void test_restore_bad_index_errors_like_play(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	const char *paths[] = {"/nonexistent.flac", FIX "garbage.flac", FIX "s16_48k.flac"};
	engine_event_t ev;
	CHECK(restore(&c, paths, 3, 0, 500));
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_PAUSED, 2000, &ev));
	CHECK(ev.index == 2);
	CHECK(c.nerrors == 2 && c.errors[0] == 0 && c.errors[1] == 1);
	CHECK(c.ntracks == 1 && c.tracks[0] == 2);
	CHECK(c.count[EV_QUEUE_END] == 0);
	test_sleep_ms(50);
	drain(&c);
	CHECK(output_capture_opens(c.out) == 0);
	CHECK(cmd(&c, CMD_RESUME, 0, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(captured(&c) == 48000);

	/* Out of range: clamped to 0, like engine_play. */
	ctx_t d;
	ctx_init(&d, NULL);
	const char *one[] = {FIX "s16_48k.flac", FIX "s24_44k.flac"};
	CHECK(restore(&d, one, 2, 7, 0));
	CHECK(wait_for(&d, EV_TRACK, 2000, &ev));
	CHECK(ev.index == 0 && ev.ms == 0);
	CHECK(wait_for_state(&d, EV_STATE, ENGINE_PAUSED, 2000, NULL));
	CHECK(output_capture_opens(d.out) == 0);
	ctx_free(&d);

	/* All bad: the queue ends, as engine_play's does. */
	ctx_t b;
	ctx_init(&b, NULL);
	const char *bad[] = {FIX "garbage.flac", "/nonexistent.flac"};
	CHECK(restore(&b, bad, 2, 0, 500));
	CHECK(wait_for(&b, EV_QUEUE_END, 2000, &ev));
	CHECK(ev.state == ENGINE_STOPPED);
	CHECK(wait_for_state(&b, EV_STATE, ENGINE_STOPPED, 1000, NULL));
	drain(&b);
	CHECK(b.nerrors == 2 && b.errors[0] == 0 && b.errors[1] == 1);
	CHECK(b.count[EV_TRACK] == 0);
	CHECK(output_capture_opens(b.out) == 0);
	ctx_free(&b);
	ctx_free(&c);
}

/* A 22050 Hz source on a sink that refuses it: the factor is only chosen when
 * the resume opens the output, and the output from there equals the
 * uninterrupted upsampled run from source frame 11025 on, within the dither. */
static void test_restore_upsampled_resume_is_exact(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	ref_t up = upsampled_ref(FIX "s16_22k.wav", 2);
	output_capture_reject_rate(c.out, 22050);
	const char *paths[] = {FIX "s16_22k.flac"};
	engine_event_t ev;
	CHECK(restore(&c, paths, 1, 0, 500));
	CHECK(wait_for(&c, EV_TRACK, 2000, &ev));
	CHECK(ev.ms == 500 && ev.format.rate == 22050);
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_PAUSED, 2000, NULL));
	CHECK(output_capture_opens(c.out) == 0);
	CHECK(cmd(&c, CMD_RESUME, 0, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(output_capture_opens(c.out) == 1);
	if (output_capture_opens(c.out) == 1) CHECK(output_capture_format(c.out, 0).rate == 44100);
	CHECK(captured(&c) == 2 * (44100 - 11025));
	CHECK(tail_near(&c, &up, 2 * 11025, 2 * (44100 - 11025)));
	free(up.pcm);
	ctx_free(&c);
}

/* A restore while playing replaces the queue, ends up paused with the output
 * closed, and resumes from the restored point. */
static void test_restore_while_playing_replaces_it(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	ref_t ref = load_ref(FIX "s16_48k.wav");
	output_capture_set_gate(c.out, 4096);
	const char *first[] = {FIX "s24_44k.flac"};
	const char *paths[] = {FIX "s16_48k.flac"};
	engine_event_t ev;
	CHECK(play(&c, first, 1, 0));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	CHECK(restore(&c, paths, 1, 0, 500));
	output_capture_release(c.out);
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_PAUSED, 2000, &ev));
	CHECK(ev.index == 0 && ev.ms == 500);
	size_t before = captured(&c);
	CHECK(before == 4096 + 4096);
	CHECK(output_capture_closes(c.out) >= 1);
	CHECK(cmd(&c, CMD_RESUME, 0, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(output_capture_opens(c.out) == 2);
	if (output_capture_opens(c.out) == 2) CHECK(output_capture_format(c.out, 1).rate == 48000);
	CHECK(captured(&c) == before + 24000);
	CHECK(tail_equals(&c, &ref, 24000, 24000));
	free(ref.pcm);
	ctx_free(&c);
}

/* Toggle after a restore resumes; Next, Prev and Seek act as while paused,
 * without opening the output. */
static void test_restore_then_toggle_next_prev_seek(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	ref_t ref48 = load_ref(FIX "s16_48k.wav"), ref44 = load_ref(FIX "s24_44k.wav");
	const char *paths[] = {FIX "s16_48k.flac", FIX "s24_44k.flac"};
	engine_event_t ev;
	CHECK(restore(&c, paths, 2, 1, 500));
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_PAUSED, 2000, NULL));
	CHECK(cmd(&c, CMD_PREV, 0, 0)); /* 500 ms played: back one */
	CHECK(wait_for(&c, EV_TRACK, 2000, &ev));
	CHECK(ev.index == 0 && ev.ms == 0 && ev.state == ENGINE_PAUSED);
	CHECK(cmd(&c, CMD_NEXT, 0, 0));
	CHECK(wait_for(&c, EV_TRACK, 2000, &ev));
	CHECK(ev.index == 1 && ev.ms == 0 && ev.state == ENGINE_PAUSED);
	CHECK(cmd(&c, CMD_SEEK, 100, 0)); /* 4410 frames */
	test_sleep_ms(50);
	drain(&c);
	CHECK(output_capture_opens(c.out) == 0);
	CHECK(cmd(&c, CMD_TOGGLE, 0, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(captured(&c) == 57330 - 4410);
	CHECK(tail_equals(&c, &ref44, 4410, 57330 - 4410));

	/* Toggle straight after a restore plays from the restored point. */
	CHECK(restore(&c, paths, 2, 0, 500));
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_PAUSED, 2000, NULL));
	size_t before = captured(&c);
	CHECK(cmd(&c, CMD_TOGGLE, 0, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(captured(&c) == before + 24000 + 57330);
	size_t got;
	int ch;
	const int32_t *p = output_capture_frames(c.out, &got, &ch);
	CHECK(p && ref48.pcm && got == before + 24000 + 57330 &&
		  memcmp(p + before * 2, ref48.pcm + 24000 * 2, 24000 * 2 * sizeof(int32_t)) == 0);
	free(ref48.pcm);
	free(ref44.pcm);
	ctx_free(&c);
}

/* A position past the end is clamped to the end: the resume moves straight on
 * to the next track, with no error. */
static void test_restore_past_end_clamps(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	const char *paths[] = {FIX "s16_48k.flac", FIX "s24_44k.flac"};
	engine_event_t ev;
	CHECK(restore(&c, paths, 2, 0, 999999));
	CHECK(wait_for(&c, EV_TRACK, 2000, &ev));
	CHECK(ev.index == 0 && ev.ms == 1000);
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_PAUSED, 2000, NULL));
	CHECK(cmd(&c, CMD_RESUME, 0, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	drain(&c);
	CHECK(c.count[EV_ERROR] == 0);
	CHECK(c.ntracks == 2 && c.tracks[1] == 1);
	CHECK(output_capture_opens(c.out) == 1);
	CHECK(captured(&c) == 57330);
	ctx_free(&c);
}

/* A track whose length is only an estimate (a long raw AAC file, here one a
 * little longer than it says): a place past it is not pulled back, what is
 * left plays, and no crossfade is timed by it. */
static void test_estimated_length_cuts_nothing(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	char path[64];
	snprintf(path, sizeof path, XF "g/long%d.tmp.aac", (int)getpid());
	static char buf[1 << 20];
	FILE *in = fopen(FIX "radio.aac", "rb"), *out = fopen(path, "wb");
	size_t n = in ? fread(buf, 1, sizeof buf, in) : 0;
	for (size_t sum = 0; n && out && sum < (9u << 20); sum += n)
		CHECK(fwrite(buf, 1, n, out) == n);
	if (in) fclose(in);
	if (out) fclose(out);
	audio_format_t fmt = {0};
	decoder_t *d = decoder_open(path, &fmt, NULL, 0);
	CHECK(d && fmt.total_estimated);
	uint64_t ms = fmt.total_frames * 1000 / 44100 + 20, from = (ms * 44100 + 999) / 1000;
	/* How much there is from there, by reading it. */
	static int32_t pcm[4096 * 2];
	long left = 0, got;
	CHECK(d && decoder_seek(d, from));
	while (d && (got = decoder_read(d, pcm, 4096)) > 0) left += got;
	decoder_close(d);
	CHECK(left > 100 && left < 44100);
	/* A copy, whose index no open has finished. */
	char again[72];
	snprintf(again, sizeof again, "%s.aac", path);
	char cmdline[200];
	snprintf(cmdline, sizeof cmdline, "cp '%s' '%s'", path, again);
	CHECK(system(cmdline) == 0);
	const char *paths[] = {again, XF "b/b.wav"};
	engine_event_t ev;
	CHECK(xf(&c, 1000));
	CHECK(restore(&c, paths, 2, 0, ms));
	CHECK(wait_for(&c, EV_TRACK, 2000, &ev) && ev.ms == ms);
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_PAUSED, 2000, NULL));
	CHECK(cmd(&c, CMD_RESUME, 0, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(captured(&c) == (size_t)left + XF_LEN);
	/* A seek past it all: the end, and the next track. */
	CHECK(restore(&c, paths, 2, 0, 1000));
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_PAUSED, 2000, NULL));
	size_t before = captured(&c);
	CHECK(cmd(&c, CMD_SEEK, 9999999, 0));
	CHECK(cmd(&c, CMD_RESUME, 0, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(captured(&c) == before + XF_LEN && c.count[EV_ERROR] == 0);
	ctx_free(&c);
	unlink(path);
	unlink(again);
}

/* The restored frame is the first at or after position_ms, so EV_TRACK gives
 * the saved ms back exactly (a save and restore cycle does not drift back). */
static void test_restore_position_round_trips(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	ref_t ref = load_ref(FIX "s24_44k.wav");
	const char *paths[] = {FIX "s24_44k.flac"};
	engine_event_t ev;
	CHECK(restore(&c, paths, 1, 0, 1));
	CHECK(wait_for(&c, EV_TRACK, 2000, &ev));
	CHECK(ev.ms == 1);
	CHECK(restore(&c, paths, 1, 0, 333)); /* 14685.3 frames: 14686 */
	CHECK(wait_for(&c, EV_TRACK, 2000, &ev));
	CHECK(ev.ms == 333);
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_PAUSED, 2000, &ev));
	CHECK(ev.ms == 333);
	CHECK(cmd(&c, CMD_RESUME, 0, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(captured(&c) == 57330 - 14686);
	CHECK(tail_equals(&c, &ref, 14686, 57330 - 14686));
	free(ref.pcm);
	ctx_free(&c);
}

/* Sends Next until the queue ends, logging the EV_TRACK index of each. */
static int next_until_end(ctx_t *c, long *seq, int max) {
	int n = 0;
	while (n < max) {
		int tracks = c->ntracks, ends = c->count[EV_QUEUE_END];
		if (!cmd(c, CMD_NEXT, 0, 0)) break;
		int64_t deadline = test_now_ms() + 2000;
		while (c->ntracks == tracks && c->count[EV_QUEUE_END] == ends && test_now_ms() < deadline) {
			drain(c);
			test_sleep_ms(1);
		}
		if (c->ntracks == tracks) break; /* the end, or a timeout */
		seq[n++] = c->tracks[c->ntracks - 1];
	}
	return n;
}

/* Shuffle on mid-queue anchors the order at the track then current; after two
 * Nexts the saved (index, seed, first) restore the same order in a fresh
 * engine: the tracks still to come are the original's, and none already heard
 * comes back before the queue ends. */
static void test_restore_reproduces_shuffle_order(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	output_capture_set_gate(c.out, 4096);
	const char *paths[] = {FIX "album_1.flac", FIX "album_2.flac", FIX "album_3.flac",
						   FIX "s16_48k.flac", FIX "s24_44k.flac", FIX "s16_22k.flac"};
	engine_event_t ev;
	CHECK(play(&c, paths, 6, 2));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	CHECK(cmd(&c, CMD_PAUSE, 0, 0));
	output_capture_release(c.out);
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_PAUSED, 2000, NULL));
	CHECK(cmd(&c, CMD_SET_SHUFFLE, 12345, 1));
	long heard[3] = {2, -1, -1};
	CHECK(cmd(&c, CMD_NEXT, 0, 0));
	CHECK(wait_for(&c, EV_TRACK, 2000, &ev));
	heard[1] = ev.index;
	CHECK(cmd(&c, CMD_NEXT, 0, 0));
	CHECK(wait_for(&c, EV_TRACK, 2000, &ev));
	heard[2] = ev.index;
	uint32_t seed = 0;
	size_t first = 99;
	CHECK(engine_shuffle_state(c.e, &seed, &first));
	CHECK(first == 2);
	CHECK(seed == 12345 && engine_shuffle_seed(c.e) == 12345);

	/* What the playqueue gives for that anchor and seed. */
	playqueue_t q;
	pq_init(&q, 6, first);
	pq_set_shuffle(&q, true, seed, SIZE_MAX);
	CHECK(q.order[0] == 2 && (long)q.order[1] == heard[1] && (long)q.order[2] == heard[2]);

	long want[8], got[8];
	int nwant = next_until_end(&c, want, 8);
	CHECK(nwant == 3);
	for (int i = 0; i < nwant; i++) CHECK(want[i] == (long)q.order[3 + i]);

	ctx_t d;
	ctx_init(&d, NULL);
	CHECK(engine_restore(d.e, paths, 6, (size_t)heard[2], 0, true, seed, first, NULL, REPEAT_OFF));
	CHECK(wait_for(&d, EV_TRACK, 2000, &ev));
	CHECK(ev.index == heard[2]);
	CHECK(wait_for_state(&d, EV_STATE, ENGINE_PAUSED, 2000, NULL));
	/* The shuffle state is published after the request's own events, with the
	 * EV_QUEUE that follows them (publish_queue). */
	CHECK(wait_queue(&d, 1, 2000));
	uint32_t seed2 = 0;
	size_t first2 = 99;
	CHECK(engine_shuffle_state(d.e, &seed2, &first2) && seed2 == seed && first2 == first);
	int ngot = next_until_end(&d, got, 8);
	CHECK(ngot == nwant);
	for (int i = 0; i < ngot && i < nwant; i++) CHECK(got[i] == want[i]);
	for (int i = 0; i < ngot; i++)
		for (int k = 0; k < 3; k++) CHECK(got[i] != heard[k]);
	CHECK(d.count[EV_QUEUE_END] == 1);
	CHECK(output_capture_opens(d.out) == 0);

	/* Shuffle off: the state says so, and a restore without shuffle keeps
	 * natural order from the index. */
	CHECK(cmd(&d, CMD_SET_SHUFFLE, 0, 0));
	CHECK(cmd(&d, CMD_STOP, 0, 0));
	CHECK(wait_for_state(&d, EV_STATE, ENGINE_STOPPED, 2000, NULL));
	CHECK(!engine_shuffle_state(d.e, &seed2, &first2));
	CHECK(engine_restore(d.e, paths, 6, 3, 0, false, seed, first, NULL, REPEAT_OFF));
	CHECK(wait_for_state(&d, EV_STATE, ENGINE_PAUSED, 2000, NULL));
	ngot = next_until_end(&d, got, 8);
	CHECK(ngot == 2 && got[0] == 4 && got[1] == 5);

	pq_free(&q);
	ctx_free(&d);
	ctx_free(&c);
}

/* Repeat is restored too: REPEAT_ALL wraps past the last track. */
static void test_restore_applies_repeat(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	const char *paths[] = {FIX "s16_48k.flac", FIX "s24_44k.flac"};
	engine_event_t ev;
	CHECK(engine_restore(c.e, paths, 2, 1, 0, false, 0, 0, NULL, REPEAT_ALL));
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_PAUSED, 2000, NULL));
	CHECK(cmd(&c, CMD_NEXT, 0, 0));
	CHECK(wait_for(&c, EV_TRACK, 2000, &ev));
	CHECK(ev.index == 0 && ev.state == ENGINE_PAUSED);
	CHECK(c.count[EV_QUEUE_END] == 0);
	ctx_free(&c);
}

/* --- the DSP path --------------------------------------------------------- */

static dsp_settings_t settings(const char *text) {
	dsp_settings_t s = dsp_settings_neutral();
	CHECK(dsp_settings_parse(text, &s));
	return s;
}

static bool set_dsp(ctx_t *c, const char *text) {
	dsp_settings_t s = settings(text);
	return engine_set_dsp(c->e, &s);
}

/* A settings change at source frame `at`: a boundary of the engine's
 * 4096-frame reads (a change made while the writer is parked inside a chunk
 * applies from the next one). */
typedef struct {
	long at;
	dsp_settings_t s;
} change_t;

/* What the engine writes for a stereo fixture played natively from its start
 * with these settings: the DSP configured with `first`, then with each change
 * at its frame, over 4096-frame chunks, each quantized to `bits` (the rng from
 * 1) when the DSP was active at its start, and left exact otherwise. */
static ref_t dsp_ref(const char *name, int bits, const dsp_settings_t *first, const change_t *ch, int nch) {
	ref_t r = load_ref(name);
	dsp_t *d = dsp_create();
	uint32_t rng = 1;
	if (!r.pcm || r.channels != 2 || !d || !dsp_configure(d, r.rate, first)) {
		CHECK(false);
		dsp_destroy(d);
		return r;
	}
	int k = 0;
	for (long f = 0; f < r.frames; f += 4096) {
		while (k < nch && ch[k].at <= f) CHECK(dsp_configure(d, r.rate, &ch[k++].s));
		long n = r.frames - f < 4096 ? r.frames - f : 4096;
		int32_t *p = r.pcm + f * 2;
		bool active = dsp_active(d);
		CHECK(dsp_process(d, p, n, p, n) == n);
		if (active) pcm_quantize(p, n * 2, bits, &rng);
	}
	dsp_destroy(d);
	return r;
}

/* Plays the files with settings s: the capture is every file's decoded PCM,
 * exactly, and each EV_TRACK says bit-perfect with no gain. */
static void expect_exact(const dsp_settings_t *s, const char *const *paths, int n) {
	ctx_t c;
	ctx_init(&c, NULL);
	CHECK(engine_set_dsp(c.e, s));
	CHECK(play(&c, paths, (size_t)n, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	drain(&c);
	CHECK(c.count[EV_ERROR] == 0);
	CHECK(c.ntracks == n);
	for (int i = 0; i < c.ntracks; i++) CHECK(c.track_bp[i] && c.track_gain[i] == 0);
	size_t at = 0;
	for (int i = 0; i < n; i++) {
		ref_t r = load_ref(paths[i]);
		CHECK(r.frames > 0 && range_equals(&c, at, &r, 0, r.frames));
		at += (size_t)r.frames;
		free(r.pcm);
	}
	CHECK(captured(&c) == at);
	ctx_free(&c);
}

static void test_engine_dsp_neutral_is_bit_perfect(void) {
	const char *paths[] = {FIX "s24_44k.flac", FIX "s16_48k.flac"};
	dsp_settings_t s = dsp_settings_neutral();
	expect_exact(&s, paths, 2);
}

/* A 32-bit source (s32_48k.wav: two sines, every bit used) with the DSP off: opened at 24 bits, it
 * is not bit-perfect but dithered to 24 bits (depth_bits), not truncated: each sample within one
 * 24-bit step of the source, with no truncation's bias (a mean error of half a step down). */
static void test_engine_s32_dithered_to_24(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	ref_t r = load_ref(FIX "s32_48k.wav");
	CHECK(r.frames > 0 && r.channels == 2);
	const char *paths[] = {FIX "s32_48k.wav"};
	CHECK(play(&c, paths, 1, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	drain(&c);
	CHECK(c.ntracks == 1 && !c.track_bp[0] && c.track_depth[0] == 24 && c.track_gain[0] == 0);
	CHECK(output_capture_opens(c.out) == 1 && output_capture_format(c.out, 0).container_bits == 24);
	size_t got;
	int ch;
	const int32_t *p = output_capture_frames(c.out, &got, &ch);
	CHECK(p && ch == 2 && got == (size_t)r.frames);
	long off_grid = 0, beyond = 0, cut = 0, low = 0;
	double err = 0;
	for (size_t i = 0; p && i < 2 * got && i < 2 * (size_t)r.frames; i++) {
		int64_t d = (int64_t)p[i] - r.pcm[i];
		off_grid += (p[i] & 0xff) != 0;
		beyond += d <= -512 || d >= 512;
		cut += p[i] == (int32_t)(r.pcm[i] & ~0xff);
		low += (r.pcm[i] & 0xff) != 0;
		err += (double)d;
	}
	CHECK(off_grid == 0 && beyond == 0 && low > 1000);
	CHECK(cut < 2 * (long)got * 9 / 10);              /* truncation would be every sample */
	CHECK(fabs(err / (2.0 * (double)got)) < 16);      /* truncation: -127.5 */
	free(r.pcm);
	ctx_free(&c);
}

/* A WAV whose 32-bit words carry 24 bits (wValidBitsPerSample 24) is 24-bit sound: bit-perfect,
 * its samples unchanged. */
static void test_engine_s24_in_32_is_bit_perfect(void) {
	char path[] = "/tmp/r1s24in32XXXXXX.wav";
	int fd = mkstemps(path, 4);
	CHECK(fd >= 0);
	FILE *f = fd >= 0 ? fdopen(fd, "wb") : NULL;
	CHECK(f != NULL);
	if (!f) return;
	enum { FRAMES = 4800 };
	static const uint8_t guid_tail[14] = {0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71};
	uint8_t h[68] = {0};
	uint32_t data = FRAMES * 8, riff = 60 + data, fmt_len = 40, rate = 48000, byte_rate = 48000 * 8, mask = 3;
	uint16_t tag = 0xFFFE, chn = 2, align = 8, bits = 32, cb = 22, valid = 24, sub = 1;
	memcpy(h, "RIFF", 4), memcpy(h + 4, &riff, 4), memcpy(h + 8, "WAVEfmt ", 8), memcpy(h + 16, &fmt_len, 4);
	memcpy(h + 20, &tag, 2), memcpy(h + 22, &chn, 2), memcpy(h + 24, &rate, 4), memcpy(h + 28, &byte_rate, 4);
	memcpy(h + 32, &align, 2), memcpy(h + 34, &bits, 2), memcpy(h + 36, &cb, 2), memcpy(h + 38, &valid, 2);
	memcpy(h + 40, &mask, 4), memcpy(h + 44, &sub, 2), memcpy(h + 46, guid_tail, 14);
	memcpy(h + 60, "data", 4), memcpy(h + 64, &data, 4);
	bool ok = fwrite(h, 1, sizeof h, f) == sizeof h;
	for (int i = 0; ok && i < FRAMES; i++) {
		int32_t v = (int32_t)lrint(0.5 * sin(2 * M_PI * 1000 * i / 48000.0) * 8388607) * 256, w[2] = {v, -v};
		ok = fwrite(w, sizeof w, 1, f) == 1;
	}
	CHECK(fclose(f) == 0 && ok);
	audio_format_t fmt;
	char err[64];
	decoder_t *d = decoder_open(path, &fmt, err, sizeof err);
	CHECK(d && fmt.bits == 24);
	if (d) decoder_close(d);
	const char *paths[] = {path};
	dsp_settings_t s = dsp_settings_neutral();
	expect_exact(&s, paths, 1);
	unlink(path);
}

/* A flat preset, or custom filters with the master off, change nothing. */
static void test_engine_eq_bypass_is_bit_perfect(void) {
	const char *paths[] = {FIX "s24_44k.flac", FIX "s16_48k.flac"};
	dsp_settings_t flat = settings("eq=flat"), off = settings("eq=off peq=1:peak:1379:6.3:2.37");
	expect_exact(&flat, paths, 2);
	expect_exact(&off, paths, 2);
}

/* rg_tagged.flac says -6.02 dB (peak 0.5): half the level, dithered to the
 * 16 bits it opens at. */
static void test_engine_rg_track_gain_applied(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	ref_t src = load_ref(FIX "rg_tagged.flac");
	const char *paths[] = {FIX "rg_tagged.flac"};
	engine_event_t ev;
	CHECK(set_dsp(&c, "rg=track"));
	CHECK(play(&c, paths, 1, 0));
	CHECK(wait_for(&c, EV_TRACK, 2000, &ev));
	CHECK(!ev.bit_perfect && fabsf(ev.gain_db + 6.02f) <= 0.01f);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(output_capture_opens(c.out) == 1);
	if (output_capture_opens(c.out) == 1) CHECK(output_capture_format(c.out, 0).container_bits == 16);
	size_t got;
	int ch;
	const int32_t *p = output_capture_frames(c.out, &got, &ch);
	CHECK(src.frames == 22050 && got == (size_t)src.frames && ch == 2);
	bool near = p && src.pcm && got == (size_t)src.frames;
	for (size_t i = 0; near && i < got * 2; i++)
		near = fabs(p[i] / 65536.0 - 0.5 * src.pcm[i] / 65536.0) <= 2 && (p[i] & 0xffff) == 0;
	CHECK(near);
	free(src.pcm);
	ctx_free(&c);
}

/* ReplayGain on, but the track has no gain tags: still bit-perfect. */
static void test_engine_rg_untagged_stays_bit_perfect(void) {
	const char *paths[] = {FIX "s16_48k.flac"};
	dsp_settings_t s = settings("rg=track");
	expect_exact(&s, paths, 1);
}

/* The DSP state carries across gapless joins: the album played through it
 * equals the whole file run through one DSP and one quantizer. */
static void test_engine_dsp_gapless_matches_whole(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	dsp_settings_t bass = settings("eq=bass");
	ref_t whole = load_ref(FIX "album_whole.wav");
	dsp_t *d = dsp_create();
	uint32_t rng = 1;
	CHECK(whole.pcm && d && dsp_configure(d, 44100, &bass));
	CHECK(dsp_process(d, whole.pcm, whole.frames, whole.pcm, whole.frames) == whole.frames);
	pcm_quantize(whole.pcm, whole.frames * 2, 24, &rng);
	dsp_destroy(d);
	CHECK(engine_set_dsp(c.e, &bass));
	const char *paths[] = {FIX "album_1.flac", FIX "album_2.flac", FIX "album_3.flac"};
	CHECK(play(&c, paths, 3, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	drain(&c);
	CHECK(output_capture_opens(c.out) == 1);
	CHECK(c.count[EV_ERROR] == 0);
	CHECK(c.ntracks == 3);
	for (int i = 0; i < c.ntracks; i++) CHECK(!c.track_bp[i] && c.track_gain[i] < 0);
	CHECK(captured(&c) == (size_t)whole.frames);
	CHECK(tail_equals(&c, &whole, 0, whole.frames));
	free(whole.pcm);
	ctx_free(&c);
}

/* A change while playing applies from the next chunk, without dropping or
 * reopening the output; the track's EV_TRACK is sent again with the new
 * figures. */
static void test_engine_dsp_change_in_place(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	output_capture_set_gate(c.out, 44100);
	const char *paths[] = {FIX "s16_44k_4s.wav"};
	CHECK(play(&c, paths, 1, 0));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	CHECK(set_dsp(&c, "eq=treble"));
	output_capture_release(c.out);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	drain(&c);
	CHECK(output_capture_opens(c.out) == 1);
	CHECK(c.count[EV_ERROR] == 0);
	CHECK(captured(&c) == 4 * 44100);
	dsp_settings_t neutral = dsp_settings_neutral();
	change_t ch[] = {{45056, settings("eq=treble")}};
	ref_t want = dsp_ref(FIX "s16_44k_4s.wav", 16, &neutral, ch, 1);
	CHECK(tail_equals(&c, &want, 0, want.frames));
	CHECK(c.ntracks == 2 && c.tracks[1] == 0);
	CHECK(c.track_bp[0] && !c.track_bp[1] && c.track_gain[1] < 0);
	free(want.pcm);
	ctx_free(&c);
}

/* A sink in front of the capture with a gate that can be moved on while a
 * writer is parked on it (output_capture_release would let everything through
 * at once), for changes at several chosen chunks. */
typedef struct {
	output_t base;
	output_t *cap;
	pthread_mutex_t mu;
	pthread_cond_t cv;
	size_t written, gate;
	bool parked;
} stage_t;

static out_open_t stage_open(output_t *o, const out_format_t *f) {
	stage_t *s = (stage_t *)o;
	return s->cap->ops->open(s->cap, f);
}

static long stage_write(output_t *o, const int32_t *frames, long n) {
	stage_t *s = (stage_t *)o;
	long done = 0;
	while (done < n) {
		pthread_mutex_lock(&s->mu);
		while (s->written >= s->gate) {
			s->parked = true;
			pthread_cond_broadcast(&s->cv);
			pthread_cond_wait(&s->cv, &s->mu);
		}
		long k = n - done;
		if ((size_t)k > s->gate - s->written) k = (long)(s->gate - s->written);
		pthread_mutex_unlock(&s->mu);
		long w = s->cap->ops->write(s->cap, frames + done * 2, k);
		if (w <= 0) return done ? done : -1;
		pthread_mutex_lock(&s->mu);
		s->written += (size_t)w;
		pthread_mutex_unlock(&s->mu);
		done += w;
	}
	return done;
}

static long stage_delay(output_t *o) {
	stage_t *s = (stage_t *)o;
	return s->cap->ops->delay(s->cap);
}

static void stage_drop(output_t *o) {
	stage_t *s = (stage_t *)o;
	s->cap->ops->drop(s->cap);
}

static void stage_drain(output_t *o) {
	stage_t *s = (stage_t *)o;
	s->cap->ops->drain(s->cap);
}

static void stage_close(output_t *o) {
	stage_t *s = (stage_t *)o;
	s->cap->ops->close(s->cap);
}

static void stage_destroy(output_t *o) {
	stage_t *s = (stage_t *)o;
	pthread_cond_destroy(&s->cv);
	pthread_mutex_destroy(&s->mu);
	free(s);
}

static const struct output_ops stage_ops = {
	.open = stage_open,
	.write = stage_write,
	.delay = stage_delay,
	.drop = stage_drop,
	.drain = stage_drain,
	.close = stage_close,
	.destroy = stage_destroy,
};

/* Waits until a writer is parked on the gate. */
static bool stage_wait(stage_t *s, int timeout_ms) {
	struct timespec dl;
	clock_gettime(CLOCK_REALTIME, &dl);
	dl.tv_sec += timeout_ms / 1000;
	dl.tv_nsec += (long)(timeout_ms % 1000) * 1000000L;
	if (dl.tv_nsec >= 1000000000L) {
		dl.tv_sec++;
		dl.tv_nsec -= 1000000000L;
	}
	pthread_mutex_lock(&s->mu);
	while (!s->parked && pthread_cond_timedwait(&s->cv, &s->mu, &dl) == 0) continue;
	bool parked = s->parked;
	pthread_mutex_unlock(&s->mu);
	return parked;
}

/* Moves the gate to `frames` written in all, waking a parked writer. */
static void stage_move(stage_t *s, size_t frames) {
	pthread_mutex_lock(&s->mu);
	s->gate = frames;
	s->parked = false;
	pthread_cond_broadcast(&s->cv);
	pthread_mutex_unlock(&s->mu);
}

/* A ctx whose engine writes through a stage gated at `gate` frames. */
static stage_t *ctx_init_staged(ctx_t *c, size_t gate) {
	memset(c, 0, sizeof *c);
	c->position_order_ok = true;
	c->out = output_capture_create();
	stage_t *s = calloc(1, sizeof *s);
	CHECK(c->out && s);
	s->base.ops = &stage_ops;
	s->cap = c->out;
	s->gate = gate;
	pthread_mutex_init(&s->mu, NULL);
	pthread_cond_init(&s->cv, NULL);
	c->e = engine_create(&s->base, NULL);
	CHECK(c->e);
	return s;
}

#define PEQ_A "peq=1:peak:1379:6.3:2.37;1:ls:100:3:0.71"
#define PEQ_B "peq=1:peak:2000:6.3:1.2;1:ls:100:3:0.71"

/* Custom filters set, retuned and bypassed while playing, each at a chosen
 * chunk: one open, and every chunk as a DSP given the same changes at the
 * same places makes it. Each command holds its own copy of the settings: the
 * caller's are scribbled over once sent. */
static void test_engine_peq_change_in_place(void) {
	ctx_t c;
	stage_t *st = ctx_init_staged(&c, 44100);
	const char *paths[] = {FIX "s16_44k_4s.wav"};
	CHECK(play(&c, paths, 1, 0));
	const char *steps[] = {PEQ_A, PEQ_B, "eq=off " PEQ_B};
	size_t gates[] = {2 * 44100, 3 * 44100, SIZE_MAX};
	for (int i = 0; i < 3; i++) {
		CHECK(stage_wait(st, 2000));
		dsp_settings_t s = settings(steps[i]);
		CHECK(engine_set_dsp(c.e, &s));
		for (int b = 0; b < DSP_EQ_BANDS; b++) {
			s.eq.bands[b] = (dsp_eq_band_t){true, DSP_EQ_HIGH_SHELF, 9000, -120, 50};
		}
		s.eq.enabled = !s.eq.enabled;
		s.rg = RG_ALBUM;
		stage_move(st, gates[i]);
	}
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	drain(&c);
	CHECK(output_capture_opens(c.out) == 1);
	CHECK(c.count[EV_ERROR] == 0);
	CHECK(captured(&c) == 4 * 44100);
	dsp_settings_t neutral = dsp_settings_neutral();
	/* Parked at 44100, 88200 and 132300: in the chunks ending at 45056, 90112
	 * and 135168. */
	change_t ch[] = {{45056, settings(PEQ_A)}, {90112, settings(PEQ_B)}, {135168, settings("eq=off " PEQ_B)}};
	ref_t want = dsp_ref(FIX "s16_44k_4s.wav", 16, &neutral, ch, 3);
	CHECK(tail_equals(&c, &want, 0, want.frames));
	/* Bypassed, the last chunks are the source's own samples again. */
	ref_t src = load_ref(FIX "s16_44k_4s.wav");
	CHECK(tail_equals(&c, &src, src.frames - 4096, 4096));
	free(src.pcm);
	free(want.pcm);
	ctx_free(&c);
	stage_destroy(&st->base);
}

/* Settings are taken whole or not at all: an invalid value is refused and
 * the one before it stays in force. A valid one is refused only when the
 * command queue is full and no edit is waiting in it; one posted while an
 * edit waits joins it (latest wins), full queue or not. */
static void test_engine_peq_rejects_without_partial_update(void) {
	ctx_t c;
	stage_t *st = ctx_init_staged(&c, 44100);
	const char *paths[] = {FIX "s16_44k_4s.wav"};
	CHECK(play(&c, paths, 1, 0));
	CHECK(stage_wait(st, 2000));
	int queued = 0;
	while (queued < 1000 && cmd(&c, CMD_POSITION_EVENTS, 0, 0)) queued++;
	CHECK(queued > 0 && queued < 1000);
	dsp_settings_t treble = settings("eq=treble");
	CHECK(!engine_set_dsp(c.e, &treble));
	stage_move(st, 2 * 44100);
	CHECK(stage_wait(st, 2000));
	dsp_settings_t good = settings(PEQ_A), bad = good;
	CHECK(engine_set_dsp(c.e, &good));
	queued = 0;
	while (queued < 1000 && cmd(&c, CMD_POSITION_EVENTS, 0, 0)) queued++;
	CHECK(queued > 0 && queued < 1000);
	dsp_settings_t later = settings(PEQ_B);
	CHECK(engine_set_dsp(c.e, &later));
	/* Refused while PEQ_B waits: none of them replaces it. */
	bad.eq.bands[1].q_x100 = 5; /* below Q 0.1 */
	CHECK(!engine_set_dsp(c.e, &bad));
	bad = good;
	bad.eq.bands[0].gain_tdb = 121; /* above +12 dB */
	CHECK(!engine_set_dsp(c.e, &bad));
	CHECK(!engine_set_dsp(c.e, NULL));
	stage_move(st, SIZE_MAX);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	drain(&c);
	CHECK(c.count[EV_ERROR] == 0);
	dsp_settings_t neutral = dsp_settings_neutral();
	/* Parked at 88200: in the chunk ending at 90112. */
	change_t ch[] = {{90112, settings(PEQ_B)}};
	ref_t want = dsp_ref(FIX "s16_44k_4s.wav", 16, &neutral, ch, 1);
	CHECK(captured(&c) == (size_t)want.frames);
	CHECK(tail_equals(&c, &want, 0, want.frames));
	free(want.pcm);
	ctx_free(&c);
	stage_destroy(&st->base);
}

/* A burst of edits while the engine is busy (a held stepper): every one is
 * accepted, they take one slot in the command queue, and only the newest is
 * applied, where the first would have been. */
static void test_engine_dsp_latest_wins(void) {
	ctx_t c;
	stage_t *st = ctx_init_staged(&c, 44100);
	const char *paths[] = {FIX "s16_44k_4s.wav"};
	CHECK(play(&c, paths, 1, 0));
	CHECK(stage_wait(st, 2000));
	dsp_settings_t s = settings(PEQ_A);
	int refused = 0;
	for (int i = 0; i < 300; i++) {
		s.eq.bands[0].gain_tdb = (int16_t)(-60 + i % 121);
		s.balance_db = (int8_t)(i % 41 - 20);
		if (!engine_set_dsp(c.e, &s)) refused++;
	}
	CHECK(refused == 0);
	CHECK(cmd(&c, CMD_POSITION_EVENTS, 0, 0)); /* the queue has room */
	stage_move(st, SIZE_MAX);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	drain(&c);
	CHECK(c.count[EV_ERROR] == 0);
	dsp_settings_t neutral = dsp_settings_neutral();
	change_t ch[] = {{45056, s}};
	ref_t want = dsp_ref(FIX "s16_44k_4s.wav", 16, &neutral, ch, 1);
	CHECK(captured(&c) == (size_t)want.frames);
	CHECK(tail_equals(&c, &want, 0, want.frames));
	free(want.pcm);
	ctx_free(&c);
	stage_destroy(&st->base);
}

/* Upsampled output is dithered to the container, with neutral settings too. */
static void test_engine_upsampled_is_quantized(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	ref_t up = upsampled_ref(FIX "s16_22k_2s.wav", 2);
	output_capture_reject_rate(c.out, 22050);
	const char *paths[] = {FIX "s16_22k_2s.wav"};
	CHECK(play(&c, paths, 1, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	size_t got;
	int ch;
	const int32_t *p = output_capture_frames(c.out, &got, &ch);
	CHECK(up.frames == 2 * 44100 && got == (size_t)up.frames);
	bool low_zero = p != NULL;
	for (size_t i = 0; low_zero && i < got * 2; i++) low_zero = (p[i] & 0xffff) == 0;
	CHECK(low_zero);
	CHECK(range_near(&c, 0, &up, 0, up.frames));
	free(up.pcm);
	ctx_free(&c);
}

/* After a 24-bit to 16-bit fallback the DSP's output is dithered to the 16
 * bits opened. */
static void test_engine_dsp_quantizes_to_opened_depth(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	output_capture_reject_bits(c.out, 24);
	dsp_settings_t bass = settings("eq=bass");
	ref_t want = load_ref(FIX "s24_44k.flac");
	dsp_t *d = dsp_create();
	uint32_t rng = 1;
	CHECK(want.pcm && d && dsp_configure(d, 44100, &bass));
	CHECK(dsp_process(d, want.pcm, want.frames, want.pcm, want.frames) == want.frames);
	pcm_quantize(want.pcm, want.frames * 2, 16, &rng);
	dsp_destroy(d);
	CHECK(engine_set_dsp(c.e, &bass));
	const char *paths[] = {FIX "s24_44k.flac"};
	CHECK(play(&c, paths, 1, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(output_capture_opens(c.out) == 1);
	if (output_capture_opens(c.out) == 1) CHECK(output_capture_format(c.out, 0).container_bits == 16);
	CHECK(captured(&c) == (size_t)want.frames);
	CHECK(tail_equals(&c, &want, 0, want.frames));
	free(want.pcm);
	ctx_free(&c);
}

/* bit_perfect is about the samples that reach the sink: a neutral DSP is not
 * enough when the rate is upsampled or 24 bits fall back to 16. */
static void test_engine_bit_perfect_follows_output(void) {
	ctx_t c;
	engine_event_t ev;
	ctx_init(&c, NULL);
	output_capture_reject_rate(c.out, 22050);
	const char *up[] = {FIX "s16_22k.flac"};
	CHECK(play(&c, up, 1, 0));
	CHECK(wait_for(&c, EV_TRACK, 2000, &ev));
	CHECK(!ev.bit_perfect && ev.gain_db == 0);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	ctx_free(&c);

	ctx_init(&c, NULL);
	output_capture_reject_bits(c.out, 24);
	const char *deep[] = {FIX "s24_44k.flac"};
	CHECK(play(&c, deep, 1, 0));
	CHECK(wait_for(&c, EV_TRACK, 2000, &ev));
	CHECK(!ev.bit_perfect && ev.gain_db == 0);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	ctx_free(&c);
}

/* A track that plays is announced once the output has been negotiated for
 * it, so from STOPPED its EV_TRACK follows EV_STATE PLAYING. A restore, which
 * opens nothing, announces it unverified; the resume sends it again once the
 * output is open. */
static void test_engine_track_event_after_negotiation(void) {
	ctx_t c;
	engine_event_t ev;
	ctx_init(&c, NULL);
	const char *paths[] = {FIX "s16_48k.flac"};
	CHECK(play(&c, paths, 1, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(c.nseq >= 2 && c.seq[0] == EV_STATE && c.seq[1] == EV_TRACK);
	CHECK(c.ntracks == 1 && c.track_bp[0]);
	ctx_free(&c);

	ctx_init(&c, NULL);
	CHECK(restore(&c, paths, 1, 0, 500));
	CHECK(wait_for(&c, EV_TRACK, 2000, &ev));
	CHECK(ev.state == ENGINE_PAUSED && !ev.bit_perfect);
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_PAUSED, 2000, NULL));
	CHECK(output_capture_opens(c.out) == 0);
	CHECK(cmd(&c, CMD_RESUME, 0, 0));
	CHECK(wait_for(&c, EV_TRACK, 2000, &ev));
	CHECK(ev.state == ENGINE_PLAYING && ev.bit_perfect && ev.index == 0 && ev.ms == 500);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	drain(&c);
	CHECK(c.ntracks == 2);
	ctx_free(&c);
}

/* --- speed ---------------------------------------------------------------- */

/* Writes a 16-bit WAV of `frames` frames to a new temporary file named in
 * path (at least 32 bytes); sample(i, ch) gives each sample in [-1, 1]. */
static bool write_wav(char *path, uint32_t rate, int channels, long frames, double (*sample)(long, int)) {
	strcpy(path, "/tmp/r1speedXXXXXX.wav");
	int fd = mkstemps(path, 4);
	if (fd < 0) return false;
	FILE *f = fdopen(fd, "wb");
	if (!f) {
		close(fd);
		return false;
	}
	uint32_t data = (uint32_t)(frames * channels * 2), byte_rate = rate * (uint32_t)channels * 2;
	uint8_t h[44];
	memcpy(h, "RIFF", 4);
	uint32_t riff = 36 + data;
	memcpy(h + 4, &riff, 4);
	memcpy(h + 8, "WAVEfmt ", 8);
	uint32_t fmt_len = 16;
	uint16_t pcm = 1, ch = (uint16_t)channels, align = (uint16_t)(channels * 2), bits = 16;
	memcpy(h + 16, &fmt_len, 4);
	memcpy(h + 20, &pcm, 2);
	memcpy(h + 22, &ch, 2);
	memcpy(h + 24, &rate, 4);
	memcpy(h + 28, &byte_rate, 4);
	memcpy(h + 32, &align, 2);
	memcpy(h + 34, &bits, 2);
	memcpy(h + 36, "data", 4);
	memcpy(h + 40, &data, 4);
	bool ok = fwrite(h, 1, sizeof h, f) == sizeof h;
	static int16_t block[2 * 8192];
	for (long i0 = 0; ok && i0 < frames; i0 += 8192) {
		long n = frames - i0 < 8192 ? frames - i0 : 8192;
		for (long i = 0; i < n; i++)
			for (int c = 0; c < channels; c++) block[i * channels + c] = (int16_t)lrint(sample(i0 + i, c) * 32767);
		ok = fwrite(block, (size_t)channels * 2, (size_t)n, f) == (size_t)n;
	}
	return fclose(f) == 0 && ok;
}

/* For the test sinks below, which keep no stream state to drop or close. */
static void sink_nop(output_t *o) {
	(void)o;
}

static double speech_like(long i, int ch) {
	double t = (double)i / 6000;
	return ch ? 0.3 * sin(2 * M_PI * 220 * t) : 0.4 * sin(2 * M_PI * 150 * t);
}

/* A rate no track has (a damaged WAV header: any 32-bit one is taken) is
 * refused at the load, as an unsupported format, at either end; the next
 * track plays. */
static void test_absurd_rate_skipped(void) {
	char fast[32], slow[32];
	CHECK(write_wav(fast, 1000000, 2, 600, speech_like));
	CHECK(write_wav(slow, 999, 2, 100, speech_like));
	ctx_t c;
	ctx_init(&c, NULL);
	const char *paths[] = {fast, slow, FIX "s16_48k.flac"};
	CHECK(play(&c, paths, 3, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	drain(&c);
	CHECK(c.nerrors == 2 && c.errors[0] == 0 && c.errors[1] == 1);
	CHECK(strstr(c.last_error, "unsupported format") != NULL);
	CHECK(c.ntracks == 1 && c.tracks[0] == 2 && captured(&c) == 48000);
	ctx_free(&c);
	unlink(fast);
	unlink(slow);
}

/* ctx_init, then the speed ("1.50"). */
static void speed_ctx(ctx_t *c, const engine_config_t *cfg, const char *speed) {
	ctx_init(c, cfg);
	char text[32];
	snprintf(text, sizeof text, "speed=%s", speed);
	CHECK(set_dsp(c, text));
}

static long labs_diff(size_t a, long b) {
	return labs((long)a - b);
}

/* 2x halves the length, pitch kept (dsp tests); every time is the track's. */
static void test_engine_speed_output_length(void) {
	ctx_t c;
	engine_config_t cfg = {.pause_close_ms = 5000, .position_event_ms = 100};
	speed_ctx(&c, &cfg, "2.00");
	CHECK(cmd(&c, CMD_POSITION_EVENTS, 0, 1));
	/* Near the end the test drains, so the positions sent after it are seen. */
	output_capture_set_gate(c.out, 84000);
	const char *paths[] = {FIX "s16_44k_4s.wav"};
	engine_event_t ev = {0};
	CHECK(play(&c, paths, 1, 0));
	CHECK(wait_for(&c, EV_TRACK, 2000, &ev));
	CHECK(ev.duration_ms == 4000 && !ev.bit_perfect);
	CHECK(output_capture_wait_blocked(c.out, 5000));
	drain(&c);
	output_capture_release(c.out);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	drain(&c);
	CHECK(c.count[EV_ERROR] == 0);
	CHECK(labs_diff(captured(&c), 88200) <= 2205);
	CHECK(c.npositions >= 2 && c.position_order_ok);
	for (int i = 0; i < c.npositions; i++) CHECK(c.positions[i] <= 4000);
	CHECK(c.npositions && c.positions[c.npositions - 1] >= 3800);
	ctx_free(&c);
}

/* A book at 1.5x paused with 0.5 s of output queued: the paused point is the
 * one heard, in book time, and the resume carries on from there. */
static void test_engine_speed_pause_position(void) {
	ctx_t c;
	speed_ctx(&c, NULL, "1.50");
	output_capture_set_delay(c.out, 22050);
	output_capture_set_gate(c.out, 66150);
	const char *paths[] = {FIX "s16_44k_4s.wav"};
	engine_event_t ev = {0};
	CHECK(play(&c, paths, 1, 0));
	CHECK(output_capture_wait_blocked(c.out, 5000));
	CHECK(cmd(&c, CMD_PAUSE, 0, 0));
	output_capture_release(c.out);
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_PAUSED, 2000, &ev));
	if (!(ev.ms >= 1440 && ev.ms <= 1560)) fprintf(stderr, "paused at %" PRIu64 " ms\n", ev.ms);
	CHECK(ev.ms >= 1440 && ev.ms <= 1560);
	/* What is left in the capture is what was heard: (66150 + the rest of the
	 * parked write) - 22050 output frames, which is the paused point at 1.5x. */
	double heard_ms = (double)captured(&c) * 1.5 * 1000 / 44100;
	CHECK(fabs((double)ev.ms - heard_ms) <= 30);
	CHECK(cmd(&c, CMD_RESUME, 0, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	drain(&c);
	CHECK(c.count[EV_ERROR] == 0);
	/* Nothing skipped or played twice beyond sonic's restart latency. */
	CHECK(labs_diff(captured(&c), 117600) <= 3072);
	ctx_free(&c);
}

static void test_engine_speed_seek_reports_track_time(void) {
	ctx_t c;
	speed_ctx(&c, NULL, "2.00");
	CHECK(cmd(&c, CMD_POSITION_EVENTS, 0, 1));
	output_capture_set_gate(c.out, 4096);
	const char *paths[] = {FIX "s16_44k_4s.wav"};
	engine_event_t ev = {0};
	CHECK(play(&c, paths, 1, 0));
	CHECK(output_capture_wait_blocked(c.out, 5000));
	CHECK(cmd(&c, CMD_SEEK, 3000, 0));
	drain(&c); /* the position at 0 */
	int before = c.count[EV_POSITION];
	output_capture_release(c.out);
	CHECK(wait_for(&c, EV_POSITION, 2000, &ev));
	CHECK(c.count[EV_POSITION] == before + 1);
	if (!(ev.ms >= 3000 && ev.ms <= 3200)) fprintf(stderr, "after the seek: %" PRIu64 " ms\n", ev.ms);
	CHECK(ev.ms >= 3000 && ev.ms <= 3200);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	ctx_free(&c);
}

/* A speed change while playing follows on from what is queued: nothing dropped,
 * and the point heard said at once, then again as the new speed is heard. */
static void test_engine_speed_change_follows_on(void) {
	ctx_t c;
	engine_config_t cfg = {.pause_close_ms = 5000, .position_event_ms = 100000};
	ctx_init(&c, &cfg);
	CHECK(cmd(&c, CMD_POSITION_EVENTS, 0, 1));
	output_capture_set_delay(c.out, 22050);
	output_capture_set_gate(c.out, 44100);
	const char *paths[] = {FIX "s16_44k_4s.wav"};
	engine_event_t ev = {0};
	CHECK(play(&c, paths, 1, 0));
	CHECK(output_capture_wait_blocked(c.out, 5000));
	CHECK(set_dsp(&c, "speed=2.00"));
	drain(&c);
	int before = c.count[EV_POSITION];
	output_capture_release(c.out);
	CHECK(wait_for(&c, EV_POSITION, 2000, &ev));
	if (!(ev.ms >= 440 && ev.ms <= 600)) fprintf(stderr, "after the change: %" PRIu64 " ms\n", ev.ms);
	CHECK(ev.ms >= 440 && ev.ms <= 600);
	CHECK(wait_for(&c, EV_POSITION, 2000, &ev));
	/* 45056 frames written at 1x. */
	if (!(ev.ms >= 1021 && ev.ms <= 1100)) fprintf(stderr, "the new speed heard: %" PRIu64 " ms\n", ev.ms);
	CHECK(ev.ms >= 1021 && ev.ms <= 1100);
	CHECK(output_capture_drops(c.out) == 0);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	drain(&c);
	CHECK(c.count[EV_POSITION] == before + 2);
	CHECK(c.count[EV_ERROR] == 0 && output_capture_opens(c.out) == 1);
	CHECK(labs_diff(captured(&c), 45056 + (176400 - 45056) / 2) <= 3072);
	ctx_free(&c);
}

/* Raises the gate and waits for the writer to park at it (not still at the last
 * one: wait_blocked alone can see that, before the writer has woken). */
static bool gate_to(ctx_t *c, size_t frames) {
	int64_t deadline = test_now_ms() + 5000;
	output_capture_set_gate(c->out, frames);
	while (captured(c) < frames && test_now_ms() < deadline) test_sleep_ms(1);
	return captured(c) >= frames && output_capture_wait_blocked(c->out, 5000);
}

static double voice_44k(long i, int ch) {
	double x = 0;
	(void)ch;
	for (int k = 1; k <= 6; k++) x += sin(2 * M_PI * 130 * k * (double)i / 44100) / k;
	return x / 2.45 * 0.5;
}

static double voice_22k(long i, int ch) {
	return voice_44k(2 * i, ch);
}

/* The largest step between two captured frames, and where; but for the first
 * and last few, where the resampler starts from silence and the file stops short. */
static double captured_step(ctx_t *c, size_t *at) {
	size_t got;
	int ch;
	const int32_t *p = output_capture_frames(c->out, &got, &ch);
	double m = 0;
	for (size_t i = 64; p && i + 64 < got; i++) {
		double s = fabs((double)p[i * (size_t)ch] - p[(i - 1) * (size_t)ch]);
		if (s > m) {
			m = s;
			*at = i;
		}
	}
	return m;
}

/* A dozen changes of speed, through 1x and back: the stream is never dropped, has no step the voice does not, every part is
 * as long as its speed makes it, and the positions only go up. rate 22050 is
 * upsampled. */
static void speed_steps(uint32_t rate) {
	static const char *const speeds[] = {"1.05", "1.10", "1.15", "1.50", "1.00", "0.50", "3.00", "1.00", "1.25", "0.95", "2.00", "1.00"};
	enum { V = sizeof speeds / sizeof speeds[0], PART = 9000 };
	const int f = rate == 44100 ? 1 : 2;
	const long frames = 6 * (long)rate;
	char path[32];
	CHECK(write_wav(path, rate, 2, frames, f == 1 ? voice_44k : voice_22k));
	ctx_t c;
	engine_config_t cfg = {.pause_close_ms = 5000, .position_event_ms = 20};
	ctx_init(&c, &cfg);
	if (f != 1) output_capture_reject_rate(c.out, rate);
	CHECK(cmd(&c, CMD_POSITION_EVENTS, 0, 1));
	output_capture_set_delay(c.out, 22050);
	output_capture_set_gate(c.out, 1);
	const char *paths[] = {path};
	CHECK(play(&c, paths, 1, 0));
	double out = 0, src = 0, speed = 1;
	size_t last = 0;
	for (int v = 0; v < V; v++) {
		CHECK(gate_to(&c, last + PART));
		drain(&c);
		size_t now = captured(&c);
		src += (double)(now - last) * speed;
		last = now;
		char text[32];
		snprintf(text, sizeof text, "speed=%s", speeds[v]);
		CHECK(set_dsp(&c, text));
		speed = atof(speeds[v]);
	}
	output_capture_release(c.out);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	drain(&c);
	CHECK(c.count[EV_ERROR] == 0 && output_capture_opens(c.out) == 1 && output_capture_drops(c.out) == 0);
	CHECK(c.position_order_ok);
	out = (double)last + (double)frames * f - src;
	/* What each write that was parked, and the stage, take over into the next part. */
	if (fabs((double)captured(&c) - out) > 12000) fprintf(stderr, "%u Hz: %zu frames, want %.0f\n", rate, captured(&c), out);
	CHECK(fabs((double)captured(&c) - out) <= 12000);
	double most = 0;
	for (long i = 1; i < 44100; i++) most = fmax(most, fabs(voice_44k(i, 0) - voice_44k(i - 1, 0)));
	most *= 2147483648.0;
	size_t at = 0;
	double step = captured_step(&c, &at);
	if (step > most * 1.05) fprintf(stderr, "%u Hz: a step of %.4f at %zu of %zu, the voice's is %.4f\n", rate, step / 2147483648.0, at, captured(&c), most / 2147483648.0);
	CHECK(step <= most * 1.05);
	ctx_free(&c);
	unlink(path);
}

static void test_engine_speed_steps_seamless(void) {
	speed_steps(44100);
}

static void test_engine_speed_steps_seamless_upsampled(void) {
	speed_steps(22050);
}

/* A voice on the left and, on the right, the place: a ramp from 0 up to 0.9 at
 * MARK_MS, so that each captured frame says which moment of the track it is (and
 * silence mixed in never a later one). */
#define MARK_MS 6000
static double marked_44k(long i, int ch) {
	return ch ? 0.9 * (double)i / (MARK_MS * 44.1) : voice_44k(i, 0);
}

static double marked_22k(long i, int ch) {
	return marked_44k(2 * i, ch);
}

/* No moment of a marked track: below all of them. */
static double below_44k(long i, int ch) {
	return ch ? -0.5 : voice_44k(i, 0);
}

/* The moment (ms) of captured frame i; the last one, the last heard, for SIZE_MAX. */
static double mark_ms(ctx_t *c, size_t i) {
	size_t got;
	int ch;
	const int32_t *p = output_capture_frames(c->out, &got, &ch);
	if (i == SIZE_MAX) i = got - 1;
	if (!p || !got || i >= got) return -1;
	return p[i * (size_t)ch + 1] / 2147483648.0 / 0.9 * MARK_MS;
}

/* The captured frames [from, to) go through the track with nothing missing and
 * nothing twice: within 64 frames (1.5 ms) the place goes neither back nor on by
 * a period of the voice (7.7 ms), the least sonic adds or takes out at once: it
 * spreads each over a period. */
static bool marks_run_on(ctx_t *c, size_t from, size_t to) {
	for (size_t i = from; i + 64 < to; i += 16) {
		double d = mark_ms(c, i + 64) - mark_ms(c, i);
		if (d < -2 || d > 1.5 * 4.5) {
			fprintf(stderr, "frame %zu: from %.1f to %.1f ms\n", i, mark_ms(c, i), mark_ms(c, i + 64));
			return false;
		}
	}
	return true;
}

/* Pauses: the place said is the one last heard, to within `tol` ms. */
static double paused_off(ctx_t *c, engine_event_t *ev) {
	drain(c);
	CHECK(cmd(c, CMD_PAUSE, 0, 0));
	output_capture_release(c->out);
	CHECK(wait_for_state(c, EV_STATE, ENGINE_PAUSED, 2000, ev));
	return (double)ev->ms - mark_ms(c, SIZE_MAX);
}

/* sonic's pitch period at most (rate / 65), rounded to ms. */
#define PERIOD_TOL 16

/* Paused with runs at two or three speeds queued: the place is the one heard,
 * at the speed it was heard at, and the resume goes on from there. The queue
 * edited meanwhile (its history's positions stale) changes nothing. */
static void test_engine_speed_pause_in_an_earlier_run(void) {
	static const struct {
		const char *speeds[3];
		size_t gate[3]; /* where each run ends, about */
		int up;
	} t[] = {
		{{"1.00", "2.00", NULL}, {30000, 38000}, 0},
		{{"2.00", "1.00", NULL}, {30000, 38000}, 0},
		{{"3.00", "1.00", NULL}, {30000, 38000}, 0},
		{{"3.00", "1.00", NULL}, {30000, 51000}, 0},
		{{"3.00", "0.50", NULL}, {30000, 38000}, 0},
		{{"0.50", "3.00", NULL}, {30000, 38000}, 0},
		{{"0.50", "3.00", NULL}, {30000, 53500}, 0},
		{{"1.00", "3.00", "1.50"}, {12000, 32000, 40000}, 0},
		{{"0.50", "1.00", "2.00"}, {12000, 32000, 40000}, 0},
		{{"3.00", "1.00", "2.00"}, {24000, 28000, 40000}, 0},
		{{"1.00", "2.00", "1.00"}, {10000, 16000, 44000}, 0},
		{{"1.00", "2.00", NULL}, {30000, 38000}, 1},
		{{"3.00", "1.00", NULL}, {30000, 38000}, 1},
		{{"0.50", "1.00", "2.00"}, {12000, 32000, 40000}, 1},
	};
	static const engine_cmd_type_t edits[] = {CMD_PAUSE /* none */, CMD_SET_SHUFFLE, CMD_MOVE, CMD_REMOVE, CMD_CLEAR};
	char path[2][32];
	CHECK(write_wav(path[0], 44100, 2, 6 * 44100, marked_44k) && write_wav(path[1], 22050, 2, 6 * 22050, marked_22k));
	for (size_t i = 0; i < sizeof t / sizeof t[0] * 5; i++) {
		const size_t v = i / 5;
		const engine_cmd_type_t edit = edits[i % 5];
		if (edit != CMD_PAUSE && v % 3 != 1) continue; /* a few of the cases */
		ctx_t c;
		engine_config_t cfg = {.pause_close_ms = 5000, .position_event_ms = 1000, .pass_frames = 1024};
		speed_ctx(&c, &cfg, t[v].speeds[0]);
		if (t[v].up) output_capture_reject_rate(c.out, 22050);
		output_capture_set_delay(c.out, 22050);
		output_capture_set_gate(c.out, 1);
		const char *one = path[t[v].up], *paths[] = {one, FIX "s16_48k.flac", FIX "s24_44k.flac", FIX "s16_48k.flac"};
		CHECK(play(&c, paths, 4, 0));
		int runs = t[v].speeds[2] ? 3 : 2;
		for (int k = 0; k < runs; k++) {
			CHECK(gate_to(&c, t[v].gate[k]));
			if (k + 1 == runs) break;
			char text[32];
			snprintf(text, sizeof text, "speed=%s", t[v].speeds[k + 1]);
			CHECK(set_dsp(&c, text));
		}
		if (edit == CMD_SET_SHUFFLE || edit == CMD_CLEAR) CHECK(cmd(&c, edit, 0, 1));
		else if (edit != CMD_PAUSE) CHECK(cmd_at(&c, edit, 2, 3));
		engine_event_t ev = {0};
		double off = paused_off(&c, &ev);
		if (fabs(off) > PERIOD_TOL) fprintf(stderr, "case %zu, edit %d: paused at %" PRIu64 " ms, %.1f off\n", v, (int)edit, ev.ms, off);
		CHECK(fabs(off) <= PERIOD_TOL && ev.index == 0);
		CHECK(output_capture_drops(c.out) == 1);
		size_t heard = captured(&c);
		CHECK(marks_run_on(&c, 64, heard));
		CHECK(cmd(&c, CMD_RESUME, 0, 0));
		CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
		/* (The resampler, at speed, starts from silence.) */
		double on = mark_ms(&c, heard + 64) - (double)ev.ms;
		if (on < 0 || on > 6) fprintf(stderr, "case %zu: resumed %.1f ms on\n", v, on);
		CHECK(on >= 0 && on <= 6 && marks_run_on(&c, heard + 64, heard + 20000));
		ctx_free(&c);
	}
	unlink(path[0]);
	unlink(path[1]);
}

/* As many changes as can be queued, one a pass: each run is still known, so the
 * place heard is right wherever in them it is. */
static void test_engine_speed_changes_every_pass(void) {
	static const char *const speeds[] = {"3.00", "1.00", "0.50", "2.00", "3.00", "0.50"};
	char path[32];
	CHECK(write_wav(path, 44100, 2, 6 * 44100, marked_44k));
	for (int n = 4; n <= 24; n += 4) {
		ctx_t c;
		engine_config_t cfg = {.pause_close_ms = 5000, .position_event_ms = 1000, .pass_frames = 1024};
		ctx_init(&c, &cfg);
		output_capture_set_delay(c.out, 22050);
		const char *paths[] = {path};
		output_capture_set_gate(c.out, 22050);
		CHECK(play(&c, paths, 1, 0));
		CHECK(output_capture_wait_blocked(c.out, 5000));
		for (int k = 0; k < n; k++) {
			char text[32];
			snprintf(text, sizeof text, "speed=%s", speeds[k % 6]);
			CHECK(set_dsp(&c, text));
			CHECK(gate_to(&c, captured(&c) + 1100));
		}
		engine_event_t ev = {0};
		double off = paused_off(&c, &ev);
		if (fabs(off) > PERIOD_TOL) fprintf(stderr, "%d changes: paused at %" PRIu64 " ms, %.1f off\n", n, ev.ms, off);
		CHECK(fabs(off) <= PERIOD_TOL);
		CHECK(marks_run_on(&c, 64, captured(&c)));
		ctx_free(&c);
	}
	unlink(path);
}

/* A change in the track's last moments loses nothing of its end, and the next
 * track follows on. */
static void test_engine_speed_change_at_the_end(void) {
	static const char *const speeds[][2] = {{"0.50", "2.00"}, {"0.50", "3.00"}, {"3.00", "0.50"}, {"2.00", "1.00"}, {"1.00", "2.00"}};
	enum { FRAMES = 44100 };
	char path[32], next[32];
	CHECK(write_wav(path, 44100, 2, FRAMES, marked_44k) && write_wav(next, 44100, 2, FRAMES, below_44k));
	for (size_t i = 0; i < sizeof speeds / sizeof speeds[0]; i++) {
		for (int back = 200; back <= 3200; back += 500) {
			ctx_t c;
			engine_config_t cfg = {.pause_close_ms = 5000, .position_event_ms = 1000, .pass_frames = 1024};
			speed_ctx(&c, &cfg, speeds[i][0]);
			double x = atof(speeds[i][0]);
			output_capture_set_gate(c.out, (size_t)((FRAMES - back) / x));
			const char *paths[] = {path, next};
			CHECK(play(&c, paths, 2, 0));
			CHECK(output_capture_wait_blocked(c.out, 5000));
			char text[32];
			snprintf(text, sizeof text, "speed=%s", speeds[i][1]);
			CHECK(set_dsp(&c, text));
			output_capture_release(c.out);
			CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
			/* The stage ends a track over silence, so the last periods are judged by
			 * the latest moment heard alone. */
			size_t n = captured(&c), join = 64, late = 0;
			double end = 0;
			for (; join < n && mark_ms(&c, join) > -100; join++) {
				end = fmax(end, mark_ms(&c, join));
				if (end < 960) late = join;
			}
			if (end < 1000 - PERIOD_TOL) fprintf(stderr, "%s to %s, %d frames before the end: it ends at %.1f ms\n", speeds[i][0], speeds[i][1], back, end);
			CHECK(end >= 1000 - PERIOD_TOL && join < n);
			CHECK(marks_run_on(&c, 64, late));
			ctx_free(&c);
		}
	}
	unlink(path);
	unlink(next);
}

/* A seek, then a change of speed before what the output held is gone: on an
 * output that keeps it (Bluetooth), or cut under ambient. The place is never
 * before the one asked for. */
static void test_engine_speed_change_after_a_seek(void) {
	static const char *const speeds[][2] = {{"1.00", "2.00"}, {"2.00", "1.00"}, {"2.00", "3.00"}, {"1.00", "1.00"}};
	char path[32];
	CHECK(write_wav(path, 44100, 2, 6 * 44100, marked_44k));
	for (int i = 0; i < 16; i++) {
		const bool amb = i & 1, later = i & 2;
		const char *const *sp = speeds[i / 4];
		ctx_t c;
		engine_config_t cfg = {.pause_close_ms = 5000, .position_event_ms = 1000, .pass_frames = 1024};
		speed_ctx(&c, &cfg, sp[0]);
		output_capture_set_delay(c.out, 22050);
		output_capture_keep_drops(c.out, !amb);
		output_capture_set_gate(c.out, 30000);
		if (amb) CHECK(engine_set_ambient(c.e, &(engine_ambient_t){.kind = AMB_WHITE, .gain_db10 = -600}));
		const char *paths[] = {path};
		CHECK(play(&c, paths, 1, 0));
		CHECK(output_capture_wait_blocked(c.out, 5000));
		CHECK(cmd(&c, CMD_SEEK, 3000, 0));
		char text[32];
		snprintf(text, sizeof text, "speed=%s", sp[1]);
		if (later) CHECK(gate_to(&c, amb ? 14000 : 36000)); /* (a cut takes the queue back) */
		CHECK(set_dsp(&c, text));
		CHECK(gate_to(&c, amb ? 16000 : 40000));
		engine_event_t ev = {0};
		CHECK(cmd(&c, CMD_PAUSE, 0, 0));
		if (amb) CHECK(engine_set_ambient(c.e, &(engine_ambient_t){.kind = AMB_OFF, .at_once = true}));
		output_capture_release(c.out);
		CHECK(wait_for_state(&c, EV_STATE, ENGINE_PAUSED, 2000, &ev));
		if (ev.ms < 3000 || ev.ms > 3400) fprintf(stderr, "case %d: paused at %" PRIu64 " ms\n", i, ev.ms);
		CHECK(ev.ms >= 3000 && ev.ms <= 3400);
		ctx_free(&c);
	}
	unlink(path);
}

/* A speed changed just before or after a gapless switch, paused while the end
 * of the track before is still heard: that track, at its place; and once it has
 * played, the new one at its own. */
static void test_engine_speed_change_pause_about_a_switch(void) {
	static const struct {
		const char *from, *to;
		size_t change, pause; /* frames */
		long index;
	} t[] = {
		{"1.00", "1.50", 48000, 56000, 0}, /* after the switch, at 44100 */
		{"1.00", "1.50", 48000, 72000, 1},
		{"2.00", "1.00", 18000, 34000, 0}, /* before it; heard at 2x */
		{"2.00", "1.00", 18000, 43000, 0}, /* heard at 1x */
		{"2.00", "1.00", 18000, 56000, 1},
		{"3.00", "2.00", 12000, 36000, 0},
	};
	char path[32];
	CHECK(write_wav(path, 44100, 2, 44100, marked_44k));
	for (size_t i = 0; i < sizeof t / sizeof t[0]; i++) {
		ctx_t c;
		engine_config_t cfg = {.pause_close_ms = 5000, .position_event_ms = 1000, .pass_frames = 1024};
		speed_ctx(&c, &cfg, t[i].from);
		output_capture_set_delay(c.out, 22050);
		output_capture_set_gate(c.out, t[i].change);
		const char *paths[] = {path, path, path, path};
		CHECK(play(&c, paths, 4, 0));
		CHECK(output_capture_wait_blocked(c.out, 5000));
		char text[32];
		snprintf(text, sizeof text, "speed=%s", t[i].to);
		CHECK(set_dsp(&c, text));
		CHECK(gate_to(&c, t[i].pause));
		drain(&c);
		engine_event_t ev = {0};
		int tracks = c.ntracks;
		paused_off(&c, &ev);
		/* An earlier track is loaded again at its place, and said. */
		if (t[i].index != c.tracks[tracks - 1]) CHECK(wait_for(&c, EV_TRACK, 2000, &ev));
		double want = mark_ms(&c, SIZE_MAX);
		if (ev.index != t[i].index || fabs((double)ev.ms - want) > PERIOD_TOL)
			fprintf(stderr, "case %zu: track %ld paused at %" PRIu64 " ms, heard %.0f\n", i, ev.index, ev.ms, want);
		CHECK(ev.index == t[i].index && fabs((double)ev.ms - want) <= PERIOD_TOL);
		ctx_free(&c);
	}
	unlink(path);
}

/* What the app's clock goes by: each event says the speed heard, so a new one
 * only once what was queued has played; and it is said then even when the event
 * before is still to be taken. */
static void test_engine_speed_said_when_heard(void) {
	for (int hold = 0; hold < 2; hold++) {
		ctx_t c;
		engine_config_t cfg = {.pause_close_ms = 5000, .position_event_ms = 100000, .pass_frames = 1024};
		speed_ctx(&c, &cfg, "2.00");
		CHECK(cmd(&c, CMD_POSITION_EVENTS, 0, 1));
		output_capture_set_delay(c.out, 22050);
		output_capture_set_gate(c.out, 40000);
		const char *paths[] = {FIX "s16_44k_4s.wav"};
		engine_event_t ev = {0};
		CHECK(play(&c, paths, 1, 0));
		CHECK(wait_for(&c, EV_TRACK, 2000, &ev) && ev.speed_x100 == 200);
		CHECK(output_capture_wait_blocked(c.out, 5000));
		drain(&c);
		CHECK(set_dsp(&c, "speed=1.00"));
		CHECK(gate_to(&c, 58000)); /* the change is written, not heard */
		if (!hold) {
			CHECK(wait_for(&c, EV_POSITION, 1000, &ev) && ev.speed_x100 == 200);
			drain(&c);
			CHECK(c.count[EV_POSITION] == 2);
		}
		CHECK(gate_to(&c, 70000)); /* and heard */
		CHECK(wait_for(&c, EV_POSITION, 1000, &ev));
		if (hold) {
			CHECK(ev.speed_x100 == 200); /* the one held up */
			CHECK(gate_to(&c, 74000));
			CHECK(wait_for(&c, EV_POSITION, 1000, &ev));
		}
		CHECK(ev.speed_x100 == 100);
		int said = c.count[EV_POSITION];
		CHECK(gate_to(&c, 80000));
		drain(&c);
		CHECK(c.count[EV_POSITION] == said); /* once */
		output_capture_release(c.out);
		ctx_free(&c);
	}
}

/* 2x, 1x and 2x again, all queued: the 1x between is said too, though the speed
 * heard at first is already the one set. */
static void test_engine_speed_said_for_each_run(void) {
	ctx_t c;
	engine_config_t cfg = {.pause_close_ms = 5000, .position_event_ms = 100000, .pass_frames = 1024};
	speed_ctx(&c, &cfg, "2.00");
	CHECK(cmd(&c, CMD_POSITION_EVENTS, 0, 1));
	output_capture_set_delay(c.out, 22050);
	output_capture_set_gate(c.out, 30000);
	const char *paths[] = {FIX "s16_44k_4s.wav"};
	CHECK(play(&c, paths, 1, 0));
	CHECK(output_capture_wait_blocked(c.out, 5000));
	CHECK(set_dsp(&c, "speed=1.00"));
	CHECK(gate_to(&c, 40000));
	CHECK(set_dsp(&c, "speed=2.00"));
	CHECK(gate_to(&c, 48000));
	drain(&c);
	engine_event_t ev = {0};
	CHECK(gate_to(&c, 57000));
	CHECK(wait_for(&c, EV_POSITION, 1000, &ev) && ev.speed_x100 == 100);
	CHECK(gate_to(&c, 70000));
	CHECK(wait_for(&c, EV_POSITION, 1000, &ev) && ev.speed_x100 == 200);
	output_capture_release(c.out);
	ctx_free(&c);
}

/* Speed, preamp and EQ changed at once: the output goes on, nothing dropped. */
static void test_engine_speed_change_with_the_eq(void) {
	ctx_t c;
	speed_ctx(&c, NULL, "1.50");
	output_capture_set_delay(c.out, 22050);
	output_capture_set_gate(c.out, 30000);
	const char *paths[] = {FIX "s16_44k_4s.wav"};
	CHECK(play(&c, paths, 1, 0));
	CHECK(output_capture_wait_blocked(c.out, 5000));
	dsp_settings_t s = dsp_settings_neutral();
	s.rg = RG_TRACK;
	s.eq.enabled = true;
	s.eq.bands[0] = (dsp_eq_band_t){true, DSP_EQ_PEAK, 1000, 60, 100};
	double want = 30000, src = 176400 - 30000 * 1.5;
	static const int speeds[] = {200, 100, 125};
	for (int k = 0; k < 3; k++) {
		s.speed_x100 = (uint16_t)speeds[k];
		s.eq.bands[0].gain_tdb = (int16_t)(60 - 40 * k);
		CHECK(engine_set_dsp(c.e, &s));
		double part = k < 2 ? 20000 : src * 100 / speeds[k];
		want += part;
		src -= part * speeds[k] / 100;
		if (k < 2) CHECK(gate_to(&c, (size_t)want));
	}
	output_capture_release(c.out);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	drain(&c);
	CHECK(c.count[EV_ERROR] == 0 && output_capture_drops(c.out) == 0 && output_capture_opens(c.out) == 1);
	CHECK(labs_diff(captured(&c), (long)want) <= 5000);
	ctx_free(&c);
}

/* The device fails, or goes, as what the stage held is written for a change of
 * speed: stopped with the error, or paused at the point heard and the resume at
 * the new speed. */
static void test_engine_speed_change_write_failure(void) {
	char path[32];
	CHECK(write_wav(path, 44100, 2, 6 * 44100, marked_44k));
	for (int i = 0; i < 4; i++) {
		const bool gone = i & 1, to_1x = i & 2;
		ctx_t c;
		speed_ctx(&c, NULL, "3.00");
		output_capture_set_gate(c.out, 22050);
		const char *paths[] = {path};
		engine_event_t ev = {0};
		CHECK(play(&c, paths, 1, 0));
		CHECK(output_capture_wait_blocked(c.out, 5000));
		CHECK(set_dsp(&c, to_1x ? "speed=1.00" : "speed=2.00"));
		if (gone) output_capture_gone_writes(c.out, true);
		else output_capture_fail_writes(c.out, true);
		output_capture_release(c.out);
		CHECK(wait_for_state(&c, EV_STATE, gone ? ENGINE_PAUSED : ENGINE_STOPPED, 2000, &ev));
		if (gone) {
			CHECK(fabs((double)ev.ms - mark_ms(&c, SIZE_MAX)) <= PERIOD_TOL);
			output_capture_gone_writes(c.out, false);
			size_t before = captured(&c);
			CHECK(cmd(&c, CMD_RESUME, 0, 0));
			CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
			long want = (long)((6000 - (double)ev.ms) * 44.1) / (to_1x ? 1 : 2);
			CHECK(labs_diff(captured(&c) - before, want) <= (to_1x ? 100 : 3072));
		}
		ctx_free(&c);
	}
	unlink(path);
}

/* 22050 Hz refused: speed runs before the upsampler. */
static void test_engine_speed_with_upsampling(void) {
	ctx_t c;
	speed_ctx(&c, NULL, "2.00");
	output_capture_reject_rate(c.out, 22050);
	const char *paths[] = {FIX "s16_22k_2s.wav"};
	CHECK(play(&c, paths, 1, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	drain(&c);
	CHECK(c.count[EV_ERROR] == 0);
	CHECK(output_capture_opens(c.out) == 1);
	if (output_capture_opens(c.out) == 1) CHECK(output_capture_format(c.out, 0).rate == 44100);
	CHECK(labs_diff(captured(&c), 44100) <= 882);
	ctx_free(&c);
}

/* 0.5x on an 11025 Hz source, upsampled x4: 11025, 22050 and 33075 Hz are
 * refused (the R1 refuses the first two; 33075 is not measured), so the
 * output opens at 44100. It is twice the
 * source's length, in output frames 2 x 4 x 22050, within two of sonic's
 * longest pitch periods (PICOLA moves in whole periods, at the start and at the
 * flush): 2 x 169 frames (11025 / 65) x 2 (at 0.5x) x 4 (the factor), 61 ms.
 * Positions are in track time: never past 2000 ms, though the output lasts 4 s. */
static void test_engine_speed_half_upsampled_x4(void) {
	ctx_t c;
	engine_config_t cfg = {.pause_close_ms = 5000, .position_event_ms = 100};
	speed_ctx(&c, &cfg, "0.50");
	output_capture_reject_rate(c.out, 11025);
	output_capture_reject_rate(c.out, 22050);
	output_capture_reject_rate(c.out, 33075);
	CHECK(cmd(&c, CMD_POSITION_EVENTS, 0, 1));
	const char *paths[] = {FIX "s16_11k_2s.wav"};
	engine_event_t ev;
	CHECK(play(&c, paths, 1, 0));
	CHECK(wait_for(&c, EV_TRACK, 2000, &ev));
	CHECK(ev.duration_ms == 2000 && ev.format.rate == 11025 && !ev.bit_perfect);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	drain(&c);
	CHECK(c.count[EV_ERROR] == 0);
	CHECK(output_capture_opens(c.out) == 1);
	if (output_capture_opens(c.out) == 1) CHECK(output_capture_format(c.out, 0).rate == 44100);
	CHECK(labs_diff(captured(&c), 2 * 4 * 22050) <= 2 * 169 * 2 * 4);
	CHECK(c.npositions >= 2 && c.position_order_ok);
	for (int i = 0; i < c.npositions; i++) CHECK(c.positions[i] <= 2000);
	CHECK(c.npositions && c.positions[c.npositions - 1] >= 1500);
	ctx_free(&c);
}

static void test_engine_speed_gapless_album(void) {
	ctx_t c;
	speed_ctx(&c, NULL, "1.50");
	const char *paths[] = {FIX "album_1.flac", FIX "album_2.flac", FIX "album_3.flac"};
	CHECK(play(&c, paths, 3, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	drain(&c);
	CHECK(c.count[EV_ERROR] == 0);
	CHECK(c.ntracks == 3);
	CHECK(output_capture_opens(c.out) == 1);
	CHECK(labs_diff(captured(&c), 88200) <= 3072);
	ctx_free(&c);

	/* A book at 22050 Hz, refused: the resampler runs on across the join. */
	speed_ctx(&c, NULL, "1.50");
	output_capture_reject_rate(c.out, 22050);
	const char *book[] = {FIX "book_1.flac", FIX "book_2.flac"};
	CHECK(play(&c, book, 2, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	drain(&c);
	CHECK(c.count[EV_ERROR] == 0);
	CHECK(c.ntracks == 2);
	CHECK(output_capture_opens(c.out) == 1);
	CHECK(labs_diff(captured(&c), 2 * 66150 * 2 / 3) <= 2 * 3072);
	ctx_free(&c);
}

/* Back to 1x mid-track: what follows is on the speed-1 path, so from there
 * the samples are the track's own again. */
static void test_engine_speed_back_to_1x_is_bit_perfect(void) {
	ctx_t c;
	speed_ctx(&c, NULL, "2.00");
	ref_t ref = load_ref(FIX "s16_44k_4s.wav");
	output_capture_set_gate(c.out, 22050);
	const char *paths[] = {FIX "s16_44k_4s.wav"};
	CHECK(play(&c, paths, 1, 0));
	CHECK(output_capture_wait_blocked(c.out, 5000));
	CHECK(set_dsp(&c, "speed=1.00"));
	output_capture_release(c.out);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	drain(&c);
	CHECK(c.count[EV_ERROR] == 0);
	CHECK(output_capture_opens(c.out) == 1);
	CHECK(c.ntracks == 2 && !c.track_bp[0] && c.track_bp[1]);
	CHECK(tail_equals(&c, &ref, ref.frames - 100000, 100000));
	free(ref.pcm);
	ctx_free(&c);
}

/* A sink that takes at most 333 frames a write and counts them. */
typedef struct {
	output_t base;
	atomic_long total;
} short_sink_t;

static out_open_t ss_open(output_t *o, const out_format_t *f) {
	(void)o;
	(void)f;
	return OUT_OK;
}

static long ss_write(output_t *o, const int32_t *p, long n) {
	(void)p;
	short_sink_t *k = (short_sink_t *)o;
	long w = n < 333 ? n : 333;
	atomic_fetch_add(&k->total, w);
	return w;
}

static long ss_delay(output_t *o) {
	(void)o;
	return 0;
}

static const struct output_ops short_ops = {
	.open = ss_open, .write = ss_write, .delay = ss_delay, .drop = sink_nop, .drain = sink_nop, .close = sink_nop,
	.destroy = sink_nop};

/* Short writes at speed: each stretched block is written whole, from where
 * the last write stopped, never decoded again. */
static void test_engine_speed_short_writes(void) {
	short_sink_t k = {.base.ops = &short_ops};
	atomic_init(&k.total, 0);
	ctx_t c;
	memset(&c, 0, sizeof c);
	c.position_order_ok = true;
	c.e = engine_create(&k.base, NULL);
	CHECK(c.e != NULL);
	CHECK(set_dsp(&c, "speed=1.50"));
	const char *paths[] = {FIX "s16_44k_4s.wav"};
	CHECK(play(&c, paths, 1, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	drain(&c);
	CHECK(c.count[EV_ERROR] == 0);
	CHECK(labs(atomic_load(&k.total) - 117600) <= 3072);
	engine_destroy(c.e);
}

static void test_engine_speed_restore_position(void) {
	ctx_t c;
	speed_ctx(&c, NULL, "1.50");
	CHECK(cmd(&c, CMD_POSITION_EVENTS, 0, 1));
	const char *paths[] = {FIX "s16_44k_4s.wav"};
	engine_event_t ev = {0};
	CHECK(restore(&c, paths, 1, 0, 1000));
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_PAUSED, 2000, &ev));
	CHECK(ev.ms == 1000);
	CHECK(cmd(&c, CMD_RESUME, 0, 0));
	CHECK(wait_for(&c, EV_POSITION, 2000, &ev));
	CHECK(ev.ms >= 1000 && ev.ms <= 1100);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	drain(&c);
	CHECK(c.count[EV_ERROR] == 0);
	CHECK(labs_diff(captured(&c), (176400 - 44100) * 2 / 3) <= 3072);
	ctx_free(&c);
}

/* Paused just after a gapless switch, with the end of the first track still
 * queued: the point is in that track, at the place heard. */
static void test_engine_speed_pause_after_gapless_switch(void) {
	ctx_t c;
	speed_ctx(&c, NULL, "1.50");
	output_capture_set_delay(c.out, 22050);
	output_capture_set_gate(c.out, 41322 * 2 / 3 + 2048); /* just into album_2 */
	const char *paths[] = {FIX "album_1.flac", FIX "album_2.flac", FIX "album_3.flac"};
	engine_event_t ev = {0};
	CHECK(play(&c, paths, 3, 0));
	CHECK(output_capture_wait_blocked(c.out, 5000));
	drain(&c);
	CHECK(cmd(&c, CMD_PAUSE, 0, 0));
	output_capture_release(c.out);
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_PAUSED, 2000, NULL));
	CHECK(wait_for(&c, EV_TRACK, 2000, &ev));
	CHECK(ev.index == 0);
	double heard_ms = (double)captured(&c) * 1.5 * 1000 / 44100;
	if (!(fabs((double)ev.ms - heard_ms) <= 30))
		fprintf(stderr, "paused in track %ld at %" PRIu64 " ms, heard %.0f\n", ev.index, ev.ms, heard_ms);
	CHECK(fabs((double)ev.ms - heard_ms) <= 30);
	CHECK(cmd(&c, CMD_RESUME, 0, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	drain(&c);
	CHECK(c.count[EV_ERROR] == 0);
	CHECK(labs_diff(captured(&c), 88200) <= 3072);
	ctx_free(&c);
}

/* A write that fails at 2x: the error and the STOPPED carry the point heard
 * (written less queued), not counting the block the failed write held. */
static void test_engine_speed_write_failure_keeps_heard_position(void) {
	ctx_t c;
	speed_ctx(&c, NULL, "2.00");
	output_capture_set_delay(c.out, 4800);
	output_capture_set_gate(c.out, 24000);
	const char *paths[] = {FIX "s16_44k_4s.wav"};
	engine_event_t ev = {0}, err = {0};
	CHECK(play(&c, paths, 1, 0));
	CHECK(output_capture_wait_blocked(c.out, 5000));
	output_capture_fail_writes(c.out, true);
	output_capture_release(c.out);
	CHECK(wait_for(&c, EV_ERROR, 2000, &err));
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_STOPPED, 2000, &ev));
	double heard_ms = (double)captured(&c) * 2 * 1000 / 44100;
	if (!(fabs((double)err.ms - heard_ms) <= 25)) fprintf(stderr, "failed at %" PRIu64 " ms, heard %.0f\n", err.ms, heard_ms);
	CHECK(err.index == 0 && fabs((double)err.ms - heard_ms) <= 25);
	CHECK(ev.index == 0 && ev.ms == err.ms);
	ctx_free(&c);
}

/* Below 8000 Hz the speed stage cannot run: such a track plays at 1x (here
 * still bit-perfect), with no error, and the next track at the speed chosen.
 * A change while one plays applies everything else (the EQ), never dropping
 * the whole change. */
static void test_engine_speed_low_rate_plays_at_1x(void) {
	char low[32];
	CHECK(write_wav(low, 6000, 2, 6000, speech_like));
	ctx_t c;
	speed_ctx(&c, NULL, "1.50");
	const char *paths[] = {low, FIX "s16_48k.flac"};
	CHECK(play(&c, paths, 2, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	drain(&c);
	CHECK(c.count[EV_ERROR] == 0);
	CHECK(c.ntracks == 2 && c.track_bp[0] && !c.track_bp[1]);
	CHECK(output_capture_opens(c.out) == 2);
	ref_t ref = load_ref(low);
	CHECK(ref.frames == 6000 && range_equals(&c, 0, &ref, 0, 6000));
	CHECK(labs_diff(captured(&c), 6000 + 32000) <= 1024);
	ctx_free(&c);

	ctx_init(&c, NULL);
	output_capture_set_gate(c.out, 2048);
	const char *one[] = {low};
	engine_event_t ev = {0};
	CHECK(play(&c, one, 1, 0));
	CHECK(output_capture_wait_blocked(c.out, 5000));
	CHECK(set_dsp(&c, "eq=bass speed=1.50"));
	output_capture_release(c.out);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	drain(&c);
	CHECK(c.count[EV_ERROR] == 0);
	CHECK(captured(&c) == 6000);
	CHECK(c.ntracks == 2 && c.track_bp[0] && !c.track_bp[1] && c.track_gain[1] < 0);
	/* The speed was kept for the next track. */
	const char *next[] = {FIX "s16_48k.flac"};
	size_t before = captured(&c);
	CHECK(play(&c, next, 1, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, &ev));
	CHECK(labs_diff(captured(&c) - before, 32000) <= 1024);
	free(ref.pcm);
	ctx_free(&c);
	unlink(low);
}

/* A sink that keeps no audio: it counts the frames written and finds the
 * first 32 frames of silence after a tone (the marker). From the marker on,
 * everything written counts as queued, so the point heard is the marker; the
 * write that finds it parks until marker_release. */
typedef struct {
	output_t base;
	pthread_mutex_t mu;
	pthread_cond_t cv;
	uint64_t total, run, marker;
	bool found, parked, released;
} marker_sink_t;

static out_open_t ms_open(output_t *o, const out_format_t *f) {
	(void)o;
	return f->channels == 2 ? OUT_OK : OUT_EFORMAT;
}

static long ms_write(output_t *o, const int32_t *p, long n) {
	marker_sink_t *m = (marker_sink_t *)o;
	pthread_mutex_lock(&m->mu);
	for (long i = 0; i < n; i++, m->total++) {
		if (m->found) continue;
		bool quiet = labs((long)p[2 * i]) < (256L << 16) && labs((long)p[2 * i + 1]) < (256L << 16);
		m->run = quiet ? m->run + 1 : 0;
		if (m->run == 32 && m->total > 8000) {
			m->found = true;
			m->marker = m->total - 31;
		}
	}
	if (m->found && !m->parked) {
		m->parked = true;
		pthread_cond_broadcast(&m->cv);
		while (!m->released) pthread_cond_wait(&m->cv, &m->mu);
	}
	pthread_mutex_unlock(&m->mu);
	return n;
}

static long ms_delay(output_t *o) {
	marker_sink_t *m = (marker_sink_t *)o;
	pthread_mutex_lock(&m->mu);
	long d = m->found ? (long)(m->total - m->marker) : 0;
	pthread_mutex_unlock(&m->mu);
	return d;
}

static const struct output_ops marker_ops = {
	.open = ms_open, .write = ms_write, .delay = ms_delay, .drop = sink_nop, .drain = sink_nop, .close = sink_nop,
	.destroy = sink_nop};

static double tone_then_silence(long i, int ch) {
	(void)ch;
	if (i >= 60L * 8000) return 0; /* the marker: 60 s */
	double t = (double)i / 8000;
	return 0.5 * sin(2 * M_PI * 150 * t) + 0.2 * sin(2 * M_PI * 450 * t);
}

/* One minute at 8 kHz played at 3x: the pause at a landmark 60 s in lands
 * on it, so positions do not drift with sonic's output length. */
static void test_engine_speed_no_drift(void) {
	char path[32];
	CHECK(write_wav(path, 8000, 1, 65L * 8000, tone_then_silence));
	marker_sink_t m;
	memset(&m, 0, sizeof m);
	m.base.ops = &marker_ops;
	pthread_mutex_init(&m.mu, NULL);
	pthread_cond_init(&m.cv, NULL);
	ctx_t c;
	memset(&c, 0, sizeof c);
	c.position_order_ok = true;
	c.e = engine_create(&m.base, NULL);
	CHECK(c.e != NULL);
	CHECK(set_dsp(&c, "speed=3.00"));
	const char *paths[] = {path};
	CHECK(play(&c, paths, 1, 0));
	pthread_mutex_lock(&m.mu);
	struct timespec dl;
	clock_gettime(CLOCK_REALTIME, &dl);
	dl.tv_sec += 60;
	while (!m.parked && pthread_cond_timedwait(&m.cv, &m.mu, &dl) == 0) continue;
	bool parked = m.parked;
	uint64_t marker = m.marker;
	pthread_mutex_unlock(&m.mu);
	CHECK(parked);
	engine_event_t ev = {0};
	if (parked) {
		CHECK(cmd(&c, CMD_PAUSE, 0, 0));
		pthread_mutex_lock(&m.mu);
		m.released = true;
		pthread_cond_broadcast(&m.cv);
		pthread_mutex_unlock(&m.mu);
		CHECK(wait_for_state(&c, EV_STATE, ENGINE_PAUSED, 5000, &ev));
		if (!(ev.ms >= 60000 - 60 && ev.ms <= 60000 + 60))
			fprintf(stderr, "paused at %" PRIu64 " ms, the marker is at 60000\n", ev.ms);
		CHECK(ev.ms >= 60000 - 60 && ev.ms <= 60000 + 60);
		CHECK(60000.0 - marker * 3 * 1000.0 / 8000 > 100);
	}
	engine_destroy(c.e);
	pthread_cond_destroy(&m.cv);
	pthread_mutex_destroy(&m.mu);
	unlink(path);
}

/* --- the queue: jump, move, remove, EV_QUEUE ----------------------------- */

/* A sink that keeps nothing and takes `ms` per write: playback that moves on
 * at a steady pace, however long the run. */
typedef struct {
	output_t base;
	int ms;
} pace_t;

static out_open_t pace_open(output_t *o, const out_format_t *f) {
	(void)o;
	(void)f;
	return OUT_OK;
}

static long pace_write(output_t *o, const int32_t *p, long n) {
	(void)p;
	test_sleep_ms(((pace_t *)o)->ms);
	return n;
}

static long pace_delay(output_t *o) {
	(void)o;
	return 0;
}

static void pace_destroy(output_t *o) {
	free(o);
}

static const struct output_ops pace_ops = {.open = pace_open, .write = pace_write, .delay = pace_delay,
										   .drop = sink_nop, .drain = sink_nop, .close = sink_nop,
										   .destroy = pace_destroy};

/* A ctx on a pace sink (captured() and the like do not apply). */
static void ctx_init_paced(ctx_t *c, int ms) {
	memset(c, 0, sizeof *c);
	c->position_order_ok = true;
	pace_t *p = calloc(1, sizeof *p);
	CHECK(p);
	p->base.ops = &pace_ops;
	p->ms = ms;
	c->out = &p->base;
	c->e = engine_create(c->out, NULL);
	CHECK(c->e);
}

static uint32_t test_rand(uint32_t *s) {
	uint32_t x = *s;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	return *s = x;
}

static bool same_queue(const playqueue_t *a, const playqueue_t *b) {
	return a->n == b->n && (a->n == 0 || (memcmp(a->order, b->order, a->n * sizeof *a->order) == 0 &&
										   memcmp(a->list, b->list, a->n * sizeof *a->list) == 0));
}

/* Every track index distinct and below n, in both arrays. */
static bool valid_queue(const playqueue_t *q, size_t n) {
	bool seen[64] = {false}, seen_list[64] = {false};
	if (n > 64 || q->n > n || (q->n && q->pos >= q->n)) return false;
	for (size_t i = 0; i < q->n; i++) {
		if (q->order[i] >= n || seen[q->order[i]] || q->list[i] >= n || seen_list[q->list[i]]) return false;
		seen[q->order[i]] = seen_list[q->list[i]] = true;
	}
	for (size_t i = 0; i < n; i++)
		if (seen[i] != seen_list[i]) return false;
	return true;
}

/* A jump plays the queue position, from PAUSED and from STOPPED; one out of
 * range changes nothing. */
static void test_engine_jump_plays(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	const char *paths[] = {FIX "album_1.flac", FIX "album_2.flac", FIX "album_3.flac"};
	engine_event_t ev;
	CHECK(restore(&c, paths, 3, 0, 0));
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_PAUSED, 2000, NULL));
	CHECK(cmd_at(&c, CMD_JUMP, 2, 0));
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_PLAYING, 2000, NULL));
	CHECK(wait_for(&c, EV_TRACK, 2000, &ev) && ev.index == 2 && ev.state == ENGINE_PLAYING);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));

	CHECK(cmd(&c, CMD_STOP, 0, 0));
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_STOPPED, 2000, NULL));
	CHECK(cmd_at(&c, CMD_JUMP, 1, 0));
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_PLAYING, 2000, NULL));
	CHECK(wait_for(&c, EV_TRACK, 2000, &ev) && ev.index == 1);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_STOPPED, 2000, NULL)); /* said just after it */
	drain(&c);

	int tracks = c.ntracks, states = c.count[EV_STATE];
	uint64_t queues = c.queue_seq;
	CHECK(cmd_at(&c, CMD_JUMP, 9, 0));
	CHECK(cmd(&c, CMD_STOP, 0, 0));
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_STOPPED, 2000, NULL));
	drain(&c);
	CHECK(c.ntracks == tracks && c.count[EV_STATE] == states + 1 && c.queue_seq == queues);
	ctx_free(&c);
}

/* Album tracks A, B, C; while A plays, `edit` changes the queue. The output
 * is A then C, joined gaplessly as a play of {A, C} gives. */
static void edit_next_gapless(engine_cmd_type_t type, size_t pos, size_t to, const long *want, int nwant) {
	ctx_t c;
	ctx_init(&c, NULL);
	ref_t a = load_ref(FIX "album_1.flac"), b = load_ref(FIX "album_2.flac"), cc = load_ref(FIX "album_3.flac");
	const char *paths[] = {FIX "album_1.flac", FIX "album_2.flac", FIX "album_3.flac"};
	output_capture_set_gate(c.out, 4096);
	CHECK(play(&c, paths, 3, 0));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	CHECK(cmd_at(&c, type, pos, to));
	output_capture_release(c.out);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	drain(&c);
	CHECK(c.queue_seq == 2);
	CHECK(c.ntracks == nwant);
	for (int i = 0; i < nwant && i < c.ntracks; i++) CHECK(c.tracks[i] == want[i]);
	CHECK(output_capture_opens(c.out) == 1);
	CHECK(c.count[EV_ERROR] == 0);
	size_t total = (size_t)(a.frames + cc.frames) + (nwant == 3 ? (size_t)b.frames : 0);
	CHECK(captured(&c) == total);
	CHECK(range_equals(&c, 0, &a, 0, a.frames));
	CHECK(range_equals(&c, (size_t)a.frames, &cc, 0, cc.frames));
	free(a.pcm);
	free(b.pcm);
	free(cc.pcm);
	ctx_free(&c);
}

static void test_engine_move_next_gapless(void) {
	static const long want[] = {0, 2, 1};
	edit_next_gapless(CMD_MOVE, 2, 1, want, 3);
}

static void test_engine_remove_next_gapless(void) {
	static const long want[] = {0, 2};
	edit_next_gapless(CMD_REMOVE, 1, 0, want, 2);
}

/* Cleared while A plays: A plays to its end, and the queue ends there. */
static void test_engine_clear_plays_on(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	ref_t b = load_ref(FIX "album_2.flac");
	const char *paths[] = {FIX "album_1.flac", FIX "album_2.flac", FIX "album_3.flac"};
	output_capture_set_gate(c.out, 4096);
	CHECK(play(&c, paths, 3, 1));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	CHECK(cmd_at(&c, CMD_CLEAR, 0, 0));
	output_capture_release(c.out);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	drain(&c);
	CHECK(c.queue_seq == 2 && c.ntracks == 1 && c.tracks[0] == 1 && c.count[EV_ERROR] == 0);
	CHECK(captured(&c) == (size_t)b.frames && range_equals(&c, 0, &b, 0, b.frames));
	free(b.pcm);
	ctx_free(&c);
}

/* Removing the current position is refused, and still answered. */
static void test_engine_remove_current_refused(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	const char *paths[] = {FIX "album_1.flac", FIX "album_2.flac", FIX "album_3.flac"};
	CHECK(restore(&c, paths, 3, 1, 0));
	CHECK(wait_queue(&c, 1, 2000));
	CHECK(c.queue_seq == 1);
	CHECK(cmd_at(&c, CMD_REMOVE, 1, 0));
	CHECK(wait_queue(&c, 2, 2000));
	CHECK(c.queue_seq == 2);
	playqueue_t q;
	uint64_t seq = 0;
	CHECK(engine_queue_copy(c.e, &q, &seq));
	CHECK(seq == 2 && q.n == 3);
	for (size_t i = 0; i < q.n; i++) CHECK(q.order[i] == i && q.list[i] == i);
	pq_free(&q);

	/* So is an empty play, and a move out of range. */
	CHECK(play(&c, paths, 0, 0));
	CHECK(wait_queue(&c, 3, 2000));
	CHECK(engine_queue_copy(c.e, &q, &seq) && seq == 3 && q.n == 0);
	pq_free(&q);
	CHECK(cmd_at(&c, CMD_MOVE, 0, 1));
	CHECK(wait_queue(&c, 4, 2000));
	CHECK(c.queue_seq == 4);
	ctx_free(&c);
}

/* Seeded random edits, each applied to a local copy when the engine takes
 * it: once the engine has answered them all, its copy is the local one. A
 * jump plays, so each is followed by a pause, before the 4 s track (at 5 ms a
 * write) could end: the current position stays where the local copy has it. */
static void test_engine_queue_copy_matches_paused(void) {
	enum { N = 50, EDITS = 300 };
	ctx_t c;
	ctx_init_paced(&c, 5);
	static const char *paths[N];
	for (int i = 0; i < N; i++) paths[i] = FIX "s16_44k_4s.wav";
	CHECK(restore(&c, paths, N, 0, 0));
	uint64_t sent = 1;
	playqueue_t local;
	pq_init(&local, N, 0);
	uint32_t rng = 12345;
	for (int i = 0; i < EDITS; i++) {
		uint32_t op = test_rand(&rng) % 10;
		size_t a = test_rand(&rng) % (local.n + 2), b = test_rand(&rng) % (local.n + 2);
		if (op >= 4 && op < 6 && local.n <= 5) op = 0;
		engine_cmd_t m = {0};
		if (op < 4) {
			m = (engine_cmd_t){.type = CMD_MOVE, .pos = a, .to = b};
		} else if (op < 6) {
			m = (engine_cmd_t){.type = CMD_REMOVE, .pos = a};
			if (b % 4 == 0) m = (engine_cmd_t){.type = CMD_REMOVE, .value = 1, .pos = a, .n = 2}; /* by number (Undo) */
		} else if (op < 7) {
			m = (engine_cmd_t){.type = CMD_JUMP, .pos = a % local.n};
		} else if (op < 9) {
			m = (engine_cmd_t){.type = CMD_SET_SHUFFLE, .value = 1, .ms = 1 + test_rand(&rng) % 100000,
							   .pos = test_rand(&rng) % (N + 1)};
		} else {
			m = (engine_cmd_t){.type = CMD_SET_SHUFFLE, .value = 0, .pos = SIZE_MAX};
		}
		if (!engine_cmd(c.e, &m)) {
			drain(&c);
			continue;
		}
		switch (m.type) {
		case CMD_MOVE: pq_move(&local, m.pos, m.to); break;
		case CMD_REMOVE:
			if (m.value) pq_remove_tracks(&local, m.pos, m.n);
			else pq_remove(&local, m.pos);
			break;
		case CMD_JUMP: pq_jump(&local, m.pos); break;
		default: pq_set_shuffle(&local, m.value, (uint32_t)m.ms, m.pos); break;
		}
		if (m.type == CMD_JUMP) {
			while (!cmd(&c, CMD_PAUSE, 0, 0)) drain(&c);
		} else {
			sent++;
		}
		drain(&c);
	}
	CHECK(wait_queue(&c, sent, 5000));
	CHECK(c.queue_seq == sent);
	playqueue_t q;
	uint64_t seq = 0;
	CHECK(engine_queue_copy(c.e, &q, &seq));
	CHECK(seq == sent);
	CHECK(same_queue(&q, &local));
	CHECK(q.shuffle == local.shuffle);
	CHECK(local.n > 5 && local.n < N);
	pq_free(&q);
	pq_free(&local);
	ctx_free(&c);
}

/* The race test's view: the copy last read, the track last announced, and
 * what it found. */
typedef struct {
	ctx_t *c;
	playqueue_t q;
	long track;
	int checked, bad, missing;
} race_t;

/* Takes one event, if there is one. At an EV_QUEUE it reads the copy: always
 * a valid queue, and when it is as of that EV_QUEUE (so every event before
 * it has been taken) it holds the track last announced. */
static bool race_take(race_t *r) {
	engine_event_t ev;
	if (!engine_poll_event(r->c->e, &ev)) return false;
	record(r->c, &ev);
	if (ev.type == EV_TRACK) r->track = ev.index;
	if (ev.type != EV_QUEUE) return true;
	uint64_t seq = 0;
	pq_free(&r->q);
	CHECK(engine_queue_copy(r->c->e, &r->q, &seq));
	r->bad += !valid_queue(&r->q, 20);
	if (seq == ev.seq && r->track >= 0) {
		r->checked++;
		r->missing += pq_find(&r->q, (size_t)r->track) == r->q.n;
	}
	return true;
}

/* Takes events until the EV_QUEUE with seq `seq` (or 2 s). */
static void race_wait(race_t *r, uint64_t seq) {
	int64_t deadline = test_now_ms() + 2000;
	while (r->c->queue_seq < seq && test_now_ms() < deadline) {
		if (race_take(r)) continue;
		struct pollfd p = {.fd = engine_event_fd(r->c->e), .events = POLLIN};
		poll(&p, 1, 10);
	}
}

/* Twenty 50 ms tracks under REPEAT_ALL, at 1 ms a write: each edit, next to
 * the track last announced, races the engine moving on. */
static void test_engine_edits_race_track_changes(void) {
	enum { N = 20, EDITS = 200 };
	char path[64];
	CHECK(write_wav(path, 48000, 2, 2400, speech_like));
	static const char *paths[N];
	for (int i = 0; i < N; i++) paths[i] = path;
	ctx_t c;
	ctx_init_paced(&c, 1);
	race_t r = {.c = &c, .track = -1};
	pq_init(&r.q, 0, 0);
	CHECK(cmd(&c, CMD_SET_REPEAT, 0, REPEAT_ALL));
	CHECK(play(&c, paths, N, 0));
	uint64_t sent = 1;
	uint32_t rng = 777;
	for (int i = 0; i < EDITS;) {
		size_t at = r.track >= 0 ? pq_find(&r.q, (size_t)r.track) : 0;
		size_t next = r.q.n ? (at + 1) % r.q.n : 0;
		/* Every draw is taken each round, so the sequence never depends on timing. */
		uint32_t pick = test_rand(&rng), spot = test_rand(&rng), stay = test_rand(&rng), gap_us = test_rand(&rng);
		/* Each edit still in flight might be a remove. */
		bool remove = r.q.n > 3 + (sent - c.queue_seq) && pick % 5 < 2;
		size_t to = r.q.n ? spot % r.q.n : 0;
		if (cmd_at(&c, remove ? CMD_REMOVE : CMD_MOVE, next, to)) {
			i++;
			sent++;
		}
		/* Half the time it waits for the answer, else sends on after up to
		 * 1.5 ms (a track or so) with whatever has come in. */
		if (stay % 2) {
			race_wait(&r, sent);
		} else {
			struct timespec gap = {0, (long)(gap_us % 1500) * 1000L};
			nanosleep(&gap, NULL);
			while (race_take(&r)) continue;
		}
	}
	race_wait(&r, sent);
	CHECK(c.queue_seq == sent);
	CHECK(r.bad == 0);
	CHECK(r.missing == 0);
	/* About half the edits wait for their answer (Binomial(200, 1/2)), each a guaranteed
	 * check: EDITS / 3 leaves room below that. */
	CHECK(r.checked > EDITS / 3);
	CHECK(c.count[EV_TRACK] > 20); /* tracks did change under the edits */
	playqueue_t again;
	uint64_t seq = 0, seq2 = 0;
	pq_free(&r.q);
	CHECK(engine_queue_copy(c.e, &r.q, &seq));
	CHECK(engine_queue_copy(c.e, &again, &seq2));
	CHECK(seq == sent && seq2 == sent && same_queue(&r.q, &again));
	CHECK(r.q.n >= 3 && valid_queue(&r.q, N));
	CHECK(cmd(&c, CMD_STOP, 0, 0));
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_STOPPED, 2000, NULL));
	pq_free(&r.q);
	pq_free(&again);
	ctx_free(&c);
	unlink(path);
}

/* Next and the removal of the track it left, in one batch while playing: the
 * new track's EV_TRACK, which would otherwise wait for its first chunk, comes
 * before the EV_QUEUE, so the track last announced is in that queue. */
static void test_engine_edit_announces_track_first(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	const char *paths[] = {FIX "album_1.flac", FIX "album_2.flac", FIX "album_3.flac"};
	output_capture_set_gate(c.out, 4096);
	CHECK(play(&c, paths, 3, 0));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	CHECK(cmd(&c, CMD_NEXT, 0, 0));
	CHECK(cmd_at(&c, CMD_REMOVE, 0, 0));
	output_capture_release(c.out);
	long track = -1, at_queue = -2;
	int64_t deadline = test_now_ms() + 5000;
	while (c.count[EV_QUEUE_END] == 0 && test_now_ms() < deadline) {
		engine_event_t ev;
		if (!engine_poll_event(c.e, &ev)) {
			struct pollfd p = {.fd = engine_event_fd(c.e), .events = POLLIN};
			poll(&p, 1, 10);
			continue;
		}
		record(&c, &ev);
		if (ev.type == EV_TRACK) track = ev.index;
		if (ev.type == EV_QUEUE && ev.seq == 2) at_queue = track;
	}
	CHECK(at_queue == 1);
	CHECK(c.ntracks == 3 && c.tracks[0] == 0 && c.tracks[1] == 1 && c.tracks[2] == 2);
	CHECK(c.ntracks == 3 && c.track_bp[1] && c.track_factor[1] == 1);
	playqueue_t q;
	uint64_t seq = 0;
	CHECK(engine_queue_copy(c.e, &q, &seq));
	CHECK(seq == 2 && q.n == 2 && q.order[0] == 1 && q.order[1] == 2);
	pq_free(&q);
	ctx_free(&c);
}

/* CMD_INSERT of paths at queue position at (next: Play next, from the
 * caller's view), their first index `first`. */
static bool insert(ctx_t *c, const char *const *paths, size_t n, bool next, size_t at, size_t first) {
	engine_cmd_t m = {.type = CMD_INSERT, .paths = paths, .n = n, .value = next, .pos = at, .to = first};
	return engine_cmd(c->e, &m);
}

/* Review Focus 2: album_2 already opened behind album_1's tail (still in the
 * output, as the caller hears it), Play next is sent as the caller sees the
 * queue (after album_1: position 1) and Add to queue at its end. Play next
 * lands after album_2, the track opened: album_1, album_2, the one inserted,
 * album_3, the one added, each once, joined gaplessly. The output's history
 * stays, so a pause then is still taken in album_1's tail (paused). */
static void test_engine_insert_after_preload(void) {
	ref_t a = load_ref(FIX "album_1.flac"), b = load_ref(FIX "album_2.flac"), cc = load_ref(FIX "album_3.flac");
	const char *paths[] = {FIX "album_1.flac", FIX "album_2.flac", FIX "album_3.flac"};
	const char *next[] = {FIX "album_3.flac"}, *end[] = {FIX "album_1.flac"};
	for (int paused = 0; paused < 2; paused++) {
		ctx_t c;
		ctx_init(&c, NULL);
		engine_event_t ev;
		output_capture_set_delay(c.out, 22050);
		output_capture_set_gate(c.out, (size_t)a.frames + 4096);
		CHECK(play(&c, paths, 3, 0));
		CHECK(output_capture_wait_blocked(c.out, 2000)); /* in album_2's second chunk */
		drain(&c);
		CHECK(c.ntracks == 2 && c.tracks[1] == 1);
		CHECK(insert(&c, next, 1, true, 1, 3));
		CHECK(insert(&c, end, 1, false, 4, 4));
		if (paused) CHECK(cmd(&c, CMD_PAUSE, 0, 0)); /* in the same batch */
		output_capture_release(c.out);
		CHECK(wait_queue(&c, 3, 2000));
		playqueue_t q;
		uint64_t seq = 0;
		CHECK(engine_queue_copy(c.e, &q, &seq));
		CHECK(seq == 3 && q.n == 5);
		static const size_t want[] = {0, 1, 3, 2, 4};
		for (size_t i = 0; i < 5 && i < q.n; i++) CHECK(q.order[i] == want[i] && q.list[i] == want[i]);
		pq_free(&q);
		if (paused) {
			CHECK(wait_for_state(&c, EV_STATE, ENGINE_PAUSED, 2000, NULL));
			CHECK(wait_for(&c, EV_TRACK, 2000, &ev) && ev.index == 0); /* the track actually paused on */
			CHECK(captured(&c) < (size_t)a.frames);
			CHECK(cmd(&c, CMD_RESUME, 0, 0));
		}
		CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
		drain(&c);
		/* Unpaused: album_1, album_2, the one inserted, album_3, the one
		 * added. Paused, it ends the same from album_2 (announced again). */
		static const long order[] = {0, 1, 3, 2, 4};
		CHECK(paused ? c.ntracks >= 4 : c.ntracks == 5);
		for (int i = paused; i < 5 && 5 - i <= c.ntracks; i++) CHECK(c.tracks[c.ntracks - 5 + i] == order[i]);
		CHECK(c.count[EV_ERROR] == 0);
		size_t at = 0;
		CHECK(captured(&c) == (size_t)(2 * a.frames + b.frames + 2 * cc.frames));
		CHECK(range_equals(&c, at, &a, 0, a.frames));
		at += (size_t)a.frames;
		CHECK(range_equals(&c, at, &b, 0, b.frames));
		at += (size_t)b.frames;
		CHECK(range_equals(&c, at, &cc, 0, cc.frames));
		at += (size_t)cc.frames;
		CHECK(range_equals(&c, at, &cc, 0, cc.frames));
		at += (size_t)cc.frames;
		CHECK(range_equals(&c, at, &a, 0, a.frames));
		ctx_free(&c);
	}
	free(a.pcm);
	free(b.pcm);
	free(cc.pcm);
}

/* Previous wraps without a queue edit. The UI needs to drop the old
 * Play next block, but only if it still has this version of the queue. */
static void test_engine_previous_wrap_clears_next(void) {
	const char *paths[] = {FIX "album_1.flac", FIX "album_2.flac"}, *next[] = {FIX "album_3.flac"};
	ctx_t c;
	ctx_init(&c, NULL);
	CHECK(restore(&c, paths, 2, 0, 0));
	CHECK(cmd(&c, CMD_SET_REPEAT, 0, REPEAT_ALL));
	CHECK(insert(&c, next, 1, true, 1, 2));
	CHECK(wait_queue(&c, 2, 2000));
	CHECK(cmd(&c, CMD_PREV, 0, 0));
	engine_event_t ev = {0};
	CHECK(wait_for(&c, EV_TRACK, 2000, &ev));
	CHECK(ev.index == 1 && ev.seq == 2 && ev.next_cleared);
	ctx_free(&c);
}

/* EV_TRACK carries move_seq so the UI can match replies to bursts of skips/jumps. */
static void test_engine_move_seq(void) {
	const char *paths[] = {FIX "album_1.flac", FIX "album_2.flac", FIX "album_3.flac"};
	ctx_t c;
	ctx_init(&c, NULL);
	CHECK(engine_move_seq(c.e) == 0);
	CHECK(restore(&c, paths, 3, 1, 0));
	engine_event_t ev = {0};
	CHECK(wait_for(&c, EV_TRACK, 2000, &ev));
	CHECK(ev.index == 1 && ev.move_seq == 0);
	CHECK(cmd(&c, CMD_PREV, 0, 0));
	uint64_t s1 = engine_move_seq(c.e);
	CHECK(s1 == 1);
	CHECK(wait_for(&c, EV_TRACK, 2000, &ev));
	CHECK(ev.index == 0 && ev.move_seq == s1);
	CHECK(cmd(&c, CMD_NEXT, 0, 0));
	uint64_t s2 = engine_move_seq(c.e);
	CHECK(s2 == 2);
	CHECK(wait_for(&c, EV_TRACK, 2000, &ev));
	CHECK(ev.index == 1 && ev.move_seq == s2);
	engine_cmd_t j = {.type = CMD_JUMP, .pos = 2, .value = 1};
	CHECK(engine_cmd(c.e, &j));
	uint64_t s3 = engine_move_seq(c.e);
	CHECK(s3 == 3);
	CHECK(wait_for(&c, EV_TRACK, 2000, &ev));
	CHECK(ev.index == 2 && ev.move_seq == s3);
	ctx_free(&c);
}

/* Play next under REPEAT_ALL across the wrap: album_2 (position 1, the
 * last) plays out into album_1 (position 0), already opened by the gapless
 * switch, while the caller still sees position 1 and so asks for position 2,
 * the end. Play next follows the engine's own current track: album_3 plays
 * right after album_1, not a whole cycle later. */
static void test_engine_insert_next_after_wrap(void) {
	ref_t a = load_ref(FIX "album_1.flac"), b = load_ref(FIX "album_2.flac"), cc = load_ref(FIX "album_3.flac");
	const char *paths[] = {FIX "album_1.flac", FIX "album_2.flac"}, *next[] = {FIX "album_3.flac"};
	ctx_t c;
	ctx_init(&c, NULL);
	output_capture_set_delay(c.out, 22050);
	output_capture_set_gate(c.out, (size_t)b.frames + 4096);
	CHECK(cmd(&c, CMD_SET_REPEAT, 0, REPEAT_ALL));
	CHECK(play(&c, paths, 2, 1));
	CHECK(output_capture_wait_blocked(c.out, 2000)); /* in album_1's second chunk */
	drain(&c);
	CHECK(c.ntracks == 2 && c.tracks[0] == 1 && c.tracks[1] == 0);
	CHECK(insert(&c, next, 1, true, 2, 2));
	CHECK(cmd(&c, CMD_SET_REPEAT, 0, REPEAT_OFF)); /* so that it ends */
	output_capture_release(c.out);
	CHECK(wait_queue(&c, 2, 2000));
	playqueue_t q;
	uint64_t seq = 0;
	CHECK(engine_queue_copy(c.e, &q, &seq));
	CHECK(seq == 2 && q.n == 3);
	static const size_t want[] = {0, 2, 1};
	for (size_t i = 0; i < 3 && i < q.n; i++) CHECK(q.order[i] == want[i]);
	pq_free(&q);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	drain(&c);
	static const long order[] = {1, 0, 2, 1};
	CHECK(c.ntracks == 4);
	for (int i = 0; i < 4 && i < c.ntracks; i++) CHECK(c.tracks[i] == order[i]);
	CHECK(c.count[EV_ERROR] == 0);
	CHECK(captured(&c) == (size_t)(2 * b.frames + a.frames + cc.frames));
	CHECK(range_equals(&c, 0, &b, 0, b.frames));
	CHECK(range_equals(&c, (size_t)b.frames, &a, 0, a.frames));
	CHECK(range_equals(&c, (size_t)(b.frames + a.frames), &cc, 0, cc.frames));
	CHECK(range_equals(&c, (size_t)(b.frames + a.frames + cc.frames), &b, 0, b.frames));
	ctx_free(&c);
	free(a.pcm);
	free(b.pcm);
	free(cc.pcm);
}

/* Each insert is answered. One whose first index is not the next track's
 * (after a remove too: indices are never reused) is refused; one past the
 * end goes at the end. */
static void test_engine_insert_numbering(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	const char *paths[] = {FIX "album_1.flac", FIX "album_2.flac", FIX "album_3.flac"};
	const char *more[] = {FIX "album_2.flac", FIX "album_3.flac"};
	CHECK(restore(&c, paths, 3, 0, 0));
	CHECK(cmd_at(&c, CMD_REMOVE, 1, 0));
	CHECK(insert(&c, more, 2, false, 1, 2)); /* 3 tracks given: the next is 3 */
	CHECK(insert(&c, more, 2, false, SIZE_MAX, 3));
	CHECK(insert(&c, more, 1, false, 0, 5)); /* before the current: just after it */
	CHECK(wait_queue(&c, 5, 2000));
	CHECK(c.queue_seq == 5);
	playqueue_t q;
	uint64_t seq = 0;
	CHECK(engine_queue_copy(c.e, &q, &seq));
	static const size_t want[] = {0, 5, 2, 3, 4};
	CHECK(seq == 5 && q.n == 5);
	for (size_t i = 0; i < 5 && i < q.n; i++) CHECK(q.order[i] == want[i]);
	pq_free(&q);
	ctx_free(&c);
}

/* Play next keeps the order asked for when a pause in the tail of the track before takes the queue back a track. */
static void test_engine_insert_next_after_tail_pause(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	ref_t a = load_ref(FIX "album_1.flac");
	const char *paths[] = {FIX "album_1.flac", FIX "album_2.flac"};
	const char *two[] = {FIX "album_2.flac", FIX "album_3.flac"}, *one[] = {FIX "album_3.flac"};
	output_capture_set_delay(c.out, 22050);
	output_capture_set_gate(c.out, 4096);
	CHECK(play(&c, paths, 2, 0));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	CHECK(insert(&c, two, 2, true, 1, 2)); /* 0, 2, 3, 1 */
	output_capture_set_gate(c.out, (size_t)a.frames + 4096); /* goes on, up to there */
	CHECK(wait_queue(&c, 2, 2000));
	CHECK(output_capture_wait_blocked(c.out, 2000)); /* in track 2's second chunk */
	CHECK(cmd(&c, CMD_PAUSE, 0, 0));
	output_capture_release(c.out);
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_PAUSED, 2000, NULL));
	CHECK(insert(&c, one, 1, true, 1, 4));
	CHECK(cmd_at(&c, CMD_MOVE, 4, 4));
	engine_cmd_t mv = {.type = CMD_MOVE, .pos = 4, .value = 1};
	CHECK(engine_cmd(c.e, &mv));
	CHECK(wait_queue(&c, 5, 2000));
	playqueue_t q;
	uint64_t seq = 0;
	CHECK(engine_queue_copy(c.e, &q, &seq));
	static const size_t want[] = {0, 2, 3, 4, 1};
	CHECK(q.n == 5 && q.pos == 0 && pq_next_pos(&q) == 5);
	for (size_t i = 0; i < 5 && i < q.n; i++) CHECK(q.order[i] == want[i]);
	pq_free(&q);
	free(a.pcm);
	ctx_free(&c);
}

/* Copies the fixture file from to the new file to. */
static bool copy_to(const char *from, const char *to) {
	FILE *in = fopen(from, "rb"), *out = fopen(to, "wb");
	bool ok = in && out;
	char buf[8192];
	size_t n;
	while (ok && (n = fread(buf, 1, sizeof buf, in)) > 0) ok = fwrite(buf, 1, n, out) == n;
	if (in) fclose(in);
	if (out && fclose(out) != 0) ok = false;
	return ok;
}

/* Jumps to queue position pos, keeping the pause: true when that track is the one loaded, with no error. */
static bool jump_paused(ctx_t *c, size_t pos, long want) {
	engine_cmd_t m = {.type = CMD_JUMP, .pos = pos, .value = 1};
	engine_event_t ev;
	int errors = c->count[EV_ERROR];
	return engine_cmd(c->e, &m) && wait_for(c, EV_TRACK, 2000, &ev) && ev.index == want &&
		   c->count[EV_ERROR] == errors;
}

/* CMD_REPATH: after its folder "A" is renamed "B", the queue's tracks there open at their new place (the loaded one
 * too, reopened); a track elsewhere (and one under "AB", which only starts like it) is untouched. Without the
 * repath, a jump to a track of the old folder fails. */
static void test_engine_repath(void) {
	char dir[] = "/tmp/r1repathXXXXXX";
	CHECK(mkdtemp(dir) != NULL);
	char a[64], b[64], cdir[64], ab[64], p[4][96];
	snprintf(a, sizeof a, "%s/A", dir);
	snprintf(b, sizeof b, "%s/B", dir);
	snprintf(cdir, sizeof cdir, "%s/C", dir);
	snprintf(ab, sizeof ab, "%s/AB", dir);
	CHECK(mkdir(a, 0755) == 0 && mkdir(cdir, 0755) == 0 && mkdir(ab, 0755) == 0);
	snprintf(p[0], sizeof p[0], "%s/1.flac", a);
	snprintf(p[1], sizeof p[1], "%s/2.flac", a);
	snprintf(p[2], sizeof p[2], "%s/3.flac", cdir);
	snprintf(p[3], sizeof p[3], "%s/4.flac", ab);
	CHECK(copy_to(FIX "album_1.flac", p[0]) && copy_to(FIX "album_2.flac", p[1]));
	CHECK(copy_to(FIX "album_3.flac", p[2]) && copy_to(FIX "album_3.flac", p[3]));
	const char *paths[] = {p[0], p[1], p[2], p[3]};
	for (int repath = 0; repath < 2; repath++) {
		ctx_t c;
		ctx_init(&c, NULL);
		CHECK(restore(&c, paths, 4, 0, 0));
		CHECK(wait_for_state(&c, EV_STATE, ENGINE_PAUSED, 2000, NULL));
		CHECK(rename(a, b) == 0);
		if (repath) {
			const char *prefixes[] = {a, b};
			engine_cmd_t m = {.type = CMD_REPATH, .paths = prefixes, .n = 2};
			CHECK(engine_cmd(c.e, &m));
		}
		if (repath) {
			CHECK(jump_paused(&c, 1, 1));
			CHECK(jump_paused(&c, 2, 2));
			CHECK(jump_paused(&c, 3, 3));
			CHECK(jump_paused(&c, 0, 0));
			CHECK(c.count[EV_ERROR] == 0);
		} else {
			engine_cmd_t m = {.type = CMD_JUMP, .pos = 1, .value = 1};
			CHECK(engine_cmd(c.e, &m));
			CHECK(wait_for(&c, EV_ERROR, 2000, NULL));
		}
		ctx_free(&c);
		CHECK(rename(b, a) == 0);
	}
	char cmdline[128];
	snprintf(cmdline, sizeof cmdline, "rm -rf '%s'", dir);
	CHECK(system(cmdline) == 0);
}

/* A restore can be given the play order itself; one that is not a
 * permutation is rebuilt from the seed, as without one. */
static void test_engine_restore_with_order(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	const char *paths[] = {FIX "album_1.flac", FIX "album_2.flac", FIX "album_3.flac"};
	engine_event_t ev;
	static const size_t order[] = {2, 0, 1};
	CHECK(engine_restore(c.e, paths, 3, 0, 0, true, 42, SIZE_MAX, order, REPEAT_OFF));
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_PAUSED, 2000, NULL));
	CHECK(wait_queue(&c, 1, 2000)); /* after the restore's other events */
	CHECK(c.ntracks == 1 && c.tracks[0] == 0);
	playqueue_t q;
	uint64_t seq = 0;
	CHECK(engine_queue_copy(c.e, &q, &seq));
	CHECK(seq == 1 && q.n == 3 && q.shuffle && q.pos == 1);
	CHECK(q.n == 3 && q.order[0] == 2 && q.order[1] == 0 && q.order[2] == 1);
	pq_free(&q);
	uint32_t seed = 0;
	size_t first = 99;
	CHECK(engine_shuffle_state(c.e, &seed, &first) && seed == 42 && first == 2);
	CHECK(cmd(&c, CMD_NEXT, 0, 0));
	CHECK(wait_for(&c, EV_TRACK, 2000, &ev) && ev.index == 1);

	static const size_t bad[] = {0, 0, 1};
	playqueue_t without;
	CHECK(engine_restore(c.e, paths, 3, 1, 0, true, 42, 2, NULL, REPEAT_OFF));
	CHECK(wait_queue(&c, 2, 2000));
	CHECK(engine_queue_copy(c.e, &without, &seq) && seq == 2);
	CHECK(engine_restore(c.e, paths, 3, 1, 0, true, 42, 2, bad, REPEAT_OFF));
	CHECK(wait_queue(&c, 3, 2000));
	CHECK(engine_queue_copy(c.e, &q, &seq) && seq == 3);
	CHECK(same_queue(&q, &without) && q.pos == without.pos && q.shuffle);
	CHECK(q.n == 3 && q.order[0] == 2 && q.order[q.pos] == 1);
	pq_free(&q);
	pq_free(&without);
	ctx_free(&c);
}

/* Shuffle on with an anchor puts that track first and keeps the current. */
static void test_engine_shuffle_anchor(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	const char *paths[] = {FIX "album_1.flac", FIX "album_2.flac", FIX "album_3.flac", FIX "s16_48k.flac",
						   FIX "s24_44k.flac"};
	CHECK(restore(&c, paths, 5, 1, 0));
	CHECK(wait_queue(&c, 1, 2000));
	engine_cmd_t m = {.type = CMD_SET_SHUFFLE, .value = 1, .ms = 7, .pos = 3};
	CHECK(engine_cmd(c.e, &m));
	CHECK(wait_queue(&c, 2, 2000));
	playqueue_t q, want;
	uint64_t seq = 0;
	CHECK(engine_queue_copy(c.e, &q, &seq));
	CHECK(seq == 2 && q.n == 5 && q.shuffle);
	CHECK(q.n == 5 && q.order[0] == 3 && q.order[q.pos] == 1);
	pq_init(&want, 5, 1);
	pq_set_shuffle(&want, true, 7, 3);
	CHECK(same_queue(&q, &want) && q.pos == want.pos);
	pq_free(&want);
	pq_free(&q);
	ctx_free(&c);
}

/* CMD_POSITION_EVENTS can set the interval: here 2000 ms of track time,
 * against the configured 100. */
static void test_engine_position_interval(void) {
	ctx_t c;
	engine_config_t cfg = {.pause_close_ms = 5000, .position_event_ms = 100};
	ctx_init(&c, &cfg);
	const char *paths[] = {FIX "s16_44k_4s.wav"};
	engine_cmd_t m = {.type = CMD_POSITION_EVENTS, .value = 1, .ms = 2000};
	CHECK(engine_cmd(c.e, &m));
	/* Gated a second in, so the first position is taken before the next. */
	output_capture_set_gate(c.out, 44100);
	CHECK(play(&c, paths, 1, 0));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	drain(&c);
	output_capture_release(c.out);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	drain(&c);
	CHECK(c.npositions >= 2 && c.position_order_ok);
	for (int i = 1; i < c.npositions; i++) CHECK(c.positions[i] - c.positions[i - 1] >= 2000);
	ctx_free(&c);
}

/* EV_TRACK carries the upsampling factor: 2 for a refused 22050 Hz, 1 for a
 * bit-perfect track, 0 while the output is closed. */
static void test_engine_track_event_factor(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	output_capture_reject_rate(c.out, 22050);
	engine_event_t ev;
	const char *up[] = {FIX "s16_22k.flac"}, *bp[] = {FIX "s16_48k.flac"};
	CHECK(play(&c, up, 1, 0));
	CHECK(wait_for(&c, EV_TRACK, 2000, &ev));
	CHECK(ev.factor == 2 && !ev.bit_perfect);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(play(&c, bp, 1, 0));
	CHECK(wait_for(&c, EV_TRACK, 2000, &ev));
	CHECK(ev.factor == 1 && ev.bit_perfect);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(restore(&c, up, 1, 0, 0));
	CHECK(wait_for(&c, EV_TRACK, 2000, &ev));
	CHECK(ev.factor == 0 && ev.state == ENGINE_PAUSED);
	ctx_free(&c);
}

/* --- keeping the output open, and releasing it ---------------------------- */

static bool wait_closes(output_t *o, int n, int timeout_ms);

static const engine_config_t KEEP_CFG = {.pause_close_ms = 1000, .position_event_ms = 1000};

/* The queue's end drains and leaves the output open (closing it pops the
 * DAC), until pause_close_ms later. */
static void test_engine_queue_end_keeps_output_open(void) {
	ctx_t c;
	ctx_init(&c, &KEEP_CFG);
	const char *paths[] = {FIX "s16_48k.flac"};
	CHECK(play(&c, paths, 1, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(captured(&c) == 48000);
	CHECK(output_capture_closes(c.out) == 0);
	CHECK(wait_closes(c.out, 1, 5000));
	ctx_free(&c);
}

/* A play soon after the end, at the same format, writes to the open output. */
static void test_engine_play_after_end_reuses_output(void) {
	ctx_t c;
	ctx_init(&c, &KEEP_CFG);
	ref_t ref = load_ref(FIX "s16_48k.wav");
	const char *paths[] = {FIX "s16_48k.flac"};
	engine_event_t ev;
	CHECK(play(&c, paths, 1, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	int opens = output_capture_opens(c.out);
	CHECK(opens == 1);
	CHECK(play(&c, paths, 1, 0));
	CHECK(wait_for(&c, EV_TRACK, 5000, &ev));
	CHECK(ev.bit_perfect && ev.factor == 1);
	CHECK(output_capture_opens(c.out) == opens);
	CHECK(output_capture_closes(c.out) == 0);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(captured(&c) == 2 * 48000);
	CHECK(tail_equals(&c, &ref, 0, 48000));
	free(ref.pcm);
	ctx_free(&c);
}

/* CMD_STOP drops what the output holds but leaves it open, like the end. */
static void test_engine_stop_keeps_output_open(void) {
	ctx_t c;
	ctx_init(&c, &KEEP_CFG);
	output_capture_set_gate(c.out, 8192);
	const char *paths[] = {FIX "s16_44k_4s.wav"};
	CHECK(play(&c, paths, 1, 0));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	CHECK(cmd(&c, CMD_STOP, 0, 0));
	output_capture_release(c.out);
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_STOPPED, 2000, NULL));
	CHECK(output_capture_closes(c.out) == 0);
	CHECK(wait_closes(c.out, 1, 5000));
	ctx_free(&c);
}

/* An error stop (the output itself failed) closes at once. */
static void test_engine_error_stop_closes(void) {
	ctx_t c;
	ctx_init(&c, &KEEP_CFG);
	output_capture_set_gate(c.out, 8192);
	const char *paths[] = {FIX "s16_44k_4s.wav"};
	CHECK(play(&c, paths, 1, 0));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	output_capture_fail_writes(c.out, true);
	output_capture_release(c.out);
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_STOPPED, 2000, NULL));
	CHECK(output_capture_closes(c.out) == 1);
	ctx_free(&c);
}

/* Plays paths[0] gated, pauses it once the gate is reached and returns the
 * point paused at, in frames (what was captured: no device queue). */
static size_t play_and_pause(ctx_t *c, const char *const *paths, size_t n) {
	engine_event_t ev;
	output_capture_set_gate(c->out, 8192);
	CHECK(play(c, paths, n, 0));
	CHECK(output_capture_wait_blocked(c->out, 2000));
	CHECK(cmd(c, CMD_PAUSE, 0, 0));
	output_capture_release(c->out);
	CHECK(wait_for_state(c, EV_STATE, ENGINE_PAUSED, 2000, &ev));
	return captured(c);
}

/* Released while paused: the output closes at once, the place is kept and
 * acknowledged, and a resume plays on from it. */
static void test_engine_release_paused(void) {
	ctx_t c;
	ctx_init(&c, &KEEP_CFG);
	ref_t ref = load_ref(FIX "s16_44k_4s.wav");
	const char *paths[] = {FIX "s16_44k_4s.wav"};
	size_t point = play_and_pause(&c, paths, 1);
	uint64_t point_ms = (uint64_t)point * 1000 / 44100;
	CHECK(point > 0 && output_capture_closes(c.out) == 0);
	engine_event_t ev;
	CHECK(cmd(&c, CMD_RELEASE, 0, 0));
	CHECK(wait_for(&c, EV_STATE, 2000, &ev));
	CHECK(ev.state == ENGINE_PAUSED && ev.index == 0 && ev.ms == point_ms);
	CHECK(output_capture_closes(c.out) == 1);
	CHECK(cmd(&c, CMD_RESUME, 0, 0));
	CHECK(wait_for(&c, EV_TRACK, 2000, &ev));
	CHECK(ev.index == 0 && ev.ms == point_ms && ev.state == ENGINE_PLAYING);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(ref.frames == 176400);
	CHECK(captured(&c) == (size_t)ref.frames);
	CHECK(range_equals(&c, point, &ref, (long)point, ref.frames - (long)point));
	CHECK(output_capture_opens(c.out) == 2);
	free(ref.pcm);
	ctx_free(&c);
}

/* Copies a fixture to a new temporary file of the same extension, named in
 * path (at least 32 bytes). */
static bool copy_fixture(const char *from, char *path) {
	static uint8_t data[1 << 20];
	FILE *f = fopen(from, "rb");
	if (!f) return false;
	size_t size = fread(data, 1, sizeof data, f);
	bool whole = feof(f);
	fclose(f);
	strcpy(path, "/tmp/r1releaseXXXXXX.flac");
	int fd = whole ? mkstemps(path, 5) : -1;
	if (fd < 0) return false;
	bool ok = write(fd, data, size) == (ssize_t)size;
	close(fd);
	return ok;
}

/* A release closes the decoder too (nothing stays open across a suspend): the
 * resume opens the file again, and a file gone meanwhile is an error. */
static void test_engine_release_reopens_the_file(void) {
	char path[32], moved[40];
	CHECK(copy_fixture(FIX "s16_48k.flac", path));
	snprintf(moved, sizeof moved, "%s.gone", path);
	ctx_t c;
	ctx_init(&c, &KEEP_CFG);
	const char *paths[] = {path};
	engine_event_t ev;
	play_and_pause(&c, paths, 1);
	CHECK(cmd(&c, CMD_RELEASE, 0, 0));
	CHECK(wait_for(&c, EV_STATE, 2000, &ev));
	CHECK(ev.state == ENGINE_PAUSED);
	CHECK(rename(path, moved) == 0);
	CHECK(cmd(&c, CMD_RESUME, 0, 0));
	CHECK(wait_for(&c, EV_ERROR, 2000, &ev));
	CHECK(ev.index == 0);
	CHECK(wait_for(&c, EV_QUEUE_END, 2000, NULL));
	ctx_free(&c);
	unlink(moved);
	unlink(path);
}

/* Released while playing: it pauses at the point heard first, with one
 * EV_STATE (PAUSED) for both. */
static void test_engine_release_while_playing(void) {
	ctx_t c;
	ctx_init(&c, &KEEP_CFG);
	output_capture_set_gate(c.out, 8192);
	const char *paths[] = {FIX "s16_44k_4s.wav"};
	engine_event_t ev;
	CHECK(play(&c, paths, 1, 0));
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_PLAYING, 2000, NULL));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	CHECK(cmd(&c, CMD_RELEASE, 0, 0));
	output_capture_release(c.out);
	CHECK(wait_for(&c, EV_STATE, 2000, &ev));
	CHECK(ev.state == ENGINE_PAUSED);
	uint64_t heard_ms = (uint64_t)captured(&c) * 1000 / 44100;
	CHECK(ev.ms + 50 >= heard_ms && ev.ms <= heard_ms + 50);
	CHECK(output_capture_closes(c.out) == 1);
	test_sleep_ms(50);
	drain(&c);
	CHECK(c.count[EV_STATE] == 2); /* PLAYING, then the one PAUSED */
	ctx_free(&c);
}

/* A seek while released moves the place the resume plays from. */
static void test_engine_release_seek(void) {
	ctx_t c;
	ctx_init(&c, &KEEP_CFG);
	ref_t ref = load_ref(FIX "s16_44k_4s.wav");
	const char *paths[] = {FIX "s16_44k_4s.wav"};
	engine_event_t ev;
	play_and_pause(&c, paths, 1);
	CHECK(cmd(&c, CMD_RELEASE, 0, 0));
	CHECK(wait_for(&c, EV_STATE, 2000, &ev));
	CHECK(ev.state == ENGINE_PAUSED);
	size_t before = captured(&c);
	CHECK(cmd(&c, CMD_SEEK, 1000, 0));
	CHECK(cmd(&c, CMD_RESUME, 0, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(captured(&c) == before + (size_t)(ref.frames - 44100));
	CHECK(range_equals(&c, before, &ref, 44100, ref.frames - 44100));
	free(ref.pcm);
	ctx_free(&c);
}

/* Released while STOPPED with the output still open (after the end): it
 * closes at once. */
static void test_engine_release_stopped(void) {
	ctx_t c;
	ctx_init(&c, &KEEP_CFG);
	const char *paths[] = {FIX "s16_48k.flac"};
	engine_event_t ev;
	CHECK(play(&c, paths, 1, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_STOPPED, 2000, NULL)); /* the end's own */
	CHECK(output_capture_closes(c.out) == 0);
	CHECK(cmd(&c, CMD_RELEASE, 0, 0));
	CHECK(wait_for(&c, EV_STATE, 2000, &ev));
	CHECK(ev.state == ENGINE_STOPPED);
	CHECK(output_capture_closes(c.out) == 1);
	ctx_free(&c);
}

/* keep: CMD_JUMP's value, keep the pause. */
static bool jump(ctx_t *c, size_t pos, uint64_t ms, bool keep) {
	engine_cmd_t m = {.type = CMD_JUMP, .pos = pos, .ms = ms, .value = keep};
	return engine_cmd(c->e, &m);
}

/* Drains until an EV_TRACK for `index` arrives. */
static bool wait_track(ctx_t *c, long index, int timeout_ms, engine_event_t *out) {
	int64_t deadline = test_now_ms() + timeout_ms;
	do {
		if (!wait_for(c, EV_TRACK, (int)(deadline - test_now_ms()), out)) return false;
	} while (out->index != index);
	return true;
}

/* The tracks the start-position jumps use: 1 s at 48 kHz, then 4 s at 44.1. */
static const char *const JUMP_PATHS[] = {FIX "s16_48k.flac", FIX "s16_44k_4s.wav"};

/* A jump with a start, while playing, plays the track from there. */
static void test_jump_with_start_playing(void) {
	ctx_t c;
	ctx_init(&c, &KEEP_CFG);
	ref_t ref = load_ref(FIX "s16_44k_4s.wav");
	engine_event_t ev;
	output_capture_set_gate(c.out, 8192);
	CHECK(play(&c, JUMP_PATHS, 2, 0));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	CHECK(cmd(&c, CMD_POSITION_EVENTS, 0, 1));
	CHECK(jump(&c, 1, 2000, true));
	output_capture_release(c.out);
	CHECK(wait_track(&c, 1, 2000, &ev));
	CHECK(ev.ms == 2000 && ev.state == ENGINE_PLAYING);
	CHECK(wait_for(&c, EV_POSITION, 2000, &ev));
	CHECK(ev.index == 1 && ev.ms >= 2000);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(tail_equals(&c, &ref, 88200, ref.frames - 88200));
	CHECK(captured(&c) < 48000 + (size_t)(ref.frames - 88200)); /* not track 1 from its start */
	free(ref.pcm);
	ctx_free(&c);
}

/* Paused (released: after CMD_RELEASE), a jump to track 1 at ms that keeps
 * the pause stays paused there, announced at once, with nothing written (and,
 * released, the output left closed); a resume plays the track from there. */
static void jump_keeps_pause(bool release, uint64_t ms) {
	ctx_t c;
	ctx_init(&c, &KEEP_CFG);
	ref_t ref = load_ref(FIX "s16_44k_4s.wav");
	long from = (long)(ms * 44100 / 1000);
	engine_event_t ev;
	play_and_pause(&c, JUMP_PATHS, 2);
	if (release) {
		CHECK(cmd(&c, CMD_RELEASE, 0, 0));
		CHECK(wait_for(&c, EV_STATE, 2000, &ev));
		CHECK(ev.state == ENGINE_PAUSED);
	}
	size_t before = captured(&c);
	int opens = output_capture_opens(c.out);
	CHECK(jump(&c, 1, ms, true));
	CHECK(wait_track(&c, 1, 2000, &ev));
	CHECK(ev.ms == ms && ev.state == ENGINE_PAUSED);
	if (release) CHECK(!ev.bit_perfect && ev.factor == 0);
	test_sleep_ms(50);
	drain(&c);
	CHECK(c.last_state[1] == ENGINE_PAUSED && captured(&c) == before);
	if (release) CHECK(output_capture_opens(c.out) == opens);
	CHECK(cmd(&c, CMD_POSITION_EVENTS, 0, 1));
	CHECK(cmd(&c, CMD_RESUME, 0, 0));
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_PLAYING, 2000, NULL));
	CHECK(wait_for(&c, EV_POSITION, 2000, &ev));
	CHECK(ev.index == 1 && ev.ms >= ms);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(captured(&c) == before + (size_t)(ref.frames - from));
	CHECK(range_equals(&c, before, &ref, from, ref.frames - from));
	free(ref.pcm);
	ctx_free(&c);
}

static void test_jump_with_start_paused(void) {
	jump_keeps_pause(false, 2000);
}

static void test_jump_with_start_released(void) {
	jump_keeps_pause(true, 2000);
}

/* Keeping the pause needs no start: at 0 it stays paused too. */
static void test_jump_keeps_pause_at_0(void) {
	jump_keeps_pause(false, 0);
}

static void test_jump_keeps_pause_at_0_released(void) {
	jump_keeps_pause(true, 0);
}

/* A start past the end is clamped to it. */
static void test_jump_start_clamped(void) {
	ctx_t c;
	ctx_init(&c, &KEEP_CFG);
	engine_event_t ev;
	play_and_pause(&c, JUMP_PATHS, 2);
	CHECK(jump(&c, 1, 60000, true));
	CHECK(wait_track(&c, 1, 2000, &ev));
	CHECK(ev.ms == 4000 && ev.state == ENGINE_PAUSED);
	ctx_free(&c);
}

/* Without keeping the pause, a jump from PAUSED plays, from the start given. */
static void test_jump_from_pause_plays_from_start(void) {
	ctx_t c;
	ctx_init(&c, &KEEP_CFG);
	ref_t ref = load_ref(FIX "s16_44k_4s.wav");
	engine_event_t ev;
	play_and_pause(&c, JUMP_PATHS, 2);
	size_t before = captured(&c);
	CHECK(jump(&c, 1, 2000, false));
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_PLAYING, 2000, NULL));
	CHECK(wait_track(&c, 1, 2000, &ev));
	CHECK(ev.ms == 2000 && ev.state == ENGINE_PLAYING);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(captured(&c) == before + (size_t)(ref.frames - 88200));
	CHECK(range_equals(&c, before, &ref, 88200, ref.frames - 88200));
	free(ref.pcm);
	ctx_free(&c);
}

/* --- moving between outputs (CMD_REOPEN) ----------------------------------- */

/* Slow enough that a close it makes cannot pass for one at once. */
static const engine_config_t SLOW_CLOSE_CFG = {.pause_close_ms = 3000, .position_event_ms = 1000};
#define AT_ONCE_MS 1000

/* An output that forwards to a capture sink and asks to be closed as soon as
 * it is idle, as Bluetooth does. */
typedef struct {
	output_t base;
	output_t *in;
	bool nodrop; /* drop does nothing, as output_bt's */
} quick_t;

static out_open_t quick_open(output_t *o, const out_format_t *f) {
	output_t *in = ((quick_t *)o)->in;
	return in->ops->open(in, f);
}
static long quick_write(output_t *o, const int32_t *p, long n) {
	output_t *in = ((quick_t *)o)->in;
	return in->ops->write(in, p, n);
}
static long quick_delay(output_t *o) {
	output_t *in = ((quick_t *)o)->in;
	return in->ops->delay(in);
}
static void quick_drop(output_t *o) {
	quick_t *q = (quick_t *)o;
	if (!q->nodrop) q->in->ops->drop(q->in);
}
static void quick_drain(output_t *o) {
	output_t *in = ((quick_t *)o)->in;
	in->ops->drain(in);
}
static void quick_close(output_t *o) {
	output_t *in = ((quick_t *)o)->in;
	in->ops->close(in);
}
static void quick_destroy(output_t *o) {
	output_t *in = ((quick_t *)o)->in;
	in->ops->destroy(in);
	free(o);
}
static uint32_t quick_pause_close_ms(output_t *o) {
	(void)o;
	return 0;
}
static const struct output_ops quick_ops = {quick_open, quick_write, quick_delay, NULL, quick_drop, quick_drain,
	quick_close, quick_destroy, quick_pause_close_ms, NULL, NULL, NULL};

/* in is owned by the result. */
static output_t *quick_create(output_t *in) {
	quick_t *q = calloc(1, sizeof *q);
	CHECK(q != NULL);
	q->base.ops = &quick_ops;
	q->in = in;
	return &q->base;
}

/* The same, with a drop that does nothing: the whole of output_bt's shape. */
static output_t *quick_create_nodrop(output_t *in) {
	output_t *o = quick_create(in);
	((quick_t *)o)->nodrop = true;
	return o;
}

/* c->out is capture A, the router's DAC; *b is capture B, behind its
 * Bluetooth side (closed at once when idle if quick_bt). */
static void ctx_init_router(ctx_t *c, const engine_config_t *cfg, output_t **b, bool quick_bt) {
	memset(c, 0, sizeof *c);
	c->position_order_ok = true;
	c->out = output_capture_create();
	*b = output_capture_create();
	c->router = output_router_create(c->out, quick_bt ? quick_create(*b) : *b);
	c->e = engine_create(c->router, cfg);
	CHECK(c->out && *b && c->router && c->e);
}

/* True when frames [0, frames) captured by o equal ref frames [from, from+frames). */
static bool starts_with(output_t *o, const ref_t *r, long from, long frames) {
	size_t got;
	int ch;
	const int32_t *p = output_capture_frames(o, &got, &ch);
	if (!p || !r->pcm || ch != r->channels || (size_t)frames > got || from + frames > r->frames) return false;
	return memcmp(p, r->pcm + (size_t)from * (size_t)ch, (size_t)frames * (size_t)ch * sizeof(int32_t)) == 0;
}

static size_t frames_of(output_t *o) {
	size_t got;
	int ch;
	output_capture_frames(o, &got, &ch);
	return got;
}

/* Polls until o has been closed n times; false after timeout_ms. */
static bool wait_closes(output_t *o, int n, int timeout_ms) {
	int64_t deadline = test_now_ms() + timeout_ms;
	while (output_capture_closes(o) < n) {
		if (test_now_ms() >= deadline) return false;
		test_sleep_ms(2);
	}
	return true;
}

/* Playing on A, the router turned to B: CMD_REOPEN drops what A holds unheard,
 * closes it, and B plays on from the point heard on A, to the end. */
static void test_reopen_switches_target(void) {
	ctx_t c;
	output_t *b;
	ctx_init_router(&c, NULL, &b, false);
	ref_t ref = load_ref(FIX "s16_44k_4s.wav");
	output_capture_set_delay(c.out, 2048);
	output_capture_set_gate(c.out, 8192);
	const char *paths[] = {FIX "s16_44k_4s.wav"};
	CHECK(play(&c, paths, 1, 0));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	output_router_target(c.router, true);
	CHECK(cmd(&c, CMD_REOPEN, 0, 0));
	output_capture_release(c.out);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	size_t heard = captured(&c); /* on A: what it held was dropped */
	CHECK(heard == 12288 - 2048);
	CHECK(output_capture_opens(c.out) == 1 && output_capture_closes(c.out) == 1);
	CHECK(output_capture_opens(b) == 1);
	CHECK(ref.frames == 176400);
	CHECK(heard + frames_of(b) == (size_t)ref.frames);
	/* B's first frame is the one after the last heard on A (within 50 ms
	 * would do; it is exact). */
	CHECK(starts_with(b, &ref, (long)heard, ref.frames - (long)heard));
	CHECK(c.count[EV_ERROR] == 0);
	free(ref.pcm);
	ctx_free(&c);
}

/* Paused, CMD_REOPEN closes the output at once (not pause_close_ms later) and
 * nothing else: the resume opens the new target, from the pause. */
static void test_reopen_paused_closes(void) {
	ctx_t c;
	output_t *b;
	ctx_init_router(&c, &SLOW_CLOSE_CFG, &b, false);
	ref_t ref = load_ref(FIX "s16_44k_4s.wav");
	const char *paths[] = {FIX "s16_44k_4s.wav"};
	size_t point = play_and_pause(&c, paths, 1);
	CHECK(point > 0 && output_capture_closes(c.out) == 0);
	drain(&c);
	int events = c.nseq;
	output_router_target(c.router, true);
	CHECK(cmd(&c, CMD_REOPEN, 0, 0));
	CHECK(wait_closes(c.out, 1, AT_ONCE_MS));
	test_sleep_ms(20);
	drain(&c);
	CHECK(c.nseq == events);
	CHECK(output_capture_opens(b) == 0);
	CHECK(cmd(&c, CMD_RESUME, 0, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(output_capture_opens(c.out) == 1 && output_capture_opens(b) == 1);
	CHECK(captured(&c) == point);
	CHECK(point + frames_of(b) == (size_t)ref.frames);
	CHECK(starts_with(b, &ref, (long)point, ref.frames - (long)point));
	free(ref.pcm);
	ctx_free(&c);
}

/* Stopped with the output kept open, and released: CMD_REOPEN closes it if
 * open and sends nothing. */
static void test_reopen_stopped_and_released(void) {
	ctx_t c;
	output_t *b;
	ctx_init_router(&c, &SLOW_CLOSE_CFG, &b, false);
	const char *paths[] = {FIX "s16_48k.flac"};
	CHECK(play(&c, paths, 1, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(output_capture_closes(c.out) == 0);
	/* queue_end emits the stopped state separately. Wait for it before
	 * counting events so it cannot be mistaken for the release's reply. */
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_STOPPED, 2000, NULL));
	int events = c.nseq;
	CHECK(cmd(&c, CMD_REOPEN, 0, 0));
	CHECK(wait_closes(c.out, 1, AT_ONCE_MS));
	CHECK(cmd(&c, CMD_RELEASE, 0, 0));
	CHECK(wait_for(&c, EV_STATE, 2000, NULL)); /* the release's */
	CHECK(cmd(&c, CMD_REOPEN, 0, 0));
	test_sleep_ms(20);
	drain(&c);
	CHECK(c.nseq == events + 1);
	CHECK(output_capture_closes(c.out) == 1 && output_capture_opens(b) == 0);
	ctx_free(&c);
}

/* An output whose pause_close_ms is 0 is closed right after a pause, though
 * the engine's own is 5 s. */
static void test_pause_close_per_output(void) {
	ctx_t c;
	memset(&c, 0, sizeof c);
	c.position_order_ok = true;
	c.out = output_capture_create();
	c.router = quick_create(c.out);
	c.e = engine_create(c.router, NULL);
	CHECK(c.e != NULL);
	const char *paths[] = {FIX "s16_44k_4s.wav"};
	play_and_pause(&c, paths, 1);
	CHECK(wait_closes(c.out, 1, AT_ONCE_MS));
	ctx_free(&c);
}

/* Through the router, the pause close is the output's in use: the DAC's (the
 * engine's own, here 5 s) and then Bluetooth's (at once). */
static void test_router_pause_close_follows_target(void) {
	ctx_t c;
	output_t *b;
	ctx_init_router(&c, NULL, &b, true);
	const char *paths[] = {FIX "s16_44k_4s.wav"};
	play_and_pause(&c, paths, 1);
	test_sleep_ms(300); /* the DAC's close is 5 s away */
	CHECK(output_capture_closes(c.out) == 0);
	output_router_target(c.router, true);
	CHECK(cmd(&c, CMD_REOPEN, 0, 0));
	CHECK(wait_closes(c.out, 1, AT_ONCE_MS));
	output_capture_set_gate(b, 8192);
	CHECK(cmd(&c, CMD_RESUME, 0, 0));
	CHECK(output_capture_wait_blocked(b, 2000));
	CHECK(cmd(&c, CMD_PAUSE, 0, 0));
	output_capture_release(b);
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_PAUSED, 2000, NULL));
	CHECK(wait_closes(b, 1, AT_ONCE_MS));
	CHECK(output_capture_opens(c.out) == 1 && output_capture_opens(b) == 1);
	ctx_free(&c);
}

/* Playing on the Bluetooth side (no-op drop, as output_bt's), the router
 * turned to the DAC: what B still held is not dropped, but the DAC starts at
 * the point heard on B, not after everything written to it. */
static void test_reopen_bt_to_dac_starts_at_heard(void) {
	ctx_t c;
	output_t *b;
	memset(&c, 0, sizeof c);
	c.position_order_ok = true;
	c.out = output_capture_create();
	b = output_capture_create();
	c.router = output_router_create(c.out, quick_create_nodrop(b));
	c.e = engine_create(c.router, NULL);
	CHECK(c.out && b && c.router && c.e);
	ref_t ref = load_ref(FIX "s16_44k_4s.wav");
	output_capture_set_delay(b, 2048);
	output_capture_set_gate(b, 8192);
	output_router_target(c.router, true);
	const char *paths[] = {FIX "s16_44k_4s.wav"};
	CHECK(play(&c, paths, 1, 0));
	CHECK(output_capture_wait_blocked(b, 2000));
	output_router_target(c.router, false);
	CHECK(cmd(&c, CMD_REOPEN, 0, 0));
	output_capture_release(b);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(frames_of(b) == 12288); /* nothing dropped from it */
	size_t heard = 12288 - 2048;
	CHECK(output_capture_opens(b) == 1 && output_capture_closes(b) == 1);
	CHECK(output_capture_opens(c.out) == 1);
	CHECK(captured(&c) == (size_t)ref.frames - heard);
	CHECK(starts_with(c.out, &ref, (long)heard, ref.frames - (long)heard));
	CHECK(c.count[EV_ERROR] == 0);
	free(ref.pcm);
	ctx_free(&c);
}

/* The device going away mid-play (OUT_WRITE_GONE) pauses at the point heard:
 * EV_STATE PAUSED, the output closed at once, EV_ERROR "output device gone"
 * with that position, and never STOPPED. Waits for the PAUSED and the error,
 * and returns the error. */
static engine_event_t wait_gone(ctx_t *c) {
	engine_event_t st = {0}, err = {0};
	CHECK(wait_for_state(c, EV_STATE, ENGINE_PAUSED, 2000, &st));
	CHECK(wait_for(c, EV_ERROR, 2000, &err));
	CHECK(strcmp(err.message, "output device gone") == 0);
	CHECK(err.state == ENGINE_PAUSED && err.index == 0 && err.ms == st.ms);
	CHECK(wait_closes(c->out, 1, AT_ONCE_MS));
	test_sleep_ms(20);
	drain(c);
	CHECK(c->last[1] == EV_ERROR && c->last_state[1] == ENGINE_PAUSED);
	return err;
}

static void test_write_gone_pauses_at_heard(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	ref_t ref = load_ref(FIX "s16_44k_4s.wav");
	output_capture_set_delay(c.out, 2048);
	output_capture_set_gate(c.out, 8192);
	const char *paths[] = {FIX "s16_44k_4s.wav"};
	CHECK(play(&c, paths, 1, 0));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	output_capture_gone_writes(c.out, true);
	output_capture_release(c.out);
	engine_event_t err = wait_gone(&c);
	size_t heard = captured(&c);
	CHECK(heard == 12288 - 2048);
	CHECK(err.ms == (uint64_t)heard * 1000 / 44100);
	output_capture_gone_writes(c.out, false);
	CHECK(cmd(&c, CMD_RESUME, 0, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(output_capture_opens(c.out) == 2);
	CHECK(captured(&c) == (size_t)ref.frames);
	CHECK(tail_equals(&c, &ref, 0, ref.frames)); /* from the point heard on */
	CHECK(c.count[EV_ERROR] == 1);
	free(ref.pcm);
	ctx_free(&c);
}

/* The same through the upsampler: the resume carries on mid source frame. */
static void test_write_gone_upsampled_pauses_at_heard(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	ref_t up = upsampled_ref(FIX "s16_22k.wav", 2);
	output_capture_reject_rate(c.out, 22050);
	output_capture_set_delay(c.out, 3001);
	output_capture_set_gate(c.out, 20000);
	const char *paths[] = {FIX "s16_22k.flac"};
	CHECK(play(&c, paths, 1, 0));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	output_capture_gone_writes(c.out, true);
	output_capture_release(c.out);
	wait_gone(&c);
	size_t heard = captured(&c);
	CHECK(heard > 20000 - 3001 && heard % 2 == 1);
	output_capture_gone_writes(c.out, false);
	CHECK(cmd(&c, CMD_RESUME, 0, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(captured(&c) == (size_t)up.frames);
	CHECK(tail_near(&c, &up, 0, up.frames));
	free(up.pcm);
	ctx_free(&c);
}

/* The same at 1.5x: the error's position is the point heard. */
static void test_write_gone_at_speed_pauses_at_heard(void) {
	ctx_t c;
	speed_ctx(&c, NULL, "1.50");
	output_capture_set_delay(c.out, 22050);
	output_capture_set_gate(c.out, 66150);
	const char *paths[] = {FIX "s16_44k_4s.wav"};
	CHECK(play(&c, paths, 1, 0));
	CHECK(output_capture_wait_blocked(c.out, 5000));
	output_capture_gone_writes(c.out, true);
	output_capture_release(c.out);
	engine_event_t err = wait_gone(&c);
	double heard_ms = (double)captured(&c) * 1.5 * 1000 / 44100;
	if (!(fabs((double)err.ms - heard_ms) <= 30)) fprintf(stderr, "gone at %" PRIu64 " ms, heard %.0f\n", err.ms, heard_ms);
	CHECK(fabs((double)err.ms - heard_ms) <= 30);
	output_capture_gone_writes(c.out, false);
	CHECK(cmd(&c, CMD_RESUME, 0, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	drain(&c);
	CHECK(c.count[EV_ERROR] == 1);
	CHECK(labs_diff(captured(&c), 117600) <= 3072);
	ctx_free(&c);
}

/* A headset that goes while its output opens (OUT_EGONE: cleared, or never
 * ready) pauses at the place, as a write that finds it gone does, and never
 * stops; a resume once it is back plays on from there. */
static void test_open_gone_pauses(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	ref_t ref = load_ref(FIX "s16_44k_4s.wav");
	output_capture_gone_device(c.out, true);
	const char *paths[] = {FIX "s16_44k_4s.wav"};
	engine_event_t err = {0};
	CHECK(restore(&c, paths, 1, 0, 1500));
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_PAUSED, 2000, NULL));
	CHECK(cmd(&c, CMD_RESUME, 0, 0));
	CHECK(wait_for(&c, EV_ERROR, 2000, &err));
	CHECK(strcmp(err.message, "output device gone") == 0);
	CHECK(err.state == ENGINE_PAUSED && err.index == 0 && err.ms == 1500);
	test_sleep_ms(20);
	drain(&c);
	CHECK(c.last[1] == EV_ERROR && c.last_state[1] == ENGINE_PAUSED);
	output_capture_gone_device(c.out, false);
	CHECK(cmd(&c, CMD_RESUME, 0, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	drain(&c);
	CHECK(c.count[EV_ERROR] == 1);
	CHECK(captured(&c) == (size_t)(ref.frames - 66150));
	CHECK(tail_equals(&c, &ref, 66150, ref.frames - 66150)); /* from 1500 ms on */
	free(ref.pcm);
	ctx_free(&c);
}

/* Any other write failure still stops (as before). */
static void test_write_failure_still_stops(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	output_capture_set_gate(c.out, 8192);
	const char *paths[] = {FIX "s16_44k_4s.wav"};
	engine_event_t err = {0};
	CHECK(play(&c, paths, 1, 0));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	output_capture_fail_writes(c.out, true);
	output_capture_release(c.out);
	CHECK(wait_for(&c, EV_ERROR, 2000, &err));
	CHECK(strcmp(err.message, "output write failed") == 0);
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_STOPPED, 2000, NULL));
	ctx_free(&c);
}

/* --- DSD as DoP (D6, D10, D12) ---------------------------------------------- */

#define DSD64 FIX "dsd64_1k.dsf" /* 88200 frames as DoP and as PCM */

/* True when captured frames [at, at + frames) are r's DoP words from `from`,
 * unchanged but for the markers: 0x05 first (0xFA when odd) and by turns. */
static bool dop_range_ok(ctx_t *c, size_t at, const ref_t *r, long from, long frames, bool odd) {
	size_t got;
	int ch;
	const int32_t *p = output_capture_frames(c->out, &got, &ch);
	if (!p || !r->pcm || ch != 2 || r->channels != 2 || at + (size_t)frames > got || from + frames > r->frames)
		return false;
	for (long i = 0; i < frames; i++) {
		uint32_t m = ((uint64_t)i + odd) & 1 ? 0xFAu : 0x05u;
		for (int k = 0; k < 2; k++)
			if ((uint32_t)p[(at + (size_t)i) * 2 + k] != (m << 24 | (uint32_t)r->pcm[(from + i) * 2 + k])) return false;
	}
	return true;
}

/* Plays one DSD fixture to the end on c. */
static void play_dsd(ctx_t *c, const char *name) {
	const char *paths[] = {name};
	CHECK(play(c, paths, 1, 0));
	CHECK(wait_for(c, EV_QUEUE_END, 5000, NULL));
	drain(c);
}

/* stderr to /dev/null until stderr_on(the result), around playing that logs
 * a DoP refusal there; CHECK reports there too, so only around the playing. */
static int stderr_off(void) {
	fflush(stderr);
	int saved = dup(2), nul = open("/dev/null", O_WRONLY);
	if (nul >= 0) {
		dup2(nul, 2);
		close(nul);
	}
	return saved;
}

static void stderr_on(int saved) {
	fflush(stderr);
	if (saved < 0) return;
	dup2(saved, 2);
	close(saved);
}

/* play_dsd, quietly. */
static void play_dsd_quiet(ctx_t *c, const char *name) {
	const char *paths[] = {name};
	int q = stderr_off();
	bool ok = play(c, paths, 1, 0) && wait_for(c, EV_QUEUE_END, 5000, NULL);
	stderr_on(q);
	CHECK(ok);
	drain(c);
}

static bool opened(ctx_t *c, int i, uint32_t rate, int bits, bool dop) {
	if (output_capture_opens(c->out) <= i) return false;
	out_format_t f = output_capture_format(c->out, i);
	return f.rate == rate && f.channels == 2 && f.container_bits == bits && f.dop == dop;
}

/* By default DSD plays as DoP at the DSD rate / 16, the decoder's words
 * exactly, markered. */
static void test_engine_dop_bit_exact(void) {
	const char *names[] = {DSD64, FIX "dsd64_1k.dff", FIX "dsd128_1k.dsf"};
	const uint32_t rates[] = {176400, 176400, 352800};
	for (int k = 0; k < 3; k++) {
		ctx_t c;
		ctx_init(&c, NULL);
		ref_t r = load_ref_as(names[k], true);
		play_dsd(&c, names[k]);
		CHECK(c.count[EV_ERROR] == 0);
		CHECK(output_capture_opens(c.out) == 1 && opened(&c, 0, rates[k], 24, true));
		CHECK(r.frames > 0 && captured(&c) == (size_t)r.frames);
		CHECK(dop_range_ok(&c, 0, &r, 0, r.frames, false));
		CHECK(c.ntracks == 1 && c.track_dsd[0] && c.track_dop[0] && c.track_bp[0]);
		free(r.pcm);
		ctx_free(&c);
	}
}

/* Review Focus 3: DoP refused still plays, as PCM, with no error: no DOP_EN
 * (24-bit, exact), no 24 bits (16-bit), and 176.4 kHz refused (as PCM,
 * upsampled: DoP never is). */
static void test_engine_dop_refused_falls_back_to_pcm(void) {
	ref_t pcm = load_ref(DSD64);
	CHECK(pcm.frames == 88200);
	for (int k = 0; k < 3; k++) {
		ctx_t c;
		ctx_init(&c, NULL);
		if (k == 0) output_capture_reject_dop(c.out, true);
		if (k == 1) output_capture_reject_bits(c.out, 24);
		if (k == 2) output_capture_reject_rate(c.out, 176400);
		play_dsd_quiet(&c, DSD64);
		CHECK(c.count[EV_ERROR] == 0);
		CHECK(output_capture_opens(c.out) == 1);
		CHECK(c.ntracks == 1 && c.track_dsd[0] && !c.track_dop[0]);
		if (k == 0) {
			CHECK(opened(&c, 0, 176400, 24, false));
			CHECK(captured(&c) == (size_t)pcm.frames && tail_equals(&c, &pcm, 0, pcm.frames));
			CHECK(c.track_bp[0]);
		} else if (k == 1) {
			CHECK(opened(&c, 0, 176400, 16, false));
			CHECK(captured(&c) == (size_t)pcm.frames);
		} else {
			CHECK(opened(&c, 0, 352800, 24, false));
			CHECK(captured(&c) == 2 * (size_t)pcm.frames);
		}
		ctx_free(&c);
	}
	free(pcm.pcm);
}

/* R8: once the output has refused DoP, DSD loads as PCM while it stays open,
 * past a seek (a drop) too, so a DSD join is gapless: one open. Once it has
 * closed, DoP is tried again. */
static void test_engine_dop_refused_stays_gapless(void) {
	ctx_t c;
	ctx_init(&c, &KEEP_CFG);
	ref_t pcm = load_ref(DSD64);
	output_capture_reject_dop(c.out, true);
	output_capture_set_gate(c.out, 8192);
	const char *paths[] = {DSD64, DSD64};
	int q = stderr_off();
	bool ok = play(&c, paths, 2, 0) && output_capture_wait_blocked(c.out, 2000) && cmd(&c, CMD_SEEK, 103, 0);
	output_capture_release(c.out);
	ok = ok && wait_for(&c, EV_QUEUE_END, 5000, NULL);
	stderr_on(q);
	CHECK(ok);
	drain(&c);
	CHECK(c.count[EV_ERROR] == 0);
	CHECK(output_capture_opens(c.out) == 1 && opened(&c, 0, 176400, 24, false));
	CHECK(pcm.frames == 88200 && captured(&c) == 12288 + (size_t)(pcm.frames - 18169) + (size_t)pcm.frames);
	CHECK(range_equals(&c, 0, &pcm, 0, 12288));
	CHECK(range_equals(&c, 12288, &pcm, 18169, pcm.frames - 18169));
	CHECK(tail_equals(&c, &pcm, 0, pcm.frames));
	CHECK(c.ntracks == 2 && c.track_dsd[1] && !c.track_dop[1]);
	/* Closed (pause_close_ms after the end), and the output takes DoP now. */
	CHECK(wait_closes(c.out, 1, 2000));
	output_capture_reject_dop(c.out, false);
	play_dsd(&c, DSD64);
	CHECK(output_capture_opens(c.out) == 2 && opened(&c, 1, 176400, 24, true));
	CHECK(c.count[EV_ERROR] == 0);
	free(pcm.pcm);
	ctx_free(&c);
}

/* R8: a refusal on Bluetooth is forgotten at CMD_REOPEN: on the DAC the track
 * playing goes on as PCM, and the next DSD track is DoP again. */
static void test_engine_dop_refused_then_reopen_tries_again(void) {
	ctx_t c;
	output_t *b;
	ctx_init_router(&c, NULL, &b, false);
	ref_t r = load_ref_as(DSD64, true);
	output_capture_reject_dop(b, true);
	output_capture_set_gate(b, 8192);
	output_router_target(c.router, true);
	const char *paths[] = {DSD64, DSD64};
	int q = stderr_off();
	bool ok = play(&c, paths, 2, 0) && output_capture_wait_blocked(b, 2000);
	output_router_target(c.router, false);
	ok = ok && cmd(&c, CMD_REOPEN, 0, 0);
	output_capture_release(b);
	ok = ok && wait_for(&c, EV_QUEUE_END, 5000, NULL);
	stderr_on(q);
	CHECK(ok);
	drain(&c);
	CHECK(c.count[EV_ERROR] == 0);
	CHECK(output_capture_opens(b) == 1 && !output_capture_format(b, 0).dop);
	CHECK(output_capture_opens(c.out) == 2 && opened(&c, 0, 176400, 24, false) && opened(&c, 1, 176400, 24, true));
	CHECK(r.frames == 88200 && captured(&c) > (size_t)r.frames);
	CHECK(dop_range_ok(&c, captured(&c) - (size_t)r.frames, &r, 0, r.frames, false));
	free(r.pcm);
	ctx_free(&c);
}

/* R8: CMD_REOPEN forgets a refusal even when no output was left open: on
 * Bluetooth DoP is refused and then PCM too (the tracks are skipped), and on
 * the DAC the next DSD track is DoP. */
static void test_engine_dop_refusal_forgotten_at_reopen_when_closed(void) {
	ctx_t c;
	output_t *b;
	ctx_init_router(&c, NULL, &b, false);
	output_capture_reject_dop(b, true);
	output_capture_reject_bits(b, 24);
	output_capture_reject_bits(b, 16);
	output_router_target(c.router, true);
	const char *paths[] = {DSD64, DSD64};
	int q = stderr_off();
	bool ok = play(&c, paths, 2, 0) && wait_for(&c, EV_QUEUE_END, 5000, NULL);
	stderr_on(q);
	CHECK(ok);
	drain(&c);
	CHECK(output_capture_opens(b) == 0 && c.count[EV_ERROR] == 2);
	output_router_target(c.router, false);
	CHECK(cmd(&c, CMD_REOPEN, 0, 0));
	play_dsd(&c, DSD64);
	CHECK(output_capture_opens(c.out) == 1 && opened(&c, 0, 176400, 24, true));
	CHECK(c.count[EV_ERROR] == 2);
	ctx_free(&c);
}

/* Review Focus 2: PCM after DoP reopens without it (DOP_EN back to 0). */
static void test_engine_pcm_after_dop_opens_without_dop(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	ref_t r = load_ref_as(DSD64, true), flac = load_ref(FIX "s16_48k.flac");
	const char *paths[] = {DSD64, FIX "s16_48k.flac"};
	CHECK(play(&c, paths, 2, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	drain(&c);
	CHECK(c.count[EV_ERROR] == 0);
	CHECK(output_capture_opens(c.out) == 2);
	CHECK(opened(&c, 0, 176400, 24, true) && opened(&c, 1, 48000, 16, false));
	CHECK(c.ntracks == 2 && c.track_dsd[0] && c.track_dop[0] && !c.track_dsd[1] && !c.track_dop[1]);
	CHECK(captured(&c) == (size_t)(r.frames + flac.frames));
	CHECK(dop_range_ok(&c, 0, &r, 0, r.frames, false));
	CHECK(tail_equals(&c, &flac, 0, flac.frames));
	free(r.pcm);
	free(flac.pcm);
	ctx_free(&c);
}

/* CMD_SET_DOP 0: PCM, exact; back on, the next track is DoP again. */
static void test_engine_dop_off_plays_pcm(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	ref_t pcm = load_ref(DSD64);
	CHECK(cmd(&c, CMD_SET_DOP, 0, 0));
	play_dsd(&c, DSD64);
	CHECK(output_capture_opens(c.out) == 1 && opened(&c, 0, 176400, 24, false));
	CHECK(captured(&c) == (size_t)pcm.frames && tail_equals(&c, &pcm, 0, pcm.frames));
	CHECK(c.ntracks == 1 && c.track_dsd[0] && !c.track_dop[0] && c.track_bp[0]);
	CHECK(cmd(&c, CMD_SET_DOP, 0, 1));
	play_dsd(&c, DSD64);
	CHECK(output_capture_opens(c.out) == 2 && opened(&c, 1, 176400, 24, true));
	CHECK(c.count[EV_ERROR] == 0);
	free(pcm.pcm);
	ctx_free(&c);
}

/* Review Focus 2: DoP words never go through the DSP. An inactive chain (a
 * flat EQ, ReplayGain on an untagged file) keeps DoP, exact; an active one
 * plays the track as PCM, processed. */
static void test_engine_dop_never_processed(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	ref_t r = load_ref_as(DSD64, true);
	CHECK(set_dsp(&c, "eq=flat rg=track"));
	play_dsd(&c, DSD64);
	CHECK(output_capture_opens(c.out) == 1 && opened(&c, 0, 176400, 24, true));
	CHECK(captured(&c) == (size_t)r.frames && dop_range_ok(&c, 0, &r, 0, r.frames, false));
	CHECK(c.ntracks == 1 && c.track_bp[0] && c.track_dop[0]);
	free(r.pcm);
	ctx_free(&c);

	ctx_init(&c, NULL);
	dsp_settings_t bass = settings("eq=bass");
	ref_t want = dsp_ref(DSD64, 24, &bass, NULL, 0);
	CHECK(engine_set_dsp(c.e, &bass));
	play_dsd(&c, DSD64);
	CHECK(c.count[EV_ERROR] == 0);
	CHECK(output_capture_opens(c.out) == 1 && opened(&c, 0, 176400, 24, false));
	CHECK(captured(&c) == (size_t)want.frames && tail_equals(&c, &want, 0, want.frames));
	CHECK(c.ntracks == 1 && !c.track_bp[0] && c.track_dsd[0] && !c.track_dop[0]);
	free(want.pcm);
	ctx_free(&c);
}

/* D12: a gapless join of two DoP tracks, the first of an odd length: one
 * open, and the markers alternate across the join. */
static void test_engine_dop_markers_across_gapless(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	ref_t a = load_ref_as(FIX "dsd64_oddframes.dsf", true), b = load_ref_as(DSD64, true);
	CHECK(a.frames == 52921 && b.frames == 88200);
	const char *paths[] = {FIX "dsd64_oddframes.dsf", DSD64};
	CHECK(play(&c, paths, 2, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	drain(&c);
	CHECK(c.count[EV_ERROR] == 0);
	CHECK(output_capture_opens(c.out) == 1 && opened(&c, 0, 176400, 24, true));
	CHECK(captured(&c) == (size_t)(a.frames + b.frames));
	CHECK(dop_range_ok(&c, 0, &a, 0, a.frames, false));
	CHECK(dop_range_ok(&c, (size_t)a.frames, &b, 0, b.frames, a.frames & 1));
	free(a.pcm);
	free(b.pcm);
	ctx_free(&c);
}

/* D12: a seek drops the output, and the markers start again at 0x05, on an
 * odd frame too. The writer parks at the start of the third chunk (8192
 * frames in), which goes out whole before the seek is taken. */
static void test_engine_dop_markers_restart_after_seek(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	ref_t r = load_ref_as(DSD64, true);
	output_capture_set_gate(c.out, 8192);
	const char *paths[] = {DSD64};
	CHECK(play(&c, paths, 1, 0));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	CHECK(cmd(&c, CMD_SEEK, 103, 0)); /* frame 18169 */
	output_capture_release(c.out);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	drain(&c);
	CHECK(c.count[EV_ERROR] == 0 && output_capture_opens(c.out) == 1);
	CHECK(captured(&c) == 12288 + (size_t)(r.frames - 18169));
	CHECK(dop_range_ok(&c, 0, &r, 0, 12288, false));
	CHECK(dop_range_ok(&c, 12288, &r, 18169, r.frames - 18169, false));
	free(r.pcm);
	ctx_free(&c);
}

/* D12: the markers start again at 0x05 after a drain, though the track before
 * it had an odd length (52921 frames). */
static void test_engine_dop_markers_restart_after_drain(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	ref_t a = load_ref_as(FIX "dsd64_oddframes.dsf", true), b = load_ref_as(DSD64, true);
	CHECK(a.frames == 52921);
	play_dsd(&c, FIX "dsd64_oddframes.dsf");
	play_dsd(&c, DSD64);
	CHECK(c.count[EV_ERROR] == 0);
	CHECK(captured(&c) == (size_t)(a.frames + b.frames));
	CHECK(dop_range_ok(&c, 0, &a, 0, a.frames, false));
	CHECK(dop_range_ok(&c, (size_t)a.frames, &b, 0, b.frames, false));
	free(a.pcm);
	free(b.pcm);
	ctx_free(&c);
}

/* What the engine writes for a DSD file as PCM from `from` with settings s,
 * from a fresh DSP: dsp_ref's chunks from there, dithered to 24 bits (the rng
 * from 1: DoP before it never dithers). */
static ref_t dsd_pcm_ref_from(const char *name, long from, const dsp_settings_t *s) {
	ref_t r = load_ref(name);
	dsp_t *d = dsp_create();
	uint32_t rng = 1;
	CHECK(r.pcm && d && dsp_configure(d, r.rate, s));
	for (long f = from; r.pcm && d && f < r.frames; f += 4096) {
		long n = r.frames - f < 4096 ? r.frames - f : 4096;
		int32_t *p = r.pcm + f * 2;
		CHECK(dsp_process(d, p, n, p, n) == n);
		pcm_quantize(p, n * 2, 24, &rng);
	}
	dsp_destroy(d);
	return r;
}

/* D10: a DSP change that makes the chain active while DoP plays goes on as
 * PCM from the point heard: a reopen without DoP, and every frame of the DoP
 * open is an exact, markered decoder word (none was processed). DSD128's DoP
 * runs at twice its PCM rate, so the point heard is half as many PCM frames.
 * Paused, the track resumes as PCM. */
static void test_engine_dop_dsp_change_restarts_as_pcm(void) {
	ctx_t c;
	dsp_settings_t bass = settings("eq=bass");
	const char *names[] = {DSD64, FIX "dsd128_1k.dsf"};
	const uint32_t dop_rates[] = {176400, 352800};
	for (int k = 0; k < 2; k++) {
		ctx_init(&c, NULL);
		ref_t r = load_ref_as(names[k], true);
		long from = (long)(12288 * 176400ull / dop_rates[k]); /* the 12288 DoP frames heard, as PCM */
		ref_t want = dsd_pcm_ref_from(names[k], from, &bass);
		CHECK(want.frames == 88200 && r.frames == (long)(88200ull * dop_rates[k] / 176400));
		output_capture_set_gate(c.out, 8192);
		const char *paths[] = {names[k]};
		CHECK(play(&c, paths, 1, 0));
		CHECK(output_capture_wait_blocked(c.out, 2000));
		CHECK(engine_set_dsp(c.e, &bass));
		output_capture_release(c.out);
		CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
		drain(&c);
		CHECK(c.count[EV_ERROR] == 0);
		CHECK(output_capture_opens(c.out) == 2);
		CHECK(opened(&c, 0, dop_rates[k], 24, true) && opened(&c, 1, 176400, 24, false));
		CHECK(captured(&c) == 12288 + (size_t)(want.frames - from));
		CHECK(dop_range_ok(&c, 0, &r, 0, 12288, false));
		CHECK(range_equals(&c, 12288, &want, from, want.frames - from));
		CHECK(c.ntracks == 2 && c.track_dop[0] && c.track_bp[0]);
		CHECK(c.track_dsd[1] && !c.track_dop[1] && !c.track_bp[1]);
		CHECK(c.track_ms[1] == (uint64_t)from * 1000 / 176400); /* 69, 34 */
		free(want.pcm);
		free(r.pcm);
		ctx_free(&c);
	}

	ctx_init(&c, NULL);
	ref_t want = dsd_pcm_ref_from(DSD64, 0, &bass);
	const char *paths[] = {DSD64};
	CHECK(restore(&c, paths, 1, 0, 0));
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_PAUSED, 2000, NULL));
	CHECK(engine_set_dsp(c.e, &bass));
	CHECK(cmd(&c, CMD_RESUME, 0, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	drain(&c);
	CHECK(c.count[EV_ERROR] == 0);
	CHECK(output_capture_opens(c.out) == 1 && opened(&c, 0, 176400, 24, false));
	CHECK(captured(&c) == (size_t)want.frames && tail_equals(&c, &want, 0, want.frames));
	free(want.pcm);
	ctx_free(&c);
}

/* A DSD128 track paused as DoP and released, resumed with the chain active:
 * it reloads as PCM, at half DoP's rate, from the same point (units_at). */
static void test_engine_dop128_released_resumes_as_pcm(void) {
	ctx_t c;
	ctx_init(&c, &KEEP_CFG);
	const char *name = FIX "dsd128_1k.dsf";
	ref_t r = load_ref_as(name, true);
	const char *paths[] = {name};
	size_t point = play_and_pause(&c, paths, 1);
	CHECK(point > 0 && point % 2 == 0 && opened(&c, 0, 352800, 24, true));
	CHECK(cmd(&c, CMD_RELEASE, 0, 0));
	CHECK(wait_for(&c, EV_STATE, 2000, NULL));
	dsp_settings_t bass = settings("eq=bass");
	CHECK(engine_set_dsp(c.e, &bass));
	ref_t want = dsd_pcm_ref_from(name, (long)point / 2, &bass);
	CHECK(cmd(&c, CMD_RESUME, 0, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	drain(&c);
	CHECK(c.count[EV_ERROR] == 0);
	CHECK(output_capture_opens(c.out) == 2 && opened(&c, 1, 176400, 24, false));
	CHECK(dop_range_ok(&c, 0, &r, 0, (long)point, false));
	CHECK(captured(&c) == point + (size_t)(want.frames - (long)point / 2));
	CHECK(range_equals(&c, point, &want, (long)point / 2, want.frames - (long)point / 2));
	free(want.pcm);
	free(r.pcm);
	ctx_free(&c);
}

/* D10, a change of speed (the restart that speed makes anyway): the DoP open
 * has only exact words, and the rest plays as PCM, at 1.5x. */
static void test_engine_dop_speed_change_restarts_as_pcm(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	ref_t r = load_ref_as(DSD64, true);
	output_capture_set_gate(c.out, 8192);
	const char *paths[] = {DSD64};
	CHECK(play(&c, paths, 1, 0));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	CHECK(set_dsp(&c, "speed=1.50"));
	output_capture_release(c.out);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	drain(&c);
	CHECK(c.count[EV_ERROR] == 0);
	CHECK(output_capture_opens(c.out) == 2);
	CHECK(opened(&c, 0, 176400, 24, true) && opened(&c, 1, 176400, 24, false));
	CHECK(dop_range_ok(&c, 0, &r, 0, 12288, false));
	/* (88200 - 12288) / 1.5 = 50608 frames of PCM, to within sonic's flush */
	size_t rest = captured(&c) - 12288;
	CHECK(rest > 49000 && rest < 52000);
	CHECK(c.ntracks == 2 && c.track_dop[0] && c.track_dsd[1] && !c.track_dop[1] && !c.track_bp[1]);
	free(r.pcm);
	ctx_free(&c);
}

/* --- a source that is not files (decoder_source_t) -------------------------- */

/* test:<fixture>: the fixture through a fopencookie FILE that reads at most
 * 2 KiB at a time, as a stream does. While src_lost_open is set, opens fail
 * lost; while src_lost_read is, reads do. test:refused:<anything> fails as a
 * refused Spotify track does (not lost); test:slow:<anything> too, after
 * 150 ms, and src_slow counts them. */
static atomic_bool src_lost_open, src_lost_read;
static atomic_int src_slow;

typedef struct {
	FILE *f;  /* the fixture */
	FILE *as; /* the stream given out */
	bool lost;
} tsrc_t;

#define TSRC_MAX 8
static tsrc_t *tsrc_open_list[TSRC_MAX];
static pthread_mutex_t tsrc_mu = PTHREAD_MUTEX_INITIALIZER;

static ssize_t tsrc_read(void *cookie, char *buf, size_t n) {
	tsrc_t *t = cookie;
	if (atomic_load(&src_lost_read)) {
		t->lost = true;
		return -1;
	}
	size_t got = fread(buf, 1, n < 2048 ? n : 2048, t->f);
	return ferror(t->f) ? -1 : (ssize_t)got;
}

static int tsrc_seek(void *cookie, off64_t *off, int whence) {
	tsrc_t *t = cookie;
	if (fseeko(t->f, *off, whence) != 0) return -1;
	*off = ftello(t->f);
	return 0;
}

static int tsrc_close(void *cookie) {
	tsrc_t *t = cookie;
	pthread_mutex_lock(&tsrc_mu);
	for (int i = 0; i < TSRC_MAX; i++)
		if (tsrc_open_list[i] == t) tsrc_open_list[i] = NULL;
	pthread_mutex_unlock(&tsrc_mu);
	fclose(t->f);
	free(t);
	return 0;
}

static FILE *tsrc_open(const char *path, bool *lost, char *err, size_t errlen) {
	*lost = false;
	if (atomic_load(&src_lost_open)) {
		*lost = true;
		snprintf(err, errlen, "test: gone");
		return NULL;
	}
	bool slow = strncmp(path, "test:slow:", 10) == 0;
	if (slow) {
		atomic_fetch_add(&src_slow, 1);
		test_sleep_ms(150);
	}
	if (slow || strncmp(path, "test:refused:", 13) == 0) {
		snprintf(err, errlen, "spotify: refused");
		return NULL;
	}
	tsrc_t *t = calloc(1, sizeof *t);
	if (!t) return NULL;
	t->f = fopen(path + 5, "rb");
	cookie_io_functions_t io = {.read = tsrc_read, .seek = tsrc_seek, .close = tsrc_close};
	t->as = t->f ? fopencookie(t, "rb", io) : NULL;
	if (!t->as) {
		if (t->f) fclose(t->f);
		free(t);
		snprintf(err, errlen, "test: no file");
		return NULL;
	}
	pthread_mutex_lock(&tsrc_mu);
	for (int i = 0; i < TSRC_MAX; i++)
		if (!tsrc_open_list[i]) {
			tsrc_open_list[i] = t;
			break;
		}
	pthread_mutex_unlock(&tsrc_mu);
	return t->as;
}

static bool tsrc_lost(FILE *f) {
	bool lost = false;
	pthread_mutex_lock(&tsrc_mu);
	for (int i = 0; i < TSRC_MAX; i++)
		if (tsrc_open_list[i] && tsrc_open_list[i]->as == f) lost = tsrc_open_list[i]->lost;
	pthread_mutex_unlock(&tsrc_mu);
	return lost;
}

static bool tsrc_gain(const char *path, media_gain_t *g) {
	(void)path;
	*g = media_gain_unknown();
	return false;
}

static const decoder_source_t test_source = {.prefix = "test:", .open = tsrc_open, .lost = tsrc_lost, .gain = tsrc_gain};

static void source_on(void) {
	atomic_store(&src_lost_open, false);
	atomic_store(&src_lost_read, false);
	decoder_add_source(&test_source);
}

#define SRC_20S "test:" FIX "vorbis_20s.ogg"
#define SRC_4S "test:" FIX "vorbis_44k.ogg"
/* One engine chunk, in ms at 44.1 kHz (rounded up). */
#define CHUNK_MS 93

/* Plays paths gated at 10 s (half of vorbis_20s), loses the source there and
 * waits for the pause: returns the EV_ERROR, *heard the frames heard. */
static engine_event_t lose_at_half(ctx_t *c, const char *const *paths, size_t n, size_t *heard) {
	engine_event_t st = {0}, er = {0};
	output_capture_set_gate(c->out, 441000);
	CHECK(play(c, paths, n, 0));
	CHECK(output_capture_wait_blocked(c->out, 5000));
	atomic_store(&src_lost_read, true);
	output_capture_release(c->out);
	CHECK(wait_for_state(c, EV_STATE, ENGINE_PAUSED, 5000, &st));
	CHECK(wait_for(c, EV_ERROR, 2000, &er));
	CHECK(c->last[0] == EV_STATE); /* PAUSED, then the error */
	CHECK(strcmp(er.message, "source gone") == 0);
	CHECK(st.index == 0 && er.index == 0 && st.ms == er.ms && er.state == ENGINE_PAUSED);
	*heard = captured(c);
	return er;
}

/* Review Focus 1: the source goes mid-song (a read fails lost): paused at
 * the point heard, the output closed, EV_ERROR "source gone"; no skip (the
 * next track is not loaded, the queue does not end). */
static void test_engine_source_lost_read(void) {
	source_on();
	ctx_t c;
	ctx_init(&c, NULL);
	const char *paths[] = {SRC_20S, SRC_4S};
	size_t heard;
	engine_event_t er = lose_at_half(&c, paths, 2, &heard);
	uint64_t heard_ms = (uint64_t)heard * 1000 / 44100;
	CHECK(heard >= 441000);
	CHECK(er.ms + CHUNK_MS >= heard_ms && er.ms <= heard_ms + CHUNK_MS);
	test_sleep_ms(100);
	drain(&c);
	CHECK(c.count[EV_QUEUE_END] == 0);
	CHECK(c.nerrors == 1);
	for (int i = 0; i < c.ntracks; i++) CHECK(c.tracks[i] == 0);
	CHECK(c.last_state[1] == ENGINE_PAUSED);
	CHECK(output_capture_closes(c.out) == 1);
	CHECK(captured(&c) == heard); /* nothing more was written */
	ctx_free(&c);
	decoder_add_source(NULL);
}

/* The source back, a resume opens the track again and plays on from the
 * point heard, sample for sample. */
static void test_engine_source_lost_resume(void) {
	source_on();
	ctx_t c;
	ctx_init(&c, NULL);
	ref_t ref = load_ref(FIX "vorbis_20s.ogg");
	const char *paths[] = {SRC_20S};
	size_t heard;
	engine_event_t er = lose_at_half(&c, paths, 1, &heard);
	atomic_store(&src_lost_read, false);
	engine_event_t ev;
	CHECK(cmd(&c, CMD_RESUME, 0, 0));
	CHECK(wait_for(&c, EV_TRACK, 2000, &ev));
	CHECK(ev.index == 0 && ev.ms == er.ms && ev.state == ENGINE_PLAYING);
	CHECK(wait_for(&c, EV_QUEUE_END, 10000, &ev));
	CHECK(ev.played_out);
	CHECK(ref.frames == 882000);
	CHECK(captured(&c) == (size_t)ref.frames);
	CHECK(range_equals(&c, heard, &ref, (long)heard, ref.frames - (long)heard));
	CHECK(c.nerrors == 1);
	free(ref.pcm);
	ctx_free(&c);
	decoder_add_source(NULL);
}

/* A jump to a track whose source is gone at its open: paused on it, at its
 * start, the output closed; announced (duration unknown), "source gone", no
 * skip. The source back, a resume plays it. */
static void test_engine_source_lost_open(void) {
	source_on();
	ctx_t c;
	ctx_init(&c, NULL);
	const char *paths[] = {SRC_4S, SRC_20S, SRC_4S};
	engine_event_t ev;
	output_capture_set_gate(c.out, 8192);
	CHECK(play(&c, paths, 3, 0));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	atomic_store(&src_lost_open, true);
	CHECK(jump(&c, 1, 0, false));
	output_capture_release(c.out);
	CHECK(wait_track(&c, 1, 2000, &ev));
	CHECK(ev.ms == 0 && ev.duration_ms == 0 && !ev.bit_perfect && ev.factor == 0 && ev.state == ENGINE_PAUSED);
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_PAUSED, 2000, &ev));
	CHECK(ev.index == 1 && ev.ms == 0);
	CHECK(wait_for(&c, EV_ERROR, 2000, &ev));
	CHECK(ev.index == 1 && ev.ms == 0 && strcmp(ev.message, "source gone") == 0);
	test_sleep_ms(100);
	drain(&c);
	CHECK(c.count[EV_QUEUE_END] == 0 && c.nerrors == 1);
	CHECK(c.tracks[c.ntracks - 1] == 1);
	CHECK(output_capture_closes(c.out) == 1);

	/* Still gone: a resume is lost again, paused there, not announced again. */
	int ntracks = c.ntracks;
	CHECK(cmd(&c, CMD_RESUME, 0, 0));
	CHECK(wait_for(&c, EV_ERROR, 2000, &ev));
	CHECK(ev.index == 1 && strcmp(ev.message, "source gone") == 0);
	CHECK(c.last[0] == EV_STATE && c.last_state[0] == ENGINE_PAUSED);
	CHECK(c.ntracks == ntracks);

	atomic_store(&src_lost_open, false);
	CHECK(cmd(&c, CMD_RESUME, 0, 0));
	CHECK(wait_track(&c, 1, 2000, &ev));
	CHECK(ev.ms == 0 && ev.duration_ms == 20000 && ev.state == ENGINE_PLAYING);
	CHECK(wait_for(&c, EV_QUEUE_END, 10000, NULL));
	CHECK(c.tracks[c.ntracks - 1] == 2);
	ctx_free(&c);
	decoder_add_source(NULL);
}

/* Review Focus 2: a queue restored with its source gone (no Wi-Fi yet, no
 * helper): its place survives, with no cascade of errors: EV_TRACK at
 * 12 000 ms, PAUSED, "source gone", then EV_QUEUE. The source back, a resume
 * plays from 12 000 ms. */
static void test_engine_restore_source_lost(void) {
	source_on();
	atomic_store(&src_lost_open, true);
	ctx_t c;
	ctx_init(&c, NULL);
	ref_t ref = load_ref(FIX "vorbis_20s.ogg");
	const char *paths[] = {SRC_20S, SRC_4S};
	engine_event_t ev;
	CHECK(restore(&c, paths, 2, 0, 12000));
	CHECK(wait_for(&c, EV_TRACK, 2000, &ev));
	CHECK(ev.index == 0 && ev.ms == 12000 && ev.duration_ms == 0 && !ev.bit_perfect && ev.factor == 0 &&
		  ev.state == ENGINE_PAUSED);
	CHECK(wait_for(&c, EV_STATE, 2000, &ev));
	CHECK(ev.state == ENGINE_PAUSED && ev.index == 0 && ev.ms == 12000);
	CHECK(wait_for(&c, EV_ERROR, 2000, &ev));
	CHECK(ev.index == 0 && ev.ms == 12000 && strcmp(ev.message, "source gone") == 0);
	CHECK(c.queue_seq == 0); /* the EV_QUEUE comes after */
	CHECK(wait_queue(&c, 1, 2000));
	test_sleep_ms(50);
	drain(&c);
	CHECK(c.nerrors == 1 && c.count[EV_QUEUE_END] == 0 && c.ntracks == 1);
	CHECK(output_capture_opens(c.out) == 0);

	atomic_store(&src_lost_open, false);
	CHECK(cmd(&c, CMD_RESUME, 0, 0));
	CHECK(wait_for(&c, EV_TRACK, 2000, &ev));
	CHECK(ev.index == 0 && ev.ms == 12000 && ev.duration_ms == 20000 && ev.state == ENGINE_PLAYING);
	CHECK(wait_for(&c, EV_QUEUE_END, 10000, NULL));
	size_t want = (size_t)ref.frames - 529200;
	CHECK(captured(&c) == want + 44100 * 4);
	CHECK(range_equals(&c, 0, &ref, 529200, (long)want));
	free(ref.pcm);
	ctx_free(&c);
	decoder_add_source(NULL);
}

/* A track the source refuses (not lost) is an ordinary open failure: skipped,
 * as today. */
static void test_engine_refused_skips(void) {
	source_on();
	ctx_t c;
	ctx_init(&c, NULL);
	const char *paths[] = {"test:refused:x", SRC_4S};
	engine_event_t ev;
	CHECK(play(&c, paths, 2, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, &ev));
	CHECK(ev.played_out);
	CHECK(c.nerrors == 1 && c.errors[0] == 0);
	CHECK(strcmp(c.last_error, "cannot open: spotify: refused") == 0);
	CHECK(c.ntracks == 1 && c.tracks[0] == 1);
	CHECK(captured(&c) == 44100 * 4);
	ctx_free(&c);
	decoder_add_source(NULL);
}

/* CMD_STOP while the queue's tracks fail to open one after another: the one
 * being opened is the last tried, and not reported; the queue has not ended,
 * and a resume tries that track again. */
static void test_engine_stop_while_failing(void) {
	source_on();
	atomic_store(&src_slow, 0);
	ctx_t c;
	ctx_init(&c, NULL);
	const char *paths[] = {"test:slow:a", "test:slow:b", "test:slow:c", "test:slow:d", SRC_4S};
	engine_event_t ev;
	CHECK(play(&c, paths, 5, 0));
	CHECK(wait_for(&c, EV_ERROR, 2000, &ev));
	CHECK(ev.index == 0);
	CHECK(cmd(&c, CMD_STOP, 0, 0));
	test_sleep_ms(700);
	drain(&c);
	CHECK(atomic_load(&src_slow) == 2 && c.nerrors == 1);
	CHECK(c.count[EV_QUEUE_END] == 0 && c.ntracks == 0 && c.last_state[1] == ENGINE_STOPPED);
	CHECK(captured(&c) == 0);

	CHECK(cmd(&c, CMD_RESUME, 0, 0));
	CHECK(wait_for(&c, EV_ERROR, 2000, &ev));
	CHECK(ev.index == 1);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, &ev)); /* the stop is spent: on to the one that plays */
	CHECK(ev.played_out && c.nerrors == 4 && c.ntracks == 1 && c.tracks[0] == 4);
	ctx_free(&c);
	decoder_add_source(NULL);
}

/* A new queue asked for while the old one's tracks fail to open: no more of
 * them are tried, the one that failed meanwhile is not reported, no STOPPED
 * comes between, and the old queue's events are told from the new one's. */
static void test_engine_play_while_failing(void) {
	source_on();
	atomic_store(&src_slow, 0);
	ctx_t c;
	ctx_init(&c, NULL);
	const char *old[] = {"test:slow:a", "test:slow:b", "test:slow:c", "test:slow:d", "test:slow:e"}, *new[] = {SRC_4S};
	engine_event_t ev;
	CHECK(play(&c, old, 5, 0));
	CHECK(wait_for(&c, EV_ERROR, 2000, &ev));
	CHECK(!engine_event_stale(c.e, &ev));
	CHECK(!engine_open_moot(c.e));
	CHECK(play(&c, new, 1, 0));
	CHECK(engine_open_moot(c.e));
	CHECK(engine_event_stale(c.e, &ev));
	CHECK(wait_for(&c, EV_STATE, 2000, &ev));
	CHECK(ev.state == ENGINE_PLAYING && !engine_event_stale(c.e, &ev));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, &ev));
	CHECK(ev.played_out && !engine_event_stale(c.e, &ev));
	CHECK(atomic_load(&src_slow) == 2 && c.nerrors == 1);
	CHECK(c.ntracks == 1 && captured(&c) == 44100 * 4);

	/* An empty one says that it stopped, though the engine had already. */
	CHECK(play(&c, old, 5, 0));
	CHECK(wait_for(&c, EV_ERROR, 2000, &ev));
	int states = c.count[EV_STATE];
	CHECK(play(&c, NULL, 0, 0));
	test_sleep_ms(400);
	drain(&c);
	CHECK(c.count[EV_STATE] == states + 1 && c.last_state[1] == ENGINE_STOPPED);
	ctx_free(&c);
	decoder_add_source(NULL);
}

/* A queue that began and ended unread before the next one was asked for: its
 * tracks and its end are told as dead, its states are not, nor anything of
 * the new queue. */
static void test_engine_old_queue_events_dead(void) {
	source_on();
	ctx_t c;
	ctx_init(&c, NULL);
	const char *old[] = {FIX "album_vorbis_1.ogg"}, *new[] = {SRC_4S};
	CHECK(engine_play(c.e, old, 1, 0));
	test_sleep_ms(1500);
	CHECK(engine_play(c.e, new, 1, 0));
	int dead[2] = {0}, live[2] = {0}; /* EV_TRACK, EV_QUEUE_END */
	bool state_dead = false;
	engine_event_t ev;
	for (int i = 0; i < 1000 && !live[1]; i++) {
		while (engine_poll_event(c.e, &ev)) {
			int *n = engine_event_dead(c.e, &ev) ? dead : live;
			if (ev.type == EV_TRACK) n[0]++;
			if (ev.type == EV_QUEUE_END) n[1]++;
			if (ev.type == EV_STATE && n == dead) state_dead = true;
		}
		test_sleep_ms(5);
	}
	CHECK(dead[0] == 1 && dead[1] == 1);
	CHECK(live[0] == 1 && live[1] == 1);
	CHECK(!state_dead);
	ctx_free(&c);
	decoder_add_source(NULL);
}

/* A pause, or a write that finds the device gone, while the output still
 * holds the previous track's tail reloads that track, and finds its source
 * gone: one EV_STATE PAUSED, then its EV_TRACK and "source gone" only (no
 * "output device gone"), paused released in it. */
static void test_engine_tail_reload_source_lost(void) {
	for (int gone = 0; gone < 2; gone++) {
		source_on();
		ctx_t c;
		ctx_init(&c, NULL);
		ref_t first = load_ref(FIX "album_vorbis_1.ogg");
		output_capture_set_delay(c.out, 22050);
		output_capture_set_gate(c.out, (size_t)first.frames + 4096);
		const char *paths[] = {"test:" FIX "album_vorbis_1.ogg", "test:" FIX "album_vorbis_2.ogg"};
		engine_event_t ev;
		CHECK(play(&c, paths, 2, 0));
		CHECK(output_capture_wait_blocked(c.out, 2000)); /* in the second track's first chunks */
		drain(&c);
		int states = c.count[EV_STATE];
		atomic_store(&src_lost_open, true);
		if (gone)
			output_capture_gone_writes(c.out, true);
		else
			CHECK(cmd(&c, CMD_PAUSE, 0, 0));
		output_capture_release(c.out);
		CHECK(wait_for(&c, EV_ERROR, 2000, &ev));
		CHECK(ev.index == 0 && strcmp(ev.message, "source gone") == 0);
		test_sleep_ms(100);
		drain(&c);
		CHECK(c.count[EV_STATE] == states + 1 && c.last_state[1] == ENGINE_PAUSED);
		CHECK(c.nerrors == 1);
		CHECK(c.tracks[c.ntracks - 1] == 0);
		CHECK(output_capture_closes(c.out) == 1);
		/* Back: the resume plays the first track's tail, then the second. */
		output_capture_gone_writes(c.out, false);
		atomic_store(&src_lost_open, false);
		CHECK(cmd(&c, CMD_RESUME, 0, 0));
		CHECK(wait_track(&c, 1, 5000, &ev));
		CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
		free(first.pcm);
		ctx_free(&c);
		decoder_add_source(NULL);
	}
}

/* --- a live track (the source's `live`) ------------------------------------ */

/* live:<fixture>: test:'s source, as a live one; it has no length and no place
 * to go to. */
static const decoder_source_t live_source = {
	.prefix = "live:", .live = true, .open = tsrc_open, .lost = tsrc_lost, .gain = tsrc_gain};

static void live_on(void) {
	source_on();
	decoder_add_source(&live_source);
}

#define LIVE_4S "live:" FIX "vorbis_44k.ogg"

/* A restored place means nothing to a live track: it opens at 0, with no
 * length, and the resume plays from its beginning. */
static void test_engine_live_restore_opens_at_0(void) {
	live_on();
	ctx_t c;
	ctx_init(&c, NULL);
	ref_t ref = load_ref(FIX "vorbis_44k.ogg");
	const char *paths[] = {LIVE_4S};
	engine_event_t ev;
	CHECK(restore(&c, paths, 1, 0, 30000));
	CHECK(wait_for(&c, EV_TRACK, 2000, &ev));
	CHECK(ev.index == 0 && ev.ms == 0 && ev.duration_ms == 0);
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_PAUSED, 2000, &ev));
	CHECK(ev.ms == 0);
	CHECK(cmd(&c, CMD_RESUME, 0, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 10000, &ev));
	CHECK(captured(&c) == (size_t)ref.frames);
	CHECK(range_equals(&c, 0, &ref, 0, ref.frames));
	CHECK(c.nerrors == 0);
	free(ref.pcm);
	ctx_free(&c);
	decoder_add_source(NULL);
}

/* The source gone at a restore: the place is kept as ever (the track is not
 * yet known to be live), and once it opens that place means nothing. */
static void test_engine_live_restore_lost_resumes_at_0(void) {
	live_on();
	atomic_store(&src_lost_open, true);
	ctx_t c;
	ctx_init(&c, NULL);
	const char *paths[] = {LIVE_4S};
	engine_event_t ev;
	CHECK(restore(&c, paths, 1, 0, 30000));
	CHECK(wait_for(&c, EV_ERROR, 2000, &ev));
	CHECK(strcmp(ev.message, "source gone") == 0);
	atomic_store(&src_lost_open, false);
	CHECK(cmd(&c, CMD_RESUME, 0, 0));
	CHECK(wait_for(&c, EV_TRACK, 2000, &ev));
	CHECK(ev.ms == 0 && ev.duration_ms == 0 && ev.state == ENGINE_PLAYING);
	CHECK(wait_for(&c, EV_QUEUE_END, 10000, NULL));
	CHECK(captured(&c) == 44100 * 4);
	ctx_free(&c);
	decoder_add_source(NULL);
}

/* After a release, and after the source going mid-song (the lost source's
 * contract, engine.h), a resume reconnects: at 0, not at the place heard. */
static void test_engine_live_release_resumes_at_0(void) {
	for (int gone = 0; gone < 2; gone++) {
		live_on();
		ctx_t c;
		ctx_init(&c, NULL);
		ref_t ref = load_ref(FIX "vorbis_44k.ogg");
		const char *paths[] = {LIVE_4S};
		engine_event_t ev;
		output_capture_set_gate(c.out, 44100);
		CHECK(play(&c, paths, 1, 0));
		CHECK(output_capture_wait_blocked(c.out, 5000));
		if (gone) {
			atomic_store(&src_lost_read, true);
		} else {
			CHECK(cmd(&c, CMD_RELEASE, 0, 0));
		}
		output_capture_release(c.out);
		CHECK(wait_for_state(&c, EV_STATE, ENGINE_PAUSED, 5000, &ev));
		if (gone) {
			CHECK(wait_for(&c, EV_ERROR, 2000, &ev));
			CHECK(strcmp(ev.message, "source gone") == 0);
			atomic_store(&src_lost_read, false);
		}
		size_t heard = captured(&c);
		CHECK(heard >= 44100);
		CHECK(cmd(&c, CMD_RESUME, 0, 0));
		CHECK(wait_for(&c, EV_TRACK, 2000, &ev));
		CHECK(ev.ms == 0 && ev.duration_ms == 0 && ev.state == ENGINE_PLAYING);
		CHECK(wait_for(&c, EV_QUEUE_END, 10000, NULL));
		CHECK(captured(&c) == heard + (size_t)ref.frames);
		CHECK(range_equals(&c, heard, &ref, 0, ref.frames));
		free(ref.pcm);
		ctx_free(&c);
		decoder_add_source(NULL);
	}
}

/* A jump's start means nothing to it either. */
static void test_engine_live_jump_opens_at_0(void) {
	live_on();
	ctx_t c;
	ctx_init(&c, NULL);
	const char *paths[] = {SRC_4S, LIVE_4S};
	engine_event_t ev;
	output_capture_set_gate(c.out, 8192);
	CHECK(play(&c, paths, 2, 0));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	CHECK(jump(&c, 1, 2000, false));
	output_capture_release(c.out);
	CHECK(wait_track(&c, 1, 2000, &ev));
	CHECK(ev.ms == 0 && ev.duration_ms == 0);
	CHECK(wait_for(&c, EV_QUEUE_END, 10000, NULL));
	CHECK(c.nerrors == 0);
	ctx_free(&c);
	decoder_add_source(NULL);
}

/* CMD_SEEK changes nothing: nothing dropped, playing or released, and no
 * place moved. */
static void test_engine_live_seek_ignored(void) {
	live_on();
	ctx_t c;
	ctx_init(&c, NULL);
	ref_t ref = load_ref(FIX "vorbis_44k.ogg");
	const char *paths[] = {LIVE_4S};
	engine_event_t ev;
	output_capture_set_gate(c.out, 44100);
	CHECK(play(&c, paths, 1, 0));
	CHECK(output_capture_wait_blocked(c.out, 5000));
	CHECK(cmd(&c, CMD_SEEK, 3000, 0));
	CHECK(cmd(&c, CMD_SEEK, 0, 0));
	output_capture_release(c.out);
	CHECK(wait_for(&c, EV_QUEUE_END, 10000, &ev));
	CHECK(captured(&c) == (size_t)ref.frames);
	CHECK(range_equals(&c, 0, &ref, 0, ref.frames));
	CHECK(c.nerrors == 0);
	ctx_free(&c);

	ctx_init(&c, NULL);
	output_capture_set_gate(c.out, 8192);
	CHECK(play(&c, paths, 1, 0));
	CHECK(output_capture_wait_blocked(c.out, 5000));
	CHECK(cmd(&c, CMD_RELEASE, 0, 0));
	output_capture_release(c.out);
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_PAUSED, 5000, &ev));
	uint64_t place = ev.ms;
	CHECK(cmd(&c, CMD_SEEK, 3000, 0));
	CHECK(cmd(&c, CMD_RELEASE, 0, 0));
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_PAUSED, 5000, &ev));
	CHECK(ev.ms == place);
	free(ref.pcm);
	ctx_free(&c);
	decoder_add_source(NULL);
}

/* A pause keeps the decoder, and a drop loses what the output held: with no
 * going back, the track plays on from where its decoder is, without an error. */
static void test_engine_live_pause_plays_on(void) {
	live_on();
	ctx_t c;
	ctx_init(&c, NULL);
	ref_t ref = load_ref(FIX "vorbis_44k.ogg");
	const char *paths[] = {LIVE_4S};
	engine_event_t ev;
	output_capture_set_delay(c.out, 4410);
	output_capture_set_gate(c.out, 44100);
	CHECK(play(&c, paths, 1, 0));
	CHECK(output_capture_wait_blocked(c.out, 5000));
	CHECK(cmd(&c, CMD_PAUSE, 0, 0));
	output_capture_release(c.out);
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_PAUSED, 5000, &ev));
	CHECK(cmd(&c, CMD_RESUME, 0, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 10000, &ev));
	CHECK(ev.played_out);
	CHECK(c.nerrors == 0);
	CHECK(captured(&c) > 44100 && captured(&c) <= (size_t)ref.frames);
	free(ref.pcm);
	ctx_free(&c);
	decoder_add_source(NULL);
}

/* The same at a rate the output refuses: with no lead-in to go back for, the
 * resampler starts from silence, and the track is heard again. */
static void test_engine_live_pause_plays_on_upsampled(void) {
	live_on();
	ctx_t c;
	ctx_init(&c, NULL);
	ref_t ref = load_ref(FIX "vorbis_44k.ogg");
	const char *paths[] = {LIVE_4S};
	engine_event_t ev;
	output_capture_reject_rate(c.out, 44100);
	output_capture_set_gate(c.out, 44100);
	CHECK(play(&c, paths, 1, 0));
	CHECK(output_capture_wait_blocked(c.out, 5000));
	CHECK(cmd(&c, CMD_PAUSE, 0, 0));
	output_capture_release(c.out);
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_PAUSED, 5000, &ev));
	size_t before = captured(&c);
	CHECK(cmd(&c, CMD_RESUME, 0, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 10000, &ev));
	CHECK(ev.played_out);
	CHECK(c.nerrors == 0);
	CHECK(captured(&c) > before + 44100 && captured(&c) <= 2 * (size_t)ref.frames);
	free(ref.pcm);
	ctx_free(&c);
	decoder_add_source(NULL);
}

/* --- ambient -------------------------------------------------------------- */

/* Engine-side ambient (engine_set_ambient). The output is paced
 * (output_capture_set_pace) where time matters, and gated where frames do:
 * ambient alone on an unpaced, ungated sink would write without end. The
 * captured frames are read only while no write is under way: the writer
 * parked on the gate, or ambient off and the music not playing. */

static bool ambient(ctx_t *c, amb_kind_t kind, const char *path, int level_db, bool at_once) {
	engine_ambient_t a = {.kind = kind, .gain_db10 = level_db * 10, .at_once = at_once};
	if (path) snprintf(a.path, sizeof a.path, "%s", path);
	return engine_set_ambient(c->e, &a);
}

/* Waits for an EV_AMBIENT saying on (or off, with why). */
static bool wait_ambient(ctx_t *c, bool on, const char *why, int timeout_ms) {
	engine_event_t ev;
	return wait_for(c, EV_AMBIENT, timeout_ms, &ev) && ev.ambient == on && strcmp(ev.message, why) == 0;
}

/* Lets the output take frames up to `to` in all, then waits for the writer to
 * be parked there. */
static bool gate_at(ctx_t *c, size_t to, int timeout_ms) {
	output_capture_set_gate(c->out, to);
	int64_t deadline = test_now_ms() + timeout_ms;
	while (test_now_ms() < deadline) {
		if (captured(c) >= to && output_capture_wait_blocked(c->out, 10)) return true;
		test_sleep_ms(1);
	}
	return false;
}

static double to_db(double power) {
	return 10 * log10(power + 1e-30);
}

/* The RMS, in dBFS, of both channels of the captured frames [at, at + n). */
static double rms_db(ctx_t *c, size_t at, size_t n) {
	size_t got;
	int ch;
	const int32_t *p = output_capture_frames(c->out, &got, &ch);
	if (!p || ch != 2 || at + n > got) return -999;
	double s = 0;
	for (size_t i = 2 * at; i < 2 * (at + n); i++) s += (p[i] / 2147483648.0) * (p[i] / 2147483648.0);
	return to_db(s / (2.0 * n));
}

/* The same for the captured frames less r's, frame for frame from r's from:
 * what was mixed into the music. */
static double residual_db(ctx_t *c, size_t at, const ref_t *r, long from, size_t n) {
	size_t got;
	int ch;
	const int32_t *p = output_capture_frames(c->out, &got, &ch);
	if (!p || ch != 2 || r->channels != 2 || at + n > got || from + (long)n > r->frames) return -999;
	double s = 0;
	for (size_t i = 0; i < 2 * n; i++) {
		double d = ((double)p[2 * at + i] - r->pcm[2 * (size_t)from + i]) / 2147483648.0;
		s += d * d;
	}
	return to_db(s / (2.0 * n));
}

/* White noise's RMS in dBFS from the second difference of the left channel
 * over [at, at + n) (its power is 6 times the noise's): the xf tones hardly
 * count (2000 Hz at 0.5 reads -38.6 dB). */
static double hf_db(ctx_t *c, size_t at, size_t n) {
	size_t got;
	int ch;
	const int32_t *p = output_capture_frames(c->out, &got, &ch);
	if (!p || ch != 2 || at < 2 || at + n > got) return -999;
	double s = 0;
	for (size_t i = at; i < at + n; i++) {
		double d = ((double)p[2 * i] - 2.0 * p[2 * (i - 1)] + p[2 * (i - 2)]) / 2147483648.0;
		s += d * d;
	}
	return to_db(s / (6.0 * n));
}

#define NOISY(db) ((db) > -34) /* white at 0 dB reads -29 */

static double tone300(long i, int ch) {
	(void)ch;
	return 0.5 * sin(2 * M_PI * 300 * (double)i / 44100);
}

/* An 8 s 300 Hz tone at 44.1 kHz in a temporary file (at least 32 bytes). */
static bool long_tone(char *path) {
	return write_wav(path, 44100, 2, 8 * 44100, tone300);
}

/* A STOPPED engine, ambient pink: the output opens at 48 kHz, 24-bit, frames
 * keep coming at the card's pace, and after the 2 s fade in the level is
 * pink's RMS (-25.6 dBFS) at the default -18 dB; one EV_AMBIENT on. */
static void test_ambient_alone_plays(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	output_capture_set_gate(c.out, 3 * 48000);
	CHECK(ambient(&c, AMB_PINK, NULL, AMB_LEVEL_DEFAULT_DB, false));
	CHECK(wait_ambient(&c, true, "", 1000));
	CHECK(output_capture_opens(c.out) == 1 && opened(&c, 0, 48000, 24, false));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	CHECK(ambient(&c, AMB_OFF, NULL, 0, true));
	output_capture_release(c.out);
	CHECK(wait_ambient(&c, false, "", 1000));
	CHECK(captured(&c) >= 3 * 48000);
	double db = rms_db(&c, captured(&c) - 48000, 48000); /* the last second */
	CHECK(fabs(db - (AMB_NOISE_LUFS - AMB_PINK_LU0 + AMB_LEVEL_DEFAULT_DB)) < 1.5);
	CHECK(c.count[EV_AMBIENT] == 2 && c.count[EV_STATE] == 0);
	ctx_free(&c);
}

/* The live blocks of one size, counted by ASan's malloc hooks (any thread). Each free is looked up in
 * a small table of the blocks seen; the hooks are installed once and counting is off between tests. */
#define HOOK_SLOTS 16
static atomic_size_t hook_size;
static _Atomic(const void *) hook_live[HOOK_SLOTS];

static void hook_malloc(const volatile void *p, size_t size) {
	if (!size || size != atomic_load(&hook_size)) return;
	for (int i = 0; i < HOOK_SLOTS; i++) {
		const void *none = NULL;
		if (atomic_compare_exchange_strong(&hook_live[i], &none, (const void *)p)) return;
	}
}

static void hook_free(const volatile void *p) {
	for (int i = 0; p && i < HOOK_SLOTS; i++) {
		const void *was = (const void *)p;
		if (atomic_compare_exchange_strong(&hook_live[i], &was, NULL)) return;
	}
}

static int hook_count(void) {
	int n = 0;
	for (int i = 0; i < HOOK_SLOTS; i++) n += atomic_load(&hook_live[i]) != NULL;
	return n;
}

int __sanitizer_install_malloc_and_free_hooks(void (*m)(const volatile void *, size_t), void (*f)(const volatile void *));

/* Ambient's record (two rings of 600 ms at the output's rate: 230400 bytes each at 48 kHz) is given
 * back when ambient goes off, and made again when it comes back. */
static void test_ambient_record_freed(void) {
	static bool installed;
	if (!installed) installed = __sanitizer_install_malloc_and_free_hooks(hook_malloc, hook_free) != 0;
	CHECK(installed);
	for (int i = 0; i < HOOK_SLOTS; i++) atomic_store(&hook_live[i], NULL);
	atomic_store(&hook_size, (size_t)48000 * 600 / 1000 * 2 * sizeof(int32_t));
	ctx_t c;
	ctx_init(&c, NULL);
	output_capture_set_pace(c.out, true);
	for (int pass = 0; pass < 2; pass++) {
		CHECK(ambient(&c, AMB_PINK, NULL, AMB_LEVEL_DEFAULT_DB, false));
		CHECK(wait_ambient(&c, true, "", 1000));
		CHECK(opened(&c, output_capture_opens(c.out) - 1, 48000, 24, false));
		CHECK(hook_count() == 2);
		CHECK(ambient(&c, AMB_OFF, NULL, 0, true));
		CHECK(wait_ambient(&c, false, "", 1000));
		CHECK(hook_count() == 0);
	}
	atomic_store(&hook_size, 0);
	ctx_free(&c);
}

/* Under music (an 8 s 300 Hz tone), ambient white at 0 dB: the tone is still
 * there, the noise under it at white's RMS (-29.1 dBFS); EV_TRACK is sent again with
 * bit_perfect false. Off: after the 2 s fade, EV_TRACK with bit_perfect true
 * and the music exact again. */
static void test_ambient_under_music(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	char path[64];
	CHECK(long_tone(path));
	ref_t ref = load_ref(path);
	const char *paths[] = {path};
	output_capture_set_gate(c.out, 8192);
	CHECK(play(&c, paths, 1, 0));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	CHECK(ambient(&c, AMB_WHITE, NULL, 0, false));
	/* Mixed from 12288 (the chunk parked goes out first), full 2 s later. */
	CHECK(gate_at(&c, 140000, 5000));
	CHECK(present(band(&c, 140000 - BAND_W, 300)));
	CHECK(fabs(residual_db(&c, 140000 - 22050, &ref, 140000 - 22050, 22050) - (AMB_NOISE_LUFS - AMB_WHITE_LU0)) < 1.5);
	drain(&c);
	CHECK(c.amb_on && c.ntracks == 2 && c.track_bp[0] && !c.track_bp[1]);
	CHECK(ambient(&c, AMB_OFF, NULL, 0, false));
	CHECK(gate_at(&c, 240000, 5000));
	output_capture_release(c.out);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	drain(&c);
	CHECK(!c.amb_on && strcmp(c.amb_msg, "") == 0 && c.count[EV_AMBIENT] == 2);
	CHECK(c.ntracks == 3 && c.track_bp[2] && c.count[EV_ERROR] == 0);
	CHECK(captured(&c) == (size_t)ref.frames && output_capture_opens(c.out) == 1);
	CHECK(range_equals(&c, 245760, &ref, 245760, ref.frames - 245760));
	unlink(path);
	free(ref.pcm);
	ctx_free(&c);
}

/* Paused with ambient on, the output stays open past the pause's close timer
 * and frames go on; ambient off: the 2 s fade, then the timer. (The timer is
 * 600 ms here, rather than the 5 s default, to keep the test short.) */
static void test_ambient_pause_keeps_output_open(void) {
	ctx_t c;
	const engine_config_t cfg = {.pause_close_ms = 600, .position_event_ms = 1000};
	ctx_init(&c, &cfg);
	output_capture_set_gate(c.out, 8192);
	const char *paths[] = {XF "a/a.wav"};
	CHECK(play(&c, paths, 1, 0));
	CHECK(wait_for(&c, EV_TRACK, 2000, NULL));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	CHECK(ambient(&c, AMB_WHITE, NULL, AMB_LEVEL_DEFAULT_DB, false));
	CHECK(gate_at(&c, 16384, 2000));
	CHECK(wait_ambient(&c, true, "", 1000));
	CHECK(cmd(&c, CMD_PAUSE, 0, 0));
	output_capture_set_gate(c.out, 24576);
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_PAUSED, 1000, NULL));
	size_t n0 = captured(&c);
	test_sleep_ms(700); /* past pause_close_ms while ambient plays */
	CHECK(output_capture_closes(c.out) == 0);
	CHECK(gate_at(&c, n0 + 16384, 2000));
	CHECK(output_capture_closes(c.out) == 0);
	CHECK(ambient(&c, AMB_OFF, NULL, 0, false));
	output_capture_release(c.out);
	CHECK(wait_ambient(&c, false, "", 2500));
	int64_t off = wall_ms();
	CHECK(output_capture_closes(c.out) == 0);
	CHECK(wait_closes(c.out, 1, 5000));
	CHECK(wall_ms() - off >= 150);
	CHECK(output_capture_opens(c.out) == 1);
	CHECK(output_capture_drains(c.out) == 1 && output_capture_drained_closes(c.out) == 1);
	ctx_free(&c);
}

/* Ambient alone, with no track: an off fades out, then the output is drained
 * before its close timer (left to run dry, the stream would stop its clocks
 * under a live amp). Ambient under music that plays on has nothing to drain. */
static void test_ambient_fade_alone_drains(void) {
	ctx_t c;
	const engine_config_t cfg = {.pause_close_ms = 200, .position_event_ms = 1000};
	ctx_init(&c, &cfg);
	CHECK(ambient(&c, AMB_WHITE, NULL, AMB_LEVEL_DEFAULT_DB, false));
	CHECK(wait_ambient(&c, true, "", 1000));
	CHECK(ambient(&c, AMB_OFF, NULL, 0, false));
	CHECK(wait_ambient(&c, false, "", 3000));
	CHECK(wait_closes(c.out, 1, 2000));
	CHECK(output_capture_drains(c.out) == 1 && output_capture_drained_closes(c.out) == 1);
	ctx_free(&c);

	ctx_init(&c, NULL);
	output_capture_set_gate(c.out, 8192);
	const char *paths[] = {XF "a/a.wav"};
	CHECK(play(&c, paths, 1, 0));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	CHECK(ambient(&c, AMB_WHITE, NULL, AMB_LEVEL_DEFAULT_DB, false));
	CHECK(gate_at(&c, 16384, 2000));
	CHECK(ambient(&c, AMB_OFF, NULL, 0, false));
	CHECK(gate_at(&c, 3 * 44100, 5000)); /* through the fade */
	drain(&c);
	CHECK(!c.amb_on && output_capture_drains(c.out) == 0);
	output_capture_release(c.out);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	ctx_free(&c);
}

/* What a cut leaves queued (engine_ambient.c's REWIND_KEEP_MS). */
#define CUT_KEEP_MS 50

/* With a 0.5 s queue in the output: paused at about 1 s with ambient on, then
 * resumed 1 s later. The pause and the resume cut rather than drop (no drop).
 * The ambient written while paused is pulled back but for the cut's keep, so
 * the first EV_POSITION after the resume is the pause's place (within 50 ms),
 * less the keep that is still to be heard ahead of the music (CUT_KEEP_MS:
 * the music is heard at its place only once that has played), and the music
 * is heard again within a chunk of where the cut left the output. */
static void test_ambient_resume_position_exact(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	output_capture_set_gate(c.out, 8192);
	output_capture_set_delay(c.out, 22050);
	CHECK(cmd(&c, CMD_POSITION_EVENTS, 1, 1));
	const char *paths[] = {XF "a/a.wav"};
	CHECK(play(&c, paths, 1, 0));
	CHECK(wait_for(&c, EV_TRACK, 2000, NULL));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	CHECK(ambient(&c, AMB_WHITE, NULL, AMB_LEVEL_DEFAULT_DB, false));
	CHECK(gate_at(&c, 44100, 2000));
	CHECK(cmd(&c, CMD_PAUSE, 0, 0));
	output_capture_set_gate(c.out, 44100 + 36864);
	engine_event_t st;
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_PAUSED, 1000, &st));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	CHECK(cmd(&c, CMD_POSITION_EVENTS, 1, 1));
	drain(&c);
	size_t c0 = captured(&c);
	CHECK(cmd(&c, CMD_RESUME, 0, 0));
	output_capture_release(c.out);
	engine_event_t pos;
	CHECK(wait_for(&c, EV_POSITION, 1000, &pos));
	CHECK(pos.ms <= st.ms + 50 && pos.ms + CUT_KEEP_MS + 50 >= st.ms);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(output_capture_drops(c.out) == 0 && output_capture_rewinds(c.out) == 2);
	CHECK(ambient(&c, AMB_OFF, NULL, 0, true));
	CHECK(wait_ambient(&c, false, "", 1000));
	size_t from = c0 - (22050 - 44100 * CUT_KEEP_MS / 1000); /* where the resume's cut left the output */
	CHECK(absent(band(&c, from - BAND_W, 300)));
	CHECK(present(band(&c, from + 4096, 300)));
	ctx_free(&c);
}

static double sine1k_48(long i, int ch) {
	(void)ch;
	return 0.5 * sin(2 * M_PI * 1000 * (double)i / 48000);
}

/* A 1 kHz WAV at 48 kHz, 5 s and a quarter cycle: its blend (a quarter of it,
 * 1.25 s) crosses its last frames into its first a quarter cycle apart, which
 * equal power keeps at one level (in phase, the middle would be 3 dB up). 12 s
 * of it alone at 0 dB: no sample step above twice the sine's own anywhere,
 * and after the fade in the level within 0.5 dB of the sine's through every
 * join (3.75 s, 7.50 s and 11.25 s in). */
static void test_ambient_file_loops_and_blends(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	char path[64];
	CHECK(write_wav(path, 48000, 2, 240016, sine1k_48));
	const size_t total = 12 * 48000;
	output_capture_set_gate(c.out, total);
	CHECK(ambient(&c, AMB_FILE, path, 0, false));
	CHECK(gate_at(&c, total, 5000));
	drain(&c);
	CHECK(c.amb_on && c.count[EV_AMBIENT] == 1 && opened(&c, 0, 48000, 24, false));
	size_t got;
	int ch;
	const int32_t *p = output_capture_frames(c.out, &got, &ch);
	CHECK(got == total && ch == 2);
	double step = 0, own = 0.5 * 2 * M_PI * 1000 / 48000;
	for (size_t i = 2; p && i < 2 * got; i++) {
		double d = fabs((double)p[i] - p[i - 2]) / 2147483648.0;
		if (d > step) step = d;
	}
	CHECK(step < 2 * own);
	double lo = 99, hi = -99, want = to_db(0.125); /* a 0.5 sine */
	for (size_t at = 2 * 48000 + 4800; at + 480 <= total; at += 480) {
		double db = rms_db(&c, at, 480) - want;
		if (db < lo) lo = db;
		if (db > hi) hi = db;
	}
	CHECK(lo > -0.5 && hi < 0.5);
	CHECK(ambient(&c, AMB_OFF, NULL, 0, true));
	output_capture_release(c.out);
	CHECK(wait_ambient(&c, false, "", 1000));
	unlink(path);
	ctx_free(&c);
}

/* An MP3 with no Xing header (its length unknown: total_frames 0), 1 s: it
 * starts over at its end, with no blend, and plays on (4 s of it, every
 * tenth of a second sounding, the first 2 s fading in aside), with no
 * EV_AMBIENT off. */
static void test_ambient_file_unknown_length_joins(void) {
	audio_format_t f;
	char err[96];
	make_unknown_mp3();
	decoder_t *d = decoder_open(UNKNOWN_MP3, &f, err, sizeof err);
	CHECK(d && f.total_frames == 0 && f.rate == 44100);
	if (d) decoder_close(d);
	ctx_t c;
	ctx_init(&c, NULL);
	const size_t total = 4 * 44100;
	output_capture_set_gate(c.out, total);
	CHECK(ambient(&c, AMB_FILE, UNKNOWN_MP3, 0, false));
	CHECK(gate_at(&c, total, 5000));
	drain(&c);
	CHECK(c.amb_on && c.count[EV_AMBIENT] == 1 && opened(&c, 0, 44100, 24, false));
	for (size_t at = 2 * 44100; at + 4410 <= total; at += 4410) CHECK(rms_db(&c, at, 4410) > -20);
	CHECK(ambient(&c, AMB_OFF, NULL, 0, true));
	output_capture_release(c.out);
	CHECK(wait_ambient(&c, false, "", 1000));
	ctx_free(&c);
	unlink(UNKNOWN_MP3);
}

/* A card file's region and fades (engine_ambient_t's start_ms, length_ms and
 * fade_ms), at 0 dB. */
static bool ambient_region(ctx_t *c, const char *path, uint32_t start_ms, uint32_t length_ms, uint32_t fade_ms) {
	engine_ambient_t a = {.kind = AMB_FILE, .start_ms = start_ms, .length_ms = length_ms, .fade_ms = fade_ms};
	snprintf(a.path, sizeof a.path, "%s", path);
	return engine_set_ambient(c->e, &a);
}

/* An off that fades over fade_ms. */
static bool ambient_off_fade(ctx_t *c, uint32_t fade_ms) {
	engine_ambient_t a = {.kind = AMB_OFF, .fade_ms = fade_ms};
	return engine_set_ambient(c->e, &a);
}

static double tone300_48(long i, int ch) {
	(void)ch;
	return 0.5 * sin(2 * M_PI * 300 * (double)i / 48000);
}

static double tone2k_48(long i, int ch) {
	(void)ch;
	return 0.5 * sin(2 * M_PI * 2000 * (double)i / 48000);
}

/* 300 Hz for its first 4 s, 1 kHz after. */
static double two_tone_48(long i, int ch) {
	return i < 4 * 48000 ? tone300_48(i, ch) : sine1k_48(i, ch);
}

/* 100 ms at 48 kHz. */
#define WIN 4800

/* The tone of the captured frames [at, at + WIN), in Hz, from the left
 * channel's zero crossings, each counted once the signal is past a tenth of
 * the window's peak on the other side (so that the dither in near silence
 * does not count); 0 when the window is under -30 dB. */
static int tone_at(ctx_t *c, size_t at) {
	size_t got;
	int ch;
	const int32_t *p = output_capture_frames(c->out, &got, &ch);
	if (!p || ch != 2 || at + WIN > got || rms_db(c, at, WIN) < -30) return 0;
	double peak = 0;
	for (size_t i = at; i < at + WIN; i++)
		if (fabs((double)p[2 * i]) > peak) peak = fabs((double)p[2 * i]);
	int side = 0, crossings = 0;
	for (size_t i = at; i < at + WIN; i++) {
		double x = p[2 * i];
		if (x > peak / 10 && side <= 0) {
			crossings += side != 0;
			side = 1;
		} else if (x < -peak / 10 && side >= 0) {
			crossings += side != 0;
			side = -1;
		}
	}
	return crossings * 5; /* crossings / 2 cycles in 0.1 s */
}

/* tone_at is hz, within a fifth. */
static bool tone_is(ctx_t *c, size_t at, int hz) {
	int t = tone_at(c, at);
	return t > hz - hz / 5 && t < hz + hz / 5;
}

/* Every WIN window of the captured frames from `from` to `to` is hz. */
static bool tone_throughout(ctx_t *c, size_t from, size_t to, int hz) {
	for (size_t at = from; at + WIN <= to; at += WIN)
		if (!tone_is(c, at, hz)) return false;
	return true;
}

/* No window of the captured frames from `from` on (stepping by a tenth of
 * one) sounds hz. */
static bool tone_never(ctx_t *c, size_t from, int hz) {
	for (size_t at = from; at + WIN <= captured(c); at += WIN / 10)
		if (tone_is(c, at, hz)) return false;
	return true;
}

/* The 8 s two-tone file looped from 5 s for 2.5 s: after the 200 ms fade in,
 * all of it is the 1 kHz half. */
static void test_ambient_region_starts_there(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	char path[64];
	CHECK(write_wav(path, 48000, 2, 8 * 48000, two_tone_48));
	const size_t total = 2 * 48000;
	output_capture_set_gate(c.out, total);
	CHECK(ambient_region(&c, path, 5000, 2500, 200));
	CHECK(gate_at(&c, total, 5000));
	drain(&c);
	CHECK(c.amb_on && c.count[EV_AMBIENT] == 1 && opened(&c, 0, 48000, 24, false));
	CHECK(tone_throughout(&c, 3 * WIN, total, 1000));
	CHECK(ambient(&c, AMB_OFF, NULL, 0, true));
	output_capture_release(c.out);
	CHECK(wait_ambient(&c, false, "", 1000));
	unlink(path);
	ctx_free(&c);
}

/* Looped from 4.5 s for 2.5 s, 12 s of it: every pass starts over at 4.5 s
 * (at 0 s it would be the 300 Hz half), its end blending into it with no
 * sample step above twice the sine's own; on once, never off. */
static void test_ambient_region_loops_to_start(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	char path[64];
	CHECK(write_wav(path, 48000, 2, 8 * 48000, two_tone_48));
	const size_t total = 12 * 48000;
	output_capture_set_gate(c.out, total);
	CHECK(ambient_region(&c, path, 4500, 2500, 200));
	CHECK(gate_at(&c, total, 5000));
	drain(&c);
	CHECK(c.amb_on && c.count[EV_AMBIENT] == 1);
	CHECK(tone_throughout(&c, 3 * WIN, total, 1000));
	size_t got;
	int ch;
	const int32_t *p = output_capture_frames(c.out, &got, &ch);
	CHECK(got == total && ch == 2);
	double step = 0, own = 0.5 * 2 * M_PI * 1000 / 48000;
	for (size_t i = 2; p && i < 2 * got; i++) {
		double d = fabs((double)p[i] - p[i - 2]) / 2147483648.0;
		if (d > step) step = d;
	}
	CHECK(step < 2 * own);
	CHECK(ambient(&c, AMB_OFF, NULL, 0, true));
	output_capture_release(c.out);
	CHECK(wait_ambient(&c, false, "", 1000));
	unlink(path);
	ctx_free(&c);
}

/* A region past the file's end (7 s for 3 s of 8) is moved back into it
 * (5 s to 8 s): it plays, all 1 kHz, 8 s of it with no off. */
static void test_ambient_region_clamped(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	char path[64];
	CHECK(write_wav(path, 48000, 2, 8 * 48000, two_tone_48));
	const size_t total = 8 * 48000;
	output_capture_set_gate(c.out, total);
	CHECK(ambient_region(&c, path, 7000, 3000, 200));
	CHECK(gate_at(&c, total, 5000));
	drain(&c);
	CHECK(c.amb_on && c.count[EV_AMBIENT] == 1);
	CHECK(tone_throughout(&c, 3 * WIN, total, 1000));
	CHECK(ambient(&c, AMB_OFF, NULL, 0, true));
	output_capture_release(c.out);
	CHECK(wait_ambient(&c, false, "", 1000));
	unlink(path);
	ctx_free(&c);
}

/* A 1.5 s region is refused as a 1.5 s file is. */
static void test_ambient_region_too_short(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	char path[64];
	CHECK(write_wav(path, 48000, 2, 8 * 48000, two_tone_48));
	CHECK(ambient_region(&c, path, 1000, 1500, 200));
	CHECK(wait_ambient(&c, false, "too short to loop", 2000));
	drain(&c);
	CHECK(c.count[EV_AMBIENT] == 1);
	unlink(path);
	ctx_free(&c);
}

/* The 1 s MP3 of unknown length from 200 ms to its end: each start over is a
 * seek back to 200 ms, and it plays on (4 s, every tenth of a second after the
 * fade in sounding) with no off. */
static void test_ambient_region_unknown_length(void) {
	make_unknown_mp3();
	ctx_t c;
	ctx_init(&c, NULL);
	const size_t total = 4 * 44100;
	output_capture_set_gate(c.out, total);
	CHECK(ambient_region(&c, UNKNOWN_MP3, 200, 0, 200));
	CHECK(gate_at(&c, total, 5000));
	drain(&c);
	CHECK(c.amb_on && c.count[EV_AMBIENT] == 1 && opened(&c, 0, 44100, 24, false));
	bool sounding = true;
	for (size_t at = 3 * 4410; at + 4410 <= total; at += 4410) sounding = sounding && rms_db(&c, at, 4410) > -20;
	CHECK(sounding);
	CHECK(ambient(&c, AMB_OFF, NULL, 0, true));
	output_capture_release(c.out);
	CHECK(wait_ambient(&c, false, "", 1000));
	ctx_free(&c);
	unlink(UNKNOWN_MP3);
}

/* fade_ms 400: the fade in is done by 500 ms (the window ending there at the
 * level of 1 s to 2 s). An off with fade_ms 300: silent 300 ms after its first
 * faded frame (the chunk after the one parked when it was sent), and EV_AMBIENT
 * off. */
static void test_ambient_fade_ms(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	char path[64];
	CHECK(write_wav(path, 48000, 2, 8 * 48000, two_tone_48));
	const size_t x = 24 * 4096;
	output_capture_set_gate(c.out, x);
	CHECK(ambient_region(&c, path, 0, 0, 400));
	CHECK(gate_at(&c, x, 5000));
	double steady = rms_db(&c, 48000, 48000);
	CHECK(fabs(steady - to_db(0.125)) < 0.5);
	CHECK(fabs(rms_db(&c, 24000 - WIN, WIN) - steady) < 0.5);
	drain(&c);
	CHECK(ambient_off_fade(&c, 300));
	output_capture_release(c.out);
	CHECK(wait_ambient(&c, false, "", 2000));
	const size_t faded = x + 4096, quiet = faded + 300 * 48;
	CHECK(fabs(rms_db(&c, faded - WIN, WIN) - steady) < 0.5); /* not cut early */
	CHECK(captured(&c) > quiet && rms_db(&c, quiet, captured(&c) - quiet) < -80);
	unlink(path);
	ctx_free(&c);
}

/* A 300 Hz file at fade_ms 1000, then a 1 kHz one at fade_ms 1000: the first
 * is heard alone until it is silent, within 600 ms (a 500 ms fade out), then
 * the second fades in over 1 s to its steady level; one more EV_AMBIENT on.
 * (The 1 kHz file is 4 s and a third of a millisecond, so that its blend
 * joins a quarter cycle apart and keeps its level, as in
 * test_ambient_file_loops_and_blends.) */
static void test_ambient_switch_fades(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	char a[64], b[64];
	CHECK(write_wav(a, 48000, 2, 4 * 48000, tone300_48));
	CHECK(write_wav(b, 48000, 2, 4 * 48000 + 16, sine1k_48));
	const size_t x = 36 * 4096, total = x + 4 * 48000;
	output_capture_set_gate(c.out, x);
	CHECK(ambient_region(&c, a, 0, 0, 1000));
	CHECK(gate_at(&c, x, 5000));
	CHECK(ambient_region(&c, b, 0, 0, 1000));
	CHECK(gate_at(&c, total, 5000));
	drain(&c);
	CHECK(c.amb_on && c.count[EV_AMBIENT] == 2);
	/* Silent: the first 5 ms under -60 dB. */
	size_t q = x;
	while (q + 240 <= total && rms_db(&c, q, 240) >= -60) q += 240;
	CHECK(q < x + 600 * 48);
	bool first = true, second = true, steady = true;
	for (size_t at = x; at + WIN <= q; at += WIN / 10) first = first && (tone_at(&c, at) == 0 || tone_is(&c, at, 300));
	for (size_t at = q; at + WIN <= total; at += WIN / 10)
		second = second && (tone_at(&c, at) == 0 || tone_is(&c, at, 1000));
	CHECK(first && second);
	double want = to_db(0.125);
	CHECK(rms_db(&c, q + 2 * WIN, WIN) < want - 6); /* rising over 1 s, not at once */
	for (size_t at = q + 1200 * 48; at + WIN <= total; at += WIN) steady = steady && fabs(rms_db(&c, at, WIN) - want) < 0.5;
	CHECK(steady);
	CHECK(tone_throughout(&c, q + 1200 * 48, total, 1000));
	CHECK(ambient(&c, AMB_OFF, NULL, 0, true));
	output_capture_release(c.out);
	CHECK(wait_ambient(&c, false, "", 1000));
	unlink(a);
	unlink(b);
	ctx_free(&c);
}

/* A 300 Hz file playing, then a 1 kHz one, then, 170 ms into the fade out, a
 * 2 kHz one: the latest wins, so the 1 kHz is never heard and the 2 kHz is;
 * two EV_AMBIENT on in all. */
static void test_ambient_switch_latest_wins(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	char a[64], b[64], d[64];
	CHECK(write_wav(a, 48000, 2, 4 * 48000, tone300_48));
	CHECK(write_wav(b, 48000, 2, 4 * 48000, sine1k_48));
	CHECK(write_wav(d, 48000, 2, 4 * 48000, tone2k_48));
	const size_t x = 36 * 4096, total = x + 3 * 48000;
	output_capture_set_gate(c.out, x);
	CHECK(ambient_region(&c, a, 0, 0, 1000));
	CHECK(gate_at(&c, x, 5000));
	CHECK(ambient_region(&c, b, 0, 0, 1000));
	CHECK(gate_at(&c, x + 2 * 4096, 5000));
	CHECK(ambient_region(&c, d, 0, 0, 1000));
	CHECK(gate_at(&c, total, 5000));
	drain(&c);
	CHECK(c.amb_on && c.count[EV_AMBIENT] == 2);
	CHECK(tone_never(&c, x, 1000));
	CHECK(tone_throughout(&c, total - 48000, total, 2000));
	CHECK(ambient(&c, AMB_OFF, NULL, 0, true));
	output_capture_release(c.out);
	CHECK(wait_ambient(&c, false, "", 1000));
	unlink(a);
	unlink(b);
	unlink(d);
	ctx_free(&c);
}

/* A 300 Hz file on but silent (AMB_GAIN_MIN_DB), then a 1 kHz one at
 * fade_ms 400: nothing heard, so no switch, but the new sound still fades in
 * over its 400 ms (its first 100 ms well under its steady level), not the
 * 20 ms ramp of a level change. */
static void test_ambient_silent_replaced_fades_in(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	char a[64], b[64];
	CHECK(write_wav(a, 48000, 2, 4 * 48000, tone300_48));
	CHECK(write_wav(b, 48000, 2, 4 * 48000 + 16, sine1k_48));
	const size_t x = 12 * 4096, from = x + 4096, total = from + 48000;
	output_capture_set_gate(c.out, x);
	CHECK(ambient(&c, AMB_FILE, a, AMB_GAIN_MIN_DB, false));
	CHECK(gate_at(&c, x, 5000));
	CHECK(ambient_region(&c, b, 0, 0, 400));
	CHECK(gate_at(&c, total, 5000));
	drain(&c);
	CHECK(c.amb_on && c.count[EV_AMBIENT] == 2);
	double want = to_db(0.125);
	CHECK(rms_db(&c, x, 4096) < -80); /* the silent one, the chunk mixed before B */
	CHECK(rms_db(&c, from, WIN) < want - 10); /* B's first 100 ms */
	CHECK(fabs(rms_db(&c, from + 500 * 48, WIN) - want) < 0.5);
	CHECK(ambient(&c, AMB_OFF, NULL, 0, true));
	output_capture_release(c.out);
	CHECK(wait_ambient(&c, false, "", 1000));
	unlink(a);
	unlink(b);
	ctx_free(&c);
}

/* A 300 Hz file playing, a 1 kHz one at fade_ms 1000, then during the fade
 * out an off at fade_ms 1000: the fade out goes on to silence (by 700 ms) and
 * ambient goes off; the 1 kHz is never heard. */
static void test_ambient_switch_then_off(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	char a[64], b[64];
	CHECK(write_wav(a, 48000, 2, 4 * 48000, tone300_48));
	CHECK(write_wav(b, 48000, 2, 4 * 48000, sine1k_48));
	const size_t x = 36 * 4096;
	output_capture_set_gate(c.out, x);
	CHECK(ambient_region(&c, a, 0, 0, 1000));
	CHECK(gate_at(&c, x, 5000));
	CHECK(ambient_region(&c, b, 0, 0, 1000));
	CHECK(gate_at(&c, x + 2 * 4096, 5000));
	drain(&c);
	CHECK(ambient_off_fade(&c, 1000));
	output_capture_release(c.out);
	CHECK(wait_ambient(&c, false, "", 3000));
	drain(&c);
	CHECK(c.count[EV_AMBIENT] == 2);
	CHECK(captured(&c) < x + 700 * 48);
	CHECK(tone_never(&c, x, 1000));
	unlink(a);
	unlink(b);
	ctx_free(&c);
}

/* A 1.5 s file is refused: EV_AMBIENT off "too short to loop", and the music
 * plays on untouched (exact, bit-perfect, one open). */
static void test_ambient_too_short(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	ref_t a = load_ref(XF "a/a.wav");
	const char *paths[] = {XF "a/a.wav"};
	output_capture_set_gate(c.out, 8192);
	CHECK(play(&c, paths, 1, 0));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	CHECK(ambient(&c, AMB_FILE, XF "d/d.wav", 0, false));
	output_capture_release(c.out);
	CHECK(wait_ambient(&c, false, "too short to loop", 2000));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	drain(&c);
	CHECK(captured(&c) == (size_t)a.frames && tail_equals(&c, &a, 0, a.frames));
	CHECK(output_capture_opens(c.out) == 1 && c.ntracks == 1 && c.track_bp[0]);
	CHECK(c.count[EV_AMBIENT] == 1 && c.count[EV_ERROR] == 0);
	free(a.pcm);
	ctx_free(&c);
}

static double sine1k_44(long i, int ch) {
	(void)ch;
	return 0.5 * sin(2 * M_PI * 1000 * (double)i / 44100);
}

/* A card file deleted while it plays under music: at its blend (3 s in) it
 * does not open again: EV_AMBIENT off "card file gone", and the music plays
 * on to its end, exact again after it, with no error. A file that does not
 * open at all is the same at once. */
static void test_ambient_file_gone(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	char music[64], loop[64];
	CHECK(long_tone(music));
	CHECK(write_wav(loop, 44100, 2, 4 * 44100, sine1k_44));
	ref_t ref = load_ref(music);
	const char *paths[] = {music};
	output_capture_set_gate(c.out, 8192);
	CHECK(play(&c, paths, 1, 0));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	CHECK(ambient(&c, AMB_FILE, loop, AMB_LEVEL_DEFAULT_DB, false));
	CHECK(gate_at(&c, 20480, 2000));
	drain(&c);
	CHECK(c.amb_on);
	unlink(loop);
	int q = stderr_off(); /* the open that fails is logged */
	bool gated = gate_at(&c, 12288 + 4 * 44100, 5000);
	stderr_on(q);
	CHECK(gated);
	drain(&c);
	CHECK(!c.amb_on && strcmp(c.amb_msg, "card file gone") == 0);
	output_capture_release(c.out);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	drain(&c);
	CHECK(c.count[EV_AMBIENT] == 2 && c.count[EV_ERROR] == 0);
	CHECK(captured(&c) == (size_t)ref.frames);
	CHECK(range_equals(&c, 200704, &ref, 200704, ref.frames - 200704));
	CHECK(c.ntracks == 3 && c.track_bp[2]);
	q = stderr_off();
	bool sent = ambient(&c, AMB_FILE, loop, 0, false);
	bool said = wait_ambient(&c, false, "card file gone", 1000);
	stderr_on(q);
	CHECK(sent && said);
	unlink(music);
	free(ref.pcm);
	ctx_free(&c);
}

/* A card file deleted while it plays alone: at its blend it does not open
 * again, EV_AMBIENT off "card file gone", and what the output holds is drained
 * before the close timer. */
static void test_ambient_file_gone_alone_drains(void) {
	ctx_t c;
	const engine_config_t cfg = {.pause_close_ms = 200, .position_event_ms = 1000};
	ctx_init(&c, &cfg);
	char loop[64];
	CHECK(write_wav(loop, 44100, 2, 4 * 44100, sine1k_44));
	output_capture_set_gate(c.out, 8192);
	CHECK(ambient(&c, AMB_FILE, loop, AMB_LEVEL_DEFAULT_DB, false));
	CHECK(wait_ambient(&c, true, "", 1000));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	unlink(loop);
	int q = stderr_off(); /* the open that fails is logged */
	output_capture_release(c.out);
	bool said = wait_ambient(&c, false, "card file gone", 5000);
	stderr_on(q);
	CHECK(said);
	CHECK(wait_closes(c.out, 1, 2000));
	CHECK(output_capture_drains(c.out) == 1 && output_capture_drained_closes(c.out) == 1);
	ctx_free(&c);
}

/* Another sound asked for while one plays alone, and it cannot play (a file
 * too short to loop): ambient goes off with what the output holds drained. */
static void test_ambient_refused_alone_drains(void) {
	ctx_t c;
	const engine_config_t cfg = {.pause_close_ms = 200, .position_event_ms = 1000};
	ctx_init(&c, &cfg);
	output_capture_set_gate(c.out, 8192);
	CHECK(ambient(&c, AMB_WHITE, NULL, AMB_LEVEL_DEFAULT_DB, false));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	CHECK(ambient(&c, AMB_FILE, XF "d/d.wav", 0, false));
	output_capture_release(c.out);
	CHECK(wait_for(&c, EV_AMBIENT, 2000, NULL) && c.amb_on); /* white's first chunk */
	CHECK(wait_ambient(&c, false, "too short to loop", 2000));
	CHECK(wait_closes(c.out, 1, 2000));
	CHECK(output_capture_drains(c.out) == 1 && output_capture_drained_closes(c.out) == 1);
	ctx_free(&c);
}

/* A card file that fails part way through a chunk of the plain path (its blend
 * falls in the chunk's second block, after a first was mixed): that chunk has
 * ambient in it, so it is dithered like the rest: on a 16-bit container no
 * sample has anything below its 16 bits, whatever the mix left there. */
static void test_ambient_failure_mid_chunk_dithered(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	output_capture_reject_bits(c.out, 24);
	char music[64], loop[64];
	CHECK(long_tone(music));
	CHECK(write_wav(loop, 44100, 2, 4 * 44100, sine1k_44));
	const char *paths[] = {music};
	output_capture_set_gate(c.out, 8192);
	CHECK(play(&c, paths, 1, 0));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	CHECK(ambient(&c, AMB_FILE, loop, 0, false));
	CHECK(gate_at(&c, 20480, 2000));
	unlink(loop);
	int q = stderr_off();
	bool gated = gate_at(&c, 20480 + 4 * 44100, 5000);
	stderr_on(q);
	CHECK(gated);
	drain(&c);
	CHECK(!c.amb_on && strcmp(c.amb_msg, "card file gone") == 0);
	CHECK(output_capture_format(c.out, 0).container_bits == 16);
	size_t got;
	int ch;
	const int32_t *p = output_capture_frames(c.out, &got, &ch);
	size_t stray = 0;
	for (size_t i = 0; p && i < got * 2; i++) stray += (p[i] & 0xffff) != 0;
	CHECK(p && stray == 0);
	output_capture_release(c.out);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	unlink(music);
	ctx_free(&c);
}

/* Review Focus 3: the output cannot open for ambient alone: EV_AMBIENT off
 * "device gone" at once, nothing opened, and no retry (none once the device
 * is back, either). */
static void test_ambient_open_fails(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	output_capture_fail_device(c.out, true);
	CHECK(ambient(&c, AMB_WHITE, NULL, AMB_LEVEL_DEFAULT_DB, false));
	CHECK(wait_ambient(&c, false, "device gone", 200));
	CHECK(output_capture_opens(c.out) == 0);
	test_sleep_ms(120);
	drain(&c);
	CHECK(c.count[EV_AMBIENT] == 1 && c.count[EV_STATE] == 0);
	output_capture_fail_device(c.out, false);
	test_sleep_ms(80);
	drain(&c);
	CHECK(output_capture_opens(c.out) == 0 && c.count[EV_AMBIENT] == 1);
	ctx_free(&c);
}

/* The device going away while music and ambient play: the music pauses as
 * ever (EV_STATE PAUSED, EV_ERROR "output device gone"), then EV_AMBIENT off
 * "device gone"; nothing opens again. */
static void test_ambient_gone_writes(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	const char *paths[] = {FIX "s16_44k_4s.wav"};
	output_capture_set_gate(c.out, 8192);
	CHECK(play(&c, paths, 1, 0));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	CHECK(ambient(&c, AMB_WHITE, NULL, AMB_LEVEL_DEFAULT_DB, false));
	CHECK(gate_at(&c, 20480, 2000));
	drain(&c);
	CHECK(c.amb_on);
	output_capture_gone_writes(c.out, true);
	output_capture_release(c.out);
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_PAUSED, 2000, NULL));
	CHECK(wait_for(&c, EV_ERROR, 2000, NULL) && strcmp(c.last_error, "output device gone") == 0);
	CHECK(wait_ambient(&c, false, "device gone", 2000));
	CHECK(c.last[0] == EV_ERROR && c.last[1] == EV_AMBIENT);
	test_sleep_ms(300);
	drain(&c);
	CHECK(output_capture_opens(c.out) == 1 && output_capture_closes(c.out) == 1);
	CHECK(c.count[EV_AMBIENT] == 2 && c.count[EV_ERROR] == 1);
	ctx_free(&c);
}

/* CMD_RELEASE with ambient alone: EV_AMBIENT off "released", then the
 * release's EV_STATE, the output closed. */
static void test_ambient_release(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	output_capture_set_gate(c.out, 8192);
	CHECK(ambient(&c, AMB_WHITE, NULL, AMB_LEVEL_DEFAULT_DB, false));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	CHECK(wait_ambient(&c, true, "", 1000));
	CHECK(cmd(&c, CMD_RELEASE, 0, 0));
	output_capture_release(c.out);
	CHECK(wait_ambient(&c, false, "released", 2000));
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_STOPPED, 2000, NULL));
	CHECK(c.last[0] == EV_AMBIENT && c.last[1] == EV_STATE);
	CHECK(output_capture_opens(c.out) == 1 && output_capture_closes(c.out) == 1);
	ctx_free(&c);
}

/* CMD_RELEASE value 1 (a source's: the radio's pause) with ambient on, from
 * PLAYING or from PAUSED: the release's EV_STATE, no EV_AMBIENT off, and frames
 * keep arriving with the decoder gone. A resume plays the track from its place
 * (the first EV_POSITION within 50 ms of the EV_STATE's) to the queue's end,
 * ambient on throughout. */
static void ambient_source_release(bool paused_first) {
	ctx_t c;
	ctx_init(&c, NULL);
	output_capture_set_gate(c.out, 8192);
	output_capture_set_delay(c.out, 22050);
	CHECK(cmd(&c, CMD_POSITION_EVENTS, 1, 1));
	const char *paths[] = {XF "a/a.wav"};
	CHECK(play(&c, paths, 1, 0));
	CHECK(wait_for(&c, EV_TRACK, 2000, NULL));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	CHECK(ambient(&c, AMB_WHITE, NULL, AMB_LEVEL_DEFAULT_DB, false));
	CHECK(gate_at(&c, 44100, 2000));
	CHECK(wait_ambient(&c, true, "", 1000));
	engine_event_t st;
	if (paused_first) {
		CHECK(cmd(&c, CMD_PAUSE, 0, 0));
		output_capture_set_gate(c.out, 44100 + 8192);
		CHECK(wait_for_state(&c, EV_STATE, ENGINE_PAUSED, 1000, &st));
		CHECK(output_capture_wait_blocked(c.out, 2000));
	}
	drain(&c);
	int states = c.count[EV_STATE];
	CHECK(cmd(&c, CMD_RELEASE, 0, 1));
	size_t c0 = captured(&c);
	output_capture_set_gate(c.out, c0 + 16384);
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_PAUSED, 1000, &st));
	CHECK(st.ms > 0);
	CHECK(output_capture_closes(c.out) == 1); /* the track's output, closed as today */
	CHECK(output_capture_wait_blocked(c.out, 2000));
	CHECK(captured(&c) > c0 + 4096); /* the idle loop opened its own and writes on */
	drain(&c);
	CHECK(c.amb_on && c.count[EV_AMBIENT] == 1);
	CHECK(c.count[EV_STATE] == states + 1); /* the release's one */
	CHECK(cmd(&c, CMD_POSITION_EVENTS, 1, 1));
	drain(&c);
	CHECK(cmd(&c, CMD_RESUME, 0, 0));
	output_capture_release(c.out);
	engine_event_t pos;
	CHECK(wait_for(&c, EV_POSITION, 1000, &pos));
	CHECK(llabs((long long)pos.ms - (long long)st.ms) <= 50);
	CHECK(wait_for(&c, EV_QUEUE_END, 8000, NULL));
	drain(&c);
	CHECK(c.amb_on && c.count[EV_AMBIENT] == 1); /* on throughout */
	CHECK(ambient(&c, AMB_OFF, NULL, 0, true));
	CHECK(wait_ambient(&c, false, "", 1000));
	ctx_free(&c);
}

static void test_ambient_source_release(void) {
	ambient_source_release(false);
	ambient_source_release(true);
}

/* Review Focus 1: ambient alone with a 0.5 s queue in the output, turned off
 * at once: what the output held is dropped (the captured count falls by the
 * queue), EV_AMBIENT off follows, and nothing is written after it. A drop,
 * not a cut: ambient is what goes, so there is nothing to carry on. */
static void test_ambient_at_once_drops(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	output_capture_set_gate(c.out, 12 * 4096);
	output_capture_set_delay(c.out, 22050);
	CHECK(ambient(&c, AMB_WHITE, NULL, AMB_LEVEL_DEFAULT_DB, false));
	CHECK(wait_ambient(&c, true, "", 1000));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	size_t c0 = captured(&c);
	CHECK(ambient(&c, AMB_OFF, NULL, 0, true));
	output_capture_set_gate(c.out, c0 + 4096);
	CHECK(wait_ambient(&c, false, "", 1000));
	output_capture_release(c.out);
	size_t c1 = captured(&c);
	CHECK(c1 + 22050 >= c0 && (c1 + 22050 - c0) % 4096 == 0 && c1 + 22050 - c0 <= 2 * 4096);
	test_sleep_ms(60);
	CHECK(captured(&c) == c1);
	CHECK(output_capture_closes(c.out) == 0); /* kept open, idle */
	CHECK(output_capture_drains(c.out) == 0); /* dropped, not played out */
	CHECK(output_capture_drops(c.out) == 1 && output_capture_rewinds(c.out) == 0);
	ctx_free(&c);
}

static double silence(long i, int ch) {
	(void)i;
	(void)ch;
	return 0;
}

/* Whether the captured frames from `at` on are white noise at 0 dB from one
 * generator run, no frame missed or repeated: the engine's first (seed 0, at
 * `rate`), at its full gain, within the 16-bit dither, from its frame k0 for
 * some k0 of at most `at` (where the noise began is not known). */
static bool white_unbroken(ctx_t *c, size_t at, uint32_t rate) {
	size_t got;
	int ch;
	const int32_t *p = output_capture_frames(c->out, &got, &ch);
	if (!p || ch != 2 || at >= got) return false;
	int32_t *w = malloc(got * 2 * sizeof *w);
	if (!w) return false;
	amb_noise_t g;
	amb_noise_init(&g, AMB_WHITE, rate, 0);
	amb_noise_render(&g, w, (long)got);
	const int64_t full = amb_db10_q31(0);
	for (size_t i = 0; i < 2 * got; i++) w[i] = (int32_t)(((int64_t)w[i] * full) >> 31);
	size_t n = got - at, k0 = 0, bad = n;
	for (; k0 <= at && bad; k0++) {
		bad = 0;
		for (size_t i = 0; i < 2 * n && !bad; i++) bad = llabs((long long)p[2 * at + i] - w[2 * k0 + i]) > 2 * 65536;
	}
	if (bad) fprintf(stderr, "white_unbroken: no run of the noise from %zu\n", at);
	free(w);
	return !bad;
}

/* Three silent 16-bit tracks at `rate` (6 s each) under white at 0 dB, a 0.5 s
 * queue in the output, the card's pace: a pause, a resume, a seek, Next, Prev,
 * a jump, a new queue and a stop, each 300 ms after the last, all while
 * ambient plays, cut: no drop, a rewind each, and the ambient that comes out
 * is one unbroken run of the noise through all of them (a drop would take a
 * queue of it away). speed: a DSP setting first. */
static void ambient_cuts_unbroken(uint32_t rate, const char *speed) {
	ctx_t c;
	ctx_init(&c, NULL);
	if (rate != 44100) output_capture_reject_rate(c.out, rate); /* upsampled to 44.1 kHz */
	output_capture_set_gate(c.out, 8192);
	output_capture_set_delay(c.out, 22050);
	char t[3][64];
	for (int i = 0; i < 3; i++) CHECK(write_wav(t[i], rate, 2, 6 * (long)rate, silence));
	const char *paths[] = {t[0], t[1], t[2]};
	if (speed) CHECK(set_dsp(&c, speed));
	CHECK(play(&c, paths, 3, 0));
	CHECK(wait_for(&c, EV_TRACK, 2000, NULL));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	CHECK(ambient(&c, AMB_WHITE, NULL, 0, false));
	CHECK(gate_at(&c, 120000, 3000)); /* past the 2 s fade in */
	size_t at = captured(&c);
	engine_cmd_t jump = {.type = CMD_JUMP, .pos = 2};
	for (int step = 0; step < 8; step++) {
		bool ok = step == 0 ? cmd(&c, CMD_PAUSE, 0, 0)
				: step == 1 ? cmd(&c, CMD_RESUME, 0, 0)
				: step == 2 ? cmd(&c, CMD_SEEK, 3000, 0)
				: step == 3 ? cmd(&c, CMD_NEXT, 0, 0)
				: step == 4 ? cmd(&c, CMD_PREV, 0, 0)
				: step == 5 ? engine_cmd(c.e, &jump)
				: step == 6 ? play(&c, paths, 3, 1)
							: cmd(&c, CMD_STOP, 0, 0);
		CHECK(ok);
		CHECK(gate_at(&c, captured(&c) + 12288, 2000));
	}
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_STOPPED, 1000, NULL));
	CHECK(output_capture_drops(c.out) == 0 && output_capture_rewinds(c.out) == 8);
	CHECK(ambient(&c, AMB_OFF, NULL, 0, true)); /* the drop at_once makes */
	output_capture_release(c.out);
	CHECK(wait_ambient(&c, false, "", 1000));
	CHECK(output_capture_opens(c.out) == 1 && output_capture_drops(c.out) == 1);
	CHECK(captured(&c) > at + 44100);
	CHECK(white_unbroken(&c, at, 44100));
	drain(&c);
	CHECK(c.count[EV_ERROR] == 0);
	for (int i = 0; i < 3; i++) unlink(t[i]);
	ctx_free(&c);
}

static void test_ambient_cuts_unbroken(void) {
	ambient_cuts_unbroken(44100, NULL);
}

static void test_ambient_cuts_unbroken_upsampled(void) {
	ambient_cuts_unbroken(22050, NULL);
}

static void test_ambient_cuts_unbroken_upsampled_at_speed(void) {
	ambient_cuts_unbroken(22050, "speed=1.50");
}

/* A queue that plays to its end under ambient (white at 0 dB, a 0.5 s queue,
 * the card's pace): no drain and no drop, the end of the music plays on with
 * the ambient after it, one unbroken run of the noise. */
static void test_ambient_queue_end_plays_on(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	output_capture_set_gate(c.out, 8192);
	output_capture_set_delay(c.out, 22050);
	char t[64];
	CHECK(write_wav(t, 44100, 2, 4 * 44100L, silence));
	const char *paths[] = {t};
	CHECK(play(&c, paths, 1, 0));
	CHECK(wait_for(&c, EV_TRACK, 2000, NULL));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	CHECK(ambient(&c, AMB_WHITE, NULL, 0, false));
	CHECK(gate_at(&c, 120000, 3000)); /* past the 2 s fade in */
	size_t at = captured(&c);
	output_capture_set_gate(c.out, 4 * 44100 + 44100);
	engine_event_t qe;
	CHECK(wait_for(&c, EV_QUEUE_END, 4000, &qe));
	CHECK(qe.played_out);
	CHECK(output_capture_wait_blocked(c.out, 2000));
	CHECK(output_capture_drains(c.out) == 0 && output_capture_drops(c.out) == 0);
	CHECK(ambient(&c, AMB_OFF, NULL, 0, true));
	output_capture_release(c.out);
	CHECK(wait_ambient(&c, false, "", 1000));
	CHECK(captured(&c) > at + 44100);
	CHECK(white_unbroken(&c, at, 44100));
	drain(&c);
	CHECK(c.count[EV_ERROR] == 0);
	unlink(t);
	ctx_free(&c);
}

/* A pause under ambient (silent: AMB_GAIN_MIN_DB), with a 0.5 s queue: the
 * music sounds on for the cut's keep past the point heard, then fades over
 * 20 ms (no sample step beyond the tone's own) and is gone, CUT_KEEP_MS +
 * 20 ms after the point; no drop. */
static void test_ambient_cut_fades_music(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	output_capture_set_gate(c.out, 8192);
	output_capture_set_delay(c.out, 22050);
	char music[64];
	CHECK(long_tone(music));
	const char *paths[] = {music};
	CHECK(play(&c, paths, 1, 0));
	CHECK(wait_for(&c, EV_TRACK, 2000, NULL));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	CHECK(ambient(&c, AMB_WHITE, NULL, AMB_GAIN_MIN_DB, false));
	CHECK(gate_at(&c, 44100, 2000));
	CHECK(wait_ambient(&c, true, "", 1000));
	CHECK(cmd(&c, CMD_PAUSE, 0, 0));
	output_capture_set_gate(c.out, 44100 + 22050);
	engine_event_t st;
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_PAUSED, 1000, &st));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	CHECK(output_capture_drops(c.out) == 0 && output_capture_rewinds(c.out) == 1);
	CHECK(ambient(&c, AMB_OFF, NULL, 0, true));
	output_capture_release(c.out);
	CHECK(wait_ambient(&c, false, "", 1000));
	size_t got;
	int ch;
	const int32_t *p = output_capture_frames(c.out, &got, &ch);
	/* The point heard, to the ms: the music is frame for frame from 0 so far. */
	size_t at = (size_t)(st.ms * 441 / 10), keep = 44100 * CUT_KEEP_MS / 1000, fade = 882, slop = 45;
	CHECK(p && ch == 2 && got > at + keep + fade + slop + 4410);
	if (p && ch == 2 && got > at + keep + fade + slop + 4410) {
		CHECK(fabs(rms_db(&c, at + slop, keep - slop) - to_db(0.125)) < 0.5); /* the tone, on */
		double step = 0, tail = 0, after = 0;
		for (size_t i = at - 441; i < at + keep + fade + 4410; i++) {
			double d = fabs((double)p[2 * i] - p[2 * (i - 1)]) / 2147483648.0, x = fabs(p[2 * i] / 2147483648.0);
			if (d > step) step = d;
			if (i >= at + slop + keep + 800 && x > tail) tail = x;
			if (i >= at + slop + keep + fade && x > after) after = x;
		}
		CHECK(step < 0.03);       /* the tone's own is 0.0214 */
		CHECK(tail < 0.08);       /* the fade's last tenth */
		CHECK(after < 3 / 32768.0); /* the dither alone */
	}
	unlink(music);
	ctx_free(&c);
}

/* A 300 Hz tone at 0.5 (-9.0 dBFS) at 44.1 kHz, 3 s, in a temporary file. */
static bool short_tone(char *path) {
	return write_wav(path, 44100, 2, 3 * 44100, tone300);
}

/* A setting with music_db10 and a ticket, ambient as kind at gain_db10. */
static bool gains(ctx_t *c, amb_kind_t kind, int gain_db10, int music_db10, uint32_t ticket) {
	engine_ambient_t a = {.kind = kind, .gain_db10 = gain_db10, .music_db10 = music_db10, .ticket = ticket};
	return engine_set_ambient(c->e, &a);
}

/* With a 0.5 s queue, ambient (silent) under a 3 s tone: the music's gain set
 * to -6 dB with a ticket is a regain: one rewind, no drop, and EV_GAINS
 * answers the ticket with CUT_KEEP_MS + AMB_RAMP_MS. The tone is 6 dB down
 * from there, not once the queue has played (without the regain the change
 * would be heard half a second on). */
static void test_ambient_regain(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	output_capture_set_gate(c.out, 8192);
	output_capture_set_delay(c.out, 22050);
	char music[64];
	CHECK(short_tone(music));
	const char *paths[] = {music};
	CHECK(play(&c, paths, 1, 0));
	CHECK(wait_for(&c, EV_TRACK, 2000, NULL));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	CHECK(ambient(&c, AMB_WHITE, NULL, AMB_GAIN_MIN_DB, false));
	CHECK(gate_at(&c, 44100, 2000));
	CHECK(wait_ambient(&c, true, "", 1000));
	size_t heard = captured(&c) - 22050;
	CHECK(gains(&c, AMB_WHITE, AMB_GAIN_MIN_DB * 10, -60, 7));
	output_capture_release(c.out);
	engine_event_t ev;
	CHECK(wait_for(&c, EV_GAINS, 1000, &ev));
	CHECK(ev.seq == 7 && ev.ms == CUT_KEEP_MS + AMB_RAMP_MS);
	CHECK(output_capture_drops(c.out) == 0 && output_capture_rewinds(c.out) == 1);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(ambient(&c, AMB_OFF, NULL, 0, true));
	CHECK(wait_ambient(&c, false, "", 1000));
	size_t from = heard + 44100 * (CUT_KEEP_MS + AMB_RAMP_MS) / 1000 + 4096;
	CHECK(fabs(rms_db(&c, from, heard + 22050 - from) - (to_db(0.125) - 6)) < 0.5);
	CHECK(fabs(rms_db(&c, heard - 22050, 22050) - to_db(0.125)) < 0.5); /* before: as it was */
	unlink(music);
	ctx_free(&c);
}

static void test_ambient_music_gain_alone(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	output_capture_set_gate(c.out, 24576);
	output_capture_set_delay(c.out, 22050);
	char music[64];
	CHECK(short_tone(music));
	const char *paths[] = {music};
	CHECK(play(&c, paths, 1, 0));
	CHECK(wait_for(&c, EV_TRACK, 2000, NULL));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	CHECK(gains(&c, AMB_OFF, 0, -60, 9));
	output_capture_release(c.out);
	engine_event_t ev;
	CHECK(wait_for(&c, EV_GAINS, 1000, &ev));
	CHECK(ev.seq == 9 && ev.ms >= 480 + AMB_RAMP_MS && ev.ms <= 500 + AMB_RAMP_MS);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	drain(&c);
	CHECK(output_capture_rewinds(c.out) == 0 && c.count[EV_AMBIENT] == 1 && !c.amb_on);
	CHECK(captured(&c) == 3 * 44100);
	CHECK(fabs(rms_db(&c, 2 * 44100, 44100) - (to_db(0.125) - 6)) < 0.5); /* the last second */
	unlink(music);
	ctx_free(&c);
}

/* A seek, a skip, a jump or a new queue while PLAYING splices where the output can, and what follows is what it would
 * be after a drop. A pause and a stop still drop. 44.1 kHz with 0.5 s queued: each test starts 1 s into a 4 s file. */
static void splice_ctx(ctx_t *c, bool can) {
	ctx_init(c, NULL);
	output_capture_set_splice(c->out, can);
	output_capture_set_delay(c->out, 22050);
	output_capture_set_gate(c->out, 44100);
}

static void test_engine_moves_splice(void) {
	ref_t ref = load_ref(FIX "s16_44k_4s.wav");
	const char *paths[] = {FIX "s16_44k_4s.wav", FIX "s16_44k_4s.wav", FIX "s16_44k_4s.wav"};
	enum { SEEK, NEXT, PREV, JUMP, PLAY, MOVES };
	for (int can = 1; can >= 0; can--) {
		for (int m = 0; m < MOVES; m++) {
			ctx_t c;
			splice_ctx(&c, can);
			CHECK(play(&c, paths, 3, 1));
			CHECK(output_capture_wait_blocked(c.out, 2000));
			if (m == SEEK) CHECK(cmd(&c, CMD_SEEK, 3000, 0));
			if (m == NEXT) CHECK(cmd(&c, CMD_NEXT, 0, 0));
			if (m == PREV) CHECK(cmd(&c, CMD_PREV, 0, 0));
			if (m == JUMP) CHECK(cmd_at(&c, CMD_JUMP, 2, 0));
			if (m == PLAY) CHECK(play(&c, paths, 1, 0));
			output_capture_release(c.out);
			CHECK(wait_for(&c, EV_QUEUE_END, 10000, NULL));
			CHECK(output_capture_splices(c.out) == can && output_capture_drops(c.out) == !can);
			CHECK(output_capture_opens(c.out) == 1 && c.count[EV_ERROR] == 0);
			CHECK(tail_equals(&c, &ref, m == SEEK ? 3 * 44100 : 0, m == SEEK ? 44100 : 4 * 44100));
			ctx_free(&c);
		}
	}
	for (int stop = 0; stop < 2; stop++) {
		ctx_t c;
		splice_ctx(&c, true);
		CHECK(play(&c, paths, 1, 0));
		CHECK(output_capture_wait_blocked(c.out, 2000));
		CHECK(cmd(&c, stop ? CMD_STOP : CMD_PAUSE, 0, 0));
		output_capture_release(c.out);
		CHECK(wait_for_state(&c, EV_STATE, stop ? ENGINE_STOPPED : ENGINE_PAUSED, 2000, NULL));
		CHECK(output_capture_splices(c.out) == 0 && output_capture_drops(c.out) == 1);
		ctx_free(&c);
	}
	free(ref.pcm);
}

/* A burst of seeks makes splices alone and plays from the last; a pause handled right behind one gives its point. */
static void test_engine_splice_burst_and_pause(void) {
	ref_t ref = load_ref(FIX "s16_44k_4s.wav");
	const char *paths[] = {FIX "s16_44k_4s.wav"};
	ctx_t c;
	splice_ctx(&c, true);
	CHECK(play(&c, paths, 1, 0));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	for (int i = 0; i < 20; i++) CHECK(cmd(&c, CMD_SEEK, 100 * (uint64_t)i, 0));
	CHECK(cmd(&c, CMD_SEEK, 2000, 0));
	CHECK(cmd(&c, CMD_PAUSE, 0, 0));
	output_capture_release(c.out);
	engine_event_t ev = {0};
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_PAUSED, 2000, &ev));
	CHECK(ev.ms == 2000);
	CHECK(output_capture_splices(c.out) >= 1 && output_capture_drops(c.out) == 1);
	CHECK(cmd(&c, CMD_RESUME, 0, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(tail_equals(&c, &ref, 2 * 44100, 2 * 44100));
	ctx_free(&c);

	/* Paused after a spliced seek to 2 s, 0.5 s still queued: the point is what was heard of it. */
	splice_ctx(&c, true);
	CHECK(play(&c, paths, 1, 0));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	CHECK(cmd(&c, CMD_SEEK, 2000, 0));
	CHECK(gate_at(&c, captured(&c) + 44100, 2000));
	CHECK(cmd(&c, CMD_PAUSE, 0, 0));
	output_capture_release(c.out);
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_PAUSED, 2000, &ev));
	CHECK(output_capture_splices(c.out) == 1);
	/* 11 passes of 4096 (the gate parked the last part way) were written before the seek, and it took 0.5 s back. */
	size_t heard = captured(&c) - (11 * 4096 - 22050);
	CHECK(heard > 22050 && llabs((long long)ev.ms - (long long)(2000 + heard * 1000 / 44100)) <= 1);
	CHECK(cmd(&c, CMD_RESUME, 0, 0));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(tail_equals(&c, &ref, 2 * 44100, 2 * 44100)); /* unbroken over the pause */
	ctx_free(&c);
	free(ref.pcm);
}

/* A skip to another format splices, then closes and opens as ever; with ambient on, the cut stays ambient's. */
static void test_engine_splice_format_and_ambient(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	output_capture_set_splice(c.out, true);
	output_capture_set_gate(c.out, 8192);
	const char *two[] = {FIX "s16_44k_4s.wav", FIX "s24_44k.flac"};
	CHECK(play(&c, two, 2, 0));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	CHECK(cmd(&c, CMD_NEXT, 0, 0));
	output_capture_release(c.out);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(output_capture_opens(c.out) == 2 && c.count[EV_ERROR] == 0);
	CHECK(output_capture_format(c.out, 1).container_bits == 24);
	ref_t b = load_ref(FIX "s24_44k.flac");
	CHECK(tail_equals(&c, &b, 0, b.frames));
	free(b.pcm);
	ctx_free(&c);

	splice_ctx(&c, true);
	output_capture_set_gate(c.out, 8192);
	CHECK(play(&c, two, 1, 0));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	CHECK(ambient(&c, AMB_WHITE, NULL, AMB_LEVEL_DEFAULT_DB, false));
	CHECK(gate_at(&c, 44100, 2000));
	CHECK(cmd(&c, CMD_SEEK, 3000, 0));
	output_capture_release(c.out);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(output_capture_splices(c.out) == 0 && output_capture_rewinds(c.out) >= 1);
	CHECK(output_capture_drops(c.out) == 0);
	ctx_free(&c);
}

static void test_ambient_cut_falls_back_to_drop(void) {
	for (int off = 0; off < 2; off++) {
		ctx_t c;
		ctx_init(&c, NULL);
		output_capture_set_gate(c.out, 8192);
		output_capture_set_delay(c.out, 22050);
		if (!off) output_capture_reject_rewind(c.out, true);
		const char *paths[] = {XF "a/a.wav"};
		CHECK(play(&c, paths, 1, 0));
		CHECK(wait_for(&c, EV_TRACK, 2000, NULL));
		CHECK(output_capture_wait_blocked(c.out, 2000));
		if (!off) CHECK(ambient(&c, AMB_WHITE, NULL, AMB_LEVEL_DEFAULT_DB, false));
		CHECK(gate_at(&c, 44100, 2000));
		CHECK(cmd(&c, CMD_PAUSE, 0, 0));
		output_capture_release(c.out);
		CHECK(wait_for_state(&c, EV_STATE, ENGINE_PAUSED, 1000, NULL));
		CHECK(output_capture_drops(c.out) == 1 && output_capture_rewinds(c.out) == 0);
		if (!off) {
			CHECK(ambient(&c, AMB_OFF, NULL, 0, true));
			CHECK(wait_ambient(&c, false, "", 1000));
		}
		ctx_free(&c);
	}
}

static double tone300_22(long i, int ch) {
	(void)ch;
	return 0.5 * sin(2 * M_PI * 300 * (double)i / 22050);
}

/* A 22.05 kHz track on an output that refuses that rate plays x2 (a book on
 * wired), at speed through sonic and then the resampler: an 8 s 300 Hz tone
 * under white at 0 dB, with a 0.25 s queue in the output. Playing, the tone and
 * the noise are both there. Paused, the noise alone. The pause and the resume
 * cut (no drop). The resume's first position is the pause's place, in the
 * track's own time, less the cut's keep still ahead of the music (as in
 * test_ambient_resume_position_exact), and the music is back within a chunk
 * of where the cut left the output. One open throughout, at 44.1 kHz.
 * Upsampled writes are always dithered: nothing below 16 bits. */
static void ambient_upsampled(const char *speed) {
	ctx_t c;
	ctx_init(&c, NULL);
	output_capture_reject_rate(c.out, 22050);
	output_capture_reject_bits(c.out, 24);
	output_capture_set_gate(c.out, 8192);
	output_capture_set_delay(c.out, 11025);
	char music[64];
	CHECK(write_wav(music, 22050, 2, 8 * 22050, tone300_22));
	if (speed) CHECK(set_dsp(&c, speed));
	CHECK(cmd(&c, CMD_POSITION_EVENTS, 1, 1));
	const char *paths[] = {music};
	CHECK(play(&c, paths, 1, 0));
	CHECK(wait_for(&c, EV_TRACK, 2000, NULL));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	CHECK(ambient(&c, AMB_WHITE, NULL, 0, false));
	CHECK(gate_at(&c, 120000, 3000)); /* past the 2 s fade in */
	size_t n = captured(&c);
	CHECK(n > 3 * 11025 + BAND_W);
	size_t playing_at = n - 11025 - BAND_W;
	CHECK(cmd(&c, CMD_PAUSE, 0, 0));
	output_capture_set_gate(c.out, n + 20480);
	engine_event_t st;
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_PAUSED, 1000, &st));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	size_t resume_from = captured(&c);
	CHECK(cmd(&c, CMD_POSITION_EVENTS, 1, 1));
	drain(&c);
	CHECK(cmd(&c, CMD_RESUME, 0, 0));
	output_capture_set_gate(c.out, resume_from + 24576);
	engine_event_t pos;
	CHECK(wait_for(&c, EV_POSITION, 1000, &pos));
	CHECK(pos.ms <= st.ms + 50 && pos.ms + CUT_KEEP_MS + 50 >= st.ms);
	CHECK(output_capture_wait_blocked(c.out, 2000));
	CHECK(output_capture_drops(c.out) == 0 && output_capture_rewinds(c.out) == 2);
	CHECK(ambient(&c, AMB_OFF, NULL, 0, true));
	output_capture_release(c.out);
	CHECK(wait_ambient(&c, false, "", 1000));
	CHECK(cmd(&c, CMD_STOP, 0, 0));
	CHECK(wait_for_state(&c, EV_STATE, ENGINE_STOPPED, 1000, NULL));
	size_t got;
	int ch;
	const int32_t *p = output_capture_frames(c.out, &got, &ch);
	size_t stray = 0;
	for (size_t i = 0; p && i < got * 2; i++) stray += (p[i] & 0xffff) != 0;
	CHECK(p && stray == 0);
	CHECK(present(band(&c, playing_at, 300)));
	CHECK(NOISY(hf_db(&c, playing_at, BAND_W)));
	size_t pulled = 11025 - 44100 * CUT_KEEP_MS / 1000;
	size_t from = resume_from >= pulled ? resume_from - pulled : 0; /* where the resume's cut left the output */
	CHECK(from >= BAND_W + 4096);
	CHECK(absent(band(&c, from - BAND_W, 300)));
	CHECK(NOISY(hf_db(&c, from - BAND_W, BAND_W)));
	/* Whole chunks may have gone out between the count and the command. */
	CHECK(present(band(&c, from + 2 * 4096, 300)));
	CHECK(NOISY(hf_db(&c, from + 2 * 4096, BAND_W)));
	CHECK(opened(&c, 0, 44100, 16, false) && output_capture_opens(c.out) == 1);
	CHECK(c.amb_on == false && c.count[EV_AMBIENT] == 2 && c.count[EV_ERROR] == 0);
	unlink(music);
	ctx_free(&c);
}

static void test_ambient_upsampled(void) {
	ambient_upsampled(NULL);
}

static void test_ambient_upsampled_at_speed(void) {
	ambient_upsampled("speed=1.50");
}

/* Review Focus 5: 200 settings in a burst (white, pink, a card file, off, by
 * turns, at levels from -40 dB up), then pink at -10 dB: the last EV_AMBIENT
 * says on, and the level is pink's at -10 dB once its fade in is done. Freed
 * with no leak (ASan). */
static void test_ambient_burst_latest_wins(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	output_capture_set_gate(c.out, 4096);
	static const amb_kind_t kinds[] = {AMB_WHITE, AMB_PINK, AMB_FILE, AMB_OFF};
	bool ok = true;
	for (int i = 0; i < 200; i++) ok &= ambient(&c, kinds[i % 4], XF "a/a.wav", -40 + i % 41, i % 8 == 7);
	ok &= ambient(&c, AMB_PINK, NULL, -10, false);
	CHECK(ok);
	const size_t total = 4096 + 4 * 48000;
	CHECK(gate_at(&c, total, 5000));
	drain(&c);
	CHECK(c.amb_on && c.count[EV_AMBIENT] >= 1);
	double db = rms_db(&c, total - 44100, 44100);
	CHECK(fabs(db - (AMB_NOISE_LUFS - AMB_PINK_LU0 - 10)) < 1.5);
	CHECK(ambient(&c, AMB_OFF, NULL, 0, true));
	output_capture_release(c.out);
	CHECK(wait_ambient(&c, false, "", 1000));
	ctx_free(&c);
}

/* Independent's gains go below the Level's -40 dB: pink at -60 dB, once its
 * fade in is done, is pink's RMS at -60 dB; at AMB_GAIN_MIN_DB it is silent
 * (the dither's floor only) and still on. */
static void test_ambient_gain_below_level(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	output_capture_set_gate(c.out, 4096);
	CHECK(ambient(&c, AMB_PINK, NULL, -60, false));
	const size_t total = 4096 + 3 * 48000;
	CHECK(gate_at(&c, total, 5000));
	double db = rms_db(&c, total - 44100, 44100);
	if (fabs(db - (AMB_NOISE_LUFS - AMB_PINK_LU0 - 60)) >= 1.5) fprintf(stderr, "pink at -60 dB: %.1f dBFS\n", db);
	CHECK(fabs(db - (AMB_NOISE_LUFS - AMB_PINK_LU0 - 60)) < 1.5);
	CHECK(ambient(&c, AMB_PINK, NULL, AMB_GAIN_MIN_DB, false));
	CHECK(gate_at(&c, total + 48000, 5000));
	db = rms_db(&c, total + 4800, 48000 - 4800);
	if (db >= -110) fprintf(stderr, "pink at AMB_GAIN_MIN_DB: %.1f dBFS\n", db);
	CHECK(db < -110);
	drain(&c);
	CHECK(c.amb_on);
	CHECK(ambient(&c, AMB_OFF, NULL, 0, true));
	output_capture_release(c.out);
	CHECK(wait_ambient(&c, false, "", 1000));
	ctx_free(&c);
}

/* Ambient white at 0 dB through a crossfade (a into b), a change of speed to
 * 1.5x and CMD_REOPEN: no EV_AMBIENT off, and the noise there after each. */
static void test_ambient_survives_crossfade_speed_reopen(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	const char *paths[] = {XF "a/a.wav", XF "b/b.wav"};
	CHECK(xf(&c, 1000));
	output_capture_set_gate(c.out, 8192);
	CHECK(play(&c, paths, 2, 0));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	CHECK(ambient(&c, AMB_WHITE, NULL, 0, false));
	size_t at = XF_LEN - XF_1S / 2; /* the fade's middle */
	CHECK(gate_at(&c, at, 5000));
	CHECK(NOISY(hf_db(&c, at - 4096, 4096)));
	at = XF_LEN + XF_1S / 2;
	CHECK(gate_at(&c, at, 5000));
	CHECK(NOISY(hf_db(&c, at - 4096, 4096)));
	drain(&c);
	CHECK(c.ntracks >= 2 && c.tracks[c.ntracks - 1] == 1);
	CHECK(set_dsp(&c, "speed=1.50"));
	at += XF_1S / 2;
	CHECK(gate_at(&c, at, 5000));
	CHECK(NOISY(hf_db(&c, at - 4096, 4096)));
	CHECK(cmd(&c, CMD_REOPEN, 0, 0));
	at += XF_1S / 2;
	CHECK(gate_at(&c, at, 5000));
	CHECK(NOISY(hf_db(&c, at - 4096, 4096)));
	CHECK(output_capture_opens(c.out) == 2);
	drain(&c);
	CHECK(c.amb_on && c.count[EV_AMBIENT] == 1);
	CHECK(ambient(&c, AMB_OFF, NULL, 0, true));
	output_capture_release(c.out);
	CHECK(wait_ambient(&c, false, "", 1000));
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	ctx_free(&c);
}

/* With DoP on, a DSD track loaded while ambient is on plays as PCM (its
 * EV_TRACK's format.dop false); one playing as DoP when ambient comes on goes
 * on as PCM from the point heard, its DoP words untouched before that. */
static void test_ambient_dsd_plays_pcm(void) {
	ctx_t c;
	ctx_init(&c, NULL);
	const char *paths[] = {DSD64};
	output_capture_set_gate(c.out, 4096);
	CHECK(ambient(&c, AMB_WHITE, NULL, AMB_LEVEL_DEFAULT_DB, false));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	CHECK(play(&c, paths, 1, 0));
	output_capture_set_gate(c.out, 8192 + 88200 + 16384);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	drain(&c);
	CHECK(c.ntracks == 1 && c.track_dsd[0] && !c.track_dop[0] && !c.track_bp[0]);
	CHECK(output_capture_opens(c.out) == 2 && opened(&c, 1, 176400, 24, false));
	CHECK(ambient(&c, AMB_OFF, NULL, 0, true));
	output_capture_release(c.out);
	CHECK(wait_ambient(&c, false, "", 1000));
	ctx_free(&c);

	ctx_init(&c, NULL);
	ref_t r = load_ref_as(DSD64, true);
	output_capture_set_gate(c.out, 8192);
	CHECK(play(&c, paths, 1, 0));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	CHECK(ambient(&c, AMB_WHITE, NULL, AMB_LEVEL_DEFAULT_DB, false));
	output_capture_set_gate(c.out, 88200 + 16384);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	drain(&c);
	CHECK(c.ntracks == 2 && c.track_dop[0] && c.track_bp[0] && c.track_dsd[1] && !c.track_dop[1] && !c.track_bp[1]);
	CHECK(output_capture_opens(c.out) == 2 && opened(&c, 0, 176400, 24, true) && opened(&c, 1, 176400, 24, false));
	CHECK(dop_range_ok(&c, 0, &r, 0, 12288, false));
	CHECK(ambient(&c, AMB_OFF, NULL, 0, true));
	output_capture_release(c.out);
	CHECK(wait_ambient(&c, false, "", 1000));
	free(r.pcm);
	ctx_free(&c);
}

/* The player's passes (1024 frames, player.c): what holds at any pass size still does. The tests
 * run again here compare whole outputs; seek_lands_on_frame's own count is in 4096-frame passes. */
static void test_short_passes(void) {
	pass_override = 1024;
	test_gapless_album_equals_whole();
	test_pause_close_resume_is_seamless();
	test_crossfade_overlaps();
	test_crossfade_off_is_gapless();
	test_engine_upsample_pause_resume_is_seamless();
	test_engine_upsample_gapless_join();
	test_engine_dsp_gapless_matches_whole();

	ctx_t c;
	ctx_init(&c, NULL);
	ref_t ref = load_ref(FIX "s16_48k.wav");
	output_capture_set_gate(c.out, 4096);
	const char *paths[] = {FIX "s16_48k.flac"};
	CHECK(play(&c, paths, 1, 0));
	CHECK(output_capture_wait_blocked(c.out, 2000));
	CHECK(cmd(&c, CMD_SEEK, 500, 0));
	output_capture_release(c.out);
	CHECK(wait_for(&c, EV_QUEUE_END, 5000, NULL));
	CHECK(tail_equals(&c, &ref, 24000, 24000)); /* from 500 ms on, to the frame */
	free(ref.pcm);
	ctx_free(&c);
	pass_override = 0;
}

void run_engine_tests(void) {
	RUN(test_gapless_album_equals_whole);
	RUN(test_short_passes);
	RUN(test_format_change_reopens);
	RUN(test_mono_wav_plays_on_both_channels);
	RUN(test_pause_close_resume_is_seamless);
	RUN(test_pause_with_delay_resumes_seamlessly);
	RUN(test_pause_after_gapless_switch_resumes_seamlessly);
	RUN(test_crossfade_overlaps);
	RUN(test_crossfade_off_is_gapless);
	RUN(test_crossfade_album_rule);
	RUN(test_crossfade_not_on_mismatch_repeat_or_skip);
	RUN(test_crossfade_next_fails_to_open);
	RUN(test_crossfade_clamps_to_half);
	RUN(test_crossfade_unknown_length_is_gapless);
	RUN(test_crossfade_setting_capped);
	RUN(test_crossfade_short_next_clamps);
	RUN(test_crossfade_survives_blocked_output);
	RUN(test_crossfade_shuffle_repeat_all_peek);
	RUN(test_crossfade_pause_inside_keeps_incoming);
	RUN(test_crossfade_seek_or_next_inside_ends_it);
	RUN(test_crossfade_dsp_edit_reaches_the_lane);
	RUN(test_crossfade_pause_before_start_stays_in_outgoing);
	RUN(test_crossfade_speed_change_ends_it);
	RUN(test_crossfade_write_failure);
	RUN(test_crossfade_short_write_ends_it);
	RUN(test_crossfade_lane_ends_early);
	RUN(test_crossfade_incoming_ends_inside);
	RUN(test_crossfade_short_next_forgotten_on_edit);
	RUN(test_seek_lands_on_frame);
	RUN(test_all_bad_files_end_queue);
	RUN(test_all_bad_files_end_queue_under_repeat_all);
	RUN(test_error_flood_keeps_final_events);
	RUN(test_queue_end_tells_drain_from_skip);
	RUN(test_truncated_track_then_next_plays);
	RUN(test_command_flood_settles);
	RUN(test_prev_goes_back_when_under_3s);
	RUN(test_prev_restarts_when_over_3s);
	RUN(test_prev_always_goes_back_over_3s);
	RUN(test_open_failure_falls_back_to_16bit);
	RUN(test_format_refusal_skips_to_next);
	RUN(test_format_refusal_message_for_16bit_source);
	RUN(test_absurd_rate_skipped);
	RUN(test_device_failure_stops);
	RUN(test_three_consecutive_output_failures_stop);
	RUN(test_device_failure_stop_keeps_position);
	RUN(test_write_failure_stop_keeps_heard_position);
	RUN(test_read_error_reports_position);
	RUN(test_repeat_one_read_error_keeps_saved_place);
	RUN(test_multichannel_rejected_and_skipped);
	RUN(test_repeat_one_bad_track_does_not_retry);
	RUN(test_position_events_only_when_enabled);
	RUN(test_position_events_ask_the_queue_only_when_due);
	RUN(test_engine_upsamples_refused_rate);
	RUN(test_engine_upsample_picks_smallest_accepted_factor);
	RUN(test_engine_upsample_pause_resume_is_seamless);
	RUN(test_engine_upsample_gapless_join);
	RUN(test_engine_upsample_pause_after_gapless_switch);
	RUN(test_engine_upsample_seek_lands_on_frame);
	RUN(test_engine_upsample_then_native_reopens);
	RUN(test_restore_paused_without_output);
	RUN(test_restore_bad_index_errors_like_play);
	RUN(test_restore_upsampled_resume_is_exact);
	RUN(test_restore_while_playing_replaces_it);
	RUN(test_restore_then_toggle_next_prev_seek);
	RUN(test_restore_past_end_clamps);
	RUN(test_estimated_length_cuts_nothing);
	RUN(test_restore_position_round_trips);
	RUN(test_restore_reproduces_shuffle_order);
	RUN(test_restore_applies_repeat);
	RUN(test_engine_dsp_neutral_is_bit_perfect);
	RUN(test_engine_eq_bypass_is_bit_perfect);
	RUN(test_engine_s32_dithered_to_24);
	RUN(test_engine_s24_in_32_is_bit_perfect);
	RUN(test_engine_rg_track_gain_applied);
	RUN(test_engine_rg_untagged_stays_bit_perfect);
	RUN(test_engine_dsp_gapless_matches_whole);
	RUN(test_engine_dsp_change_in_place);
	RUN(test_engine_peq_change_in_place);
	RUN(test_engine_peq_rejects_without_partial_update);
	RUN(test_engine_dsp_latest_wins);
	RUN(test_engine_upsampled_is_quantized);
	RUN(test_engine_dsp_quantizes_to_opened_depth);
	RUN(test_engine_bit_perfect_follows_output);
	RUN(test_engine_track_event_after_negotiation);
	RUN(test_engine_speed_output_length);
	RUN(test_engine_speed_pause_position);
	RUN(test_engine_speed_seek_reports_track_time);
	RUN(test_engine_speed_change_follows_on);
	RUN(test_engine_speed_steps_seamless);
	RUN(test_engine_speed_steps_seamless_upsampled);
	RUN(test_engine_speed_pause_in_an_earlier_run);
	RUN(test_engine_speed_changes_every_pass);
	RUN(test_engine_speed_change_at_the_end);
	RUN(test_engine_speed_change_after_a_seek);
	RUN(test_engine_speed_change_pause_about_a_switch);
	RUN(test_engine_speed_said_when_heard);
	RUN(test_engine_speed_said_for_each_run);
	RUN(test_engine_speed_change_with_the_eq);
	RUN(test_engine_speed_change_write_failure);
	RUN(test_engine_speed_with_upsampling);
	RUN(test_engine_speed_half_upsampled_x4);
	RUN(test_engine_speed_gapless_album);
	RUN(test_engine_speed_back_to_1x_is_bit_perfect);
	RUN(test_engine_speed_short_writes);
	RUN(test_engine_speed_restore_position);
	RUN(test_engine_speed_pause_after_gapless_switch);
	RUN(test_engine_speed_write_failure_keeps_heard_position);
	RUN(test_engine_speed_low_rate_plays_at_1x);
	RUN(test_engine_speed_no_drift);
	RUN(test_engine_jump_plays);
	RUN(test_engine_move_next_gapless);
	RUN(test_engine_remove_next_gapless);
	RUN(test_engine_clear_plays_on);
	RUN(test_engine_remove_current_refused);
	RUN(test_engine_queue_copy_matches_paused);
	RUN(test_engine_edits_race_track_changes);
	RUN(test_engine_edit_announces_track_first);
	RUN(test_engine_insert_after_preload);
	RUN(test_engine_insert_numbering);
	RUN(test_engine_insert_next_after_tail_pause);
	RUN(test_engine_repath);
	RUN(test_engine_previous_wrap_clears_next);
	RUN(test_engine_move_seq);
	RUN(test_engine_insert_next_after_wrap);
	RUN(test_engine_restore_with_order);
	RUN(test_engine_shuffle_anchor);
	RUN(test_engine_position_interval);
	RUN(test_engine_track_event_factor);
	RUN(test_engine_queue_end_keeps_output_open);
	RUN(test_engine_play_after_end_reuses_output);
	RUN(test_engine_stop_keeps_output_open);
	RUN(test_engine_error_stop_closes);
	RUN(test_engine_release_paused);
	RUN(test_engine_release_reopens_the_file);
	RUN(test_engine_release_while_playing);
	RUN(test_engine_release_seek);
	RUN(test_engine_release_stopped);
	RUN(test_jump_with_start_playing);
	RUN(test_jump_with_start_paused);
	RUN(test_jump_with_start_released);
	RUN(test_jump_keeps_pause_at_0);
	RUN(test_jump_keeps_pause_at_0_released);
	RUN(test_jump_start_clamped);
	RUN(test_jump_from_pause_plays_from_start);
	RUN(test_reopen_switches_target);
	RUN(test_reopen_paused_closes);
	RUN(test_reopen_stopped_and_released);
	RUN(test_pause_close_per_output);
	RUN(test_router_pause_close_follows_target);
	RUN(test_reopen_bt_to_dac_starts_at_heard);
	RUN(test_write_gone_pauses_at_heard);
	RUN(test_write_gone_upsampled_pauses_at_heard);
	RUN(test_write_gone_at_speed_pauses_at_heard);
	RUN(test_open_gone_pauses);
	RUN(test_write_failure_still_stops);
	RUN(test_engine_dop_bit_exact);
	RUN(test_engine_dop_refused_falls_back_to_pcm);
	RUN(test_engine_dop_refused_stays_gapless);
	RUN(test_engine_dop_refused_then_reopen_tries_again);
	RUN(test_engine_dop_refusal_forgotten_at_reopen_when_closed);
	RUN(test_engine_pcm_after_dop_opens_without_dop);
	RUN(test_engine_dop_off_plays_pcm);
	RUN(test_engine_dop_never_processed);
	RUN(test_engine_dop_markers_across_gapless);
	RUN(test_engine_dop_markers_restart_after_seek);
	RUN(test_engine_dop_dsp_change_restarts_as_pcm);
	RUN(test_engine_dop128_released_resumes_as_pcm);
	RUN(test_engine_dop_markers_restart_after_drain);
	RUN(test_engine_dop_speed_change_restarts_as_pcm);
	RUN(test_engine_source_lost_read);
	RUN(test_engine_source_lost_resume);
	RUN(test_engine_source_lost_open);
	RUN(test_engine_restore_source_lost);
	RUN(test_engine_refused_skips);
	RUN(test_engine_stop_while_failing);
	RUN(test_engine_play_while_failing);
	RUN(test_engine_old_queue_events_dead);
	RUN(test_engine_tail_reload_source_lost);
	RUN(test_engine_live_restore_opens_at_0);
	RUN(test_engine_live_restore_lost_resumes_at_0);
	RUN(test_engine_live_release_resumes_at_0);
	RUN(test_engine_live_jump_opens_at_0);
	RUN(test_engine_live_seek_ignored);
	RUN(test_engine_live_pause_plays_on);
	RUN(test_engine_live_pause_plays_on_upsampled);
	RUN(test_ambient_alone_plays);
	RUN(test_ambient_record_freed);
	RUN(test_ambient_under_music);
	RUN(test_ambient_pause_keeps_output_open);
	RUN(test_ambient_fade_alone_drains);
	RUN(test_ambient_resume_position_exact);
	RUN(test_ambient_file_loops_and_blends);
	RUN(test_ambient_file_unknown_length_joins);
	RUN(test_ambient_region_starts_there);
	RUN(test_ambient_region_loops_to_start);
	RUN(test_ambient_region_clamped);
	RUN(test_ambient_region_too_short);
	RUN(test_ambient_region_unknown_length);
	RUN(test_ambient_fade_ms);
	RUN(test_ambient_switch_fades);
	RUN(test_ambient_switch_latest_wins);
	RUN(test_ambient_switch_then_off);
	RUN(test_ambient_silent_replaced_fades_in);
	RUN(test_ambient_too_short);
	RUN(test_ambient_file_gone);
	RUN(test_ambient_file_gone_alone_drains);
	RUN(test_ambient_refused_alone_drains);
	RUN(test_ambient_failure_mid_chunk_dithered);
	RUN(test_ambient_open_fails);
	RUN(test_ambient_gone_writes);
	RUN(test_ambient_release);
	RUN(test_ambient_source_release);
	RUN(test_ambient_at_once_drops);
	RUN(test_ambient_cuts_unbroken);
	RUN(test_ambient_cuts_unbroken_upsampled);
	RUN(test_ambient_cuts_unbroken_upsampled_at_speed);
	RUN(test_ambient_queue_end_plays_on);
	RUN(test_ambient_cut_fades_music);
	RUN(test_ambient_regain);
	RUN(test_ambient_music_gain_alone);
	RUN(test_ambient_cut_falls_back_to_drop);
	RUN(test_engine_moves_splice);
	RUN(test_engine_splice_burst_and_pause);
	RUN(test_engine_splice_format_and_ambient);
	RUN(test_ambient_upsampled);
	RUN(test_ambient_upsampled_at_speed);
	RUN(test_ambient_burst_latest_wins);
	RUN(test_ambient_gain_below_level);
	RUN(test_ambient_survives_crossfade_speed_reopen);
	RUN(test_ambient_dsd_plays_pcm);
}
