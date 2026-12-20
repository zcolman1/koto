#include "src/core/bgprio.h"

#include <errno.h>
#include <sched.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>

#define BG_NICE 10
#define BATCH_POLICY 3 /* SCHED_BATCH: <sched.h> gives the name only with _GNU_SOURCE */
/* ioprio_set has no wrapper: <linux/ioprio.h>'s IOPRIO_WHO_PROCESS, and IOPRIO_CLASS_BE (best effort) at its lowest
 * level. Not the idle class: what it holds locked would wait for the card to go quiet. */
#define IO_WHO_PROCESS 1
#define IO_BEST_EFFORT_LAST (2 << 13 | 7)

static bool batch(void) {
	struct sched_param none = {.sched_priority = 0};
	return sched_setscheduler(0, BATCH_POLICY, &none) == 0; /* 0: this thread (Linux), as below */
}

static bool lower(void) {
	bool ok = batch();
	ok = setpriority(PRIO_PROCESS, 0, BG_NICE) == 0 && ok;
	syscall(SYS_ioprio_set, IO_WHO_PROCESS, 0, IO_BEST_EFFORT_LAST); /* only a hint: many schedulers ignore it */
	return ok;
}

void bgprio(const char *who) {
	if (!lower()) fprintf(stderr, "%s: the worker keeps its priority: %s\n", who, strerror(errno));
}

void bgprio_child(void) {
	lower();
}

void bgprio_stream(void) {
	batch();
}
