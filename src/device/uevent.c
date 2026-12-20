#include "src/device/uevent.h"
#include <errno.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include <linux/netlink.h>

bool uevent_parse(const char *buf, size_t n, uevent_msg_t *out) {
	if (!buf || n == 0 || n >= sizeof(out->buf)) return false;
	if (n >= 8 && memcmp(buf, "libudev", 8) == 0) return false;
	memcpy(out->buf, buf, n);
	out->buf[n] = '\0';
	out->n = n;
	out->action = out->subsystem = out->name = out->state = NULL;
	out->devname = out->devtype = out->usb_state = NULL;
	/* The header: "action@devpath". */
	size_t hl = strlen(out->buf);
	char *at = memchr(out->buf, '@', hl);
	if (!at || at == out->buf) return false;
	*at = '\0';
	out->action = out->buf;
	for (size_t i = hl + 1; i < n;) {
		char *kv = out->buf + i;
		size_t l = strlen(kv);
		if (strncmp(kv, "ACTION=", 7) == 0) out->action = kv + 7;
		else if (strncmp(kv, "SUBSYSTEM=", 10) == 0) out->subsystem = kv + 10;
		else if (strncmp(kv, "DEVNAME=", 8) == 0) out->devname = kv + 8;
		else if (strncmp(kv, "DEVTYPE=", 8) == 0) out->devtype = kv + 8;
		else if (strncmp(kv, "USB_STATE=", 10) == 0) out->usb_state = kv + 10;
		else if (strncmp(kv, "POWER_SUPPLY_NAME=", 18) == 0) out->name = kv + 18;
		else if (strncmp(kv, "SWITCH_NAME=", 12) == 0) out->name = kv + 12;
		else if (strncmp(kv, "SWITCH_STATE=", 13) == 0) out->state = kv + 13;
		i += l + 1;
	}
	return true;
}

int uevent_open(void) {
	int fd = socket(AF_NETLINK, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, NETLINK_KOBJECT_UEVENT);
	if (fd < 0) return -1;
	struct sockaddr_nl sa;
	memset(&sa, 0, sizeof(sa));
	sa.nl_family = AF_NETLINK;
	sa.nl_groups = 1;
	if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
		close(fd);
		return -1;
	}
	return fd;
}

bool uevent_read(int fd, uevent_msg_t *out) {
	char buf[2048];
	for (;;) {
		ssize_t r = recv(fd, buf, sizeof(buf), 0);
		if (r < 0) {
			if (errno == EINTR) continue;
			return false;
		}
		if (uevent_parse(buf, (size_t)r, out)) return true;
	}
}
