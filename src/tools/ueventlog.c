/* Step 5b's device probe: prints every kernel uevent as it arrives, the
 * header and then one KEY=VALUE per line, each message stamped with the wall
 * clock and CLOCK_MONOTONIC. Runs until killed.
 *   ueventlog > /tmp/uevents.txt & */

#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>

#include "src/device/uevent.h"

int main(void) {
	setvbuf(stdout, NULL, _IOLBF, 0);
	int fd = uevent_open();
	if (fd < 0) {
		perror("ueventlog: netlink");
		return 1;
	}
	struct pollfd p = {.fd = fd, .events = POLLIN};
	char buf[2048];
	for (;;) {
		if (poll(&p, 1, -1) < 0 && errno != EINTR) {
			perror("ueventlog: poll");
			return 1;
		}
		ssize_t n;
		while ((n = recv(fd, buf, sizeof buf - 1, MSG_DONTWAIT)) > 0) {
			buf[n] = '\0';
			struct timespec m;
			clock_gettime(CLOCK_MONOTONIC, &m);
			time_t now = time(NULL);
			char when[32];
			strftime(when, sizeof when, "%H:%M:%S", localtime(&now));
			printf("--- %s mono %ld.%03ld\n", when, (long)m.tv_sec, m.tv_nsec / 1000000L);
			for (ssize_t i = 0; i < n; i += (ssize_t)strlen(buf + i) + 1)
				if (buf[i]) printf("%s\n", buf + i);
		}
		if (n < 0 && errno == ENOBUFS) printf("--- messages lost (ENOBUFS)\n");
	}
}
