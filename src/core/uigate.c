#include "src/core/uigate.h"

#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <time.h>

static atomic_bool busy_now;
static atomic_int waiters;
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv;
static pthread_once_t once = PTHREAD_ONCE_INIT;

static void init_cv(void) {
	pthread_condattr_t a;
	pthread_condattr_init(&a);
	pthread_condattr_setclock(&a, CLOCK_MONOTONIC);
	pthread_cond_init(&cv, &a);
	pthread_condattr_destroy(&a);
}

void uigate_busy(bool busy) {
	atomic_store(&busy_now, busy);
	/* The lock only when someone waits: the UI pays two atomics a frame otherwise. */
	if (!busy && atomic_load(&waiters) > 0) {
		pthread_once(&once, init_cv);
		pthread_mutex_lock(&mu);
		pthread_cond_broadcast(&cv);
		pthread_mutex_unlock(&mu);
	}
}

void uigate_wait(int max_ms) {
	if (!atomic_load(&busy_now) || max_ms <= 0) return;
	pthread_once(&once, init_cv);
	struct timespec until;
	clock_gettime(CLOCK_MONOTONIC, &until);
	until.tv_nsec += (long)(max_ms % 1000) * 1000000L;
	until.tv_sec += max_ms / 1000 + until.tv_nsec / 1000000000L;
	until.tv_nsec %= 1000000000L;
	pthread_mutex_lock(&mu);
	atomic_fetch_add(&waiters, 1);
	while (atomic_load(&busy_now))
		if (pthread_cond_timedwait(&cv, &mu, &until) == ETIMEDOUT) break;
	atomic_fetch_sub(&waiters, 1);
	pthread_mutex_unlock(&mu);
}

bool uigate_logging;

#define NOTES 64
static struct {
	double start, end, busy; /* busy: the CPU time used over the span's length */
} notes[NOTES];
static atomic_uint note_n;

void uigate_note(double start_ms, double end_ms, double cpu_ms) {
	unsigned n = atomic_load(&note_n);
	notes[n % NOTES].start = start_ms;
	notes[n % NOTES].end = end_ms;
	notes[n % NOTES].busy = end_ms > start_ms ? cpu_ms / (end_ms - start_ms) : 0;
	atomic_store(&note_n, n + 1);
}

double uigate_overlap(double a, double b) {
	double sum = 0;
	unsigned n = atomic_load(&note_n);
	for (unsigned i = 0; i < NOTES && i < n; i++) {
		unsigned k = (n - 1 - i) % NOTES;
		double s = notes[k].start > a ? notes[k].start : a, e = notes[k].end < b ? notes[k].end : b;
		if (e > s) sum += (e - s) * notes[k].busy;
		if (notes[k].end < a) break;
	}
	return sum;
}
