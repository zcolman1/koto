#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "src/app/folder.h"
#include "tests/unit/test.h"

static void touch(const char *dir, const char *name) {
	char p[512];
	snprintf(p, sizeof p, "%s/%s", dir, name);
	FILE *f = fopen(p, "w");
	if (f) fclose(f);
}

static void put(const char *dir, const char *name, const void *data, size_t n) {
	char p[512];
	snprintf(p, sizeof p, "%s/%s", dir, name);
	FILE *f = fopen(p, "wb");
	CHECK(f && fwrite(data, 1, n, f) == n);
	if (f) fclose(f);
}

/* An Ogg page whose first packet is Ogg FLAC's: neither Vorbis nor Opus. */
static const unsigned char OGG_FLAC[] = {'O', 'g', 'g', 'S', 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0,
										 0, 0, 0, 0, 1, 13, 0x7f, 'F', 'L', 'A', 'C', 1, 0, 0, 1, 'f', 'L', 'a', 'C'};

/* What the Folders list shows (media_kind_of): by extension, by content
 * for an Ogg or a file without one. */
static void test_folder_lists_supported_sorted(void) {
	char dir[] = "/tmp/r1folderXXXXXX";
	CHECK(mkdtemp(dir) != NULL);
	touch(dir, "b.FLAC");
	touch(dir, "a.mp3");
	touch(dir, ".hidden.wav");
	touch(dir, "c.txt");
	put(dir, "e.oga", OGG_FLAC, sizeof OGG_FLAC);
	put(dir, "f", "fLaC", 4);
	char sub[512];
	snprintf(sub, sizeof sub, "%s/d.wav", dir);
	CHECK(mkdir(sub, 0700) == 0);

	char **paths = NULL;
	size_t n = folder_list(dir, &paths);
	CHECK(n == 3);
	if (n == 3) {
		char want[512];
		snprintf(want, sizeof want, "%s/a.mp3", dir);
		CHECK(strcmp(paths[0], want) == 0);
		snprintf(want, sizeof want, "%s/b.FLAC", dir);
		CHECK(strcmp(paths[1], want) == 0);
		snprintf(want, sizeof want, "%s/f", dir);
		CHECK(strcmp(paths[2], want) == 0);
	}
	folder_free(paths, n);

	/* A missing folder and an empty result are both zero files. */
	paths = (char **)1;
	CHECK(folder_list("/nonexistent/r1player", &paths) == 0);
	CHECK(paths == NULL);
	folder_free(paths, 0);

	char cmd[600];
	snprintf(cmd, sizeof cmd, "rm -rf %s", dir);
	CHECK(system(cmd) == 0);
}

void run_folder_tests(void) {
	RUN(test_folder_lists_supported_sorted);
}
