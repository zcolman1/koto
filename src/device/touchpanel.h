#ifndef R1_DEVICE_TOUCHPANEL_H
#define R1_DEVICE_TOUCHPANEL_H

#include <linux/input.h>
#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"

/* The touch panel's evdev node, one report (SYN_REPORT) at a time. LVGL's evdev driver drains
 * every queued event into one state per read, so a flick whose moves and lift land in one read
 * reaches LVGL as a tap; this hands LVGL each report in order instead. Tracks
 * ABS_MT_POSITION_X/Y (and ABS_X/Y), ABS_MT_TRACKING_ID (-1 up, >= 0 down) and BTN_TOUCH; the
 * R1's coordinates are pixels.
 * The pointer is one contact: the first finger down, followed until it lifts (or BTN_TOUCH 0).
 * Other fingers are ignored, so a palm or a second finger can neither move the pointer nor
 * release it. Both multitouch protocols: B (ABS_MT_SLOT; the contact is a slot) and A (contacts
 * separated by SYN_MT_REPORT; the contact is the first of each report). */
#define TOUCHPANEL_HIST 8 /* the press's newest reports, for the point between two and the speed (enough for ~43 ms at 92 a second) */
#define TOUCHPANEL_EVENTS 32 /* taken from the node in one read: a report is 6-8 events */
#define TOUCHPANEL_SLOTS 10 /* protocol B slots kept; a contact in a higher slot is ignored */
typedef struct {
	int fd; /* -1: closed */
	/* Events read from the node and not yet looked at: ev[ev_at] up to ev[ev_n]. */
	struct input_event ev[TOUCHPANEL_EVENTS];
	int ev_at, ev_n;
	bool ev_cut;    /* the last read ended inside an event: closed once the whole ones are used */
	uint32_t reads; /* the indev: readings LVGL has taken (it takes none while it blocks input) */
	/* The last report published, and when the panel made it (CLOCK_MONOTONIC, us). */
	bool pressed;
	int32_t x, y;
	int64_t at_us;
	bool mono; /* the fd stamps its events with CLOCK_MONOTONIC; otherwise a report is stamped as it is read */
	bool ahead; /* the indev: the report published is read ahead, not yet handed to LVGL */
	/* The indev: what LVGL was last given, and the press's newest reports (hist[0] the newest). */
	bool down;
	int32_t shown_x, shown_y;
	struct {
		int32_t x, y;
		int64_t at_us;
	} hist[TOUCHPANEL_HIST];
	int hist_n;
	/* The indev: how often the panel reports while a finger is down (us), measured over each press's
	 * reports and taken in at its lift: 21.7 ms on the stock driver, 10.9 with every frame passed on; the
	 * change from the first to the second is taken in within a press, after a few reports.
	 * The resampling's delay and the flick's window follow it. */
	float period_us;
	float logged_period_us; /* the period last logged */
	int64_t span_at;        /* this press's stretch of steady reports: when it began, and its gaps */
	int span_n;
	/* The indev: the flick after the lift, in fractions of a pixel (touchpanel.c, glide). */
	bool glided;      /* this lift's flick is (or was) the glide's */
	float glide_v;    /* px per 16 ms, signed */
	float glide_rest; /* travel not yet scrolled, under a pixel */
	int64_t glide_at_us;
	/* Being built from events since the last SYN_REPORT. */
	bool p_pressed;
	int32_t p_x, p_y;
	int32_t slot;   /* the slot the ABS_MT_* events are for (protocol B; 0 for A) */
	int32_t follow; /* the slot followed; -1: none */
	bool other;     /* protocol A: past this report's first contact */
	bool dropped;   /* after SYN_DROPPED: discarding up to the next SYN_REPORT */
	/* Each slot's last point: the kernel resends only what changed, so a finger that lands
	 * where its slot's last one was sends no position. */
	int32_t slot_x[TOUCHPANEL_SLOTS], slot_y[TOUCHPANEL_SLOTS];
} touchpanel_t;

/* Takes fd (O_NONBLOCK); -1: closed. Everything else starts released at (0, 0), nothing
 * followed. */
void touchpanel_init(touchpanel_t *t, int fd);
/* Opens path O_RDONLY|O_NONBLOCK|O_CLOEXEC, released at the last point published. t is closed
 * (touchpanel_close) or zeroed before; nothing is read from an open fd. False (closed) if it
 * cannot open. */
bool touchpanel_open(touchpanel_t *t, const char *path);
/* Closes the fd (if open); the published state is released at its last point. */
void touchpanel_close(touchpanel_t *t);
/* The node's fd, to poll for POLLIN; -1: closed. */
int touchpanel_fd(const touchpanel_t *t);
/* Takes events up to and including one SYN_REPORT and publishes that report (a report cut by
 * SYN_DROPPED is skipped); the node is read TOUCHPANEL_EVENTS at a time, and what is past the report
 * is kept for the next call. True: a report was published (more may be queued). False: no
 * complete report (EAGAIN, EOF, error; on EOF or an error other than EAGAIN the fd is closed
 * and the state released, logged once). */
bool touchpanel_next(touchpanel_t *t);
/* Takes what the node has queued without publishing any of it. True: the finger published as down only
 * moved (or nothing came), so the reports can wait for the next frame's reading. False: read them now: a
 * press, a lift, dropped events, the node closing, no room for more, or no finger down. */
bool touchpanel_only_moves(touchpanel_t *t);
/* The tests' clock, in us, in place of CLOCK_MONOTONIC; NULL (the default): that. */
extern int64_t (*touchpanel_clock_us)(void);

/* For the frame log (display.c, R1_FRAMELOG=1): the reports published so far, and whether each is
 * printed as it is: T <ms, CLOCK_MONOTONIC> <x> <y> <P|R>. */
extern uint32_t touchpanel_reports;
extern bool touchpanel_log;
/* An LVGL pointer indev reading t. Its read timer polls; a main loop that reads it on POLLIN as well
 * (display_touch_readable) gets a press and a lift as they come. The stock panel driver reports about every 22 ms and the display
 * shows a frame every 16.3, so handing LVGL the newest report moved a dragged list on two frames out
 * of three (the third shown for 32 ms): the drag juddered. Each reading takes every report queued
 * and gives the point where the finger was a little before (about half a report period: 12 ms on the
 * stock driver, between the reports either side; a little after, at 92 reports a second; touchpanel.c),
 * so a drag moves on every frame. A press and a lift are readings of their own, at
 * the report's point, and a lift follows a reading at the finger's last point; continue_reading
 * while another is queued, and once after a lift that throws a list, for the glide to take the throw
 * over at once. t must outlive it. */
lv_indev_t *touchpanel_indev_create(touchpanel_t *t);

#endif
