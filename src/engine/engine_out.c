#include "src/engine/engine_priv.h"

#include "src/core/uigate.h"
#include "src/engine/pcm.h"
#include "src/engine/resample.h"

#include <sched.h>
#include <sys/resource.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <time.h>

/* The engine's output (struct engine: engine_priv.h): opening it for the
 * loaded track, writing to it through the resampler, dropping and closing it.
 *
 * Upsampling. A rate the output refuses is played at the smallest multiple
 * (x2, 3, 4, 6) it accepts, through a resampler (resample.h); `factor` is 1 on
 * the bit-perfect path. The resampler holds back the output of the last
 * RESAMPLER_LOOKAHEAD frames fed, so while upsampling `pos` is the next frame
 * to feed it (always dec_pos), and what reached the output is counted in
 * `wpos`, in units of 1/factor frame (output frames). A pause can land inside
 * a source frame: `phase` keeps the output frames of frame `pos` already
 * heard. The resampler is restarted at `pos` after anything that drops the
 * output: it is fed the RESAMPLER_LOOKBEHIND frames before `pos` first (their
 * output, and `phase` frames more, discarded as `skip`), so the output carries
 * on exactly as if never interrupted. At a gapless switch to a track of the
 * same format it carries on as is, holding the previous track's tail, so the
 * new track's `wpos` starts negative. On the bit-perfect path wpos == pos. */

/* Moves the play point to `units` output frames into the current track. */
void set_point(engine_t *e, uint64_t units) {
	e->pos = units / (uint64_t)e->factor;
	e->phase = (uint32_t)(units % (uint64_t)e->factor);
	e->wpos = (int64_t)units;
}

/* Output frames the resampler holds that will still be written: the tail of
 * the stream fed so far, less what the restart's lead-in will discard. */
int64_t held_units(const engine_t *e) {
	if (!e->rs_live) return 0;
	return (int64_t)resampler_pending(e->rs) * e->factor - (int64_t)e->skip;
}

/* Pacing against the UI (one core): a thread that wakes preempts the running one at once, so each
 * period's write would land in the middle of a UI frame. With the output's queue well filled the
 * engine runs SCHED_BATCH, which does not preempt on waking: its pass waits for the UI to sleep
 * (the pan's vsync wait, the main loop's poll) or for the next tick. At PACE_NICE it also gives the
 * core back the moment the UI wakes (a pass still running at the refresh otherwise holds the UI's
 * next frame back), and it still gets several times the CPU it needs. Under PACE_LOW_MS of queued
 * audio, and while nothing is queued (an open, the amp's timed wake), it runs as a normal thread.
 * Called before each pass while playing. */
#define PACE_LOW_MS 150
#define PACE_HIGH_MS 250
#define PACE_GATE_MS 30
#define PACE_NICE 10
#define PACE_SCHED_BATCH 3 /* <sched.h> names it only with _GNU_SOURCE */
static void pace_set(engine_t *e, int want) {
	struct sched_param none = {.sched_priority = 0};
	if (sched_setscheduler(0, want ? PACE_SCHED_BATCH : SCHED_OTHER, &none) == 0) e->paced = want;
	setpriority(PRIO_PROCESS, 0, e->paced ? PACE_NICE : 0); /* 0: this thread (Linux) */
}

/* Before anything timed: the amp's way down and up (a drain, a drop, a close, an open) must not wait
 * for the UI. The next pass paces again once the queue has filled. */
void engine_pace_end(engine_t *e) {
	if (e->paced) pace_set(e, 0);
}

void engine_pace(engine_t *e) {
	if (e->pace_off) return;
	long q = e->out_open && e->out->ops->queued ? e->out->ops->queued(e->out) : 0;
	/* The output's frames: at the upsampled rate when the DAC refuses the track's. */
	int64_t rate = (int64_t)(e->out_req.rate ? e->out_req.rate : 44100) * (e->factor > 1 ? e->factor : 1);
	long ms = q > 0 ? (long)((int64_t)q * 1000 / rate) : 0;
	int want = e->paced;
	if (ms < PACE_LOW_MS) want = 0;
	else if (ms >= PACE_HIGH_MS) want = 1;
	if (want != e->paced) pace_set(e, want);
	/* With time in hand the pass waits for the UI's frame to end (its vsync wait), at most
	 * PACE_GATE_MS: a long page build only delays it. */
	if (e->paced) uigate_wait(PACE_GATE_MS);
}

static double ts_ms(const struct timespec *t) { return t->tv_sec * 1e3 + t->tv_nsec / 1e6; }

/* The line for a seek or a skip once its first frames (w of them) are in the output: the time from the
 * command's post to when the first is heard, by what the output says is queued ahead of it (on the
 * wired output at most a period more than it is). */
static void log_move(engine_t *e, long w) {
	long ahead = (e->out->ops->latency ? e->out->ops->latency(e->out) : e->out->ops->delay(e->out)) - w;
	uint32_t rate = e->out_req.rate * (uint32_t)e->factor;
	int64_t ms = (now_us() - e->move_at) / 1000;
	if (ahead > 0 && rate) ms += (int64_t)ahead * 1000 / rate;
	fprintf(stderr, "engine: %s heard in %lld ms (%s)\n", e->move, (long long)ms, e->move_fast ? "fast" : "slow");
	e->move = NULL;
}

/* The output's write, noting for write_failed whether a failure was the
 * device going away (OUT_WRITE_GONE), and for ambient's record what went. */

long out_write(engine_t *e, const int32_t *p, long n) {
	if (uigate_logging && !e->pass_noted) { /* the frame log's note of the pass's work, up to its first write (which may wait for room) */
		struct timespec t1, c1;
		clock_gettime(CLOCK_MONOTONIC, &t1);
		clock_gettime(CLOCK_THREAD_CPUTIME_ID, &c1);
		uigate_note(ts_ms(&e->pass_t0), ts_ms(&t1), ts_ms(&c1) - ts_ms(&e->pass_c0));
		e->pass_noted = true;
	}
	long w = e->out->ops->write(e->out, p, n);
	if (w <= 0) e->out_gone = w == OUT_WRITE_GONE;
	else amb_written(e, w < n ? w : n);
	if (w > 0 && e->move) log_move(e, w < n ? w : n);
	return w;
}

/* DoP (D12): n stereo frames of the decoder's DoP words (marker byte 0),
 * stamped in place with the markers and written as they are. The marker
 * alternates 0x05, 0xFA over the whole stream the DAC sees: frame k since the
 * output's open or last drop or drain (dop_frames) has 0x05 when k is even.
 * It runs on across a gapless switch, so a track of an odd length cannot
 * repeat a marker, which would take the DAC out of DoP for a moment. Returns
 * what out_write does. */
long write_dop(engine_t *e, int32_t *p, long n) {
	for (long i = 0; i < n; i++) {
		uint32_t m = (uint32_t)((e->dop_frames + (uint64_t)i) & 1 ? 0xFA : 0x05) << 24;
		p[2 * i] = (int32_t)((uint32_t)p[2 * i] | m);
		p[2 * i + 1] = (int32_t)((uint32_t)p[2 * i + 1] | m);
	}
	long w = out_write(e, p, n);
	if (w > 0) e->dop_frames += (uint64_t)(w < n ? w : n);
	return w;
}

/* Writes n frames of resampler output, with ambient mixed in and dithered to
 * the container opened, after discarding what is left of the lead-in. Returns
 * the frames the output did not take (0 normally; more after a short write),
 * or -1 if the write failed. */
static long write_upsampled(engine_t *e, int32_t *p, long n) {
	uint64_t s = e->skip < (uint64_t)n ? e->skip : (uint64_t)n;
	e->skip -= s;
	p += s * 2;
	n -= (long)s;
	if (n == 0) return 0;
	amb_mix_out(e, p, n);
	pcm_quantize(p, n * 2, e->out_bits, &e->rng);
	long w = out_write(e, p, n);
	if (w <= 0) return -1;
	if (w > n) w = n;
	e->wpos += w;
	return n - w;
}

/* Nothing written so far is pending any more, and what follows is not a
 * continuation: the DSP starts afresh, and a fade ends (out_idle and a cut). */
static void out_anew(engine_t *e) {
	xfade_end(e);
	e->npast = 0;
	e->dop_frames = 0; /* the stream starts again from here */
	e->amb.idle_written = 0;
	e->rs_live = false;
	e->skip = 0;
	e->seg_live = false;
	e->unwritten = 0;
	dsp_reset(e->dsp);
}

/* Plays out (drain) what the output holds, and with it the resampler's
 * held-back tail (as if silence followed, dithered to the container open), or
 * discards it; the output stays open (out_anew; out_drop and out_stop come
 * here). */
void out_idle(engine_t *e, bool drain) {
	engine_pace_end(e);
	if (e->out_open && drain && e->rs_live) {
		long n = resampler_flush(e->rs, e->rsbuf, CHUNK_FRAMES * e->factor);
		if (n > 0) write_upsampled(e, e->rsbuf, n); /* a failure here is the drain's too */
	}
	out_anew(e);
	amb_forget(e);
	if (!e->out_open) return;
	if (drain)
		e->out->ops->drain(e->out);
	else
		e->out->ops->drop(e->out);
}

/* Discards what the output holds (out_idle), leaving it open. */
void out_drop(engine_t *e) {
	out_idle(e, false);
}

/* The drain's place at the end of the queue while ambient plays: the
 * resampler's tail is written, ambient mixed in, and what the output holds
 * plays on with ambient following it, where a drain would stop the stream
 * under ambient (on the R1 the amp goes down and up again behind silence).
 * The record still describes what the output holds. */
void out_play_on(engine_t *e) {
	if (e->out_open && e->rs_live) {
		long n = resampler_flush(e->rs, e->rsbuf, CHUNK_FRAMES * e->factor);
		if (n > 0) write_upsampled(e, e->rsbuf, n); /* a failure shows at the next write */
	}
	out_anew(e);
}

/* out_drop, but while ambient plays, a cut where the output can make one
 * (engine_ambient.c): it keeps a little of what it holds and pulls the rest
 * back, so that ambient goes on with no gap. The engine is left as out_drop
 * leaves it, but for what the output still holds. */
void out_cut(engine_t *e) {
	engine_pace_end(e);
	if (amb_cut(e))
		out_anew(e);
	else
		out_drop(e);
}

/* out_cut for a move to another point of the music that plays on from there (a
 * seek, a skip, a jump, a new queue), while PLAYING: with ambient off, an
 * output that can splice what follows onto what it holds does (output.h), so
 * that the stream is not stopped (on the R1 the amp stays on). The engine is
 * left as out_drop leaves it. Should the next track need another format, or
 * none open, the output is closed or dropped then. what: for the log. */
void out_move(engine_t *e, const char *what) {
	e->move = NULL; /* the cut's own writes are not its first frames */
	bool fast = false;
	if (e->out_open && !amb_active(e) && e->out->ops->splice) {
		engine_pace_end(e);
		fast = e->out->ops->splice(e->out);
	}
	if (fast) {
		out_anew(e);
		amb_forget(e);
	} else {
		out_cut(e);
	}
	e->move = what;
	e->move_at = e->item_at;
	e->move_fast = fast;
}

/* Closes the output, which is open (out_open, or just opened by
 * ensure_output). A refusal of DoP is forgotten with it: the next open may be
 * on another device (CMD_REOPEN), or the same one may now take it. */
void out_close(engine_t *e) {
	engine_pace_end(e);
	xfade_end(e); /* not reachable: out_idle has ended it */
	e->out->ops->close(e->out);
	e->out_open = false;
	e->move_fast = false; /* a move to another format */
	e->dop_refused = false;
	e->amb.idle_written = 0;
	amb_forget(e);
}

/* out_idle, then closes the output. */
void out_stop(engine_t *e, bool drain) {
	out_idle(e, drain);
	if (e->out_open) out_close(e);
}

/* Opens *f, retrying a refused 24-bit format once as 16-bit (*f then says
 * so). */
static out_open_t open_output(engine_t *e, out_format_t *f) {
	out_open_t r = e->out->ops->open(e->out, f);
	if (r == OUT_EFORMAT && f->container_bits == 24) {
		f->container_bits = 16;
		r = e->out->ops->open(e->out, f);
	}
	return r;
}

/* Has a resampler and output buffer of this factor ready (stereo: it runs after the mono
 * upmix). */
static bool ensure_resampler(engine_t *e, int factor) {
	long need = (long)CHUNK_FRAMES * factor;
	if (!e->rs || resampler_factor(e->rs) != factor) {
		resampler_destroy(e->rs);
		e->rs = resampler_create(factor, 2);
		if (!e->rs) return false;
	}
	if (e->rscap < need) {
		int32_t *b = realloc(e->rsbuf, (size_t)need * 2 * sizeof *b);
		if (!b) return false;
		e->rsbuf = b;
		e->rscap = need;
	}
	return true;
}

static void drop_resampler(engine_t *e) {
	resampler_destroy(e->rs);
	e->rs = NULL;
	free(e->rsbuf);
	e->rsbuf = NULL;
	e->rscap = 0;
}

/* Opens the output for the loaded track unless it is already open for the
 * same format (gapless; the same format always gets the same factor). A
 * refused 24-bit format is retried once as 16-bit; a refused rate r is then
 * tried at r x 2, 3, 4 and 6 (each with the same retry), and the first that
 * opens is upsampled to. DoP is opened at its own format or not at all: no
 * 16-bit retry, no upsampling (OUT_EFORMAT: the caller plays the track as
 * PCM). On failure the output is closed and the result says whether the
 * format (OUT_EFORMAT: skip the track) or the device (OUT_EDEVICE: stop) is
 * at fault. */
out_open_t ensure_output(engine_t *e) {
	out_format_t need = output_format_for(&e->afmt);
	out_open_t r = ensure_output_for(e, &need);
	if (r == OUT_OK) e->amb.own = false; /* open for the track */
	return r;
}

/* ensure_output for the format *need_p: the loaded track's, or ambient's own
 * (engine_ambient.c). */
out_open_t ensure_output_for(engine_t *e, const out_format_t *need_p) {
	static const int factors[] = {2, 3, 4, 6};
	out_format_t need = *need_p;
	if (e->out_open && out_format_equal(&need, &e->out_req)) return OUT_OK;
	engine_pace_end(e);
	out_stop(e, true);
	int factor = 1;
	out_format_t f = need;
	out_open_t r = need.dop ? e->out->ops->open(e->out, &f) : open_output(e, &f);
	for (size_t i = 0; r == OUT_EFORMAT && !need.dop && i < sizeof factors / sizeof *factors && need.rate <= UINT32_MAX / 6;
		 i++) {
		f = need;
		factor = factors[i];
		f.rate = need.rate * (uint32_t)factor;
		r = open_output(e, &f);
	}
	if (r != OUT_OK) return r;
	if (factor > 1) {
		if (!ensure_resampler(e, factor)) {
			out_close(e);
			return OUT_EDEVICE;
		}
	} else {
		drop_resampler(e);
	}
	e->out_open = true;
	e->out_req = need;
	e->out_bits = f.container_bits;
	if (factor != e->factor) {
		e->factor = factor;
		e->wpos = (int64_t)e->pos * factor;
	}
	return OUT_OK;
}

/* Feeds a decoded chunk (stereo; its first `lead` frames precede `pos`) to
 * the resampler, restarting it at `pos` if it is not live, and writes its
 * output. Returns false if the write failed. */
bool play_upsampled(engine_t *e, const int32_t *p, long got, long lead) {
	if (!e->rs_live) {
		uint32_t phase = e->phase < (uint32_t)e->factor ? e->phase : 0;
		resampler_reset(e->rs);
		e->skip = (uint64_t)lead * (uint64_t)e->factor + phase;
		e->wpos = (int64_t)(e->pos * (uint64_t)e->factor + phase);
		e->phase = 0;
		e->rs_live = true;
	}
	long n = resampler_process(e->rs, p, got, e->rsbuf, CHUNK_FRAMES * e->factor);
	e->pos = e->dec_pos;
	long left = write_upsampled(e, e->rsbuf, n);
	if (left < 0) return false;
	if (left > 0) {
		/* A short write: restart from what was written (pos moves behind
		 * dec_pos, so the next pass seeks back, and the DSP has seen what it
		 * reads again). A fade ends there, as at 1x (play_chunk). */
		e->rs_live = false;
		e->skip = 0;
		dsp_reset(e->dsp);
		xfade_end(e);
		set_point(e, e->wpos > 0 ? (uint64_t)e->wpos : 0);
	}
	return true;
}
