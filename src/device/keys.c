#include "src/device/keys.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#define DEFAULT_KEYS "/dev/input/event0:/dev/input/event2:/dev/input/event3"
#define MAX_NODES 8

key_action_t keys_map(uint16_t code) {
	switch (code) {
	case KEY_VOLUMEDOWN: return KEY_ACT_VOL_DOWN;
	case KEY_VOLUMEUP: return KEY_ACT_VOL_UP;
	case KEY_NEXTSONG: return KEY_ACT_NEXT;
	case KEY_PLAYPAUSE: return KEY_ACT_PLAYPAUSE;
	case KEY_PREVIOUSSONG: return KEY_ACT_PREV;
	case KEY_POWER: return KEY_ACT_POWER;
	default: return KEY_ACT_NONE;
	}
}

key_src_t keys_source_for(const char *device_name) {
	return device_name && strstr(device_name, "earpods") ? KEY_SRC_REMOTE : KEY_SRC_BUTTONS;
}

static uint64_t mono_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

typedef struct {
	loop_t *loop;
	int fd;
	key_src_t src;
	bool own_clock; /* its events are stamped with CLOCK_REALTIME, which jumps when the clock is set: not used */
	void (*on_key)(const key_event_t *, void *);
	void *ud;
	bool down[KEY_ACT_COUNT]; /* by action: pressed and not yet released */
} node_t;

#ifndef input_event_sec /* headers older than the 64-bit time_t */
#define input_event_sec time.tv_sec
#define input_event_usec time.tv_usec
#endif

uint64_t keys_event_ms(int64_t sec, int64_t usec, uint64_t now) {
	if (sec < 0 || usec < 0 || (sec == 0 && usec == 0)) return now;
	uint64_t at = (uint64_t)sec * 1000u + (uint64_t)usec / 1000u;
	return at < now ? at : now;
}

/* The loops below run to KEY_ACT_POWER, the last action. */
_Static_assert(KEY_ACT_POWER + 1 == KEY_ACT_COUNT, "KEY_ACT_POWER is the last key_action_t");

static node_t nodes[MAX_NODES];
static int nnodes;

/* The node is gone: a key it held will never be released, so report each release. */
static void drop(node_t *n, int fd) {
	loop_remove(n->loop, fd);
	close(fd);
	n->fd = -1;
	for (int a = KEY_ACT_NONE + 1; a <= KEY_ACT_POWER; a++) {
		if (!n->down[a]) continue;
		n->down[a] = false;
		key_event_t k = {.action = (key_action_t)a, .pressed = false, .src = n->src, .ms = mono_ms()};
		k.at = k.ms;
		n->on_key(&k, n->ud);
	}
}

static void on_readable(int fd, short revents, void *ud) {
	node_t *n = ud;
	(void)revents;
	struct input_event ev[16];
	for (;;) {
		ssize_t got = read(fd, ev, sizeof ev);
		if (got < 0) {
			if (errno == EINTR) continue;
			if (errno == EAGAIN) return;
			fprintf(stderr, "keys: read: %s; dropping node\n", strerror(errno));
			drop(n, fd);
			return;
		}
		if (got == 0) {
			fprintf(stderr, "keys: EOF; dropping node\n");
			drop(n, fd);
			return;
		}
		size_t count = (size_t)got / sizeof ev[0];
		for (size_t i = 0; i < count; i++) {
			if (ev[i].type != EV_KEY || ev[i].value == 2) continue;
			key_action_t a = keys_map(ev[i].code);
			if (a == KEY_ACT_NONE) continue;
			n->down[a] = ev[i].value != 0;
			key_event_t k = {.action = a, .pressed = ev[i].value != 0, .src = n->src, .ms = mono_ms()};
			k.at = n->own_clock ? k.ms : keys_event_ms((int64_t)ev[i].input_event_sec, (int64_t)ev[i].input_event_usec, k.ms);
			n->on_key(&k, n->ud);
		}
	}
}

void keys_read_pending(void) {
	for (int i = 0; i < nnodes; i++)
		if (nodes[i].fd >= 0) on_readable(nodes[i].fd, POLLIN, &nodes[i]);
}

bool keys_open(loop_t *l, void (*on_key)(const key_event_t *, void *), void *ud) {
	const char *env = getenv("R1_KEYS");
	char *list = strdup(env && *env ? env : DEFAULT_KEYS);
	if (!list) return false;
	int opened = 0;
	char *save = NULL;
	for (char *path = strtok_r(list, ":", &save); path; path = strtok_r(NULL, ":", &save)) {
		if (nnodes == MAX_NODES) {
			fprintf(stderr, "keys: too many nodes, ignoring %s\n", path);
			continue;
		}
		int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
		if (fd < 0) {
			fprintf(stderr, "keys: skipping %s: %s\n", path, strerror(errno));
			continue;
		}
		char name[64] = "";
		if (ioctl(fd, EVIOCGNAME(sizeof name - 1), name) < 0) name[0] = 0;
		node_t *n = &nodes[nnodes];
		*n = (node_t){.loop = l, .fd = fd, .src = keys_source_for(name), .on_key = on_key, .ud = ud};
		int clock = CLOCK_MONOTONIC;
		/* A FIFO in a check (ENOTTY) stamps its events itself. */
		if (ioctl(fd, EVIOCSCLOCKID, &clock) < 0 && errno != ENOTTY) {
			fprintf(stderr, "keys: %s keeps its own clock: %s\n", path, strerror(errno));
			n->own_clock = true;
		}
		if (!loop_add(l, fd, POLLIN, on_readable, n)) {
			fprintf(stderr, "keys: cannot watch %s\n", path);
			close(fd);
			n->fd = -1;
			continue;
		}
		nnodes++;
		opened++;
	}
	free(list);
	return opened > 0;
}
