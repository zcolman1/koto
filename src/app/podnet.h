/* r1net's jobs for the podcasts, Last.fm and koto's updates: a queue run one job at a time, each job one r1net process whose stdout
 * lines are read on the main loop (podlogic's pod_line_parse) and handed to the job's owner. Everything here runs on
 * the UI thread. Env: R1_NET_BIN, the helper (default /usr/bin/r1net; build/host/r1net in host builds). Every line
 * logged starts "podcasts: ".
 *
 * The order: jobs of PODNET_FIRST (a search, a feed, an OPML file, Last.fm's) in the order added, then PODNET_COVER's
 * (covers, an update's download), then PODNET_LAST's (downloads). A job added while one of a later order runs stops it (a .part stays) and
 * it runs again, first of its order, once the others are done: r1net resumes the .part. A gate the owner gives (Wi-Fi) is
 * asked before each job starts; while it says no, nothing starts until podnet_kick.
 *
 * The clock: a job that fails "clock" (r1net: the server's certificate refused for its dates, at a time that may be
 * wrong until the network sets the clock) while the clock is still to be set from the network (wifi_clock_coming),
 * or was set while it ran, does not end: it waits in the queue (its error line is not handed on) and runs once more,
 * first of its order, when the clock is set (podnet_clock_changed). Should the clock not come after all, or the job
 * fail "clock" again, it ends failed then. With the clock set (or set by hand, clock.auto off), "clock" is a failure
 * like any other. */
#ifndef R1_APP_PODNET_H
#define R1_APP_PODNET_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "src/app/podlogic.h"
#include "src/core/loop.h"

#define PODNET_STDIN_MAX 65536 /* bytes of a job's stdin text: what r1net reads, and what a pipe holds */

typedef enum { PODNET_SEARCH, PODNET_FEED, PODNET_OPML, PODNET_GET, PODNET_LF_SIGNIN, PODNET_LF_SEND, PODNET_RADIO_SEARCH,
	PODNET_UP_CHECK, PODNET_UP_GET } podnet_kind_t;
typedef enum { PODNET_FIRST, PODNET_COVER, PODNET_LAST } podnet_order_t;
typedef enum {
	PODNET_DONE,      /* its done line came and r1net exited 0 */
	PODNET_FAILED,    /* last is its error line (or one made up when r1net gave none: "exit") */
	PODNET_CANCELLED, /* podnet_cancel */
	PODNET_STOPPED,   /* podnet_shutdown: the owner frees what it holds and keeps the files */
} podnet_end_t;

typedef struct podnet_job {
	podnet_kind_t kind;
	podnet_order_t order;
	char arg[2048];  /* search: the words; feed and get: the URL; opml: the file's path; Last.fm's: unused;
	                  * update-get: the version */
	char path[1100]; /* get: where the file goes (r1net writes <path>.part, then renames it) */
	/* get's limits (0: none, or r1net's default stall): the file's largest size (r1net fails "too-big" past it and
	 * removes the part), the whole job's time ("deadline", the part removed) and the time without data ("stalled",
	 * the part kept). The gate may set them as the job starts. */
	uint64_t max_bytes;
	unsigned deadline_s, stall_s;
	char sha256[65]; /* update-get: the image's; its size is max_bytes */
	int64_t tag;     /* the owner's (an episode's id, a show's) */
	void *ud;        /* the owner's */
	char *stdin_text; /* malloc'd, podnet's once added (NULL: stdin is /dev/null): written as the job starts, then wiped
	                   * and freed, as it is when the job ends without starting. Never logged. */
	bool no_wifi_up;  /* the gate cancels it, quietly, unless connected: it never turns Wi-Fi on or waits for it */
	/* Each line as it comes (the error and done lines too); NULL: none wanted. */
	void (*on_line)(struct podnet_job *j, const pod_line_t *l);
	/* Once, at the end; the job is freed after it. last: the error line for PODNET_FAILED, else NULL. */
	void (*on_end)(struct podnet_job *j, podnet_end_t end, const pod_line_t *last);
	struct podnet_job *next; /* podnet's */
	bool cancelled, stopped; /* podnet's: killed, to end as cancelled or to run again */
	bool clock_held;    /* podnet's: failed "clock", it waits in the queue for the clock */
	bool clock_retried; /* podnet's: it runs again after the clock was set: "clock" now ends it */
	int clock_sets;     /* podnet's: wifi_clock_sets as it started */
	char clock_detail[256]; /* podnet's: the held failure's detail, for its end should the clock not come */
} podnet_job_t;

/* gate(j): whether j may start now (NULL: always); it may also cancel j (podnet_cancel), and the next job is asked
 * then. idle(): the queue became empty, nothing runs. */
void podnet_start(loop_t *loop, bool (*gate)(const podnet_job_t *j), void (*idle)(void));
/* The running r1net killed and reaped; every job ends as PODNET_STOPPED, and one added meanwhile (by an on_end) too. */
void podnet_shutdown(void);
/* A new job (calloc'd, the texts cut to fit; NULL when out of memory), for podnet_add once its callbacks are set. */
podnet_job_t *podnet_job(podnet_kind_t kind, podnet_order_t order, const char *arg, const char *path);
/* Overwrites n bytes that held something secret, where a compiler cannot drop it (the R1's glibc, 2.22, has no
 * explicit_bzero). */
void podnet_wipe(void *p, size_t n);
/* Queues j (podnet owns it from now on) and starts it when it is its turn. */
void podnet_add(podnet_job_t *j);
/* A queued job ends now as PODNET_CANCELLED; the running one is killed and ends so once r1net is reaped (its lines
 * stop at once). False when j is not podnet's (ended already). */
bool podnet_cancel(podnet_job_t *j);
/* The gate may say yes now: the next job starts if it does. */
void podnet_kick(void);
/* The clock was set from the network, or it may not come now (a set failed or was given up, Wi-Fi went, clock.auto
 * off): the jobs held for it run again, or end failed when it is not coming (wifi.c); then podnet_kick. */
void podnet_clock_changed(void);
/* Nothing runs, nothing waits. */
bool podnet_idle(void);
/* The job that runs (or is being stopped), NULL none. */
const podnet_job_t *podnet_running(void);

#endif
