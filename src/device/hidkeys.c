#ifndef _GNU_SOURCE
#define _GNU_SOURCE /* pipe2 */
#endif
#include "src/device/hidkeys.h"
#include <endian.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/usb/functionfs.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define EP_PATH_MAX 300
#define RELEASE_DELAY_US 30000
#define QUEUE_MAX 3     /* presses waiting for the host; more are dropped */
#define KICK_SIGNAL SIGUSR2 /* ends a write blocked on ep1 (EINTR): the press thread's stop */
#define KICK_STEP_NS 5000000L
#define HID_DT_HID 0x21
#define HID_DT_REPORT 0x22
#define HID_REQ_GET_REPORT 0x01
#define HID_REQ_SET_IDLE 0x0a

/* Five 1-bit keys in hidkeys_key_t's order (bit 0 Volume Increment ... bit 4 Scan Previous
 * Track), three constant bits: a 1-byte report. */
static const uint8_t report_desc[] = {
	0x05, 0x0c,       /* Usage Page (Consumer) */
	0x09, 0x01,       /* Usage (Consumer Control) */
	0xa1, 0x01,       /* Collection (Application) */
	0x15, 0x00,       /*   Logical Minimum (0) */
	0x25, 0x01,       /*   Logical Maximum (1) */
	0x75, 0x01,       /*   Report Size (1) */
	0x95, 0x05,       /*   Report Count (5) */
	0x09, 0xe9,       /*   Usage (Volume Increment) */
	0x09, 0xea,       /*   Usage (Volume Decrement) */
	0x09, 0xcd,       /*   Usage (Play/Pause) */
	0x09, 0xb5,       /*   Usage (Scan Next Track) */
	0x09, 0xb6,       /*   Usage (Scan Previous Track) */
	0x81, 0x02,       /*   Input (Data,Var,Abs) */
	0x75, 0x03,       /*   Report Size (3) */
	0x95, 0x01,       /*   Report Count (1) */
	0x81, 0x03,       /*   Input (Const) */
	0xc0,             /* End Collection */
};

#define KEY_COUNT 5 /* hidkeys_key_t's */
static const char *const key_words[KEY_COUNT] = {"up", "down", "playpause", "next", "prev"};

const char *hidkeys_key_word(hidkeys_key_t key) {
	return (unsigned)key < KEY_COUNT ? key_words[key] : "?";
}

struct hid_desc {
	uint8_t bLength, bDescriptorType;
	uint16_t bcdHID;
	uint8_t bCountryCode, bNumDescriptors, bRepType;
	uint16_t wRepLength;
} __attribute__((packed));

struct one_speed {
	struct usb_interface_descriptor intf;
	struct hid_desc hid;
	struct usb_endpoint_descriptor_no_audio ep;
} __attribute__((packed));

struct descriptors {
	struct usb_functionfs_descs_head_v2 header;
	__le32 fs_count, hs_count;
	struct one_speed fs, hs;
} __attribute__((packed));

static void fill_speed(struct one_speed *s, int interval) {
	s->intf = (struct usb_interface_descriptor){.bLength = USB_DT_INTERFACE_SIZE, .bDescriptorType = USB_DT_INTERFACE,
		.bNumEndpoints = 1, .bInterfaceClass = 3, .bInterfaceSubClass = 0, .bInterfaceProtocol = 0, .iInterface = 0};
	s->hid = (struct hid_desc){.bLength = 9, .bDescriptorType = HID_DT_HID, .bcdHID = htole16(0x0111), .bCountryCode = 0,
		.bNumDescriptors = 1, .bRepType = HID_DT_REPORT, .wRepLength = htole16(sizeof report_desc)};
	s->ep = (struct usb_endpoint_descriptor_no_audio){.bLength = USB_DT_ENDPOINT_SIZE, .bDescriptorType = USB_DT_ENDPOINT,
		.bEndpointAddress = 1 | USB_DIR_IN, .bmAttributes = USB_ENDPOINT_XFER_INT, .wMaxPacketSize = htole16(8), .bInterval = interval};
}

static void fill_descriptors(struct descriptors *d) {
	memset(d, 0, sizeof *d);
	d->header.magic = htole32(FUNCTIONFS_DESCRIPTORS_MAGIC_V2);
	d->header.flags = htole32(FUNCTIONFS_HAS_FS_DESC | FUNCTIONFS_HAS_HS_DESC);
	d->header.length = htole32(sizeof *d);
	d->fs_count = htole32(3);
	d->hs_count = htole32(3);
	fill_speed(&d->fs, 10);
	fill_speed(&d->hs, 7); /* 2^(7-1) x 125 us = 8 ms */
}

size_t hidkeys_descriptors(uint8_t *out, size_t cap) {
	struct descriptors d;
	fill_descriptors(&d);
	if (cap < sizeof d) return 0;
	memcpy(out, &d, sizeof d);
	return sizeof d;
}

size_t hidkeys_report_descriptor(uint8_t *out, size_t cap) {
	if (cap < sizeof report_desc) return 0;
	memcpy(out, report_desc, sizeof report_desc);
	return sizeof report_desc;
}

struct hidkeys {
	char fake[EP_PATH_MAX]; /* R1_HID_FAKE: the file presses go to; empty on a device */
	char dir[EP_PATH_MAX];
	int ep0;
	atomic_int ep1;         /* opened by the ep0 thread on the first ENABLE */
	atomic_bool enabled;
	atomic_bool suspended;  /* the host has suspended the bus: it polls nothing until it resumes */
	atomic_bool stopping;
	int wake[2];            /* stop writes wake[1]; the ep0 thread polls wake[0] */
	pthread_t thread;
	bool threaded;
	/* The press thread's queue, under mu. */
	pthread_mutex_t mu;
	pthread_cond_t cv;
	hidkeys_key_t queue[QUEUE_MAX];
	int queued;
	pthread_t presser;
	bool pressing;          /* the press thread runs */
	atomic_bool pressed_out; /* it has ended (stop's kicks stop) */
};

/* The reply to a SETUP; every branch is the probe's, which a PC and a phone accepted. */
static void answer_setup(hidkeys_t *h, const struct usb_ctrlrequest *c) {
	unsigned len = le16toh(c->wLength), val = le16toh(c->wValue);
	if (c->bRequestType == 0x81 && c->bRequest == USB_REQ_GET_DESCRIPTOR && (val >> 8) == HID_DT_REPORT) {
		if (write(h->ep0, report_desc, len < sizeof report_desc ? len : sizeof report_desc) < 0) perror("hidkeys: report descriptor");
	} else if (c->bRequestType == 0x81 && c->bRequest == USB_REQ_GET_DESCRIPTOR && (val >> 8) == HID_DT_HID) {
		struct descriptors d;
		fill_descriptors(&d);
		if (write(h->ep0, &d.hs.hid, len < sizeof d.hs.hid ? len : sizeof d.hs.hid) < 0) perror("hidkeys: hid descriptor");
	} else if (c->bRequestType == 0x21 && c->bRequest == HID_REQ_SET_IDLE) {
		if (read(h->ep0, NULL, 0) < 0) perror("hidkeys: SET_IDLE");
	} else if (c->bRequestType == 0xa1 && c->bRequest == HID_REQ_GET_REPORT) {
		uint8_t none = 0;
		if (write(h->ep0, &none, 1) < 0) perror("hidkeys: GET_REPORT");
	} else if (c->bRequestType & USB_DIR_IN) {
		(void)!read(h->ep0, NULL, 0); /* a read on an IN request stalls it */
	} else {
		(void)!write(h->ep0, NULL, 0); /* a write on an OUT request stalls it */
	}
}

static void on_event(hidkeys_t *h, const struct usb_functionfs_event *ev) {
	switch (ev->type) {
	case FUNCTIONFS_ENABLE:
		if (atomic_load(&h->ep1) < 0) {
			char p[EP_PATH_MAX + 8];
			snprintf(p, sizeof p, "%s/ep1", h->dir);
			int fd = open(p, O_RDWR | O_CLOEXEC);
			if (fd < 0) perror("hidkeys: open ep1");
			atomic_store(&h->ep1, fd);
		}
		atomic_store(&h->suspended, false);
		atomic_store(&h->enabled, true);
		break;
	case FUNCTIONFS_DISABLE:
	case FUNCTIONFS_UNBIND: atomic_store(&h->enabled, false); break;
	/* A sleeping host (a laptop's lid, autosuspend) keeps the function enabled but polls nothing. */
	case FUNCTIONFS_SUSPEND: atomic_store(&h->suspended, true); break;
	case FUNCTIONFS_RESUME: atomic_store(&h->suspended, false); break;
	case FUNCTIONFS_SETUP: answer_setup(h, &ev->u.setup); break;
	default: break; /* BIND */
	}
}

/* ep0 is non-blocking and polled together with the wake pipe: closing a file from another
 * thread does not wake a read() blocked on it. */
static void *ep0_loop(void *arg) {
	hidkeys_t *h = arg;
	struct usb_functionfs_event ev[4];
	struct pollfd pfd[2] = {{.fd = h->ep0, .events = POLLIN}, {.fd = h->wake[0], .events = POLLIN}};
	while (!atomic_load(&h->stopping)) {
		if (poll(pfd, 2, -1) < 0) {
			if (errno == EINTR) continue;
			return NULL;
		}
		if (pfd[1].revents) return NULL;
		if (pfd[0].revents & (POLLERR | POLLHUP | POLLNVAL)) return NULL;
		ssize_t n = read(h->ep0, ev, sizeof ev);
		if (n < 0) {
			if (errno == EINTR || errno == EAGAIN) continue;
			fprintf(stderr, "hidkeys: ep0 read: %s\n", strerror(errno));
			return NULL;
		}
		if (n == 0) return NULL;
		for (ssize_t i = 0; i < n / (ssize_t)sizeof ev[0]; i++) on_event(h, &ev[i]);
	}
	return NULL;
}

static void close_fd(int *fd) {
	if (*fd >= 0) close(*fd);
	*fd = -1;
}

static bool usable(hidkeys_t *h) {
	return atomic_load(&h->enabled) && !atomic_load(&h->suspended) && atomic_load(&h->ep1) >= 0 && !atomic_load(&h->stopping);
}

/* The report, then the release RELEASE_DELAY_US later. A write on ep1 completes only when the
 * host polls the endpoint: never while it sleeps, or when nothing on it reads the keys. The
 * function's disable (the unbind) or a KICK_SIGNAL ends it. */
static void send_press(hidkeys_t *h, hidkeys_key_t key) {
	int fd = atomic_load(&h->ep1);
	if (!usable(h)) return;
	uint8_t report = (uint8_t)(1u << key), release = 0x00;
	if (write(fd, &report, 1) != 1) {
		if (!atomic_load(&h->stopping)) fprintf(stderr, "hidkeys: press: %s\n", strerror(errno));
		return;
	}
	usleep(RELEASE_DELAY_US);
	/* Always the release, unless stopping (the unbind releases it on the host). */
	while (write(fd, &release, 1) != 1 && errno == EINTR && !atomic_load(&h->stopping)) {
	}
}

/* The presses, one at a time, off the caller's thread. */
static void *press_loop(void *arg) {
	hidkeys_t *h = arg;
	pthread_mutex_lock(&h->mu);
	for (;;) {
		while (!h->queued && !atomic_load(&h->stopping)) pthread_cond_wait(&h->cv, &h->mu);
		if (atomic_load(&h->stopping)) break;
		hidkeys_key_t key = h->queue[0];
		h->queued--;
		memmove(h->queue, h->queue + 1, (size_t)h->queued * sizeof h->queue[0]);
		pthread_mutex_unlock(&h->mu);
		send_press(h, key);
		pthread_mutex_lock(&h->mu);
	}
	pthread_mutex_unlock(&h->mu);
	atomic_store(&h->pressed_out, true);
	return NULL;
}

static void on_kick(int sig) {
	(void)sig; /* only to interrupt the press thread's write */
}

hidkeys_t *hidkeys_start(const char *ffs_dir) {
	hidkeys_t *h = calloc(1, sizeof *h);
	if (!h) return NULL;
	h->ep0 = h->wake[0] = h->wake[1] = -1;
	atomic_init(&h->ep1, -1);
	atomic_init(&h->enabled, false);
	atomic_init(&h->suspended, false);
	atomic_init(&h->stopping, false);
	atomic_init(&h->pressed_out, false);
	const char *fake = getenv("R1_HID_FAKE");
	if (fake && *fake) {
		snprintf(h->fake, sizeof h->fake, "%s", fake);
		return h;
	}
	char p[EP_PATH_MAX + 8];
	snprintf(h->dir, sizeof h->dir, "%s", ffs_dir);
	snprintf(p, sizeof p, "%s/ep0", h->dir);
	h->ep0 = open(p, O_RDWR | O_CLOEXEC);
	if (h->ep0 < 0) {
		fprintf(stderr, "hidkeys: open %s: %s\n", p, strerror(errno));
		goto fail;
	}
	struct descriptors d;
	fill_descriptors(&d);
	struct usb_functionfs_strings_head strings = {.magic = htole32(FUNCTIONFS_STRINGS_MAGIC), .length = htole32(sizeof strings)};
	if (write(h->ep0, &d, sizeof d) != (ssize_t)sizeof d || write(h->ep0, &strings, sizeof strings) != (ssize_t)sizeof strings) {
		fprintf(stderr, "hidkeys: descriptors: %s\n", strerror(errno));
		goto fail;
	}
	int fl = fcntl(h->ep0, F_GETFL);
	if (fl < 0 || fcntl(h->ep0, F_SETFL, fl | O_NONBLOCK) < 0 || pipe2(h->wake, O_CLOEXEC) < 0) goto fail;
	/* No SA_RESTART: the kick's write returns EINTR. Once for the process; the handler does nothing. */
	struct sigaction sa = {.sa_handler = on_kick};
	sigemptyset(&sa.sa_mask);
	if (sigaction(KICK_SIGNAL, &sa, NULL) != 0) goto fail;
	if (pthread_mutex_init(&h->mu, NULL) != 0) goto fail;
	if (pthread_cond_init(&h->cv, NULL) != 0) {
		pthread_mutex_destroy(&h->mu);
		goto fail;
	}
	if (pthread_create(&h->presser, NULL, press_loop, h) != 0) {
		pthread_cond_destroy(&h->cv);
		pthread_mutex_destroy(&h->mu);
		goto fail;
	}
	h->pressing = true;
	if (pthread_create(&h->thread, NULL, ep0_loop, h) != 0) {
		hidkeys_stop(h);
		return NULL;
	}
	h->threaded = true;
	return h;
fail:
	close_fd(&h->ep0);
	close_fd(&h->wake[0]);
	close_fd(&h->wake[1]);
	free(h);
	return NULL;
}

static bool fake_press(const hidkeys_t *h, hidkeys_key_t key) {
	FILE *f = fopen(h->fake, "a");
	if (!f) return false;
	fprintf(f, "%s\n", hidkeys_key_word(key));
	return fclose(f) == 0;
}

bool hidkeys_press(hidkeys_t *h, hidkeys_key_t key) {
	if (!h || (unsigned)key >= KEY_COUNT) return false;
	if (h->fake[0]) return fake_press(h, key);
	if (!h->pressing || !usable(h)) return false;
	pthread_mutex_lock(&h->mu);
	bool room = h->queued < QUEUE_MAX; /* else the host is not taking them: dropped */
	if (room) {
		h->queue[h->queued++] = key;
		pthread_cond_signal(&h->cv);
	}
	pthread_mutex_unlock(&h->mu);
	return room;
}

void hidkeys_stop(hidkeys_t *h) {
	if (!h) return;
	atomic_store(&h->stopping, true);
	if (h->pressing) {
		pthread_mutex_lock(&h->mu);
		pthread_cond_signal(&h->cv);
		pthread_mutex_unlock(&h->mu);
		/* A write blocked on ep1 ends at the kick; one sent just before the write began misses it,
		 * so until the thread is out. */
		while (!atomic_load(&h->pressed_out)) {
			pthread_kill(h->presser, KICK_SIGNAL);
			struct timespec ts = {0, KICK_STEP_NS};
			nanosleep(&ts, NULL);
		}
		pthread_join(h->presser, NULL);
		pthread_cond_destroy(&h->cv);
		pthread_mutex_destroy(&h->mu);
	}
	if (h->threaded) {
		(void)!write(h->wake[1], "x", 1);
		pthread_join(h->thread, NULL);
	}
	int ep1 = atomic_load(&h->ep1);
	close_fd(&ep1);
	close_fd(&h->ep0);
	close_fd(&h->wake[0]);
	close_fd(&h->wake[1]);
	free(h);
}
