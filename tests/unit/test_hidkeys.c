#include "src/device/hidkeys.h"
#include "tests/unit/test.h"
#include <fcntl.h>
#include <linux/usb/functionfs.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

/* One speed's descriptors: interface (9), HID (9), endpoint (7). */
static void check_speed(const uint8_t *s, int interval) {
	CHECK(s[1] == 4 && s[5] == 3);           /* interface; class HID */
	CHECK(s[4] == 1);                        /* one endpoint */
	CHECK(s[9] == 9 && s[10] == 0x21);       /* HID descriptor */
	CHECK(s[14] == 1 && s[15] == 0x22);      /* one descriptor: the report descriptor */
	CHECK(le16(s + 16) == 33);               /* wRepLength: the report descriptor's */
	CHECK(s[18] == 7 && s[19] == 5 && s[20] == 0x81); /* endpoint IN 1 */
	CHECK((s[21] & 3) == 3);                 /* interrupt */
	CHECK(le16(s + 22) == 8);                /* max packet 8 */
	CHECK(s[24] == interval);
}

static void test_hidkeys_blob(void) {
	uint8_t b[256];
	CHECK(hidkeys_descriptors(b, 4) == 0); /* too small */
	size_t n = hidkeys_descriptors(b, sizeof b);
	CHECK(n == 70);
	CHECK(le32(b) == 3);        /* FUNCTIONFS_DESCRIPTORS_MAGIC_V2 */
	CHECK(le32(b + 4) == n);    /* the length field is the size */
	CHECK(le32(b + 8) == 3);    /* full and high speed */
	CHECK(le32(b + 12) == 3 && le32(b + 16) == 3);
	check_speed(b + 20, 10);
	check_speed(b + 20 + 25, 7);
}

/* Five 1-bit consumer usages (Volume Increment, Volume Decrement, Play/Pause, Scan Next Track,
 * Scan Previous Track), then three constant bits: a 1-byte report. */
static void test_hidkeys_report_descriptor(void) {
	static const uint8_t want[] = {0x05, 0x0c, 0x09, 0x01, 0xa1, 0x01, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x05,
		0x09, 0xe9, 0x09, 0xea, 0x09, 0xcd, 0x09, 0xb5, 0x09, 0xb6, 0x81, 0x02, 0x75, 0x03, 0x95, 0x01, 0x81, 0x03, 0xc0};
	uint8_t got[64];
	CHECK(hidkeys_report_descriptor(got, 4) == 0); /* too small */
	size_t n = hidkeys_report_descriptor(got, sizeof got);
	CHECK(n == sizeof want);
	CHECK(n == sizeof want && memcmp(got, want, n) == 0);
}

static void test_hidkeys_fake(void) {
	char dir[] = "/tmp/r1_test_hidkeys_XXXXXX";
	CHECK(mkdtemp(dir) != NULL);
	char fake_path[128];
	snprintf(fake_path, sizeof fake_path, "%s/keys", dir);
	setenv("R1_HID_FAKE", fake_path, 1);
	hidkeys_t *h = hidkeys_start("/nonexistent");
	CHECK(h != NULL);
	CHECK(!hidkeys_press(h, (hidkeys_key_t)99));
	CHECK(hidkeys_press(h, HIDKEY_VOL_UP));
	CHECK(hidkeys_press(h, HIDKEY_VOL_DOWN));
	CHECK(hidkeys_press(h, HIDKEY_PLAYPAUSE));
	CHECK(hidkeys_press(h, HIDKEY_NEXT));
	CHECK(hidkeys_press(h, HIDKEY_PREV));
	char buf[64] = "";
	FILE *f = fopen(fake_path, "r");
	CHECK(f != NULL);
	if (f) {
		size_t n = fread(buf, 1, sizeof buf - 1, f);
		buf[n] = '\0';
		fclose(f);
	}
	CHECK(strcmp(buf, "up\ndown\nplaypause\nnext\nprev\n") == 0);
	CHECK(strcmp(hidkeys_key_word(HIDKEY_PLAYPAUSE), "playpause") == 0);
	CHECK(strcmp(hidkeys_key_word((hidkeys_key_t)99), "?") == 0);
	hidkeys_stop(h);
	unsetenv("R1_HID_FAKE");
	unlink(fake_path);
	rmdir(dir);
}

static void test_hidkeys_no_ffs(void) {
	unsetenv("R1_HID_FAKE");
	CHECK(hidkeys_start("/nonexistent") == NULL);
	hidkeys_stop(NULL);
}

/* A plain file as ep0: start writes the descriptors then the (empty) strings table to it, the
 * thread reads end-of-file and ends, stop joins it. Not enabled by a host: no press. */
static void test_hidkeys_ep0_contents(void) {
	char dir[] = "/tmp/r1_test_hidkeys_XXXXXX";
	CHECK(mkdtemp(dir) != NULL);
	char p[128];
	snprintf(p, sizeof p, "%s/ep0", dir);
	close(open(p, O_CREAT | O_WRONLY, 0644));
	hidkeys_t *h = hidkeys_start(dir);
	CHECK(h != NULL);
	CHECK(!hidkeys_press(h, HIDKEY_VOL_UP));
	hidkeys_stop(h);
	uint8_t want[256], got[256];
	size_t n = hidkeys_descriptors(want, sizeof want);
	int fd = open(p, O_RDONLY);
	ssize_t r = fd < 0 ? -1 : read(fd, got, sizeof got);
	if (fd >= 0) close(fd);
	CHECK(r == (ssize_t)n + 16);
	if (r == (ssize_t)n + 16) {
		CHECK(memcmp(got, want, n) == 0);
		CHECK(le32(got + n) == 2 && le32(got + n + 4) == 16); /* FUNCTIONFS_STRINGS_MAGIC, length; no strings */
	}
	unlink(p);
	rmdir(dir);
}

static long ms_since(const struct timespec *t0) {
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (t.tv_sec - t0->tv_sec) * 1000 + (t.tv_nsec - t0->tv_nsec) / 1000000;
}

static void sleep_ms(long ms) {
	struct timespec ts = {ms / 1000, (ms % 1000) * 1000000L};
	nanosleep(&ts, NULL);
}

static void send_event(int ep0, int type) {
	struct usb_functionfs_event ev;
	memset(&ev, 0, sizeof ev);
	ev.type = (uint8_t)type;
	CHECK(write(ep0, &ev, sizeof ev) == (ssize_t)sizeof ev);
}

/* A host that never polls the keys (asleep, or nothing reads them): ep1 is a full FIFO, so a
 * write on it blocks as an interrupt IN write does until the host polls. A press returns at once,
 * a few wait, the rest are dropped; a suspended bus takes none; the stop ends the blocked write.
 * ep0 is a FIFO too: the thread first reads back the descriptors start wrote (no ENABLE or SETUP
 * among them), then the events written here. */
static void test_hidkeys_press_never_blocks(void) {
	unsetenv("R1_HID_FAKE");
	char dir[] = "/tmp/r1_test_hidkeys_XXXXXX";
	CHECK(mkdtemp(dir) != NULL);
	char p0[128], p1[128];
	snprintf(p0, sizeof p0, "%s/ep0", dir);
	snprintf(p1, sizeof p1, "%s/ep1", dir);
	CHECK(mkfifo(p0, 0600) == 0 && mkfifo(p1, 0600) == 0);
	int ep0 = open(p0, O_RDWR | O_NONBLOCK), ep1 = open(p1, O_RDWR | O_NONBLOCK);
	CHECK(ep0 >= 0 && ep1 >= 0);
	char junk[512];
	memset(junk, 0, sizeof junk);
	while (write(ep1, junk, sizeof junk) > 0) {
	}
	while (write(ep1, junk, 1) == 1) {
	}
	hidkeys_t *h = hidkeys_start(dir);
	CHECK(h != NULL);
	if (!h) return;
	sleep_ms(50);
	CHECK(!hidkeys_press(h, HIDKEY_VOL_UP)); /* not enabled yet */
	send_event(ep0, FUNCTIONFS_ENABLE);
	bool first = false;
	for (int i = 0; i < 100 && !(first = hidkeys_press(h, HIDKEY_VOL_UP)); i++) sleep_ms(10);
	CHECK(first); /* the press thread takes it and blocks on ep1 */
	send_event(ep0, FUNCTIONFS_SUSPEND);
	sleep_ms(50);
	CHECK(!hidkeys_press(h, HIDKEY_VOL_DOWN));
	send_event(ep0, FUNCTIONFS_RESUME);
	sleep_ms(50);
	struct timespec t0;
	clock_gettime(CLOCK_MONOTONIC, &t0);
	int taken = 0, dropped = 0;
	for (int i = 0; i < 10; i++) {
		if (hidkeys_press(h, HIDKEY_PLAYPAUSE)) taken++;
		else dropped++;
	}
	CHECK(ms_since(&t0) < 100);
	CHECK(taken >= 1 && taken <= 4 && dropped >= 6);
	clock_gettime(CLOCK_MONOTONIC, &t0);
	hidkeys_stop(h);
	CHECK(ms_since(&t0) < 1000);
	close(ep0);
	close(ep1);
	unlink(p0);
	unlink(p1);
	rmdir(dir);
}

/* A host that polls the keys: ep1 is an empty FIFO the test reads. Each key's press is its bit,
 * then the release (0x00), in the order pressed. */
static void test_hidkeys_report_bits(void) {
	unsetenv("R1_HID_FAKE");
	char dir[] = "/tmp/r1_test_hidkeys_XXXXXX";
	CHECK(mkdtemp(dir) != NULL);
	char p0[128], p1[128];
	snprintf(p0, sizeof p0, "%s/ep0", dir);
	snprintf(p1, sizeof p1, "%s/ep1", dir);
	CHECK(mkfifo(p0, 0600) == 0 && mkfifo(p1, 0600) == 0);
	int ep0 = open(p0, O_RDWR | O_NONBLOCK), ep1 = open(p1, O_RDWR | O_NONBLOCK);
	CHECK(ep0 >= 0 && ep1 >= 0);
	hidkeys_t *h = hidkeys_start(dir);
	CHECK(h != NULL);
	if (!h) return;
	sleep_ms(50); /* the thread has read back the descriptors */
	send_event(ep0, FUNCTIONFS_ENABLE);
	static const hidkeys_key_t keys[] = {HIDKEY_VOL_UP, HIDKEY_VOL_DOWN, HIDKEY_PLAYPAUSE, HIDKEY_NEXT, HIDKEY_PREV};
	static const uint8_t bits[] = {0x01, 0x02, 0x04, 0x08, 0x10};
	uint8_t got[16];
	size_t n = 0;
	for (size_t k = 0; k < sizeof keys / sizeof keys[0]; k++) {
		bool taken = false;
		for (int i = 0; i < 100 && !(taken = hidkeys_press(h, keys[k])); i++) sleep_ms(10); /* until enabled */
		CHECK(taken);
		/* The press and its release, 30 ms apart. */
		for (int i = 0; i < 100 && n < 2 * (k + 1); i++) {
			ssize_t r = read(ep1, got + n, 2 * (k + 1) - n);
			if (r > 0) n += (size_t)r;
			else sleep_ms(10);
		}
	}
	CHECK(n == 10);
	for (size_t k = 0; k < 5 && n == 10; k++) CHECK(got[2 * k] == bits[k] && got[2 * k + 1] == 0x00);
	hidkeys_stop(h);
	close(ep0);
	close(ep1);
	unlink(p0);
	unlink(p1);
	rmdir(dir);
}

void run_hidkeys_tests(void) {
	RUN(test_hidkeys_blob);
	RUN(test_hidkeys_report_descriptor);
	RUN(test_hidkeys_fake);
	RUN(test_hidkeys_no_ffs);
	RUN(test_hidkeys_ep0_contents);
	RUN(test_hidkeys_press_never_blocks);
	RUN(test_hidkeys_report_bits);
}
