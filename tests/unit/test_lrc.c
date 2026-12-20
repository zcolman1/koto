#include "src/library/lrc.h"
#include "test.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

static bool parse(const char *s, lrc_t *l) {
	return lrc_parse(s, strlen(s), l);
}

/* Line i is (ms, text). */
static bool line_is(const lrc_t *l, size_t i, int64_t ms, const char *text) {
	return i < l->n && l->lines[i].ms == ms && strcmp(l->lines[i].text, text) == 0;
}

static void test_plain(void) {
	lrc_t l;
	CHECK(parse("a\r\nb\rc\n\nd", &l));
	CHECK(!l.synced);
	CHECK(l.n == 5);
	CHECK(line_is(&l, 0, -1, "a"));
	CHECK(line_is(&l, 1, -1, "b"));
	CHECK(line_is(&l, 2, -1, "c"));
	CHECK(line_is(&l, 3, -1, ""));
	CHECK(line_is(&l, 4, -1, "d"));
	lrc_free(&l);
}

static void test_synced_forms(void) {
	lrc_t l;
	CHECK(parse("[00:01]x\n[00:02.5]y\n[01:03.250]z", &l));
	CHECK(l.synced);
	CHECK(l.n == 3);
	CHECK(line_is(&l, 0, 1000, "x"));
	CHECK(line_is(&l, 1, 2500, "y"));
	CHECK(line_is(&l, 2, 63250, "z"));
	lrc_free(&l);
}

static void test_half_rule(void) {
	lrc_t l;
	CHECK(parse("[00:01]a\n[00:02]b\nc\nd\n", &l));
	CHECK(l.synced);
	CHECK(l.n == 2);
	lrc_free(&l);
	CHECK(parse("[00:01]a\nb\nc\nd\n", &l));
	CHECK(!l.synced);
	CHECK(l.n == 4);
	CHECK(line_is(&l, 0, -1, "[00:01]a"));
	lrc_free(&l);
}

static void test_multi_tags(void) {
	lrc_t l;
	CHECK(parse("[00:05][00:01]hey", &l));
	CHECK(l.synced);
	CHECK(l.n == 2);
	CHECK(line_is(&l, 0, 1000, "hey"));
	CHECK(line_is(&l, 1, 5000, "hey"));
	lrc_free(&l);
}

static void test_offset_and_meta(void) {
	lrc_t l;
	CHECK(parse("[ar:X]\n[offset:+500]\n[00:01]a\n[00:00.2]b", &l));
	CHECK(l.synced);
	CHECK(l.n == 2);
	CHECK(line_is(&l, 0, 0, "b"));
	CHECK(line_is(&l, 1, 500, "a"));
	lrc_free(&l);
	CHECK(parse("[ar:X]\n[offset:-500]\n[00:01]a", &l));
	CHECK(l.n == 1);
	CHECK(line_is(&l, 0, 1500, "a"));
	lrc_free(&l);
}

static void test_sorted(void) {
	lrc_t l;
	CHECK(parse("[00:03]c\n[00:01]a\n[00:02]b\n[00:02]b2", &l));
	CHECK(l.n == 4);
	CHECK(line_is(&l, 0, 1000, "a"));
	CHECK(line_is(&l, 1, 2000, "b"));
	CHECK(line_is(&l, 2, 2000, "b2"));
	CHECK(line_is(&l, 3, 3000, "c"));
	lrc_free(&l);
}

static void test_caps(void) {
	lrc_t l;
	char *big = malloc(3000 * 10 + 1);
	CHECK(big != NULL);
	if (!big)
		return;
	size_t o = 0;
	for (int i = 0; i < 3000; i++)
		o += (size_t)sprintf(big + o, "[00:%02d]x\n", i % 60);
	CHECK(lrc_parse(big, o, &l));
	CHECK(l.n == LRC_MAX_LINES);
	lrc_free(&l);
	free(big);

	/* 200 KB of text: only the first 64 KB is read. */
	size_t sz = 200 * 1024;
	char *t = malloc(sz);
	CHECK(t != NULL);
	if (!t)
		return;
	memset(t, 'a', sz);
	CHECK(lrc_parse(t, sz, &l));
	CHECK(l.n == 1);
	CHECK(strlen(l.lines[0].text) == LRC_MAX_BYTES);
	lrc_free(&l);
	free(t);

	/* A NUL ends the text. */
	CHECK(lrc_parse("ab\0cd", 5, &l));
	CHECK(l.n == 1);
	CHECK(line_is(&l, 0, -1, "ab"));
	lrc_free(&l);
}

static void test_line_at(void) {
	lrc_t l;
	CHECK(parse("[00:01]a\n[00:02]b", &l));
	CHECK(lrc_line_at(&l, 500) == -1);
	CHECK(lrc_line_at(&l, 1000) == 0);
	CHECK(lrc_line_at(&l, 1999) == 0);
	CHECK(lrc_line_at(&l, 5000) == 1);
	lrc_free(&l);
	CHECK(parse("a\nb", &l));
	CHECK(lrc_line_at(&l, 5000) == -1);
	lrc_free(&l);
}

static void test_offset_after_lines(void) {
	lrc_t l;
	/* An [offset:] after the timed lines applies to them all the same. */
	CHECK(parse("[00:01]a\n[00:02]b\n[offset:+500]", &l));
	CHECK(l.synced);
	CHECK(l.n == 2);
	CHECK(line_is(&l, 0, 500, "a"));
	CHECK(line_is(&l, 1, 1500, "b"));
	lrc_free(&l);
}

static void test_offset_clamped(void) {
	lrc_t l;
	/* An absurd offset is held to an hour either way (no overflow). */
	CHECK(parse("[offset:-99999999999999999999]\n[00:01]a", &l));
	CHECK(l.n == 1);
	CHECK(line_is(&l, 0, 1000 + 3600000, "a"));
	lrc_free(&l);
	CHECK(parse("[offset:99999999999999999999]\n[00:01]a", &l));
	CHECK(line_is(&l, 0, 0, "a"));
	lrc_free(&l);
}

static void test_meta_not_counted(void) {
	lrc_t l;
	/* Metadata lines count for neither side of the half rule. */
	CHECK(parse("[ar:X]\n[ti:Y]\n[al:Z]\n[00:01]a", &l));
	CHECK(l.synced);
	CHECK(l.n == 1);
	CHECK(line_is(&l, 0, 1000, "a"));
	lrc_free(&l);
}

static void test_synced_crlf(void) {
	lrc_t l;
	CHECK(parse("[00:01]a\r\n[00:02]b\r\n", &l));
	CHECK(l.synced);
	CHECK(l.n == 2);
	CHECK(line_is(&l, 0, 1000, "a"));
	CHECK(line_is(&l, 1, 2000, "b"));
	lrc_free(&l);
}

static void test_bom_skipped(void) {
	lrc_t l;
	CHECK(parse("\xef\xbb\xbf[00:01]a", &l));
	CHECK(l.synced);
	CHECK(l.n == 1);
	CHECK(line_is(&l, 0, 1000, "a"));
	lrc_free(&l);
	CHECK(parse("\xef\xbb\xbfplain", &l));
	CHECK(!l.synced);
	CHECK(line_is(&l, 0, -1, "plain"));
	lrc_free(&l);
}

/* Enhanced (A2) LRC's word tags <mm:ss.xx> are not text in a synced line; a plain line keeps them, as other tags. */
static void test_word_tags(void) {
	lrc_t l;
	CHECK(parse("[00:01.00]<00:01.00>Hello <00:01.50>world\n[00:02.00]<00:02.00> two <00:02.50>words <00:03.00>\n"
				"[00:04.00]a<b>c <x:yz>", &l));
	CHECK(l.synced && l.n == 3);
	CHECK(line_is(&l, 0, 1000, "Hello world"));
	CHECK(line_is(&l, 1, 2000, "two words"));
	CHECK(line_is(&l, 2, 4000, "a<b>c <x:yz>")); /* (not time tags) */
	lrc_free(&l);
	CHECK(parse("<00:01.00>Hello", &l));
	CHECK(!l.synced && l.n == 1 && line_is(&l, 0, -1, "<00:01.00>Hello"));
	lrc_free(&l);
}

void run_lrc_tests(void) {
	RUN(test_plain);
	RUN(test_synced_forms);
	RUN(test_half_rule);
	RUN(test_multi_tags);
	RUN(test_offset_and_meta);
	RUN(test_sorted);
	RUN(test_caps);
	RUN(test_line_at);
	RUN(test_offset_after_lines);
	RUN(test_offset_clamped);
	RUN(test_meta_not_counted);
	RUN(test_synced_crlf);
	RUN(test_bom_skipped);
	RUN(test_word_tags);
}
