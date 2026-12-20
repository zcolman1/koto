#include "src/device/touchpanel.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#include "lvgl_private.h" /* the pointer's scroll throw */

/* The slot the device's ABS_MT_* events are for now: the kernel sends ABS_MT_SLOT only when it
 * changes, so a new fd is not told. 0 when there are no slots (protocol A) or fd is no evdev
 * node (a pipe in the tests). */
static int32_t current_slot(int fd) {
	struct input_absinfo abs;
	return fd >= 0 && ioctl(fd, EVIOCGABS(ABS_MT_SLOT), &abs) == 0 ? abs.value : 0;
}

/* Asks the node to stamp its events with CLOCK_MONOTONIC (they default to the wall clock, which the
 * R1 has wrong and which can jump). False for a pipe (the tests) or a kernel without it. */
static bool stamp_monotonic(int fd) {
	int clk = CLOCK_MONOTONIC;
	return fd >= 0 && ioctl(fd, EVIOCSCLOCKID, &clk) == 0;
}

int64_t (*touchpanel_clock_us)(void);

/* The clock reports are stamped and resampled by: CLOCK_MONOTONIC, the clock of the node's own
 * stamps; without those, LVGL's tick (in the tests, the one they step). */
static int64_t now_us(const touchpanel_t *t) {
	if (!t->mono) return (int64_t)lv_tick_get() * 1000;
	if (touchpanel_clock_us) return touchpanel_clock_us();
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

/* The stock driver's report period, until the reports show another. */
#define PERIOD_US_STOCK 21700.0f

void touchpanel_init(touchpanel_t *t, int fd) {
	*t = (touchpanel_t){.fd = fd,
			    .slot = current_slot(fd),
			    .follow = -1,
			    .mono = stamp_monotonic(fd),
			    .period_us = PERIOD_US_STOCK,
			    .logged_period_us = PERIOD_US_STOCK};
}

bool touchpanel_open(touchpanel_t *t, const char *path) {
	t->fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	t->pressed = t->p_pressed = false;
	t->p_x = t->x; /* a reopen does not move the pointer */
	t->p_y = t->y;
	t->slot = current_slot(t->fd);
	t->follow = -1;
	t->other = t->dropped = t->ahead = t->down = t->ev_cut = false;
	t->hist_n = t->ev_at = t->ev_n = 0;
	/* A reopen keeps the period measured; a struct only zeroed (the app's) starts at the stock one. */
	if (t->period_us <= 0.0f) t->period_us = t->logged_period_us = PERIOD_US_STOCK;
	t->mono = stamp_monotonic(t->fd);
	return t->fd >= 0;
}

void touchpanel_close(touchpanel_t *t) {
	if (t->fd >= 0) close(t->fd);
	t->fd = -1;
	t->pressed = t->p_pressed = t->ahead = t->down = t->ev_cut = false;
	t->hist_n = t->ev_at = t->ev_n = 0;
	t->follow = -1;
}

int touchpanel_fd(const touchpanel_t *t) {
	return t->fd;
}

/* One EV_ABS event. The slots' own record (which slot, its last point) is kept even while a
 * dropped report is discarded: the events after it are relative to it. */
static void abs_event(touchpanel_t *t, uint16_t code, int32_t v) {
	if (code == ABS_MT_SLOT) {
		t->slot = v;
		return;
	}
	bool in_slot = !t->other && t->slot >= 0 && t->slot < TOUCHPANEL_SLOTS;
	if (in_slot && code == ABS_MT_POSITION_X) t->slot_x[t->slot] = v;
	else if (in_slot && code == ABS_MT_POSITION_Y) t->slot_y[t->slot] = v;
	if (t->dropped) return;
	/* With none followed (a panel without tracking ids, or between fingers) the point is the
	 * latest one, so a press from BTN_TOUCH alone has it. */
	bool ours = in_slot && (t->follow < 0 || t->follow == t->slot);
	if (code == ABS_X) t->p_x = v;
	else if (code == ABS_Y) t->p_y = v;
	else if (code == ABS_MT_POSITION_X && ours) t->p_x = v;
	else if (code == ABS_MT_POSITION_Y && ours) t->p_y = v;
	else if (code == ABS_MT_TRACKING_ID && in_slot) {
		if (v >= 0 && t->follow < 0) { /* the first finger down: followed until it lifts */
			t->follow = t->slot;
			t->p_pressed = true;
			t->p_x = t->slot_x[t->slot];
			t->p_y = t->slot_y[t->slot];
		} else if (v < 0 && t->follow == t->slot) {
			t->follow = -1;
			t->p_pressed = false;
		}
	}
}

uint32_t touchpanel_reports;
bool touchpanel_log;

/* One read of as many events as there is room for, after those still kept. read's result; the room is
 * the caller's to check. */
static ssize_t fill(touchpanel_t *t) {
	if (t->ev_at > 0) {
		t->ev_n -= t->ev_at;
		memmove(t->ev, t->ev + t->ev_at, (size_t)t->ev_n * sizeof t->ev[0]);
		t->ev_at = 0;
	}
	ssize_t got;
	do got = read(t->fd, t->ev + t->ev_n, (size_t)(TOUCHPANEL_EVENTS - t->ev_n) * sizeof t->ev[0]);
	while (got < 0 && errno == EINTR);
	if (got > 0) {
		t->ev_n += (int)((size_t)got / sizeof t->ev[0]);
		t->ev_cut = (size_t)got % sizeof t->ev[0] != 0;
	}
	return got;
}

bool touchpanel_only_moves(touchpanel_t *t) {
	if (t->fd < 0 || !t->pressed || t->ahead || t->ev_cut || t->ev_n - t->ev_at == TOUCHPANEL_EVENTS) return false;
	ssize_t got = fill(t);
	if (got == 0 || (got < 0 && errno != EAGAIN) || t->ev_cut || t->ev_n == TOUCHPANEL_EVENTS) return false;
	for (int i = 0; i < t->ev_n; i++) {
		const struct input_event *e = &t->ev[i];
		if (e->type == EV_KEY && e->code == BTN_TOUCH && !e->value) return false;
		if (e->type == EV_ABS && e->code == ABS_MT_TRACKING_ID && e->value < 0) return false;
		if (e->type == EV_SYN && e->code == SYN_DROPPED) return false;
	}
	return true;
}

bool touchpanel_next(touchpanel_t *t) {
	while (t->fd >= 0) {
		if (t->ev_at == t->ev_n) {
			ssize_t got = t->ev_cut ? -1 : fill(t);
			if (got < 0 && !t->ev_cut && errno == EAGAIN) return false;
			if (got <= 0 || t->ev_n == 0) {
				if (t->ev_cut) printf("touchpanel: short read; closed\n");
				else if (got == 0) printf("touchpanel: end of input; closed\n");
				else printf("touchpanel: read: %s; closed\n", strerror(errno));
				touchpanel_close(t);
				return false;
			}
		}
		const struct input_event in = t->ev[t->ev_at++];
		if (in.type == EV_ABS) {
			abs_event(t, in.code, in.value);
		} else if (in.type == EV_KEY && in.code == BTN_TOUCH && !t->dropped) {
			t->p_pressed = in.value != 0;
			if (!in.value) t->follow = -1; /* every finger is up */
		} else if (in.type == EV_SYN && in.code == SYN_DROPPED) {
			/* The kernel lost events: up to the next SYN_REPORT the report is incomplete, so it
			 * is discarded and the press being built stays as it was. */
			t->dropped = true;
		} else if (in.type == EV_SYN && in.code == SYN_MT_REPORT) {
			t->other = true; /* protocol A: the next contact's events follow */
		} else if (in.type == EV_SYN && in.code == SYN_REPORT) {
			t->other = false;
			if (t->dropped) {
				t->dropped = false;
				continue;
			}
			t->pressed = t->p_pressed;
			t->x = t->p_x;
			t->y = t->p_y;
			t->at_us = t->mono ? (int64_t)in.time.tv_sec * 1000000 + in.time.tv_usec : now_us(t);
			touchpanel_reports++;
			if (touchpanel_log) printf("T %.1f %d %d %c\n", (double)t->at_us / 1000.0, (int)t->x, (int)t->y, t->pressed ? 'P' : 'R');
			return true;
		}
	}
	return false;
}

/* A flick loses this % of its speed each 16 ms after the lift (LVGL's default 10 stopped short; 6 was
 * asked to last longer: 4 glides about 1.5 times as long and as far). */
#define SCROLL_THROW 4
#define GLIDE_FRAME_US 16000.0f
#define GLIDE_DECAY 0.040821995f /* -ln(1 - SCROLL_THROW / 100) */
_Static_assert(SCROLL_THROW == 4, "GLIDE_DECAY is SCROLL_THROW's");

static int32_t clamp(int32_t v, int32_t hi) {
	return v < 0 ? 0 : v > hi ? hi : v;
}

/* LVGL's throw keeps the flick's speed in whole pixels per frame and cuts it down with an integer
 * divide, so under 17 px a frame it lost a pixel every frame: the flick came to a sudden stop a
 * quarter of a second later. The glide keeps the speed in fractions of a pixel and slows it by
 * SCROLL_THROW % per 16 ms (by the clock, not per frame) down to a pixel per frame. LVGL still
 * moves the list: each frame the glide sets its throw to the speed whose cut is this frame's
 * step, so a press, an edge and the end of a flick go as LVGL's throw would. A list with snap
 * points, without momentum or pulled past an elastic edge is left to LVGL. */
static void glide_stop(lv_indev_t *indev);

static bool glide_owns(const lv_indev_t *indev) {
	lv_obj_t *obj = indev->pointer.scroll_obj;
	if (!indev->scroll_throw_anim || !obj || !lv_obj_has_flag(obj, LV_OBJ_FLAG_SCROLL_MOMENTUM)) return false;
	if (indev->pointer.scroll_dir == LV_DIR_VER)
		return lv_obj_get_scroll_snap_y(obj) == LV_SCROLL_SNAP_NONE && lv_obj_get_scroll_top(obj) >= 0 &&
		       lv_obj_get_scroll_bottom(obj) >= 0;
	if (indev->pointer.scroll_dir == LV_DIR_HOR)
		return lv_obj_get_scroll_snap_x(obj) == LV_SCROLL_SNAP_NONE && lv_obj_get_scroll_left(obj) >= 0 &&
		       lv_obj_get_scroll_right(obj) >= 0;
	return false;
}

/* The throw LVGL cuts to step: ceil(step * 100 / (100 - SCROLL_THROW)), away from 0. */
static int32_t throw_for(int32_t step) {
	int32_t keep = 100 - SCROLL_THROW, a = step < 0 ? -step : step;
	int32_t v = (a * 100 + keep - 1) / keep;
	return step < 0 ? -v : v;
}

static void glide_cb(void *var, int32_t unused) {
	(void)unused;
	lv_indev_t *indev = var;
	touchpanel_t *t = lv_indev_get_driver_data(indev);
	if (!glide_owns(indev)) {
		glide_stop(indev);
		return;
	}
	int64_t dt = now_us(t) - t->glide_at_us;
	if (dt <= 0) return; /* no time has passed: a step of nothing would cut the throw to a pixel */
	t->glide_at_us += dt;
	/* Over dt the speed falls by (1 - SCROLL_THROW %)^(dt / 16 ms) and the list travels its integral. */
	float k = expf(-GLIDE_DECAY * (float)dt / GLIDE_FRAME_US);
	t->glide_rest += t->glide_v * (1.0f - k) / GLIDE_DECAY;
	t->glide_v *= k;
	int32_t step = (int32_t)t->glide_rest; /* toward 0: the rest keeps its sign */
	if (step == 0 && fabsf(t->glide_v) >= 1.0f) step = t->glide_v < 0 ? -1 : 1;
	t->glide_rest -= (float)step;
	if (fabsf(t->glide_v) < 1.0f) step = 0; /* under a pixel a frame: LVGL ends the flick */
	lv_point_t *v = &indev->pointer.scroll_throw_vect;
	if (indev->pointer.scroll_dir == LV_DIR_VER) v->y = throw_for(step);
	else v->x = throw_for(step);
	if (step == 0) glide_stop(indev);
}

static void glide_stop(lv_indev_t *indev) {
	lv_anim_delete(indev, glide_cb);
}

/* The point given is where the finger was LAG before the reading, on the line between the two
 * reports either side of that moment, so every frame moves along the finger's own path. With no
 * report after that moment yet, the point is carried on at the last speed for at most EXTRA,
 * then eases back to the last report over as long again: a finger that stops ends where it is.
 * Both are a share of the report period (period_us). On the stock driver (21.7 ms) that is a lag
 * of 12 ms, about as smooth as 20 and trailing the finger no more than handing LVGL the newest
 * report did (11-12 ms on average, measured on the R1); under 10 it mostly carried on past the
 * reports, which amplified the panel's noise into a stutter. At 10.9 ms (every frame the panel
 * makes) it is 6 ms: replaying recorded drags, as smooth as 12 (jerk 0.25 against 0.24), and
 * smoother than the stock driver at 12 (0.27). R1_TOUCH_LAG_MS fixes the lag to try another. */
#define LAG_SHARE (12000.0f / PERIOD_US_STOCK)
#define EXTRA_SHARE (8000.0f / PERIOD_US_STOCK)
/* At a fast panel's rate (a report every FAST_PERIOD_MAX_US or less: 10.9 ms on the patched driver) the point is the
 * finger now, not LAG before: past the newest report it is carried on at the finger's speed over its last two gaps
 * (CARRY_WINDOW_US) for up to one report period, then eased back over as long again. The user found the 6 ms lag
 * "a little sluggish". Replaying 173 of the user's recorded drags at 92 a second, frames read as they begin: 0.2 ms
 * behind the finger against 6.3 at the lag, jerk 0.325 against 0.288 (a lag of 3 without the longer carry: 4.3 ms,
 * 0.47); at a stop it ran at most 2 px past; on back-and-forth drags it stays nearer the finger than the lag did
 * (median 2 px off against 4, worst 40 against 58). R1_TOUCH_LAG_MS still fixes a lag (and the stock carry). */
#define FAST_PERIOD_MAX_US 16000.0f
#define FAST_EXTRA_SHARE 1.0f
#define CARRY_WINDOW_US 21700.0f
/* And a little ahead of now, for the drawing and the refresh still to come before the frame shows: AHEAD_US more, at
 * the lower of the finger's speeds over its last gap and over SPEED_WINDOW_US, none where the two differ in direction
 * or under AHEAD_REPORTS reports: a finger slowing down, turning or just starting is hardly carried. Never more than
 * REACH_US past the newest report in all. Replaying 157 of the recorded drags: 13.0 px off the finger at the refresh
 * against 17.0 without, jerk 0.407 against 0.353, past the finger's path by 0.18 px on average against 0.07 (99 % under
 * 5 px). At the carry's own speed the jerk was 0.415 and the overshoot 0.23. R1_TOUCH_AHEAD_MS tries another (0: none). */
#define AHEAD_US 6000
#define AHEAD_MAX_US 12000
#define AHEAD_REPORTS 4
#define REACH_US 16500.0f
static int64_t ahead_set_us = AHEAD_US;
/* The glide never starts further on than this share of a step (a lift read late). */
#define GLIDE_CATCH_UP 0.25f
static int64_t lag_fixed_us = -2; /* -2: not looked up; -1: none, the share */
/* The finger's speed is taken over its reports of about this long: two gaps on the stock driver, four
 * at 92 a second, so a flick (and the carry past the last report) is judged over the same stretch of
 * the finger's path whatever the rate. */
#define SPEED_WINDOW_US 43400.0f
/* The flick LVGL is given at a lift: the finger's speed over this long. LVGL's own throw was the
 * average move per reading, and its readings were a report each on the stock driver (~22 ms); the
 * glide was tuned to that, so a flick goes as far as it did. A fixed scale, not the report period. */
#define FLICK_US 21700
/* A finger still for longer than one report (and a little) before it lifts flicks less: half for
 * every 16 ms beyond, as LVGL's average did with a reading that did not move. */
#define FLICK_STILL_EXTRA_US 300
/* A gap between a press's reports longer than this is a pause in the panel's reporting: the stretch
 * of steady reports the period is measured over ends there. A period outside MIN-MAX is no panel's. */
#define PERIOD_MIN_US 4000
#define PERIOD_MAX_US 40000
/* A press's stretch counts once it has this many gaps; one of SPAN_FULL replaces the period outright,
 * a shorter one moves it part of the way. */
#define SPAN_MIN 8
#define SPAN_FULL 32
/* From the stock driver's period to a fast panel's there is no waiting for the lift, or for the three or four strokes
 * the share took to get under FAST_PERIOD_MAX_US: this many gaps at under this mean are no stock driver's (4 of its
 * gaps are 87 ms, and a report stamped late moves a mean by a fraction of a ms). */
#define SPAN_FAST 4
#define SPAN_FAST_MAX_US 13000.0f

typedef struct {
	bool pressed;
	int32_t x, y;
	int64_t at_us;
} report_t;

/* The next report: the one read ahead, else a new one. */
static bool take(touchpanel_t *t, report_t *r) {
	if (!t->ahead && !touchpanel_next(t)) return false;
	t->ahead = false;
	*r = (report_t){t->pressed, t->x, t->y, t->at_us};
	return true;
}

/* The period is measured over a press's steady stretch of reports, its length over its gaps: a report
 * the busy core read late lengthens one gap and shortens the next, which cancel. Only the node's own
 * stamps measure the panel; stamps taken as reports are read measure the readings (the tests). */
static void span_note(touchpanel_t *t, const report_t *r) {
	if (!t->mono) return;
	if (!t->hist_n || r->at_us - t->hist[0].at_us > PERIOD_MAX_US) {
		t->span_at = r->at_us;
		t->span_n = 0;
	} else {
		t->span_n++;
		float p = (float)(r->at_us - t->span_at) / (float)t->span_n;
		if (t->period_us > FAST_PERIOD_MAX_US && t->span_n >= SPAN_FAST && p >= PERIOD_MIN_US && p < SPAN_FAST_MAX_US)
			t->period_us = p;
	}
}

/* At a lift: the press's stretch taken into the period, so a press keeps one period throughout (but the change to a
 * fast panel's, span_note). */
static void span_take(touchpanel_t *t) {
	int n = t->span_n;
	t->span_n = 0;
	if (n < SPAN_MIN) return;
	float p = (float)(t->hist[0].at_us - t->span_at) / (float)n;
	if (p < PERIOD_MIN_US || p > PERIOD_MAX_US) return;
	float k = n >= SPAN_FULL ? 1.0f : (float)n / SPAN_FULL;
	t->period_us += (p - t->period_us) * k;
}

static void hist_push(touchpanel_t *t, const report_t *r) {
	span_note(t, r);
	if (t->hist_n < TOUCHPANEL_HIST) t->hist_n++;
	memmove(&t->hist[1], &t->hist[0], (size_t)(t->hist_n - 1) * sizeof t->hist[0]);
	t->hist[0].x = r->x;
	t->hist[0].y = r->y;
	t->hist[0].at_us = r->at_us;
}

/* The finger's speed in px per us over the press's last window_us of reports (at least one gap);
 * false with under two reports. */
static bool hist_speed(const touchpanel_t *t, float window_us, float *vx, float *vy) {
	if (t->hist_n < 2) return false;
	int o = (int)lroundf(window_us / t->period_us);
	if (o < 1) o = 1;
	if (o > t->hist_n - 1) o = t->hist_n - 1;
	int64_t dt = t->hist[0].at_us - t->hist[o].at_us;
	if (dt <= 0) return false;
	*vx = (float)(t->hist[0].x - t->hist[o].x) / (float)dt;
	*vy = (float)(t->hist[0].y - t->hist[o].y) / (float)dt;
	return true;
}

static float lower_speed(float a, float b) {
	return a * b <= 0 ? 0 : fabsf(a) < fabsf(b) ? a : b;
}

/* At a fast panel's rate the point is the finger now and AHEAD after. */
static bool point_is_now(const touchpanel_t *t) {
	return lag_fixed_us < 0 && t->period_us <= FAST_PERIOD_MAX_US;
}

/* How long before the reading the point given is the finger's (below 0: after). */
static int64_t lag_us(const touchpanel_t *t) {
	return point_is_now(t) ? -ahead_set_us : lag_fixed_us >= 0 ? lag_fixed_us : (int64_t)lroundf(LAG_SHARE * t->period_us);
}

static void settings_read(void) {
	const char *v = getenv("R1_TOUCH_LAG_MS"), *a = getenv("R1_TOUCH_AHEAD_MS");
	lag_fixed_us = v && *v ? (int64_t)atoi(v) * 1000 : -1;
	if (v && *v && lag_fixed_us < 0) lag_fixed_us = 0;
	if (a && *a) ahead_set_us = LV_CLAMP(0, (int64_t)atoi(a) * 1000, AHEAD_MAX_US);
	if (lag_fixed_us >= 0) printf("touchpanel: lag %lld ms (R1_TOUCH_LAG_MS)\n", (long long)(lag_fixed_us / 1000));
	else printf("touchpanel: lag %.0f%% of the report period; at a report every %.0f ms or less, %lld ms ahead\n", (double)(LAG_SHARE * 100.0f), (double)(FAST_PERIOD_MAX_US / 1000.0f), (long long)(ahead_set_us / 1000));
}

/* Where the finger was LAG before now (see LAG_SHARE), or is AHEAD after it at a fast panel's rate
 * (FAST_PERIOD_MAX_US). */
static void resample(const touchpanel_t *t, int64_t now, int32_t *x, int32_t *y) {
	if (lag_fixed_us == -2) settings_read();
	const bool fast = point_is_now(t);
	const int64_t extra_us = (int64_t)lroundf((fast ? FAST_EXTRA_SHARE : EXTRA_SHARE) * t->period_us);
	int64_t at = fast ? now : now - lag_us(t);
	*x = t->hist[0].x;
	*y = t->hist[0].y;
	if (t->hist_n < 2) return;
	if (at <= t->hist[0].at_us && !fast) {
		int i = 0; /* the reports either side: hist[i + 1] at or before, hist[i] after */
		while (i + 1 < t->hist_n - 1 && t->hist[i + 1].at_us > at) i++;
		const int64_t t0 = t->hist[i + 1].at_us, t1 = t->hist[i].at_us;
		if (at <= t0 || t1 <= t0) {
			*x = t->hist[i + 1].x;
			*y = t->hist[i + 1].y;
			return;
		}
		float f = (float)(at - t0) / (float)(t1 - t0);
		*x = t->hist[i + 1].x + (int32_t)lroundf(f * (float)(t->hist[i].x - t->hist[i + 1].x));
		*y = t->hist[i + 1].y + (int32_t)lroundf(f * (float)(t->hist[i].y - t->hist[i + 1].y));
		return;
	}
	float vx, vy;
	if (!hist_speed(t, fast ? CARRY_WINDOW_US : SPEED_WINDOW_US, &vx, &vy)) return;
	int64_t lead = at - t->hist[0].at_us;
	if (lead < 0) lead = 0;
	if (lead > 2 * extra_us) return;
	float ease = 1.0f; /* past the carry's end it goes back to the report, and AHEAD with it */
	if (lead > extra_us) {
		lead = 2 * extra_us - lead;
		ease = (float)lead / (float)extra_us;
	}
	float dx = vx * (float)lead, dy = vy * (float)lead;
	float gx, gy, wx, wy;
	if (fast && t->hist_n >= AHEAD_REPORTS && hist_speed(t, t->period_us, &gx, &gy) &&
	    hist_speed(t, SPEED_WINDOW_US, &wx, &wy)) {
		float ahead = fminf((float)ahead_set_us, REACH_US - (float)lead);
		if (ahead > 0) {
			dx += lower_speed(gx, wx) * ahead * ease;
			dy += lower_speed(gy, wy) * ahead * ease;
		}
	}
	*x += (int32_t)lroundf(dx);
	*y += (int32_t)lroundf(dy);
}

/* The lift's flick, as LVGL's throw (px per reading), from the speed before the lift. */
static void flick_at_lift(touchpanel_t *t, lv_indev_t *indev, int64_t lift_us) {
	float vx = 0, vy = 0;
	if (hist_speed(t, SPEED_WINDOW_US, &vx, &vy)) {
		int64_t still = lift_us - t->hist[0].at_us - (int64_t)lroundf(t->period_us) - FLICK_STILL_EXTRA_US;
		if (still > 0) {
			float k = powf(0.5f, (float)still / 16000.0f);
			vx *= k;
			vy *= k;
		}
	}
	lv_point_t v = {(int32_t)lroundf(vx * FLICK_US), (int32_t)lroundf(vy * FLICK_US)};
	indev->pointer.scroll_throw_vect = v;
	indev->pointer.scroll_throw_vect_ori = v;
	span_take(t);
	/* Logged at a lift whenever the period has moved a millisecond since it was last logged. */
	if (fabsf(t->period_us - t->logged_period_us) > 1000.0f) {
		t->logged_period_us = t->period_us;
		printf("touchpanel: reports every %.1f ms\n", (double)(t->period_us / 1000.0f));
	}
}

/* Takes over the throw LVGL has just started. LVGL made its first step (a 16 ms one) as it started it, at the lift's
 * reading, from the last report's point: the glide's clock runs from when the point last drawn would have got there,
 * so the list goes on from the drag without a jump or a pause. The step ran ahead of that by `rest`. */
static void glide_start(touchpanel_t *t, lv_indev_t *indev) {
	t->glided = true;
	if (!glide_owns(indev)) return;
	const lv_point_t *v = &indev->pointer.scroll_throw_vect;
	t->glide_v = (float)(indev->pointer.scroll_dir == LV_DIR_VER ? v->y : v->x);
	t->glide_at_us = now_us(t);
	float since = (float)(t->glide_at_us - t->hist[0].at_us - lag_us(t)) / GLIDE_FRAME_US;
	float rest = since - 1.0f;
	t->glide_rest = t->glide_v * (rest < -1.0f ? -1.0f : rest > GLIDE_CATCH_UP ? GLIDE_CATCH_UP : rest);
	glide_stop(indev); /* a flick before, caught and thrown again between two runs of the animations */
	lv_anim_t a;
	lv_anim_init(&a);
	lv_anim_set_var(&a, indev);
	lv_anim_set_exec_cb(&a, glide_cb);
	lv_anim_set_duration(&a, 1024);
	lv_anim_set_values(&a, 0, 1024);
	lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
	lv_anim_set_early_apply(&a, false); /* applied now, its step of no time would replace the throw with a pixel's */
	a.current_value = -1; /* its first run is never skipped as "no change", or LVGL's throw would step alone */
	lv_anim_start(&a);
}

static void read_cb(lv_indev_t *indev, lv_indev_data_t *data) {
	touchpanel_t *t = lv_indev_get_driver_data(indev);
	t->reads++;
	bool was = t->down, down = was, changed = false, any = false, to_end = false;
	report_t r;
	/* Every report queued, up to a press or a lift: that is a reading of its own, so LVGL sees
	 * a tap's press and lift in order. Before a lift, a reading at the finger's last point: the
	 * point given trails the finger, and a quick flick's end must reach LVGL before the lift, or
	 * the flick would be a tap where it began. */
	while (take(t, &r)) {
		bool lift = was && !r.pressed;
		bool behind = lift && t->hist_n &&
			      (t->shown_x != clamp(t->hist[0].x, 479) || t->shown_y != clamp(t->hist[0].y, 799));
		if ((any && r.pressed != was) || behind) {
			t->ahead = true; /* still published in t: the next reading's */
			to_end = lift;
			break;
		}
		any = true;
		down = r.pressed;
		if (r.pressed && !was) t->hist_n = 0;
		if (r.pressed) hist_push(t, &r);
		if (r.pressed != was) {
			changed = true;
			t->ahead = touchpanel_next(t);
			if (!r.pressed) flick_at_lift(t, indev, r.at_us);
			break;
		}
	}
	t->down = down;
	if (t->down) {
		int32_t x, y;
		if (changed || to_end) { /* the press where it landed; before a lift, where the finger left */
			x = t->hist[0].x;
			y = t->hist[0].y;
		} else {
			resample(t, now_us(t), &x, &y);
		}
		t->shown_x = clamp(x, 479);
		t->shown_y = clamp(y, 799);
	}
	/* A lift is given at the last point given (the finger's last), so it adds no move of its own.
	 * LVGL starts its throw on the lift's reading, once this returns; the glide takes it over at the next, asked for
	 * at once: left to the read timer, up to 16 ms of the flick were LVGL's and the glide began with a still frame. */
	if (t->down) t->glided = false;
	else if (!t->glided && indev->scroll_throw_anim) glide_start(t, indev);
	data->state = t->down ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
	data->point.x = t->shown_x;
	data->point.y = t->shown_y;
	data->continue_reading = t->ahead || (was && !t->down && indev->pointer.scroll_obj);
}

lv_indev_t *touchpanel_indev_create(touchpanel_t *t) {
	lv_indev_t *indev = lv_indev_create();
	if (!indev) return NULL;
	lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
	lv_indev_set_driver_data(indev, t);
	lv_indev_set_read_cb(indev, read_cb);
	lv_indev_set_scroll_throw(indev, SCROLL_THROW);
	return indev;
}
