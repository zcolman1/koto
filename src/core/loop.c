#include "loop.h"

#include <poll.h>
#include <stdlib.h>

typedef struct {
	loop_cb cb;
	void *ud;
	bool dead;
} slot_t;

struct loop {
	struct pollfd *fds;
	slot_t *slots; /* parallel to fds */
	int count, capacity;
	bool dispatching;
	bool has_dead;
};

loop_t *loop_create(void) {
	return calloc(1, sizeof(loop_t));
}

void loop_destroy(loop_t *l) {
	if (!l) return;
	free(l->fds);
	free(l->slots);
	free(l);
}

static int find(const loop_t *l, int fd) {
	for (int i = 0; i < l->count; i++) {
		if (l->fds[i].fd == fd && !l->slots[i].dead) return i;
	}
	return -1;
}

bool loop_add(loop_t *l, int fd, short events, loop_cb cb, void *ud) {
	if (fd < 0 || !cb || find(l, fd) >= 0) return false;
	if (l->count == l->capacity) {
		int cap = l->capacity ? l->capacity * 2 : 8;
		struct pollfd *fds = realloc(l->fds, (size_t)cap * sizeof *fds);
		if (!fds) return false;
		l->fds = fds;
		slot_t *slots = realloc(l->slots, (size_t)cap * sizeof *slots);
		if (!slots) return false;
		l->slots = slots;
		l->capacity = cap;
	}
	l->fds[l->count] = (struct pollfd){.fd = fd, .events = events};
	l->slots[l->count] = (slot_t){.cb = cb, .ud = ud};
	l->count++;
	return true;
}

static void compact(loop_t *l) {
	int out = 0;
	for (int i = 0; i < l->count; i++) {
		if (l->slots[i].dead) continue;
		l->fds[out] = l->fds[i];
		l->slots[out] = l->slots[i];
		out++;
	}
	l->count = out;
	l->has_dead = false;
}

void loop_remove(loop_t *l, int fd) {
	int i = find(l, fd);
	if (i < 0) return;
	if (l->dispatching) {
		/* Slots are indexed by the dispatch pass in progress: mark now,
		 * compact once it is over. */
		l->slots[i].dead = true;
		l->fds[i].fd = -1;
		l->has_dead = true;
		return;
	}
	l->slots[i] = l->slots[l->count - 1];
	l->fds[i] = l->fds[l->count - 1];
	l->count--;
}

int loop_run_once(loop_t *l, int timeout_ms) {
	int ready = poll(l->fds, (nfds_t)l->count, timeout_ms);
	if (ready <= 0) return ready;
	int dispatched = 0;
	/* Callbacks may add fds (count grows, realloc moves the arrays): only walk
	 * the slots that were polled, and re-index through l each time. */
	int polled = l->count;
	l->dispatching = true;
	for (int i = 0; i < polled; i++) {
		short revents = l->fds[i].revents;
		if (l->slots[i].dead || !revents) continue;
		slot_t s = l->slots[i];
		s.cb(l->fds[i].fd, revents, s.ud);
		dispatched++;
	}
	l->dispatching = false;
	if (l->has_dead) compact(l);
	return dispatched;
}
