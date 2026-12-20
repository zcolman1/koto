#include "src/library/dirlist.h"
#include "src/library/text.h"
#include "src/ui/folderpath.h"
#include "test.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

static void touch(const char *dir, const char *name) {
	char p[1024];
	snprintf(p, sizeof p, "%s/%s", dir, name);
	int fd = open(p, O_CREAT | O_WRONLY, 0644);
	CHECK(fd >= 0);
	if (fd >= 0) close(fd);
}

static void make_dir(const char *dir, const char *name) {
	char p[1024];
	snprintf(p, sizeof p, "%s/%s", dir, name);
	CHECK(mkdir(p, 0755) == 0);
}

static void rm_tree(const char *dir) {
	char cmd[300];
	snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir);
	CHECK(system(cmd) == 0);
}

static void test_dirlist_order(void) {
	char dir[] = "/tmp/r1dirlistXXXXXX";
	CHECK(mkdtemp(dir) != NULL);
	make_dir(dir, "Zeta");
	make_dir(dir, "alpha");
	make_dir(dir, "\xc3\x89t\xc3\xa9"); /* Été sorts with e */
	make_dir(dir, "The Beatles");
	make_dir(dir, ".r1player");
	make_dir(dir, ".hidden");
	make_dir(dir, "System Volume Information");
	make_dir(dir, "$RECYCLE.BIN");
	touch(dir, "b.mp3");
	touch(dir, "A.flac");
	touch(dir, "c.txt");
	touch(dir, ".d.mp3");
	char link[600];
	snprintf(link, sizeof link, "%s/link.mp3", dir);
	CHECK(symlink("b.mp3", link) == 0);
	snprintf(link, sizeof link, "%s/linkdir", dir);
	CHECK(symlink("alpha", link) == 0);

	dirent_t *e = NULL;
	ssize_t n = dirlist_read(dir, DIRLIST_AUDIO, &e);
	CHECK(n == 6);
	if (n == 6) {
		const char *want[] = {"alpha", "The Beatles", "\xc3\x89t\xc3\xa9", "Zeta", "A.flac", "b.mp3"};
		for (int i = 0; i < 6; i++) {
			CHECK(strcmp(e[i].name, want[i]) == 0);
			CHECK(e[i].dir == (i < 4));
		}
	}
	dirlist_free(e, n > 0 ? (size_t)n : 0);
	rm_tree(dir);
}

/* The Folders list follows the library's articles rule. */
static void test_dirlist_articles_rule(void) {
	char dir[] = "/tmp/r1dirlistXXXXXX";
	CHECK(mkdtemp(dir) != NULL);
	make_dir(dir, "The Apple");
	make_dir(dir, "Tango");
	for (int on = 1; on >= 0; on--) {
		lib_set_strip_articles(on);
		dirent_t *e = NULL;
		ssize_t n = dirlist_read(dir, DIRLIST_AUDIO, &e);
		CHECK(n == 2);
		if (n == 2)
			CHECK(strcmp(e[0].name, on ? "The Apple" : "Tango") == 0);
		dirlist_free(e, n > 0 ? (size_t)n : 0);
	}
	lib_set_strip_articles(true);
	rm_tree(dir);
}

/* The text filter lists folders and .txt files, any case, and nothing else. */
static void test_dirlist_txt(void) {
	char dir[] = "/tmp/r1dirlistXXXXXX";
	CHECK(mkdtemp(dir) != NULL);
	make_dir(dir, "a");
	touch(dir, "c.txt");
	touch(dir, "B.TXT");
	touch(dir, "d.flac");
	touch(dir, "e.txt.bak");
	dirent_t *e = NULL;
	ssize_t n = dirlist_read(dir, DIRLIST_TXT, &e);
	CHECK(n == 3);
	if (n == 3) {
		CHECK(strcmp(e[0].name, "a") == 0 && e[0].dir);
		CHECK(strcmp(e[1].name, "B.TXT") == 0 && !e[1].dir);
		CHECK(strcmp(e[2].name, "c.txt") == 0 && !e[2].dir);
	}
	dirlist_free(e, n > 0 ? (size_t)n : 0);
	rm_tree(dir);
}

static void test_dirlist_unreadable(void) {
	dirent_t *e = (dirent_t *)1;
	CHECK(dirlist_read("/nonexistent/r1dirlist", DIRLIST_AUDIO, &e) == -1);
	char dir[] = "/tmp/r1dirlistXXXXXX";
	CHECK(mkdtemp(dir) != NULL);
	touch(dir, "f.mp3");
	char p[600];
	snprintf(p, sizeof p, "%s/f.mp3", dir);
	CHECK(dirlist_read(p, DIRLIST_AUDIO, &e) == -1); /* not a directory */
	rm_tree(dir);
}

static void test_dirlist_long_path_skipped(void) {
	char dir[] = "/tmp/r1dirlistXXXXXX";
	CHECK(mkdtemp(dir) != NULL);
	char deep[600], lvl[201]; /* a name is at most 255 bytes: two long levels bring the path near 511 */
	memset(lvl, 'd', sizeof lvl - 1);
	lvl[sizeof lvl - 1] = 0;
	make_dir(dir, lvl);
	snprintf(deep, sizeof deep, "%s/%s", dir, lvl);
	make_dir(deep, lvl);
	snprintf(deep, sizeof deep, "%s/%s/%s", dir, lvl, lvl);
	size_t dl = strlen(deep);
	char name[256];
	/* dir + "/" + name is exactly 511 bytes for the first, 512 for the second */
	size_t l511 = 511 - dl - 1;
	CHECK(l511 <= 255);
	memset(name, 'a', l511 - 4);
	strcpy(name + l511 - 4, ".mp3");
	touch(deep, name);
	char name2[256];
	memset(name2, 'b', l511 + 1 - 4);
	strcpy(name2 + l511 + 1 - 4, ".mp3");
	touch(deep, name2);
	dirent_t *e = NULL;
	ssize_t n = dirlist_read(deep, DIRLIST_AUDIO, &e);
	CHECK(n == 1);
	if (n == 1) CHECK(strcmp(e[0].name, name) == 0);
	dirlist_free(e, n > 0 ? (size_t)n : 0);
	rm_tree(dir);
}

static void test_dirlist_2000(void) {
	char dir[] = "/tmp/r1dirlistXXXXXX";
	CHECK(mkdtemp(dir) != NULL);
	for (int i = 0; i < 2000; i++) {
		char name[32];
		snprintf(name, sizeof name, "track %04d.mp3", (i * 7919) % 2000);
		touch(dir, name);
	}
	struct timespec a, b;
	clock_gettime(CLOCK_MONOTONIC, &a);
	dirent_t *e = NULL;
	ssize_t n = dirlist_read(dir, DIRLIST_AUDIO, &e);
	clock_gettime(CLOCK_MONOTONIC, &b);
	long ms = (b.tv_sec - a.tv_sec) * 1000 + (b.tv_nsec - a.tv_nsec) / 1000000;
	CHECK(n == 2000);
	CHECK(ms < 200);
	if (n == 2000) {
		CHECK(strcmp(e[0].name, "track 0000.mp3") == 0);
		CHECK(strcmp(e[1999].name, "track 1999.mp3") == 0);
	}
	dirlist_free(e, n > 0 ? (size_t)n : 0);
	rm_tree(dir);
}

static void test_dirlist_denied(void) {
	if (geteuid() == 0) return; /* root reads anything */
	char dir[] = "/tmp/r1dirlistXXXXXX";
	CHECK(mkdtemp(dir) != NULL);
	make_dir(dir, "locked");
	char p[600];
	snprintf(p, sizeof p, "%s/locked", dir);
	CHECK(chmod(p, 0) == 0);
	dirent_t *e = NULL;
	CHECK(dirlist_read(p, DIRLIST_AUDIO, &e) == -1);
	CHECK(chmod(p, 0755) == 0);
	rm_tree(dir);
}

static void test_dirlist_root_slash(void) {
	dirent_t *e = NULL;
	ssize_t n = dirlist_read("/", DIRLIST_AUDIO, &e); /* every entry is read as "/name", never "//name" */
	CHECK(n >= 0);
	dirlist_free(e, n > 0 ? (size_t)n : 0);
}

static void test_dirlist_all(void) {
	char dir[] = "/tmp/r1dirlistXXXXXX";
	CHECK(mkdtemp(dir) != NULL);
	char p[1024];
	snprintf(p, sizeof p, "%s/b.flac", dir);
	FILE *f = fopen(p, "w");
	CHECK(f != NULL);
	if (f) {
		fputs("12345", f);
		fclose(f);
	}
	touch(dir, "a.txt");
	touch(dir, "pic.JPG");
	touch(dir, "noext");
	touch(dir, ".hidden");
	make_dir(dir, "z");
	make_dir(dir, ".koto");
	snprintf(p, sizeof p, "%s/ln", dir);
	CHECK(symlink("a.txt", p) == 0);
	dirent_t *e;
	ssize_t n = dirlist_read_ex(dir, DIRLIST_ALL, false, &e);
	CHECK(n == 5);
	if (n == 5) {
		const char *want[] = {"z", "a.txt", "b.flac", "noext", "pic.JPG"};
		for (int i = 0; i < 5; i++)
			CHECK(strcmp(e[i].name, want[i]) == 0);
		CHECK(e[0].dir && !e[1].dir);
		CHECK(e[2].size == 5 && e[2].mtime > 0);
		CHECK(e[0].size == 0);
	}
	dirlist_free(e, (size_t)(n > 0 ? n : 0));
	n = dirlist_read_ex(dir, DIRLIST_ALL, true, &e);
	CHECK(n == 7);
	if (n == 7) {
		const char *want[] = {".koto", "z", "a.txt", "b.flac", ".hidden", "noext", "pic.JPG"};
		for (int i = 0; i < 7; i++)
			CHECK(strcmp(e[i].name, want[i]) == 0);
	}
	dirlist_free(e, (size_t)(n > 0 ? n : 0));
	rm_tree(dir);
}

void run_dirlist_tests(void) {
	RUN(test_dirlist_all);
	RUN(test_dirlist_order);
	RUN(test_dirlist_articles_rule);
	RUN(test_dirlist_txt);
	RUN(test_dirlist_unreadable);
	RUN(test_dirlist_denied);
	RUN(test_dirlist_root_slash);
	RUN(test_dirlist_long_path_skipped);
	RUN(test_dirlist_2000);
}
