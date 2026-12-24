#include "src/app/sleeptimer.h"

#include "src/engine/playqueue.h"

/* An END_OF_CHAPTER or END_OF_QUEUE timer starts one level above the top, so
 * its first tick inside the fade is a step (to SLEEP_FADE_STEPS) the glue can see. */
#define ARMED (SLEEP_FADE_STEPS + 1)

void sleep_set_minutes(sleeptimer_t *t, int minutes, uint64_t now_ms, uint64_t minute_ms) {
	t->kind = SLEEP_MINUTES;
	t->end_ms = now_ms + (uint64_t)(minutes > 0 ? minutes : 0) * minute_ms;
	t->chapter = 0;
	t->fade_level = SLEEP_FADE_STEPS;
	t->fade_ms = SLEEP_FADE_MS;
}

void sleep_set_chapter_end(sleeptimer_t *t, size_t chapter) {
	t->kind = SLEEP_END_OF_CHAPTER;
	t->end_ms = 0;
	t->chapter = chapter;
	t->fade_level = ARMED;
	t->fade_ms = SLEEP_FADE_MS;
}

void sleep_set_queue_end(sleeptimer_t *t) {
	t->kind = SLEEP_END_OF_QUEUE;
	t->end_ms = 0;
	t->chapter = 0;
	t->fade_level = ARMED;
	t->fade_ms = SLEEP_FADE_MS;
	t->q_on_end = false;
}

void sleep_off(sleeptimer_t *t) {
	t->kind = SLEEP_OFF;
	t->end_ms = 0;
	t->chapter = 0;
	t->fade_level = SLEEP_FADE_STEPS;
	t->fade_ms = SLEEP_FADE_MS;
}

/* The fade's place and level for this much left, both only ever going down. */
static sleep_action_t fade(sleeptimer_t *t, uint64_t left_ms) {
	if (left_ms < t->fade_ms) t->fade_ms = left_ms;
	int level = (int)((left_ms + 999) / 1000);
	if (level >= t->fade_level) return SLEEP_NONE;
	t->fade_level = level;
	return SLEEP_FADE_STEP;
}

sleep_action_t sleep_tick(sleeptimer_t *t, uint64_t now_ms, size_t playing_chapter, uint64_t chapter_left_ms) {
	switch (t->kind) {
	case SLEEP_MINUTES: {
		if (now_ms >= t->end_ms) {
			sleep_off(t);
			return SLEEP_FIRE;
		}
		uint64_t left = t->end_ms - now_ms;
		return left <= SLEEP_FADE_MS ? fade(t, left) : SLEEP_NONE;
	}
	case SLEEP_END_OF_CHAPTER:
		if (playing_chapter > t->chapter || (playing_chapter == t->chapter && chapter_left_ms == 0)) {
			sleep_off(t);
			return SLEEP_FIRE;
		}
		/* Before the armed chapter (a seek back): nothing to fade. */
		if (playing_chapter < t->chapter) return SLEEP_NONE;
		return chapter_left_ms <= SLEEP_FADE_MS ? fade(t, chapter_left_ms) : SLEEP_NONE;
	case SLEEP_END_OF_QUEUE:
		if (chapter_left_ms == 0) {
			sleep_off(t);
			return SLEEP_FIRE;
		}
		return chapter_left_ms <= SLEEP_FADE_MS ? fade(t, chapter_left_ms) : SLEEP_NONE;
	case SLEEP_OFF:
		break;
	}
	return SLEEP_NONE;
}

size_t sleep_queue_end(size_t pos, size_t n, int repeat) {
	if (n == 0) return 0;
	return repeat == REPEAT_ONE ? pos : n - 1;
}

sleep_action_t sleep_queue_tick(sleeptimer_t *t, uint64_t now_ms, const sleep_queue_t *q) {
	if (t->kind == SLEEP_MINUTES) return sleep_tick(t, now_ms, 0, 0);
	if (t->kind != SLEEP_END_OF_QUEUE) return SLEEP_NONE;
	bool playing = q->pos < q->n;
	bool on_end = playing && q->pos == sleep_queue_end(q->pos, q->n, q->repeat);
	bool wrapped = false;
	if (t->q_on_end && playing && !q->moved && q->repeat != REPEAT_OFF) {
		if (q->track != t->q_track) wrapped = q->pos < t->q_pos;
		else wrapped = q->ms < t->q_ms;
	}
	t->q_on_end = on_end;
	t->q_pos = q->pos;
	t->q_track = q->track;
	t->q_ms = q->ms;
	if (wrapped) {
		sleep_off(t);
		return SLEEP_FIRE;
	}
	uint64_t left = on_end ? q->left_ms : UINT64_MAX;
	if (left > SLEEP_FADE_MS) {
		if (t->fade_level > SLEEP_FADE_STEPS) return SLEEP_NONE; /* not begun */
		t->fade_level = ARMED;
		t->fade_ms = SLEEP_FADE_MS;
		return SLEEP_REARMED;
	}
	if (q->repeat == REPEAT_OFF && left == 0) left = 1; /* the queue's end stops it, at the last level */
	return sleep_tick(t, now_ms, 0, left);
}

bool sleep_extend(sleeptimer_t *t, uint64_t now_ms) {
	if (t->kind != SLEEP_MINUTES) return false;
	if (t->end_ms > now_ms && t->end_ms - now_ms > SLEEP_EXTEND_WINDOW_MS) return false;
	t->end_ms += SLEEP_EXTEND_MS;
	t->fade_level = SLEEP_FADE_STEPS;
	t->fade_ms = SLEEP_FADE_MS;
	return true;
}

void sleep_chapter_moved(sleeptimer_t *t, size_t new_chapter) {
	if (t->kind != SLEEP_END_OF_CHAPTER) return;
	t->chapter = new_chapter;
	t->fade_level = ARMED;
	t->fade_ms = SLEEP_FADE_MS;
}

uint64_t sleep_left_ms(const sleeptimer_t *t, uint64_t now_ms) {
	if (t->kind != SLEEP_MINUTES || t->end_ms <= now_ms) return 0;
	return t->end_ms - now_ms;
}

int sleep_step_minutes(uint64_t left_ms, uint64_t minute_ms) {
	uint64_t left = (left_ms + minute_ms - 1) / minute_ms;
	if (left >= 60) return 0;
	return left > 45 ? 60 : (int)left + 15;
}
