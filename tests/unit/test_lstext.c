/* What the LocalSend sheet and its finished page say (lsrules.h); the folder and Wi-Fi rules are test_lsend.c's. */
#include "src/app/lsrules.h"
#include "src/core/utf8.h"
#include "test.h"

#include <stdio.h>
#include <string.h>

#define KB 1024ull
#define MB (1024ull * KB)
#define GB (1024ull * MB)
#define DOT " \xC2\xB7 "
#define SEP " \xE2\x80\xBA "
#define ELLIPSIS "\xE2\x80\xA6"

static bool size_is(uint64_t bytes, const char *want) {
	char out[32];
	ls_size_text(bytes, out, sizeof out);
	return strcmp(out, want) == 0;
}

static void test_ls_size_text(void) {
	CHECK(size_is(0, "0 B"));
	CHECK(size_is(KB - 1, "1023 B"));
	CHECK(size_is(KB, "1 KB"));
	CHECK(size_is(KB + 511, "1 KB"));
	CHECK(size_is(KB + 512, "2 KB"));
	/* what would round to 1024 of a unit is 1 of the next */
	CHECK(size_is(MB - 513, "1023 KB"));
	CHECK(size_is(MB - 512, "1 MB"));
	CHECK(size_is(GB - MB / 2 - 1, "1023 MB"));
	CHECK(size_is(GB - MB / 2, "1.0 GB"));
	CHECK(size_is(GB + GB / 4, "1.2 GB"));
	CHECK(size_is(200 * GB, "200.0 GB"));
}

static bool label_is(const char *rel, const char *want) {
	char out[128];
	ls_folder_label(rel, out, sizeof out);
	return strcmp(out, want) == 0;
}

static void test_ls_folder_label(void) {
	CHECK(label_is("", "SD card"));
	CHECK(label_is("/", "SD card"));
	CHECK(label_is("Music", "Music"));
	CHECK(label_is("Music/New", "Music" SEP "New"));
	CHECK(label_is("/Music//New/", "Music" SEP "New"));
	CHECK(label_is("100%s/a", "100%s" SEP "a"));
}

/* However small the buffer, a label is valid UTF-8 and the start of the whole one. */
static void test_ls_folder_label_cut(void) {
	const char *rel = "M\xC3\xBCsik/\xE6\x97\xA5\xE6\x9C\xAC/\xF0\x9F\x8E\xB5";
	char full[128], out[128];
	ls_folder_label(rel, full, sizeof full);
	for (size_t cap = 1; cap <= strlen(full) + 1; cap++) {
		memset(out, '#', sizeof out);
		ls_folder_label(rel, out, cap);
		CHECK(strlen(out) < cap && out[cap] == '#');
		CHECK(utf8_valid((const uint8_t *)out, strlen(out)));
		CHECK(strncmp(out, full, strlen(out)) == 0);
	}
	CHECK(strcmp(out, full) == 0);
}

static bool body_is(const char *const *names, size_t n, int count, uint64_t bytes, uint64_t free_bytes, const char *want) {
	char out[640];
	size_t len = ls_offer_body(names, n, count, bytes, free_bytes, out, sizeof out);
	return len == strlen(out) && strcmp(out, want) == 0;
}

static void test_ls_offer_body(void) {
	const char *one[] = {"a.flac"};
	CHECK(body_is(one, 1, 1, 34 * MB, GB, "1 file" DOT "34 MB\na.flac"));
	/* a folder once, with its files; another whose name only starts the same is its own */
	const char *folders[] = {"Album/01.flac", "Album 2/01.flac", "Album/CD2/02.flac", "x.mp3", "Win\\1.mp3"};
	CHECK(body_is(folders, 5, 5, 5 * MB, GB,
		"5 files" DOT "5 MB\nAlbum/ (2 files)\nAlbum 2/ (1 file)\nx.mp3\nWin/ (1 file)"));
	/* four are named; the rest are counted, a folder as one */
	const char *six[] = {"1", "2", "3", "4", "f/5", "f/6"};
	CHECK(body_is(six, 4, 4, KB, GB, "4 files" DOT "1 KB\n1\n2\n3\n4"));
	CHECK(body_is(six, 6, 6, KB, GB, "6 files" DOT "1 KB\n1\n2\n3\n4\nand 1 more"));
	/* files past the names sent count too */
	CHECK(body_is(six, 6, 16, KB, GB, "16 files" DOT "1 KB\n1\n2\n3\n4\nand 11 more"));
	CHECK(body_is(one, 1, 3, KB, GB, "3 files" DOT "1 KB\na.flac\nand 2 more"));
	/* the card's 16 MB reserve is not to be filled */
	CHECK(body_is(one, 1, 1, 84 * MB, 100 * MB, "1 file" DOT "84 MB\na.flac"));
	CHECK(body_is(one, 1, 1, 84 * MB + 1, 100 * MB,
		"1 file" DOT "84 MB\na.flac\nNot enough space: needs 84 MB, 100 MB free"));
}

/* A name too long for the sheet ends in an ellipsis after its last whole character: no U+FFFD that is not its own. */
static void test_ls_offer_body_long_names(void) {
	static const char *const chars[] = {"x", "\xC3\xA9", "\xE6\x97\xA5", "\xF0\x9F\x8E\xB5"};
	for (size_t c = 0; c < sizeof chars / sizeof chars[0]; c++) {
		size_t w = strlen(chars[c]);
		for (size_t lead = 0; lead < 4; lead++) {
			char name[256] = "", want[320], out[640];
			memset(name, 'a', lead);
			size_t len = lead;
			while (len + w < 200) memcpy(name + len, chars[c], w), len += w;
			name[len] = '\0';
			size_t kept = lead + (96 - lead) / w * w;
			const char *names[] = {name};
			snprintf(want, sizeof want, "1 file" DOT "1 KB\n%.*s" ELLIPSIS, (int)kept, name);
			ls_offer_body(names, 1, 1, KB, GB, out, sizeof out);
			CHECK(strcmp(out, want) == 0);
			/* and a folder's */
			strcpy(name + len, "/1.mp3");
			snprintf(want, sizeof want, "1 file" DOT "1 KB\n%.*s" ELLIPSIS "/ (1 file)", (int)kept, name);
			ls_offer_body(names, 1, 1, KB, GB, out, sizeof out);
			CHECK(strcmp(out, want) == 0);
		}
	}
	char name[128], out[640]; /* 96 bytes is not too long */
	memset(name, 'a', 96);
	name[96] = '\0';
	const char *names[] = {name};
	ls_offer_body(names, 1, 1, KB, GB, out, sizeof out);
	CHECK(!strstr(out, ELLIPSIS) && strstr(out, name));
	/* bytes that are no UTF-8 at all still show as something */
	memset(name, 0x80, 120);
	name[120] = '\0';
	ls_offer_body(names, 1, 1, KB, GB, out, sizeof out);
	CHECK(utf8_valid((const uint8_t *)out, strlen(out)) && strstr(out, "\xEF\xBF\xBD"));
}

static bool result_is(int received, int failed, int skipped, const char *reason, const char *alias, const char *want) {
	char out[160];
	ls_result_text(received, failed, skipped, reason, alias, out, sizeof out);
	return strcmp(out, want) == 0;
}

static void test_ls_result_text(void) {
	CHECK(result_is(1, 0, 0, "", "Phone", "Received 1 file"));
	CHECK(result_is(12, 0, 0, "", "Phone", "Received 12 files"));
	CHECK(result_is(3, 0, 9, "", "Phone", "Received 3 files, 9 skipped"));
	CHECK(result_is(0, 0, 12, "", "Phone", "Skipped 12 files (already there)"));
	CHECK(result_is(8, 2, 0, "", "Phone", "8 of 10 received"));
	CHECK(result_is(0, 2, 1, "", "Phone", "0 of 2 received, 1 skipped"));
	/* why it ended early comes before any count */
	CHECK(result_is(3, 2, 1, "cancelled", "Phone", "Cancelled"));
	CHECK(result_is(3, 2, 1, "card_full", "Phone", "Card full"));
	CHECK(result_is(3, 2, 1, "sender_cancelled", "Phone", "Phone cancelled"));
	CHECK(result_is(3, 2, 1, "sender_cancelled", "", "The sender cancelled"));
	CHECK(result_is(3, 2, 1, "sender_cancelled", NULL, "The sender cancelled"));
}

static void test_ls_existing(void) {
	CHECK(ls_existing_parse(NULL) == UI_LS_SKIP && ls_existing_parse("") == UI_LS_SKIP);
	CHECK(ls_existing_parse("Replace") == UI_LS_SKIP); /* never overwrite on a value not known */
	static const ui_ls_existing_t all[] = {UI_LS_KEEP, UI_LS_REPLACE, UI_LS_SKIP};
	for (size_t i = 0; i < 3; i++) CHECK(ls_existing_parse(ls_existing_name(all[i])) == all[i]);
}

void run_lstext_tests(void) {
	RUN(test_ls_size_text);
	RUN(test_ls_folder_label);
	RUN(test_ls_folder_label_cut);
	RUN(test_ls_offer_body);
	RUN(test_ls_offer_body_long_names);
	RUN(test_ls_result_text);
	RUN(test_ls_existing);
}
