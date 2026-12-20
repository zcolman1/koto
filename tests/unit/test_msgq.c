#include "src/core/msgq.h"
#include "test.h"

#include <poll.h>
#include <pthread.h>
#include <time.h>
#include <unistd.h>

static long now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

static int fd_ready(int fd) {
	struct pollfd p = {.fd = fd, .events = POLLIN};
	return poll(&p, 1, 0) == 1 && (p.revents & POLLIN);
}

static void test_fifo_order(void) {
	msgq_t *q = msgq_create(sizeof(int), 4);
	int v;
	for (v = 1; v <= 3; v++) CHECK(msgq_push(q, &v));
	for (int want = 1; want <= 3; want++) {
		CHECK(msgq_pop(q, &v) && v == want);
	}
	CHECK(!msgq_pop(q, &v));
	msgq_destroy(q);
}

static void test_ring_wraps_around(void) {
	msgq_t *q = msgq_create(sizeof(int), 3);
	int v, out;
	for (int round = 0; round < 10; round++) {
		for (int i = 0; i < 2; i++) {
			v = round * 10 + i;
			CHECK(msgq_push(q, &v));
		}
		for (int i = 0; i < 2; i++) {
			CHECK(msgq_pop(q, &out) && out == round * 10 + i);
		}
	}
	msgq_destroy(q);
}

static void test_push_on_full_queue_fails_without_blocking(void) {
	msgq_t *q = msgq_create(sizeof(int), 2);
	int v = 1;
	CHECK(msgq_push(q, &v) && msgq_push(q, &v));
	CHECK(!msgq_push(q, &v)); /* returns at once */
	msgq_destroy(q);
}

static void test_fd_readable_only_while_nonempty(void) {
	msgq_t *q = msgq_create(sizeof(int), 4);
	int fd = msgq_fd(q), v = 7;
	CHECK(!fd_ready(fd));
	CHECK(msgq_push(q, &v));
	CHECK(fd_ready(fd));
	CHECK(msgq_push(q, &v));
	CHECK(fd_ready(fd));
	CHECK(msgq_pop(q, &v));
	CHECK(fd_ready(fd)); /* one item left */
	CHECK(msgq_pop(q, &v));
	CHECK(!fd_ready(fd));
	msgq_destroy(q);
}

static void *push_after_50ms(void *arg) {
	msgq_t *q = arg;
	struct timespec ts = {0, 50 * 1000000L};
	nanosleep(&ts, NULL);
	int v = 42;
	msgq_push(q, &v);
	return NULL;
}

static void test_pop_wait_wakes_on_push_from_other_thread(void) {
	msgq_t *q = msgq_create(sizeof(int), 4);
	pthread_t t;
	pthread_create(&t, NULL, push_after_50ms, q);
	long start = now_ms();
	int v = 0;
	CHECK(msgq_pop_wait(q, &v, -1));
	CHECK(v == 42);
	CHECK(now_ms() - start >= 40);
	pthread_join(t, NULL);
	msgq_destroy(q);
}

static void test_pop_wait_times_out(void) {
	msgq_t *q = msgq_create(sizeof(int), 4);
	int v = 0;
	long start = now_ms();
	CHECK(!msgq_pop_wait(q, &v, 30));
	long elapsed = now_ms() - start;
	CHECK(elapsed >= 25 && elapsed <= 200);
	msgq_destroy(q);
}

static void test_pop_wait_returns_immediately_when_nonempty(void) {
	msgq_t *q = msgq_create(sizeof(int), 4);
	int v = 5;
	msgq_push(q, &v);
	v = 0;
	CHECK(msgq_pop_wait(q, &v, -1) && v == 5);
	msgq_destroy(q);
}

static void test_deadline_math_survives_32bit_ms_overflow(void) {
	/* 30 days of uptime: 2.59e9 ms, past INT32_MAX (2.147e9). */
	struct timespec up = {.tv_sec = 30L * 86400, .tv_nsec = 500 * 1000000L};
	int64_t now = msgq_timespec_ms(up);
	CHECK(now == 2592000500LL);
	CHECK(msgq_ms_left(now + 30, now) == 30);
	CHECK(msgq_ms_left(now, now + 5) == 0);
	CHECK(msgq_ms_left(now + 2000000000LL, now) == 2000000000LL);
}

void run_msgq_tests(void) {
	RUN(test_deadline_math_survives_32bit_ms_overflow);
	RUN(test_fifo_order);
	RUN(test_ring_wraps_around);
	RUN(test_push_on_full_queue_fails_without_blocking);
	RUN(test_fd_readable_only_while_nonempty);
	RUN(test_pop_wait_wakes_on_push_from_other_thread);
	RUN(test_pop_wait_times_out);
	RUN(test_pop_wait_returns_immediately_when_nonempty);
}
