#define _GNU_SOURCE
#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "src/core/logcap.h"
#include "tests/unit/test.h"

static char root[64], logp[128], oldp[128];
static int saved_out = -1, saved_err = -1;

/* stdout and stderr on <root>/koto.log as koto.sh opens it (>> 2>&1), holding `size` bytes. */
static void setup(long size, int flags) {
	snprintf(root, sizeof root, "/tmp/r1logcapXXXXXX");
	CHECK(mkdtemp(root) != NULL);
	snprintf(logp, sizeof logp, "%s/koto.log", root);
	snprintf(oldp, sizeof oldp, "%s/koto.log.1", root);
	fflush(stdout);
	fflush(stderr);
	saved_out = dup(STDOUT_FILENO);
	saved_err = dup(STDERR_FILENO);
	int fd = open(logp, O_WRONLY | O_CREAT | flags, 0644);
	CHECK(fd >= 0);
	char buf[1024];
	memset(buf, 'x', sizeof buf);
	for (long left = size; left > 0; left -= (long)sizeof buf)
		CHECK(write(fd, buf, left < (long)sizeof buf ? (size_t)left : sizeof buf) > 0);
	dup2(fd, STDOUT_FILENO);
	dup2(fd, STDERR_FILENO);
	close(fd);
}

/* Writes a line through both, then puts the test's own stdout and stderr back. */
static void finish(void) {
	printf("out\n");
	fflush(stdout);
	fprintf(stderr, "err\n");
	dup2(saved_out, STDOUT_FILENO);
	dup2(saved_err, STDERR_FILENO);
	close(saved_out);
	close(saved_err);
}

static long size_of(const char *p) {
	struct stat st;
	return stat(p, &st) == 0 ? (long)st.st_size : -1;
}

static bool ends_with(const char *p, const char *tail) {
	char buf[4096] = "";
	FILE *f = fopen(p, "r");
	if (!f) return false;
	size_t n = fread(buf, 1, sizeof buf - 1, f);
	fclose(f);
	buf[n] = 0;
	size_t t = strlen(tail);
	return n >= t && strcmp(buf + n - t, tail) == 0 && buf[0] != 'x';
}

static void teardown(void) {
	char cmd[200];
	snprintf(cmd, sizeof cmd, "rm -rf '%s'", root);
	CHECK(system(cmd) == 0);
}

/* Over the cap: the log moves to .1 (replacing the old one), and both streams go on in a fresh log. */
static void test_over_the_cap_rotates(void) {
	setup(3000, O_APPEND);
	FILE *f = fopen(oldp, "w");
	if (f) fclose(f);
	bool r = log_cap(2048);
	finish();
	CHECK(r);
	CHECK(size_of(oldp) == 3000);
	CHECK(size_of(logp) > 0 && size_of(logp) < 200);
	CHECK(ends_with(logp, "out\nerr\n"));
	teardown();
}

static void test_under_the_cap_stays(void) {
	setup(1000, O_APPEND);
	bool r = log_cap(2048);
	finish();
	CHECK(!r);
	CHECK(size_of(oldp) == -1);
	CHECK(size_of(logp) == 1000 + 8);
	teardown();
}

/* deploy.sh's > (no O_APPEND): the fresh log is written from its start all the same. */
static void test_a_log_opened_with_truncate_rotates(void) {
	setup(3000, O_TRUNC);
	bool r = log_cap(2048);
	finish();
	CHECK(r);
	CHECK(size_of(oldp) == 3000);
	CHECK(ends_with(logp, "out\nerr\n"));
	teardown();
}

/* A log that cannot be moved (here: deleted under it) is emptied in place, from offset 0. */
static void test_a_log_that_cannot_move_is_emptied(void) {
	setup(3000, O_TRUNC);
	unlink(logp);
	struct stat st;
	bool r = log_cap(2048);
	fstat(STDOUT_FILENO, &st);
	finish();
	CHECK(r);
	CHECK(st.st_size < 200);
	CHECK(size_of(oldp) == -1);
	teardown();
}

/* Not a regular file: nothing. */
static void test_dev_null_is_left_alone(void) {
	fflush(stdout);
	int saved = dup(STDOUT_FILENO);
	int fd = open("/dev/null", O_WRONLY);
	dup2(fd, STDOUT_FILENO);
	close(fd);
	bool r = log_cap(0);
	dup2(saved, STDOUT_FILENO);
	close(saved);
	CHECK(!r);
}

void run_logcap_tests(void) {
	RUN(test_over_the_cap_rotates);
	RUN(test_under_the_cap_stays);
	RUN(test_a_log_opened_with_truncate_rotates);
	RUN(test_a_log_that_cannot_move_is_emptied);
	RUN(test_dev_null_is_left_alone);
}
