/* r1net's jobs (podnet.h): the queue, one r1net at a time (child_start, its stdout a pipe on the main loop), its
 * lines parsed and handed on, its end once it is reaped. */
#include "src/app/podnet.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "lvgl.h"
#include "src/app/wifi.h"
#include "src/core/bgprio.h"
#include "src/device/child.h"

#if defined(R1_TARGET)
#define DEFAULT_BIN "/usr/bin/r1net"
#else
#define DEFAULT_BIN "build/host/r1net"
#endif
#define LINE_MAX_BYTES 65536 /* a longer line is junk: dropped up to its newline */
#define REAP_TICK_MS 50
#define KILL_AFTER_MS 5000 /* r1net closed its stdout but has not exited: SIGKILL */

static const char *const kind_names[] = {[PODNET_SEARCH] = "search", [PODNET_FEED] = "feed", [PODNET_OPML] = "opml",
	[PODNET_GET] = "get", [PODNET_LF_SIGNIN] = "lastfm-signin", [PODNET_LF_SEND] = "lastfm-send",
	[PODNET_RADIO_SEARCH] = "radio-search", [PODNET_UP_CHECK] = "update-check", [PODNET_UP_GET] = "update-get"};

static struct {
	loop_t *loop;
	bool (*gate)(const podnet_job_t *j);
	void (*idle)(void);
	podnet_job_t *queue; /* in order: FIRST, then COVER, then LAST, each in the order added */
	podnet_job_t *cur;   /* running, or being reaped */
	pid_t pid;
	int fd;
	bool done_seen;      /* cur's done line came */
	pod_line_t error;    /* cur's error line, when one came */
	bool error_seen;
	char *rx;
	size_t rx_len;
	bool skipping;       /* a line too long: dropped up to its newline */
	lv_timer_t *reap_timer;
	uint64_t eof_ms;     /* when cur's stdout closed */
	unsigned gen;        /* bumped as cur's stdout is closed: a read loop stops when it changes */
	bool starting;       /* next() runs: an on_end that adds a job does not start it from inside */
	bool stopping;       /* podnet_shutdown runs: nothing starts, a job added ends as stopped */
} pn = {.fd = -1};

static pod_line_t line_buf; /* 6 KB: off the stack */

static uint64_t now_ms(void) {
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u;
}

static void next(void);

/* Inserts j after the last job of an order up to its own (first: before every job of its order). */
static void enqueue(podnet_job_t *j, bool first) {
	podnet_job_t **at = &pn.queue;
	while (*at && ((*at)->order < j->order || (!first && (*at)->order == j->order))) at = &(*at)->next;
	j->next = *at;
	*at = j;
}

static bool unqueue(podnet_job_t *j) {
	for (podnet_job_t **at = &pn.queue; *at; at = &(*at)->next)
		if (*at == j) {
			*at = j->next;
			j->next = NULL;
			return true;
		}
	return false;
}

static void drop_stdin(podnet_job_t *j) {
	if (!j->stdin_text) return;
	podnet_wipe(j->stdin_text, strlen(j->stdin_text));
	free(j->stdin_text);
	j->stdin_text = NULL;
}

static void end_job(podnet_job_t *j, podnet_end_t end, const pod_line_t *last) {
	drop_stdin(j); /* one that never started */
	if (j->on_end) j->on_end(j, end, last);
	free(j);
}

/* cur's stdout closed: its lines stop. */
static void close_out(void) {
	if (pn.fd < 0) return;
	pn.gen++;
	loop_remove(pn.loop, pn.fd);
	close(pn.fd);
	pn.fd = -1;
	pn.rx_len = 0;
	pn.skipping = false;
	pn.eof_ms = now_ms();
}

/* A "clock" failure that may be the clock's (podnet.h): the clock was set while it ran, or is still to be set from
 * the network; not after its retry. */
static bool clock_failure(const podnet_job_t *j, const pod_line_t *l) {
	if (l->kind != POD_LINE_ERROR || strcmp(l->error, "clock") != 0 || j->clock_retried) return false;
	return wifi_clock_sets() > j->clock_sets || wifi_clock_coming();
}

/* j failed "clock" (clock_failure): back in the queue, first of its order, to wait for the clock; at once (not held)
 * when the clock was set while it ran. */
static void clock_hold(podnet_job_t *j, const pod_line_t *l) {
	snprintf(j->clock_detail, sizeof j->clock_detail, "%s", l->detail);
	bool set = wifi_clock_sets() > j->clock_sets;
	j->clock_held = !set;
	j->clock_retried = set;
	printf("podcasts: r1net %s: a certificate refused for its dates: %s\n", kind_names[j->kind],
		set ? "the clock was set meanwhile, again now" : "again once the clock is set");
	enqueue(j, true);
}

/* cur was reaped (status as waitpid gave it): its end, then the next job. */
static void reaped(int status) {
	podnet_job_t *j = pn.cur;
	pn.cur = NULL;
	pn.pid = 0;
	if (!j) return;
	bool ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
	if (j->stopped) {
		printf("podcasts: r1net %s stopped for another job: it runs again later\n", kind_names[j->kind]);
		j->stopped = false;
		enqueue(j, true);
	} else if (j->cancelled) {
		printf("podcasts: r1net %s cancelled\n", kind_names[j->kind]);
		end_job(j, PODNET_CANCELLED, NULL);
	} else if (pn.done_seen && ok && !pn.error_seen) {
		end_job(j, PODNET_DONE, NULL);
	} else if (pn.error_seen && clock_failure(j, &pn.error)) {
		clock_hold(j, &pn.error);
	} else {
		if (!pn.error_seen) {
			memset(&pn.error, 0, sizeof pn.error);
			pn.error.kind = POD_LINE_ERROR;
			snprintf(pn.error.error, sizeof pn.error.error, "exit");
			snprintf(pn.error.detail, sizeof pn.error.detail, "r1net ended (%s %d)",
				WIFEXITED(status) ? "status" : "signal", WIFEXITED(status) ? WEXITSTATUS(status) : WTERMSIG(status));
		}
		printf("podcasts: r1net %s failed: %s (%s)\n", kind_names[j->kind], pn.error.error, pn.error.detail);
		pod_line_t last = pn.error;
		end_job(j, PODNET_FAILED, &last);
	}
	next();
}

/* Whether cur's process has gone; SIGKILL to one that lingers after its stdout closed. */
static bool reap_poll(void) {
	if (pn.pid <= 0) return true;
	int status = 0;
	pid_t r = waitpid(pn.pid, &status, WNOHANG);
	if (r == pn.pid || (r < 0 && errno == ECHILD)) {
		if (pn.reap_timer) lv_timer_delete(pn.reap_timer);
		pn.reap_timer = NULL;
		reaped(r == pn.pid ? status : 0);
		return true;
	}
	if (now_ms() - pn.eof_ms >= KILL_AFTER_MS) kill(pn.pid, SIGKILL);
	return false;
}

static void reap_tick(lv_timer_t *t) {
	(void)t;
	reap_poll();
}

/* cur's stdout is closed: reaped now or by the timer. */
static void reap_soon(void) {
	if (reap_poll()) return;
	if (!pn.reap_timer) pn.reap_timer = lv_timer_create(reap_tick, REAP_TICK_MS, NULL);
}

static void on_line(const char *s, size_t len) {
	podnet_job_t *j = pn.cur;
	if (!j || j->cancelled || j->stopped) return;
	if (!pod_line_parse(s, len, &line_buf)) {
		printf("podcasts: r1net %s: a line not understood: %.*s\n", kind_names[j->kind], (int)(len > 120 ? 120 : len),
			s);
		return;
	}
	if (line_buf.kind == POD_LINE_DONE) pn.done_seen = true;
	if (line_buf.kind == POD_LINE_ERROR) {
		pn.error = line_buf;
		pn.error_seen = true;
		if (clock_failure(j, &line_buf)) return; /* held, it is not the owner's (reaped) */
	}
	if (j->on_line) j->on_line(j, &line_buf);
}

static void on_out(int fd, short revents, void *ud) {
	(void)revents;
	(void)ud;
	unsigned gen = pn.gen;
	for (;;) {
		if (!pn.rx && !(pn.rx = malloc(LINE_MAX_BYTES))) {
			close_out();
			reap_soon();
			return;
		}
		ssize_t r = read(fd, pn.rx + pn.rx_len, LINE_MAX_BYTES - pn.rx_len);
		if (r < 0 && errno == EINTR) continue;
		if (r < 0 && errno == EAGAIN) return;
		if (r <= 0) { /* the end of its answers (or a broken pipe) */
			close_out();
			reap_soon();
			return;
		}
		pn.rx_len += (size_t)r;
		size_t at = 0;
		for (;;) {
			char *nl = memchr(pn.rx + at, '\n', pn.rx_len - at);
			if (!nl) break;
			size_t len = (size_t)(nl - (pn.rx + at));
			if (!pn.skipping) on_line(pn.rx + at, len);
			if (pn.gen != gen) return; /* the line ended the job */
			pn.skipping = false;
			at += len + 1;
		}
		memmove(pn.rx, pn.rx + at, pn.rx_len - at);
		pn.rx_len -= at;
		if (pn.rx_len == LINE_MAX_BYTES) { /* no newline in 64 KB: dropped */
			pn.rx_len = 0;
			pn.skipping = true;
		}
	}
}

/* j's stdin text into fd, which is closed, and the text wiped and freed. Not all of it going in does not fail the job:
 * r1net may have ended without reading it (it has no key), and its last line or its exit says what happened. The pipe
 * is empty and PODNET_STDIN_MAX fits it, so this never waits. */
static void write_stdin(podnet_job_t *j, int fd) {
	size_t len = strlen(j->stdin_text), at = 0;
	fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
	while (at < len) {
		ssize_t w = write(fd, j->stdin_text + at, len - at);
		if (w < 0 && errno == EINTR) continue;
		if (w <= 0) {
			printf("podcasts: r1net %s: its stdin did not all go in\n", kind_names[j->kind]);
			break;
		}
		at += (size_t)w;
	}
	close(fd);
	drop_stdin(j);
}

/* r1net's: stdout the pipe, stdin its text or nothing, stderr ours. */
static void r1net_setup(void *arg) {
	const int *fds = arg; /* its stdin (-1: nothing), its stdout */
	int from = fds[0] >= 0 ? fds[0] : open("/dev/null", O_RDONLY);
	if (dup2(fds[1], STDOUT_FILENO) < 0 || from < 0 || dup2(from, STDIN_FILENO) < 0) _exit(127);
	child_close_from(3);
	setsid();
	bgprio_child();
}

/* Starts r1net for j; false (j left as it was) when it cannot run. */
static bool spawn(podnet_job_t *j) {
	const char *bin = getenv("R1_NET_BIN");
	if (!bin || !*bin) bin = DEFAULT_BIN;
	/* What Last.fm's need comes on stdin; an update's check needs nothing. */
	bool name_only = j->kind == PODNET_LF_SIGNIN || j->kind == PODNET_LF_SEND || j->kind == PODNET_UP_CHECK;
	char lim[3][24];
	snprintf(lim[0], sizeof lim[0], "%llu", (unsigned long long)j->max_bytes);
	snprintf(lim[1], sizeof lim[1], "%u", j->deadline_s);
	snprintf(lim[2], sizeof lim[2], "%u", j->stall_s);
	bool get = j->kind == PODNET_GET;
	const char *argv[8] = {"r1net", kind_names[j->kind], name_only ? NULL : j->arg, get ? j->path : NULL,
		get ? lim[0] : NULL, lim[1], lim[2], NULL};
	if (j->kind == PODNET_UP_GET) {
		argv[3] = lim[0];
		argv[4] = j->sha256;
		argv[5] = j->path;
		argv[6] = NULL;
	}
	int out[2], in[2] = {-1, -1};
	if (pipe(out) < 0) {
		printf("podcasts: no pipe for r1net: %s\n", strerror(errno));
		return false;
	}
	if (j->stdin_text && pipe(in) < 0) {
		printf("podcasts: no pipe for r1net: %s\n", strerror(errno));
		close(out[0]);
		close(out[1]);
		return false;
	}
	if (in[1] >= 0) fcntl(in[1], F_SETFD, FD_CLOEXEC);
	fcntl(out[0], F_SETFD, FD_CLOEXEC); /* other helpers started later do not hold it */
	fflush(stdout);
	const int theirs[2] = {in[0], out[1]};
	pid_t pid = child_start(bin, argv, r1net_setup, (void *)theirs);
	if (pid < 0) {
		printf("podcasts: cannot start r1net: %s\n", strerror(errno));
		close(out[0]);
		close(out[1]);
		if (in[0] >= 0) {
			close(in[0]);
			close(in[1]);
		}
		return false;
	}
	close(out[1]);
	if (in[0] >= 0) {
		close(in[0]);
		write_stdin(j, in[1]);
	}
	fcntl(out[0], F_SETFL, fcntl(out[0], F_GETFL) | O_NONBLOCK);
	pn.pid = pid;
	pn.fd = out[0];
	pn.cur = j;
	j->clock_sets = wifi_clock_sets();
	pn.done_seen = pn.error_seen = false;
	pn.rx_len = 0;
	pn.skipping = false;
	if (!loop_add(pn.loop, pn.fd, POLLIN, on_out, NULL)) {
		printf("podcasts: cannot watch r1net's answers\n");
		kill(pid, SIGKILL);
		close_out();
		reap_soon();
		return true; /* it ends as failed once reaped */
	}
	printf("podcasts: r1net %s started (pid %d)\n", kind_names[j->kind], (int)pid);
	return true;
}

/* The first job of the queue that may start (not held for the clock); NULL none. */
static podnet_job_t *ready(void) {
	podnet_job_t *j = pn.queue;
	while (j && j->clock_held) j = j->next;
	return j;
}

/* The next job, if none runs and the gate lets it; the idle callback once nothing is left (a job held for the
 * clock is not nothing). */
static void next(void) {
	if (pn.starting || pn.stopping || !pn.loop) return;
	pn.starting = true;
	podnet_job_t *j;
	while (!pn.cur && (j = ready())) {
		bool go = !pn.gate || pn.gate(j);
		if (pn.cur) break;
		if (ready() != j) continue; /* the gate ended it (a download refused for space) */
		if (!go) break;
		unqueue(j);
		if (spawn(j)) {
			if (pn.cur) break;
			continue; /* it could not be watched, and was reaped already */
		}
		memset(&line_buf, 0, sizeof line_buf);
		line_buf.kind = POD_LINE_ERROR;
		snprintf(line_buf.error, sizeof line_buf.error, "exit");
		snprintf(line_buf.detail, sizeof line_buf.detail, "r1net could not start");
		pod_line_t last = line_buf;
		end_job(j, PODNET_FAILED, &last);
	}
	pn.starting = false;
	if (!pn.cur && !pn.queue && pn.idle) pn.idle();
}

/* Kills cur: it ends (cancelled) or goes back in the queue (stopped) once the timer has reaped it, never from
 * inside this call (which may come from the job's own on_line). */
static void kill_cur(bool requeue) {
	if (!pn.cur) return;
	if (requeue) pn.cur->stopped = true;
	else pn.cur->cancelled = true;
	if (pn.pid > 0) kill(pn.pid, SIGKILL);
	close_out();
	if (!pn.reap_timer) pn.reap_timer = lv_timer_create(reap_tick, REAP_TICK_MS, NULL);
}

/* ---- podnet.h ----------------------------------------------------------------------------------------------- */

void podnet_wipe(void *p, size_t n) {
	memset(p, 0, n);
	__asm__ volatile("" : : "r"(p) : "memory");
}

void podnet_start(loop_t *loop, bool (*gate)(const podnet_job_t *j), void (*idle)(void)) {
	pn.loop = loop;
	pn.gate = gate;
	pn.idle = idle;
}

void podnet_shutdown(void) {
	pn.stopping = true; /* an on_end below that adds a job gets it back as stopped */
	if (pn.reap_timer) lv_timer_delete(pn.reap_timer);
	pn.reap_timer = NULL;
	if (pn.pid > 0) {
		kill(pn.pid, SIGKILL);
		waitpid(pn.pid, NULL, 0);
		pn.pid = 0;
	}
	close_out();
	podnet_job_t *j = pn.cur;
	pn.cur = NULL;
	if (j) end_job(j, PODNET_STOPPED, NULL);
	while ((j = pn.queue)) {
		pn.queue = j->next;
		end_job(j, PODNET_STOPPED, NULL);
	}
	free(pn.rx);
	pn.rx = NULL;
	pn.loop = NULL;
	pn.stopping = false;
}

podnet_job_t *podnet_job(podnet_kind_t kind, podnet_order_t order, const char *arg, const char *path) {
	podnet_job_t *j = calloc(1, sizeof *j);
	if (!j) return NULL;
	j->kind = kind;
	j->order = order;
	snprintf(j->arg, sizeof j->arg, "%s", arg ? arg : "");
	snprintf(j->path, sizeof j->path, "%s", path ? path : "");
	return j;
}

void podnet_add(podnet_job_t *j) {
	if (!j) return;
	if (!pn.loop || pn.stopping) {
		end_job(j, PODNET_STOPPED, NULL);
		return;
	}
	enqueue(j, false);
	if (pn.cur && !pn.cur->cancelled && !pn.cur->stopped && j->order < pn.cur->order) {
		printf("podcasts: a %s comes first: the %s stops until it is done\n", kind_names[j->kind],
			pn.cur->order == PODNET_LAST ? "download" : pn.cur->kind == PODNET_UP_GET ? "update" : "cover");
		kill_cur(true);
	}
	next();
}

bool podnet_cancel(podnet_job_t *j) {
	if (!j) return false;
	if (j == pn.cur) {
		if (j->cancelled) return true;
		if (j->stopped) { /* on its way back to the queue: it ends there instead */
			j->stopped = false;
			j->cancelled = true;
			return true;
		}
		kill_cur(false);
		return true;
	}
	if (!unqueue(j)) return false;
	end_job(j, PODNET_CANCELLED, NULL);
	next(); /* the idle callback, when it was the last */
	return true;
}

void podnet_kick(void) {
	next();
}

void podnet_clock_changed(void) {
	bool set = wifi_clock_sets() > 0, coming = wifi_clock_coming();
	for (podnet_job_t *j = pn.queue, *after; j; j = after) {
		after = j->next;
		if (!j->clock_held) continue;
		if (set) {
			printf("podcasts: the clock is set: r1net %s again\n", kind_names[j->kind]);
			j->clock_held = false;
			j->clock_retried = true;
		} else if (!coming) {
			unqueue(j);
			memset(&line_buf, 0, sizeof line_buf);
			line_buf.kind = POD_LINE_ERROR;
			snprintf(line_buf.error, sizeof line_buf.error, "clock");
			snprintf(line_buf.detail, sizeof line_buf.detail, "%s", j->clock_detail);
			printf("podcasts: r1net %s failed: clock (the clock was not set: %s)\n", kind_names[j->kind],
				line_buf.detail);
			pod_line_t last = line_buf;
			end_job(j, PODNET_FAILED, &last); /* (its on_end may add or cancel jobs: after is looked up again) */
			after = pn.queue;
		}
	}
	next();
}

bool podnet_idle(void) {
	return !pn.cur && !pn.queue;
}

const podnet_job_t *podnet_running(void) {
	return pn.cur;
}
