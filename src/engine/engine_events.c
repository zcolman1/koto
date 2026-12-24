#include "src/engine/engine_priv.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

/* The engine's events (struct engine: engine_priv.h).
 *
 * Events go to a bounded queue and never block the engine. When it is full,
 * state, track, queue-end, queue, ambient and error events wait in a small
 * side store instead, one slot per type (the latest of each; errors are
 * counted), and engine_poll_event hands them out in order once the queue is
 * empty. */

engine_event_t make_event(engine_t *e, engine_event_type_t type) {
	engine_event_t ev;
	memset(&ev, 0, sizeof ev);
	ev.type = type;
	ev.index = e->index;
	ev.gen = atomic_load(&e->gen);
	return ev;
}

static int held_kind(engine_event_type_t t) {
	switch (t) {
	case EV_STATE: return HELD_STATE;
	case EV_TRACK: return HELD_TRACK;
	case EV_QUEUE_END: return HELD_QUEUE_END;
	case EV_QUEUE: return HELD_QUEUE;
	case EV_AMBIENT: return HELD_AMBIENT;
	case EV_GAINS: return HELD_GAINS;
	default: return HELD_ERROR;
	}
}

/* Never blocks (held_mu and the queue's lock are only held for a copy).
 *
 * At most one EV_POSITION is queued at a time: if the UI has not taken the
 * last one, a new one is skipped, so positions never crowd out other events.
 * Positions are also skipped when the queue is full.
 *
 * Any other event that does not fit, or arrives while earlier ones are held
 * (to keep the order), is held: the latest event of each type, with errors
 * counted. engine_poll_event hands held events out, oldest first, once the
 * queue is empty. The queue is full whenever the first event is held, so its
 * fd is readable, and a reader that drains until engine_poll_event returns
 * false always reaches them. */
void emit(engine_t *e, engine_event_t *ev) {
	ev->state = e->state;
	pthread_mutex_lock(&e->held_mu);
	if (ev->type == EV_POSITION) {
		if (e->nheld == 0 && !atomic_exchange(&e->position_queued, true) && !msgq_push(e->evq, ev))
			atomic_store(&e->position_queued, false);
	} else if (e->nheld > 0 || !msgq_push(e->evq, ev)) {
		held_t *h = &e->held[held_kind(ev->type)];
		if (!h->set) {
			h->set = true;
			h->count = 0;
			e->nheld++;
		}
		h->count++;
		h->seq = e->held_seq++;
		h->ev = *ev;
	}
	pthread_mutex_unlock(&e->held_mu);
}

/* Takes the oldest held event. Called with held_mu held. */
bool take_held(engine_t *e, engine_event_t *ev) {
	held_t *h = NULL;
	for (int k = 0; k < HELD_KINDS; k++)
		if (e->held[k].set && (!h || e->held[k].seq < h->seq)) h = &e->held[k];
	if (!h) return false;
	*ev = h->ev;
	if (h == &e->held[HELD_ERROR] && h->count > 1) {
		ev->index = -1;
		ev->ms = h->count;
		char last[sizeof ev->message];
		memcpy(last, h->ev.message, sizeof last);
		snprintf(ev->message, sizeof ev->message, "%" PRIu64 " tracks could not be played (last: %.80s)", h->count,
				 last);
	}
	h->set = false;
	e->nheld--;
	return true;
}

/* About the loaded track, it carries the position heard when it failed. */
void emit_error(engine_t *e, long index, const char *what, const char *detail) {
	engine_event_t ev = make_event(e, EV_ERROR);
	ev.index = index;
	if (e->dec && index == e->index) ev.ms = frames_to_ms(played_frames(e), e->afmt.rate);
	snprintf(ev.message, sizeof ev.message, "%s%s%s", what, detail && *detail ? ": " : "",
			 detail ? detail : "");
	emit(e, &ev);
}

/* Carries the position (a released engine's is the place kept), so that a
 * paused or stopped state can be saved from it alone. */
void emit_state(engine_t *e) {
	e->unsaid = false;
	engine_event_t ev = make_event(e, EV_STATE);
	if (e->dec || e->released) ev.ms = frames_to_ms(played_frames(e), e->afmt.rate);
	ev.opening = e->state == ENGINE_PLAYING && e->track_event;
	emit(e, &ev);
}

void set_state(engine_t *e, engine_state_t s) {
	if (e->state == s) return;
	e->state = s;
	emit_state(e);
}

/* Whether nothing but the word length can change the loaded track's samples: the DSP is the
 * identity, ambient is off and the output is open (negotiated) at the track's own format, with
 * no upsampling. False while the output is closed: not known yet. */
static bool plain(const engine_t *e) {
	out_format_t need = output_format_for(&e->afmt);
	return !dsp_active(e->dsp) && !amb_shapes(e) && e->out_open && out_format_equal(&need, &e->out_req) &&
		   e->factor == 1;
}

/* Whether the loaded track's samples reach the output unchanged: plain, and the container opened
 * holds the source's every bit (no 16-bit fallback, no 32-bit source cut to 24). */
static bool bit_perfect(const engine_t *e) {
	return plain(e) && e->out_bits == output_format_for(&e->afmt).container_bits && e->afmt.bits <= e->out_bits;
}

/* EV_TRACK's depth_bits: the container a plain track deeper than it is dithered down to
 * (play_chunk), else 0. */
static uint8_t depth_bits(const engine_t *e) {
	return plain(e) && !e->afmt.dop && e->afmt.bits > e->out_bits ? e->out_bits : 0;
}

/* The upsampling factor the loaded track plays at: 0 while the output is not
 * open for its format (not known yet). */
static uint8_t track_factor(const engine_t *e) {
	out_format_t need = output_format_for(&e->afmt);
	return e->out_open && out_format_equal(&need, &e->out_req) ? (uint8_t)e->factor : 0;
}

/* EV_TRACK for the loaded track, at `frames`. */
static void send_track_event(engine_t *e, uint64_t frames) {
	engine_event_t ev = make_event(e, EV_TRACK);
	ev.ms = frames_to_ms(frames, e->afmt.rate);
	ev.duration_ms = frames_to_ms(e->afmt.total_frames, e->afmt.rate);
	ev.format = output_format_for(&e->afmt);
	ev.bit_perfect = bit_perfect(e);
	ev.depth_bits = depth_bits(e);
	ev.gain_db = ev.bit_perfect ? 0 : dsp_gain_db(e->dsp);
	ev.factor = track_factor(e);
	ev.dsd = e->dsd;
	e->track_event = false;
	e->sent_bp = ev.bit_perfect;
	e->sent_depth = ev.depth_bits;
	e->sent_gain = ev.gain_db;
	e->sent_factor = ev.factor;
	e->sent_dop = ev.format.dop;
	emit(e, &ev);
}

void flush_track_event(engine_t *e) {
	if (e->track_event && e->dec) send_track_event(e, e->pos);
}

/* The output is open for the loaded track: announce the track, or announce
 * it again (at the position heard) if bit_perfect, depth_bits, gain_db, the factor or
 * DoP has changed since it was (after a restore, a DSP change, a DoP track
 * gone over to PCM, or an announcement made before the output was open for
 * it). */
void track_negotiated(engine_t *e) {
	if (e->track_event) {
		send_track_event(e, e->pos);
		return;
	}
	bool bp = bit_perfect(e);
	if (bp != e->sent_bp || depth_bits(e) != e->sent_depth || (bp ? 0 : dsp_gain_db(e->dsp)) != e->sent_gain ||
		track_factor(e) != e->sent_factor || e->afmt.dop != e->sent_dop)
		send_track_event(e, played_frames(e));
}
