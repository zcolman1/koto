#include "src/app/alive.h"

#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include "src/core/logcap.h"
#include "src/device/display.h"

#define BEAT_MS 30000
#define HEALTHY_BEATS 3 /* after the first frame: 60 to 90 s of the main loop */
#define LOG_CAP (512L * 1024L)
#define BEAT_LEN 11 /* "%010u\n": rewritten in place, the file never needs more room (a full /tmp) */

static struct {
	char beat_path[512]; /* "": no heartbeat file */
	int fd;              /* the heartbeat file, open for the run; -1: none */
	bool write_failed;   /* logged once */
	char starts_path[600];
	unsigned beats;
	long frame_beat; /* the beat count at the first frame; -1 before it */
	bool healthy;
	lv_timer_t *timer;
} a = {.fd = -1, .frame_beat = -1};

void alive_init(const char *state_dir) {
	const char *e = getenv("R1_ALIVE");
#if defined(R1_TARGET)
	snprintf(a.beat_path, sizeof a.beat_path, "%s", e && *e ? e : "/tmp/koto-alive");
#else
	snprintf(a.beat_path, sizeof a.beat_path, "%s", e ? e : "");
#endif
	snprintf(a.starts_path, sizeof a.starts_path, "%s/starts", state_dir);
	/* The count goes on from the file's: a re-execute (the same pid to koto.sh) must not start it
	 * again at 1, or a chain of short runs would read as a count standing still. */
	if (a.beat_path[0]) a.fd = open(a.beat_path, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
	char buf[16] = "";
	if (a.fd >= 0 && pread(a.fd, buf, sizeof buf - 1, 0) > 0) a.beats = (unsigned)strtoul(buf, NULL, 10);
	alive_beat();
}

void alive_beat(void) {
	a.beats++;
	if (a.fd < 0) return;
	char buf[16];
	snprintf(buf, sizeof buf, "%010u\n", a.beats);
	if (pwrite(a.fd, buf, BEAT_LEN, 0) != BEAT_LEN && !a.write_failed) {
		a.write_failed = true;
		printf("alive: cannot write %s\n", a.beat_path);
	}
}

void alive_healthy(void) {
	if (a.healthy) return;
	a.healthy = true;
	if (unlink(a.starts_path) == 0) printf("alive: started well; koto.sh's count of failed starts is cleared\n");
}

static void tick(lv_timer_t *t) {
	(void)t;
	alive_beat();
	if (a.frame_beat >= 0 && (long)a.beats - a.frame_beat >= HEALTHY_BEATS) alive_healthy();
	log_cap(LOG_CAP);
}

static void on_first_frame(lv_event_t *e) {
	lv_display_remove_event_cb_with_user_data(lv_event_get_target(e), on_first_frame, NULL);
	a.frame_beat = (long)a.beats;
}

void alive_start(lv_display_t *disp) {
	if (display_start_dark()) a.frame_beat = (long)a.beats; /* no frame until a wake */
	else lv_display_add_event_cb(disp, on_first_frame, LV_EVENT_REFR_READY, NULL);
	const char *ms = getenv("R1_ALIVE_MS");
	long period = ms && *ms ? strtol(ms, NULL, 10) : BEAT_MS;
	a.timer = lv_timer_create(tick, period > 0 ? (uint32_t)period : BEAT_MS, NULL);
}

lv_timer_t *alive_timer(void) {
	return a.timer;
}
