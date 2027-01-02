#include "src/engine/engine.h"
#include "src/engine/engine_priv.h"

#include "src/core/fsutil.h"
#include "src/core/msgq.h"
#include "src/core/uigate.h"
#include "src/engine/pcm.h"
#include "src/engine/playqueue.h"
#include "src/engine/resample.h"
#include "src/engine/xfade.h"

#include <limits.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The engine thread's state machine:
 *
 *   STOPPED  no decoder. After the queue's end (drained) or CMD_STOP
 *            (dropped) the output stays open, idle, and is closed
 *            pause_close_ms later (pause_deadline), or at CMD_RELEASE, a
 *            restore or destroy, so that a play soon after (at the same
 *            format) writes to it without a close and an open; an error stop
 *            (error_stop) closes it at once. Blocks in msgq_pop_wait until that
 *            deadline, then with no
 *            timeout.
 *   PLAYING  a decoder is loaded. Each pass handles every queued command
 *            (msgq_pop, non-blocking), then decodes one chunk and blocks in
 *            the output's write.
 *   PAUSED   a decoder is loaded and the output has been dropped. Blocks in
 *            msgq_pop_wait until pause_close_ms after the pause (keep_open:
 *            the output's own, if it has one), closes the output at that
 *            deadline, then blocks with no timeout. Released
 *            (CMD_RELEASE, `released`): no decoder and the output closed, the
 *            place kept in pos and phase; a resume loads the track again
 *            there, as after a restore.
 *
 * While ambient is on (or fading out), STOPPED and PAUSED do not block: each
 * pass handles every queued command, as PLAYING does, then writes one chunk
 * of ambient alone (engine_ambient.c), and pause_deadline waits until it is
 * off. And what would drop the output (a pause, a resume after ambient alone,
 * a seek, a skip, a stop, a new queue) cuts it where it can (out_cut), so that
 * ambient plays on through it with no gap. With ambient off, a seek, a skip, a
 * jump or a new queue while PLAYING splices the new place onto what the output
 * holds where it can (out_move), and a burst of them makes one splice.
 *
 * A lost source (decoder_lost, decoder_open_ex's lost: a streamed track whose
 * network or helper went) is never a skip: a read or seek that finds it gone
 * releases as CMD_RELEASE would from PLAYING (source_gone), and an open that
 * does leaves the engine released on that track at the place asked
 * (lost_at_open), with no decoder ever opened for it: `unopened`, the place
 * kept in ms (pos at a rate of 1000) until a resume opens it.
 *
 * Commands that arrive together are handled as one batch, and the EV_TRACK
 * for whatever track the batch left loaded is sent once, after it, so a burst
 * of Next presses costs one event rather than one per press. While PLAYING it
 * waits until play_chunk has the output open for the track, so that it can
 * say whether the samples reach it unchanged (bit_perfect).
 *
 * Positions are in frames of the current track: `pos` is the next frame to be
 * written to the output and `dec_pos` the decoder's next frame. Pause and seek
 * only move `pos`; the decoder is re-seeked lazily, before the next read, when
 * the two differ.
 *
 * The DSP (dsp.h) runs in place on each decoded chunk, after the mono upmix
 * and before the resampler; a restart's lead-in goes through it too. Each load
 * sets it up at the track's rate with the latest settings. Its state (filter
 * history, an EQ fade) carries on across a gapless switch, and is reset
 * wherever the output is dropped or the resampler restarts, and at any other
 * load. A chunk the DSP was active for, and all upsampled output, is dithered
 * to the container actually opened (pcm_quantize; one rng for the engine's
 * life), and so is a source deeper than that container (32-bit into 24, 24-bit
 * into a 16-bit fallback); otherwise the decoded samples go out as they are.
 *
 * DSD (D6, D10, D12). A DSD track is loaded as DoP when CMD_SET_DOP is on (the
 * default) and its DSP chain is inactive, else as the decoder's PCM. DoP is
 * bit-perfect or nothing: its words never go through the DSP, dither or the
 * resampler, and its output is opened at its own format only (ensure_output).
 * A refusal, or a DSP change that makes the chain active, carries the track on
 * as PCM from the same point (dop_to_pcm); a change that makes it inactive
 * again waits for the next load. A refusal also loads later DSD tracks as PCM
 * until the output closes (dop_refused, out_close), so that their joins stay
 * gapless. The DSP of a DSD track is configured at its
 * PCM rate whatever it plays as, so that whether its chain is active is
 * decided as for the PCM it would be. The DoP markers are stamped on the way
 * out (write_dop).
 *
 * The output and upsampling are in engine_out.c, speed in engine_speed.c,
 * the crossfade in engine_xfade.c, the ambient sound in engine_ambient.c,
 * events in engine_events.c, and struct engine in engine_priv.h. */

/* Output frames a pass writes at a speed other than 1 (it reads this x speed
 * source frames): what a pause can overshoot and a command wait for. */
#define SPEED_PASS_FRAMES 1024
_Static_assert(SPEED_PASS_FRAMES * 3 <= CHUNK_FRAMES, "a pass at 3x must fit a chunk");
/* Consecutive tracks refused by the output before the engine gives up. */
#define MAX_OUTPUT_FAILURES 3
#define PREV_RESTART_MS 3000
/* load_current's place_ms for a resume: the place a released engine kept. */
#define PLACE_KEPT UINT64_MAX
/* The rate an unopened track's place is kept at: its frames are ms. */
#define UNOPENED_RATE 1000
/* Room for a burst of key presses; engine_cmd fails (drops) beyond it. */
#define CMD_CAPACITY 64
/* EV_POSITION never takes more than one slot (see emit). Beyond the capacity,
 * events are coalesced into the side store (see emit), never dropped, except
 * positions. */
#define EVENT_CAPACITY 256

static int64_t now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return msgq_timespec_ms(ts);
}

int64_t now_us(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

uint64_t frames_to_ms(uint64_t frames, uint32_t rate) {
	return rate ? frames * 1000 / rate : 0;
}

/* floor(ms * rate / 1000) without overflowing for any ms. */
static uint64_t ms_to_frames(uint64_t ms, uint32_t rate) {
	return ms / 1000 * rate + ms % 1000 * rate / 1000;
}

/* ceil(ms * rate / 1000): the first frame at or after ms, so that
 * frames_to_ms gives ms back exactly (for rates of 1000 Hz and up). */
static uint64_t ms_to_frames_ceil(uint64_t ms, uint32_t rate) {
	return ms / 1000 * rate + (ms % 1000 * rate + 999) / 1000;
}

static void free_paths(char **paths, size_t n) {
	if (!paths) return;
	for (size_t i = 0; i < n; i++) free(paths[i]);
	free(paths);
}

static void free_req(play_req_t *r) {
	if (!r) return;
	free_paths(r->paths, r->n);
	free(r->order);
	free(r);
}

/* --- decoder and track end ------------------------------------------------ */

/* Also forgets a released place: whatever closes the decoder moves on from
 * it (a load, a stop, the queue's end), except the release itself. And it
 * ends a fade: the loaded track it fades into is going. */
static void close_decoder(engine_t *e) {
	xfade_end(e);
	if (e->dec) decoder_close(e->dec);
	e->dec = NULL;
	e->track_event = false;
	e->released = false;
}

/* The output, if open, is idle (drained or dropped) and not PLAYING: it is
 * closed pause_close_ms from now (engine_main), the output's own if it has
 * one (Bluetooth's is 0), once ambient is off. */
void keep_open(engine_t *e) {
	uint32_t ms = e->out->ops->pause_close_ms ? e->out->ops->pause_close_ms(e->out) : e->cfg.pause_close_ms;
	e->pause_deadline = now_ms() + ms;
}

/* An error that stops the engine (the device, the output refusing three
 * tracks, a failed write): the STOPPED it sends still carries the track and
 * the position heard, taken before the output and the decoder go, so the
 * place can be saved and returned to. */
void error_stop(engine_t *e) {
	engine_event_t ev = make_event(e, EV_STATE);
	ev.ms = frames_to_ms(played_frames(e), e->afmt.rate);
	out_stop(e, false);
	close_decoder(e);
	e->ended = false;
	e->state = ENGINE_STOPPED;
	emit(e, &ev);
	amb_stop(e, "device gone");
}

/* played_out: the last track played to its end (EV_QUEUE_END.played_out).
 * The output is drained (drain) or cut (out_cut), and left open (keep_open).
 * While ambient plays, what a drain would play out plays on under it instead
 * (out_play_on), and EV_QUEUE_END comes as the last of the music is written,
 * not heard. */
static void queue_end(engine_t *e, bool drain, bool played_out) {
	if (drain && amb_active(e) && !e->out_req.dop)
		out_play_on(e);
	else if (drain)
		out_idle(e, true);
	else
		out_cut(e);
	keep_open(e);
	close_decoder(e);
	e->ended = true;
	e->state = ENGINE_STOPPED;
	engine_event_t ev = make_event(e, EV_QUEUE_END);
	ev.played_out = played_out;
	emit(e, &ev);
	emit_state(e);
}

/* Configures the DSP for the loaded track with s as nearly as it can take
 * them: at 1x below 8000 Hz (track_speed), and should it still refuse them
 * (a filter not stable at this rate, no memory for the speed stage) with the
 * EQ off, then at 1x as well, which it always takes. Each fallback is logged
 * (the low rate once per track). s itself is kept for the next track. */
static void configure_dsp(engine_t *e, const dsp_settings_t *s) {
	dsp_settings_t c = *s;
	uint32_t rate = e->afmt.dop ? e->pcm_rate : e->afmt.rate;
	c.speed_x100 = track_speed(e, s);
	if (c.speed_x100 != s->speed_x100 && !e->speed_noted) {
		fprintf(stderr, "engine: %s: %u Hz is below the 8000 Hz speed needs: playing at 1x\n", e->paths[e->index],
				(unsigned)rate);
		e->speed_noted = true;
	}
	if (!dsp_configure(e->dsp, rate, &c)) {
		fprintf(stderr, "engine: the DSP cannot take these settings at %u Hz: EQ off\n", (unsigned)rate);
		c.eq = dsp_eq_neutral();
		if (!dsp_configure(e->dsp, rate, &c) && c.speed_x100 != 100) {
			fprintf(stderr, "engine: the DSP cannot take speed %u%% at %u Hz: playing at 1x\n",
					(unsigned)c.speed_x100, (unsigned)rate);
			c.speed_x100 = 100;
			dsp_configure(e->dsp, rate, &c); /* no filter and no speed stage: it cannot refuse */
		}
	}
	if (e->speed != c.speed_x100) e->turned = true;
	e->speed = c.speed_x100;
}

/* The DSP's output at speed has no use at 1x. */
static void spare_dspbuf(engine_t *e) {
	if (e->speed != 100) return;
	free(e->dspbuf);
	e->dspbuf = NULL;
	e->dspcap = 0;
}

/* Gives the DSP the loaded track's ReplayGain tags; a file that cannot be
 * read leaves them unknown (NAN), as for an untagged one. */
static void read_gain(engine_t *e) {
	media_gain_t g;
	if (!decoder_gain(e->dec, &g)) tags_read_gain(e->paths[e->index], &g); /* (an MP4 gave them as it opened) */
	dsp_set_gain(e->dsp, &g);
	e->gain_read = true;
}

/* A DSP edit at 1x reaches a fading lane too, so that the fade goes on with
 * it: configured at its own rate (at 1x: a speed other than 1 ends the fade),
 * with the EQ off should it refuse them, as configure_dsp; its ReplayGain
 * tags read again, before, when the mode has changed (as read_gain, so that
 * the gain they bring ramps in with the settings). */
static void configure_lane(engine_t *e, const dsp_settings_t *s, bool rg_changed) {
	if (!e->lane.dec) return;
	dsp_settings_t c = *s;
	c.speed_x100 = 100;
	if (rg_changed && c.rg != RG_OFF) {
		media_gain_t g;
		if (!decoder_gain(e->lane.dec, &g)) tags_read_gain(e->paths[e->lane.index], &g);
		dsp_set_gain(e->lane.dsp, &g);
	}
	if (!dsp_configure(e->lane.dsp, e->lane.afmt.rate, &c)) {
		c.eq = dsp_eq_neutral();
		dsp_configure(e->lane.dsp, e->lane.afmt.rate, &c); /* no filter and no speed stage: it cannot refuse */
	}
}

/* Sets the DSP up for the track just loaded: at its rate with the latest
 * settings (configure_dsp), and its gain tags while ReplayGain is on. Its
 * state carries on into a gapless switch; any other load starts afresh. */
static void dsp_load(engine_t *e, bool gapless) {
	configure_dsp(e, &e->dsp_set);
	spare_dspbuf(e);
	e->gain_read = false;
	if (e->dsp_set.rg != RG_OFF)
		read_gain(e);
	else
		dsp_set_gain(e->dsp, NULL);
	if (!gapless) dsp_reset(e->dsp);
}

/* EV_ERROR "source gone", at the place (the position heard, or kept). */
static void emit_source_gone(engine_t *e) {
	engine_event_t ev = make_event(e, EV_ERROR);
	ev.ms = frames_to_ms(played_frames(e), e->afmt.rate);
	snprintf(ev.message, sizeof ev.message, "source gone");
	emit(e, &ev);
}

/* The source of the track at the index went as it opened: the engine stays
 * on it, PAUSED and released, the output closed (after playing out the end of
 * the track before it: `gapless`), and says so: EV_TRACK (duration unknown,
 * the output closed) unless place_ms is PLACE_KEPT (a resume: the track is
 * announced, and the place it kept stays), EV_STATE PAUSED, EV_ERROR "source
 * gone". Otherwise the place is place_ms, kept in ms until it opens. Neither
 * a skip nor counted in the streak. The EV_STATE is left out when a pause
 * has just sent it (pause_said: drop_at_heard's reload into an earlier
 * track's tail). */
static void lost_at_open(engine_t *e, uint64_t place_ms, bool gapless) {
	out_stop(e, gapless);
	e->state = ENGINE_PAUSED;
	e->released = true;
	e->ended = false;
	if (place_ms != PLACE_KEPT) {
		e->unopened = true;
		e->live = false;
		e->afmt = (audio_format_t){.rate = UNOPENED_RATE};
		e->dsd = false;
		e->pcm_rate = UNOPENED_RATE;
		set_point(e, (place_ms > UINT32_MAX ? UINT32_MAX : place_ms) * (uint64_t)e->factor);
		engine_event_t ev = make_event(e, EV_TRACK);
		ev.ms = frames_to_ms(e->pos, e->afmt.rate);
		e->sent_bp = false;
		e->sent_depth = 0;
		e->sent_gain = 0;
		e->sent_factor = 0;
		e->sent_dop = false;
		emit(e, &ev);
	}
	if (!e->pause_said) emit_state(e);
	emit_source_gone(e);
}

/* d, just opened (format *f), becomes the loaded track, the one at e->index:
 * load_current's, and a crossfade's incoming track (engine_xfade.c). Nothing
 * is closed here: the caller has closed the decoder before it, or moved it
 * to the fading lane. gapless as for load_current. */
void adopt_decoder(engine_t *e, decoder_t *d, const audio_format_t *f, bool gapless) {
	e->dec = d;
	e->unopened = false;
	e->live = decoder_live(d);
	e->afmt = *f;
	e->dsd = decoder_set_dsd_output(d, DSD_OUT_PCM, NULL); /* as it opens: a no-op */
	e->pcm_rate = f->rate;
	e->pos = e->dec_pos = 0;
	e->phase = 0;
	/* After a gapless switch (or a fade's start) the previous track's tail is
	 * still to come out of the resampler. */
	e->wpos = -held_units(e);
	e->produced = false;
	e->track_event = true;
	e->ended = false;
	e->next_position_ms = 0;
	e->speed_noted = false;
	e->src0 = 0;
	e->seg_at = 0;
	e->load++;
	e->xfade_tried = false;
	e->xfade_in = 0;
	dsp_load(e, gapless);
	/* Not while the output open refuses DoP (R8): each DSD track would close
	 * it to try again, and break the gapless join. */
	if (e->dsd && e->dop_on && !e->dop_refused && !dsp_active(e->dsp) && !amb_shapes(e))
		decoder_set_dsd_output(d, DSD_OUT_DOP, &e->afmt);
	/* At speed the stage (flushed at the last track's end) and the resampler
	 * run on into this one. */
	e->seg_live = gapless && e->seg_live && e->speed != 100;
}

static void halt(engine_t *e);

/* Loads the track at the queue's position. A track that fails to open sends
 * EV_ERROR and the next is tried; once every track in the queue has failed in
 * a row (each tried at most once per pass), or the queue runs out, the queue
 * ends. The output is left as it is, for gapless (`gapless`: the track that
 * ended is still playing out, so the DSP carries on). Returns true if a track
 * was loaded. The state is not changed, except to STOPPED at the queue's end,
 * and to PAUSED (released) when a track's source is gone at its open
 * (lost_at_open, at place_ms if it is the first tried, else at 0). A
 * CMD_STOP or a newer queue that came while a track failed to open
 * (engine_open_moot) ends it there, with no EV_ERROR for that track: the rest
 * of the queue is not tried. The engine is then STOPPED on it, which only a
 * CMD_STOP says (the new queue says its own state). */
/* The PCM rates a track may have: a header outside them is damaged (WAV and
 * AIFF take any 32-bit rate), and would have the converters and the output
 * set up for it. DSD reaches here as PCM at 176.4 kHz, or DoP at 176.4 or
 * 352.8. */
#define MIN_RATE 1000u
#define MAX_RATE 768000u
static bool load_current(engine_t *e, bool gapless, uint64_t place_ms) {
	close_decoder(e);
	bool first = true;
	while (e->pq.n) {
		size_t idx = pq_current(&e->pq);
		char err[96] = "";
		audio_format_t f;
		bool lost = false;
		e->index = (long)idx;
		decoder_t *d = decoder_open_ex(e->paths[idx], &f, &lost, err, sizeof err);
		if (!d && engine_open_moot(e)) {
			halt(e);
			e->unsaid = atomic_load(&e->stops) <= 0;
			if (!e->unsaid) emit_state(e); /* the command itself, still queued, stops again: its acknowledgement */
			return false;
		}
		if (!d && lost) {
			lost_at_open(e, first ? place_ms : 0, gapless);
			return false;
		}
		first = false;
		if (d && f.channels > MAX_CHANNELS) {
			decoder_close(d);
			d = NULL;
			snprintf(err, sizeof err, "unsupported: %u channels", (unsigned)f.channels);
		} else if (d && (f.channels == 0 || f.rate < MIN_RATE || f.rate > MAX_RATE)) {
			decoder_close(d);
			d = NULL;
			snprintf(err, sizeof err, "unsupported format (%u channels, %u Hz)", (unsigned)f.channels,
					 (unsigned)f.rate);
		}
		if (d) {
			adopt_decoder(e, d, &f, gapless);
			return true;
		}
		emit_error(e, (long)idx, "cannot open", err);
		if (++e->streak >= e->pq.n || pq_advance(&e->pq, true) < 0) break;
	}
	queue_end(e, true, false);
	return false;
}

/* The loaded track is about to be followed in the open output by the next
 * (a gapless switch, or a fade's start, where what it has written so far
 * ends): its tail may still be queued in the output, so remember where it
 * was, for a pause that lands in it (do_pause). */
void remember_past(engine_t *e) {
	if (!e->out_open || !e->produced) return;
	push_past(e, e->speed, e->pos);
}

/* The run being written, at `speed`, made from the source up to src_end, joins
 * past[] (none of it written: nothing does). */
void push_past(engine_t *e, uint16_t speed, uint64_t src_end) {
	/* All of it, in output frames, including the tail the resampler still
	 * holds. */
	const int64_t units = e->wpos + held_units(e), start = speed == 100 ? (int64_t)e->seg_at : 0;
	if (units <= start) return;
	if (e->npast == HISTORY) {
		memmove(e->past, e->past + 1, (HISTORY - 1) * sizeof *e->past);
		e->npast--;
	}
	e->past[e->npast++] = (past_t){.load = e->load, .qpos = e->pq.pos, .index = e->index,
								   .start = (uint64_t)start, .frames = (uint64_t)units, .speed = speed,
								   .src0 = e->src0, .src_end = src_end, .rate = e->afmt.rate};
}

/* The track ended (at_end: at its end; else on a read or seek error, or a
 * format the output refuses): move on as if it had played out. A track that
 * produced nothing counts towards the streak, so a queue of empty or broken
 * tracks under REPEAT_ALL/ONE cannot spin, and it moves on even under
 * REPEAT_ONE, like a skip, rather than retrying itself. */
static void track_ended(engine_t *e, bool at_end) {
	remember_past(e);
	if (!e->produced && ++e->streak >= e->pq.n) {
		queue_end(e, true, false);
		return;
	}
	if (pq_advance(&e->pq, !e->produced) < 0) {
		queue_end(e, true, at_end && e->produced);
		return;
	}
	load_current(e, true, 0);
}

static void maybe_position(engine_t *e) {
	if (!e->positions_on) return;
	/* Another speed is heard from here: said at once, as whoever follows the
	 * place by the clock runs at the last one said, and again at each pass until
	 * the event is taken (emit skips it while one is pending). */
	uint16_t speed = e->said_speed;
	if (e->turned) {
		speed = speed_heard(e);
		if (speed != e->said_speed)
			e->next_position_ms = 0;
		else if (run_heard(e))
			e->turned = false;
	}
	/* What has been heard is at most what has been written (played_frames, at
	 * speed 1), so until that reaches the next event no event can be due, and
	 * the output need not be asked what it still holds: a system call that
	 * every pass would otherwise make. */
	if (e->out_open && e->state == ENGINE_PLAYING && e->speed == 100 && e->wpos >= 0 &&
		frames_to_ms((uint64_t)e->wpos / (uint64_t)e->factor, e->afmt.rate) < e->next_position_ms)
		return;
	uint64_t ms = frames_to_ms(played_frames(e), e->afmt.rate);
	if (ms < e->next_position_ms) return;
	e->next_position_ms = ms + e->position_every;
	engine_event_t ev = make_event(e, EV_POSITION);
	ev.ms = ms;
	ev.duration_ms = frames_to_ms(e->afmt.total_frames, e->afmt.rate);
	ev.speed_x100 = speed;
	emit(e, &ev);
}

/* track_ended, once what the speed stage holds of the track is written. */
static void end_track(engine_t *e, bool at_end) {
	if (flush_speed(e)) track_ended(e, at_end);
}

/* The loaded DoP track goes on as PCM from the same point: the decoder is
 * switched, and pos and dec_pos, its frames, move with it, rounded down as
 * its own are (a DSD128 track has twice the DoP frames of its PCM ones). The
 * DSP is configured at the PCM rate already (configure_dsp). */
static void dop_to_pcm(engine_t *e) {
	uint32_t from = e->afmt.rate;
	decoder_set_dsd_output(e->dec, DSD_OUT_PCM, &e->afmt);
	set_point(e, e->pos * e->afmt.rate / from * (uint64_t)e->factor);
	e->dec_pos = e->dec_pos * e->afmt.rate / from;
}

/* `units` output frames into a track that played at `rate`, as a point in the
 * loaded track: the same, unless it has loaded at another rate (a DSD128
 * track reloaded as PCM after DoP, or the reverse). */
static uint64_t units_at(const engine_t *e, uint64_t units, uint32_t rate) {
	if (!rate || rate == e->afmt.rate) return units;
	uint64_t f = (uint64_t)e->factor;
	return units / f * e->afmt.rate / rate * f;
}

static void source_gone(engine_t *e);

/* A live track's point moves on to where its decoder has got to (play_chunk). */
static void live_point(engine_t *e) {
	if (e->live && e->dec_pos != e->pos) move_point(e, e->dec_pos * (uint64_t)e->factor);
}

/* Decodes one chunk and writes it, blocking in the output. Near the end of a
 * track the next may start fading in first (xfade_maybe_start), and while it
 * does, the fading track's chunk is mixed into each (xfade_mix_chunk). */
static void play_chunk(engine_t *e) {
	if (!e->dec) { /* not reachable: PLAYING always has a decoder */
		set_state(e, ENGINE_STOPPED);
		return;
	}
	xfade_maybe_start(e);
	bool speed = e->speed != 100;
	/* Restarting the resampler at pos takes the frames before it as lead-in:
	 * read them too when this track's format is the one an upsampling factor
	 * was found for. (Otherwise, should the output pick a factor after all,
	 * it starts from silence, as at a track's start.) Not at speed: a restart
	 * there starts from silence. */
	uint64_t from = e->pos;
	out_format_t need = output_format_for(&e->afmt);
	if (e->live) {
		/* It cannot go back: after a drop (a pause, CMD_REOPEN) it plays on from
		 * where the decoder has got to. What the output held is gone, as is
		 * the rest of a chunk a short write left. */
		live_point(e);
		from = e->pos;
	} else if (!speed && !e->rs_live && e->factor > 1 && out_format_equal(&need, &e->out_req)) {
		from -= e->pos < RESAMPLER_LOOKBEHIND ? e->pos : RESAMPLER_LOOKBEHIND;
	}
	if (e->dec_pos != from) {
		if (!decoder_seek(e->dec, from)) {
			if (decoder_lost(e->dec)) {
				source_gone(e);
				return;
			}
			flush_track_event(e);
			emit_error(e, e->index, "seek failed", NULL);
			end_track(e, false);
			return;
		}
		e->dec_pos = from;
	}
	long lead = (long)(e->pos - from);
	long want = speed ? SPEED_PASS_FRAMES * (long)e->speed / 100 : e->pass + lead;
	if (want > CHUNK_FRAMES) want = CHUNK_FRAMES;
	/* No further than where the next track is due to be looked at, so that a
	 * fade starts there to the frame and is exactly its length. */
	if (e->xfade_at) {
		uint64_t to = e->afmt.total_frames - e->xfade_at - e->pos; /* > 0: xfade_maybe_start */
		if (to < (uint64_t)(want - lead)) want = lead + (long)to;
	}
	long got = decoder_read(e->dec, e->buf, want);
	if (got < 0) {
		if (decoder_lost(e->dec)) {
			source_gone(e);
			return;
		}
		flush_track_event(e);
		emit_error(e, e->index, "read error", NULL);
		end_track(e, false);
		return;
	}
	if (got <= lead) { /* nothing from pos on */
		flush_track_event(e);
		end_track(e, true);
		return;
	}
	e->dec_pos += (uint64_t)got;
	out_open_t opened = ensure_output(e);
	if (opened == OUT_EFORMAT && e->afmt.dop) {
		/* DoP refused (no DOP_EN, no 24 bits, or a rate that would need
		 * upsampling): the track plays as PCM, with no EV_ERROR (D6). What
		 * was just read is read again as PCM, by the next pass. Later DSD
		 * tracks load as PCM until the output closes (R8). */
		fprintf(stderr, "engine: %s: DoP refused: playing as PCM\n", e->paths[e->index]);
		e->dop_refused = true;
		dop_to_pcm(e);
		return;
	}
	if (opened == OUT_OK)
		track_negotiated(e);
	else
		flush_track_event(e); /* bit_perfect false: nothing was opened */
	if (opened == OUT_EGONE) {
		/* The headset went while it opened: paused at the point heard. */
		e->out_gone = true;
		write_failed(e);
		return;
	}
	if (opened == OUT_EDEVICE) {
		/* The card cannot be opened at all: the next track would fail the
		 * same way. */
		emit_error(e, e->index, "cannot open the output device", NULL);
		error_stop(e);
		return;
	}
	if (opened == OUT_EFORMAT) {
		/* The card refuses this track's format (the 24-bit to 16-bit retry
		 * is done): report it and skip. */
		out_format_t f = output_format_for(&e->afmt);
		emit_error(e, e->index, f.container_bits == 24 ? "output refused 24-bit and 16-bit" : "output refused 16-bit",
				   NULL);
		if (++e->out_fails >= MAX_OUTPUT_FAILURES) {
			error_stop(e);
			return;
		}
		track_ended(e, false);
		return;
	}
	if (!speed && !e->live && e->factor > 1 && !e->rs_live && lead == 0 && e->pos > 0) {
		/* The factor was only found by this open (the output was closed with
		 * another format, or never opened, as after a restore), so no lead-in
		 * was read: read again from before pos (the next pass seeks back), so
		 * the resampler restarts as if never interrupted. Not a live track,
		 * which cannot go back for one: it starts from silence. */
		return;
	}
	int32_t *p = e->buf;
	if (e->afmt.channels == 1) {
		pcm_mono_to_stereo(e->buf, e->stereo, got);
		p = e->stereo;
	}
	if (speed) {
		if (!play_speed(e, p, got)) return;
		e->produced = true;
		e->streak = 0;
		e->out_fails = 0;
		maybe_position(e);
		return;
	}
	/* The whole chunk, any lead-in included (it is discarded after). Never
	 * DoP words (a DoP track whose chain turns active goes on as PCM:
	 * do_set_dsp). */
	bool active = !e->afmt.dop && dsp_active(e->dsp);
	if (active && dsp_process(e->dsp, p, got, p, got) != got) {
		emit_error(e, e->index, "DSP failed", NULL);
		error_stop(e);
		return;
	}
	/* A lead-in is read only after a drop, which ends a fade, and never into a
	 * track just faded into (from 0): should one meet a lane, the lane goes
	 * rather than be mixed out of step. */
	if (lead && e->lane.dec) xfade_end(e);
	bool faded = xfade_mix_chunk(e, p, got); /* never DoP: a fade needs PCM on both sides */
	bool ok;
	if (e->factor > 1) { /* never DoP: it opens at its own rate or not at all */
		ok = play_upsampled(e, p, got, lead); /* always dithered */
	} else {
		/* A lead-in read for a factor the output no longer needs is skipped. */
		p += lead * 2;
		got -= lead;
		/* Ambient is never on with DoP (dop_leave), and never mixed into it. */
		bool mixed = !e->afmt.dop && amb_mix_out(e, p, got);
		/* A source deeper than the container opened (32 bits into 24, 24 into a 16-bit fallback)
		 * loses its low bits to TPDF dither, not to truncation (EV_TRACK's depth_bits). */
		bool deeper = !e->afmt.dop && e->afmt.bits > e->out_bits;
		/* A mixed chunk is processed audio too: dithered to the container. */
		if (active || faded || mixed || deeper) pcm_quantize(p, got * 2, e->out_bits, &e->rng);
		long w = e->afmt.dop ? write_dop(e, p, got) : out_write(e, p, got);
		ok = w > 0;
		/* A short write leaves pos behind dec_pos; the next pass seeks back,
		 * and the DSP has seen what it reads again. A fade ends there: the
		 * lane has gone on by the whole chunk. */
		if (ok) e->pos += (uint64_t)(w < got ? w : got);
		if (ok && w < got) {
			dsp_reset(e->dsp);
			xfade_end(e);
		}
		e->wpos = (int64_t)e->pos;
	}
	if (!ok) {
		write_failed(e);
		return;
	}
	e->produced = true;
	e->streak = 0;
	e->out_fails = 0;
	maybe_position(e);
}

/* A user action starts the failure counts afresh. */
static void reset_failures(engine_t *e) {
	e->streak = 0;
	e->out_fails = 0;
}

/* --- commands ------------------------------------------------------------- */

/* Its EV_TRACK follows once the output is open (play_chunk). What the output
 * holds of ambient alone is cut first (amb_idle_end: a drop where it cannot
 * be cut), so the music follows the little a cut keeps of it. */
static void start_playing(engine_t *e) {
	amb_idle_end(e);
	set_state(e, ENGINE_PLAYING);
}

/* Drops the output and sets the play point to what has been heard (written
 * minus delay(); locate_heard). Right after a gapless switch the output may
 * still hold the end of an earlier track, and then the point is in that
 * track: it is reloaded there (its EV_TRACK follows). pausing: the engine is
 * PAUSED before that reload. cut: the output goes on open, so a cut may take
 * the drop's place (out_cut: the point is taken before it, and the music
 * then sounds on for the little the cut keeps and its fade). Returns true if
 * a track was (re)loaded. */
static bool drop_at_heard(engine_t *e, bool pausing, bool cut) {
	uint64_t point;
	uint16_t speed;
	const past_t *in = locate_heard(e, &point, &speed);
	past_t back = in ? *in : (past_t){0};
	if (!in) set_point(e, point);
	/* Either clears the history. */
	if (cut)
		out_cut(e);
	else
		out_drop(e);
	if (pausing) {
		keep_open(e);
		set_state(e, ENGINE_PAUSED);
	}
	if (!in || back.qpos >= e->pq.n) return false;
	e->pq.pos = back.qpos;
	uint64_t ms = frames_to_ms(point / (uint64_t)e->factor, back.rate);
	e->pause_said = pausing; /* a source gone there: one EV_STATE PAUSED */
	bool loaded = load_current(e, false, ms);
	e->pause_said = false;
	if (loaded && e->index == back.index && !e->live) set_point(e, units_at(e, point, back.rate));
	return true;
}

/* Ambient turned on (engine_ambient.c) with a DoP track loaded: it goes on as
 * PCM, as for a DSP change that makes its chain active (do_set_dsp), from the
 * point heard while PLAYING (what the output holds is dropped; a reload into
 * an earlier track loads that one as PCM already), else from the place. */
void dop_leave(engine_t *e) {
	if (e->state == ENGINE_PLAYING) {
		e->next_position_ms = 0;
		if (drop_at_heard(e, false, false)) return;
	}
	dop_to_pcm(e);
	dsp_reset(e->dsp);
}

/* A write failed while PLAYING. The device having gone (OUT_WRITE_GONE: a
 * headset switched off or out of range; OUT_EGONE at the open) pauses at the
 * point heard with the output closed, so that a resume opens it again, on
 * whatever device is then the target; EV_ERROR "output device gone" follows
 * the EV_STATE PAUSED. Any other failure stops (error_stop). */
void write_failed(engine_t *e) {
	if (!e->out_gone) {
		emit_error(e, e->index, "output write failed", NULL);
		error_stop(e);
		return;
	}
	e->out_gone = false;
	/* Paused in an earlier track's tail whose source is gone: that said it
	 * ("source gone", the output closed), and a resume opens both again. */
	if (drop_at_heard(e, true, false) && e->released) {
		amb_stop(e, "device gone");
		return;
	}
	if (e->out_open) out_close(e);
	emit_error(e, e->index, "output device gone", NULL);
	amb_stop(e, "device gone");
}

static void do_pause(engine_t *e) {
	if (e->state == ENGINE_PLAYING) drop_at_heard(e, true, true);
}

/* Frame f of the loaded track, no later than its end, where that is known for
 * certain. (Past the end of one whose length is an estimate, the next read
 * finds the end.) */
static uint64_t within_track(const engine_t *e, uint64_t f) {
	uint64_t end = e->afmt.total_estimated ? 0 : e->afmt.total_frames;
	return end && f > end ? end : f;
}

/* Sets the loaded track's play point to ms: the first frame at or after it,
 * so that its EV_TRACK gives ms back, clamped to its end as a seek is (a
 * resume then moves straight on to the next track). */
static void set_point_ms(engine_t *e, uint64_t ms) {
	/* Beyond any real track (49 days), and small enough not to overflow. */
	if (ms > UINT32_MAX) ms = UINT32_MAX;
	uint64_t f = within_track(e, ms_to_frames_ceil(ms, e->afmt.rate));
	set_point(e, f * (uint64_t)e->factor);
}

/* Released: the track is opened again and plays from the place kept, clamped
 * to its end as a restore's is; should it not open, the next plays from its
 * start (load_current), or the queue ends. Its source still gone, it stays
 * released there (lost_at_open). */
static void resume_released(engine_t *e) {
	long index = e->index;
	uint32_t rate = e->afmt.rate;
	bool in_ms = e->unopened; /* the place is ms: the track never opened */
	uint64_t place_ms = e->pos;
	uint64_t units = e->pos * (uint64_t)e->factor + e->phase;
	reset_failures(e);
	if (!load_current(e, false, PLACE_KEPT)) return; /* EV_QUEUE_END and STOPPED sent, or still lost */
	if (e->index == index && !e->live && in_ms) { /* (a live track opens at 0, whatever place was kept) */
		set_point_ms(e, place_ms);
	} else if (e->index == index && !e->live) {
		units = units_at(e, units, rate);
		uint64_t end = within_track(e, UINT64_MAX / (uint64_t)e->factor) * (uint64_t)e->factor;
		set_point(e, units > end ? end : units);
	}
	start_playing(e);
}

/* From PAUSED the output is reopened and the decoder re-seeked lazily by
 * play_chunk. From STOPPED the current track starts from the beginning. */
static void do_resume(engine_t *e) {
	if (e->state == ENGINE_PAUSED && e->released) {
		resume_released(e);
	} else if (e->state == ENGINE_PAUSED) {
		start_playing(e);
	} else if (e->state == ENGINE_STOPPED && e->pq.n) {
		reset_failures(e);
		if (load_current(e, false, 0)) start_playing(e);
	}
}

/* STOPPED, not said: the output is cut (out_cut) and left open (keep_open). */
static void halt(engine_t *e) {
	out_cut(e);
	keep_open(e);
	close_decoder(e);
	e->ended = false;
	e->state = ENGINE_STOPPED;
}

static void do_stop(engine_t *e) {
	halt(e);
	emit_state(e); /* always, as an acknowledgement */
}

/* While STOPPED, Next moves on and plays, but is ignored at the end of the
 * queue. While playing or paused, Next at the end of the queue ends it. A
 * paused engine stays paused on the new track. */
static void do_next(engine_t *e) {
	if (!e->pq.n) return;
	if (e->state == ENGINE_STOPPED) {
		if (pq_advance(&e->pq, true) < 0) return;
		reset_failures(e);
		if (load_current(e, false, 0)) start_playing(e);
		return;
	}
	if (pq_advance(&e->pq, true) < 0) {
		queue_end(e, false, false);
		return;
	}
	if (e->state == ENGINE_PLAYING) out_move(e, "next");
	reset_failures(e);
	load_current(e, false, 0);
}

/* More than 3 s played: restart the track; otherwise (or always, a swipe's) go back one. While
 * STOPPED it plays the previous track, except after the queue ran out, when
 * it restarts the last one (the queue is still positioned on it). */
static void do_prev(engine_t *e, bool always) {
	if (!e->pq.n) return;
	if (e->state == ENGINE_STOPPED) {
		if (!e->ended) pq_back(&e->pq);
		reset_failures(e);
		if (load_current(e, false, 0)) start_playing(e);
		return;
	}
	uint64_t played_ms = frames_to_ms(played_frames(e), e->afmt.rate);
	if (e->state == ENGINE_PLAYING) out_move(e, "prev");
	if (always || played_ms <= PREV_RESTART_MS) pq_back(&e->pq);
	reset_failures(e);
	load_current(e, false, 0);
}

/* PAUSED: the decoder is closed with the place kept (`released`), once the
 * track is announced. */
static void release_decoder(engine_t *e) {
	flush_track_event(e);
	close_decoder(e);
	e->released = true;
}

/* Released, it moves the place kept (the track's length is the one it had
 * then: the resume clamps again). */
static void do_seek(engine_t *e, uint64_t ms) {
	if (e->state == ENGINE_STOPPED || (!e->dec && !e->released) || e->live) return;
	uint64_t f = within_track(e, ms_to_frames(ms, e->afmt.rate));
	if (e->state == ENGINE_PLAYING) out_move(e, "seek");
	set_point(e, f * (uint64_t)e->factor);
	e->next_position_ms = 0;
}

/* Publishes the queue (engine_queue_copy) and the shuffle settings
 * (engine_shuffle_state), then sends the EV_QUEUE that stands for them. Its
 * seq is published first, so a reader that has taken it never gets an older
 * copy. */
static void publish_queue(engine_t *e) {
	playqueue_t copy;
	pq_copy(&copy, &e->pq); /* outside the lock: it allocates */
	pthread_mutex_lock(&e->queue_mu);
	e->sh_on = e->shuffle;
	if (e->shuffle && e->pq.n) e->sh_seed = e->pq.seed;
	e->sh_first = e->shuffle && e->pq.n ? e->pq.order[0] : 0;
	playqueue_t old = e->pub;
	e->pub = copy;
	e->pub_ok = copy.n == e->pq.n;
	e->pub_seq = ++e->queue_seq;
	pthread_mutex_unlock(&e->queue_mu);
	pq_free(&old);
	engine_event_t ev = make_event(e, EV_QUEUE);
	ev.seq = e->queue_seq;
	emit(e, &ev);
}

/* Restores without opening the output: the queue is rebuilt (the shuffled
 * order given, or else anchored at r->first, as pq_set_shuffle left it, then
 * positioned at the index), the track loaded and set to the position, and the
 * engine left PAUSED, so that a resume opens the output (finding the factor)
 * and plays from there. The position belongs to the track at the index only:
 * if that one cannot be opened, the next starts from 0 (set_point_ms). */
static void do_restore(engine_t *e, play_req_t *r) {
	out_stop(e, false);
	close_decoder(e);
	e->state = ENGINE_STOPPED; /* quietly: PAUSED or the queue's end follows */
	free_paths(e->paths, e->npaths);
	pq_free(&e->pq);
	e->paths = r->paths;
	e->npaths = r->n;
	size_t idx = r->start < r->n ? r->start : 0;
	if (r->repeat >= REPEAT_OFF && r->repeat <= REPEAT_ALL) e->repeat = (repeat_t)r->repeat;
	e->shuffle = r->shuffle;
	if (r->shuffle && r->order && pq_init_order(&e->pq, r->n, r->order, 0)) {
		e->pq.seed = r->seed; /* engine_shuffle_state's, as given */
	} else {
		pq_init(&e->pq, r->n, r->shuffle && r->first < r->n ? r->first : idx);
		if (e->shuffle) pq_set_shuffle(&e->pq, true, r->seed, SIZE_MAX);
	}
	pq_set_repeat(&e->pq, e->repeat);
	if (e->shuffle) {
		size_t at = pq_find(&e->pq, idx);
		if (at < e->pq.n) e->pq.pos = at;
	}
	uint64_t ms = r->position_ms;
	free(r->order);
	free(r);
	reset_failures(e);
	e->ended = false;
	if (!e->pq.n) {
		emit_state(e);
		return;
	}
	/* False: EV_QUEUE_END and STOPPED sent, or its source is gone and it is
	 * kept at the place, PAUSED (lost_at_open). */
	if (!load_current(e, false, pq_current(&e->pq) == idx ? ms : 0)) return;
	if (e->index == (long)idx && !e->live) set_point_ms(e, ms);
	e->state = ENGINE_PAUSED;
	flush_track_event(e);
	emit_state(e); /* always, as an acknowledgement */
}

static void do_play(engine_t *e, play_req_t *r) {
	if (r->restore) {
		do_restore(e, r);
		return;
	}
	if (e->state == ENGINE_PLAYING && r->n) out_move(e, "play");
	e->npast = 0;
	close_decoder(e);
	free_paths(e->paths, e->npaths);
	pq_free(&e->pq);
	e->paths = r->paths;
	e->npaths = r->n;
	pq_init(&e->pq, r->n, r->start);
	free(r->order);
	free(r);
	pq_set_repeat(&e->pq, e->repeat);
	if (e->shuffle) pq_set_shuffle(&e->pq, true, (uint32_t)now_ms(), SIZE_MAX);
	reset_failures(e);
	e->ended = false;
	if (!e->pq.n) { /* as CMD_STOP, but an EV_STATE only for a change */
		out_cut(e);
		keep_open(e);
		if (e->unsaid) emit_state(e);
		set_state(e, ENGINE_STOPPED);
		return;
	}
	if (load_current(e, false, 0)) start_playing(e);
}

/* Nothing audio-related stays open: from PLAYING it first pauses at the
 * point heard (quietly, so that the one EV_STATE is the release's; a reload
 * into an earlier track's tail sends its EV_TRACK before it), then the decoder
 * is closed with the place kept (`released`) and the output closed. Ambient
 * goes off before (its EV_AMBIENT first), unless source_only: it stays on, and
 * the idle loop opens the output again for it. The EV_STATE is always sent, as
 * an acknowledgement. */
static void do_release(engine_t *e, bool source_only) {
	if (!source_only) amb_stop(e, "released");
	if (e->state == ENGINE_PLAYING) {
		/* A reload into an earlier track's tail whose source is gone has
		 * released, closed the output and sent the one EV_STATE. */
		if (drop_at_heard(e, false, false) && e->released) return;
		if (e->state == ENGINE_PLAYING) e->state = ENGINE_PAUSED; /* else the reload ended the queue */
	}
	if (e->state == ENGINE_PAUSED && e->dec) release_decoder(e);
	out_stop(e, false);
	emit_state(e);
}

/* The loaded track's source went (decoder_lost) while PLAYING: released as
 * CMD_RELEASE would (paused at the point heard, the decoder and the output
 * closed, EV_STATE PAUSED), then EV_ERROR "source gone" with that place. A
 * resume opens it again there. Never a skip. */
static void source_gone(engine_t *e) {
	flush_track_event(e);
	drop_at_heard(e, false, false);
	/* A reload into an earlier track's tail that found its source gone too
	 * has said so, paused; one that ended the queue has stopped. */
	if (e->state != ENGINE_PLAYING) return;
	e->state = ENGINE_PAUSED;
	release_decoder(e);
	out_stop(e, false);
	emit_state(e);
	emit_source_gone(e);
}

/* The output's device has changed (CMD_REOPEN): PLAYING drops at the point
 * heard, as a pause would, and the next pass opens the output again there;
 * otherwise the output, idle, is just closed. */
static void do_reopen(engine_t *e) {
	if (e->state == ENGINE_PLAYING) drop_at_heard(e, false, false);
	if (e->out_open) out_close(e);
	e->dop_refused = false; /* another device, open or not: it may take DoP */
}

/* Plays queue position pos, from any state; out of range, nothing. A start
 * (ms) is the track's play point, as a restore's is (should it not open, the
 * next starts from 0). keep: a PAUSED engine stays paused; released, the
 * track is opened only to be announced and released again at the new place,
 * as a seek then moves it. */
static void do_jump(engine_t *e, size_t pos, uint64_t ms, bool keep) {
	if (pos >= e->pq.n) return;
	bool stay = keep && e->state == ENGINE_PAUSED, released = stay && e->released;
	if (e->state == ENGINE_PLAYING) out_move(e, "jump");
	pq_jump(&e->pq, pos);
	long idx = (long)pq_current(&e->pq);
	reset_failures(e);
	if (!load_current(e, false, ms)) return; /* EV_QUEUE_END and STOPPED sent, or lost there */
	if (ms && e->index == idx && !e->live) set_point_ms(e, ms);
	if (released)
		release_decoder(e);
	else if (!stay && e->state != ENGINE_PLAYING)
		start_playing(e);
}

/* Shuffle, move and remove: the playqueue.h call, answered by an EV_QUEUE
 * even when refused. The loaded track plays on; the queue positions of the
 * tracks in the output's history are stale, so they are forgotten (a pause in
 * the tail of an earlier track is then taken at this one's start), but not
 * the loaded track's own runs (speed_turn), which need none. The loaded
 * track is announced first if it is still to be (while PLAYING, as the output
 * then stands; track_negotiated corrects it once open), so the track last
 * announced is always in the queue an EV_QUEUE stands for: one just played out
 * can be removed now. */
static void edit_queue(engine_t *e, const engine_cmd_t *c) {
	bool changed = true;
	if (c->type == CMD_SET_SHUFFLE) {
		e->shuffle = c->value != 0;
		pq_set_shuffle(&e->pq, e->shuffle, c->ms ? (uint32_t)(c->ms ^ (c->ms >> 32)) : (uint32_t)now_ms(), c->pos);
	} else if (c->type == CMD_MOVE) {
		changed = c->value ? pq_move_next(&e->pq, c->pos) : pq_move(&e->pq, c->pos, c->to);
	} else if (c->type == CMD_CLEAR) {
		changed = pq_clear(&e->pq);
	} else {
		changed = c->value ? pq_remove_tracks(&e->pq, c->pos, c->n) : pq_remove(&e->pq, c->pos);
	}
	if (changed) {
		int own = 0;
		for (int i = 0; i < e->npast; i++)
			if (e->past[i].load == e->load) e->past[own++] = e->past[i];
		e->npast = own;
	}
	flush_track_event(e);
	publish_queue(e);
}

/* CMD_INSERT: r's paths (taken over) join the track list, numbered from
 * c->to, and enter the order behind what Play next has lined up (Play next:
 * c->value; pq_insert_next), or at c->pos, moved to just after the current
 * position when at or before it (engine.h). Answered as edit_queue's edits
 * are. The output's history keeps its tracks: the positions at or after the
 * insert move along with it. */
static void do_insert(engine_t *e, const engine_cmd_t *c, play_req_t *r) {
	size_t at = c->pos < e->pq.n ? c->pos : e->pq.n;
	if (e->pq.n && at <= e->pq.pos) at = e->pq.pos + 1;
	if (c->value) at = pq_next_pos(&e->pq);
	size_t n = r ? r->n : 0;
	bool ok = n && c->to == e->npaths && n <= SIZE_MAX / sizeof *e->paths - e->npaths;
	char **paths = ok ? realloc(e->paths, (e->npaths + n) * sizeof *e->paths) : NULL;
	if (paths) e->paths = paths; /* only larger than it needs, should the insert fail */
	if (paths && (c->value ? pq_insert_next(&e->pq, e->npaths, n) : pq_insert(&e->pq, e->npaths, n, at))) {
		memcpy(e->paths + e->npaths, r->paths, n * sizeof *r->paths);
		e->npaths += n;
		free(r->paths); /* the strings are the engine's now */
		free(r);
		r = NULL;
		for (int i = 0; i < e->npast; i++)
			if (e->past[i].qpos >= at) e->past[i].qpos += n;
	}
	free_req(r); /* refused: nothing changed */
	flush_track_event(e);
	publish_queue(e);
}

/* CMD_REPATH: r's two paths (owned), the old prefix and the new. Each track path at or under the old one is
 * rewritten (the loaded track's too: its open file plays on, and a reopen finds it at the new place). One that
 * cannot be (out of memory) keeps its old path, and is logged. */
static void do_repath(engine_t *e, play_req_t *r) {
	if (r && r->n == 2) {
		size_t ol = strlen(r->paths[0]), nl = strlen(r->paths[1]);
		for (size_t i = 0; i < e->npaths; i++) {
			const char *s = e->paths[i];
			if (strncmp(s, r->paths[0], ol) != 0 || (s[ol] != '\0' && s[ol] != '/')) continue; /* no allocation */
			size_t cap = strlen(s) - ol + nl + 1;
			char *p = malloc(cap);
			if (p && fs_repath(e->paths[i], r->paths[0], r->paths[1], p, cap)) {
				free(e->paths[i]);
				e->paths[i] = p;
			} else {
				if (!p) fprintf(stderr, "engine: out of memory to repath %s\n", e->paths[i]);
				free(p);
			}
		}
	}
	free_req(r);
}

/* New settings: for the loaded track from its next chunk (an EQ change
 * fades and a gain change ramps, dsp.h), else from the next load; the DSP
 * takes them as nearly as it can (configure_dsp), and they are kept as given
 * for later tracks. So does a change of the speed the track plays at while
 * PLAYING (speed_turn): what the output holds plays out at the old speed and
 * the new one follows on from it, with nothing dropped or played twice. One
 * during a fade, of a DoP track or within a restart's lead-in restarts at the
 * point heard instead, as a pause would, with the output left open. So does a
 * change that makes the chain of a DoP track active (D10): it goes on as PCM
 * (dop_to_pcm), with the chain applied, from the point heard (or the place,
 * paused). At 1x a fade goes on, its lane given the settings too
 * (configure_lane); any other speed ends it (the speed stage is one stream). */
static void do_set_dsp(engine_t *e, const dsp_settings_t *s) {
	bool rg_changed = s->rg != e->dsp_set.rg;
	e->dsp_set = *s;
	if (!e->dec) return;
	const uint16_t was = e->speed, want = track_speed(e, s);
	const bool change = e->state == ENGINE_PLAYING && want != was;
	const bool follow = change && !e->lane.dec && !e->afmt.dop && e->skip == 0;
	bool restart = change && !follow;
	if (want != 100) xfade_end(e);
	if (change) e->next_position_ms = 0;
	long held = 0; /* what the stage holds: speed_turn writes it */
	if (follow) {
		live_point(e);
		held = release_speed(e);
		if (held < 0) return; /* stopped */
	}
	if (restart) {
		/* A reload has set the DSP up with the new settings. */
		if (drop_at_heard(e, false, true)) return;
	}
	/* ReplayGain turned on: the tags first, while it is still off for the
	 * DSP (they change nothing yet), so that the gain they bring ramps in
	 * with the settings (dsp_set_gain would install it at once). */
	if (s->rg != RG_OFF && !e->gain_read) read_gain(e);
	configure_dsp(e, s);
	/* (A write that failed has stopped or paused the engine: the DSP was reset.) */
	const bool on = !follow || e->speed == was || speed_turn(e, was, held);
	spare_dspbuf(e);
	if (!on) return;
	configure_lane(e, s, rg_changed);
	if (e->afmt.dop && dsp_active(e->dsp)) {
		if (e->state == ENGINE_PLAYING && !restart) {
			e->next_position_ms = 0;
			/* A reload (into an earlier track) loads it as PCM: the chain is active. */
			if (drop_at_heard(e, false, false)) return;
		}
		dop_to_pcm(e);
		restart = true;
	}
	if (restart || e->state != ENGINE_PLAYING) dsp_reset(e->dsp); /* nothing to fade from */
}

/* r: CMD_INSERT's or CMD_REPATH's paths, owned (engine_cmd made them). */
static void handle_cmd(engine_t *e, const engine_cmd_t *c, play_req_t *r) {
	switch (c->type) {
	case CMD_PAUSE: do_pause(e); break;
	case CMD_RESUME: do_resume(e); break;
	case CMD_TOGGLE:
		if (e->state == ENGINE_PLAYING)
			do_pause(e);
		else
			do_resume(e);
		break;
	case CMD_NEXT: do_next(e); break;
	case CMD_PREV: do_prev(e, c->value != 0); break;
	case CMD_SEEK: do_seek(e, c->ms); break;
	case CMD_STOP:
		atomic_fetch_sub(&e->stops, 1);
		do_stop(e);
		break;
	case CMD_RELEASE: do_release(e, c->value != 0); break;
	case CMD_REOPEN: do_reopen(e); break;
	case CMD_SET_SHUFFLE:
	case CMD_MOVE:
	case CMD_REMOVE:
	case CMD_CLEAR: edit_queue(e, c); break;
	case CMD_INSERT: do_insert(e, c, r); break;
	case CMD_REPATH: do_repath(e, r); break;
	case CMD_JUMP: do_jump(e, c->pos, c->ms, c->value != 0); break;
	case CMD_SET_REPEAT:
		if (c->value >= REPEAT_OFF && c->value <= REPEAT_ALL) {
			e->repeat = (repeat_t)c->value;
			pq_set_repeat(&e->pq, e->repeat);
		}
		break;
	case CMD_POSITION_EVENTS:
		e->positions_on = c->value != 0;
		e->position_every = c->ms ? c->ms : e->cfg.position_event_ms;
		e->next_position_ms = 0;
		break;
	case CMD_SET_DOP: e->dop_on = c->value != 0; break;
	case CMD_SET_CROSSFADE:
		e->xfade_ms = c->ms > XFADE_MAX_MS ? XFADE_MAX_MS : (uint32_t)c->ms;
		fprintf(stderr, "engine: crossfade %u ms\n", (unsigned)e->xfade_ms);
		break;
	}
}

static void handle_item(engine_t *e, item_t *it) {
	e->item_at = it->at;
	if (it->kind == ITEM_CMD) {
		if (it->move_seq) e->move_seq = it->move_seq;
		handle_cmd(e, &it->cmd, it->play);
	} else if (it->kind == ITEM_PLAY) {
		atomic_fetch_add(&e->gen, 1);
		do_play(e, it->play);
		publish_queue(e); /* on every path, after the request's own events */
	} else if (it->kind == ITEM_DSP) {
		/* The newest settings posted: any after this marker's own joined it. */
		pthread_mutex_lock(&e->dsp_mu);
		dsp_settings_t s = e->dsp_mail;
		e->dsp_posted = false;
		pthread_mutex_unlock(&e->dsp_mu);
		do_set_dsp(e, &s);
	} else if (it->kind == ITEM_AMBIENT) {
		/* The same for ambient. */
		pthread_mutex_lock(&e->amb_mu);
		engine_ambient_t a = e->amb_mail;
		e->amb_posted = false;
		pthread_mutex_unlock(&e->amb_mu);
		amb_apply(e, &a);
	}
}

/* Handles `first` and everything else already queued. */
static void handle_batch(engine_t *e, item_t *first) {
	item_t it;
	handle_item(e, first);
	while (!atomic_load(&e->quit) && msgq_pop(e->cmdq, &it)) handle_item(e, &it);
}

static void *engine_main(void *arg) {
	engine_t *e = arg;
	item_t it;
	while (!atomic_load(&e->quit)) {
		if (e->state != ENGINE_PLAYING) {
			engine_pace_end(e);
			flush_track_event(e); /* else play_chunk sends it */
			e->move = NULL; /* paused or stopped before its first frame */
		}
		if (e->state == ENGINE_PLAYING) {
			if (msgq_pop(e->cmdq, &it)) {
				handle_batch(e, &it);
			} else {
				engine_pace(e);
				/* It may have waited for the UI's frame: a command that came meanwhile goes first. */
				if (e->paced && msgq_pop(e->cmdq, &it)) {
					handle_batch(e, &it);
					amb_settle(e);
					continue;
				}
				if (uigate_logging) {
					e->pass_noted = false;
					clock_gettime(CLOCK_MONOTONIC, &e->pass_t0);
					clock_gettime(CLOCK_THREAD_CPUTIME_ID, &e->pass_c0);
				}
				play_chunk(e);
			}
			amb_settle(e);
			continue;
		}
		if (amb_active(e)) { /* ambient alone: written between commands, as while PLAYING */
			if (msgq_pop(e->cmdq, &it))
				handle_batch(e, &it);
			else
				amb_idle_chunk(e);
			amb_settle(e);
			continue;
		}
		int timeout = -1;
		if (e->out_open) { /* idle: paused, or stopped by CMD_STOP or the queue's end */
			int64_t left = msgq_ms_left(e->pause_deadline, now_ms());
			if (left == 0) {
				out_close(e); /* already drained or dropped */
				continue;
			}
			timeout = left > INT_MAX ? INT_MAX : (int)left;
		}
		if (msgq_pop_wait(e->cmdq, &it, timeout)) handle_batch(e, &it);
	}
	close_decoder(e); /* and any fade (xfade_end) */
	amb_free(e);
	out_stop(e, false);
	resampler_destroy(e->rs);
	e->rs = NULL;
	free_paths(e->paths, e->npaths);
	e->paths = NULL;
	pq_free(&e->pq);
	return NULL;
}

/* --- public API ----------------------------------------------------------- */

engine_t *engine_create(output_t *out, const engine_config_t *cfg) {
	if (!out) return NULL;
	engine_t *e = calloc(1, sizeof *e);
	if (!e) return NULL;
	e->out = out;
	e->cfg = cfg ? *cfg : (engine_config_t){.pause_close_ms = 5000, .position_event_ms = 1000};
	e->cmdq = msgq_create(sizeof(item_t), CMD_CAPACITY);
	e->evq = msgq_create(sizeof(engine_event_t), EVENT_CAPACITY);
	atomic_init(&e->quit, false);
	atomic_init(&e->stops, 0);
	atomic_init(&e->posted, 0);
	atomic_init(&e->gen, 0);
	atomic_init(&e->position_queued, false);
	pthread_mutex_init(&e->held_mu, NULL);
	pthread_mutex_init(&e->queue_mu, NULL);
	pthread_mutex_init(&e->dsp_mu, NULL);
	pthread_mutex_init(&e->amb_mu, NULL);
	pq_init(&e->pub, 0, 0);
	e->pub_ok = true;
	e->position_every = e->cfg.position_event_ms;
	e->pass = e->cfg.pass_frames ? (long)e->cfg.pass_frames : CHUNK_FRAMES;
	if (e->pass < 256) e->pass = 256;
	if (e->pass > CHUNK_FRAMES) e->pass = CHUNK_FRAMES;
	const char *no_pace = getenv("R1_NO_PACE");
	e->pace_off = no_pace && !strcmp(no_pace, "1");
	e->state = ENGINE_STOPPED;
	e->repeat = REPEAT_OFF;
	e->index = -1;
	e->factor = 1;
	e->dsp = dsp_create();
	e->dsp_set = dsp_settings_neutral();
	e->speed = e->said_speed = 100;
	e->rng = 1;
	e->dop_on = true;
	/* dspbuf and rsbuf are allocated lazily only when speed != 1 or upsampling is active. */
	pq_init(&e->pq, 0, 0);
	if (!e->cmdq || !e->evq || !e->dsp ||
		pthread_create(&e->thread, NULL, engine_main, e) != 0) {
		dsp_destroy(e->dsp);
		msgq_destroy(e->cmdq);
		msgq_destroy(e->evq);
		pthread_mutex_destroy(&e->held_mu);
		pthread_mutex_destroy(&e->queue_mu);
		pthread_mutex_destroy(&e->dsp_mu);
		pthread_mutex_destroy(&e->amb_mu);
		free(e);
		return NULL;
	}
	return e;
}

void engine_destroy(engine_t *e) {
	if (!e) return;
	atomic_store(&e->quit, true);
	/* Wakes an idle thread. If the queue is full the push fails, but then the
	 * thread is not idle: it sees `quit` after its next command. */
	item_t q = {.kind = ITEM_QUIT};
	msgq_push(e->cmdq, &q);
	pthread_join(e->thread, NULL);
	item_t it;
	while (msgq_pop(e->cmdq, &it)) free_req(it.play); /* a play's, or CMD_INSERT's paths */
	msgq_destroy(e->cmdq);
	msgq_destroy(e->evq);
	pthread_mutex_destroy(&e->held_mu);
	pthread_mutex_destroy(&e->queue_mu);
	pthread_mutex_destroy(&e->dsp_mu);
	pthread_mutex_destroy(&e->amb_mu);
	pq_free(&e->pub);
	dsp_destroy(e->dsp);
	dsp_destroy(e->dsp_spare);
	dsp_destroy(e->lane.dsp); /* NULL: the thread ended any fade (close_decoder) */
	free(e->dspbuf);
	free(e->rsbuf);
	free(e);
}

/* A request with copies of the paths, or NULL if memory runs out. */
static play_req_t *new_req(const char *const *paths, size_t n, size_t start) {
	play_req_t *r = calloc(1, sizeof *r);
	if (!r) return NULL;
	r->start = start;
	if (n) {
		r->paths = calloc(n, sizeof *r->paths);
		if (!r->paths) {
			free(r);
			return NULL;
		}
		r->n = n;
		for (size_t i = 0; i < n; i++) {
			r->paths[i] = strdup(paths[i] ? paths[i] : "");
			if (!r->paths[i]) {
				free_req(r);
				return NULL;
			}
		}
	}
	return r;
}

/* Queues r (in order with commands), or frees it if the queue is full. */
static bool post_req(engine_t *e, play_req_t *r) {
	item_t it = {.kind = ITEM_PLAY, .play = r, .at = now_us()};
	if (!msgq_push(e->cmdq, &it)) {
		free_req(r);
		return false;
	}
	atomic_fetch_add(&e->posted, 1); /* (the engine thread may have taken it already: gen is then ahead a moment) */
	return true;
}

bool engine_event_stale(engine_t *e, const engine_event_t *ev) {
	return ev->gen != atomic_load(&e->posted);
}

uint64_t engine_move_seq(engine_t *e) {
	return e->move_posted;
}

bool engine_event_dead(engine_t *e, const engine_event_t *ev) {
	bool of_queue = ev->type == EV_TRACK || ev->type == EV_POSITION || ev->type == EV_ERROR || ev->type == EV_QUEUE_END;
	return of_queue && engine_event_stale(e, ev);
}

bool engine_open_moot(engine_t *e) {
	return atomic_load(&e->stops) > 0 || atomic_load(&e->posted) > atomic_load(&e->gen);
}

bool engine_play(engine_t *e, const char *const *paths, size_t n, size_t start) {
	play_req_t *r = new_req(paths, n, start);
	return r && post_req(e, r);
}

bool engine_restore(engine_t *e, const char *const *paths, size_t n, size_t index, uint64_t position_ms,
					bool shuffle, uint32_t seed, size_t shuffle_first, const size_t *order, int repeat) {
	play_req_t *r = new_req(paths, n, index);
	if (!r) return false;
	if (shuffle && order && n) { /* checked on the engine thread (pq_init_order) */
		r->order = malloc(n * sizeof *r->order);
		if (!r->order) {
			free_req(r);
			return false;
		}
		memcpy(r->order, order, n * sizeof *r->order);
	}
	r->restore = true;
	r->position_ms = position_ms;
	r->shuffle = shuffle;
	r->seed = seed;
	r->first = shuffle_first;
	r->repeat = repeat;
	return post_req(e, r);
}

uint32_t engine_shuffle_seed(engine_t *e) {
	pthread_mutex_lock(&e->queue_mu);
	uint32_t seed = e->sh_seed;
	pthread_mutex_unlock(&e->queue_mu);
	return seed;
}

bool engine_shuffle_state(engine_t *e, uint32_t *seed, size_t *first) {
	pthread_mutex_lock(&e->queue_mu);
	bool on = e->sh_on;
	if (seed) *seed = e->sh_seed;
	if (first) *first = e->sh_first;
	pthread_mutex_unlock(&e->queue_mu);
	return on;
}

bool engine_queue_copy(engine_t *e, playqueue_t *out, uint64_t *seq) {
	pthread_mutex_lock(&e->queue_mu);
	pq_copy(out, &e->pub);
	bool ok = e->pub_ok && out->n == e->pub.n;
	if (seq) *seq = e->pub_seq;
	pthread_mutex_unlock(&e->queue_mu);
	if (!ok) pq_free(out);
	return ok;
}

/* Latest wins: the settings go in dsp_mail, and a marker is queued only when
 * none is waiting, so a burst of edits costs one queue slot and one
 * configuration. The push is made under dsp_mu, so a marker never goes out
 * with the flag unset, and a refused one leaves nothing changed. */
bool engine_set_dsp(engine_t *e, const dsp_settings_t *s) {
	if (!s || !dsp_settings_valid(s)) return false;
	bool ok = true;
	pthread_mutex_lock(&e->dsp_mu);
	if (!e->dsp_posted) {
		item_t it = {.kind = ITEM_DSP};
		ok = e->dsp_posted = msgq_push(e->cmdq, &it);
	}
	if (ok) e->dsp_mail = *s;
	pthread_mutex_unlock(&e->dsp_mu);
	return ok;
}

/* Latest wins, as engine_set_dsp. */
bool engine_set_ambient(engine_t *e, const engine_ambient_t *a) {
	if (!a || (int)a->kind < AMB_OFF || a->kind > AMB_FILE) return false;
	bool ok = true;
	pthread_mutex_lock(&e->amb_mu);
	if (!e->amb_posted) {
		item_t it = {.kind = ITEM_AMBIENT};
		ok = e->amb_posted = msgq_push(e->cmdq, &it);
	}
	if (ok) {
		e->amb_mail = *a;
		e->amb_mail.path[sizeof e->amb_mail.path - 1] = '\0';
	}
	pthread_mutex_unlock(&e->amb_mu);
	return ok;
}

/* CMD_INSERT's and CMD_REPATH's paths go as a request beside the command
 * (it.play), copied here: the caller's are not the engine thread's to read. */
bool engine_cmd(engine_t *e, const engine_cmd_t *c) {
	if ((int)c->type < CMD_PAUSE || c->type > CMD_SET_CROSSFADE) return false;
	item_t it = {.kind = ITEM_CMD, .cmd = *c, .at = now_us()};
	it.cmd.paths = NULL;
	if (c->type == CMD_INSERT && !(it.play = new_req(c->paths, c->paths ? c->n : 0, 0))) return false;
	if (c->type == CMD_REPATH && (!c->paths || c->n != 2 || !c->paths[0] || !c->paths[1] ||
								  !(it.play = new_req(c->paths, 2, 0))))
		return false;
	if (c->type == CMD_STOP) atomic_fetch_add(&e->stops, 1); /* before the push: the engine thread may take it at once */
	bool move = c->type == CMD_NEXT || c->type == CMD_PREV || c->type == CMD_JUMP;
	if (move) it.move_seq = e->move_posted + 1;
	if (msgq_push(e->cmdq, &it)) {
		if (move) e->move_posted = it.move_seq;
		return true;
	}
	if (c->type == CMD_STOP) atomic_fetch_sub(&e->stops, 1);
	free_req(it.play);
	return false;
}

int engine_event_fd(engine_t *e) {
	return msgq_fd(e->evq);
}

bool engine_poll_event(engine_t *e, engine_event_t *ev) {
	if (msgq_pop(e->evq, ev)) {
		if (ev->type == EV_POSITION) atomic_store(&e->position_queued, false);
		return true;
	}
	pthread_mutex_lock(&e->held_mu);
	bool got = take_held(e, ev);
	pthread_mutex_unlock(&e->held_mu);
	return got;
}
