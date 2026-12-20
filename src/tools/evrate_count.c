#include "evrate_count.h"

#include <errno.h>
#include <poll.h>
#include <unistd.h>

#define SECOND_MS 1000

bool evrate_is_report(const struct input_event *ev) {
	return ev->type == EV_SYN && ev->code == SYN_REPORT;
}

void evrate_feed(evrate_t *e, const struct input_event *ev, int64_t t_ms) {
	if (!evrate_is_report(ev)) return;
	/* Snap to the start of the whole second so the meter's windows are the
	 * run's seconds, not drifting from whenever an event happened to land. */
	ratemeter_add(&e->meter, (uint32_t)(t_ms / SECOND_MS * SECOND_MS));
}

uint32_t evrate_second(const evrate_t *e, int64_t tick_ms) {
	return ratemeter_rate(&e->meter, (uint32_t)tick_ms);
}

int evrate_run(int fd, int seconds, int64_t (*now_ms)(void), FILE *out) {
	evrate_t e = {{0, 0, 0}};
	int64_t t0 = now_ms();
	int next = 1; /* the next tick to print, in seconds */

	while (next <= seconds) {
		int64_t t = now_ms() - t0;
		while (next <= seconds && t >= (int64_t)next * SECOND_MS) {
			fprintf(out, "reports=%u\n", (unsigned)evrate_second(&e, (int64_t)next * SECOND_MS));
			fflush(out);
			next++;
		}
		if (next > seconds) break;

		/* Block until the next tick is due or the node has events. */
		int64_t wait = (int64_t)next * SECOND_MS - t;
		struct pollfd pfd = {.fd = fd, .events = POLLIN};
		int n = poll(&pfd, 1, (int)wait);
		if (n < 0) {
			if (errno == EINTR) continue;
			return -1;
		}
		if (n == 0) continue; /* deadline: the loop top prints the tick */

		struct input_event buf[64];
		ssize_t got = read(fd, buf, sizeof buf);
		if (got < 0) {
			if (errno == EINTR || errno == EAGAIN) continue;
			return -1;
		}
		if (got == 0) return -1;
		int64_t at = now_ms() - t0;
		for (size_t i = 0; i < (size_t)got / sizeof buf[0]; i++) evrate_feed(&e, &buf[i], at);
	}
	return 0;
}
