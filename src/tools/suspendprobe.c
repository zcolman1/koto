/* Step 5a device probe (docs/device-notes.md, "Power and standby (step 5a
 * probe)"). Three modes:
 *   suspendprobe <library.db> <audio file>   holds the database open (WAL) and the
 *       file part-read, writes "mem" to /sys/power/state, then on return reads
 *       the file on, queries, writes and checks the database, and logs it all
 *   suspendprobe --uevents <seconds>         prints every kernel uevent
 *   suspendprobe --input <node> <seconds>    prints the node's name and its events */

#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <linux/netlink.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "third_party/sqlite/sqlite3.h"

static long long ms_of(clockid_t c) {
	struct timespec ts;
	clock_gettime(c, &ts);
	return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int uevents(int seconds) {
	int fd = socket(AF_NETLINK, SOCK_DGRAM | SOCK_CLOEXEC, NETLINK_KOBJECT_UEVENT);
	struct sockaddr_nl a = {.nl_family = AF_NETLINK, .nl_pid = 0, .nl_groups = 1};
	if (fd < 0 || bind(fd, (struct sockaddr *)&a, sizeof a) < 0) {
		perror("uevents: socket");
		return 1;
	}
	long long end = ms_of(CLOCK_MONOTONIC) + seconds * 1000LL;
	char buf[4096];
	for (;;) {
		long long left = end - ms_of(CLOCK_MONOTONIC);
		if (left <= 0) break;
		struct pollfd p = {.fd = fd, .events = POLLIN};
		if (poll(&p, 1, (int)left) <= 0) continue;
		ssize_t n = recv(fd, buf, sizeof buf - 1, 0);
		if (n <= 0) continue;
		buf[n] = '\0';
		printf("[%lld] ", ms_of(CLOCK_MONOTONIC));
		for (ssize_t i = 0; i < n; i += (ssize_t)strlen(buf + i) + 1) printf("%s | ", buf + i);
		printf("\n");
		fflush(stdout);
	}
	return 0;
}

static int input(const char *node, int seconds) {
	int fd = open(node, O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		perror(node);
		return 1;
	}
	char name[128] = "";
	ioctl(fd, EVIOCGNAME(sizeof name - 1), name);
	printf("%s: \"%s\"\n", node, name);
	long long end = ms_of(CLOCK_MONOTONIC) + seconds * 1000LL;
	struct input_event ev;
	for (;;) {
		long long left = end - ms_of(CLOCK_MONOTONIC);
		if (left <= 0) break;
		struct pollfd p = {.fd = fd, .events = POLLIN};
		if (poll(&p, 1, (int)left) <= 0) continue;
		if (read(fd, &ev, sizeof ev) != (ssize_t)sizeof ev) continue;
		if (ev.type == EV_SYN) continue;
		printf("[%lld] type %u code %u value %d\n", ms_of(CLOCK_MONOTONIC), ev.type, ev.code, ev.value);
		fflush(stdout);
	}
	return 0;
}

static void db_check(sqlite3 *db, const char *when) {
	sqlite3_stmt *st;
	long long count = -1;
	if (sqlite3_prepare_v2(db, "SELECT count(*) FROM tracks", -1, &st, NULL) == SQLITE_OK) {
		if (sqlite3_step(st) == SQLITE_ROW) count = sqlite3_column_int64(st, 0);
		sqlite3_finalize(st);
	}
	int w = sqlite3_exec(db, "CREATE TABLE IF NOT EXISTS probe_scratch(x); INSERT INTO probe_scratch VALUES(1);"
							 "DELETE FROM probe_scratch; DROP TABLE probe_scratch;",
						 NULL, NULL, NULL);
	char check[64] = "?";
	if (sqlite3_prepare_v2(db, "PRAGMA quick_check", -1, &st, NULL) == SQLITE_OK) {
		if (sqlite3_step(st) == SQLITE_ROW) snprintf(check, sizeof check, "%s", sqlite3_column_text(st, 0));
		sqlite3_finalize(st);
	}
	printf("%s: tracks %lld, write %s (%s), quick_check %s\n", when, count, w == SQLITE_OK ? "ok" : "FAILED",
		   sqlite3_errmsg(db), check);
	fflush(stdout);
}

static int suspend_test(const char *dbpath, const char *audio) {
	sqlite3 *db;
	if (sqlite3_open_v2(dbpath, &db, SQLITE_OPEN_READWRITE, NULL) != SQLITE_OK) {
		printf("cannot open %s\n", dbpath);
		return 1;
	}
	sqlite3_exec(db, "PRAGMA journal_mode=WAL", NULL, NULL, NULL);
	db_check(db, "before");
	int fd = open(audio, O_RDONLY | O_CLOEXEC);
	static char buf[65536];
	ssize_t a = fd >= 0 ? read(fd, buf, sizeof buf) : -1;
	printf("before: read %zd bytes of %s\n", a, audio);
	sync();
	long long boot0 = ms_of(CLOCK_BOOTTIME), mono0 = ms_of(CLOCK_MONOTONIC);
	printf("writing mem (boottime %lld)\n", boot0);
	fflush(stdout);
	FILE *f = fopen("/sys/power/state", "w");
	int rc = -1, err = 0;
	if (f) {
		fputs("mem", f);
		rc = fclose(f);
		err = errno;
	}
	printf("awake: fclose %d (%s), slept %lld ms boottime, %lld ms monotonic\n", rc, rc ? strerror(err) : "ok",
		   ms_of(CLOCK_BOOTTIME) - boot0, ms_of(CLOCK_MONOTONIC) - mono0);
	ssize_t b = fd >= 0 ? read(fd, buf, sizeof buf) : -1;
	printf("after: read %zd bytes (%s)\n", b, b < 0 ? strerror(errno) : "ok");
	db_check(db, "after");
	sqlite3_close(db);
	if (fd >= 0) close(fd);
	return 0;
}

int main(int argc, char **argv) {
	setvbuf(stdout, NULL, _IOLBF, 0);
	if (argc == 3 && strcmp(argv[1], "--uevents") == 0) return uevents(atoi(argv[2]));
	if (argc == 4 && strcmp(argv[1], "--input") == 0) return input(argv[2], atoi(argv[3]));
	if (argc == 3) return suspend_test(argv[1], argv[2]);
	fprintf(stderr, "usage: suspendprobe <library.db> <audio> | --uevents <s> | --input <node> <s>\n");
	return 2;
}
