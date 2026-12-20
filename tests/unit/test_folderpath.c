#include "src/ui/folderpath.h"
#include "test.h"

#include <stdio.h>
#include <string.h>

/* The level table: children are numbered, the path follows, and up only walks levels that were
 * entered in place (the nav stack's own pops are tested in test_nav.c). */
static void test_folderpath_levels(void) {
	folderpath_t fp;
	folderpath_init(&fp, "/root/");
	CHECK(strcmp(folderpath_get(&fp), "/root") == 0);
	folderpath_enter(&fp, 0, true);
	char want[2048] = "/root";
	for (int d = 1; d <= 20; d++) {
		char name[8];
		snprintf(name, sizeof name, "d%d", d);
		int child = folderpath_child(&fp, name);
		CHECK(child == d);
		folderpath_enter(&fp, child, d <= 3); /* levels 1-3 are entries, the rest in place */
		strcat(want, "/");
		strcat(want, name);
		CHECK(strcmp(folderpath_get(&fp), want) == 0);
	}
	for (int d = 19; d >= 3; d--) {
		CHECK(folderpath_up(&fp));
		*strrchr(want, '/') = 0;
		CHECK(fp.level == d && strcmp(folderpath_get(&fp), want) == 0);
	}
	CHECK(!folderpath_up(&fp)); /* level 3 is an entry: the nav stack pops */
}

static void test_folderpath_limits(void) {
	folderpath_t fp;
	folderpath_init(&fp, "/root");
	CHECK(strcmp(folderpath_name(&fp), "Folders") == 0);
	CHECK(folderpath_child(&fp, "Music") == 1);
	folderpath_enter(&fp, 1, true);
	CHECK(strcmp(folderpath_name(&fp), "Music") == 0);
	int last = 1;
	while (folderpath_child(&fp, "x") > 0) {
		last++;
		folderpath_enter(&fp, last, true);
	}
	CHECK(last == FOLDERPATH_LEVELS - 1);
	char big[600];
	memset(big, 'z', sizeof big - 1);
	big[sizeof big - 1] = 0;
	folderpath_init(&fp, "/root");
	CHECK(folderpath_child(&fp, big) == -1); /* does not fit */
}

static void test_folderpath_slash_root(void) {
	folderpath_t fp;
	folderpath_init(&fp, "/");
	char out[32];
	CHECK(folderpath_file(&fp, "a.mp3", out, sizeof out) && strcmp(out, "/a.mp3") == 0);
	CHECK(folderpath_child(&fp, "m") == 1 && strcmp(fp.path[1], "/m") == 0);
	folderpath_init(&fp, "/card//");
	CHECK(folderpath_file(&fp, "a.mp3", out, sizeof out) && strcmp(out, "/card/a.mp3") == 0);
	CHECK(!folderpath_file(&fp, "a.mp3", out, 8));
}

void run_folderpath_tests(void) {
	RUN(test_folderpath_levels);
	RUN(test_folderpath_limits);
	RUN(test_folderpath_slash_root);
}
