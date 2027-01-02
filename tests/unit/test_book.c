#include "src/app/bookspeed.h"
#include "src/app/chapters.h"
#include "src/app/sleeptimer.h"
#include "src/engine/playqueue.h"
#include "test.h"

#include <stdio.h>
#include <string.h>

/* 15 "minutes" of 1 s each: end 15 000. The last 15 s fade, one level a
 * second (15 at 15 s left lowers nothing yet), fade_ms following what is
 * left between the levels. */
static void test_sleep_minutes(void) {
	sleeptimer_t t = {0};
	sleep_set_minutes(&t, 15, 0, 1000);
	CHECK(t.kind == SLEEP_MINUTES && t.end_ms == 15000);
	CHECK(t.fade_ms == SLEEP_FADE_MS);
	CHECK(sleep_left_ms(&t, 4000) == 11000);
	CHECK(sleep_tick(&t, 0, 0, 0) == SLEEP_NONE);
	CHECK(t.fade_level == 15);
	CHECK(sleep_tick(&t, 500, 0, 0) == SLEEP_NONE && t.fade_ms == 14500); /* level 15 still; the fade follows */
	CHECK(sleep_tick(&t, 1000, 0, 0) == SLEEP_FADE_STEP && t.fade_level == 14);
	CHECK(sleep_tick(&t, 1000, 0, 0) == SLEEP_NONE); /* once per level */
	CHECK(sleep_tick(&t, 900, 0, 0) == SLEEP_NONE && t.fade_ms == 14000); /* never back up */
	for (int ms = 2000, lvl = 13; ms <= 14000; ms += 1000, lvl--) {
		CHECK(sleep_tick(&t, (uint64_t)ms, 0, 0) == SLEEP_FADE_STEP);
		CHECK(t.fade_level == lvl);
	}
	CHECK(t.fade_level == 1);
	CHECK(sleep_tick(&t, 14999, 0, 0) == SLEEP_NONE);
	CHECK(sleep_tick(&t, 15000, 0, 0) == SLEEP_FIRE);
	CHECK(t.kind == SLEEP_OFF);
	CHECK(sleep_tick(&t, 16000, 0, 0) == SLEEP_NONE);
	CHECK(sleep_left_ms(&t, 16000) == 0);

	/* A late tick skips levels: one step, to the right level. */
	sleep_set_minutes(&t, 15, 0, 1000);
	CHECK(sleep_tick(&t, 12500, 0, 0) == SLEEP_FADE_STEP && t.fade_level == 3);
	/* A tick well past the end still fires. */
	CHECK(sleep_tick(&t, 99000, 0, 0) == SLEEP_FIRE);

	sleep_set_minutes(&t, 5, 0, 60000);
	sleep_off(&t);
	CHECK(t.kind == SLEEP_OFF);
	CHECK(sleep_tick(&t, 400000, 0, 0) == SLEEP_NONE);
}

/* A button's presses: 15, 30, 45, 60, off, whatever part of a minute has gone between them. */
static void test_sleep_step(void) {
	CHECK(sleep_step_minutes(0, 60000) == 15);
	CHECK(sleep_step_minutes(15 * 60000, 60000) == 30);
	CHECK(sleep_step_minutes(29 * 60000 + 1, 60000) == 45);
	CHECK(sleep_step_minutes(45 * 60000, 60000) == 60);
	CHECK(sleep_step_minutes(60 * 60000, 60000) == 0);
	CHECK(sleep_step_minutes(59 * 60000 + 1, 60000) == 0); /* the 60 just set */
	CHECK(sleep_step_minutes(59 * 60000, 60000) == 60);    /* a minute on, it is filled up again */
	CHECK(sleep_step_minutes(7 * 60000, 60000) == 22);
	CHECK(sleep_step_minutes(1, 60000) == 16); /* its last minute: once, not the key's 15 as well */
}

static void test_sleep_extend(void) {
	sleeptimer_t t = {0};
	sleep_set_minutes(&t, 15, 0, 1000);
	CHECK(sleep_tick(&t, 12000, 0, 0) == SLEEP_FADE_STEP && t.fade_level == 3);
	/* Inside the 60 000 window: the key extends and the fade is undone. */
	CHECK(sleep_extend(&t, 14500));
	CHECK(t.end_ms == 15000 + 15 * 60000);
	CHECK(t.fade_level == SLEEP_FADE_STEPS);
	CHECK(t.kind == SLEEP_MINUTES);
	CHECK(sleep_tick(&t, 14600, 0, 0) == SLEEP_NONE);

	sleep_set_minutes(&t, 60, 0, 60000);
	CHECK(!sleep_extend(&t, 0));
	CHECK(t.end_ms == 60 * 60000);
	/* The edge of the window. */
	CHECK(!sleep_extend(&t, t.end_ms - SLEEP_EXTEND_WINDOW_MS - 1));
	CHECK(sleep_extend(&t, t.end_ms - SLEEP_EXTEND_WINDOW_MS));

	sleeptimer_t o = {0};
	CHECK(!sleep_extend(&o, 0));
	sleeptimer_t c = {0};
	sleep_set_chapter_end(&c, 1);
	CHECK(!sleep_extend(&c, 0));
}

static void test_sleep_chapter(void) {
	sleeptimer_t t = {0};
	sleep_set_chapter_end(&t, 2);
	CHECK(t.kind == SLEEP_END_OF_CHAPTER && t.chapter == 2);
	CHECK(sleep_left_ms(&t, 0) == 0);
	CHECK(sleep_tick(&t, 0, 2, 20000) == SLEEP_NONE);
	CHECK(sleep_tick(&t, 0, 2, 10000) == SLEEP_FADE_STEP);
	CHECK(t.fade_level == 10);
	CHECK(sleep_tick(&t, 0, 2, 9500) == SLEEP_NONE);
	CHECK(sleep_tick(&t, 0, 2, 9000) == SLEEP_FADE_STEP && t.fade_level == 9);
	CHECK(sleep_tick(&t, 0, 2, 1) == SLEEP_FADE_STEP && t.fade_level == 1);
	CHECK(sleep_tick(&t, 0, 2, 0) == SLEEP_FIRE);
	CHECK(t.kind == SLEEP_OFF);

	/* Re-armed to chapter 5: the fade starts afresh. */
	sleep_set_chapter_end(&t, 2);
	CHECK(sleep_tick(&t, 0, 2, 5000) == SLEEP_FADE_STEP);
	sleep_chapter_moved(&t, 5);
	CHECK(t.kind == SLEEP_END_OF_CHAPTER && t.chapter == 5);
	CHECK(sleep_tick(&t, 0, 5, 50000) == SLEEP_NONE);
	CHECK(sleep_tick(&t, 0, 5, 10000) == SLEEP_FADE_STEP);

	/* Playing on past the armed chapter fires. */
	sleep_set_chapter_end(&t, 2);
	CHECK(sleep_tick(&t, 0, 3, 90000) == SLEEP_FIRE);
	CHECK(t.kind == SLEEP_OFF);
	/* A seek back before it does not. */
	sleep_set_chapter_end(&t, 2);
	CHECK(sleep_tick(&t, 0, 1, 0) == SLEEP_NONE);
	CHECK(t.kind == SLEEP_END_OF_CHAPTER);

	/* chapter_moved leaves the other kinds alone. */
	sleeptimer_t m = {0};
	sleep_set_minutes(&m, 15, 0, 60000);
	sleep_chapter_moved(&m, 3);
	CHECK(m.kind == SLEEP_MINUTES);
	sleeptimer_t o = {0};
	sleep_chapter_moved(&o, 3);
	CHECK(o.kind == SLEEP_OFF);
}

/* ---- the end of the queue (music) ---------------------------------------- */

/* One END_OF_QUEUE tick: the track at pos (track: its index in the list), of n, with left_ms of it to play and
 * the place the last event reported in it at ms. */
static sleep_action_t qtick_at(sleeptimer_t *t, size_t pos, size_t track, size_t n, int repeat, uint64_t left_ms,
							   uint64_t ms, bool moved) {
	sleep_queue_t q = {.pos = pos, .n = n, .track = track, .repeat = repeat, .left_ms = left_ms, .ms = ms,
					   .moved = moved};
	return sleep_queue_tick(t, 0, &q);
}

/* The same, with no event since the track began (its reported place stays 0). */
static sleep_action_t qtick(sleeptimer_t *t, size_t pos, size_t track, size_t n, int repeat, uint64_t left_ms,
							bool moved) {
	return qtick_at(t, pos, track, n, repeat, left_ms, 0, moved);
}

/* Repeat off: the last track fades, and the queue's own end stops it (no fire: the fade holds at its last level). */
static void test_sleep_queue_repeat_off(void) {
	CHECK(sleep_queue_end(0, 3, REPEAT_OFF) == 2);
	CHECK(sleep_queue_end(0, 0, REPEAT_OFF) == 0);
	sleeptimer_t t = {0};
	sleep_set_queue_end(&t);
	CHECK(t.kind == SLEEP_END_OF_QUEUE && sleep_left_ms(&t, 0) == 0);
	CHECK(qtick(&t, 0, 0, 3, REPEAT_OFF, 5000, false) == SLEEP_NONE); /* not the last track */
	CHECK(qtick(&t, 1, 1, 3, REPEAT_OFF, 0, false) == SLEEP_NONE);
	CHECK(qtick(&t, 2, 2, 3, REPEAT_OFF, 20000, false) == SLEEP_NONE);
	CHECK(qtick(&t, 2, 2, 3, REPEAT_OFF, 10000, false) == SLEEP_FADE_STEP && t.fade_level == 10);
	CHECK(qtick(&t, 2, 2, 3, REPEAT_OFF, 2500, false) == SLEEP_FADE_STEP && t.fade_level == 3);
	CHECK(qtick(&t, 2, 2, 3, REPEAT_OFF, 0, false) == SLEEP_FADE_STEP && t.fade_level == 1);
	CHECK(qtick(&t, 2, 2, 3, REPEAT_OFF, 0, false) == SLEEP_NONE);
	CHECK(t.kind == SLEEP_END_OF_QUEUE);
	/* Not known how long: no fade. */
	sleep_set_queue_end(&t);
	CHECK(qtick(&t, 2, 2, 3, REPEAT_OFF, UINT64_MAX, false) == SLEEP_NONE);
}

/* Repeat all, shuffled (play order 4 0 3 1 2): the end of the last in play order fires, and the wrap after it does
 * nothing more; a wrap with the end missed fires at once. */
static void test_sleep_queue_repeat_all(void) {
	CHECK(sleep_queue_end(1, 5, REPEAT_ALL) == 4);
	sleeptimer_t t = {0};
	sleep_set_queue_end(&t);
	CHECK(qtick(&t, 3, 1, 5, REPEAT_ALL, 5000, false) == SLEEP_NONE);
	CHECK(qtick(&t, 4, 2, 5, REPEAT_ALL, 30000, false) == SLEEP_NONE);
	CHECK(qtick(&t, 4, 2, 5, REPEAT_ALL, 10000, false) == SLEEP_FADE_STEP && t.fade_level == 10);
	CHECK(qtick(&t, 4, 2, 5, REPEAT_ALL, 1500, false) == SLEEP_FADE_STEP && t.fade_level == 2);
	CHECK(qtick(&t, 4, 2, 5, REPEAT_ALL, 0, false) == SLEEP_FIRE);
	CHECK(t.kind == SLEEP_OFF);
	CHECK(qtick(&t, 0, 4, 5, REPEAT_ALL, 60000, false) == SLEEP_NONE); /* the wrap after the fire */

	sleep_set_queue_end(&t);
	CHECK(qtick(&t, 4, 2, 5, REPEAT_ALL, 3000, false) == SLEEP_FADE_STEP);
	CHECK(qtick(&t, 0, 4, 5, REPEAT_ALL, 60000, false) == SLEEP_FIRE); /* wrapped before the end's tick */
	CHECK(t.kind == SLEEP_OFF);

	sleep_set_queue_end(&t); /* the last track's length not known: only the wrap tells */
	CHECK(qtick(&t, 4, 2, 5, REPEAT_ALL, UINT64_MAX, false) == SLEEP_NONE);
	CHECK(qtick(&t, 0, 4, 5, REPEAT_ALL, UINT64_MAX, false) == SLEEP_FIRE);

	sleep_set_queue_end(&t); /* one track, repeated: its start again is the wrap */
	CHECK(qtick_at(&t, 0, 0, 1, REPEAT_ALL, 4000, 196000, false) == SLEEP_FADE_STEP);
	CHECK(qtick_at(&t, 0, 0, 1, REPEAT_ALL, 200000, 0, false) == SLEEP_FIRE);
}

/* Repeat one: the end is the current play of the track playing. */
static void test_sleep_queue_repeat_one(void) {
	CHECK(sleep_queue_end(1, 3, REPEAT_ONE) == 1);
	sleeptimer_t t = {0};
	sleep_set_queue_end(&t);
	CHECK(qtick(&t, 1, 1, 3, REPEAT_ONE, 30000, false) == SLEEP_NONE);
	CHECK(qtick(&t, 1, 1, 3, REPEAT_ONE, 10000, false) == SLEEP_FADE_STEP);
	CHECK(qtick(&t, 1, 1, 3, REPEAT_ONE, 0, false) == SLEEP_FIRE);
	CHECK(t.kind == SLEEP_OFF);

	sleep_set_queue_end(&t); /* its start again, the end missed: fires at once */
	CHECK(qtick_at(&t, 1, 1, 3, REPEAT_ONE, 4000, 176000, false) == SLEEP_FADE_STEP);
	CHECK(qtick_at(&t, 1, 1, 3, REPEAT_ONE, 180000, 0, false) == SLEEP_FIRE);

	sleep_set_queue_end(&t); /* its length not known: the reported place going back is its start again */
	CHECK(qtick_at(&t, 1, 1, 3, REPEAT_ONE, UINT64_MAX, 60000, false) == SLEEP_NONE);
	CHECK(qtick_at(&t, 1, 1, 3, REPEAT_ONE, UINT64_MAX, 65000, false) == SLEEP_NONE);
	CHECK(qtick_at(&t, 1, 1, 3, REPEAT_ONE, UINT64_MAX, 0, false) == SLEEP_FIRE);

	sleep_set_queue_end(&t); /* a stall in the fade: the clock's left goes up, the reported place does not go back */
	CHECK(qtick_at(&t, 1, 1, 3, REPEAT_ONE, 5000, 170000, false) == SLEEP_FADE_STEP && t.fade_level == 5);
	CHECK(qtick_at(&t, 1, 1, 3, REPEAT_ONE, 8000, 172000, false) == SLEEP_NONE);
	CHECK(t.kind == SLEEP_END_OF_QUEUE && t.fade_level == 5);

	sleep_set_queue_end(&t); /* a skip to the next track: the end follows it */
	CHECK(qtick(&t, 1, 1, 3, REPEAT_ONE, 4000, false) == SLEEP_FADE_STEP);
	CHECK(qtick(&t, 2, 2, 3, REPEAT_ONE, 180000, true) == SLEEP_REARMED);
	CHECK(t.kind == SLEEP_END_OF_QUEUE);
	CHECK(qtick(&t, 2, 2, 3, REPEAT_ONE, 9000, false) == SLEEP_FADE_STEP && t.fade_level == 9);
}

static void test_sleep_seek_in_fade(void) {
	sleeptimer_t t = {0};
	sleep_set_chapter_end(&t, 2);
	CHECK(sleep_tick(&t, 0, 2, 2000) == SLEEP_FADE_STEP);
	CHECK(sleep_tick(&t, 0, 2, 16000) == SLEEP_REARMED && t.fade_ms == SLEEP_FADE_MS);
	CHECK(sleep_tick(&t, 0, 2, 12000) == SLEEP_FADE_STEP && t.fade_level == 12);
	CHECK(sleep_tick(&t, 0, 1, 2000) == SLEEP_REARMED && t.fade_ms == SLEEP_FADE_MS);
	CHECK(sleep_tick(&t, 0, 1, 1000) == SLEEP_NONE);

	sleep_set_queue_end(&t);
	CHECK(qtick(&t, 2, 2, 3, REPEAT_OFF, 2000, false) == SLEEP_FADE_STEP);
	/* Timing jitter must not raise the fade level even during the post-move window. */
	CHECK(qtick(&t, 2, 2, 3, REPEAT_OFF, 8000, false) == SLEEP_NONE && t.fade_ms == 2000);
	CHECK(qtick(&t, 2, 2, 3, REPEAT_OFF, 8000, true) == SLEEP_NONE && t.fade_ms == 2000);
	/* An explicit seek/move resets the fade once so the new position takes effect. */
	sleep_fade_reset(&t);
	CHECK(qtick(&t, 2, 2, 3, REPEAT_OFF, 8000, true) == SLEEP_FADE_STEP && t.fade_ms == 8000);
	CHECK(qtick(&t, 2, 2, 3, REPEAT_OFF, 9000, true) == SLEEP_NONE && t.fade_ms == 8000);
	sleep_fade_reset(&t);
	CHECK(qtick(&t, 2, 2, 3, REPEAT_OFF, 15000, true) == SLEEP_FADE_STEP && t.fade_ms == 15000);
	/* Minutes timers are wall-clock based and ignore track-position fade resets. */
	sleep_set_minutes(&t, 1, 0, 60000);
	CHECK(sleep_tick(&t, 58000, 0, 0) == SLEEP_FADE_STEP && t.fade_ms == 2000);
	sleep_fade_reset(&t);
	CHECK(t.fade_ms == 2000);
}

/* Tracks added after the last one: the end moves to the new last, the fade undone until it. */
static void test_sleep_queue_added(void) {
	sleeptimer_t t = {0};
	sleep_set_queue_end(&t);
	CHECK(qtick(&t, 2, 2, 3, REPEAT_ALL, 8000, false) == SLEEP_FADE_STEP);
	CHECK(qtick(&t, 2, 2, 5, REPEAT_ALL, 7000, false) == SLEEP_REARMED);
	CHECK(qtick(&t, 2, 2, 5, REPEAT_ALL, 6000, false) == SLEEP_NONE);
	CHECK(qtick(&t, 3, 3, 5, REPEAT_ALL, 60000, false) == SLEEP_NONE); /* on into the new tracks: no wrap */
	CHECK(qtick(&t, 4, 4, 5, REPEAT_ALL, 9000, false) == SLEEP_FADE_STEP && t.fade_level == 9);
	CHECK(qtick(&t, 4, 4, 5, REPEAT_ALL, 0, false) == SLEEP_FIRE);
}

/* The person skips back off the end (or restarts it): armed again, the level back, never a fire. */
static void test_sleep_queue_skip_back(void) {
	sleeptimer_t t = {0};
	sleep_set_queue_end(&t);
	CHECK(qtick(&t, 2, 2, 3, REPEAT_ALL, 5000, false) == SLEEP_FADE_STEP);
	CHECK(qtick(&t, 1, 1, 3, REPEAT_ALL, 60000, true) == SLEEP_REARMED);
	CHECK(t.kind == SLEEP_END_OF_QUEUE);
	CHECK(qtick(&t, 1, 1, 3, REPEAT_ALL, 1000, false) == SLEEP_NONE);
	CHECK(qtick(&t, 2, 2, 3, REPEAT_ALL, 9000, false) == SLEEP_FADE_STEP && t.fade_level == 9);
	CHECK(qtick(&t, 2, 2, 3, REPEAT_ALL, 120000, true) == SLEEP_REARMED); /* the end track from its start */
	CHECK(qtick(&t, 2, 2, 3, REPEAT_ALL, 10000, false) == SLEEP_FADE_STEP && t.fade_level == 10);

	sleep_set_queue_end(&t); /* two tracks: back from the last is to the top, but the person's */
	CHECK(qtick(&t, 1, 1, 2, REPEAT_ALL, 5000, false) == SLEEP_FADE_STEP);
	CHECK(qtick(&t, 0, 0, 2, REPEAT_ALL, 60000, true) == SLEEP_REARMED);
	CHECK(t.kind == SLEEP_END_OF_QUEUE);

	sleep_set_queue_end(&t); /* the last track moved up the queue (the same track, playing on): armed again */
	CHECK(qtick(&t, 2, 2, 3, REPEAT_ALL, 5000, false) == SLEEP_FADE_STEP);
	CHECK(qtick(&t, 0, 2, 3, REPEAT_ALL, 4500, false) == SLEEP_REARMED);
	CHECK(t.kind == SLEEP_END_OF_QUEUE);
}

/* A minutes timer on music: real time, whatever the queue does, and a key in its last minute extends it. */
static void test_sleep_minutes_music_extend(void) {
	sleeptimer_t t = {0};
	sleep_set_minutes(&t, 15, 0, 1000);
	sleep_queue_t q = {.pos = 2, .n = 3, .track = 2, .repeat = REPEAT_ALL, .left_ms = 0};
	CHECK(sleep_queue_tick(&t, 0, &q) == SLEEP_NONE); /* the queue's end is not the timer's */
	q = (sleep_queue_t){.pos = 0, .n = 7, .track = 0, .repeat = REPEAT_OFF, .left_ms = 1000, .moved = true};
	CHECK(sleep_queue_tick(&t, 0, &q) == SLEEP_NONE); /* a new queue */
	CHECK(sleep_left_ms(&t, 5000) == 10000);
	CHECK(sleep_queue_tick(&t, 12000, &q) == SLEEP_FADE_STEP && t.fade_level == 3);
	CHECK(sleep_extend(&t, 12500));
	CHECK(t.kind == SLEEP_MINUTES && t.fade_level == SLEEP_FADE_STEPS && t.fade_ms == SLEEP_FADE_MS);
	CHECK(t.end_ms == 15000 + SLEEP_EXTEND_MS);
	CHECK(sleep_queue_tick(&t, 13000, &q) == SLEEP_NONE);
	CHECK(sleep_queue_tick(&t, t.end_ms, &q) == SLEEP_FIRE);

	sleeptimer_t e = {0}; /* a key never extends the end of the queue */
	sleep_set_queue_end(&e);
	CHECK(!sleep_extend(&e, 0));
}

static void test_bookspeed(void) {
	CHECK(bookspeed_parse("125") == 125);
	CHECK(bookspeed_parse("50") == 50);
	CHECK(bookspeed_parse("300") == 300);
	CHECK(bookspeed_parse("100") == 100);
	CHECK(bookspeed_parse("47") == 100);
	CHECK(bookspeed_parse("301") == 100);
	CHECK(bookspeed_parse("123") == 100);
	CHECK(bookspeed_parse("abc") == 100);
	CHECK(bookspeed_parse("") == 100);
	CHECK(bookspeed_parse("125x") == 100);
	CHECK(bookspeed_parse("-100") == 100);
	CHECK(bookspeed_parse(NULL) == 100);

	CHECK(bookspeed_skip_s(NULL, true) == 30 && bookspeed_skip_s(NULL, false) == 15);
	CHECK(bookspeed_skip_s("15", true) == 15 && bookspeed_skip_s("30", false) == 30);
	CHECK(bookspeed_skip_s("45", true) == 45 && bookspeed_skip_s("60", false) == 60);
	CHECK(bookspeed_skip_s("5", true) == 5 && bookspeed_skip_s("10", false) == 10 && bookspeed_skip_s("90", true) == 90);
	CHECK(bookspeed_skip_s("20", true) == 30 && bookspeed_skip_s("", false) == 15 && bookspeed_skip_s("60x", false) == 15);

	CHECK(bookspeed_step(100, 1) == 105);
	CHECK(bookspeed_step(100, -1) == 95);
	CHECK(bookspeed_step(300, 1) == 300);
	CHECK(bookspeed_step(50, -1) == 50);
	CHECK(bookspeed_step(295, 1) == 300);
	CHECK(bookspeed_step(55, -1) == 50);

	char b[16];
	bookspeed_format(b, sizeof b, 100);
	CHECK(strcmp(b, "1\xC3\x97") == 0);
	bookspeed_format(b, sizeof b, 120);
	CHECK(strcmp(b, "1.2\xC3\x97") == 0);
	bookspeed_format(b, sizeof b, 125);
	CHECK(strcmp(b, "1.25\xC3\x97") == 0);
	bookspeed_format(b, sizeof b, 50);
	CHECK(strcmp(b, "0.5\xC3\x97") == 0);
	bookspeed_format(b, sizeof b, 105);
	CHECK(strcmp(b, "1.05\xC3\x97") == 0);
	bookspeed_format(b, sizeof b, 300);
	CHECK(strcmp(b, "3\xC3\x97") == 0);
	bookspeed_format(b, 3, 125); /* too small: cut, still terminated */
	CHECK(strlen(b) < 3);
}

static void test_bookspeed_merge(void) {
	bookspeed_merge_t m = {0};
	int v = 0;
	CHECK(bookspeed_offer(&m, 100, 0));
	CHECK(!bookspeed_offer(&m, 105, 50));
	CHECK(!bookspeed_offer(&m, 110, 100));
	CHECK(!bookspeed_due(&m, 120, &v));
	CHECK(bookspeed_due(&m, 150, &v) && v == 110);
	CHECK(!bookspeed_due(&m, 160, &v)); /* nothing pending now */
	/* The send at 150 holds the next offer back. */
	CHECK(!bookspeed_offer(&m, 115, 200));
	CHECK(bookspeed_due(&m, 300, &v) && v == 115);
	/* Quiet for long enough: sent at once. */
	CHECK(bookspeed_offer(&m, 120, 1000));
	/* An offer that finds the window open sends and drops what it held. */
	CHECK(!bookspeed_offer(&m, 125, 1050));
	CHECK(bookspeed_offer(&m, 130, 1200));
	CHECK(!bookspeed_due(&m, 1400, &v));

	/* 20 offers 50 ms apart from 1000, dues polled every 10 ms: a burst of
	 * 1 s is at most 8 sends and the last one sent is the last offered. */
	bookspeed_merge_t b = {0};
	int sends = 0, last_sent = -1, offered = 0;
	for (uint64_t now = 1000; now < 3000; now += 10) {
		if (now % 50 == 0 && offered < 20) {
			int x = 100 + 5 * offered++;
			if (bookspeed_offer(&b, x, now)) {
				sends++;
				last_sent = x;
			}
		}
		if (bookspeed_due(&b, now, &v)) {
			sends++;
			last_sent = v;
		}
	}
	CHECK(offered == 20);
	CHECK(sends <= 8);
	CHECK(last_sent == 100 + 5 * 19);
}


#define MAX_FILES 4
#define MAX_MARKS 6

/* A file array for chapters_build. */
typedef struct {
	chapter_file_t f[MAX_FILES];
	uint64_t ms[MAX_FILES][MAX_MARKS];
	char title[MAX_FILES][MAX_MARKS][CHAPTER_TITLE];
} files_t;

static void file_set(files_t *s, size_t i, uint64_t dur_ms, const char *fallback, size_t n, const uint64_t *marks,
					 const char *const *titles) {
	chapter_file_t *f = &s->f[i];
	memset(f, 0, sizeof *f);
	f->dur_ms = dur_ms;
	f->fallback = fallback;
	f->n_marks = n;
	for (size_t k = 0; k < n; k++) {
		s->ms[i][k] = marks[k];
		snprintf(s->title[i][k], CHAPTER_TITLE, "%s", titles[k]);
	}
	f->mark_ms = s->ms[i];
	f->mark_title = s->title[i];
}

/* One 60 s file with marks at 0, 20 s and 40 s, the middle one untitled. */
static void m4b(files_t *s) {
	const uint64_t marks[] = {0, 20000, 40000};
	const char *titles[] = {"A", "", "C"};
	file_set(s, 0, 60000, "Book", 3, marks, titles);
}

/* Three 10 s files without marks. */
static void folder(files_t *s) {
	file_set(s, 0, 10000, "One", 0, NULL, NULL);
	file_set(s, 1, 10000, "Two", 0, NULL, NULL);
	file_set(s, 2, 10000, "Three", 0, NULL, NULL);
}

static void test_chapters_m4b(void) {
	files_t s;
	chapters_t c;
	m4b(&s);
	CHECK(chapters_build(&c, s.f, 1));
	CHECK(c.n == 3 && c.total_ms == 60000);
	CHECK(strcmp(c.ch[0].title, "A") == 0);
	CHECK(strcmp(c.ch[1].title, "Chapter 2") == 0);
	CHECK(strcmp(c.ch[2].title, "C") == 0);
	for (size_t i = 0; i < 3; i++) {
		CHECK(c.ch[i].file == 0 && c.ch[i].dur_ms == 20000);
		CHECK(c.ch[i].file_ms == i * 20000 && c.ch[i].book_ms == i * 20000);
	}
	chapters_free(&c);
	CHECK(c.n == 0 && c.ch == NULL);
}

static void test_chapters_mp3_folder(void) {
	files_t s;
	chapters_t c;
	folder(&s);
	CHECK(chapters_build(&c, s.f, 3));
	CHECK(c.n == 3 && c.total_ms == 30000);
	CHECK(strcmp(c.ch[0].title, "One") == 0);
	CHECK(strcmp(c.ch[1].title, "Two") == 0);
	CHECK(strcmp(c.ch[2].title, "Three") == 0);
	for (size_t i = 0; i < 3; i++) {
		CHECK(c.ch[i].file == i && c.ch[i].file_ms == 0);
		CHECK(c.ch[i].book_ms == i * 10000 && c.ch[i].dur_ms == 10000);
	}
	chapters_free(&c);
}

/* A first mark after 0 gets a leading chapter; a plain file follows. */
static void test_chapters_mixed_late_mark(void) {
	files_t s;
	chapters_t c;
	const uint64_t marks[] = {5000};
	const char *titles[] = {"Intro"};
	file_set(&s, 0, 30000, "x", 1, marks, titles);
	file_set(&s, 1, 10000, "End", 0, NULL, NULL);
	CHECK(chapters_build(&c, s.f, 2));
	CHECK(c.n == 3 && c.total_ms == 40000);
	CHECK(strcmp(c.ch[0].title, "Chapter 1") == 0);
	CHECK(c.ch[0].file == 0 && c.ch[0].file_ms == 0 && c.ch[0].dur_ms == 5000);
	CHECK(strcmp(c.ch[1].title, "Intro") == 0);
	CHECK(c.ch[1].file_ms == 5000 && c.ch[1].book_ms == 5000 && c.ch[1].dur_ms == 25000);
	CHECK(strcmp(c.ch[2].title, "End") == 0);
	CHECK(c.ch[2].file == 1 && c.ch[2].book_ms == 30000 && c.ch[2].dur_ms == 10000);
	chapters_free(&c);
}

/* A file that could not be read has no marks: one chapter, by its fallback. */
static void test_chapters_unreadable(void) {
	files_t s;
	chapters_t c;
	file_set(&s, 0, 90000, "lost", 0, NULL, NULL);
	CHECK(chapters_build(&c, s.f, 1));
	CHECK(c.n == 1 && strcmp(c.ch[0].title, "lost") == 0 && c.ch[0].dur_ms == 90000);
	chapters_free(&c);
	/* No files: an empty list, not a failure. */
	CHECK(chapters_build(&c, s.f, 0));
	CHECK(c.n == 0 && c.total_ms == 0);
	CHECK(chapters_at(&c, 0, 0) == 0);
	chapters_free(&c);
}

static void test_chapters_moves(void) {
	files_t s;
	chapters_t c;
	book_place_t p;
	m4b(&s);
	CHECK(chapters_build(&c, s.f, 1));
	CHECK(chapters_at(&c, 0, 0) == 0);
	CHECK(chapters_at(&c, 0, 19999) == 0);
	CHECK(chapters_at(&c, 0, 20000) == 1);
	CHECK(chapters_at(&c, 0, 25000) == 1);
	CHECK(chapters_at(&c, 0, 60000) == 2);
	CHECK(chapters_book_ms(&c, 0, 25000) == 25000);
	p = chapters_prev(&c, 0, 21000); /* 1 s in: the previous chapter */
	CHECK(p.file == 0 && p.ms == 0);
	p = chapters_prev(&c, 0, 25000); /* 5 s in: this chapter's start */
	CHECK(p.file == 0 && p.ms == 20000);
	p = chapters_prev(&c, 0, 1000); /* the first chapter: its start */
	CHECK(p.file == 0 && p.ms == 0);
	CHECK(chapters_next(&c, 0, 25000, &p) && p.file == 0 && p.ms == 40000);
	CHECK(!chapters_next(&c, 0, 45000, &p));
	p = chapters_place(&c, 45000);
	CHECK(p.file == 0 && p.ms == 45000);
	p = chapters_place(&c, 99999);
	CHECK(p.file == 0 && p.ms == 60000);
	chapters_free(&c);
}

static void test_chapters_skip(void) {
	files_t s;
	chapters_t c;
	book_place_t p;
	folder(&s);
	CHECK(chapters_build(&c, s.f, 3));
	p = chapters_skip(&c, 0, 9000, 20000); /* 29 s into a 30 s book */
	CHECK(p.file == 2 && p.ms == 9000);
	p = chapters_skip(&c, 1, 5000, -15000);
	CHECK(p.file == 0 && p.ms == 0);
	p = chapters_skip(&c, 2, 9000, 30000);
	CHECK(p.file == 2 && p.ms == 10000);
	p = chapters_skip(&c, 2, 5000, -15000);
	CHECK(p.file == 1 && p.ms == 0);
	p = chapters_skip(&c, 1, 0, 0);
	CHECK(p.file == 1 && p.ms == 0);
	/* A move to a file boundary lands at the next file's start. */
	p = chapters_skip(&c, 0, 5000, 5000);
	CHECK(p.file == 1 && p.ms == 0);
	CHECK(chapters_book_ms(&c, 1, 5000) == 15000);
	chapters_free(&c);
}

static void test_chapters_left(void) {
	files_t s;
	chapters_t c;
	folder(&s);
	CHECK(chapters_build(&c, s.f, 3));
	CHECK(chapters_left_ms(&c, 1, 0, 100) == 20000);
	CHECK(chapters_left_ms(&c, 1, 0, 150) == 13333);
	CHECK(chapters_left_ms(&c, 2, 10000, 100) == 0);
	CHECK(chapters_left_ms(&c, 1, 0, 0) == 20000); /* no speed: normal */
	chapters_free(&c);
}

/* A single chapter: nothing before it, nothing after. */
static void test_chapters_one(void) {
	files_t s;
	chapters_t c;
	book_place_t p;
	file_set(&s, 0, 50000, "Only", 0, NULL, NULL);
	CHECK(chapters_build(&c, s.f, 1));
	CHECK(c.n == 1);
	CHECK(!chapters_next(&c, 0, 0, &p));
	CHECK(!chapters_next(&c, 0, 49000, &p));
	p = chapters_prev(&c, 0, 30000);
	CHECK(p.file == 0 && p.ms == 0);
	chapters_free(&c);
}

/* Marks that cannot be placed (past the file's end, or out of order) are dropped. */
static void test_chapters_bad_marks(void) {
	files_t s;
	chapters_t c;
	const uint64_t marks[] = {0, 10000, 10000, 5000, 80000};
	const char *titles[] = {"A", "B", "dup", "back", "late"};
	file_set(&s, 0, 30000, "x", 5, marks, titles);
	CHECK(chapters_build(&c, s.f, 1));
	CHECK(c.n == 2 && c.total_ms == 30000);
	CHECK(strcmp(c.ch[1].title, "B") == 0 && c.ch[1].dur_ms == 20000);
	chapters_free(&c);
}

/* A fallback over CHAPTER_TITLE - 1 bytes is cut before the character that
 * would not fit whole. */
static void test_chapters_long_title(void) {
	files_t s;
	chapters_t c;
	char t[200] = "";
	for (int i = 0; i < 80; i++) strcat(t, "\xC3\xA9"); /* é, 2 bytes: 160 in all */
	file_set(&s, 0, 10000, t, 0, NULL, NULL);
	CHECK(chapters_build(&c, s.f, 1));
	CHECK(c.n == 1 && strlen(c.ch[0].title) == 126);
	CHECK(strncmp(c.ch[0].title, t, 126) == 0);
	chapters_free(&c);
	/* ASCII fills all 127. */
	memset(t, 'a', 150);
	t[150] = '\0';
	file_set(&s, 0, 10000, t, 0, NULL, NULL);
	CHECK(chapters_build(&c, s.f, 1));
	CHECK(c.n == 1 && strlen(c.ch[0].title) == 127);
	chapters_free(&c);
}

/* A file of unknown length (0) with marks: the place is past the book's
 * total, and the previous key 0.5 s into the second mark still goes back a
 * chapter. */
static void test_chapters_unknown_length(void) {
	files_t s;
	chapters_t c;
	const uint64_t marks[] = {0, 10000};
	const char *titles[] = {"A", "B"};
	file_set(&s, 0, 0, "x", 2, marks, titles);
	CHECK(chapters_build(&c, s.f, 1));
	CHECK(c.n == 2 && c.total_ms == 0);
	book_place_t p = chapters_prev(&c, 0, 10500);
	CHECK(p.file == 0 && p.ms == 0);
	chapters_free(&c);
}

void run_book_tests(void) {
	RUN(test_bookspeed);
	RUN(test_bookspeed_merge);
	RUN(test_chapters_m4b);
	RUN(test_chapters_mp3_folder);
	RUN(test_chapters_mixed_late_mark);
	RUN(test_chapters_unreadable);
	RUN(test_chapters_moves);
	RUN(test_chapters_skip);
	RUN(test_chapters_left);
	RUN(test_chapters_one);
	RUN(test_chapters_bad_marks);
	RUN(test_chapters_long_title);
	RUN(test_chapters_unknown_length);
}

void run_sleeptimer_tests(void) {
	RUN(test_sleep_minutes);
	RUN(test_sleep_step);
	RUN(test_sleep_extend);
	RUN(test_sleep_chapter);
	RUN(test_sleep_seek_in_fade);
	RUN(test_sleep_queue_repeat_off);
	RUN(test_sleep_queue_repeat_all);
	RUN(test_sleep_queue_repeat_one);
	RUN(test_sleep_queue_added);
	RUN(test_sleep_queue_skip_back);
	RUN(test_sleep_minutes_music_extend);
}
