#include "src/library/fname.h"
#include "test.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void test_fname_check(void) {
	CHECK(fname_check("Song.flac"));
	CHECK(fname_check("a b (1)"));
	char big[300];
	memset(big, 'x', 255);
	big[255] = '\0';
	CHECK(fname_check(big));
	big[255] = 'x';
	big[256] = '\0';
	CHECK(!fname_check(big));
	const char *bad[] = {"", ".", "..", "a/b", "a\\b", "a:b", "a*b", "a?b", "a\"b", "a<b", "a>b", "a|b", "a\x01" "b"};
	for (size_t i = 0; i < sizeof bad / sizeof *bad; i++)
		CHECK(!fname_check(bad[i]));
}

/* The character rule the Rename page types with is the one fname_check holds names to. */
static void test_fname_char_ok(void) {
	CHECK(fname_char_ok('a') && fname_char_ok(' ') && fname_char_ok('.') && fname_char_ok(0xe9) && fname_char_ok(0x1f3b5));
	const uint32_t bad[] = {'/', '\\', ':', '*', '?', '"', '<', '>', '|', 0, 0x01, 0x1f, 0x7f};
	for (size_t i = 0; i < sizeof bad / sizeof *bad; i++)
		CHECK(!fname_char_ok(bad[i]));
	CHECK(fname_check("caf\xc3\xa9 \xf0\x9f\x8e\xb5")); /* multi-byte characters pass byte by byte */
	CHECK(!fname_check("a\x7f" "b"));
}

static void test_fname_taken_case_only(void) {
	char dir[] = "/tmp/r1fnameXXXXXX";
	CHECK(mkdtemp(dir) != NULL);
	char p[300];
	snprintf(p, sizeof p, "%s/abba", dir);
	int fd = open(p, O_CREAT | O_WRONLY, 0644);
	CHECK(fd >= 0);
	if (fd >= 0) close(fd);
	CHECK(fname_taken(dir, "ABBA", NULL));
	CHECK(!fname_taken(dir, "ABBA", "abba"));
	CHECK(!fname_taken(dir, "other", NULL));
	unlink(p);
	rmdir(dir);
}

static void test_fname_protected(void) {
	CHECK(fname_protected("/r", "/r/.koto"));
	CHECK(fname_protected("/r", "/r/.koto/x"));
	CHECK(!fname_protected("/r", "/r/.kotox"));
	CHECK(!fname_protected("/r", "/r/a/.koto"));
	CHECK(!fname_protected("/r", "/r"));
	CHECK(fname_protected("/r", "/r//.koto/"));
}

static void test_fname_free_bytes(void) {
	uint64_t b = 0;
	CHECK(fname_free_bytes("/tmp", &b));
	CHECK(b > 0);
	CHECK(!fname_free_bytes("/nonexistent-dir-xyz", &b));
}

/* The Rename page's list: read once, then checked as fname_taken checks the folder (ASCII case ignored, the old name
 * aside); a folder that cannot be read gives an empty list. */
static void test_fname_list(void) {
	char dir[] = "/tmp/r1fnlXXXXXX";
	CHECK(mkdtemp(dir) != NULL);
	const char *names[] = {"Song.flac", "Cover.JPG", "sub"};
	char p[300];
	for (size_t i = 0; i < 3; i++) {
		snprintf(p, sizeof p, "%s/%s", dir, names[i]);
		int fd = open(p, O_WRONLY | O_CREAT, 0644);
		CHECK(fd >= 0);
		if (fd >= 0) close(fd);
	}
	fname_list_t l;
	CHECK(fname_list_read(dir, &l) && l.n == 3);
	CHECK(fname_list_taken(&l, "song.FLAC", NULL) && fname_list_taken(&l, "cover.jpg", NULL));
	CHECK(!fname_list_taken(&l, "song.flac", "Song.flac")); /* a change of case of the old name passes */
	CHECK(fname_list_taken(&l, "COVER.jpg", "Song.flac"));
	CHECK(!fname_list_taken(&l, "Song.fla", NULL) && !fname_list_taken(&l, "x", NULL));
	/* Read once: a name made later is not seen until read again. */
	snprintf(p, sizeof p, "%s/new", dir);
	int fd = open(p, O_WRONLY | O_CREAT, 0644);
	if (fd >= 0) close(fd);
	CHECK(!fname_list_taken(&l, "NEW", NULL));
	fname_list_free(&l);
	CHECK(l.n == 0 && !l.names && !fname_list_taken(&l, "new", NULL));
	CHECK(fname_list_read(dir, &l) && fname_list_taken(&l, "NEW", NULL));
	fname_list_free(&l);
	CHECK(!fname_list_read("/nowhere/r1fnl", &l) && l.n == 0);
	fname_list_free(&l);
	char cmd[64];
	snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir);
	CHECK(system(cmd) == 0);
}

/* A copy fits with each file's cluster slack (128 KB) and an 8 MB margin; bytes past the free space never wrap. */
static void test_fname_copy_fits(void) {
	const uint64_t mb = 1024 * 1024, k128 = 128 * 1024;
	CHECK(fname_copy_fits(0, 0, 8 * mb));
	CHECK(!fname_copy_fits(0, 0, 8 * mb - 1));
	CHECK(fname_copy_fits(1, 100 * mb, 100 * mb + k128 + 8 * mb));
	CHECK(!fname_copy_fits(1, 100 * mb, 100 * mb + k128 + 8 * mb - 1));
	CHECK(fname_copy_fits(6000, 6000 * 1024, 6000 * 1024 + 6000 * k128 + 8 * mb));
	CHECK(!fname_copy_fits(6000, 6000 * 1024, 6000 * 1024 + 6000 * k128 + 8 * mb - 1));
	CHECK(!fname_copy_fits(1, UINT64_MAX, UINT64_MAX - 1));
	CHECK(!fname_copy_fits(1, UINT64_MAX - 10, UINT64_MAX));
}

void run_fname_tests(void) {
	RUN(test_fname_check);
	RUN(test_fname_char_ok);
	RUN(test_fname_taken_case_only);
	RUN(test_fname_protected);
	RUN(test_fname_free_bytes);
	RUN(test_fname_list);
	RUN(test_fname_copy_fits);
}
