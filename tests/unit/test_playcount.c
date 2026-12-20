#include "src/app/playcount.h"
#include "test.h"

#include <string.h>

/* Plays `secs` of the track in `step_ms` steps with the wall clock keeping
 * pace; returns the time (ms) of the first count, 0 for none. */
static uint64_t play_for(playcount_t *pc, uint64_t secs, uint64_t step_ms, uint64_t *clock) {
	uint64_t first = 0;
	for (uint64_t t = step_ms; t <= secs * 1000; t += step_ms) {
		*clock += step_ms;
		if (playcount_position(pc, 0, t, *clock) && !first) first = t;
	}
	return first;
}

/* Plays on from from_ms to to_ms the same way; returns the position of the
 * first count, 0 for none. */
static uint64_t play_on(playcount_t *pc, uint64_t from_ms, uint64_t to_ms, uint64_t step_ms, uint64_t *clock) {
	uint64_t first = 0;
	for (uint64_t t = from_ms + step_ms; t <= to_ms; t += step_ms) {
		*clock += step_ms;
		if (playcount_position(pc, 0, t, *clock) && !first) first = t;
	}
	return first;
}

static void start(playcount_t *pc, uint64_t duration_ms, uint64_t *clock) {
	memset(pc, 0, sizeof *pc);
	*clock = 100000;
	playcount_track(pc, 0, 0, duration_ms, *clock);
	playcount_state(pc, true, *clock);
}

static void test_playcount_long_track_counts_at_four_minutes(void) {
	playcount_t pc;
	uint64_t clock;
	start(&pc, 600000, &clock);
	CHECK(play_for(&pc, 235, 5000, &clock) == 0);
	CHECK(!pc.counted);
	CHECK(playcount_position(&pc, 0, 240000, clock + 5000));
}

static void test_playcount_short_track_counts_at_half(void) {
	playcount_t pc;
	uint64_t clock;
	start(&pc, 180000, &clock);
	CHECK(play_for(&pc, 85, 5000, &clock) == 0);
	CHECK(play_for(&pc, 90, 5000, &clock) == 0 || pc.counted);
	CHECK(pc.counted);
}

static void test_playcount_first_count_time(void) {
	playcount_t pc;
	uint64_t clock;
	start(&pc, 180000, &clock);
	CHECK(play_for(&pc, 170, 5000, &clock) == 90000);
}

static void test_playcount_pause_is_not_credited(void) {
	playcount_t pc;
	uint64_t clock;
	start(&pc, 180000, &clock);
	CHECK(play_for(&pc, 60, 5000, &clock) == 0);
	playcount_state(&pc, false, clock);
	clock += 600000;
	playcount_state(&pc, true, clock);
	clock += 5000;
	CHECK(!playcount_position(&pc, 0, 65000, clock));
	CHECK(pc.listened_ms == 65000);
}

static void test_playcount_seek_forward_credits_wall_time(void) {
	playcount_t pc;
	uint64_t clock;
	start(&pc, 600000, &clock);
	clock += 5000;
	playcount_position(&pc, 0, 5000, clock);
	clock += 5000;
	playcount_position(&pc, 0, 65000, clock);
	CHECK(pc.listened_ms == 5000 + 6000);
}

static void test_playcount_seek_back_keeps_total(void) {
	playcount_t pc;
	uint64_t clock;
	start(&pc, 600000, &clock);
	play_for(&pc, 30, 5000, &clock);
	CHECK(pc.listened_ms == 30000);
	clock += 5000;
	playcount_position(&pc, 0, 10000, clock);
	CHECK(pc.listened_ms == 30000);
	clock += 5000;
	playcount_position(&pc, 0, 15000, clock);
	CHECK(pc.listened_ms == 35000);
}

static void test_playcount_once_until_restart(void) {
	playcount_t pc;
	uint64_t clock;
	start(&pc, 20000, &clock);
	CHECK(play_for(&pc, 10, 1000, &clock) == 10000);
	/* repeat one: the position goes back under 1 s, then it counts again */
	clock += 500;
	CHECK(!playcount_position(&pc, 0, 500, clock));
	CHECK(pc.listened_ms == 0 && !pc.counted);
	CHECK(play_for(&pc, 9, 1000, &clock) == 0);
	CHECK(play_for(&pc, 10, 1000, &clock) == 0 || pc.counted);
	CHECK(pc.counted);
}

static void test_playcount_no_restart_by_seek_back_above_one_second(void) {
	playcount_t pc;
	uint64_t clock;
	start(&pc, 20000, &clock);
	CHECK(play_for(&pc, 10, 1000, &clock) == 10000);
	clock += 1000;
	CHECK(!playcount_position(&pc, 0, 5000, clock));
	CHECK(pc.counted);
}

static void test_playcount_new_track_counts_again(void) {
	playcount_t pc;
	uint64_t clock;
	start(&pc, 20000, &clock);
	CHECK(play_for(&pc, 10, 1000, &clock) == 10000);
	playcount_track(&pc, 0, 0, 20000, clock);
	CHECK(!pc.counted);
	CHECK(play_for(&pc, 10, 1000, &clock) == 10000);
}

static void test_playcount_half_second_steps_match(void) {
	playcount_t a, b;
	uint64_t ca, cb;
	start(&a, 600000, &ca);
	start(&b, 600000, &cb);
	CHECK(play_for(&a, 100, 5000, &ca) == 0);
	CHECK(play_for(&b, 100, 500, &cb) == 0);
	CHECK(a.listened_ms == b.listened_ms && a.listened_ms == 100000);
}

static void test_playcount_unknown_duration_never_counts(void) {
	playcount_t pc;
	uint64_t clock;
	start(&pc, 0, &clock);
	CHECK(play_for(&pc, 600, 5000, &clock) == 0);
	CHECK(!pc.counted);
}

static void test_playcount_ignores_other_track_and_paused(void) {
	playcount_t pc;
	uint64_t clock;
	start(&pc, 20000, &clock);
	clock += 5000;
	CHECK(!playcount_position(&pc, 3, 5000, clock));
	CHECK(pc.listened_ms == 0);
	playcount_state(&pc, false, clock);
	clock += 5000;
	CHECK(!playcount_position(&pc, 0, 5000, clock));
	CHECK(pc.listened_ms == 0);
}

static void test_playcount_reannounce_after_count_counts_once(void) {
	playcount_t pc;
	uint64_t clock;
	start(&pc, 20000, &clock);
	CHECK(play_for(&pc, 10, 1000, &clock) == 10000);
	/* an EQ change mid-track announces the track again where it plays */
	playcount_track(&pc, 0, 10000, 20000, clock);
	CHECK(pc.counted);
	CHECK(play_on(&pc, 10000, 20000, 1000, &clock) == 0);
}

static void test_playcount_reannounce_before_count_keeps_listened(void) {
	playcount_t pc;
	uint64_t clock;
	start(&pc, 180000, &clock);
	CHECK(play_for(&pc, 60, 5000, &clock) == 0);
	/* released, then resumed at its kept place a while later */
	playcount_state(&pc, false, clock);
	clock += 300000;
	playcount_track(&pc, 0, 60000, 180000, clock);
	playcount_state(&pc, true, clock);
	CHECK(pc.listened_ms == 60000 && !pc.counted);
	CHECK(play_on(&pc, 60000, 170000, 5000, &clock) == 90000);
}

static void test_playcount_same_track_from_start_counts_again(void) {
	playcount_t pc;
	uint64_t clock;
	start(&pc, 20000, &clock);
	CHECK(play_for(&pc, 20, 1000, &clock) == 10000);
	/* repeat one announces the same index from its start */
	playcount_track(&pc, 0, 0, 20000, clock);
	CHECK(!pc.counted && pc.listened_ms == 0);
	CHECK(play_for(&pc, 20, 1000, &clock) == 10000);
}

static void test_playcount_resume_at_changed_position(void) {
	playcount_t pc;
	uint64_t clock;
	start(&pc, 600000, &clock);
	CHECK(play_for(&pc, 30, 5000, &clock) == 0);
	/* paused, moved on while paused, resumed: only the time played after counts */
	playcount_state(&pc, false, clock);
	clock += 60000;
	CHECK(!playcount_position(&pc, 0, 120000, clock));
	playcount_state(&pc, true, clock);
	CHECK(play_on(&pc, 120000, 125000, 5000, &clock) == 0);
	CHECK(pc.listened_ms == 35000);
	/* released, then announced again at another place */
	playcount_state(&pc, false, clock);
	clock += 60000;
	playcount_track(&pc, 0, 200000, 600000, clock);
	playcount_state(&pc, true, clock);
	CHECK(play_on(&pc, 200000, 205000, 5000, &clock) == 0);
	CHECK(pc.listened_ms == 40000);
}

static void test_playcount_playing_reported_twice(void) {
	playcount_t pc;
	uint64_t clock;
	start(&pc, 600000, &clock);
	CHECK(play_for(&pc, 30, 5000, &clock) == 0);
	/* a second PLAYING while playing does not restart the step's wall time */
	clock += 4000;
	playcount_state(&pc, true, clock);
	clock += 1000;
	CHECK(!playcount_position(&pc, 0, 35000, clock));
	CHECK(pc.listened_ms == 35000);
}

void run_playcount_tests(void) {
	RUN(test_playcount_long_track_counts_at_four_minutes);
	RUN(test_playcount_short_track_counts_at_half);
	RUN(test_playcount_first_count_time);
	RUN(test_playcount_pause_is_not_credited);
	RUN(test_playcount_seek_forward_credits_wall_time);
	RUN(test_playcount_seek_back_keeps_total);
	RUN(test_playcount_once_until_restart);
	RUN(test_playcount_no_restart_by_seek_back_above_one_second);
	RUN(test_playcount_new_track_counts_again);
	RUN(test_playcount_half_second_steps_match);
	RUN(test_playcount_unknown_duration_never_counts);
	RUN(test_playcount_ignores_other_track_and_paused);
	RUN(test_playcount_reannounce_after_count_counts_once);
	RUN(test_playcount_reannounce_before_count_keeps_listened);
	RUN(test_playcount_same_track_from_start_counts_again);
	RUN(test_playcount_resume_at_changed_position);
	RUN(test_playcount_playing_reported_twice);
}
