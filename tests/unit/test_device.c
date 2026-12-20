#include "src/device/battery.h"
#include "src/device/charger.h"
#include "src/device/child.h"
#include "src/device/jack.h"
#include "src/device/rtc.h"
#include "src/device/uacnode.h"
#include "src/device/uevent.h"
#include "src/engine/output.h"
#include "tests/unit/test.h"
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#define PS_MSG "change@/devices/platform/battery\0ACTION=change\0SUBSYSTEM=power_supply\0POWER_SUPPLY_NAME=battery\0POWER_SUPPLY_CAPACITY=71\0"
#define SW_MSG "change@/devices/virtual/switch/headset\0ACTION=change\0SUBSYSTEM=switch\0SWITCH_NAME=headset\0SWITCH_STATE=0\0"

static void test_uevent_parse_power_supply(void) {
	uevent_msg_t m;
	CHECK(uevent_parse(PS_MSG, sizeof(PS_MSG) - 1, &m));
	CHECK(strcmp(m.action, "change") == 0);
	CHECK(strcmp(m.subsystem, "power_supply") == 0);
	CHECK(strcmp(m.name, "battery") == 0);
	CHECK(m.state == NULL);
}

static void test_uevent_parse_switch(void) {
	uevent_msg_t m;
	CHECK(uevent_parse(SW_MSG, sizeof(SW_MSG) - 1, &m));
	CHECK(strcmp(m.subsystem, "switch") == 0);
	CHECK(strcmp(m.name, "headset") == 0);
	CHECK(strcmp(m.state, "0") == 0);
}

static void test_uevent_parse_block(void) {
	static const char msg[] = "remove@/devices/platform/mmcblk0/mmcblk0p1\0ACTION=remove\0SUBSYSTEM=block\0DEVNAME=mmcblk0p1\0DEVTYPE=partition\0";
	uevent_msg_t m;
	CHECK(uevent_parse(msg, sizeof(msg) - 1, &m));
	CHECK(strcmp(m.devname, "mmcblk0p1") == 0);
	CHECK(strcmp(m.devtype, "partition") == 0);
	CHECK(uevent_parse(SW_MSG, sizeof(SW_MSG) - 1, &m));
	CHECK(m.devname == NULL && m.devtype == NULL);
}

static void test_uevent_parse_refuses(void) {
	uevent_msg_t m;
	static const char udev[] = "libudev\0\xfe\xed\xca\xfe\0\0\0\0";
	static char big[3000];
	CHECK(!uevent_parse(udev, sizeof(udev) - 1, &m));
	CHECK(!uevent_parse("", 0, &m));
	CHECK(!uevent_parse("change\0ACTION=change\0", 21, &m));
	memset(big, 'a', sizeof(big));
	big[10] = '@';
	CHECK(!uevent_parse(big, sizeof(big), &m));
}

static void test_battery_read_fixture(void) {
	battery_t b;
	setenv("R1_POWER_SUPPLY", "tests/fixtures/power_supply/discharging", 1);
	CHECK(battery_read(&b));
	CHECK(b.capacity == 9 && !b.charging && !b.external);
	CHECK(b.voltage_mv == 3712); /* voltage_now is in uV */
	setenv("R1_POWER_SUPPLY", "tests/fixtures/power_supply/charging", 1);
	CHECK(battery_read(&b));
	CHECK(b.capacity == 55 && b.charging && b.external);
	CHECK(b.voltage_mv == -1); /* no voltage_now */
	setenv("R1_POWER_SUPPLY", "tests/fixtures/power_supply/empty", 1);
	CHECK(!battery_read(&b));
	CHECK(b.capacity == -1);
	unsetenv("R1_POWER_SUPPLY");
}

static void test_jack_fixture(void) {
	uevent_msg_t sw, ps;
	setenv("R1_SWITCH", "tests/fixtures/switch/plugged", 1);
	CHECK(jack_state() == 1);
	setenv("R1_SWITCH", "tests/fixtures/switch/unplugged", 1);
	CHECK(jack_state() == 0);
	setenv("R1_SWITCH", "tests/fixtures/switch/missing", 1);
	CHECK(jack_state() == -1);
	unsetenv("R1_SWITCH");
	CHECK(uevent_parse(SW_MSG, sizeof(SW_MSG) - 1, &sw));
	CHECK(uevent_parse(PS_MSG, sizeof(PS_MSG) - 1, &ps));
	CHECK(jack_uevent(&sw));
	CHECK(!jack_uevent(&ps));
}

static void test_rtc_conversion(void) {
	struct rtc_time r;
	rtc_from_utc(1792152000, &r);
	CHECK(r.tm_year == 126 && r.tm_mon == 9 && r.tm_mday == 16 && r.tm_hour == 12);
	CHECK(rtc_to_utc(&r) == 1792152000);
	r.tm_mon = 12;
	CHECK(rtc_to_utc(&r) == -1);
}

/* A scratch file in the build tree; the fakes (R1_UAC_NODE, R1_CHARGER) point at it. */
static const char *scratch(const char *name) {
	static char path[128];
	snprintf(path, sizeof path, "build/test/device_%s", name);
	return path;
}

static void put_file(const char *path, const void *data, size_t n) {
	FILE *f = fopen(path, "wb");
	CHECK(f != NULL);
	if (!f) return;
	CHECK(fwrite(data, 1, n, f) == n);
	fclose(f);
}

static void get_file(const char *path, char *out, size_t cap) {
	out[0] = '\0';
	FILE *f = fopen(path, "r");
	if (!f) return;
	size_t n = fread(out, 1, cap - 1, f);
	out[n] = '\0';
	fclose(f);
}

static void test_uacnode_fake(void) {
	const char *path = scratch("uac");
	char rate_path[160];
	snprintf(rate_path, sizeof rate_path, "%s.rate", path);
	const int32_t in[6] = {1, -2, 0x7fffff00, (int32_t)0x80000000, 5, -6};
	put_file(path, in, sizeof in);
	unlink(rate_path);
	setenv("R1_UAC_NODE", path, 1);

	uacnode_t *n = uacnode_open();
	CHECK(n != NULL);
	if (n) {
		int32_t out[8] = {0};
		CHECK(uacnode_read(n, out, 8) == 3);
		CHECK(memcmp(out, in, sizeof in) == 0);
		CHECK(uacnode_read(n, out, 8) == 0);
		CHECK(uacnode_rate(n) == 0); /* no .rate */
		put_file(rate_path, "48000\n", 6);
		CHECK(uacnode_rate(n) == 48000);
		uacnode_close(n);
	}
	unlink(rate_path);
	unlink(path);
	CHECK(uacnode_open() == NULL); /* the fake is gone */
	unsetenv("R1_UAC_NODE");
}

static void test_charger_fake(void) {
	const char *path = scratch("charger");
	char text[32];
	setenv("R1_CHARGER", path, 1);
	put_file(path, "0x0a", 4);
	bool on = false;
	CHECK(charger_get(&on) && on);
	CHECK(charger_set(false));
	get_file(path, text, sizeof text);
	CHECK(strcmp(text, "0x08") == 0); /* bit 3 kept */
	CHECK(charger_get(&on) && !on);
	CHECK(charger_set(true));
	get_file(path, text, sizeof text);
	CHECK(strcmp(text, "0x0a") == 0);
	unlink(path);
	CHECK(!charger_get(&on));
	CHECK(!charger_set(true));
	unsetenv("R1_CHARGER");
}

/* Stops at the limit, starts again 3 % under it; with no cable or no reading it never holds. */
static void test_charge_limit_rule(void) {
	CHECK(!charger_limit_holds(0, 90, true, false));  /* Off */
	CHECK(!charger_limit_holds(0, 90, true, true));   /* Off, turned off while holding */
	CHECK(!charger_limit_holds(60, 59, true, false)); /* still charging up to it */
	CHECK(charger_limit_holds(60, 60, true, false));  /* reached */
	CHECK(charger_limit_holds(60, 90, true, false));  /* already above */
	CHECK(charger_limit_holds(60, 58, true, true));   /* a small dip keeps holding */
	CHECK(!charger_limit_holds(60, 58, true, false)); /* the same level on the way up keeps charging */
	CHECK(!charger_limit_holds(60, 57, true, true));  /* 3 % under: charges again */
	CHECK(!charger_limit_holds(60, 90, false, true)); /* no cable: a plug-in while asleep must charge */
	CHECK(!charger_limit_holds(60, -1, true, true));  /* no reading */
}

/* The limit and the USB DAC share the bit: charging comes back only when neither holds it. */
static void test_charger_holders(void) {
	const char *path = scratch("charger_holders");
	char text[32];
	setenv("R1_CHARGER", path, 1);
	put_file(path, "0x0a", 4);
	CHECK(charger_hold(CHARGER_HOLD_LIMIT, true));
	get_file(path, text, sizeof text);
	CHECK(strcmp(text, "0x08") == 0);
	CHECK(charger_hold(CHARGER_HOLD_DAC, true));
	CHECK(charger_hold(CHARGER_HOLD_DAC, false));
	get_file(path, text, sizeof text);
	CHECK(strcmp(text, "0x08") == 0); /* the limit still holds it */
	CHECK(charger_hold(CHARGER_HOLD_LIMIT, false));
	get_file(path, text, sizeof text);
	CHECK(strcmp(text, "0x0a") == 0);
	unlink(path);
	CHECK(!charger_hold(CHARGER_HOLD_LIMIT, true)); /* the register cannot be read */
	CHECK(!charger_hold(CHARGER_HOLD_LIMIT, false));
	unsetenv("R1_CHARGER");
}

/* The low battery's rule: on from 10 % down on the cable, on until 30 %, never with no cable; no reading keeps it. */
static void test_charger_low_rule(void) {
	CHECK(!charger_low_overrides(11, true, false)); /* above it: the holds as they are */
	CHECK(charger_low_overrides(10, true, false));  /* at it */
	CHECK(charger_low_overrides(3, true, false));
	CHECK(charger_low_overrides(11, true, true));   /* the band: charging on the way back up */
	CHECK(charger_low_overrides(29, true, true));
	CHECK(!charger_low_overrides(29, true, false)); /* the same level on the way down: held, as before */
	CHECK(!charger_low_overrides(30, true, true));  /* back at 30 %: the holds again */
	CHECK(!charger_low_overrides(5, false, false)); /* no cable: nothing to charge from */
	CHECK(!charger_low_overrides(5, false, true));  /* the cable went: over */
	CHECK(charger_low_overrides(-1, true, true));   /* no reading: as it was */
	CHECK(!charger_low_overrides(-1, true, false));
	/* The charge limit's lowest setting (60) starts charging at 57 %, far above the band: they never meet. */
	CHECK(!charger_limit_holds(60, 10, true, true));
}

/* The override charges whoever holds it off, and the holds come back as they were when it ends. */
static void test_charger_override(void) {
	const char *path = scratch("charger_override");
	char text[32];
	setenv("R1_CHARGER", path, 1);
	put_file(path, "0x0a", 4);
	CHECK(charger_hold(CHARGER_HOLD_DAC, true));
	get_file(path, text, sizeof text);
	CHECK(strcmp(text, "0x08") == 0);
	CHECK(charger_override(true));
	get_file(path, text, sizeof text);
	CHECK(strcmp(text, "0x0a") == 0);
	CHECK(charger_hold(CHARGER_HOLD_LIMIT, true)); /* a hold taken meanwhile waits too */
	get_file(path, text, sizeof text);
	CHECK(strcmp(text, "0x0a") == 0);
	CHECK(charger_override(false));
	get_file(path, text, sizeof text);
	CHECK(strcmp(text, "0x08") == 0); /* both hold it again */
	CHECK(charger_hold(CHARGER_HOLD_DAC, false));
	CHECK(charger_hold(CHARGER_HOLD_LIMIT, false));
	get_file(path, text, sizeof text);
	CHECK(strcmp(text, "0x0a") == 0);
	CHECK(charger_override(true)); /* with nothing held it changes nothing */
	CHECK(charger_override(false));
	get_file(path, text, sizeof text);
	CHECK(strcmp(text, "0x0a") == 0);
	unlink(path);
	CHECK(!charger_override(true)); /* the register cannot be read */
	CHECK(!charger_override(false));
	unsetenv("R1_CHARGER");
}

static void test_alsa_latency(void) {
	output_t *o = output_alsa_create_latency(NULL, 80000, 20000);
	CHECK(o != NULL);
	if (o) o->ops->destroy(o); /* nothing was opened */
}

/* A child keeps the fds below the limit it gives and none above, however many (more than one read of /proc gives) and
 * however high; the parent keeps its own. */
static void test_child_close_from(void) {
	int fds[200], n = 0, high = -1;
	while (n < 200 && (fds[n] = open("/dev/null", O_RDONLY)) >= 0) n++;
	struct rlimit lim;
	CHECK(n > 10 && getrlimit(RLIMIT_NOFILE, &lim) == 0);
	if (n > 10) high = fcntl(fds[0], F_DUPFD, (int)lim.rlim_cur - 1 < 900 ? (int)lim.rlim_cur - 1 : 900);
	pid_t pid = n > 10 ? fork() : -1;
	if (pid == 0) {
		child_close_from(fds[1]);
		int bad = fcntl(fds[0], F_GETFD) < 0;
		for (int i = 1; i < n; i++) bad |= fcntl(fds[i], F_GETFD) >= 0;
		bad |= high >= 0 && fcntl(high, F_GETFD) >= 0;
		_exit(bad);
	}
	int status = -1;
	CHECK(pid > 0 && waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0);
	for (int i = 0; i < n; i++) CHECK(close(fds[i]) == 0);
	if (high >= 0) close(high);
}

static volatile sig_atomic_t start_handled;

static void start_on_usr1(int sig) {
	(void)sig;
	start_handled = 1;
}

/* out, then in: the child's stdout and stdin. */
static void start_setup(void *arg) {
	const int *fds = arg;
	usleep(50000); /* a fork would let the parent go on before the exec */
	dup2(fds[0], 1);
	dup2(fds[1], 0);
	child_close_from(3);
}

static void start_signalled(void *arg) {
	(void)arg;
	kill(getpid(), SIGUSR1);
}

/* The line of /proc/self/status that starts with name, for this thread. */
static void own_status(const char *name, char *line, size_t cap) {
	FILE *f = fopen("/proc/thread-self/status", "r");
	CHECK(f != NULL);
	line[0] = '\0';
	while (f && fgets(line, (int)cap, f) && strncmp(line, name, strlen(name)) != 0) line[0] = '\0';
	if (f) fclose(f);
}

static void test_child_start(void) {
	int out[2], in[2];
	CHECK(pipe(out) == 0 && pipe(in) == 0);
	struct sigaction on = {.sa_handler = start_on_usr1}, old;
	sigset_t usr2, mask;
	sigemptyset(&usr2);
	sigaddset(&usr2, SIGUSR2);
	CHECK(sigaction(SIGUSR1, &on, &old) == 0 && pthread_sigmask(SIG_BLOCK, &usr2, &mask) == 0);
	char before[64], after[64];
	own_status("SigBlk:", before, sizeof before);

	start_handled = 0;

	/* Back only once the program runs, which has our mask. */
	const int fds[2] = {out[1], in[0]};
	const char *const argv[] = {"sh", "-c", "while read -r l; do case $l in SigBlk*) echo \"$l\";; esac; done "
											"< /proc/$$/status; read -r l; exit 3", NULL};
	char link[64], ours[256] = "", its[256] = "", text[256] = "";
	errno = EXDEV;
	pid_t pid = child_start("/bin/sh", argv, start_setup, (void *)fds);
	CHECK(pid > 0 && errno == EXDEV);
	snprintf(link, sizeof link, "/proc/%d/exe", (int)pid);
	CHECK(readlink("/proc/self/exe", ours, sizeof ours - 1) > 0 && readlink(link, its, sizeof its - 1) > 0);
	CHECK(strcmp(ours, its) != 0);
	close(out[1]);
	close(in[0]);
	CHECK(write(in[1], "\n", 1) == 1);
	close(in[1]);
	FILE *f = fdopen(out[0], "r");
	CHECK(f && fgets(text, sizeof text, f) && strcmp(text, before) == 0);
	if (f) fclose(f);
	int status = -1;
	CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 3);

	/* A signal to the child before its exec ends the child and runs nothing of ours. */
	const char *const quick[] = {"sh", "-c", "exit 0", NULL};
	pid = child_start("/bin/sh", quick, start_signalled, NULL);
	CHECK(pid > 0 && waitpid(pid, &status, 0) == pid && WIFSIGNALED(status) && WTERMSIG(status) == SIGUSR1);
	CHECK(!start_handled);

	/* Its failed exec is its exit status, not our errno. */
	errno = EXDEV;
	pid = child_start("/no/such/program", argv, NULL, NULL);
	CHECK(pid > 0 && errno == EXDEV);
	CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 127);

	own_status("SigBlk:", after, sizeof after);
	CHECK(strcmp(before, after) == 0);
	struct sigaction now;
	CHECK(sigaction(SIGUSR1, &old, &now) == 0 && now.sa_handler == start_on_usr1);
	CHECK(pthread_sigmask(SIG_SETMASK, &mask, NULL) == 0);
}

/* Our children's pids (this thread's), ended ones not reaped included; other tests may have left some. */
static void children(char *text, size_t cap) {
	FILE *f = fopen("/proc/thread-self/children", "r");
	CHECK(f != NULL);
	size_t n = f ? fread(text, 1, cap - 1, f) : 0;
	text[n] = '\0';
	if (f) fclose(f);
}

/* The daemon is no child of ours, has a session of its own, /dev/null for its first three fds and no other, and its
 * arguments as they were given. */
static void test_child_detach(void) {
	const char *path = scratch("detach");
	char text[1024] = "", line[512] = "";
	unlink(path);
	const char *const argv[] = {"/bin/sh", "-c",
		"{ read -r l < /proc/$$/stat; echo \"$l\"; for f in /proc/$$/fd/*; do echo \"${f##*/} $(readlink \"$f\")\"; done; "
		"echo \"$2\"; } > \"$1.new\"; mv \"$1.new\" \"$1\"", "sh", path, "a 'b' \"$c\" &", NULL};
	int leak = open("/dev/zero", O_RDONLY), high = fcntl(leak, F_DUPFD, 200);
	CHECK(leak >= 0 && high >= 200);
	char before[256], after[256];
	children(before, sizeof before);
	CHECK(child_detach(argv));
	children(after, sizeof after);
	CHECK(strcmp(before, after) == 0); /* nothing left to reap */
	close(leak);
	close(high);
	for (int i = 0; i < 500 && access(path, F_OK) != 0; i++) usleep(10000);
	FILE *f = fopen(path, "r");
	CHECK(f && fgets(text, sizeof text, f));
	int pid = 0, ppid = 0, pgrp = 0, sid = 0, nulls = 0;
	CHECK(sscanf(text, "%d %*s %*c %d %d %d", &pid, &ppid, &pgrp, &sid) == 4);
	CHECK(pid > 0 && sid > 0 && sid != getsid(0) && pgrp == sid && ppid != getpid());
	while (f && fgets(line, sizeof line, f)) {
		int fd = -1;
		char to[256] = "";
		if (sscanf(line, "%d %255s", &fd, to) < 1) break;
		if (fd <= 2 && strcmp(to, "/dev/null") == 0) nulls++;
		CHECK(strcmp(to, "/dev/zero") != 0);
	}
	CHECK(nulls >= 2); /* 1 is the file while the list is made */
	CHECK(strcmp(line, "a 'b' \"$c\" &\n") == 0);
	if (f) fclose(f);
	unlink(path);

	const char *const none[] = {"/no/such/program", NULL};
	errno = 0;
	CHECK(!child_detach(none) && errno == ENOENT);
	const char *many[64];
	for (int i = 0; i < 63; i++) many[i] = "/bin/true";
	many[63] = NULL;
	CHECK(!child_detach(many) && errno == E2BIG);
}

void run_device_tests(void) {
	RUN(test_child_start);
	RUN(test_child_detach);
	RUN(test_child_close_from);
	RUN(test_uevent_parse_power_supply);
	RUN(test_uevent_parse_switch);
	RUN(test_uevent_parse_block);
	RUN(test_uevent_parse_refuses);
	RUN(test_battery_read_fixture);
	RUN(test_jack_fixture);
	RUN(test_rtc_conversion);
	RUN(test_uacnode_fake);
	RUN(test_charger_fake);
	RUN(test_charge_limit_rule);
	RUN(test_charger_holders);
	RUN(test_charger_low_rule);
	RUN(test_charger_override);
	RUN(test_alsa_latency);
}
