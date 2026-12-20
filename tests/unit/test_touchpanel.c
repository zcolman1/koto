#define _GNU_SOURCE /* pipe2 */
/* touchpanel.c: the panel's evdev reports, one at a time, from a pipe written as the
 * kernel would; and LVGL given the finger's point each reading (a flick's last one before its
 * lift), its coast after the lift, and (with touch.c's wrapper) a press that catches a coasting
 * list. Without the node's own stamps the reports are stamped by LVGL's tick, which frame() steps. */
#include <fcntl.h>
#include <linux/input.h>
#include <math.h>
#include <string.h>
#include <unistd.h>

#include "lvgl.h"
#include "lvgl_private.h" /* the pointer's throw */
#include "src/device/touchpanel.h"
#include "src/ui/touch.h"
#include "test.h"

static void put(int fd, uint16_t type, uint16_t code, int32_t value) {
	struct input_event ev;
	memset(&ev, 0, sizeof ev);
	ev.type = type;
	ev.code = code;
	ev.value = value;
	CHECK(write(fd, &ev, sizeof ev) == (ssize_t)sizeof ev);
}

static void syn(int fd) {
	put(fd, EV_SYN, SYN_REPORT, 0);
}

static void press(int fd, int32_t x, int32_t y) {
	put(fd, EV_ABS, ABS_MT_TRACKING_ID, 0);
	put(fd, EV_ABS, ABS_MT_POSITION_X, x);
	put(fd, EV_ABS, ABS_MT_POSITION_Y, y);
	put(fd, EV_KEY, BTN_TOUCH, 1);
	syn(fd);
}

static void move(int fd, int32_t x, int32_t y) {
	put(fd, EV_ABS, ABS_MT_POSITION_X, x);
	put(fd, EV_ABS, ABS_MT_POSITION_Y, y);
	syn(fd);
}

static void release(int fd) {
	put(fd, EV_ABS, ABS_MT_TRACKING_ID, -1);
	put(fd, EV_KEY, BTN_TOUCH, 0);
	syn(fd);
}

/* p[0] read end (the panel's, given to t), p[1] write end. */
static void open_pipe(touchpanel_t *t, int p[2]) {
	CHECK(pipe2(p, O_NONBLOCK | O_CLOEXEC) == 0);
	touchpanel_init(t, p[0]);
}

static void test_touchpanel_reports_in_order(void) {
	touchpanel_t t;
	int p[2];
	open_pipe(&t, p);
	press(p[1], 100, 300);
	move(p[1], 100, 260);
	move(p[1], 100, 200);
	release(p[1]);
	CHECK(touchpanel_next(&t) && t.pressed && t.x == 100 && t.y == 300);
	CHECK(touchpanel_next(&t) && t.pressed && t.y == 260);
	CHECK(touchpanel_next(&t) && t.pressed && t.y == 200);
	CHECK(touchpanel_next(&t) && !t.pressed && t.y == 200);
	CHECK(!touchpanel_next(&t));
	CHECK(t.fd >= 0); /* nothing queued is not an error */
	touchpanel_close(&t);
	close(p[1]);
}

static void test_touchpanel_partial_report(void) {
	touchpanel_t t;
	int p[2];
	open_pipe(&t, p);
	put(p[1], EV_ABS, ABS_MT_TRACKING_ID, 0);
	put(p[1], EV_ABS, ABS_MT_POSITION_X, 50);
	put(p[1], EV_ABS, ABS_MT_POSITION_Y, 70);
	put(p[1], EV_KEY, BTN_TOUCH, 1);
	CHECK(!touchpanel_next(&t));
	CHECK(!t.pressed);
	syn(p[1]);
	CHECK(touchpanel_next(&t) && t.pressed && t.x == 50 && t.y == 70);
	touchpanel_close(&t);
	close(p[1]);
}

static void test_touchpanel_eof_released(void) {
	touchpanel_t t;
	int p[2];
	open_pipe(&t, p);
	press(p[1], 10, 20);
	CHECK(touchpanel_next(&t) && t.pressed);
	close(p[1]);
	CHECK(!touchpanel_next(&t));
	CHECK(!t.pressed && t.fd == -1);
	CHECK(!touchpanel_next(&t));
	CHECK(!touchpanel_next(&t) && t.fd == -1);
	touchpanel_close(&t); /* closed already: nothing to do */
}

/* Protocol B: a second finger (slot 1) goes down, moves and lifts while the first (slot 0) is
 * down; the pointer stays the first's and is released only when it lifts. */
static void test_touchpanel_second_finger_ignored(void) {
	touchpanel_t t;
	int p[2];
	open_pipe(&t, p);
	press(p[1], 100, 300);
	CHECK(touchpanel_next(&t) && t.pressed && t.x == 100 && t.y == 300);
	put(p[1], EV_ABS, ABS_MT_POSITION_Y, 280);
	syn(p[1]);
	CHECK(touchpanel_next(&t) && t.pressed && t.x == 100 && t.y == 280);
	put(p[1], EV_ABS, ABS_MT_SLOT, 1);
	put(p[1], EV_ABS, ABS_MT_TRACKING_ID, 1);
	move(p[1], 400, 600);
	CHECK(touchpanel_next(&t) && t.pressed && t.x == 100 && t.y == 280);
	move(p[1], 380, 580);
	CHECK(touchpanel_next(&t) && t.pressed && t.x == 100 && t.y == 280);
	put(p[1], EV_ABS, ABS_MT_SLOT, 0);
	put(p[1], EV_ABS, ABS_MT_POSITION_Y, 260);
	syn(p[1]);
	CHECK(touchpanel_next(&t) && t.pressed && t.x == 100 && t.y == 260);
	put(p[1], EV_ABS, ABS_MT_SLOT, 1);
	put(p[1], EV_ABS, ABS_MT_TRACKING_ID, -1);
	syn(p[1]);
	CHECK(touchpanel_next(&t) && t.pressed && t.x == 100 && t.y == 260);
	put(p[1], EV_ABS, ABS_MT_SLOT, 0);
	put(p[1], EV_ABS, ABS_MT_POSITION_Y, 240);
	syn(p[1]);
	CHECK(touchpanel_next(&t) && t.pressed && t.x == 100 && t.y == 240);
	release(p[1]);
	CHECK(touchpanel_next(&t) && !t.pressed && t.x == 100 && t.y == 240);
	CHECK(!touchpanel_next(&t));
	touchpanel_close(&t);
	close(p[1]);
}

/* A finger that lands where its slot's last one lifted sends no position (the kernel resends only
 * changes): the point is that slot's, not the other finger's that moved meanwhile. */
static void test_touchpanel_slot_point_kept(void) {
	touchpanel_t t;
	int p[2];
	open_pipe(&t, p);
	press(p[1], 100, 300);
	CHECK(touchpanel_next(&t) && t.pressed && t.x == 100 && t.y == 300);
	put(p[1], EV_ABS, ABS_MT_SLOT, 1);
	put(p[1], EV_ABS, ABS_MT_TRACKING_ID, 1);
	move(p[1], 400, 600);
	put(p[1], EV_ABS, ABS_MT_SLOT, 0);
	put(p[1], EV_ABS, ABS_MT_TRACKING_ID, -1);
	syn(p[1]);
	put(p[1], EV_ABS, ABS_MT_SLOT, 1);
	move(p[1], 380, 580);
	put(p[1], EV_ABS, ABS_MT_SLOT, 0);
	put(p[1], EV_ABS, ABS_MT_TRACKING_ID, 2);
	syn(p[1]);
	CHECK(touchpanel_next(&t) && t.pressed && t.x == 100 && t.y == 300);
	CHECK(touchpanel_next(&t) && !t.pressed);
	CHECK(touchpanel_next(&t) && !t.pressed);
	CHECK(touchpanel_next(&t) && t.pressed && t.x == 100 && t.y == 300);
	touchpanel_close(&t);
	close(p[1]);
}

/* Protocol A: each contact ends with SYN_MT_REPORT; the first one's is the pointer. */
static void test_touchpanel_protocol_a_first_contact(void) {
	touchpanel_t t;
	int p[2];
	open_pipe(&t, p);
	put(p[1], EV_ABS, ABS_MT_POSITION_X, 100);
	put(p[1], EV_ABS, ABS_MT_POSITION_Y, 300);
	put(p[1], EV_SYN, SYN_MT_REPORT, 0);
	put(p[1], EV_ABS, ABS_MT_POSITION_X, 400);
	put(p[1], EV_ABS, ABS_MT_POSITION_Y, 600);
	put(p[1], EV_SYN, SYN_MT_REPORT, 0);
	put(p[1], EV_KEY, BTN_TOUCH, 1);
	syn(p[1]);
	CHECK(touchpanel_next(&t) && t.pressed && t.x == 100 && t.y == 300);
	put(p[1], EV_ABS, ABS_MT_POSITION_X, 100);
	put(p[1], EV_ABS, ABS_MT_POSITION_Y, 280);
	put(p[1], EV_SYN, SYN_MT_REPORT, 0);
	put(p[1], EV_ABS, ABS_MT_POSITION_X, 420);
	put(p[1], EV_ABS, ABS_MT_POSITION_Y, 620);
	put(p[1], EV_SYN, SYN_MT_REPORT, 0);
	syn(p[1]);
	CHECK(touchpanel_next(&t) && t.pressed && t.x == 100 && t.y == 280);
	put(p[1], EV_SYN, SYN_MT_REPORT, 0);
	put(p[1], EV_KEY, BTN_TOUCH, 0);
	syn(p[1]);
	CHECK(touchpanel_next(&t) && !t.pressed && t.x == 100 && t.y == 280);
	touchpanel_close(&t);
	close(p[1]);
}

/* The events after a SYN_DROPPED, up to the next SYN_REPORT, are incomplete: none is published. */
static void test_touchpanel_syn_dropped(void) {
	touchpanel_t t;
	int p[2];
	open_pipe(&t, p);
	press(p[1], 100, 300);
	CHECK(touchpanel_next(&t) && t.pressed && t.x == 100 && t.y == 300);
	put(p[1], EV_SYN, SYN_DROPPED, 0);
	put(p[1], EV_ABS, ABS_MT_POSITION_X, 400);
	put(p[1], EV_ABS, ABS_MT_TRACKING_ID, -1);
	put(p[1], EV_KEY, BTN_TOUCH, 0);
	syn(p[1]);
	CHECK(!touchpanel_next(&t));
	CHECK(t.pressed && t.x == 100 && t.y == 300 && t.fd >= 0);
	put(p[1], EV_ABS, ABS_MT_POSITION_Y, 180);
	syn(p[1]);
	CHECK(touchpanel_next(&t) && t.pressed && t.x == 100 && t.y == 180);
	touchpanel_close(&t);
	close(p[1]);
}

/* More than one read's worth of events queued (TOUCHPANEL_EVENTS): every report still comes in order, the ones that
 * straddle two reads too. */
static void test_touchpanel_reports_across_batches(void) {
	touchpanel_t t;
	int p[2];
	open_pipe(&t, p);
	press(p[1], 100, 700);
	for (int i = 1; i <= 50; i++) move(p[1], 100 + i, 700 - i);
	release(p[1]);
	CHECK(touchpanel_next(&t) && t.pressed && t.y == 700);
	for (int i = 1; i <= 50; i++) CHECK(touchpanel_next(&t) && t.pressed && t.x == 100 + i && t.y == 700 - i);
	CHECK(touchpanel_next(&t) && !t.pressed && t.x == 150 && t.y == 650);
	CHECK(!touchpanel_next(&t) && t.fd >= 0);
	/* What a closed node had queued is not a reopened one's. */
	press(p[1], 10, 10);
	move(p[1], 20, 20);
	CHECK(touchpanel_next(&t) && t.x == 10);
	touchpanel_close(&t);
	CHECK(!touchpanel_open(&t, "/nonexistent/r1player-touch") && !touchpanel_next(&t) && t.x == 10);
	close(p[1]);
}

/* A read that ends inside an event: its whole events count, then the node is closed. */
static void test_touchpanel_cut_read_closes(void) {
	touchpanel_t t;
	int p[2];
	open_pipe(&t, p);
	press(p[1], 10, 20);
	CHECK(write(p[1], "abc", 3) == 3);
	CHECK(touchpanel_next(&t) && t.pressed && t.y == 20);
	CHECK(!touchpanel_next(&t) && !t.pressed && t.fd == -1);
	close(p[1]);
}

/* Moves can wait for the frame, and are still there for it; a lift, a press, dropped events and a closed node cannot. */
static void test_touchpanel_only_moves(void) {
	touchpanel_t t;
	int p[2];
	open_pipe(&t, p);
	press(p[1], 100, 300);
	CHECK(!touchpanel_only_moves(&t)); /* no finger down yet: a press */
	CHECK(touchpanel_next(&t) && t.pressed);
	CHECK(touchpanel_only_moves(&t)); /* nothing queued */
	move(p[1], 100, 290);
	CHECK(touchpanel_only_moves(&t));
	move(p[1], 100, 280);
	CHECK(touchpanel_only_moves(&t) && t.y == 300); /* none published */
	CHECK(touchpanel_next(&t) && t.y == 290);
	release(p[1]);
	CHECK(!touchpanel_only_moves(&t));
	CHECK(touchpanel_next(&t) && t.pressed && t.y == 280);
	CHECK(touchpanel_next(&t) && !t.pressed);
	press(p[1], 100, 300);
	CHECK(touchpanel_next(&t) && t.pressed);
	for (int i = 0; i < TOUCHPANEL_EVENTS; i++) move(p[1], 100, i);
	CHECK(!touchpanel_only_moves(&t)); /* no room for the rest: the fd would stay readable */
	for (int i = 0; i < TOUCHPANEL_EVENTS; i++) CHECK(touchpanel_next(&t) && t.y == i);
	put(p[1], EV_SYN, SYN_DROPPED, 0);
	CHECK(!touchpanel_only_moves(&t));
	CHECK(!touchpanel_next(&t) && t.fd >= 0);
	close(p[1]);
	CHECK(!touchpanel_only_moves(&t) && t.fd >= 0); /* the reading closes it */
	CHECK(!touchpanel_next(&t) && t.fd == -1);
}

/* --- LVGL ------------------------------------------------------------------------------------- */

static uint8_t draw_buf[480 * 40 * 2];
static int clicks;
static lv_obj_t *column;

static void flush_cb(lv_display_t *d, const lv_area_t *a, uint8_t *px) {
	(void)a;
	(void)px;
	lv_display_flush_ready(d);
}

static void on_click(lv_event_t *e) {
	(void)e;
	clicks++;
}

static int64_t clock_at; /* touchpanel_clock_us: the node's clock, stepped with the tick */

static int64_t clock_now(void) {
	return clock_at;
}

static void frame(void) {
	lv_tick_inc(16);
	clock_at += 16000;
	lv_timer_handler();
}

static touchpanel_t panel; /* the indev's, for the whole suite */
static int wr = -1;         /* the write end of the panel's pipe */

/* A 480 x 800 display and the panel's indev (made once); a new screen with a scrollable column
 * of 20 clickable 80 px rows at scroll 0, and a new pipe under the panel. */
static void setup(void) {
	static bool done;
	if (!done) {
		done = true;
		lv_init();
		lv_display_t *d = lv_display_create(480, 800);
		lv_display_set_flush_cb(d, flush_cb);
		lv_display_set_buffers(d, draw_buf, NULL, sizeof draw_buf, LV_DISPLAY_RENDER_MODE_PARTIAL);
		touchpanel_init(&panel, -1);
		lv_indev_t *indev = touchpanel_indev_create(&panel);
		CHECK(indev != NULL);
		touch_install(indev); /* as the app does */
	}
	lv_obj_t *old = lv_screen_active();
	lv_obj_t *scr = lv_obj_create(NULL);
	lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
	lv_screen_load(scr);
	if (old) lv_obj_delete(old);
	column = lv_obj_create(scr);
	lv_obj_remove_style_all(column);
	lv_obj_set_size(column, 480, 800);
	lv_obj_set_flex_flow(column, LV_FLEX_FLOW_COLUMN);
	for (int i = 0; i < 20; i++) {
		lv_obj_t *r = lv_obj_create(column);
		lv_obj_remove_style_all(r);
		lv_obj_set_size(r, 480, 80);
		lv_obj_add_flag(r, LV_OBJ_FLAG_CLICKABLE);
		lv_obj_add_event_cb(r, on_click, LV_EVENT_CLICKED, NULL);
	}
	if (wr >= 0) close(wr);
	touchpanel_close(&panel);
	int p[2];
	open_pipe(&panel, p);
	wr = p[1];
	frame(); /* laid out, the finger up */
	clicks = 0;
}

static void test_touchpanel_flick_scrolls_not_clicks(void) {
	setup();
	press(wr, 240, 280); /* row 3 */
	frame();
	move(wr, 240, 250);
	move(wr, 240, 220);
	move(wr, 240, 190);
	release(wr);
	frame();
	CHECK(clicks == 0);
	CHECK(lv_obj_get_scroll_y(column) > 0);
}

static void test_touchpanel_quick_tap_clicks(void) {
	setup();
	press(wr, 240, 280);
	move(wr, 242, 280);
	release(wr);
	frame();
	CHECK(clicks == 1);
}

/* The panel reports more slowly than the display draws (every ~22 ms against 16): a drag still
 * moves the list on every frame, not only on those that read a report (a judder). Here a report
 * comes every other frame. */
static void test_touchpanel_drag_moves_every_frame(void) {
	setup();
	press(wr, 240, 700);
	frame();
	int held = 0; /* frames, once it scrolls, that did not move it */
	int32_t last = lv_obj_get_scroll_y(column);
	for (int i = 1; i <= 16; i++) {
		if (i % 2) move(wr, 240, 700 - 15 * i);
		frame();
		int32_t now = lv_obj_get_scroll_y(column);
		held += i > 4 && now == last;
		last = now;
	}
	CHECK(last > 0);
	CHECK(held == 0);
	release(wr);
	frame();
}

/* A flick keeps going after the lift at the finger's speed, taken from its reports, not diluted
 * by readings that found no new report. */
static void test_touchpanel_flick_throw_follows_finger(void) {
	setup();
	press(wr, 240, 600);
	frame();
	for (int y = 570; y >= 420; y -= 30) { /* 30 px per report, one report per frame */
		move(wr, 240, y);
		frame();
	}
	release(wr);
	frame();
	int32_t lifted = lv_obj_get_scroll_y(column);
	for (int i = 0; i < 120; i++) frame();
	CHECK(lv_obj_get_scroll_y(column) - lifted >= 90); /* 28 px when each frame ended on a repeat */
}

/* A flick up the column at 20 px per report, one report per frame, then a lift after still
 * frames with no report (the finger held). How far the list coasts after the lift. */
static int32_t flick(int still) {
	setup();
	press(wr, 240, 700);
	frame();
	for (int y = 680; y >= 500; y -= 20) {
		move(wr, 240, y);
		frame();
	}
	for (int i = 0; i < still; i++) frame();
	release(wr);
	frame();
	int32_t lifted = lv_obj_get_scroll_y(column);
	for (int i = 0; i < 120; i++) frame();
	return lv_obj_get_scroll_y(column) - lifted;
}

/* The flick is the finger's speed over its last reports: a lift while moving flicks, a finger held
 * still before it lifts (64 ms here) hardly does. */
static void test_touchpanel_still_before_lift_flicks_less(void) {
	int32_t moving = flick(0), held = flick(4);
	CHECK(moving > 0);
	CHECK(held * 4 < moving);
}

/* The coast eases out: LVGL's whole-pixel cut took the last 4 px a frame off one pixel a frame,
 * a stop in four frames. */
static void test_touchpanel_flick_eases_out(void) {
	setup();
	press(wr, 240, 700);
	frame();
	for (int y = 680; y >= 500; y -= 20) {
		move(wr, 240, y);
		frame();
	}
	release(wr);
	frame();
	int slow = 0; /* frames moving 1 to 4 px */
	int32_t last = lv_obj_get_scroll_y(column);
	for (int i = 0; i < 120; i++) {
		frame();
		int32_t now = lv_obj_get_scroll_y(column), step = now - last;
		slow += step >= 1 && step <= 4;
		last = now;
	}
	CHECK(slow >= 12);
	frame();
	CHECK(lv_obj_get_scroll_y(column) == last); /* and it stops */
}

/* A press on a list still coasting stops it and is no tap; once it is still, a tap clicks. */
static void test_touchpanel_press_catches_coasting_list(void) {
	setup();
	press(wr, 240, 700);
	frame();
	for (int y = 680; y >= 500; y -= 20) {
		move(wr, 240, y);
		frame();
	}
	release(wr);
	for (int i = 0; i < 5; i++) frame();
	press(wr, 240, 400);
	frame();
	frame();
	release(wr);
	frame();
	int32_t caught = lv_obj_get_scroll_y(column);
	for (int i = 0; i < 20; i++) frame();
	CHECK(clicks == 0);
	CHECK(lv_obj_get_scroll_y(column) == caught);
	press(wr, 240, 400);
	frame();
	release(wr);
	frame();
	CHECK(clicks == 1);
}

/* Reports stamped as the node stamps them (EVIOCSCLOCKID), so the panel's rate can be any: from here
 * on the panel is told its stamps are the node's. They are a second in the past, so the resampled
 * point is always the newest report and only the stamps decide the measured rate and the flick. */
static int64_t stamp_base;

static void put_at(int fd, uint16_t type, uint16_t code, int32_t value, int64_t us) {
	struct input_event ev;
	memset(&ev, 0, sizeof ev);
	ev.type = type;
	ev.code = code;
	ev.value = value;
	ev.time.tv_sec = (time_t)(us / 1000000);
	ev.time.tv_usec = (suseconds_t)(us % 1000000);
	CHECK(write(fd, &ev, sizeof ev) == (ssize_t)sizeof ev);
}

static void press_at(int32_t y, int64_t us) {
	put_at(wr, EV_ABS, ABS_MT_TRACKING_ID, 0, us);
	put_at(wr, EV_ABS, ABS_MT_POSITION_X, 240, us);
	put_at(wr, EV_ABS, ABS_MT_POSITION_Y, y, us);
	put_at(wr, EV_KEY, BTN_TOUCH, 1, us);
	put_at(wr, EV_SYN, SYN_REPORT, 0, us);
}

static void move_at(int32_t y, int64_t us) {
	put_at(wr, EV_ABS, ABS_MT_POSITION_Y, y, us);
	put_at(wr, EV_SYN, SYN_REPORT, 0, us);
}

static void release_at(int64_t us) {
	put_at(wr, EV_ABS, ABS_MT_TRACKING_ID, -1, us);
	put_at(wr, EV_KEY, BTN_TOUCH, 0, us);
	put_at(wr, EV_SYN, SYN_REPORT, 0, us);
}

static void setup_stamped(float period_us) {
	setup();
	touchpanel_clock_us = clock_now;
	clock_at += 100000000;
	stamp_base = clock_at - 1000000;
	panel.mono = true;
	panel.period_us = panel.logged_period_us = period_us;
}

/* A press up the column at speed px per ms with a report every gap_us, n moves, a frame every
 * report; then a lift still_us after the last move (a period: a lift while moving). How far the list
 * coasts after the lift. */
static int32_t stamped_flick(float speed, int64_t gap_us, int n, int64_t still_us) {
	int64_t at = stamp_base;
	press_at(700, at);
	frame();
	for (int i = 1; i <= n; i++) {
		at += gap_us;
		move_at(700 - (int32_t)lroundf(speed * (float)(i * gap_us) / 1000.0f), at);
		frame();
	}
	release_at(at + still_us);
	frame();
	int32_t lifted = lv_obj_get_scroll_y(column);
	for (int i = 0; i < 120; i++) frame();
	return lv_obj_get_scroll_y(column) - lifted;
}

/* A struct only zeroed (the app's) starts at the stock driver's period; a reopen keeps the one
 * measured. */
static void test_touchpanel_period_starts_at_stock(void) {
	touchpanel_t t;
	memset(&t, 0, sizeof t);
	touchpanel_open(&t, "/nonexistent/r1player-touch");
	CHECK(t.period_us == 21700.0f);
	t.period_us = 10900.0f;
	touchpanel_close(&t);
	touchpanel_open(&t, "/nonexistent/r1player-touch");
	CHECK(t.period_us == 10900.0f);
}

/* A press with n reports after it every gap_us (a report late_at of them stamped 7 ms late), not lifted; the time of
 * the last. */
static int64_t stamped_press(int64_t at, int64_t gap_us, int n, int late_at) {
	press_at(700, at);
	for (int i = 1; i <= n; i++) {
		at += gap_us;
		move_at(700 - 5 * i, at + (i == late_at ? 7000 : 0));
		if (i % 2) frame();
	}
	frame();
	return at;
}

/* Reports every 10.9 ms, from the stock driver's period: taken in within the press, after four gaps, not at the third or
 * fourth lift. A report read 7 ms late (its gap long, the next one short) does not move what the lift takes: the
 * press's length over its gaps. */
static void test_touchpanel_period_fast_within_press(void) {
	setup_stamped(21700.0f);
	int64_t at = stamped_press(stamp_base, 10900, 3, 0);
	CHECK(panel.period_us == 21700.0f);
	release_at(at + 10900);
	frame();
	CHECK(panel.period_us == 21700.0f);
	at = stamped_press(at + 500000, 10900, 4, 0);
	CHECK(fabsf(panel.period_us - 10900.0f) < 50.0f);
	release_at(at + 10900);
	frame();
	at = stamped_press(at + 500000, 10900, 40, 20);
	release_at(at + 10900);
	frame();
	CHECK(fabsf(panel.period_us - 10900.0f) < 50.0f);
	/* A frame the panel missed does not stop it for long. */
	setup_stamped(21700.0f);
	press_at(700, at = stamp_base);
	move_at(695, at += 10900);
	move_at(690, at += 21800);
	for (int i = 0; i < 4; i++) move_at(680 - i, at += 10900);
	frame();
	CHECK(panel.period_us <= 13000.0f);
	release_at(at + 10900);
	frame();
}

/* The stock driver's reports (21.7 ms, and one stamped 7 ms late) never look fast, in a press or after it. */
static void test_touchpanel_period_stock_stays(void) {
	setup_stamped(21700.0f);
	int64_t at = stamp_base - 1000000;
	for (int k = 0; k < 3; k++) {
		at = stamped_press(at, 21700, 20, 3);
		CHECK(panel.period_us == 21700.0f || k > 0);
		release_at(at += 21700);
		frame();
		CHECK(fabsf(panel.period_us - 21700.0f) < 100.0f);
		at += 300000;
	}
}

/* Other rates come in smoothed, at the lift: a short press (under SPAN_MIN gaps) leaves the period; a pause over 40 ms
 * starts the stretch again, so it is measured over the reports after it (10 gaps: a third of the way, 10/32). */
static void test_touchpanel_period_short_press_and_pause(void) {
	setup_stamped(21700.0f);
	int64_t at = stamp_base;
	press_at(700, at);
	for (int i = 1; i <= 5; i++) move_at(700 - 5 * i, at += 14000);
	release_at(at += 14000);
	frame();
	CHECK(panel.period_us == 21700.0f);
	press_at(700, at += 300000);
	frame();
	for (int i = 1; i <= 10; i++) move_at(700 - 5 * i, at += 14000);
	at += 100000; /* the panel paused */
	move_at(640, at);
	for (int i = 1; i <= 10; i++) move_at(640 - 5 * i, at += 14000);
	frame();
	CHECK(panel.period_us == 21700.0f);
	release_at(at + 14000);
	frame();
	float want = 21700.0f + (14000.0f - 21700.0f) * 10.0f / 32.0f;
	CHECK(fabsf(panel.period_us - want) < 50.0f);
}

/* Without the node's stamps the gaps are the readings', not the panel's: the period stays stock. */
static void test_touchpanel_period_needs_node_stamps(void) {
	flick(0);
	CHECK(panel.period_us == 21700.0f);
}

/* The same finger speed flicks as far on the stock driver (a report every 21.7 ms) as with every
 * panel frame passed on (10.9 ms): the speed is taken over the same ~43 ms of the finger's path. */
static void test_touchpanel_fast_rate_flicks_as_far(void) {
	setup_stamped(21700.0f);
	int32_t stock = stamped_flick(0.9f, 21700, 10, 21700);
	setup_stamped(10900.0f);
	int32_t fast = stamped_flick(0.9f, 10900, 20, 10900);
	CHECK(stock > 100);
	CHECK(fast * 10 >= stock * 9 && fast * 10 <= stock * 11);
}

/* At 10.9 ms a finger held 40 ms before it lifts hardly flicks, and one that missed a single report
 * (a lift two periods after its last move) already flicks less: the still time counts from one
 * period, not from the stock driver's 22 ms. */
static void test_touchpanel_fast_rate_still_before_lift(void) {
	setup_stamped(10900.0f);
	int32_t moving = stamped_flick(0.9f, 10900, 20, 10900);
	setup_stamped(10900.0f);
	int32_t paused = stamped_flick(0.9f, 10900, 20, 2 * 10900);
	setup_stamped(10900.0f);
	int32_t held = stamped_flick(0.9f, 10900, 20, 10900 + 40000);
	CHECK(moving > 100);
	CHECK(paused * 10 < moving * 8);
	CHECK(held * 4 < moving);
}

/* A period far below any panel's with two reports: the speed's window clamps to the one gap there. */
static void test_touchpanel_speed_window_clamped(void) {
	setup_stamped(4000.0f);
	int64_t at = stamp_base;
	press_at(700, at);
	frame();
	move_at(640, at + 4000);
	frame();
	release_at(at + 8000);
	frame();
	for (int i = 0; i < 120; i++) frame();
	CHECK(lv_obj_get_scroll_y(column) >= 0);
}

/* The list follows the finger from where it was pressed, not from where the drag was first told
 * apart from a tap: the 12 px that picked the list (LVGL's scroll_limit is 10) move it too
 * (lvgl-patches/0002). Stamped a second ago, so each point given is the newest report. */
static void test_touchpanel_drag_start_keeps_content_under_finger(void) {
	setup_stamped(10900.0f);
	int64_t at = stamp_base;
	press_at(700, at);
	frame();
	move_at(694, at += 10900); /* under the limit: no scroll yet */
	frame();
	CHECK(lv_obj_get_scroll_y(column) == 0);
	move_at(688, at += 10900);
	frame();
	CHECK(lv_obj_get_scroll_y(column) == 12); /* 6 without the patch */
	move_at(600, at += 10900);
	frame();
	CHECK(lv_obj_get_scroll_y(column) == 100);
	release_at(at + 40000); /* held: no flick */
	frame();
}

/* Ten reports 10.9 ms apart queued at once, the newest stamped 5 ms before the reading, the finger going up from the
 * press at 700 at step(i) px a report; the list's scroll is where the point given went. */
static int32_t carried(float period_us, int (*step)(int)) {
	setup_stamped(period_us);
	press_at(700, stamp_base);
	frame();
	int64_t newest = clock_at + 16000 - 5000;
	int y = 700;
	for (int i = 1; i <= 10; i++) move_at(y -= step(i), newest - (10 - i) * 10900);
	frame();
	int32_t s = lv_obj_get_scroll_y(column);
	release_at(newest + 60000);
	frame();
	return s;
}

static int steady(int i) {
	(void)i;
	return 6;
}
static int stopping(int i) { /* the last gap stands still */
	return i == 10 ? 0 : 6;
}
static int turning(int i) { /* the last gap goes back */
	return i == 10 ? -6 : 6;
}

/* At a fast rate (the newest report at 60 px, 0.55 px/ms) the point is the finger now, 5 ms on (2.75 px), and 6 ms after
 * it (3.3 px): 66. One that stopped or turned in the last gap is not carried the 6 ms: at 54 px, half the speed over
 * two gaps carries a stop 5 ms (1.4 px), and a turn (48 px, 0 over two gaps) nothing. */
static void test_touchpanel_fast_rate_point_is_a_little_ahead(void) {
	CHECK(carried(10900.0f, steady) == 66);
	CHECK(carried(10900.0f, stopping) == 55);
	CHECK(carried(10900.0f, turning) == 48);
}

/* However late the reading, the point never goes past the newest report by more than the finger's speed over 16.5 ms
 * (6 px a report: 9 px), and is back on it two periods after. */
static void test_touchpanel_carry_is_bounded(void) {
	for (int late = 0; late <= 30; late++) {
		setup_stamped(10900.0f);
		press_at(700, stamp_base);
		frame();
		int64_t newest = clock_at + 16000 - late * 1000;
		for (int i = 1; i <= 10; i++) move_at(700 - 6 * i, newest - (10 - i) * 10900);
		frame();
		int32_t s = lv_obj_get_scroll_y(column);
		CHECK(s >= 60 && s <= 69);
		if (late >= 22) CHECK(s == 60);
		release_at(newest + 60000);
		frame();
	}
}

/* A flick as it happens at 92 reports a second: a frame every 16 ms, the reports as they come, the lift read when it
 * comes (display_touch_readable), between two frames. step[k]: how far the list moved in the k-th frame, the lift
 * read before frame LIFT. */
#define LIFT 12
#define FRAMES 20
static void live_flick(float px_ms, int lift_phase_us, int32_t step[FRAMES]) {
	setup_stamped(10900.0f);
	lv_indev_t *indev = lv_indev_get_next(NULL);
	int64_t t0 = clock_at, next = 10900;
	press_at(750, t0);
	lv_indev_read(indev);
	int64_t lift = (LIFT - 1) * 16000 + lift_phase_us;
	int32_t last = 0;
	for (int f = 1; f <= FRAMES; f++) {
		int64_t end = t0 + f * 16000;
		for (; next < lift && t0 + next <= end; next += 10900)
			move_at(750 - (int32_t)lroundf(px_ms * (float)next / 1000.0f), t0 + next);
		if (f == LIFT) {
			clock_at = t0 + lift;
			release_at(clock_at);
			lv_indev_read(indev);
			CHECK(indev->scroll_throw_anim && panel.glided); /* the glide has the throw at once */
			int32_t v = -indev->pointer.scroll_throw_vect.y;
			CHECK(v > (int32_t)(px_ms * 18) && v < (int32_t)(px_ms * 24)); /* LVGL's, whole: not a pixel */
		}
		clock_at = end - 16000; /* frame() steps it */
		frame();
		int32_t now = lv_obj_get_scroll_y(column);
		step[f - 1] = now - last;
		last = now;
	}
}

/* The frames either side of the lift move like the drag and the glide they belong to: none still, none doubled. */
static void test_touchpanel_flick_starts_without_a_hitch(void) {
	for (int phase = 1000; phase < 16000; phase += 2500) {
		int32_t step[FRAMES];
		live_flick(1.5f, phase, step); /* 24 px a frame dragged, 31 thrown (the flick's speed is the glide's) */
		for (int f = LIFT - 4; f < LIFT - 1; f++) CHECK(step[f] >= 22 && step[f] <= 26);
		CHECK(step[LIFT - 1] >= 24 && step[LIFT - 1] <= 35);
		CHECK(step[LIFT] >= 26 && step[LIFT] <= 33);
		for (int f = LIFT + 1; f < FRAMES; f++) CHECK(step[f] <= step[f - 1] + 1 && step[f] * 10 >= step[f - 1] * 9 - 10);
	}
}

/* touch_set_gesture_active: the frame's reading wants any press then, LVGL's object or none; a lift ends it. */
static void test_touch_gesture_active(void) {
	setup();
	lv_obj_t *row = lv_obj_get_child(column, 0);
	CHECK(!touch_is_gesture_active() && !touch_reads_at_frame(row) && !touch_reads_at_frame(NULL));
	press(wr, 240, 280);
	frame();
	touch_set_gesture_active(true);
	touch_set_gesture_active(true);
	frame();
	CHECK(touch_is_gesture_active() && touch_reads_at_frame(row) && touch_reads_at_frame(NULL));
	touch_set_gesture_active(false); /* a flag, not a count */
	CHECK(!touch_is_gesture_active() && !touch_reads_at_frame(row));
	touch_set_gesture_active(true);
	release(wr);
	frame();
	CHECK(!touch_is_gesture_active());
	touch_set_gesture_active(true); /* set with no finger down: gone at the press */
	press(wr, 240, 280);
	frame();
	CHECK(!touch_is_gesture_active());
	release(wr);
	frame();
}

void run_touchpanel_tests(void) {
	RUN(test_touchpanel_reports_in_order);
	RUN(test_touchpanel_partial_report);
	RUN(test_touchpanel_eof_released);
	RUN(test_touchpanel_second_finger_ignored);
	RUN(test_touchpanel_slot_point_kept);
	RUN(test_touchpanel_protocol_a_first_contact);
	RUN(test_touchpanel_syn_dropped);
	RUN(test_touchpanel_reports_across_batches);
	RUN(test_touchpanel_cut_read_closes);
	RUN(test_touchpanel_only_moves);
	RUN(test_touchpanel_flick_scrolls_not_clicks);
	RUN(test_touchpanel_quick_tap_clicks);
	RUN(test_touchpanel_drag_moves_every_frame);
	RUN(test_touchpanel_flick_throw_follows_finger);
	RUN(test_touchpanel_still_before_lift_flicks_less);
	RUN(test_touchpanel_flick_eases_out);
	RUN(test_touchpanel_press_catches_coasting_list);
	RUN(test_touchpanel_period_starts_at_stock);
	RUN(test_touchpanel_period_fast_within_press);
	RUN(test_touchpanel_period_stock_stays);
	RUN(test_touchpanel_period_short_press_and_pause);
	RUN(test_touchpanel_period_needs_node_stamps);
	RUN(test_touchpanel_fast_rate_flicks_as_far);
	RUN(test_touchpanel_fast_rate_still_before_lift);
	RUN(test_touchpanel_speed_window_clamped);
	RUN(test_touchpanel_drag_start_keeps_content_under_finger);
	RUN(test_touchpanel_fast_rate_point_is_a_little_ahead);
	RUN(test_touchpanel_carry_is_bounded);
	RUN(test_touchpanel_flick_starts_without_a_hitch);
	RUN(test_touch_gesture_active);
}
