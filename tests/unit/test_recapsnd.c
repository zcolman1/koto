#include "src/app/recapsnd.h"
#include "test.h"

#include <string.h>

static void test_recapsnd_begin_pauses_and_end_resumes(void) {
	recapsnd_t r;
	CHECK(recapsnd_begin(&r, true, true) == (RS_PAUSE_MUSIC | RS_LEND));
	CHECK(recapsnd_play(&r, "a.flac") == RS_SEND);
	CHECK(recapsnd_end(&r) == (RS_RETURN | RS_OFF | RS_RESUME_MUSIC));
	CHECK(recapsnd_play(&r, "a.flac") == 0);
}

static void test_recapsnd_begin_paused(void) {
	recapsnd_t r;
	CHECK(recapsnd_begin(&r, true, false) == RS_LEND);
	CHECK((recapsnd_end(&r) & RS_RESUME_MUSIC) == 0);
}

static void test_recapsnd_unavailable(void) {
	recapsnd_t r;
	CHECK(recapsnd_begin(&r, false, true) == 0);
	CHECK(recapsnd_play(&r, "a") == 0);
	CHECK(recapsnd_toggle(&r) == 0);
	CHECK(recapsnd_quiet(&r) == 0);
	CHECK(recapsnd_state(&r, true) == 0);
	CHECK(recapsnd_jack_out(&r) == 0);
	CHECK(recapsnd_end(&r) == 0);
}

static void test_recapsnd_same_song(void) {
	recapsnd_t r;
	recapsnd_begin(&r, true, false);
	CHECK(recapsnd_play(&r, "a") == RS_SEND);
	CHECK(recapsnd_play(&r, "a") == 0);
	CHECK(recapsnd_play(&r, "b") == RS_SEND);
}

static void test_recapsnd_quiet(void) {
	recapsnd_t r;
	recapsnd_begin(&r, true, false);
	recapsnd_play(&r, "a");
	CHECK(recapsnd_quiet(&r) == RS_OFF);
	CHECK(recapsnd_quiet(&r) == 0);
	CHECK(recapsnd_play(&r, "a") == RS_SEND);
}

static void test_recapsnd_toggle(void) {
	recapsnd_t r;
	recapsnd_begin(&r, true, false);
	recapsnd_play(&r, "a");
	CHECK(recapsnd_toggle(&r) == RS_OFF);
	CHECK(recapsnd_play(&r, "b") == 0);
	CHECK(recapsnd_toggle(&r) == RS_SEND);
	CHECK(strcmp(r.path, "b") == 0);
	recapsnd_quiet(&r);
	CHECK(recapsnd_toggle(&r) == 0);
	CHECK(recapsnd_toggle(&r) == 0);
}

static void test_recapsnd_music_started(void) {
	recapsnd_t r;
	recapsnd_begin(&r, true, true);
	recapsnd_state(&r, false);
	recapsnd_play(&r, "a");
	CHECK(recapsnd_state(&r, true) == RS_OFF_NOW);
	CHECK(recapsnd_play(&r, "b") == 0);
	CHECK(recapsnd_toggle(&r) == 0);
	CHECK((recapsnd_end(&r) & RS_RESUME_MUSIC) == 0);
}

static void test_recapsnd_pause_in_flight(void) {
	recapsnd_t r;
	recapsnd_begin(&r, true, true);
	CHECK(recapsnd_state(&r, true) == 0);
	recapsnd_state(&r, false);
	CHECK((recapsnd_end(&r) & RS_RESUME_MUSIC) != 0);
}

static void test_recapsnd_jack_out(void) {
	recapsnd_t r;
	recapsnd_begin(&r, true, true);
	recapsnd_play(&r, "a");
	CHECK(recapsnd_jack_out(&r) == RS_OFF_NOW);
	unsigned e = recapsnd_end(&r);
	CHECK((e & RS_RESUME_MUSIC) == 0);
	CHECK((e & RS_OFF) == 0);
}

static void test_recapsnd_end_returns(void) {
	recapsnd_t r;
	recapsnd_begin(&r, true, false);
	CHECK(recapsnd_end(&r) == RS_RETURN);
}

static void win(uint64_t d, uint32_t want_start, uint32_t want_len) {
	uint32_t s = 99, l = 99;
	recapsnd_window(d, &s, &l);
	CHECK(s == want_start);
	CHECK(l == want_len);
}

static void test_recapsnd_window(void) {
	win(0, 0, 0);
	win(44999, 0, 0);
	win(45000, 15000, 30000);
	win(180000, 60000, 30000);
	win(7200000, 2400000, 30000);
}

static void test_recapsnd_skips(void) {
	CHECK(recapsnd_skips("a/b.dsf"));
	CHECK(recapsnd_skips("C.DFF"));
	CHECK(!recapsnd_skips("x.flac"));
	CHECK(!recapsnd_skips("dsf"));
	CHECK(!recapsnd_skips(""));
}

void run_recapsnd_tests(void) {
	RUN(test_recapsnd_begin_pauses_and_end_resumes);
	RUN(test_recapsnd_begin_paused);
	RUN(test_recapsnd_unavailable);
	RUN(test_recapsnd_same_song);
	RUN(test_recapsnd_quiet);
	RUN(test_recapsnd_toggle);
	RUN(test_recapsnd_music_started);
	RUN(test_recapsnd_pause_in_flight);
	RUN(test_recapsnd_jack_out);
	RUN(test_recapsnd_end_returns);
	RUN(test_recapsnd_window);
	RUN(test_recapsnd_skips);
}
