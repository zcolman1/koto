#include "src/core/loop.h"
#include "test.h"

#include <poll.h>
#include <stdint.h>
#include <sys/eventfd.h>
#include <unistd.h>

typedef struct {
	int calls, fd;
	short revents;
} seen_t;

static void on_ready(int fd, short revents, void *ud) {
	seen_t *s = ud;
	s->calls++;
	s->fd = fd;
	s->revents = revents;
	uint64_t n;
	if (read(fd, &n, sizeof n) < 0) {} /* drain so it is no longer ready */
}

static void kick(int fd) {
	uint64_t one = 1;
	if (write(fd, &one, sizeof one) < 0) {}
}

static void test_dispatches_ready_eventfd(void) {
	loop_t *l = loop_create();
	int efd = eventfd(0, EFD_NONBLOCK);
	seen_t s = {0};
	CHECK(loop_add(l, efd, POLLIN, on_ready, &s));
	kick(efd);
	CHECK(loop_run_once(l, 100) == 1);
	CHECK(s.calls == 1 && s.fd == efd && (s.revents & POLLIN));
	loop_destroy(l);
	close(efd);
}

static void test_timeout_returns_zero(void) {
	loop_t *l = loop_create();
	int efd = eventfd(0, EFD_NONBLOCK);
	seen_t s = {0};
	loop_add(l, efd, POLLIN, on_ready, &s);
	CHECK(loop_run_once(l, 20) == 0);
	CHECK(s.calls == 0);
	loop_destroy(l);
	close(efd);
}

static void test_removed_fd_not_dispatched(void) {
	loop_t *l = loop_create();
	int efd = eventfd(0, EFD_NONBLOCK);
	seen_t s = {0};
	loop_add(l, efd, POLLIN, on_ready, &s);
	loop_remove(l, efd);
	kick(efd);
	CHECK(loop_run_once(l, 20) == 0);
	CHECK(s.calls == 0);
	loop_destroy(l);
	close(efd);
}

static void test_dispatches_every_ready_fd(void) {
	loop_t *l = loop_create();
	int a = eventfd(0, EFD_NONBLOCK), b = eventfd(0, EFD_NONBLOCK);
	seen_t sa = {0}, sb = {0};
	loop_add(l, a, POLLIN, on_ready, &sa);
	loop_add(l, b, POLLIN, on_ready, &sb);
	kick(a);
	kick(b);
	CHECK(loop_run_once(l, 100) == 2);
	CHECK(sa.calls == 1 && sb.calls == 1);
	loop_destroy(l);
	close(a);
	close(b);
}

static void test_grows_past_initial_capacity(void) {
	enum { N = 40 };
	loop_t *l = loop_create();
	int fds[N];
	seen_t s[N] = {{0}};
	for (int i = 0; i < N; i++) {
		fds[i] = eventfd(0, EFD_NONBLOCK);
		CHECK(loop_add(l, fds[i], POLLIN, on_ready, &s[i]));
	}
	kick(fds[N - 1]);
	CHECK(loop_run_once(l, 100) == 1);
	CHECK(s[N - 1].calls == 1);
	loop_destroy(l);
	for (int i = 0; i < N; i++) close(fds[i]);
}

/* A callback may remove any fd, including itself and one not yet dispatched. */
typedef struct {
	loop_t *l;
	int other_fd;
	int calls;
} remover_t;

static void on_ready_remove_other_and_self(int fd, short revents, void *ud) {
	(void)revents;
	remover_t *r = ud;
	r->calls++;
	loop_remove(r->l, r->other_fd);
	loop_remove(r->l, fd);
}

static void test_removal_during_dispatch(void) {
	loop_t *l = loop_create();
	int a = eventfd(0, EFD_NONBLOCK), b = eventfd(0, EFD_NONBLOCK);
	remover_t ra = {l, b, 0};
	seen_t sb = {0};
	loop_add(l, a, POLLIN, on_ready_remove_other_and_self, &ra);
	loop_add(l, b, POLLIN, on_ready, &sb);
	kick(a);
	kick(b);
	CHECK(loop_run_once(l, 100) == 1); /* b was removed before its turn */
	CHECK(ra.calls == 1 && sb.calls == 0);
	CHECK(loop_run_once(l, 20) == 0);  /* both gone */
	loop_destroy(l);
	close(a);
	close(b);
}

/* A callback that adds fds (forcing the arrays to grow mid-pass) is safe, and
 * the new fds take part from the next pass. */
typedef struct {
	loop_t *l;
	int fds[20];
	seen_t seen[20];
	int calls;
} adder_t;

static void on_ready_add_many(int fd, short revents, void *ud) {
	(void)fd;
	(void)revents;
	adder_t *a = ud;
	a->calls++;
	for (int i = 0; i < 20; i++) {
		a->fds[i] = eventfd(0, EFD_NONBLOCK);
		loop_add(a->l, a->fds[i], POLLIN, on_ready, &a->seen[i]);
	}
}

static void test_add_during_dispatch(void) {
	loop_t *l = loop_create();
	int efd = eventfd(0, EFD_NONBLOCK);
	adder_t a = {.l = l};
	loop_add(l, efd, POLLIN, on_ready_add_many, &a);
	kick(efd);
	CHECK(loop_run_once(l, 100) == 1);
	CHECK(a.calls == 1);
	kick(a.fds[19]);
	CHECK(loop_run_once(l, 100) == 2); /* efd is never drained, so it fires again */
	CHECK(a.seen[19].calls == 1);
	loop_destroy(l);
	close(efd);
	for (int i = 0; i < 20; i++) close(a.fds[i]);
}

void run_loop_tests(void) {
	RUN(test_dispatches_ready_eventfd);
	RUN(test_timeout_returns_zero);
	RUN(test_removed_fd_not_dispatched);
	RUN(test_dispatches_every_ready_fd);
	RUN(test_grows_past_initial_capacity);
	RUN(test_removal_during_dispatch);
	RUN(test_add_during_dispatch);
}
