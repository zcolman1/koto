#include "src/app/playcount.h"

#define COUNT_MAX_MS 240000 /* a long track counts at 4 min */
#define SLACK_MS 1000       /* a step may exceed its wall time by this much */
#define RESTART_MS 1000     /* a position under this after a count is a new start */

void playcount_track(playcount_t *pc, long index, uint64_t pos_ms, uint64_t duration_ms, uint64_t wall_ms) {
	/* The same track announced again where it was (a resume at its place, an
	 * output or DSP change): the same start goes on. */
	if (index == pc->index && pos_ms > RESTART_MS) {
		pc->last_pos_ms = pos_ms;
		pc->last_wall_ms = wall_ms;
		return;
	}
	pc->index = index;
	pc->duration_ms = duration_ms;
	pc->listened_ms = 0;
	pc->last_pos_ms = 0;
	pc->last_wall_ms = wall_ms;
	pc->counted = false;
}

void playcount_state(playcount_t *pc, bool playing, uint64_t wall_ms) {
	/* The position does not move while paused, so only the wall clock needs
	 * to forget the pause. */
	if (playing && !pc->playing) pc->last_wall_ms = wall_ms;
	pc->playing = playing;
}

bool playcount_position(playcount_t *pc, long index, uint64_t pos_ms, uint64_t wall_ms) {
	if (index != pc->index) return false;
	uint64_t step = 0;
	if (pc->playing && pos_ms > pc->last_pos_ms) {
		uint64_t moved = pos_ms - pc->last_pos_ms, wall = wall_ms - pc->last_wall_ms + SLACK_MS;
		step = moved < wall ? moved : wall;
	}
	pc->last_pos_ms = pos_ms;
	pc->last_wall_ms = wall_ms;
	if (pc->counted) {
		if (pos_ms < RESTART_MS) {
			pc->counted = false;
			pc->listened_ms = 0;
		}
		return false;
	}
	pc->listened_ms += step;
	uint64_t need = pc->duration_ms / 2;
	if (need > COUNT_MAX_MS) need = COUNT_MAX_MS;
	if (pc->duration_ms == 0 || pc->listened_ms < need) return false;
	pc->counted = true;
	return true;
}
