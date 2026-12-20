#include "src/library/text.h"
#include "test.h"

#include <string.h>

static bool key_is(const char *in, bool strip, const char *want) {
	char out[256];
	size_t n = lib_sortkey(in, strip, out, sizeof out);
	bool ok = n == strlen(want) && strcmp(out, want) == 0;
	if (!ok)
		fprintf(stderr, "sortkey(\"%s\") = \"%s\", want \"%s\"\n", in, out, want);
	return ok;
}

static int key_cmp(const char *a, const char *b) {
	char ka[256], kb[256];
	lib_sortkey(a, true, ka, sizeof ka);
	lib_sortkey(b, true, kb, sizeof kb);
	return strcmp(ka, kb); /* strcmp compares as unsigned char: bytewise */
}

static void test_sortkey(void) {
	CHECK(key_is("The Beatles", true, "beatles"));
	CHECK(key_is("The Beatles", false, "the beatles"));
	CHECK(key_is("A", true, "a"));
	CHECK(key_is("a Tribe", true, "tribe"));
	CHECK(key_is("An", true, "an"));
	CHECK(key_is("An Ode", true, "ode"));
	CHECK(key_is("Theory", true, "theory"));
	CHECK(key_is("Étienne", true, "etienne"));
	CHECK(key_is("Straße", true, "strasse"));
	CHECK(key_is("Æsir Øresund Łódź", true, "aesir oresund lodz"));
	CHECK(key_is("Žluťoučký kůň", true, "zlutoucky kun"));
	CHECK(key_is("(What's the Story)", true, "what's the story)"));
	CHECK(key_is("...And Justice", true, "and justice"));
	CHECK(key_is("周杰伦", true, "周杰伦"));
	CHECK(key_is("a × b", false, "a × b")); /* not a letter: kept */
	CHECK(key_is("", true, "\xff"));
	CHECK(key_is("!?", true, "\xff"));
	CHECK(key_is("The", true, "the"));
	CHECK(key_is("The !", true, "the !")); /* nothing follows but punctuation */
	CHECK(key_cmp("10cc", "abba") < 0);
	CHECK(key_cmp("周杰伦", "zz") > 0);
	CHECK(key_cmp("", "周杰伦") > 0);
	CHECK(key_cmp("Zebra", "abba") > 0);

	/* Cut on a character boundary. */
	char out[5];
	CHECK(lib_sortkey("ab周", true, out, sizeof out) == 2 && strcmp(out, "ab") == 0);
	CHECK(lib_sortkey("abcß", true, out, sizeof out) == 3 && strcmp(out, "abc") == 0); /* ss is not split */
	CHECK(lib_sortkey("abß", true, out, sizeof out) == 4 && strcmp(out, "abss") == 0);
	CHECK(lib_sortkey("", true, out, 1) == 0 && out[0] == '\0');
}

/* The rule the library's keys follow: articles stripped by default, kept when it is off. */
static void test_sortkey_rule(void) {
	char out[64];
	CHECK(lib_strip_articles());
	lib_set_strip_articles(false);
	CHECK(!lib_strip_articles());
	lib_sortkey("The Beatles", lib_strip_articles(), out, sizeof out);
	CHECK(strncmp(out, "the", 3) == 0);
	lib_set_strip_articles(true);
	lib_sortkey("The Beatles", lib_strip_articles(), out, sizeof out);
	CHECK(strncmp(out, "beatles", 7) == 0);
}

static void test_foldkey(void) {
	char out[16];
	CHECK(lib_foldkey("The %Été_", out, sizeof out) == 9 && strcmp(out, "the %ete_") == 0);
	CHECK(lib_foldkey("  'A", out, sizeof out) == 4 && strcmp(out, "  'a") == 0);
	CHECK(lib_foldkey("", out, sizeof out) == 0 && out[0] == '\0');
	CHECK(lib_foldkey(NULL, out, sizeof out) == 0 && out[0] == '\0');
	CHECK(lib_foldkey("ab\xc3\xa9", out, 3) == 2 && strcmp(out, "ab") == 0); /* é folds to one byte, but does not fit */
	CHECK(lib_foldkey("abc", out, 0) == 0);
}

static void test_is_book(void) {
	CHECK(lib_is_book("Books/x.M4B", ""));
	CHECK(lib_is_book("Books/x.m4b", NULL));
	CHECK(lib_is_book("Music/x.m4a", "audiobook"));
	CHECK(lib_is_book("Music/x.m4a", "AudioBook"));
	CHECK(lib_is_book("audiobooks/x/y.m4a", ""));
	CHECK(lib_is_book("AUDIOBOOKS/y.mp3", "Rock"));
	CHECK(!lib_is_book("Music/Audiobooks/y.m4a", ""));
	CHECK(!lib_is_book("Audiobooks", ""));
	CHECK(!lib_is_book("Music/x.m4a", "Rock"));
	CHECK(!lib_is_book("Music/m4b", ""));
}

static void test_album_identity(void) {
	char id[128];
	lib_album_identity("One", "A", "Music/One", id, sizeof id);
	CHECK(strcmp(id, "a\x1fOne\x1f" "A") == 0);
	lib_album_identity("Hits", "", "Music/Hits", id, sizeof id);
	CHECK(strcmp(id, "f\x1fHits\x1fMusic/Hits") == 0);
	lib_album_identity("", "A", "Untagged", id, sizeof id);
	CHECK(strcmp(id, "f\x1f\x1fUntagged") == 0);
	char small[7];
	lib_album_identity("ab周", "x", "", small, sizeof small); /* 6 bytes: "周" would end at the 7th */
	CHECK(strcmp(small, "a\x1f" "ab") == 0);
}

static void test_format_strings(void) {
	char f[24];
	lib_format(f, sizeof f, "FLAC", 16, 44100, 0);
	CHECK(strcmp(f, "FLAC 16/44.1") == 0);
	lib_format(f, sizeof f, "FLAC", 24, 96000, 0);
	CHECK(strcmp(f, "FLAC 24/96") == 0);
	lib_format(f, sizeof f, "AAC", 0, 44100, 320);
	CHECK(strcmp(f, "AAC 320k") == 0);
	lib_format(f, sizeof f, "WAV", 16, 48000, 1536);
	CHECK(strcmp(f, "WAV 16/48") == 0);
	lib_format(f, sizeof f, "FLAC", 24, 176400, 0);
	CHECK(strcmp(f, "FLAC 24/176.4") == 0);
	lib_format(f, sizeof f, "MP3", 0, 22050, 0);
	CHECK(strcmp(f, "MP3") == 0);
	/* DSD by its rate (bits 1), not "DSD 1/2822.4" */
	lib_format(f, sizeof f, "DSD", 1, 2822400, 0);
	CHECK(strcmp(f, "DSD64") == 0);
	lib_format(f, sizeof f, "DSD", 1, 5644800, 0);
	CHECK(strcmp(f, "DSD128") == 0);
	lib_format(f, sizeof f, "DSD", 1, 11289600, 0);
	CHECK(strcmp(f, "DSD") == 0);
}

/* A series part's sort value: its leading decimal number. */
static bool num_is(const char *part, double want) {
	double v = -99;
	bool ok = lib_series_num(part, &v) && v == want;
	if (!ok)
		fprintf(stderr, "series_num(\"%s\") = %g, want %g\n", part, v, want);
	return ok;
}

static void test_series_num(void) {
	CHECK(num_is("2/5", 2));
	CHECK(num_is("1.5", 1.5));
	CHECK(num_is(" 3 ", 3));
	CHECK(num_is("0", 0));
	CHECK(num_is("10", 10));
	CHECK(num_is("12.25 (special)", 12.25));
	double v = 7;
	CHECK(!lib_series_num("", &v));
	CHECK(!lib_series_num("Book Two", &v));
	CHECK(!lib_series_num("-1", &v));
	CHECK(!lib_series_num(".5", &v));
	CHECK(!lib_series_num(NULL, &v));
}

static bool lead_is(const char *part, const char *want) {
	char out[48];
	memset(out, 'x', sizeof out);
	lib_series_lead(part, out, sizeof out);
	bool ok = strcmp(out, want) == 0;
	if (!ok)
		fprintf(stderr, "series_lead(\"%s\") = \"%s\", want \"%s\"\n", part, out, want);
	return ok;
}

static void test_series_lead(void) {
	CHECK(lead_is("2/5", "Book 2"));
	CHECK(lead_is("1.5", "Book 1.5"));
	CHECK(lead_is("Two", "Book Two"));
	CHECK(lead_is("0", "Book 0"));
	CHECK(lead_is(" 3 ", "Book 3"));
	CHECK(lead_is("", ""));
	CHECK(lead_is(NULL, ""));
	CHECK(lead_is("Book Two", "Book Two"));
	char small[7];
	lib_series_lead("12345", small, sizeof small); /* cut to fit */
	CHECK(strcmp(small, "Book 1") == 0);
	lib_series_lead("周周", small, sizeof small); /* "Book " and a whole character only */
	CHECK(strcmp(small, "Book ") == 0);
}

static void test_library_dirs(void) {
	char buf[LIB_DIR_MAX];
	lib_music_dir(buf, sizeof buf);
	CHECK(strcmp(buf, "") == 0);
	lib_books_dir(buf, sizeof buf);
	CHECK(strcmp(buf, "Audiobooks") == 0);

	lib_set_music_dir("/Music/FLAC/");
	lib_music_dir(buf, sizeof buf);
	CHECK(strcmp(buf, "Music/FLAC") == 0);
	lib_set_music_dir("../escape");
	lib_music_dir(buf, sizeof buf);
	CHECK(strcmp(buf, "") == 0);

	lib_set_books_dir("Books/Spoken/");
	lib_books_dir(buf, sizeof buf);
	CHECK(strcmp(buf, "Books/Spoken") == 0);
	CHECK(lib_is_book("books/spoken/ch1.mp3", "Rock"));
	CHECK(!lib_is_book("Audiobooks/ch1.mp3", "Rock"));
	CHECK(lib_is_book("Audiobooks/ch1.m4b", "")); /* .m4b is still a book */

	lib_set_books_dir("");
	lib_books_dir(buf, sizeof buf);
	CHECK(strcmp(buf, "") == 0);
	CHECK(!lib_is_book("Audiobooks/ch1.mp3", ""));
	CHECK(lib_is_book("Any/ch1.mp3", "Audiobook"));

	/* Restore defaults for later suites. */
	lib_set_music_dir("");
	lib_set_books_dir("Audiobooks");
}

void run_text_tests(void) {
	RUN(test_sortkey);
	RUN(test_sortkey_rule);
	RUN(test_foldkey);
	RUN(test_is_book);
	RUN(test_library_dirs);
	RUN(test_album_identity);
	RUN(test_format_strings);
	RUN(test_series_num);
	RUN(test_series_lead);
}
