#include "src/app/playpoint.h"

void playpoint_init(playpoint_t *p) {
	p->index = 0;
	p->pos_ms = 0;
	p->current = -1;
	p->failed = false;
	p->resumable = false;
	p->ended = false;
	p->last = -1;
	p->parked = false;
}

void playpoint_start(playpoint_t *p, size_t index, uint64_t pos_ms) {
	p->index = index;
	p->pos_ms = pos_ms;
	p->current = -1; /* until the new queue's EV_TRACK */
	p->failed = false;
	p->resumable = false;
	p->ended = false;
	p->last = -1;
	p->parked = false;
}

/* Positions count only for the track the last EV_TRACK loaded. An error stop
 * sends EV_STATE STOPPED with that track and the position heard; the queue's
 * end sends EV_QUEUE_END first, so its STOPPED (position 0) is not taken. */
void playpoint_event(playpoint_t *p, const engine_event_t *ev) {
	bool loaded = p->current >= 0 && ev->index == p->current;
	switch (ev->type) {
	case EV_STATE:
		if (loaded) {
			p->pos_ms = ev->ms;
			p->resumable = ev->state == ENGINE_STOPPED;
		}
		break;
	case EV_TRACK:
		if (ev->index < 0) break;
		p->current = ev->index;
		p->index = (size_t)ev->index;
		p->pos_ms = ev->ms;
		p->failed = false;
		p->resumable = false;
		p->ended = false;
		p->parked = false;
		break;
	case EV_POSITION:
		if (loaded) p->pos_ms = ev->ms;
		break;
	case EV_ERROR:
		/* The engine reports where the loaded track failed. Only the first
		 * failure counts: under repeat the engine reopens the failed track,
		 * and a failed reopen reports the same index at 0 ms. */
		if (loaded && !p->failed) p->pos_ms = ev->ms;
		if (ev->index >= 0 && (size_t)ev->index == p->index) p->failed = true;
		break;
	case EV_QUEUE_END:
		p->last = p->current;
		p->current = -1;
		if (p->failed) {
			/* It ended because the track failed (a read error, a pulled
			 * card, missing files): keep its place to go back to. */
			p->resumable = true;
		} else {
			/* Played out: the queue is done, the next Play starts it over
			 * (and the place saved is its top: playpoint_save_track). */
			p->index = 0;
			p->pos_ms = 0;
			p->resumable = false;
			p->ended = true;
		}
		break;
	case EV_QUEUE:
	case EV_AMBIENT: break;
	case EV_GAINS: break;
	}
}

bool playpoint_park(playpoint_t *p, const playqueue_t *q, bool top) {
	if (!p->ended || p->last < 0) return false;
	p->index = top ? playpoint_save_track(p, q) : (size_t)p->last;
	p->pos_ms = 0;
	p->resumable = true;
	p->ended = false;
	p->parked = top;
	return true;
}

size_t playpoint_save_track(const playpoint_t *p, const playqueue_t *q) {
	return p->ended && q->n > 0 ? q->order[0] : p->index;
}

play_action_t playpoint_play_action(const playpoint_t *p, engine_state_t state, bool restoring) {
	/* Before a restore has answered, a toggle queues behind it. */
	if (restoring || state != ENGINE_STOPPED) return PLAY_TOGGLE;
	return p->resumable ? PLAY_RESUME_SAVED : PLAY_FROM_START;
}
