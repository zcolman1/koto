#include "src/app/playpoint.h"
#include "src/engine/engine.h"
#include "src/engine/output.h"
#include "test.h"

#include <poll.h>
#include <string.h>
#include <time.h>

#define FIX "build/fixtures/"

static void feed(playpoint_t *p, engine_event_type_t type, engine_state_t state, long index, uint64_t ms) {
	engine_event_t ev;
	memset(&ev, 0, sizeof ev);
	ev.type = type;
	ev.state = state;
	ev.index = index;
	ev.ms = ms;
	playpoint_event(p, &ev);
}

/* Restored at 1500 ms, resumed, then the device fails: the error stop keeps
 * the place, and Play goes back to it rather than to track 0. */
static void test_playpoint_error_stop_keeps_place(void) {
	playpoint_t p;
	playpoint_init(&p);
	playpoint_start(&p, 0, 1500);
	CHECK(playpoint_play_action(&p, ENGINE_STOPPED, true) == PLAY_TOGGLE);
	feed(&p, EV_TRACK, ENGINE_PAUSED, 0, 1500);
	feed(&p, EV_STATE, ENGINE_PAUSED, 0, 1500);
	feed(&p, EV_STATE, ENGINE_PLAYING, 0, 1500);
	feed(&p, EV_ERROR, ENGINE_PLAYING, 0, 1500);
	feed(&p, EV_STATE, ENGINE_STOPPED, 0, 1500);
	CHECK(p.index == 0 && p.pos_ms == 1500);
	CHECK(p.resumable);
	CHECK(playpoint_play_action(&p, ENGINE_STOPPED, false) == PLAY_RESUME_SAVED);
}

/* A read error mid-track (a pulled card), then nothing else opens: the queue
 * ends, and the failed track's place is what is saved. */
static void test_playpoint_queue_end_after_error_keeps_place(void) {
	playpoint_t p;
	playpoint_init(&p);
	playpoint_start(&p, 2, 0);
	feed(&p, EV_TRACK, ENGINE_PLAYING, 2, 0);
	feed(&p, EV_STATE, ENGINE_PLAYING, 2, 0);
	feed(&p, EV_POSITION, ENGINE_PLAYING, 2, 60500);
	feed(&p, EV_ERROR, ENGINE_PLAYING, 2, 61000); /* read error, at 61 s */
	feed(&p, EV_ERROR, ENGINE_PLAYING, 3, 0);     /* cannot open */
	feed(&p, EV_QUEUE_END, ENGINE_STOPPED, 3, 0);
	feed(&p, EV_STATE, ENGINE_STOPPED, 3, 0);
	CHECK(p.index == 2 && p.pos_ms == 61000);
	CHECK(p.resumable);
	CHECK(playpoint_play_action(&p, ENGINE_STOPPED, false) == PLAY_RESUME_SAVED);
}

/* Under repeat the engine reopens the failed track; that open fails too
 * (index the same, ms 0, the decoder already closed). The place is the first
 * failure's, not 0. */
static void test_playpoint_repeat_reopen_failure_keeps_place(void) {
	playpoint_t p;
	playpoint_init(&p);
	playpoint_start(&p, 0, 0);
	feed(&p, EV_TRACK, ENGINE_PLAYING, 0, 0);
	feed(&p, EV_POSITION, ENGINE_PLAYING, 0, 60500);
	feed(&p, EV_ERROR, ENGINE_PLAYING, 0, 61000); /* read error */
	feed(&p, EV_ERROR, ENGINE_PLAYING, 0, 0);     /* the reopen: cannot open */
	feed(&p, EV_QUEUE_END, ENGINE_STOPPED, 0, 0);
	feed(&p, EV_STATE, ENGINE_STOPPED, 0, 0);
	CHECK(p.index == 0 && p.pos_ms == 61000);
	CHECK(p.resumable);
}

/* A queue that plays out: track 0 at 0 is saved, and Play starts it over (an audiobook's: one that is not is parked
 * there, playpoint_park). */
static void test_playpoint_natural_end_starts_over(void) {
	playpoint_t p;
	playpoint_init(&p);
	playpoint_start(&p, 1, 0);
	feed(&p, EV_TRACK, ENGINE_PLAYING, 1, 0);
	feed(&p, EV_POSITION, ENGINE_PLAYING, 1, 5000);
	feed(&p, EV_QUEUE_END, ENGINE_STOPPED, 1, 0);
	feed(&p, EV_STATE, ENGINE_STOPPED, 1, 0);
	CHECK(p.index == 0 && p.pos_ms == 0);
	CHECK(!p.resumable);
	CHECK(playpoint_play_action(&p, ENGINE_STOPPED, false) == PLAY_FROM_START);
}

/* A queue that is not a book's goes back to its top: played out (or ended by Next on its last track), the top of the
 * queue in play order at 0 is the place saved, and Play plays the queue again from it, in the same order; after an
 * error its place stays the failed one's, and with nothing loaded since the start there is nothing to park. */
static void test_playpoint_park_goes_to_top(void) {
	playqueue_t q;
	pq_init(&q, 4, 0);
	playpoint_t p;
	playpoint_init(&p);
	CHECK(!playpoint_park(&p, &q, true)); /* nothing ended */
	playpoint_start(&p, 2, 0);
	feed(&p, EV_TRACK, ENGINE_PLAYING, 2, 0);
	feed(&p, EV_TRACK, ENGINE_PLAYING, 3, 0);
	feed(&p, EV_POSITION, ENGINE_PLAYING, 3, 184000);
	feed(&p, EV_QUEUE_END, ENGINE_STOPPED, 3, 0);
	CHECK(p.ended && p.last == 3 && !p.parked);
	CHECK(playpoint_park(&p, &q, true));
	feed(&p, EV_STATE, ENGINE_STOPPED, 3, 0); /* the end's own STOPPED */
	CHECK(p.index == 0 && p.pos_ms == 0 && p.resumable && !p.ended && p.parked);
	CHECK(playpoint_save_track(&p, &q) == 0);
	CHECK(playpoint_play_action(&p, ENGINE_STOPPED, false) == PLAY_RESUME_SAVED);
	CHECK(!playpoint_park(&p, &q, true)); /* once */

	/* Its replay is a new start (no longer parked), which ends the same way. */
	playpoint_start(&p, 0, 0);
	CHECK(!p.parked && !playpoint_park(&p, &q, true));
	feed(&p, EV_TRACK, ENGINE_PLAYING, 0, 0);
	feed(&p, EV_TRACK, ENGINE_PLAYING, 3, 0);
	feed(&p, EV_QUEUE_END, ENGINE_STOPPED, 3, 0);
	CHECK(playpoint_park(&p, &q, true) && p.index == 0);
	feed(&p, EV_TRACK, ENGINE_PAUSED, 0, 0); /* an unpark's restore */
	CHECK(!p.parked);

	/* Shuffled: the top is the first of the play order as it stands, not track 0. */
	pq_set_shuffle(&q, true, 7, 2);
	playpoint_start(&p, 2, 0);
	feed(&p, EV_TRACK, ENGINE_PLAYING, 2, 0);
	feed(&p, EV_TRACK, ENGINE_PLAYING, (long)q.order[3], 0);
	feed(&p, EV_QUEUE_END, ENGINE_STOPPED, (long)q.order[3], 0);
	CHECK(playpoint_park(&p, &q, true) && p.index == q.order[0] && q.order[0] == 2);

	/* A show queue's stays on the episode it ended on (the engine is there: not parked). */
	pq_set_shuffle(&q, false, 0, 0);
	playpoint_start(&p, 2, 0);
	feed(&p, EV_TRACK, ENGINE_PLAYING, 3, 0);
	feed(&p, EV_QUEUE_END, ENGINE_STOPPED, 3, 0);
	CHECK(playpoint_park(&p, &q, false) && p.index == 3 && p.pos_ms == 0 && p.resumable && !p.parked);
	CHECK(playpoint_save_track(&p, &q) == 3);

	/* An error's end keeps the failed place. */
	playpoint_start(&p, 1, 0);
	feed(&p, EV_TRACK, ENGINE_PLAYING, 1, 0);
	feed(&p, EV_ERROR, ENGINE_PLAYING, 1, 700);
	feed(&p, EV_QUEUE_END, ENGINE_STOPPED, 1, 0);
	CHECK(!playpoint_park(&p, &q, true) && p.index == 1 && p.pos_ms == 700 && p.resumable && !p.parked);

	/* A restore that loaded nothing (no error for its track): nothing to park, the top as before. */
	playpoint_start(&p, 2, 5000);
	feed(&p, EV_QUEUE_END, ENGINE_STOPPED, 2, 0);
	CHECK(!playpoint_park(&p, &q, true) && p.ended && p.index == 0);
	CHECK(playpoint_play_action(&p, ENGINE_STOPPED, false) == PLAY_FROM_START);
	pq_free(&q);
}

/* An error on a track the queue then skips past is forgotten: the next track
 * is the place, and playing out ends naturally. */
static void test_playpoint_skip_after_error_moves_on(void) {
	playpoint_t p;
	playpoint_init(&p);
	playpoint_start(&p, 2, 0);
	feed(&p, EV_TRACK, ENGINE_PLAYING, 2, 0);
	feed(&p, EV_ERROR, ENGINE_PLAYING, 2, 1200);
	feed(&p, EV_TRACK, ENGINE_PLAYING, 3, 0);
	CHECK(p.index == 3 && p.pos_ms == 0 && !p.failed);
	feed(&p, EV_QUEUE_END, ENGINE_STOPPED, 3, 0);
	CHECK(p.index == 0 && p.pos_ms == 0 && !p.resumable);
}

/* A restore whose files are all missing (no SD card): the saved place stays,
 * and Play tries it again. */
static void test_playpoint_failed_restore_keeps_saved_place(void) {
	playpoint_t p;
	playpoint_init(&p);
	playpoint_start(&p, 4, 90000);
	feed(&p, EV_ERROR, ENGINE_STOPPED, 4, 0);
	feed(&p, EV_ERROR, ENGINE_STOPPED, 0, 0);
	feed(&p, EV_QUEUE_END, ENGINE_STOPPED, 3, 0);
	feed(&p, EV_STATE, ENGINE_STOPPED, 3, 0);
	CHECK(p.index == 4 && p.pos_ms == 90000);
	CHECK(playpoint_play_action(&p, ENGINE_STOPPED, false) == PLAY_RESUME_SAVED);
}

/* Play before a restore has answered queues a toggle behind it; while playing
 * or paused Play always toggles; with nothing ever queued it starts track 0. */
static void test_playpoint_play_action(void) {
	playpoint_t p;
	playpoint_init(&p);
	CHECK(playpoint_play_action(&p, ENGINE_STOPPED, false) == PLAY_FROM_START);
	CHECK(playpoint_play_action(&p, ENGINE_PLAYING, false) == PLAY_TOGGLE);
	CHECK(playpoint_play_action(&p, ENGINE_PAUSED, false) == PLAY_TOGGLE);
	playpoint_start(&p, 7, 123456);
	CHECK(playpoint_play_action(&p, ENGINE_STOPPED, true) == PLAY_TOGGLE);
}

/* Between asking for a new queue and its EV_TRACK, positions still arriving
 * for the old track (even one with the same index) are not saved under the
 * new one. */
static void test_playpoint_new_queue_ignores_old_positions(void) {
	playpoint_t p;
	playpoint_init(&p);
	playpoint_start(&p, 3, 0);
	feed(&p, EV_TRACK, ENGINE_PLAYING, 3, 0);
	feed(&p, EV_POSITION, ENGINE_PLAYING, 3, 40000);
	CHECK(p.pos_ms == 40000);
	playpoint_start(&p, 5, 0);
	feed(&p, EV_POSITION, ENGINE_PLAYING, 3, 40500);
	CHECK(p.index == 5 && p.pos_ms == 0);
	playpoint_start(&p, 3, 0);
	feed(&p, EV_POSITION, ENGINE_PLAYING, 3, 41000);
	feed(&p, EV_STATE, ENGINE_PLAYING, 3, 41000);
	CHECK(p.index == 3 && p.pos_ms == 0);
	feed(&p, EV_TRACK, ENGINE_PLAYING, 3, 0);
	feed(&p, EV_POSITION, ENGINE_PLAYING, 3, 500);
	CHECK(p.index == 3 && p.pos_ms == 500);
}

/* The real engine, restored at 1500 ms and resumed with the device failing:
 * what its events leave to save is still track 1 at 1500 ms. */
static void test_playpoint_engine_device_failure(void) {
	output_t *out = output_capture_create();
	engine_t *e = out ? engine_create(out, NULL) : NULL;
	CHECK(out && e);
	if (!e) return;
	output_capture_fail_device(out, true);
	const char *paths[] = {FIX "s16_48k.flac", FIX "s16_44k_4s.wav"};
	playpoint_t p;
	playpoint_init(&p);
	CHECK(engine_restore(e, paths, 2, 1, 1500, false, 0, 0, NULL, REPEAT_OFF));
	playpoint_start(&p, 1, 1500);
	engine_cmd_t resume = {.type = CMD_RESUME};
	CHECK(engine_cmd(e, &resume));
	struct timespec t0, t;
	clock_gettime(CLOCK_MONOTONIC, &t0);
	bool stopped = false, errored = false;
	while (!stopped) {
		engine_event_t ev;
		while (engine_poll_event(e, &ev)) {
			playpoint_event(&p, &ev);
			errored |= ev.type == EV_ERROR;
			stopped |= errored && ev.type == EV_STATE && ev.state == ENGINE_STOPPED;
		}
		clock_gettime(CLOCK_MONOTONIC, &t);
		if (stopped || t.tv_sec - t0.tv_sec > 3) break;
		struct pollfd pf = {.fd = engine_event_fd(e), .events = POLLIN};
		poll(&pf, 1, 100);
	}
	CHECK(stopped);
	CHECK(p.index == 1 && p.pos_ms == 1500);
	CHECK(playpoint_play_action(&p, ENGINE_STOPPED, false) == PLAY_RESUME_SAVED);
	engine_destroy(e);
	out->ops->destroy(out);
}

/* Played out, the place to save is the top of the queue as it now stands:
 * its first entry in play order (after a move, or shuffled, not track 0). */
static void test_playpoint_ended_saves_queue_top(void) {
	playqueue_t q;
	pq_init(&q, 4, 0);
	CHECK(pq_move(&q, 3, 0)); /* unshuffled: list and order 3,0,1,2 */
	playpoint_t p;
	playpoint_init(&p);
	CHECK(playpoint_save_track(&p, &q) == 0); /* nothing ended: p.index */
	playpoint_start(&p, 1, 0);
	feed(&p, EV_TRACK, ENGINE_PLAYING, 1, 0);
	feed(&p, EV_POSITION, ENGINE_PLAYING, 1, 5000);
	CHECK(!p.ended && playpoint_save_track(&p, &q) == 1);
	feed(&p, EV_QUEUE_END, ENGINE_STOPPED, 2, 0);
	feed(&p, EV_STATE, ENGINE_STOPPED, 2, 0);
	CHECK(p.ended && p.pos_ms == 0);
	CHECK(playpoint_save_track(&p, &q) == 3);
	pq_set_shuffle(&q, true, 7, 2); /* an edit after the end: the top as it now is */
	CHECK(playpoint_save_track(&p, &q) == 2);

	/* Playing again (a jump, a new queue) is no longer the end. */
	feed(&p, EV_TRACK, ENGINE_PLAYING, 0, 0);
	CHECK(!p.ended && playpoint_save_track(&p, &q) == 0);
	feed(&p, EV_QUEUE_END, ENGINE_STOPPED, 0, 0);
	CHECK(p.ended);
	playpoint_start(&p, 1, 0);
	CHECK(!p.ended && playpoint_save_track(&p, &q) == 1);

	/* An end after an error keeps the failed track's place. */
	feed(&p, EV_TRACK, ENGINE_PLAYING, 1, 0);
	feed(&p, EV_ERROR, ENGINE_PLAYING, 1, 700);
	feed(&p, EV_QUEUE_END, ENGINE_STOPPED, 1, 0);
	CHECK(!p.ended && p.resumable && playpoint_save_track(&p, &q) == 1);

	/* An empty queue has no top. */
	playqueue_t empty;
	pq_init(&empty, 0, 0);
	feed(&p, EV_TRACK, ENGINE_PLAYING, 1, 0);
	feed(&p, EV_QUEUE_END, ENGINE_STOPPED, 1, 0);
	CHECK(p.ended && playpoint_save_track(&p, &empty) == p.index);
	pq_free(&q);
}

void run_playpoint_tests(void) {
	RUN(test_playpoint_error_stop_keeps_place);
	RUN(test_playpoint_queue_end_after_error_keeps_place);
	RUN(test_playpoint_natural_end_starts_over);
	RUN(test_playpoint_park_goes_to_top);
	RUN(test_playpoint_skip_after_error_moves_on);
	RUN(test_playpoint_repeat_reopen_failure_keeps_place);
	RUN(test_playpoint_failed_restore_keeps_saved_place);
	RUN(test_playpoint_play_action);
	RUN(test_playpoint_new_queue_ignores_old_positions);
	RUN(test_playpoint_engine_device_failure);
	RUN(test_playpoint_ended_saves_queue_top);
}
