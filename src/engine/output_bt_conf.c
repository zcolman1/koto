/* output_bt's pure parts (output.h): the private ALSA config, which open
 * errors are retried and which write errors mean the device has gone. No
 * alsa-lib, so the unit tests link it. */

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

#include "src/engine/output.h"

/* Six hex pairs joined by colons, and nothing else. */
static bool valid_addr(const char *a) {
	if (!a || strlen(a) != 17) return false;
	for (int i = 0; i < 17; i++) {
		if (i % 3 == 2 ? a[i] != ':' : !isxdigit((unsigned char)a[i])) return false;
	}
	return true;
}

int output_bt_config(char *buf, size_t n, const char *addr, uint32_t sink_rate) {
	if (!buf || n == 0 || !valid_addr(addr)) return -1;
	char rate[24] = "";
	if (sink_rate) snprintf(rate, sizeof rate, " rate %u", (unsigned)sink_rate);
	int w = snprintf(buf, n, "pcm." OUTPUT_BT_PCM " { type plug slave { pcm \"bluealsa:DEV=%s,PROFILE=a2dp\"%s } }\n",
					 addr, rate);
	if (w < 0 || (size_t)w >= n) {
		buf[0] = '\0';
		return -1;
	}
	return w;
}

bool output_bt_gone(int err) {
	if (err < 0) err = -err;
	return err == ENODEV || err == ENOTCONN || err == ECONNRESET || err == ESHUTDOWN || err == EIO || err == EBADFD;
}

bool output_bt_retryable(int err) {
	if (err < 0) err = -err;
	return err == EBUSY || err == EAGAIN || err == ENODEV || err == EIO || err == ETIMEDOUT || err == ECONNREFUSED;
}

long output_bt_queued_frames(long ring, uint32_t track_rate, uint32_t dev_rate, long src_held) {
	if (!dev_rate) return 0;
	if (ring < 0) ring = 0;
	return (long)((int64_t)ring * track_rate / dev_rate) + src_held;
}
