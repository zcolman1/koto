#ifndef R1_APP_SLEEPTIMER_H
#define R1_APP_SLEEPTIMER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The sleep timer: after some minutes, at the end of the chapter (a book) or
 * at the end of the queue (music), fade the volume out over the last 15 s and
 * fire. Pure: no I/O and no clock of its own; times are CLOCK_MONOTONIC ms
 * passed in. The caller (the app glue, sleep.c) ticks it, follows fade_ms
 * down once SLEEP_FADE_STEP has said the fade began, puts the volume back on
 * SLEEP_REARMED and pauses on SLEEP_FIRE. */

typedef enum { SLEEP_OFF, SLEEP_MINUTES, SLEEP_END_OF_CHAPTER, SLEEP_END_OF_QUEUE } sleep_kind_t;
/* SLEEP_REARMED: an END_OF_QUEUE fade was undone (the end no longer plays, or is further off): the user's level
 * goes back. */
typedef enum { SLEEP_NONE, SLEEP_FADE_STEP, SLEEP_FIRE, SLEEP_REARMED } sleep_action_t;

typedef struct {
	sleep_kind_t kind;
	uint64_t end_ms;  /* MINUTES: when it fires */
	size_t chapter;   /* END_OF_CHAPTER: the chapter it ends */
	int fade_level;   /* the fade's seconds left, rounded up (SLEEP_FADE_STEPS, or one more, before it begins) */
	uint64_t fade_ms; /* the least left a tick inside the fade has seen: SLEEP_FADE_MS before it begins */
	/* END_OF_QUEUE: the play its last tick saw (sleep_queue_tick), for a wrap. */
	bool q_on_end;    /* the end was playing */
	size_t q_pos, q_track;
	uint64_t q_ms;    /* the place reported in it */
} sleeptimer_t;

/* The queue's play, for sleep_queue_tick. */
typedef struct {
	size_t pos;       /* the track playing's position in play order; n when none plays */
	size_t n;         /* the queue's length */
	size_t track;     /* the track playing (its index in the queue's list) */
	int repeat;       /* a repeat_t */
	uint64_t left_ms; /* what is left of the track playing (carried by the clock); UINT64_MAX not known */
	uint64_t ms;      /* the place in it the last event reported (not carried by the clock) */
	bool moved;       /* the person moved the place just now (a skip, a jump, a seek, a new queue) */
} sleep_queue_t;

#define SLEEP_FADE_MS 15000
#define SLEEP_FADE_STEPS 15 /* a level a second */
#define SLEEP_EXTEND_WINDOW_MS 60000
#define SLEEP_EXTEND_MS (15 * 60000)

void sleep_set_minutes(sleeptimer_t *t, int minutes, uint64_t now_ms, uint64_t minute_ms); /* minute_ms: 60000, or a test override */
void sleep_set_chapter_end(sleeptimer_t *t, size_t chapter);
void sleep_set_queue_end(sleeptimer_t *t);
void sleep_off(sleeptimer_t *t);

/* Called about once a second (and on every position update for chapter ends). For MINUTES: in the last
 * SLEEP_FADE_MS, fade_ms follows left down and fade_level = ceil(left / 1000) (15 at 15 s left, 1 in the last
 * second); SLEEP_FADE_STEP is returned each time the level drops below its previous value (the glue's fade
 * follows fade_ms between them); at end_ms returns SLEEP_FIRE and goes OFF.
 * For END_OF_CHAPTER: the fade starts SLEEP_FADE_MS before the chapter's end (chapter_left_ms) and FIRE comes
 * when chapter_left_ms reaches 0 or the playing chapter is past t->chapter. Its first tick inside the fade
 * returns SLEEP_FADE_STEP even at level 10 (full volume), so the glue knows the fade has begun.
 * For END_OF_QUEUE: the same over chapter_left_ms as the end's left (UINT64_MAX while it is not playing);
 * playing_chapter is not read. The glue calls sleep_queue_tick, which decides that left. */
sleep_action_t sleep_tick(sleeptimer_t *t, uint64_t now_ms, size_t playing_chapter, uint64_t chapter_left_ms);

/* The end of the queue: the last position in play order (n - 1), or under repeat one the track playing (pos); 0
 * for an empty queue. */
size_t sleep_queue_end(size_t pos, size_t n, int repeat);
/* A tick for music (any queue): MINUTES as sleep_tick, END_OF_CHAPTER nothing (the book's tick), END_OF_QUEUE:
 * - fades in the last SLEEP_FADE_MS of the end (sleep_queue_end) while it plays, and fires at its left 0; under
 *   repeat off it never fires (the queue's own end stops it: the glue's) and holds at level 1;
 * - a wrap fires at once: the end played on into the queue's top (repeat all: from the end to an earlier
 *   position, another track) or into itself again (repeat one, or all of one track: the same track, its reported
 *   place gone back), unless q->moved;
 * - once its fade has begun, the end not playing (skipped off it, tracks added after it, it moved up the queue)
 *   or more than SLEEP_FADE_MS off: SLEEP_REARMED, armed again as at the set. */
sleep_action_t sleep_queue_tick(sleeptimer_t *t, uint64_t now_ms, const sleep_queue_t *q);

/* A side key now: true (and end_ms += SLEEP_EXTEND_MS, fade undone: fade_level = SLEEP_FADE_STEPS, fade_ms =
 * SLEEP_FADE_MS) when a
 * MINUTES timer is within SLEEP_EXTEND_WINDOW_MS of its end; false otherwise (the key does its own job). */
bool sleep_extend(sleeptimer_t *t, uint64_t now_ms);

void sleep_chapter_moved(sleeptimer_t *t, size_t new_chapter); /* END_OF_CHAPTER re-arms to it */
/* A button's step: the minutes to set with left_ms to go (0: off): 15 more, to 60 at the most; 0, off, from 60. A part
 * of a minute counts as one, so that steps in a row are 15, 30, 45, 60, off. */
int sleep_step_minutes(uint64_t left_ms, uint64_t minute_ms);
uint64_t sleep_left_ms(const sleeptimer_t *t, uint64_t now_ms); /* MINUTES only; 0 otherwise */

#endif
