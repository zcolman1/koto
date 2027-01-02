#include "src/engine/engine_priv.h"

#include "src/engine/pcm.h"
#include "src/engine/xfade.h"

#include <stdatomic.h>
#include <stdio.h>

/* The crossfade (struct engine: engine_priv.h; when a change may fade and the
 * equal-power mix: xfade.h).
 *
 * Lanes. Normally one decoder and one DSP play. Each pass while a track nears
 * its end, xfade_maybe_start asks xfade.h, with what is known before opening
 * anything (the setting, speed, repeat, the folders, DSD, the lengths), how
 * long a fade into the next track (pq_peek) would be: F. play_chunk reads no
 * further than F frames before the end (xfade_at), so the look comes there
 * to the frame. The look opens the next track (on the engine thread, as a
 * gapless load does) and asks again with it known (its rate, channels, DSD,
 * length); the fade also needs the output to go on as it is, open at a format
 * both tracks need (a reopen would cut it). If it fades, the loaded track's
 * decoder and DSP move to the fading lane for the F frames it has left, and
 * the next becomes the loaded track as at a gapless switch (pq advanced, the
 * frames before go to past, EV_TRACK when its first chunk is written,
 * positions from its 0), with the spare DSP set up for it afresh. Each pass
 * then mixes the lane's chunk, through its own DSP, into the loaded track's
 * (xfade_mix_chunk), after that one's DSP and before the dither and the
 * resampler. The lane closes once it has played its frames, or ends early (its
 * length was an estimate) or fails: the loaded track goes on alone at full
 * gain.
 *
 * Each track has one look (xfade_tried): a next track that fails to open, or
 * may not fade, is left to the usual load at the end, which reports it. But a
 * next track too short for the fade the first look found (F is at most half
 * of each) is looked at once more, its own F before the end (xfade_in), so the
 * fade is that long.
 *
 * The lane's DSP is the one the loaded track had, so its state runs on into
 * the fade; the spare (made at the first fade, kept) takes the incoming
 * track, and the lane's becomes the spare when the fade ends (xfade_end). A
 * DSP edit at 1x reaches it too (do_set_dsp), and the fade goes on.
 *
 * Anything else ends a fade at once: whatever drops or closes the output
 * (out_idle, out_close: pause, seek, stop, a new queue, release, reopen, a
 * refusal, a write failure), closes the loaded decoder (close_decoder: next,
 * prev, jump, the loaded track's own end), a short write, or a speed other
 * than 1. The loaded track, the incoming one since the fade's first frame,
 * then goes on from its own place at full gain. Queue edits leave it alone:
 * they touch only the tracks after the loaded one. The fade's own start
 * calls none of these: the outgoing decoder is moved, not closed, and the
 * output stays open at the format both tracks need. */

/* The first look's question about a fade from the loaded track into the
 * track at index next (f NULL), or the second's, with that track open (its
 * format f, and whether it is DSD). */
static xfade_ask_t ask(const engine_t *e, size_t next, const audio_format_t *f, bool in_dsd) {
	xfade_ask_t a = {.setting_ms = e->xfade_ms,
					 .speed_x100 = e->speed,
					 .repeat_one = e->repeat == REPEAT_ONE,
					 .shuffle = e->shuffle,
					 .out_path = e->paths[e->index],
					 .in_path = e->paths[next],
					 .out_dsd = e->dsd,
					 .out_rate = e->afmt.rate,
					 .out_channels = e->afmt.channels == 1 ? 2 : e->afmt.channels,
					 .out_frames = e->afmt.total_frames};
	if (f) {
		a.in_dsd = in_dsd;
		a.in_rate = f->rate;
		a.in_channels = f->channels == 1 ? 2 : f->channels;
		a.in_frames = f->total_frames;
	}
	return a;
}

/* The fade starts: the loaded track (n frames from its end) becomes the
 * fading lane, and d (the track at index next, format f) the loaded track.
 * False, with nothing changed (d still the caller's), should the queue not
 * move on to next after all. */
static bool start(engine_t *e, decoder_t *d, const audio_format_t *f, size_t next, uint64_t n) {
	/* Not reachable: pq_peek said it would. pq_advance moves only pos (a
	 * wrap also forgets what Play next lined up), so putting it back undoes it; the queue moves on below, after past has
	 * taken the outgoing track's own position. */
	size_t at = e->pq.pos;
	if (pq_advance(&e->pq, false) != (long)next) {
		e->pq.pos = at;
		return false;
	}
	size_t to = e->pq.pos;
	e->pq.pos = at;
	flush_track_event(e); /* not reachable: announced at its first chunk */
	remember_past(e);     /* what it wrote before the fade */
	/* Moved, not closed: closing the loaded decoder ends a fade (close_decoder). */
	e->lane.dec = e->dec;
	e->lane.dsp = e->dsp;
	e->lane.afmt = e->afmt;
	e->lane.index = e->index;
	e->lane.k = 0;
	e->lane.n = n;
	e->dec = NULL;
	e->dsp = e->dsp_spare;
	e->dsp_spare = NULL;
	e->pq.pos = to;
	e->index = (long)next;
	/* A fresh DSP state (not gapless); the output stays open. */
	adopt_decoder(e, d, f, false);
	return true;
}

/* The spare DSP, made at the first fade: false (logged once) if there is no
 * memory for it, and then no fade. */
static bool have_spare(engine_t *e) {
	static atomic_bool said;
	if (e->dsp_spare || (e->dsp_spare = dsp_create())) return true;
	if (!atomic_exchange(&said, true)) fprintf(stderr, "engine: no memory for a second DSP: no crossfade\n");
	return false;
}

void xfade_maybe_start(engine_t *e) {
	e->xfade_at = 0;
	/* An estimated end is none to fade by: the fade could cut the sound. */
	uint64_t total = e->afmt.total_estimated ? 0 : e->afmt.total_frames;
	if (!e->xfade_ms || e->xfade_tried || e->lane.dec || e->speed != 100 || !total) return;
	long peek = pq_peek(&e->pq);
	if (peek < 0) return; /* the queue's end: a track inserted after it may still come */
	size_t next = (size_t)peek;
	/* A shorter fade found for another track: a queue edit has changed the
	 * next since. */
	if (e->xfade_in && e->xfade_in_for != peek) e->xfade_in = 0;
	xfade_ask_t a = ask(e, next, NULL, false);
	uint64_t f = xfade_frames(&a);
	if (e->xfade_in && e->xfade_in < f) f = e->xfade_in;
	if (!f) return;
	uint64_t left = e->pos < total ? total - e->pos : 0;
	if (left > f) {
		e->xfade_at = f;
		return;
	}
	/* Not yet: a seek into the last seconds is re-seeked first (the lane must
	 * read from pos), and the output must be open for this track, so that
	 * nothing reopens it under the fade. Too little left for a fade worth
	 * having (XFADE_MIN_MS, as xfade.h), none. */
	out_format_t need = output_format_for(&e->afmt);
	if (e->dec_pos != e->pos || !e->out_open || !out_format_equal(&need, &e->out_req) ||
		left < (uint64_t)XFADE_MIN_MS * e->afmt.rate / 1000)
		return;
	bool again = e->xfade_in != 0;
	e->xfade_tried = true;
	e->xfade_in = 0;
	if (!have_spare(e)) return;
	/* Quietly: should it not open, the usual load at the end reports it. */
	audio_format_t in;
	bool lost = false;
	char err[96];
	decoder_t *d = decoder_open_ex(e->paths[next], &in, &lost, err, sizeof err);
	if (!d) return;
	bool in_dsd = decoder_set_dsd_output(d, DSD_OUT_PCM, NULL); /* as it opens: a no-op */
	out_format_t in_need = output_format_for(&in);
	if (in.rate && in.channels && in.channels <= MAX_CHANNELS && out_format_equal(&in_need, &e->out_req)) {
		a = ask(e, next, &in, in_dsd);
		f = xfade_frames(&a);
		if (f >= left) {
			if (start(e, d, &in, next, left)) return;
		} else if (f && !again) {
			/* Shorter than what is left (the next track is short): looked
			 * at again its own F before the end, once. */
			e->xfade_tried = false;
			e->xfade_in = f;
			e->xfade_in_for = peek;
		}
	}
	decoder_close(d);
}

bool xfade_mix_chunk(engine_t *e, int32_t *p, long n) {
	if (!e->lane.dec) return false;
	uint64_t rest = e->lane.n - e->lane.k;
	long want = (uint64_t)n < rest ? n : (long)rest;
	int ch = e->lane.afmt.channels;
	long got = 0;
	/* Whole: a short read would put a gap in the fading track. */
	while (got < want) {
		long r = decoder_read(e->lane.dec, e->lane.buf + got * ch, want - got);
		if (r <= 0) break;
		got += r;
	}
	/* Short of its length (an estimate), or a read error: it ends here, with
	 * no error (it had played but for its last seconds). */
	bool ended = got < want;
	if (got) {
		int32_t *q = e->lane.buf;
		if (ch == 1) {
			pcm_mono_to_stereo(e->lane.buf, e->lane.stereo, got);
			q = e->lane.stereo;
		}
		if (dsp_active(e->lane.dsp) && dsp_process(e->lane.dsp, q, got, q, got) != got) {
			fprintf(stderr, "engine: the fading track's DSP failed: the fade ends\n");
			xfade_end(e);
			return false;
		}
		/* Only the frames it gave: past them (its last chunk, or its early
		 * end) the loaded track is alone, at full gain, as it is. */
		xfade_mix(p, q, got, e->lane.k, e->lane.n);
		e->lane.k += (uint64_t)got;
	}
	if (ended || e->lane.k >= e->lane.n) xfade_end(e);
	return got > 0;
}

void xfade_end(engine_t *e) {
	if (!e->lane.dec) return;
	decoder_close(e->lane.dec);
	dsp_reset(e->lane.dsp);
	if (e->dsp_spare)
		dsp_destroy(e->lane.dsp); /* not reachable: the spare is the incoming track's while the lane plays */
	else
		e->dsp_spare = e->lane.dsp;
	e->lane.dec = NULL;
	e->lane.dsp = NULL;
	e->lane.afmt = (audio_format_t){0};
	e->lane.index = 0;
	e->lane.k = e->lane.n = 0;
}
