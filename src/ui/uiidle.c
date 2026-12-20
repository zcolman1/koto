#include "src/ui/uiidle.h"

#include "lvgl.h"
#include "src/ui/touch.h"

#define POLL_MS 50
#define JOBS 8

typedef struct {
	uiidle_fn fn;
	void *ud;
	uint32_t quiet_ms, max_ms, asked;
} job_t;

static struct {
	job_t job[JOBS];
	int n;
	lv_timer_t *timer;
	uint32_t busy_at; /* the last poll that saw an animation running (or the timer's start) */
} idle;

static int find(uiidle_fn fn, void *ud) {
	for (int i = 0; i < idle.n; i++)
		if (idle.job[i].fn == fn && idle.job[i].ud == ud) return i;
	return -1;
}

static void drop(int i) {
	idle.job[i] = idle.job[--idle.n];
	if (idle.n == 0 && idle.timer) {
		lv_timer_delete(idle.timer);
		idle.timer = NULL;
	}
}

/* How long the UI has been still, as far as the polls saw: an animation shorter than a poll may be missed, a finger
 * never is (touch_still_ms). */
static uint32_t still_ms(void) {
	if (lv_anim_count_running() > 0) idle.busy_at = lv_tick_get();
	uint32_t anims = lv_tick_elaps(idle.busy_at), touch = touch_still_ms();
	return anims < touch ? anims : touch;
}

static void poll(lv_timer_t *t) {
	(void)t;
	uint32_t still = still_ms();
	for (int i = 0; i < idle.n; i++) {
		job_t j = idle.job[i];
		uint32_t waited = lv_tick_elaps(j.asked);
		/* The spell counts from the ask too: what asked (a track coming in) is still landing in this frame. */
		bool quiet = still >= j.quiet_ms && waited >= j.quiet_ms;
		if (!quiet && !(j.max_ms && waited >= j.max_ms)) continue;
		drop(i); /* first: the job may ask again */
		j.fn(j.ud);
		return; /* one per turn */
	}
}

void uiidle_when_still(uiidle_fn fn, void *ud, uint32_t quiet_ms, uint32_t max_ms) {
	if (!fn || find(fn, ud) >= 0) return;
	if (idle.n == JOBS) { /* never expected: the work is done now rather than lost */
		fn(ud);
		return;
	}
	if (!idle.timer) {
		idle.timer = lv_timer_create(poll, POLL_MS, NULL);
		if (!idle.timer) {
			fn(ud);
			return;
		}
		idle.busy_at = lv_tick_get(); /* not watched until now: still from here */
	}
	idle.job[idle.n++] = (job_t){.fn = fn, .ud = ud, .quiet_ms = quiet_ms, .max_ms = max_ms, .asked = lv_tick_get()};
}

void uiidle_cancel(uiidle_fn fn, void *ud) {
	int i = find(fn, ud);
	if (i >= 0) drop(i);
}

bool uiidle_pending(uiidle_fn fn, void *ud) {
	return find(fn, ud) >= 0;
}
