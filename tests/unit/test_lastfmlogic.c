#include "src/app/lastfmlogic.h"
#include "test.h"

#include <stdio.h>
#include <string.h>

static void test_lf_play(void) {
	CHECK(lf_play(0) == LF_PLAY_SENT);
	for (int code = 1; code <= 4; code++)
		CHECK(lf_play(code) == LF_PLAY_REJECTED);
	CHECK(lf_play(99) == LF_PLAY_REJECTED);
	CHECK(lf_play(5) == LF_PLAY_DAILY_LIMIT);
}

static void test_lf_after_error(void) {
	CHECK(lf_after_error("lastfm", "9: Invalid session key", 50) == LF_NEXT_STALE);
	CHECK(lf_after_error("lastfm", "6: Invalid parameters", 50) == LF_NEXT_SINGLY);
	CHECK(lf_after_error("lastfm", "6: Invalid parameters", 2) == LF_NEXT_SINGLY);
	CHECK(lf_after_error("lastfm", "6: Invalid parameters", 1) == LF_NEXT_DROP_ONE);
	CHECK(lf_after_error("lastfm", "11: x", 50) == LF_NEXT_UNREACHABLE);
	CHECK(lf_after_error("lastfm", "16: x", 50) == LF_NEXT_UNREACHABLE);
	CHECK(lf_after_error("lastfm", "29: x", 50) == LF_NEXT_UNREACHABLE);
	CHECK(lf_after_error("network", "connect failed", 50) == LF_NEXT_UNREACHABLE);
	CHECK(lf_after_error("malformed", "", 50) == LF_NEXT_UNREACHABLE);
	CHECK(lf_after_error("lastfm", "no number here", 50) == LF_NEXT_UNREACHABLE);
	CHECK(lf_after_error("lastfm", "", 50) == LF_NEXT_UNREACHABLE);
	CHECK(lf_after_error("lastfm", NULL, 50) == LF_NEXT_UNREACHABLE);
	CHECK(lf_after_error(NULL, NULL, 50) == LF_NEXT_UNREACHABLE);
	CHECK(lf_after_error("lastfm", "10: x", 50) == LF_NEXT_REFUSED);
	CHECK(lf_after_error("lastfm", "13: x", 50) == LF_NEXT_REFUSED);
	CHECK(lf_after_error("lastfm", "26: x", 50) == LF_NEXT_REFUSED);
	CHECK(lf_after_error("no_key", "", 50) == LF_NEXT_NO_KEY);
}

static void test_lf_may_start(void) {
	/* automatic: waiting, session, not stale, not sending, connected, not downloading */
	CHECK(lf_may_start(true, true, true, false, false, true, false));
	CHECK(!lf_may_start(true, false, true, false, false, true, false));
	CHECK(!lf_may_start(true, true, false, false, false, true, false));
	CHECK(!lf_may_start(true, true, true, true, false, true, false));
	CHECK(!lf_may_start(true, true, true, false, true, true, false));
	CHECK(!lf_may_start(true, true, true, false, false, false, false));
	CHECK(!lf_may_start(true, true, true, false, false, true, true));
	/* by hand: the same but for the connection and the download */
	CHECK(lf_may_start(false, true, true, false, false, true, false));
	CHECK(lf_may_start(false, true, true, false, false, false, true));
	CHECK(!lf_may_start(false, false, true, false, false, true, false));
	CHECK(!lf_may_start(false, true, false, false, false, true, false));
	CHECK(!lf_may_start(false, true, true, true, false, true, false));
	CHECK(!lf_may_start(false, true, true, false, true, true, false));
}

static void test_lf_started(void) {
	CHECK(lf_started(1000, 300000) == 700);
	CHECK(lf_started(1000, 300999) == 700); /* whole seconds */
	CHECK(lf_started(100, 300000) == 0);    /* a clock behind the time listened clamps */
	CHECK(lf_started(300, 300000) == 0);
	CHECK(lf_started(-5, 0) == 0);
}

static ud_scrobble_t row(int64_t id, const char *artist, const char *title, const char *album) {
	ud_scrobble_t r;
	memset(&r, 0, sizeof r);
	r.id = id;
	snprintf(r.artist, sizeof r.artist, "%s", artist);
	snprintf(r.title, sizeof r.title, "%s", title);
	snprintf(r.album, sizeof r.album, "%s", album);
	r.started = 1700000000 + id;
	r.duration_s = 200;
	return r;
}

static void test_lf_batch_json(void) {
	ud_scrobble_t rows[2] = {
		row(7, "Beyonc\xC3\xA9 & \"Jay\"", "back\\slash", "Lemonade"),
		row(8, "B", "T\tab\n", ""),
	};
	char out[1024];
	CHECK(lf_batch_json("SK123", rows, 2, out, sizeof out) == 2);
	CHECK(strcmp(out,
				 "SK123\n"
				 "{\"id\":7,\"artist\":\"Beyonc\xC3\xA9 & \\\"Jay\\\"\",\"title\":\"back\\\\slash\",\"album\":\"Lemonade\","
				 "\"started\":1700000007,\"duration_s\":200}\n"
				 "{\"id\":8,\"artist\":\"B\",\"title\":\"T\\u0009ab\\u000a\",\"album\":\"\","
				 "\"started\":1700000008,\"duration_s\":200}\n") == 0);
	CHECK(strstr(out, "SK123") == out && strstr(out + 1, "SK123") == NULL);

	/* a small cap: whole lines only */
	const char *l1 = strchr(out, '\n') + 1;
	const char *l2 = strchr(l1, '\n') + 1;
	size_t one = (size_t)(l2 - out);
	char small[1024];
	memset(small, 'x', sizeof small);
	CHECK(lf_batch_json("SK123", rows, 2, small, one + 1) == 1);
	CHECK(strlen(small) == one && memcmp(small, out, one) == 0);
	CHECK(lf_batch_json("SK123", rows, 2, small, one) == 0); /* no room for the NUL */
	CHECK(lf_batch_json("SK123", rows, 2, small, 7) == 0);   /* the session line alone fits: no play */
	CHECK(lf_batch_json("SK123", rows, 2, small, 3) == 0);
	CHECK(lf_batch_json("SK123", rows, 0, small, sizeof small) == 0);
}

void run_lastfmlogic_tests(void) {
	RUN(test_lf_play);
	RUN(test_lf_after_error);
	RUN(test_lf_may_start);
	RUN(test_lf_started);
	RUN(test_lf_batch_json);
}
