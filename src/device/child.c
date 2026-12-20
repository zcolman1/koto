#include "src/device/child.h"
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define DETACH_ARGS 24 /* the most arguments child_detach takes, the program's name included */

int child_limit_ms(void) {
	const char *e = getenv("R1_MOUNT_LIMIT_MS");
	int v = e ? atoi(e) : 0;
	return v > 0 ? v : 10000;
}

const char *dev_env(const char *name, const char *def) {
	const char *v = getenv(name);
	return (v && *v) ? v : def;
}

bool dev_mkdir_p(const char *path) {
	char tmp[512];
	snprintf(tmp, sizeof(tmp), "%s", path);
	for (char *p = tmp + 1; *p; p++) {
		if (*p != '/') continue;
		*p = '\0';
		if (mkdir(tmp, 0755) < 0 && errno != EEXIST) return false;
		*p = '/';
	}
	return mkdir(tmp, 0755) == 0 || errno == EEXIST;
}

static long long now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* Reads what the pipe holds now (nonblocking) into buf. */
static void drain(int fd, char *buf, size_t cap, size_t *n) {
	char tmp[256];
	for (;;) {
		ssize_t r = read(fd, tmp, sizeof(tmp));
		if (r <= 0) return;
		for (ssize_t i = 0; i < r && *n + 1 < cap; i++) buf[(*n)++] = tmp[i];
	}
}

/* The kernel's struct linux_dirent64 (getdents64): opendir would allocate, and another thread may hold malloc's lock
 * when the child starts. */
typedef struct {
	uint64_t ino;
	int64_t off;
	unsigned short reclen;
	unsigned char type;
	char name[];
} dirent64_t;

void child_close_from(int low) {
	_Alignas(dirent64_t) char buf[1024];
	int dir = open("/proc/self/fd", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	long n = -1;
	/* The kernel lists the fds by number, so closing those already read skips none. */
	while (dir >= 0 && (n = syscall(SYS_getdents64, dir, buf, sizeof buf)) > 0) {
		for (long at = 0; at < n;) {
			const dirent64_t *e = (const dirent64_t *)(buf + at);
			int fd = 0;
			const char *c = e->name;
			for (; *c >= '0' && *c <= '9'; c++) fd = fd * 10 + (*c - '0');
			if (!*c && c != e->name && fd >= low && fd != dir) close(fd);
			at += e->reclen;
		}
	}
	if (dir >= 0) close(dir);
	if (n == 0) return;
	long max = sysconf(_SC_OPEN_MAX); /* no /proc */
	if (max < 0 || max > 4096) max = 4096;
	for (int fd = low; fd < (int)max; fd++) close(fd);
}

/* Signals back as a new program gets them. Handlers go first: one run here would run in our memory. */
static void child_signals(const sigset_t *mask) {
	for (int sig = 1; sig < NSIG; sig++) {
		struct sigaction sa;
		if (sigaction(sig, NULL, &sa) != 0 || sa.sa_handler == SIG_DFL || sa.sa_handler == SIG_IGN) continue;
		memset(&sa, 0, sizeof sa);
		sa.sa_handler = SIG_DFL;
		sigaction(sig, &sa, NULL);
	}
	pthread_sigmask(SIG_SETMASK, mask, NULL);
}

/* On its own, so that no variable of ours lives across the vfork. */
__attribute__((noinline)) static pid_t start(const char *bin, const char *const argv[], void (*setup)(void *arg), void *arg,
											 const sigset_t *mask) {
	pid_t pid = vfork();
	if (pid != 0) return pid;
	if (setup) setup(arg);
	child_signals(mask);
	execv(bin, (char *const *)argv);
	_exit(127);
}

pid_t child_start(const char *bin, const char *const argv[], void (*setup)(void *arg), void *arg) {
	sigset_t all, mask;
	sigfillset(&all);
	pthread_sigmask(SIG_SETMASK, &all, &mask);
	int err = errno;
	pid_t pid = start(bin, argv, setup, arg, &mask);
	if (pid < 0) err = errno; /* else the child's failed calls may have set it */
	pthread_sigmask(SIG_SETMASK, &mask, NULL);
	errno = err;
	return pid;
}

static void daemon_setup(void *arg) {
	(void)arg;
	setsid();
	int nul = open("/dev/null", O_RDWR);
	if (nul < 0) _exit(127);
	dup2(nul, 0);
	dup2(nul, 1);
	dup2(nul, 2);
	child_close_from(3);
}

bool child_detach(const char *const argv[]) {
	/* The shell starts the daemon in the background and ends at once, so init adopts the daemon and nothing is left to
	 * reap. A child of ours must not do that itself: a second vfork inside the first can leave glibc 2.22 with a wrong
	 * pid for us. */
	const char *sh[DETACH_ARGS + 5] = {"sh", "-c", "exec \"$@\" &", "sh"};
	size_t n = 0;
	for (; argv[n]; n++) {
		if (n == DETACH_ARGS) {
			errno = E2BIG;
			return false;
		}
		sh[4 + n] = argv[n];
	}
	if (access(argv[0], X_OK) != 0) return false; /* the shell could not tell us */
	pid_t pid = child_start("/bin/sh", sh, daemon_setup, NULL);
	if (pid < 0) return false;
	int status = 0;
	while (waitpid(pid, &status, 0) < 0)
		if (errno != EINTR) return true; /* reaped elsewhere */
	if (WIFEXITED(status) && WEXITSTATUS(status) == 0) return true;
	errno = EAGAIN; /* no shell, or it could not fork */
	return false;
}

typedef struct {
	int nul, out;
} run_fds_t;

/* Nothing of ours (the framebuffer, the playing file) may leak into the child or a daemon it starts. */
static void run_setup(void *arg) {
	const run_fds_t *f = arg;
	setpgid(0, 0);
	dup2(f->nul, 0);
	dup2(f->out, 1); /* the dup2 results lack O_CLOEXEC */
	dup2(f->out, 2);
	child_close_from(3);
}

static int run(const char *const argv[], int limit_ms, char *line, size_t cap, bool quiet) {
	char out[512];
	size_t n = 0;
	if (line && cap) line[0] = '\0';
	int p[2];
	int nul = open("/dev/null", O_RDWR | O_CLOEXEC);
	if (nul < 0) return -1;
	if (pipe(p) < 0) {
		int err = errno;
		close(nul);
		errno = err;
		return -1;
	}
	for (int i = 0; i < 2; i++) fcntl(p[i], F_SETFD, FD_CLOEXEC);
	fcntl(p[0], F_SETFL, O_NONBLOCK);
	run_fds_t fds = {nul, quiet ? nul : p[1]};
	pid_t pid = child_start(argv[0], argv, run_setup, &fds);
	if (pid < 0) {
		int err = errno;
		close(p[0]);
		close(p[1]);
		close(nul);
		errno = err;
		return -1;
	}
	close(p[1]);
	close(nul);
	long long end = now_ms() + limit_ms;
	int status = 0, rc = -1, err = ECHILD; /* ended by a signal */
	for (;;) {
		drain(p[0], out, sizeof(out), &n);
		pid_t w = waitpid(pid, &status, WNOHANG);
		if (w == pid) {
			drain(p[0], out, sizeof(out), &n);
			rc = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
			break;
		}
		if (w < 0 && errno != EINTR) break;
		if (now_ms() >= end) {
			kill(-pid, SIGKILL);
			kill(pid, SIGKILL);
			while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
			err = ETIMEDOUT;
			break;
		}
		struct timespec ts = {0, 20 * 1000 * 1000};
		nanosleep(&ts, NULL);
	}
	close(p[0]);
	out[n] = '\0';
	out[strcspn(out, "\r\n")] = '\0';
	if (line && cap) snprintf(line, cap, "%s", out);
	if (rc < 0) errno = err;
	return rc;
}

int child_run(const char *const argv[], int limit_ms, char *line, size_t cap) {
	return run(argv, limit_ms, line, cap, false);
}

int child_run_quiet(const char *const argv[], int limit_ms) {
	return run(argv, limit_ms, NULL, 0, true);
}
