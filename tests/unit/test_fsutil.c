#define _GNU_SOURCE
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "src/core/fsutil.h"
#include "tests/unit/test.h"

static char root[64], old[128], new_dir[128];

static void setup(void) {
	snprintf(root, sizeof root, "/tmp/r1fsutilXXXXXX");
	CHECK(mkdtemp(root) != NULL);
	snprintf(old, sizeof old, "%s/r1player", root);
	snprintf(new_dir, sizeof new_dir, "%s/koto", root);
}

static void teardown(void) {
	char cmd[200];
	snprintf(cmd, sizeof cmd, "rm -rf '%s'", root);
	CHECK(system(cmd) == 0);
}

static void put(const char *dir, const char *name, const char *text) {
	char p[256];
	snprintf(p, sizeof p, "%s/%s", dir, name);
	FILE *f = fopen(p, "w");
	CHECK(f != NULL);
	if (!f) return;
	fputs(text, f);
	fclose(f);
}

static bool holds(const char *dir, const char *name, const char *text) {
	char p[256], buf[64] = "";
	snprintf(p, sizeof p, "%s/%s", dir, name);
	FILE *f = fopen(p, "r");
	if (!f) return false;
	size_t n = fread(buf, 1, sizeof buf - 1, f);
	fclose(f);
	buf[n] = 0;
	return strcmp(buf, text) == 0;
}

static bool is_link_to(const char *path, const char *target) {
	char buf[64];
	ssize_t n = readlink(path, buf, sizeof buf - 1);
	if (n < 0) return false;
	buf[n] = 0;
	return strcmp(buf, target) == 0;
}

/* The first start of the renamed build: everything moves, and the old name still reaches it. */
static void test_move_old_dir_moves_and_links(void) {
	setup();
	CHECK(mkdir(old, 0755) == 0);
	put(old, "settings.ini", "a");
	CHECK(fs_move_old_dir(old, new_dir, true));
	CHECK(holds(new_dir, "settings.ini", "a"));
	CHECK(is_link_to(old, "koto"));
	CHECK(holds(old, "settings.ini", "a"));
	CHECK(fs_move_old_dir(old, new_dir, true)); /* every later start: nothing changes */
	CHECK(holds(new_dir, "settings.ini", "a") && is_link_to(old, "koto"));
	teardown();
}

/* An empty new folder (made by a tool before the first start) is only in the way. */
static void test_move_old_dir_over_an_empty_new(void) {
	setup();
	CHECK(mkdir(old, 0755) == 0 && mkdir(new_dir, 0755) == 0);
	put(old, "settings.ini", "a");
	CHECK(fs_move_old_dir(old, new_dir, false));
	CHECK(holds(new_dir, "settings.ini", "a"));
	struct stat st;
	CHECK(lstat(old, &st) != 0); /* no link asked for (the card) */
	teardown();
}

/* A new folder holding anything wins; the old one is left alone, never merged or deleted. */
static void test_move_old_dir_keeps_a_used_new(void) {
	setup();
	CHECK(mkdir(old, 0755) == 0 && mkdir(new_dir, 0755) == 0);
	put(old, "settings.ini", "old");
	put(new_dir, "settings.ini", "new");
	CHECK(fs_move_old_dir(old, new_dir, true));
	CHECK(holds(new_dir, "settings.ini", "new") && holds(old, "settings.ini", "old"));
	struct stat st;
	CHECK(lstat(old, &st) == 0 && S_ISDIR(st.st_mode));
	teardown();
}

/* Nothing to move (a new device, or the host): nothing is made. A lost link is put back. */
static void test_move_old_dir_nothing_and_a_lost_link(void) {
	setup();
	CHECK(fs_move_old_dir(old, new_dir, true));
	struct stat st;
	CHECK(lstat(old, &st) != 0 && lstat(new_dir, &st) != 0);
	CHECK(mkdir(new_dir, 0755) == 0);
	CHECK(fs_move_old_dir(old, new_dir, true));
	CHECK(is_link_to(old, "koto"));
	teardown();
}

static void test_fs_repath(void) {
	char out[64];
	CHECK(fs_repath("/r/A/x.flac", "/r/A", "/r/B", out, sizeof out) && strcmp(out, "/r/B/x.flac") == 0);
	CHECK(fs_repath("/r/A", "/r/A", "/r/B", out, sizeof out) && strcmp(out, "/r/B") == 0);
	strcpy(out, "keep");
	CHECK(!fs_repath("/r/AB/x", "/r/A", "/r/B", out, sizeof out));
	CHECK(!fs_repath("/r/A b", "/r/A", "/r/B", out, sizeof out));
	CHECK(strcmp(out, "keep") == 0);
	char small[8];
	CHECK(!fs_repath("/r/A/x.flac", "/r/A", "/r/B", small, sizeof small));
	CHECK(fs_repath("/r/A/x", "/r/A", "/r/B", small, sizeof small) == false || strlen(small) < sizeof small);
}

void run_fsutil_tests(void) {
	RUN(test_fs_repath);
	RUN(test_move_old_dir_moves_and_links);
	RUN(test_move_old_dir_over_an_empty_new);
	RUN(test_move_old_dir_keeps_a_used_new);
	RUN(test_move_old_dir_nothing_and_a_lost_link);
}
