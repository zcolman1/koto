#define _GNU_SOURCE
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "src/core/prefs.h"
#include "src/ui/azstrip.h"
#include "tests/unit/test.h"

static void make_dir(char *dir) {
	strcpy(dir, "/tmp/r1prefsXXXXXX");
	CHECK(mkdtemp(dir) != NULL);
}

static void remove_dir(const char *dir) {
	char cmd[600];
	snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir);
	CHECK(system(cmd) == 0);
}

static void write_ini(const char *dir, const char *text) {
	char p[600];
	snprintf(p, sizeof p, "%s/settings.ini", dir);
	FILE *f = fopen(p, "w");
	CHECK(f != NULL);
	if (!f) return;
	fputs(text, f);
	fclose(f);
}

static void read_ini(const char *dir, char *out, size_t cap) {
	char p[600];
	snprintf(p, sizeof p, "%s/settings.ini", dir);
	FILE *f = fopen(p, "r");
	size_t n = f ? fread(out, 1, cap - 1, f) : 0;
	out[n] = '\0';
	if (f) fclose(f);
}

static void test_prefs_missing_file_defaults(void) {
	char dir[64];
	make_dir(dir);
	CHECK(prefs_load(dir));
	CHECK(strcmp(prefs_get("albums.view", "grid"), "grid") == 0);
	CHECK(prefs_get("nope", NULL) == NULL);
	remove_dir(dir);
}

static void test_prefs_set_then_reload(void) {
	char dir[64];
	make_dir(dir);
	CHECK(prefs_load(dir));
	CHECK(prefs_set("albums.view", "list"));
	CHECK(prefs_set("albums.genre", ""));
	CHECK(prefs_set("albums.view", "grid"));
	CHECK(prefs_load(dir)); /* a new process, as far as the module can tell */
	CHECK(strcmp(prefs_get("albums.view", "x"), "grid") == 0);
	CHECK(strcmp(prefs_get("albums.genre", "x"), "") == 0);
	char buf[256];
	read_ini(dir, buf, sizeof buf);
	CHECK(strcmp(buf, "albums.view=grid\nalbums.genre=\n") == 0);
	char tmp[600];
	snprintf(tmp, sizeof tmp, "%s/settings.ini.tmp", dir);
	CHECK(access(tmp, F_OK) != 0); /* no temp file is left behind */
	remove_dir(dir);
}

/* It holds Last.fm's session key: only its owner reads it, also where an older koto wrote it for everyone. */
static void test_prefs_file_is_private(void) {
	char dir[64], path[600];
	make_dir(dir);
	write_ini(dir, "a=1\n");
	snprintf(path, sizeof path, "%s/settings.ini", dir);
	CHECK(chmod(path, 0644) == 0);
	snprintf(path, sizeof path, "%s/settings.ini.tmp", dir);
	FILE *f = fopen(path, "w"); /* left by a write that was cut off */
	if (f) fclose(f);
	CHECK(chmod(path, 0644) == 0);
	CHECK(prefs_load(dir));
	CHECK(prefs_set("a", "2"));
	struct stat st;
	snprintf(path, sizeof path, "%s/settings.ini", dir);
	CHECK(stat(path, &st) == 0 && (st.st_mode & 0777) == 0600);
	remove_dir(dir);
}

static void test_prefs_keeps_unknown_lines(void) {
	char dir[64];
	make_dir(dir);
	write_ini(dir, "# a comment\nfuture.key=1\nalbums.sort=title\nnot a pair\n");
	CHECK(prefs_load(dir));
	CHECK(strcmp(prefs_get("albums.sort", "x"), "title") == 0);
	CHECK(prefs_set("albums.sort", "year"));
	CHECK(prefs_set("new.key", "v"));
	char buf[256];
	read_ini(dir, buf, sizeof buf);
	CHECK(strcmp(buf, "# a comment\nfuture.key=1\nalbums.sort=year\nnot a pair\nnew.key=v\n") == 0);
	remove_dir(dir);
}

static void test_prefs_value_with_equals(void) {
	char dir[64];
	make_dir(dir);
	CHECK(prefs_load(dir));
	CHECK(prefs_set("albums.genre", "drum=bass=x"));
	CHECK(prefs_load(dir));
	CHECK(strcmp(prefs_get("albums.genre", ""), "drum=bass=x") == 0);
	CHECK(!prefs_set("a=b", "v")); /* a '=' in the key would not read back */
	remove_dir(dir);
}

static void test_prefs_rejects_newline(void) {
	char dir[64];
	make_dir(dir);
	CHECK(prefs_load(dir));
	CHECK(prefs_set("k", "keep"));
	CHECK(!prefs_set("k", "a\nb=c"));
	CHECK(!prefs_set("k", "a\rb"));
	CHECK(!prefs_set("k\n", "v"));
	CHECK(!prefs_set("", "v"));
	CHECK(strcmp(prefs_get("k", "x"), "keep") == 0);
	char buf[64];
	read_ini(dir, buf, sizeof buf);
	CHECK(strcmp(buf, "k=keep\n") == 0);
	remove_dir(dir);
}

static void test_prefs_creates_missing_dir(void) {
	char dir[64], sub[128];
	make_dir(dir);
	snprintf(sub, sizeof sub, "%s/a/b", dir);
	CHECK(prefs_load(sub));
	CHECK(prefs_set("albums.view", "list"));
	CHECK(prefs_load(sub));
	CHECK(strcmp(prefs_get("albums.view", "grid"), "list") == 0);
	remove_dir(dir);
}

static void test_prefs_unwritable_dir_returns_false(void) {
	CHECK(prefs_load("/proc/r1prefs-cannot-be-made/sub")); /* missing file is not an error */
	CHECK(!prefs_set("albums.view", "list"));
}

static void test_prefs_crlf_lines(void) {
	char dir[64];
	make_dir(dir);
	write_ini(dir, "albums.view=list\r\nalbums.sort=year\r\n");
	CHECK(prefs_load(dir));
	CHECK(strcmp(prefs_get("albums.view", "x"), "list") == 0);
	CHECK(strcmp(prefs_get("albums.sort", "x"), "year") == 0);
	remove_dir(dir);
}

static void test_prefs_no_trailing_newline(void) {
	char dir[64];
	make_dir(dir);
	write_ini(dir, "a=1\nb=2");
	CHECK(prefs_load(dir));
	CHECK(strcmp(prefs_get("b", "x"), "2") == 0);
	CHECK(prefs_set("c", "3"));
	char buf[64];
	read_ini(dir, buf, sizeof buf);
	CHECK(strcmp(buf, "a=1\nb=2\nc=3\n") == 0);
	remove_dir(dir);
}

static void test_prefs_memory_kept_when_write_fails(void) {
	CHECK(prefs_load("/proc/r1prefs-cannot-be-made/sub"));
	CHECK(!prefs_set("albums.view", "list"));
	CHECK(strcmp(prefs_get("albums.view", "grid"), "list") == 0);
}

static void test_prefs_unreadable_file_is_not_overwritten(void) {
	char dir[64];
	make_dir(dir);
	write_ini(dir, "keep=me\n");
	char path[100];
	snprintf(path, sizeof path, "%s/settings.ini", dir);
	CHECK(chmod(path, 0) == 0);
	if (access(path, R_OK) == 0) { /* root reads anything */
		remove_dir(dir);
		return;
	}
	CHECK(!prefs_load(dir));
	CHECK(!prefs_set("albums.view", "list"));
	CHECK(strcmp(prefs_get("albums.view", "x"), "list") == 0); /* this run only */
	CHECK(!prefs_set("albums.sort", "year"));
	CHECK(chmod(path, 0600) == 0);
	char buf[64];
	read_ini(dir, buf, sizeof buf);
	CHECK(strcmp(buf, "keep=me\n") == 0);
	remove_dir(dir);
}

static ino_t ini_inode(const char *dir) {
	char p[600];
	struct stat st;
	snprintf(p, sizeof p, "%s/settings.ini", dir);
	return stat(p, &st) == 0 ? st.st_ino : 0;
}

/* Every write is a new file renamed over the old: a hard link to the old one keeps its inode from being used again. */
static void keep_inode(const char *dir, const char *name) {
	char p[600], l[600];
	snprintf(p, sizeof p, "%s/settings.ini", dir);
	snprintf(l, sizeof l, "%s/%s", dir, name);
	CHECK(link(p, l) == 0);
}

static void test_prefs_same_value_writes_nothing(void) {
	char dir[64];
	make_dir(dir);
	CHECK(prefs_load(dir));
	CHECK(prefs_set("a", "1"));
	keep_inode(dir, "kept");
	ino_t was = ini_inode(dir);
	CHECK(prefs_set("a", "1"));
	CHECK(ini_inode(dir) == was);
	CHECK(prefs_set("a", "2"));
	CHECK(ini_inode(dir) != was);
	remove_dir(dir);
}

/* A write that failed is owed: the same value again writes it, and so does a flush. */
static void test_prefs_failed_write_is_retried(void) {
	char dir[64], block[600], text[200];
	make_dir(dir);
	CHECK(prefs_load(dir));
	CHECK(prefs_set("a", "1"));
	snprintf(block, sizeof block, "%s/settings.ini.tmp", dir);
	CHECK(mkdir(block, 0755) == 0); /* the temporary file cannot be made */
	CHECK(!prefs_set("a", "2"));
	CHECK(strcmp(prefs_get("a", ""), "2") == 0);
	CHECK(!prefs_flush());
	read_ini(dir, text, sizeof text);
	CHECK(strcmp(text, "a=1\n") == 0); /* the old file is whole */
	CHECK(rmdir(block) == 0);
	CHECK(prefs_set("a", "2"));
	read_ini(dir, text, sizeof text);
	CHECK(strcmp(text, "a=2\n") == 0);
	remove_dir(dir);
}

static int changes;

static void count_change(void) {
	changes++;
}

static void test_prefs_deferred(void) {
	char dir[64], text[200];
	make_dir(dir);
	CHECK(prefs_load(dir));
	changes = 0;
	CHECK(prefs_defer(count_change));
	CHECK(prefs_set("a", "1") && prefs_set("b", "2") && prefs_set("a", "3"));
	CHECK(strcmp(prefs_get("a", ""), "3") == 0); /* read back at once */
	CHECK(changes == 3);
	CHECK(ini_inode(dir) == 0); /* nothing written yet */
	CHECK(prefs_flush());
	read_ini(dir, text, sizeof text);
	CHECK(strcmp(text, "a=3\nb=2\n") == 0);
	CHECK(prefs_set("a", "3")); /* the file has it: nobody is asked for anything */
	CHECK(changes == 3);
	CHECK(prefs_set("b", "4"));
	CHECK(prefs_defer(NULL)); /* the shutdown: what waits is written, and a set writes itself */
	read_ini(dir, text, sizeof text);
	CHECK(strcmp(text, "a=3\nb=4\n") == 0);
	CHECK(prefs_set("b", "5"));
	read_ini(dir, text, sizeof text);
	CHECK(strcmp(text, "a=3\nb=5\n") == 0);
	/* Another load first writes what waits for the old file. */
	CHECK(prefs_defer(count_change));
	CHECK(prefs_set("b", "6"));
	CHECK(prefs_load("/proc/r1prefs-cannot-be-made/sub"));
	CHECK(prefs_defer(NULL));
	read_ini(dir, text, sizeof text);
	CHECK(strcmp(text, "a=3\nb=6\n") == 0);
	remove_dir(dir);
}

/* Sets while another thread writes: every file seen is whole and in order, and the last has the last value. */
static atomic_bool flush_stop;

static void *flusher(void *arg) {
	(void)arg;
	while (!atomic_load(&flush_stop)) prefs_flush();
	return NULL;
}

static void test_prefs_flush_races_sets(void) {
	char dir[64], text[4096], want[32];
	make_dir(dir);
	CHECK(prefs_load(dir));
	CHECK(prefs_defer(count_change));
	atomic_store(&flush_stop, false);
	pthread_t t;
	CHECK(pthread_create(&t, NULL, flusher, NULL) == 0);
	int seen = 0;
	for (int i = 1; i <= 2000; i++) {
		char v[16], key[16];
		snprintf(v, sizeof v, "%d", i);
		snprintf(key, sizeof key, "k%d", i % 50);
		CHECK(prefs_set("first", v) && prefs_set(key, v) && prefs_set("last", v));
		CHECK(strcmp(prefs_get("last", ""), v) == 0);
		read_ini(dir, text, sizeof text);
		if (!text[0]) continue;
		int now = 0;
		CHECK(sscanf(text, "first=%d\n", &now) == 1 && now >= seen); /* never back to an older one */
		CHECK(text[strlen(text) - 1] == '\n');
		seen = now;
	}
	atomic_store(&flush_stop, true);
	pthread_join(t, NULL);
	CHECK(prefs_defer(NULL));
	read_ini(dir, text, sizeof text);
	snprintf(want, sizeof want, "\nlast=2000\n");
	CHECK(strncmp(text, "first=2000\n", 11) == 0 && strstr(text, want));
	remove_dir(dir);
}

void run_prefs_tests(void) {
	RUN(test_prefs_file_is_private);
	RUN(test_prefs_crlf_lines);
	RUN(test_prefs_no_trailing_newline);
	RUN(test_prefs_memory_kept_when_write_fails);
	RUN(test_prefs_unreadable_file_is_not_overwritten);
	RUN(test_prefs_missing_file_defaults);
	RUN(test_prefs_set_then_reload);
	RUN(test_prefs_keeps_unknown_lines);
	RUN(test_prefs_value_with_equals);
	RUN(test_prefs_rejects_newline);
	RUN(test_prefs_creates_missing_dir);
	RUN(test_prefs_unwritable_dir_returns_false);
	RUN(test_prefs_same_value_writes_nothing);
	RUN(test_prefs_failed_write_is_retried);
	RUN(test_prefs_deferred);
	RUN(test_prefs_flush_races_sets);
}
