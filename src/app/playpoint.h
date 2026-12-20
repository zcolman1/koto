#ifndef R1_APP_PLAYPOINT_H
#define R1_APP_PLAYPOINT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "src/engine/engine.h"

/* The place the app saves and goes back to: a track of the queue and a
 * position in it, followed from the engine's events. Pure: no I/O, no engine
 * calls, so the decisions can be tested on their own. */
typedef struct {
	size_t index;   /* the track to save: the last one loaded, or the one asked for */
	uint64_t pos_ms; /* its last known position */
	long current;   /* the track the last EV_TRACK loaded; -1 until one has since the last start */
	bool failed;    /* an EV_ERROR for `index` came after it was loaded or asked for */
	bool resumable; /* stopped with a place to go back to: Play resumes there */
	bool ended;     /* the queue played out (no error): its place is its top, at 0 */
	long last;      /* the track loaded when the queue ended (current at EV_QUEUE_END); -1 for none */
	bool parked;    /* at the queue's top after it ended (playpoint_park); the engine is still on the track it ended on */
} playpoint_t;

/* Nothing queued yet: track 0 at 0. */
void playpoint_init(playpoint_t *p);

/* A queue (engine_play) or a restore (engine_restore) was asked for, at
 * `index` and `pos_ms`. Positions of whatever was loaded before are ignored
 * until the new queue's EV_TRACK. */
void playpoint_start(playpoint_t *p, size_t index, uint64_t pos_ms);

/* Follows one engine event (drained in order). */
void playpoint_event(playpoint_t *p, const engine_event_t *ev);

/* After EV_QUEUE_END, for a queue that keeps a place (any but an
 * audiobook's): a queue that ended on a track it had loaded, not by an error,
 * goes, with `top`, to the top of q as it now stands (its first entry in play
 * order, as playpoint_save_track), else stays on the track it ended on
 * (`last`: a show queue's, whose episodes before it are played), at 0, paused
 * there as a restore leaves it: it is the place saved, and Play plays from it
 * (PLAY_RESUME_SAVED). `parked` says the engine is not there yet (with `top`:
 * it stays stopped on the track it ended on). False, with nothing changed,
 * after an error's end (its place is already kept) or when nothing had loaded
 * since the start. */
bool playpoint_park(playpoint_t *p, const playqueue_t *q, bool top);

/* What the Play key does:
 *   PLAY_TOGGLE        CMD_TOGGLE
 *   PLAY_RESUME_SAVED  engine_restore at (index, pos_ms), then CMD_RESUME
 *   PLAY_FROM_START    engine_play from track 0 */
typedef enum { PLAY_TOGGLE, PLAY_RESUME_SAVED, PLAY_FROM_START } play_action_t;
/* The track whose place to save (index's sense): `index`, except once the
 * queue has played out, when it is the top of q as it now stands (its first
 * entry in play order; edits since count), so a restart begins there. An
 * empty q leaves `index`. */
size_t playpoint_save_track(const playpoint_t *p, const playqueue_t *q);

/* `state` is the engine state the app last heard of; `restoring`: a restore
 * was sent and its first EV_TRACK has not arrived. */
play_action_t playpoint_play_action(const playpoint_t *p, engine_state_t state, bool restoring);

#endif
