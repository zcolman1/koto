#include "src/ui/gesture.h"
#include "src/ui/swipe.h"
#include "test.h"

#define TOP 80
#define BOTTOM 704 /* 800 - the mini player */
#define RIGHT 440 /* 480 - the A–Z strip */

typedef struct {
	int none, begin, move, commit, cancel;
	int begin_first; /* BEGIN came before any MOVE */
	int32_t begin_dx, last_dx, min_move_dx;
	swipe_action_t last;
} tally_t;

static void feed(swipe_t *s, tally_t *t, bool pressed, int32_t x, int32_t y, uint32_t now) {
	int32_t dx = -1;
	swipe_action_t a = swipe_feed(s, pressed, x, y, now, &dx);
	CHECK(dx >= 0 && (a != SWIPE_NONE || dx == 0));
	t->last = a;
	switch (a) {
	case SWIPE_NONE: t->none++; break;
	case SWIPE_BEGIN:
		t->begin++;
		t->begin_first = t->move == 0;
		t->begin_dx = dx;
		break;
	case SWIPE_MOVE:
		if (t->move == 0 || dx < t->min_move_dx) t->min_move_dx = dx;
		t->move++;
		break;
	case SWIPE_COMMIT: t->commit++; break;
	case SWIPE_CANCEL: t->cancel++; break;
	}
	if (a != SWIPE_NONE) t->last_dx = dx;
}

/* A straight drag from (x0, y0) to (x1, y1) over ms, a reading every 10 ms
 * from t0, then the release 10 ms after the last reading, where it ended. */
static tally_t drag(swipe_t *s, int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint32_t ms, uint32_t t0) {
	tally_t t = {0};
	feed(s, &t, false, x0, y0, t0 - 16); /* the finger is up before the press */
	for (uint32_t i = 0; i <= ms; i += 10) {
		int32_t x = x0 + (x1 - x0) * (int32_t)i / (int32_t)ms;
		int32_t y = y0 + (y1 - y0) * (int32_t)i / (int32_t)ms;
		feed(s, &t, true, x, y, t0 + i);
	}
	feed(s, &t, false, x1, y1, t0 + ms + 10);
	return t;
}

static bool nothing(const tally_t *t) {
	return t->begin == 0 && t->move == 0 && t->commit == 0 && t->cancel == 0;
}

static void test_swipe_right_commits(void) {
	swipe_t s;
	swipe_reset(&s, TOP, BOTTOM, RIGHT);
	tally_t t = drag(&s, 40, 400, 240, 400, 300, 1000);
	CHECK(t.begin == 1 && t.begin_first);
	CHECK(t.begin_dx >= 12 && t.begin_dx < 20); /* locks at 12 px from the press point */
	CHECK(t.move > 20);
	CHECK(t.commit == 1 && t.cancel == 0);
	CHECK(t.last == SWIPE_COMMIT && t.last_dx == 200);
}

static void test_swipe_short_slow_cancels(void) {
	swipe_t s;
	swipe_reset(&s, TOP, BOTTOM, RIGHT);
	tally_t t = drag(&s, 100, 400, 160, 400, 600, 1000);
	CHECK(t.begin == 1 && t.move > 0);
	CHECK(t.commit == 0 && t.cancel == 1);
	CHECK(t.last == SWIPE_CANCEL && t.last_dx == 60);
}

static void test_swipe_flick_commits(void) {
	swipe_t s;
	swipe_reset(&s, TOP, BOTTOM, RIGHT);
	tally_t t = drag(&s, 100, 400, 160, 400, 60, 1000);
	CHECK(t.begin == 1);
	CHECK(t.commit == 1 && t.cancel == 0 && t.last_dx == 60);

	/* as fast, but only 40 px: too short to go back */
	t = drag(&s, 100, 400, 140, 400, 40, 2000);
	CHECK(t.begin == 1 && t.commit == 0 && t.cancel == 1);

	/* fast at first, then held still for 100 ms before the release: no flick */
	tally_t u = {0};
	feed(&s, &u, true, 100, 400, 3000);
	for (int i = 1; i <= 6; i++)
		feed(&s, &u, true, 100 + i * 10, 400, 3000 + i * 10);
	for (int i = 1; i <= 10; i++)
		feed(&s, &u, true, 160, 400, 3060 + i * 10);
	feed(&s, &u, false, 160, 400, 3170);
	CHECK(u.begin == 1 && u.commit == 0 && u.cancel == 1);
}

static void test_swipe_vertical_rejected(void) {
	swipe_t s;
	swipe_reset(&s, TOP, BOTTOM, RIGHT);
	tally_t t = drag(&s, 200, 300, 200, 600, 300, 1000);
	CHECK(nothing(&t));
	/* a vertical drag that drifts right later is still a scroll */
	t = drag(&s, 200, 300, 205, 340, 40, 2000);
	CHECK(nothing(&t));

	/* the release ends the rejection: the next drag right begins */
	t = drag(&s, 40, 400, 240, 400, 300, 3000);
	CHECK(t.begin == 1 && t.commit == 1);
}

static void test_swipe_diagonal_rejected(void) {
	swipe_t s;
	swipe_reset(&s, TOP, BOTTOM, RIGHT);
	tally_t t = drag(&s, 100, 300, 250, 450, 300, 1000);
	CHECK(nothing(&t));
	t = drag(&s, 100, 450, 250, 300, 300, 2000); /* up and right */
	CHECK(nothing(&t));
}

static void test_swipe_leftward_rejected(void) {
	swipe_t s;
	swipe_reset(&s, TOP, BOTTOM, RIGHT);
	tally_t t = drag(&s, 300, 400, 100, 400, 300, 1000);
	CHECK(nothing(&t));
	/* left first, then right past the start: still rejected */
	tally_t u = {0};
	feed(&s, &u, true, 300, 400, 2000);
	feed(&s, &u, true, 280, 400, 2010);
	feed(&s, &u, true, 320, 400, 2020);
	feed(&s, &u, true, 460, 400, 2030);
	feed(&s, &u, false, 460, 400, 2040);
	CHECK(nothing(&u));
}

static void test_swipe_outside_zone_never_begins(void) {
	swipe_t s;
	swipe_reset(&s, TOP, BOTTOM, RIGHT);
	tally_t t = drag(&s, 40, 40, 240, 40, 300, 1000); /* the header */
	CHECK(nothing(&t));
	t = drag(&s, 40, TOP - 1, 240, 200, 300, 2000); /* into the content */
	CHECK(nothing(&t));
	t = drag(&s, 40, 750, 240, 750, 300, 3000); /* the mini player */
	CHECK(nothing(&t));
	t = drag(&s, 40, BOTTOM, 240, BOTTOM, 300, 4000);
	CHECK(nothing(&t));
	/* the zone's edges are inside */
	t = drag(&s, 40, TOP, 240, TOP, 300, 5000);
	CHECK(t.begin == 1 && t.commit == 1);
	t = drag(&s, 40, BOTTOM - 1, 240, BOTTOM - 1, 300, 6000);
	CHECK(t.begin == 1 && t.commit == 1);
	/* the left edge is part of the zone */
	t = drag(&s, 0, 400, 200, 400, 300, 7000);
	CHECK(t.begin == 1 && t.commit == 1);
	/* the A–Z strip's column is not */
	t = drag(&s, RIGHT, 400, 479, 400, 100, 8000);
	CHECK(nothing(&t));
	t = drag(&s, RIGHT - 1, 400, 479, 400, 100, 9000);
	CHECK(t.begin == 1);
}

static void test_swipe_tap_is_none(void) {
	swipe_t s;
	swipe_reset(&s, TOP, BOTTOM, RIGHT);
	tally_t t = {0};
	feed(&s, &t, false, 200, 400, 990);
	feed(&s, &t, true, 200, 400, 1000);
	feed(&s, &t, true, 203, 402, 1010);
	feed(&s, &t, true, 211, 400, 1020); /* 11 px: not yet locked */
	feed(&s, &t, false, 211, 400, 1030);
	feed(&s, &t, false, 211, 400, 1046);
	CHECK(nothing(&t) && t.none == 6);
}

static void test_swipe_dx_never_negative(void) {
	swipe_t s;
	swipe_reset(&s, TOP, BOTTOM, RIGHT);
	tally_t t = {0};
	uint32_t now = 1000;
	feed(&s, &t, true, 200, 400, now);
	for (int x = 210; x <= 300; x += 10)
		feed(&s, &t, true, x, 400, now += 10);
	CHECK(t.begin == 1 && t.last_dx == 100);
	for (int x = 290; x >= 100; x -= 10)
		feed(&s, &t, true, x, 400, now += 10);
	CHECK(t.last == SWIPE_MOVE && t.last_dx == 0 && t.min_move_dx == 0);
	feed(&s, &t, false, 100, 400, now += 10);
	CHECK(t.last == SWIPE_CANCEL && t.last_dx == 0);
}

static void test_swipe_left_forward(void) {
	swipe_t s;
	swipe_reset(&s, TOP, BOTTOM, RIGHT);
	s.allow_forward = true;
	tally_t t = drag(&s, 350, 400, 150, 400, 300, 1000);
	CHECK(t.begin == 1 && t.commit == 1 && t.last_dx == 200 && s.direction == -1);
	t = drag(&s, 350, 400, 290, 400, 600, 2000);
	CHECK(t.begin == 1 && t.cancel == 1 && t.last_dx == 60);
	t = drag(&s, 350, 400, 290, 400, 60, 3000);
	CHECK(t.begin == 1 && t.commit == 1);
	/* Direction is locked; crossing the press point cancels rather than going Back. */
	tally_t u = {0};
	feed(&s, &u, true, 200, 400, 4000);
	feed(&s, &u, true, 180, 400, 4010);
	feed(&s, &u, true, 130, 400, 4020);
	feed(&s, &u, true, 240, 400, 4030);
	feed(&s, &u, false, 240, 400, 4040);
	CHECK(u.begin == 1 && u.cancel == 1 && u.last_dx == 0 && s.direction == -1);
}

static void test_swipe_back_disabled(void) {
	swipe_t s;
	swipe_reset(&s, TOP, BOTTOM, RIGHT);
	CHECK(s.allow_back);
	s.allow_back = false;
	tally_t t = drag(&s, 100, 400, 300, 400, 300, 1000);
	CHECK(t.begin == 0 && t.commit == 0 && t.cancel == 0);
	s.allow_forward = true;
	t = drag(&s, 350, 400, 150, 400, 300, 2000);
	CHECK(t.begin == 1 && t.commit == 1 && s.direction == -1);
}

/* Press at (x0, y0), then n readings stepping (sx, sy) every ms_step, then release. */
/* 100 px out and slow: short of the 160 px asked, past a smaller commit_dx. */
static void test_swipe_commit_dx(void) {
	swipe_t s;
	swipe_reset(&s, TOP, BOTTOM, 480);
	tally_t t = drag(&s, 4, 300, 104, 300, 1000, 1000);
	CHECK(t.begin == 1 && t.cancel == 1);
	s.commit_dx = 80;
	t = drag(&s, 4, 300, 104, 300, 1000, 1000);
	CHECK(t.begin == 1 && t.commit == 1);
	t = drag(&s, 4, 300, 74, 300, 1000, 1000);
	CHECK(t.begin == 1 && t.cancel == 1);
}

/* A thumb's swipe left: its first two readings as given, then level to 200 px out. */
static tally_t arc(swipe_t *s, int32_t x0, int32_t dx1, int32_t dy1, int32_t dx2, int32_t dy2) {
	tally_t t = {0};
	feed(s, &t, false, x0, 300, 900);
	feed(s, &t, true, x0, 300, 1000);
	feed(s, &t, true, x0 + dx1, 300 + dy1, 1010);
	for (int i = 0; i <= 10; i++) feed(s, &t, true, x0 + dx2 + (-200 - dx2) * i / 10, 300 + dy2, 1020 + 10 * (uint32_t)i);
	feed(s, &t, false, x0 - 200, 300 + dy2, 1130);
	return t;
}

/* The ways recorded on the R1 (2026-12-20) that 2:1 turns down. */
static void test_swipe_slanted(void) {
	swipe_t s;
	swipe_reset(&s, TOP, BOTTOM, 480);
	s.allow_forward = true;
	tally_t t = arc(&s, 454, -12, 7, -17, 10);
	CHECK(nothing(&t)); /* slanted off */
	s.slanted = true;
	t = arc(&s, 454, -12, 7, -17, 10);
	CHECK(t.begin == 1 && t.commit == 1 && s.direction == -1);
	t = arc(&s, 392, -10, 9, -17, 17); /* level with 45 degrees at the second: judged again */
	CHECK(t.begin == 1 && t.commit == 1);
	t = arc(&s, 440, -11, 16, -22, 25); /* still steeper than that 32 px out: let go of */
	CHECK(nothing(&t));
	t = arc(&s, 240, -6, 14, -40, 14); /* vertical by 2:1 at 12 px: the pull-down's, whatever comes after */
	CHECK(nothing(&t));
	s.allow_forward = false;
	t = arc(&s, 454, -12, 7, -17, 10);
	CHECK(nothing(&t));
}

static swipe_action_t pd_drag(pulldown_t *p, int32_t x0, int32_t y0, int n, int32_t sx, int32_t sy, uint32_t ms_step,
                              int *began, int32_t *last_dy) {
	int32_t d;
	*began = 0;
	uint32_t t = 1000;
	swipe_action_t a = pulldown_feed(p, true, x0, y0, t, &d);
	for (int i = 1; i <= n; i++) {
		t += ms_step;
		a = pulldown_feed(p, true, x0 + sx * i, y0 + sy * i, t, &d);
		CHECK(d >= 0);
		if (a == SWIPE_BEGIN) (*began)++;
	}
	t += ms_step;
	a = pulldown_feed(p, false, x0 + sx * n, y0 + sy * n, t, &d);
	*last_dy = d;
	return a;
}

static void test_pulldown_commits_far(void) {
	pulldown_t p;
	pulldown_reset(&p, 600, 660);
	int began;
	int32_t dy;
	CHECK(pd_drag(&p, 200, 100, 30, 0, 10, 40, &began, &dy) == SWIPE_COMMIT);
	CHECK(began == 1 && dy == 300);
}

static void test_pulldown_slow_short_cancels(void) {
	pulldown_t p;
	pulldown_reset(&p, 600, 660);
	int began;
	int32_t dy;
	CHECK(pd_drag(&p, 200, 100, 20, 0, 5, 40, &began, &dy) == SWIPE_CANCEL);
	CHECK(began == 1 && dy == 100);
}

static void test_pulldown_flick_commits(void) {
	pulldown_t p;
	pulldown_reset(&p, 600, 660);
	int began;
	int32_t dy;
	CHECK(pd_drag(&p, 200, 100, 6, 0, 10, 10, &began, &dy) == SWIPE_COMMIT);
	CHECK(dy == 60);
}

static void test_pulldown_sideways_never_begins(void) {
	pulldown_t p;
	pulldown_reset(&p, 600, 660);
	int began;
	int32_t dy;
	CHECK(pd_drag(&p, 100, 100, 20, 10, 2, 20, &began, &dy) == SWIPE_NONE);
	CHECK(began == 0 && dy == 0);
	/* upward neither */
	CHECK(pd_drag(&p, 100, 300, 20, 0, -10, 20, &began, &dy) == SWIPE_NONE);
	CHECK(began == 0);
}

static void test_pulldown_dead_band_never_begins(void) {
	pulldown_t p;
	pulldown_reset(&p, 600, 660);
	int began;
	int32_t dy;
	CHECK(pd_drag(&p, 200, 620, 10, 0, 10, 20, &began, &dy) == SWIPE_NONE);
	CHECK(began == 0);
}

/* The mini-player pull-up: pulldown_feed on y mirrored (800 - y), with everything above the bar
 * (mirrored y > 96) a dead band. */
static swipe_action_t pu_drag(pulldown_t *p, int32_t y0, int n, int32_t sy, uint32_t ms_step, int *began, int32_t *dy) {
	int32_t d = 0;
	*began = 0;
	uint32_t t = 1000;
	swipe_action_t a = pulldown_feed(p, true, 240, 800 - y0, t, &d);
	for (int i = 1; i <= n; i++) {
		t += ms_step;
		a = pulldown_feed(p, true, 240, 800 - (y0 - sy * i), t, &d);
		if (a == SWIPE_BEGIN) (*began)++;
	}
	t += ms_step;
	a = pulldown_feed(p, false, 240, 800 - (y0 - sy * n), t, &d);
	*dy = d;
	return a;
}

static void test_pullup_commits_far(void) {
	pulldown_t p;
	pulldown_reset(&p, 97, INT32_MAX);
	int began;
	int32_t dy;
	CHECK(pu_drag(&p, 760, 30, 10, 40, &began, &dy) == SWIPE_COMMIT);
	CHECK(began == 1 && dy == 300);
}

static void test_pullup_slow_short_cancels(void) {
	pulldown_t p;
	pulldown_reset(&p, 97, INT32_MAX);
	int began;
	int32_t dy;
	CHECK(pu_drag(&p, 760, 20, 5, 40, &began, &dy) == SWIPE_CANCEL);
	CHECK(began == 1 && dy == 100);
}

static void test_pullup_flick_commits(void) {
	pulldown_t p;
	pulldown_reset(&p, 97, INT32_MAX);
	int began;
	int32_t dy;
	CHECK(pu_drag(&p, 760, 6, 10, 10, &began, &dy) == SWIPE_COMMIT);
	CHECK(dy == 60);
}

static void test_pullup_above_the_bar_never_begins(void) {
	pulldown_t p;
	pulldown_reset(&p, 97, INT32_MAX);
	int began;
	int32_t dy;
	CHECK(pu_drag(&p, 600, 30, 10, 40, &began, &dy) == SWIPE_NONE);
	CHECK(began == 0);
	CHECK(pu_drag(&p, 703, 30, 10, 40, &began, &dy) == SWIPE_NONE && began == 0); /* just above the bar */
	CHECK(pu_drag(&p, 704, 30, 10, 40, &began, &dy) == SWIPE_COMMIT && began == 1); /* the bar's top row */
}

/* The Control Panel's edge pull: bands of 44 px, locks at 24, commits at 267; no flick rule. */
static void test_edgepull(void) {
	edgepull_t e;
	int32_t d;
	edgepull_reset(&e, 44, 24, 267);
	/* 20 px is under the lock */
	CHECK(edgepull_feed(&e, true, 240, 20, 1000, &d) == SWIPE_NONE);
	CHECK(edgepull_feed(&e, true, 240, 40, 1010, &d) == SWIPE_NONE);
	CHECK(edgepull_feed(&e, false, 240, 40, 1020, &d) == SWIPE_NONE);
	/* locks at 26 px, then follows to 280 and commits */
	CHECK(edgepull_feed(&e, true, 240, 20, 2000, &d) == SWIPE_NONE);
	CHECK(edgepull_feed(&e, true, 240, 46, 2010, &d) == SWIPE_BEGIN && d == 26);
	CHECK(edgepull_feed(&e, true, 240, 300, 2020, &d) == SWIPE_MOVE && d == 280);
	CHECK(edgepull_feed(&e, false, 240, 300, 2030, &d) == SWIPE_COMMIT && d == 280);
	/* short of the commit distance */
	CHECK(edgepull_feed(&e, true, 240, 20, 3000, &d) == SWIPE_NONE);
	CHECK(edgepull_feed(&e, true, 240, 100, 3010, &d) == SWIPE_BEGIN);
	CHECK(edgepull_feed(&e, true, 240, 200, 3020, &d) == SWIPE_MOVE);
	CHECK(edgepull_feed(&e, false, 240, 200, 3030, &d) == SWIPE_CANCEL && d == 180);
	/* a press below the band does nothing for the whole touch */
	CHECK(edgepull_feed(&e, true, 240, 50, 4000, &d) == SWIPE_NONE);
	CHECK(edgepull_feed(&e, true, 240, 300, 4010, &d) == SWIPE_NONE);
	CHECK(edgepull_feed(&e, true, 240, 600, 4020, &d) == SWIPE_NONE);
	CHECK(edgepull_feed(&e, false, 240, 600, 4030, &d) == SWIPE_NONE);
	/* sideways first: rejected, so later downward travel never begins */
	CHECK(edgepull_feed(&e, true, 240, 20, 5000, &d) == SWIPE_NONE);
	CHECK(edgepull_feed(&e, true, 280, 40, 5010, &d) == SWIPE_NONE);
	CHECK(edgepull_feed(&e, true, 280, 400, 5020, &d) == SWIPE_NONE);
	CHECK(edgepull_feed(&e, false, 280, 400, 5030, &d) == SWIPE_NONE);
	/* no flick rule: a quick 100 px drag within 30 ms cancels */
	CHECK(edgepull_feed(&e, true, 240, 20, 6000, &d) == SWIPE_NONE);
	CHECK(edgepull_feed(&e, true, 240, 60, 6010, &d) == SWIPE_BEGIN);
	CHECK(edgepull_feed(&e, true, 240, 120, 6020, &d) == SWIPE_MOVE);
	CHECK(edgepull_feed(&e, false, 240, 120, 6030, &d) == SWIPE_CANCEL && d == 100);
}

/* The opt-in flick rule: 48 px at 0.6 px/ms over the last 50 ms commits, however short; commit 200. */
static void test_edgepull_flick(void) {
	edgepull_t e;
	int32_t d;
	edgepull_reset(&e, INT32_MAX, 24, 200);
	edgepull_set_flick(&e, 48, 600);
	/* 60 px in 80 ms commits */
	CHECK(edgepull_feed(&e, true, 240, 100, 1000, &d) == SWIPE_NONE);
	CHECK(edgepull_feed(&e, true, 240, 130, 1040, &d) == SWIPE_BEGIN);
	CHECK(edgepull_feed(&e, true, 240, 160, 1080, &d) == SWIPE_MOVE);
	CHECK(edgepull_feed(&e, false, 240, 160, 1080, &d) == SWIPE_COMMIT && d == 60);
	/* 60 px in 400 ms cancels */
	CHECK(edgepull_feed(&e, true, 240, 100, 2000, &d) == SWIPE_NONE);
	CHECK(edgepull_feed(&e, true, 240, 130, 2200, &d) == SWIPE_BEGIN);
	CHECK(edgepull_feed(&e, true, 240, 160, 2400, &d) == SWIPE_MOVE);
	CHECK(edgepull_feed(&e, false, 240, 160, 2400, &d) == SWIPE_CANCEL && d == 60);
	/* a fast flick under 48 px cancels */
	CHECK(edgepull_feed(&e, true, 240, 100, 3000, &d) == SWIPE_NONE);
	CHECK(edgepull_feed(&e, true, 240, 130, 3010, &d) == SWIPE_BEGIN);
	CHECK(edgepull_feed(&e, true, 240, 140, 3020, &d) == SWIPE_MOVE);
	CHECK(edgepull_feed(&e, false, 240, 140, 3020, &d) == SWIPE_CANCEL && d == 40);
	/* 210 px slowly commits (commit 200) */
	CHECK(edgepull_feed(&e, true, 240, 100, 4000, &d) == SWIPE_NONE);
	CHECK(edgepull_feed(&e, true, 240, 200, 4500, &d) == SWIPE_BEGIN);
	CHECK(edgepull_feed(&e, true, 240, 310, 5000, &d) == SWIPE_MOVE);
	CHECK(edgepull_feed(&e, false, 240, 310, 5000, &d) == SWIPE_COMMIT && d == 210);
	/* the rule off (the default after a reset): the same quick 60 px cancels */
	edgepull_reset(&e, INT32_MAX, 24, 200);
	CHECK(edgepull_feed(&e, true, 240, 100, 6000, &d) == SWIPE_NONE);
	CHECK(edgepull_feed(&e, true, 240, 130, 6040, &d) == SWIPE_BEGIN);
	CHECK(edgepull_feed(&e, true, 240, 160, 6080, &d) == SWIPE_MOVE);
	CHECK(edgepull_feed(&e, false, 240, 160, 6080, &d) == SWIPE_CANCEL && d == 60);
}

/* The upward drag from the bottom edge: mirrored y (800 - y) with no band. */
static void test_edgepull_upward(void) {
	edgepull_t e;
	int32_t d;
	edgepull_reset(&e, INT32_MAX, 24, 267);
	CHECK(edgepull_feed(&e, true, 240, 800 - 600, 1000, &d) == SWIPE_NONE);
	CHECK(edgepull_feed(&e, true, 240, 800 - 300, 1010, &d) == SWIPE_BEGIN && d == 300);
	CHECK(edgepull_feed(&e, false, 240, 800 - 300, 1020, &d) == SWIPE_COMMIT && d == 300);
}

static swipe_action_t rs_drag(rowswipe_t *r, int32_t x0, int32_t y0, int n, int32_t sx, int32_t sy, uint32_t ms_step,
                              int *began, int32_t *min_dx, int32_t *last_dx) {
	int32_t d;
	*began = 0;
	*min_dx = 0;
	uint32_t t = 1000;
	swipe_action_t a = rowswipe_feed(r, true, x0, y0, t, &d);
	for (int i = 1; i <= n; i++) {
		t += ms_step;
		a = rowswipe_feed(r, true, x0 + sx * i, y0 + sy * i, t, &d);
		CHECK(d <= 0 && d >= -120);
		if (d < *min_dx) *min_dx = d;
		if (a == SWIPE_BEGIN) (*began)++;
	}
	t += ms_step;
	a = rowswipe_feed(r, false, x0 + sx * n, y0 + sy * n, t, &d);
	*last_dx = d;
	return a;
}

/* The lock is at the second reading, 20 px in: the row goes from there. */
static void test_rowswipe_commits_when_armed(void) {
	rowswipe_t r;
	rowswipe_reset(&r, 120, 70);
	int began;
	int32_t mn, last;
	CHECK(rs_drag(&r, 400, 300, 9, -10, 0, 40, &began, &mn, &last) == SWIPE_COMMIT);
	CHECK(began == 1 && last == -70 && r.armed);
	CHECK(rs_drag(&r, 400, 300, 8, -10, 0, 40, &began, &mn, &last) == SWIPE_CANCEL);
	CHECK(last == -60 && !r.armed);
}

/* Armed at 70 px, it lets go only 16 px back; a finger going back fast lets go anywhere. */
static void test_rowswipe_disarms_going_back(void) {
	rowswipe_t r;
	int32_t d;
	rowswipe_reset(&r, 480, 70);
	uint32_t t = 1000;
	rowswipe_feed(&r, true, 400, 300, t, &d);
	CHECK(rowswipe_feed(&r, true, 380, 300, t += 40, &d) == SWIPE_BEGIN && d == 0);
	rowswipe_feed(&r, true, 310, 300, t += 40, &d);
	CHECK(d == -70 && r.armed);
	rowswipe_feed(&r, true, 324, 300, t += 200, &d);
	CHECK(d == -56 && r.armed);
	rowswipe_feed(&r, true, 330, 300, t += 200, &d);
	CHECK(d == -50 && !r.armed);
	rowswipe_feed(&r, true, 200, 300, t += 200, &d);
	CHECK(r.armed);
	rowswipe_feed(&r, true, 240, 300, t += 20, &d);
	rowswipe_feed(&r, true, 280, 300, t += 20, &d);
	CHECK(r.armed);
	CHECK(rowswipe_feed(&r, false, 290, 300, t += 10, &d) == SWIPE_CANCEL);
}

/* A thumb's arc, (-10, 9) at first, still locks; one that goes on that way up does not. */
static void test_rowswipe_takes_an_arc(void) {
	rowswipe_t r;
	int32_t d;
	rowswipe_reset(&r, 480, 70);
	rowswipe_feed(&r, true, 400, 300, 1000, &d);
	CHECK(rowswipe_feed(&r, true, 391, 309, 1020, &d) == SWIPE_NONE);
	CHECK(rowswipe_feed(&r, true, 378, 314, 1040, &d) == SWIPE_BEGIN);
	rowswipe_reset(&r, 480, 70);
	rowswipe_feed(&r, true, 400, 300, 1000, &d);
	CHECK(rowswipe_feed(&r, true, 391, 310, 1020, &d) == SWIPE_NONE);
	CHECK(rowswipe_feed(&r, true, 376, 330, 1040, &d) == SWIPE_NONE);
	CHECK(rowswipe_feed(&r, true, 300, 330, 1060, &d) == SWIPE_NONE);
}

/* Read only every 60 ms, a fast finger is 100 px in at the lock: all past 32 px counts. */
static void test_rowswipe_sparse_readings(void) {
	rowswipe_t r;
	int32_t d;
	rowswipe_reset(&r, 480, 104);
	rowswipe_feed(&r, true, 400, 300, 1000, &d);
	CHECK(rowswipe_feed(&r, true, 300, 300, 1060, &d) == SWIPE_BEGIN && d == -68);
	CHECK(rowswipe_feed(&r, true, 220, 300, 1120, &d) == SWIPE_MOVE && d == -148 && r.armed);
	CHECK(rowswipe_feed(&r, false, 220, 300, 1180, &d) == SWIPE_COMMIT);
}

static void test_rowswipe_short_cancels(void) {
	rowswipe_t r;
	rowswipe_reset(&r, 120, 70);
	int began;
	int32_t mn, last;
	CHECK(rs_drag(&r, 400, 300, 4, -10, 0, 40, &began, &mn, &last) == SWIPE_CANCEL);
	CHECK(last == -20);
}

static void test_rowswipe_rightward_and_vertical_never_begin(void) {
	rowswipe_t r;
	rowswipe_reset(&r, 120, 70);
	int began;
	int32_t mn, last;
	CHECK(rs_drag(&r, 200, 300, 10, 10, 0, 20, &began, &mn, &last) == SWIPE_NONE);
	CHECK(began == 0);
	CHECK(rs_drag(&r, 200, 300, 10, 0, 10, 20, &began, &mn, &last) == SWIPE_NONE);
	CHECK(began == 0);
}

static void test_rowswipe_dx_clamped(void) {
	rowswipe_t r;
	rowswipe_reset(&r, 120, 70);
	int began;
	int32_t mn, last;
	CHECK(rs_drag(&r, 440, 300, 20, -10, 0, 40, &began, &mn, &last) == SWIPE_COMMIT);
	CHECK(mn == -120 && last == -120);
}

/* A flick commits only past 64 px: a quick 50 px brush does nothing, a quick 70 px flick acts short of the arming
 * distance. */
static void test_rowswipe_flick_needs_64px(void) {
	rowswipe_t r;
	rowswipe_reset(&r, 120, 70);
	int began;
	int32_t mn, last;
	CHECK(rs_drag(&r, 400, 300, 5, -10, 0, 5, &began, &mn, &last) == SWIPE_CANCEL);
	CHECK(began == 1);
	CHECK(rs_drag(&r, 400, 300, 7, -10, 0, 5, &began, &mn, &last) == SWIPE_COMMIT);
	CHECK(began == 1 && last == -50 && !r.armed);
}

void run_swipe_tests(void) {
	RUN(test_pulldown_commits_far);
	RUN(test_pulldown_slow_short_cancels);
	RUN(test_pulldown_flick_commits);
	RUN(test_pulldown_sideways_never_begins);
	RUN(test_pulldown_dead_band_never_begins);
	RUN(test_pullup_commits_far);
	RUN(test_pullup_slow_short_cancels);
	RUN(test_pullup_flick_commits);
	RUN(test_pullup_above_the_bar_never_begins);
	RUN(test_edgepull);
	RUN(test_edgepull_upward);
	RUN(test_edgepull_flick);
	RUN(test_rowswipe_commits_when_armed);
	RUN(test_rowswipe_disarms_going_back);
	RUN(test_rowswipe_takes_an_arc);
	RUN(test_rowswipe_sparse_readings);
	RUN(test_rowswipe_short_cancels);
	RUN(test_rowswipe_rightward_and_vertical_never_begin);
	RUN(test_rowswipe_dx_clamped);
	RUN(test_rowswipe_flick_needs_64px);
	RUN(test_swipe_right_commits);
	RUN(test_swipe_left_forward);
	RUN(test_swipe_back_disabled);
	RUN(test_swipe_short_slow_cancels);
	RUN(test_swipe_flick_commits);
	RUN(test_swipe_vertical_rejected);
	RUN(test_swipe_diagonal_rejected);
	RUN(test_swipe_leftward_rejected);
	RUN(test_swipe_outside_zone_never_begins);
	RUN(test_swipe_slanted);
	RUN(test_swipe_commit_dx);
	RUN(test_swipe_tap_is_none);
	RUN(test_swipe_dx_never_negative);
}
