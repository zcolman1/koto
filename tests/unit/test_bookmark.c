#include "src/app/bookmark.h"
#include "test.h"

#include <stdio.h>
#include <string.h>

#define NOW 1000000000LL /* any wall-clock second well past 0 */

/* Decision 3: 2 s after a pause of a minute or more, 10 s after an hour or
 * more; never below 0, and nothing when it was never paused or the clock
 * went backwards. */
static void test_bookmark_rewind(void) {
	const uint64_t pos = 100000;
	CHECK(bookmark_resume_ms(pos, NOW - 59, NOW, BOOKMARK_REWIND_SHORT) == pos);
	CHECK(bookmark_resume_ms(pos, NOW - 60, NOW, BOOKMARK_REWIND_SHORT) == pos - 2000);
	CHECK(bookmark_resume_ms(pos, NOW - 3599, NOW, BOOKMARK_REWIND_SHORT) == pos - 2000);
	CHECK(bookmark_resume_ms(pos, NOW - 3600, NOW, BOOKMARK_REWIND_SHORT) == pos - 10000);
	CHECK(bookmark_resume_ms(pos, NOW - 86400 * 30, NOW, BOOKMARK_REWIND_SHORT) == pos - 10000);
	CHECK(bookmark_resume_ms(1000, NOW - 60, NOW, BOOKMARK_REWIND_SHORT) == 0);
	CHECK(bookmark_resume_ms(5000, NOW - 3600, NOW, BOOKMARK_REWIND_SHORT) == 0);
	CHECK(bookmark_resume_ms(0, NOW - 3600, NOW, BOOKMARK_REWIND_SHORT) == 0);
	CHECK(bookmark_resume_ms(pos, 0, NOW, BOOKMARK_REWIND_SHORT) == pos); /* never paused */
	CHECK(bookmark_resume_ms(pos, NOW + 1, NOW, BOOKMARK_REWIND_SHORT) == pos); /* the clock went backwards */
	CHECK(bookmark_resume_ms(pos, NOW, NOW, BOOKMARK_REWIND_SHORT) == pos);

	CHECK(bookmark_resume_ms(pos, NOW - 86400, NOW, BOOKMARK_REWIND_OFF) == pos);
	CHECK(bookmark_resume_ms(pos, NOW - 59, NOW, BOOKMARK_REWIND_LONG) == pos);
	CHECK(bookmark_resume_ms(pos, NOW - 60, NOW, BOOKMARK_REWIND_LONG) == pos - 10000);
	CHECK(bookmark_resume_ms(pos, NOW - 3600, NOW, BOOKMARK_REWIND_LONG) == pos - 30000);
	CHECK(bookmark_resume_ms(20000, NOW - 3600, NOW, BOOKMARK_REWIND_LONG) == 0);
	for (int i = 0; i < BOOKMARK_REWIND_COUNT; i++) CHECK(bookmark_rewind_parse(bookmark_rewind_name((bookmark_rewind_t)i)) == (bookmark_rewind_t)i);
	CHECK(bookmark_rewind_parse(NULL) == BOOKMARK_REWIND_SHORT && bookmark_rewind_parse("x") == BOOKMARK_REWIND_SHORT);
}

/* Decision 4: within the last 30 s of the last file. */
static void test_bookmark_finished(void) {
	CHECK(bookmark_finished(2, 3, 570001, 600000));
	CHECK(!bookmark_finished(2, 3, 569999, 600000));
	CHECK(bookmark_finished(2, 3, 600000, 600000));
	CHECK(bookmark_finished(2, 3, 700000, 600000)); /* past the end */
	CHECK(bookmark_finished(0, 1, 590000, 600000)); /* a single .m4b */
	/* Not the last file: never. */
	CHECK(!bookmark_finished(0, 3, 599999, 600000));
	CHECK(!bookmark_finished(1, 3, 600000, 600000));
	/* An unknown length: never. */
	CHECK(!bookmark_finished(2, 3, 0, 0));
	CHECK(!bookmark_finished(2, 3, 590000, 0));
	/* A last file shorter than 30 s is finished anywhere in it. */
	CHECK(bookmark_finished(1, 2, 0, 20000));
	/* No files, or an index past them. */
	CHECK(!bookmark_finished(0, 0, 590000, 600000));
	CHECK(!bookmark_finished(3, 3, 590000, 600000));
}

/* Ruling (3b-ii final review): only a natural drain on the last file
 * finishes a book at its queue's end. */
static void test_bookmark_end_finishes(void) {
	CHECK(bookmark_end_finishes(true, false, 2, 3)); /* the last file played to its end */
	CHECK(bookmark_end_finishes(true, false, 0, 1)); /* a single .m4b */
	/* Next on the last file, or nothing more would open: not a drain. */
	CHECK(!bookmark_end_finishes(false, false, 2, 3));
	CHECK(!bookmark_end_finishes(false, false, 0, 1));
	/* A read error ended the last file. */
	CHECK(!bookmark_end_finishes(false, true, 2, 3));
	CHECK(!bookmark_end_finishes(true, true, 2, 3));
	/* Drained, but not on the book's last file (not the book's order). */
	CHECK(!bookmark_end_finishes(true, false, 1, 3));
	CHECK(!bookmark_end_finishes(true, false, -1, 3));
	CHECK(!bookmark_end_finishes(true, false, 3, 3));
	CHECK(!bookmark_end_finishes(true, false, 0, 0));
}

static userdata_book_t saved_at(const char *file, uint64_t pos_ms, int64_t paused_at, bool finished) {
	userdata_book_t b;
	memset(&b, 0, sizeof b);
	snprintf(b.file, sizeof b.file, "%s", file);
	b.pos_ms = pos_ms;
	b.paused_at = paused_at;
	b.played_at = paused_at ? paused_at : NOW - 10;
	b.finished = finished;
	return b;
}

static void test_bookmark_start(void) {
	char a[] = "Audiobooks/B/01.mp3", b[] = "Audiobooks/B/02.mp3", c[] = "Audiobooks/B/03.mp3";
	char *rels[] = {a, b, c};
	size_t index = 99;
	uint64_t pos = 99;

	/* The saved file is at index 2: start there, rewound for a 2-minute pause. */
	userdata_book_t s = saved_at("Audiobooks/B/03.mp3", 125000, NOW - 120, false);
	bookmark_start(&s, true, rels, 3, NOW, BOOKMARK_REWIND_SHORT, &index, &pos);
	CHECK(index == 2 && pos == 123000);
	/* Saved while playing (no pause recorded): the exact place. */
	s = saved_at("Audiobooks/B/02.mp3", 4000, 0, false);
	bookmark_start(&s, true, rels, 3, NOW, BOOKMARK_REWIND_SHORT, &index, &pos);
	CHECK(index == 1 && pos == 4000);

	/* The saved file is gone from the book: its start. */
	s = saved_at("Audiobooks/B/04.mp3", 125000, NOW - 120, false);
	index = pos = 99;
	bookmark_start(&s, true, rels, 3, NOW, BOOKMARK_REWIND_SHORT, &index, &pos);
	CHECK(index == 0 && pos == 0);
	/* A file of the same name elsewhere does not match. */
	s = saved_at("Other/03.mp3", 125000, 0, false);
	index = pos = 99;
	bookmark_start(&s, true, rels, 3, NOW, BOOKMARK_REWIND_SHORT, &index, &pos);
	CHECK(index == 0 && pos == 0);
	/* A NULL entry (a path outside the root) matches nothing. */
	char *holes[] = {a, NULL, c};
	s = saved_at("Audiobooks/B/03.mp3", 7000, 0, false);
	bookmark_start(&s, true, holes, 3, NOW, BOOKMARK_REWIND_SHORT, &index, &pos);
	CHECK(index == 2 && pos == 7000);

	/* A finished book starts over. */
	s = saved_at("Audiobooks/B/03.mp3", 590000, NOW - 120, true);
	index = pos = 99;
	bookmark_start(&s, true, rels, 3, NOW, BOOKMARK_REWIND_SHORT, &index, &pos);
	CHECK(index == 0 && pos == 0);

	/* Nothing saved. */
	index = pos = 99;
	bookmark_start(NULL, false, rels, 3, NOW, BOOKMARK_REWIND_SHORT, &index, &pos);
	CHECK(index == 0 && pos == 0);
	s = saved_at("Audiobooks/B/03.mp3", 125000, 0, false);
	index = pos = 99;
	bookmark_start(&s, false, rels, 3, NOW, BOOKMARK_REWIND_SHORT, &index, &pos); /* have false: s is ignored */
	CHECK(index == 0 && pos == 0);
	/* An empty book. */
	index = pos = 99;
	bookmark_start(&s, true, NULL, 0, NOW, BOOKMARK_REWIND_SHORT, &index, &pos);
	CHECK(index == 0 && pos == 0);
}

/* Two bookmarks within 2 s in one file are one place. */
static void test_bookmark_near(void) {
	CHECK(bookmark_near(0, 1000, 0, 3000));
	CHECK(!bookmark_near(0, 1000, 0, 3001));
	CHECK(bookmark_near(0, 3000, 0, 1000));
	CHECK(!bookmark_near(0, 3001, 0, 1000));
	CHECK(!bookmark_near(0, 1000, 1, 1000));
}

static void test_bookmark_order(void) {
	CHECK(bookmark_place_cmp(0, 5000, 1, 0) < 0);
	CHECK(bookmark_place_cmp(1, 0, 0, 999999) > 0);
	CHECK(bookmark_place_cmp(1, 100, 1, 200) < 0);
	CHECK(bookmark_place_cmp(1, 200, 1, 100) > 0);
	CHECK(bookmark_place_cmp(2, 300, 2, 300) == 0);
}

static void test_bookmark_clamp(void) {
	CHECK(bookmark_clamp_ms(5000, 0, 10000) == 5000);
	CHECK(bookmark_clamp_ms(12000, 0, 10000) == 0);
	CHECK(bookmark_clamp_ms(10000, 4000, 6000) == 4000);
	CHECK(bookmark_clamp_ms(12000, 0, 0) == 12000);
}

void run_bookmark_tests(void) {
	RUN(test_bookmark_rewind);
	RUN(test_bookmark_finished);
	RUN(test_bookmark_end_finishes);
	RUN(test_bookmark_start);
	RUN(test_bookmark_near);
	RUN(test_bookmark_order);
	RUN(test_bookmark_clamp);
}
