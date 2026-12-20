#include "src/device/uacnode.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define NODE_PATH "/dev/uac_sa"
#define FRAME_BYTES 8 /* stereo int32 */

struct uacnode {
	int fd;
	char *rate_path; /* the fake's "<path>.rate"; NULL on the real node */
};

uacnode_t *uacnode_open(void) {
	const char *fake = getenv("R1_UAC_NODE");
	const char *path = fake && *fake ? fake : NODE_PATH;
	/* Non-blocking: the real node would block a reader, and a FIFO fake must open with no writer. */
	int fd = open(path, (fake && *fake ? O_RDONLY : O_RDWR) | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0) return NULL;
	uacnode_t *n = calloc(1, sizeof *n);
	if (!n) {
		close(fd);
		return NULL;
	}
	n->fd = fd;
	if (fake && *fake) {
		size_t cap = strlen(path) + sizeof ".rate";
		n->rate_path = malloc(cap);
		if (!n->rate_path) {
			uacnode_close(n);
			return NULL;
		}
		snprintf(n->rate_path, cap, "%s.rate", path);
	}
	return n;
}

long uacnode_read(uacnode_t *n, int32_t *frames, long max_frames) {
	if (!n || max_frames <= 0) return 0;
	ssize_t got = read(n->fd, frames, (size_t)max_frames * FRAME_BYTES);
	if (got < 0) return errno == EAGAIN || errno == EINTR ? 0 : -1;
	return got / FRAME_BYTES;
}

uint32_t uacnode_rate(uacnode_t *n) {
	if (!n) return 0;
	if (n->rate_path) {
		FILE *f = fopen(n->rate_path, "r");
		if (!f) return 0;
		unsigned long rate = 0;
		if (fscanf(f, "%lu", &rate) != 1) rate = 0;
		fclose(f);
		return (uint32_t)rate;
	}
	int state[3] = {0, 0, 0}; /* format, rate, bits */
	if (ioctl(n->fd, 1, state) != 0) return 0;
	return state[0] == 1 && state[2] == 32 && state[1] > 0 ? (uint32_t)state[1] : 0;
}

void uacnode_close(uacnode_t *n) {
	if (!n) return;
	close(n->fd);
	free(n->rate_path);
	free(n);
}
