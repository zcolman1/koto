#include "msgq.h"

#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <time.h>
#include <unistd.h>

struct msgq {
	pthread_mutex_t lock;
	unsigned char *buf;
	size_t item_size, capacity, head, count;
	int efd;
};

/* The eventfd counter is only ever 0 or 1: written on empty -> non-empty and
 * drained on non-empty -> empty, both under the lock. */
static void efd_signal(int efd) {
	uint64_t one = 1;
	ssize_t r = write(efd, &one, sizeof one);
	(void)r;
}

static void efd_drain(int efd) {
	uint64_t n;
	ssize_t r = read(efd, &n, sizeof n);
	(void)r;
}

int64_t msgq_timespec_ms(struct timespec ts) {
	/* time_t and long are 32-bit on the target: widen before multiplying. */
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

int64_t msgq_ms_left(int64_t deadline_ms, int64_t now_ms) {
	int64_t left = deadline_ms - now_ms;
	return left < 0 ? 0 : left;
}

static int64_t now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return msgq_timespec_ms(ts);
}

msgq_t *msgq_create(size_t item_size, size_t capacity) {
	if (item_size == 0 || capacity == 0) return NULL;
	msgq_t *q = calloc(1, sizeof *q);
	if (!q) return NULL;
	q->buf = malloc(item_size * capacity);
	q->efd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
	if (!q->buf || q->efd < 0) {
		if (q->efd >= 0) close(q->efd);
		free(q->buf);
		free(q);
		return NULL;
	}
	q->item_size = item_size;
	q->capacity = capacity;
	pthread_mutex_init(&q->lock, NULL);
	return q;
}

void msgq_destroy(msgq_t *q) {
	if (!q) return;
	pthread_mutex_destroy(&q->lock);
	close(q->efd);
	free(q->buf);
	free(q);
}

bool msgq_push(msgq_t *q, const void *item) {
	pthread_mutex_lock(&q->lock);
	if (q->count == q->capacity) {
		pthread_mutex_unlock(&q->lock);
		return false;
	}
	size_t tail = (q->head + q->count) % q->capacity;
	memcpy(q->buf + tail * q->item_size, item, q->item_size);
	if (q->count++ == 0) efd_signal(q->efd);
	pthread_mutex_unlock(&q->lock);
	return true;
}

bool msgq_pop(msgq_t *q, void *item) {
	pthread_mutex_lock(&q->lock);
	if (q->count == 0) {
		pthread_mutex_unlock(&q->lock);
		return false;
	}
	memcpy(item, q->buf + q->head * q->item_size, q->item_size);
	q->head = (q->head + 1) % q->capacity;
	if (--q->count == 0) efd_drain(q->efd);
	pthread_mutex_unlock(&q->lock);
	return true;
}

bool msgq_pop_wait(msgq_t *q, void *item, int timeout_ms) {
	int64_t deadline = timeout_ms < 0 ? 0 : now_ms() + timeout_ms;
	for (;;) {
		if (msgq_pop(q, item)) return true;
		int wait = -1;
		if (timeout_ms >= 0) {
			int64_t left = msgq_ms_left(deadline, now_ms());
			if (left == 0) return false;
			wait = (int)left; /* <= timeout_ms, so it fits */
		}
		struct pollfd p = {.fd = q->efd, .events = POLLIN};
		/* A wake-up may lose the race to another consumer, and EINTR is
		 * harmless: either way, go round again against the deadline. */
		if (poll(&p, 1, wait) < 0 && errno != EINTR) return false;
	}
}

int msgq_fd(msgq_t *q) {
	return q->efd;
}
