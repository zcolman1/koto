#include "src/device/aap.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#ifndef AF_BLUETOOTH
#define AF_BLUETOOTH 31
#endif
#define BTPROTO_L2CAP 0
#define AAP_PSM 0x1001

/* The kernel's sockaddr_l2 (bluetooth/l2cap.h, which the sysroot lacks). */
struct l2_addr {
	sa_family_t family;
	uint16_t psm; /* little-endian, like the R1 */
	uint8_t bdaddr[6]; /* the address backwards */
	uint16_t cid;
	uint8_t bdaddr_type;
} __attribute__((packed));

const uint8_t aap_hello[16] = {0x00, 0x00, 0x04, 0x00, 0x01, 0x00, 0x02, 0x00,
							   0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
const uint8_t aap_notify[10] = {0x04, 0x00, 0x04, 0x00, 0x0f, 0x00, 0xff, 0xff, 0xff, 0xff};

/* A battery packet: the header, opcode 0x0004, a count, then per part
 * [kind 01 level status 01]: kind 1 single, 2 right, 4 left, 8 case; status 1
 * charging, 2 discharging, 4 disconnected. */
#define HDR_LEN 7
#define PART_LEN 5
#define ST_CHARGING 1
#define ST_DISCONNECTED 4

void aap_battery_clear(aap_battery_t *b) {
	b->left = b->right = b->kase = b->single = (aap_cell_t){.level = -1};
}

bool aap_parse_battery(const uint8_t *p, size_t n, aap_battery_t *b) {
	static const uint8_t head[6] = {0x04, 0x00, 0x04, 0x00, 0x04, 0x00};
	if (n < HDR_LEN || memcmp(p, head, sizeof head) != 0) return false;
	size_t count = p[6];
	if (n < HDR_LEN + count * PART_LEN) return false;
	aap_battery_t out;
	aap_battery_clear(&out);
	for (size_t i = 0; i < count; i++) {
		const uint8_t *c = p + HDR_LEN + i * PART_LEN;
		aap_cell_t *cell = c[0] == 1 ? &out.single : c[0] == 2 ? &out.right : c[0] == 4 ? &out.left : c[0] == 8 ? &out.kase : NULL;
		if (!cell) continue;
		bool known = c[2] <= 100 && c[3] != ST_DISCONNECTED;
		*cell = (aap_cell_t){.level = known ? c[2] : -1, .charging = known && c[3] == ST_CHARGING};
	}
	*b = out;
	return true;
}

int aap_battery_overall(const aap_battery_t *b) {
	if (b->single.level >= 0) return b->single.level;
	int l = b->left.level, r = b->right.level;
	if (l < 0) return r;
	if (r < 0) return l;
	return l < r ? l : r;
}

void aap_link_init(aap_link_t *l) {
	l->fd = -1;
	l->state = AAP_CLOSED;
	aap_battery_clear(&l->bat);
}

bool aap_link_open(aap_link_t *l, const char *addr) {
	unsigned v[6];
	if (sscanf(addr, "%2x:%2x:%2x:%2x:%2x:%2x", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) != 6) {
		errno = EINVAL;
		return false;
	}
	struct l2_addr a = {.family = AF_BLUETOOTH, .psm = AAP_PSM};
	for (int i = 0; i < 6; i++) a.bdaddr[i] = (uint8_t)v[5 - i];
	int fd = socket(AF_BLUETOOTH, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, BTPROTO_L2CAP);
	if (fd < 0) return false;
	if (connect(fd, (struct sockaddr *)&a, sizeof a) < 0 && errno != EINPROGRESS) {
		int e = errno;
		close(fd);
		errno = e;
		return false;
	}
	aap_link_attach(l, fd);
	return true;
}

void aap_link_attach(aap_link_t *l, int fd) {
	aap_link_init(l);
	l->fd = fd;
	l->state = AAP_CONNECTING;
	int fl = fcntl(fd, F_GETFL);
	if (fl >= 0) fcntl(fd, F_SETFL, fl | O_NONBLOCK);
}

short aap_link_events(const aap_link_t *l) {
	return l->state == AAP_CONNECTING ? POLLOUT : POLLIN;
}

static bool send_all(int fd, const uint8_t *p, size_t n) {
	ssize_t w;
	while ((w = send(fd, p, n, MSG_NOSIGNAL)) < 0 && errno == EINTR) {}
	return w == (ssize_t)n;
}

static bool same(const aap_battery_t *a, const aap_battery_t *b) {
	const aap_cell_t *x[] = {&a->left, &a->right, &a->kase, &a->single}, *y[] = {&b->left, &b->right, &b->kase, &b->single};
	for (int i = 0; i < 4; i++) {
		if (x[i]->level != y[i]->level || x[i]->charging != y[i]->charging) return false;
	}
	return true;
}

aap_result_t aap_link_ready(aap_link_t *l, short revents) {
	if (l->fd < 0) return AAP_GONE;
	if (l->state == AAP_CONNECTING) {
		int err = 0;
		socklen_t len = sizeof err;
		if (getsockopt(l->fd, SOL_SOCKET, SO_ERROR, &err, &len) < 0 || err) return AAP_GONE;
		if (!(revents & POLLOUT)) return (revents & (POLLERR | POLLHUP)) ? AAP_GONE : AAP_IDLE;
		if (!send_all(l->fd, aap_hello, sizeof aap_hello)) return AAP_GONE;
		l->state = AAP_HELLO;
		return AAP_IDLE;
	}
	aap_result_t res = AAP_IDLE;
	for (;;) {
		uint8_t buf[1024];
		ssize_t n = recv(l->fd, buf, sizeof buf, 0);
		if (n < 0 && errno == EINTR) continue;
		if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
		if (n <= 0) return AAP_GONE; /* closed, or an error */
		if (l->state == AAP_HELLO) {
			/* The device answered the handshake: now it takes the request. */
			if (!send_all(l->fd, aap_notify, sizeof aap_notify)) return AAP_GONE;
			l->state = AAP_OPEN;
			continue;
		}
		aap_battery_t b;
		if (aap_parse_battery(buf, (size_t)n, &b) && !same(&b, &l->bat)) {
			l->bat = b;
			res = AAP_BATTERY;
		}
	}
	if (res == AAP_IDLE && (revents & (POLLERR | POLLHUP))) return AAP_GONE;
	return res;
}

void aap_link_close(aap_link_t *l) {
	if (l->fd >= 0) close(l->fd);
	aap_link_init(l);
}
