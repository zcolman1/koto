#include "src/device/power.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#if defined(R1_TARGET)
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>

#include "src/device/child.h"

#define POWER_STATE "/sys/power/state"
#define SUSPEND_STATS "/sys/kernel/debug/suspend_stats"

static uint64_t boottime_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_BOOTTIME, &ts);
	return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

bool power_suspend_available(void) {
	FILE *f = fopen(POWER_STATE, "r");
	if (!f) return false;
	char line[128] = "";
	if (!fgets(line, sizeof line, f)) line[0] = 0;
	fclose(f);
	for (char *p = strtok(line, " \n"); p; p = strtok(NULL, " \n"))
		if (strcmp(p, "mem") == 0) return true;
	return false;
}

suspend_result_t power_suspend(uint32_t *slept_ms) {
	if (slept_ms) *slept_ms = 0;
	int fd = open(POWER_STATE, O_WRONLY | O_CLOEXEC);
	if (fd < 0) {
		printf("power: cannot open %s: %s\n", POWER_STATE, strerror(errno));
		fflush(stdout);
		return SUSPEND_UNAVAILABLE;
	}
	uint64_t t0 = boottime_ms();
	ssize_t w = write(fd, "mem", 3);
	int err = errno;
	uint64_t t1 = boottime_ms();
	close(fd);
	if (w != 3) {
		printf("power: suspend refused: %s\n", w < 0 ? strerror(err) : "short write");
		FILE *f = fopen(SUSPEND_STATS, "r");
		if (f) {
			char line[160];
			while (fgets(line, sizeof line, f)) printf("power: suspend_stats: %s", line);
			fclose(f);
		}
		fflush(stdout);
		return SUSPEND_REFUSED;
	}
	if (slept_ms) *slept_ms = (uint32_t)(t1 - t0);
	return SUSPEND_SLEPT;
}

bool power_exec(bool reboot) {
	const char *path = reboot ? "/sbin/reboot" : "/sbin/poweroff";
	fflush(stdout);
	fflush(stderr);
	/* Busybox's reboot and poweroff only signal init and exit: init then runs rcK and the
	 * unmounts, and only after them kills what is left. The pid stays until then, so the
	 * start script's wait does not return early (a crash counted, r1player started again). */
	const char *argv[] = {path, NULL};
	char line[128];
	int rc = child_run(argv, child_limit_ms(), line, sizeof line);
	if (rc != 0) {
		printf("power: %s failed (%d)%s%s\n", path, rc, line[0] ? ": " : "", line);
		fflush(stdout);
		return false;
	}
	/* Init's SIGTERM ends the process: the app's handler would only set a flag. */
	signal(SIGTERM, SIG_DFL);
	signal(SIGINT, SIG_DFL);
	sigset_t set;
	sigemptyset(&set);
	sigaddset(&set, SIGTERM);
	sigaddset(&set, SIGINT);
	pthread_sigmask(SIG_UNBLOCK, &set, NULL);
	for (;;) pause();
}
#else
bool power_suspend_available(void) {
	const char *e = getenv("R1_FAKE_SUSPEND");
	return e && *e;
}

suspend_result_t power_suspend(uint32_t *slept_ms) {
	const char *e = getenv("R1_FAKE_SUSPEND");
	if (slept_ms) *slept_ms = 0;
	if (!e || !*e) return SUSPEND_UNAVAILABLE;
	if (slept_ms) *slept_ms = (uint32_t)strtoul(e, NULL, 10);
	printf("power: fake suspend, slept %s ms\n", e);
	fflush(stdout);
	return SUSPEND_SLEPT;
}

bool power_exec(bool reboot) {
	const char *fail = getenv("R1_FAKE_REBOOT_FAIL");
	if (fail && strcmp(fail, "1") == 0) {
		printf("power: cannot %s (fake)\n", reboot ? "reboot" : "power off");
		fflush(stdout);
		return false;
	}
	printf("power: would %s\n", reboot ? "reboot" : "power off");
	fflush(stdout);
	return true;
}
#endif
