/* evrate <node> <seconds>: counts touch reports (EV_SYN/SYN_REPORT) on an
 * input node, one "reports=<n>" line per second. Spec risk 3: how fast does
 * the R1's touch panel report? Stop the player first; run via tools/deploy.sh. */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "src/tools/evrate_count.h"

static int64_t mono_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

int main(int argc, char **argv) {
	char *end = NULL;
	long seconds = argc == 3 ? strtol(argv[2], &end, 10) : 0;
	if (argc != 3 || *end != '\0' || seconds < 1 || seconds > 3600) {
		fprintf(stderr, "usage: %s <input node> <seconds 1-3600>\n", argv[0]);
		return 2;
	}
	int fd = open(argv[1], O_RDONLY);
	if (fd < 0) {
		fprintf(stderr, "evrate: %s: %s\n", argv[1], strerror(errno));
		return 1;
	}
	int rc = evrate_run(fd, (int)seconds, mono_ms, stdout);
	if (rc != 0) fprintf(stderr, "evrate: %s: read failed or closed\n", argv[1]);
	close(fd);
	return rc == 0 ? 0 : 1;
}
