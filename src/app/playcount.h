#ifndef R1_APP_PLAYCOUNT_H
#define R1_APP_PLAYCOUNT_H

#include <stdbool.h>
#include <stdint.h>

/* When a track counts as played: at half its length or 4 minutes of listening,
 * whichever comes first, once per start. Listening is the position moved while
 * playing, but each step is capped by the wall time since the last one (plus
 * 1 s of slack for the event's timing), so a seek forward or a pause never
 * counts. Pure: the caller supplies the clock. */
typedef struct {
	long index;           /* the track of the last EV_TRACK, -1 for none */
	uint64_t duration_ms; /* its length, 0 when not known (never counts) */
	uint64_t listened_ms; /* credited since its start */
	uint64_t last_pos_ms, last_wall_ms;
	bool playing;
	bool counted; /* this start has been counted */
} playcount_t;

/* EV_TRACK at pos_ms: a track starts. The same index again past 1 s is the
 * same start announced again (a resume at a kept place, a change of output,
 * gain or DSP): what it has listened and whether it counted stay, and only
 * the place moves to pos_ms. At 1 s or under it is a new start (repeat one). */
void playcount_track(playcount_t *pc, long index, uint64_t pos_ms, uint64_t duration_ms, uint64_t wall_ms);

/* EV_STATE: playing or not. A resume does not credit the time paused. */
void playcount_state(playcount_t *pc, bool playing, uint64_t wall_ms);

/* EV_POSITION; true exactly once per start when the threshold is reached. A
 * position back under 1 s after a count (repeat one) starts a new one. */
bool playcount_position(playcount_t *pc, long index, uint64_t pos_ms, uint64_t wall_ms);

#endif
