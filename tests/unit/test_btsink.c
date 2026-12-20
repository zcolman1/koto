#include "src/device/btsink.h"
#include "tests/unit/test.h"
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

static void test_btsink_widen(void) {
	const int16_t in[5] = {0, 1, -1, 32767, -32768};
	int32_t out[5];
	btsink_widen(in, out, 5);
	CHECK(out[0] == 0 && out[1] == 0x10000 && out[2] == (int32_t)0xFFFF0000);
	CHECK(out[3] == 0x7FFF0000 && out[4] == (int32_t)0x80000000);
}

static void test_btsink_fake_read(void) {
	char dir[] = "/tmp/r1_btsink_XXXXXX";
	CHECK(mkdtemp(dir) != NULL);
	char path[128];
	snprintf(path, sizeof path, "%s/AA:BB:CC:DD:EE:FF.pcm", dir);
	CHECK(mkfifo(path, 0600) == 0);
	int w = open(path, O_RDWR);
	CHECK(w >= 0);
	const int16_t pcm[6] = {1, -1, 2, -2, 3, -3};
	CHECK(write(w, pcm, sizeof pcm) == (ssize_t)sizeof pcm);
	setenv("R1_BT_SINK", dir, 1);
	btsink_t *s = btsink_open("AA:BB:CC:DD:EE:FF", 44100);
	CHECK(s != NULL);
	CHECK(btsink_rate(s) == 44100);
	int32_t buf[32];
	CHECK(btsink_read(s, buf, 16) == 3);
	CHECK(buf[0] == 0x10000 && buf[1] == (int32_t)0xFFFF0000 && buf[4] == 0x30000);
	CHECK(btsink_read(s, buf, 16) == 0);
	btsink_close(s);
	close(w);
	unsetenv("R1_BT_SINK");
	unlink(path);
	rmdir(dir);
}

static void test_btsink_fake_missing(void) {
	char dir[] = "/tmp/r1_btsink_XXXXXX";
	CHECK(mkdtemp(dir) != NULL);
	setenv("R1_BT_SINK", dir, 1);
	CHECK(btsink_open("11:22:33:44:55:66", 44100) == NULL);
	unsetenv("R1_BT_SINK");
	rmdir(dir);
}

void run_btsink_tests(void) {
	RUN(test_btsink_widen);
	RUN(test_btsink_fake_read);
	RUN(test_btsink_fake_missing);
}
