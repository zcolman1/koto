/* The sleep timer's glue (sleep.h). It ticks on a 1 s LVGL timer while it
 * runs (every 100 ms while it fades), and on each of the player's events. Between position events (5 s
 * apart with the screen off) the place is followed from the clock while
 * playing: a book's by book.c (at its speed), the queue's here (at 1x).
 *
 * Once the fade has begun (fade_ms under SLEEP_FADE_MS) each tick sets it to
 * fade_ms / SLEEP_FADE_MS of the way back up (player_set_fade: on the DAC
 * 0.5 dB steps of attenuation, about one a tick, so it is smooth; the
 * Bluetooth device's level; the person's level and the saved state keep
 * theirs); every way out of a
 * fade (the timer off or set again, a move off the end, a seek back before
 * it, an extend, the fire) puts the user's level back. After the fire's pause
 * it is put back once the engine has stopped playing and ambient is off
 * (ambient_off_now: its EV_AMBIENT off comes once what the output held of it
 * is dropped), so no buffered audio comes out loud. On Bluetooth nothing
 * queued is dropped (output_bt.c): the ring, bluealsa and the headset play
 * it out after the pause, so the level comes back SLEEP_BT_TAIL_MS later, or
 * at once should playback start again first.
 *
 * The end of the queue: within SLEEP_LAST_MS of the end's last sample (and
 * playing), a one-shot timer fires at the exact ms left, so the pause lands
 * at the end rather than up to a second after it, into the queue's top again.
 * Under repeat off nothing fires: the engine's own queue end stops it
 * (sleep_ended), and turns ambient off as a fire does, the level back after.
 * An end with ambient on and no music playing is not taken (sleep_choose).
 *
 * No standby change: the timer only acts while something plays (music, or
 * ambient alone), which already holds standby off; a timer that fires while
 * paused turns ambient off and does nothing more (a book's next play rewinds).
 *
 * R1_SLEEP_MINUTE_MS (host checks): the length of a timer minute, read once. */

#include "src/app/sleep.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "lvgl.h"
#include "src/app/ambient.h"
#include "src/app/book.h"
#include "src/app/player.h"
#include "src/app/recapsound.h"
#include "src/app/sleeptimer.h"
#include "src/core/lang.h"
#include "src/engine/playqueue.h"

#define SLEEP_TICK_MS 1000
#define SLEEP_FADE_TICK_MS 100 /* while it fades */
#define SLEEP_LAST_MS 2000    /* the end of the queue this near: the one-shot timer at its exact ms */
#define SLEEP_MOVED_MS 3000   /* a track change this soon after the person's move is theirs */
#define SLEEP_REWIND_MS 15000 /* a book's next play after the timer fired goes back this much */
#define UI_MINUTE_MS 60000    /* the minutes the UI shows (ui_sleep_changed) */
/* After the fire's pause on Bluetooth, the level waits this long: what was queued still plays (the
 * output's 500 ms ring, bluealsa's buffer and the headset's latency, 150-300 ms). */
#define SLEEP_BT_TAIL_MS 2000

static struct {
	sleeptimer_t t;
	lv_timer_t *tick;     /* while a timer runs or a fire is retried */
	uint32_t tick_ms;     /* its period */
	lv_timer_t *at_end;   /* the one-shot at the queue's end */
	bool faded;           /* the hardware volume is below the user's */
	int fade_at;          /* faded: the permille last set (player_set_fade) */
	bool restore_pending; /* fired: the volume goes back once playback stops */
	lv_timer_t *restore_timer; /* Bluetooth: the volume goes back when it is due (SLEEP_BT_TAIL_MS) */
	bool fire_retry;      /* fired, but the pause was refused: tried again each tick */
	bool moved;           /* sleep_moved, at moved_at */
	uint64_t moved_at;
	uint64_t shown_min;   /* a minutes timer's minutes left as last told (ui_sleep_changed) */
	/* The queue's place last read, when, and whether it was playing. */
	size_t place_track;
	uint64_t place_ms, place_at;
	bool place_playing;
} s;

static uint64_t mono_ms(void) {
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u;
}

static uint64_t minute_ms(void) {
	static uint64_t ms;
	if (!ms) {
		const char *env = getenv("R1_SLEEP_MINUTE_MS");
		long v = env ? strtol(env, NULL, 10) : 0;
		ms = v > 0 ? (uint64_t)v : 60000;
	}
	return ms;
}

/* ---- the queue's place ------------------------------------------------------ */

static void place_take(const player_play_t *p, uint64_t now) {
	s.place_track = p->track;
	s.place_ms = p->ms;
	s.place_at = now;
	s.place_playing = player_playing();
}

/* Reads the place afresh (an event just moved it). */
static void place_reset(void) {
	player_play_t p;
	player_queue_play(&p);
	place_take(&p, mono_ms());
}

/* The queue's play now, for sleep_queue_tick: the place carried on by the
 * clock while playing when no event has moved it since it was last read. */
static sleep_queue_t queue_now(void) {
	player_play_t p;
	player_queue_play(&p);
	uint64_t now = mono_ms(), ms = p.ms;
	if (p.track == s.place_track && p.ms == s.place_ms && s.place_playing) ms += now - s.place_at;
	else place_take(&p, now);
	sleep_queue_t q = {.pos = p.pos, .n = p.n, .track = p.track, .repeat = p.repeat, .left_ms = UINT64_MAX, .ms = p.ms};
	if (p.pos < p.n && p.len_ms) q.left_ms = p.len_ms > ms ? p.len_ms - ms : 0;
	q.moved = s.moved && now - s.moved_at < SLEEP_MOVED_MS;
	return q;
}

/* ---- the volume ------------------------------------------------------------- */

static void fade_to(int permille) {
	if (!player_set_fade(permille)) fprintf(stderr, "koto: sleep: cannot set the hardware volume\n");
	s.fade_at = permille;
}

static void timers_sync(void);

/* The fade where the timer has it, once it has begun; logged every tenth of the way. */
static void fade_follow(void) {
	if (s.t.kind == SLEEP_OFF || s.t.fade_ms >= SLEEP_FADE_MS) return;
	int p = (int)(s.t.fade_ms * 1000 / SLEEP_FADE_MS);
	if (s.faded && p == s.fade_at) return;
	bool tell = !s.faded || p / 100 != s.fade_at / 100;
	s.faded = true;
	fade_to(p);
	timers_sync();
	if (tell) {
		printf("sleep: fade %d\n", p);
		fflush(stdout);
	}
}

/* The user's level back, after a fade. */
static void unfade(void) {
	s.restore_pending = false;
	if (s.restore_timer) lv_timer_delete(s.restore_timer);
	s.restore_timer = NULL;
	if (!s.faded) return;
	s.faded = false;
	fade_to(1000);
	timers_sync();
	printf("sleep: volume %d\n", player_user_level());
	fflush(stdout);
}

/* ---- the timers --------------------------------------------------------------- */

static void tick_due(lv_timer_t *t);
static void at_end_due(lv_timer_t *t);

static void at_end_stop(void) {
	if (!s.at_end) return;
	lv_timer_delete(s.at_end);
	s.at_end = NULL;
}

/* The tick runs while a timer does (or a fire is retried), each 1 s, or
 * 100 ms while it fades; the one-shot only with a timer at the queue's end. */
static void timers_sync(void) {
	bool run = s.t.kind != SLEEP_OFF || s.fire_retry;
	uint32_t period = s.faded && s.t.kind != SLEEP_OFF ? SLEEP_FADE_TICK_MS : SLEEP_TICK_MS;
	if (run && !s.tick) {
		s.tick = lv_timer_create(tick_due, period, NULL);
		s.tick_ms = period;
	} else if (!run && s.tick) {
		lv_timer_delete(s.tick);
		s.tick = NULL;
	} else if (s.tick && s.tick_ms != period) {
		lv_timer_set_period(s.tick, period);
		s.tick_ms = period;
	}
	if (s.t.kind != SLEEP_END_OF_QUEUE) at_end_stop();
}

/* The one-shot at the end's exact ms: while the end of a repeating queue
 * plays within SLEEP_LAST_MS of its end; gone otherwise. */
static void at_end_sync(const sleep_queue_t *q) {
	bool end = s.t.kind == SLEEP_END_OF_QUEUE && q->pos < q->n &&
			   q->pos == sleep_queue_end(q->pos, q->n, q->repeat) && q->repeat != REPEAT_OFF &&
			   q->left_ms <= SLEEP_LAST_MS && player_playing();
	if (!end) {
		at_end_stop();
		return;
	}
	uint32_t ms = q->left_ms ? (uint32_t)q->left_ms : 1;
	if (s.at_end) {
		lv_timer_set_period(s.at_end, ms);
		lv_timer_reset(s.at_end);
	} else {
		s.at_end = lv_timer_create(at_end_due, ms, NULL);
		if (s.at_end) lv_timer_set_repeat_count(s.at_end, 1);
	}
}

static void stop(void) {
	sleep_off(&s.t);
	s.fire_retry = false;
	unfade();
	timers_sync();
}

/* Ambient off, the pause, and a book's next play's rewind. Either refused (the
 * engine busy): tried again at the next tick, still faded. Now Playing and
 * the UI hear of it once: at the first try (the timer went off) and when a
 * retry gets through, not at each refused retry. */
static void fire(void) {
	printf("sleep: fired\n");
	fflush(stdout);
	bool retrying = s.fire_retry;
	s.fire_retry = false;
	ambient_off_now();
	recapsound_off_now(); /* the recap's snippet, and the stories' close does not resume the music */
	if (player_pause_for_sleep()) {
		if (book_active()) player_rewind_next(SLEEP_REWIND_MS);
		s.restore_pending = true;
	} else if (!player_playing()) {
		if (book_active()) player_rewind_next(SLEEP_REWIND_MS);
		if (ambient_playing()) s.restore_pending = true; /* its off's drop still to come */
		else unfade();
	} else {
		s.fire_retry = true;
	}
	if (ambient_on()) s.fire_retry = true; /* its off was refused too: the engine busy */
	timers_sync();
	if (retrying && s.fire_retry) return;
	player_refresh();
	ui_sleep_changed();
}

/* A minutes timer's minutes left, rounded up (0 for the other kinds). */
static uint64_t minutes_left(void) {
	return (sleep_left_ms(&s.t, mono_ms()) + UI_MINUTE_MS - 1) / UI_MINUTE_MS;
}

/* A minutes timer's minutes left told when they change. */
static void minutes_tell(void) {
	if (s.t.kind != SLEEP_MINUTES) return;
	uint64_t min = minutes_left();
	if (min == s.shown_min) return;
	s.shown_min = min;
	ui_sleep_changed();
}

/* at_end: the one-shot's call: the end, if it still plays (and the person
 * has not just moved the place), is reached. */
static void run(bool at_end) {
	if (s.fire_retry) {
		fire();
		return;
	}
	if (s.t.kind == SLEEP_OFF) return;
	sleep_action_t a;
	if (s.t.kind == SLEEP_END_OF_CHAPTER) {
		size_t i = 0;
		uint64_t left = UINT64_MAX;
		book_sleep_place(&i, &left); /* false (no chapters): chapter 0, its left not known */
		if (s.faded && (i < s.t.chapter || (i == s.t.chapter && left > SLEEP_FADE_MS))) {
			/* A seek back out of the fade: armed again, at the user's level. */
			sleep_chapter_moved(&s.t, s.t.chapter);
			unfade();
		}
		a = sleep_tick(&s.t, mono_ms(), i, left);
	} else {
		sleep_queue_t q = queue_now();
		if (at_end && !q.moved && q.pos < q.n && q.pos == sleep_queue_end(q.pos, q.n, q.repeat)) q.left_ms = 0;
		a = sleep_queue_tick(&s.t, mono_ms(), &q);
		at_end_sync(&q);
	}
	switch (a) {
	case SLEEP_REARMED: unfade(); break;
	case SLEEP_FIRE: fire(); break;
	case SLEEP_FADE_STEP:
	case SLEEP_NONE: break;
	}
	fade_follow();
	minutes_tell();
}

static void tick_due(lv_timer_t *t) {
	(void)t;
	run(false);
}

static void at_end_due(lv_timer_t *t) {
	(void)t;
	s.at_end = NULL; /* a repeat_count of 1 deletes the timer after this */
	run(true);
}

/* ---- player.c's calls ------------------------------------------------------- */

static void restore_due(lv_timer_t *t) {
	(void)t;
	s.restore_timer = NULL; /* a repeat count of 1: LVGL deletes it after this */
	unfade();
}

/* Playback has stopped after the fire: the user's level back, at once on the DAC (the pause's drop
 * muted what it held), after the queued tail on Bluetooth. */
static void restore_after_stop(void) {
	if (!player_on_bt()) {
		unfade();
		return;
	}
	if (s.restore_timer) return;
	s.restore_timer = lv_timer_create(restore_due, SLEEP_BT_TAIL_MS, NULL);
	if (s.restore_timer) lv_timer_set_repeat_count(s.restore_timer, 1);
	else unfade();
}

void sleep_event(void) {
	if (s.restore_pending && !player_playing() && !ambient_playing()) restore_after_stop();
	else if (s.restore_timer && (player_playing() || ambient_playing())) unfade(); /* playing again: the level now */
	place_reset();
	run(false);
}

void sleep_ended(void) {
	if (s.t.kind == SLEEP_OFF && !s.fire_retry) return;
	/* A minutes timer runs on over music, and over ambient after a book: it fires at its time. */
	if (s.t.kind == SLEEP_MINUTES && (!book_active() || ambient_on())) return;
	recapsound_off_now(); /* the timer ends here: the recap's snippet with it, and no resume at the stories' close */
	if (ambient_playing()) { /* it would play on at the user's level, with no timer: it ends with the timer */
		sleep_off(&s.t);
		ambient_off_now();
		s.fire_retry = ambient_on(); /* the off refused: the engine busy */
		s.restore_pending = true;
		timers_sync();
	} else {
		stop();
	}
	player_refresh();
	ui_sleep_changed();
}

void sleep_moved(void) {
	s.moved = true;
	s.moved_at = mono_ms();
}

bool sleep_key(key_action_t a) {
	if (a == KEY_ACT_POWER || a == KEY_ACT_NONE) return false;
	if (!sleep_extend(&s.t, mono_ms())) return false;
	printf("sleep: extended, %llu ms left\n", (unsigned long long)sleep_left_ms(&s.t, mono_ms()));
	fflush(stdout);
	unfade();
	minutes_tell();
	/* TR: a toast when a side key, pressed in the sleep timer's last minute, adds 15 minutes to it. */
	ui_toast(tr("Sleep timer: 15 more minutes"));
	return true;
}

void sleep_shutdown(void) {
	stop();
}

/* ---- book.c's calls --------------------------------------------------------- */

void sleep_book_left(void) {
	if (s.t.kind != SLEEP_END_OF_CHAPTER && !s.fire_retry) return;
	stop(); /* a fire still retried too: it must not pause what plays next */
	ui_sleep_changed();
}

void sleep_book_moved(size_t chapter) {
	sleep_moved();
	if (s.t.kind == SLEEP_END_OF_CHAPTER && chapter != s.t.chapter) {
		sleep_chapter_moved(&s.t, chapter);
		unfade();
	}
	run(false);
}

void sleep_book_renumbered(size_t chapter) {
	if (s.t.kind == SLEEP_END_OF_CHAPTER) s.t.chapter = chapter;
}

bool sleep_on(void) {
	return s.t.kind != SLEEP_OFF;
}

/* ---- the UI's actions ------------------------------------------------------- */

/* What sleep_choose -1 sets: the end of the chapter for a book with its
 * chapter list, else the end of the queue (music, or a book without one). */
static sleep_kind_t end_kind(void) {
	return book_chapter_count() ? SLEEP_END_OF_CHAPTER : SLEEP_END_OF_QUEUE;
}

/* The timer was set or put off: logged, shown, and it runs from here. */
static void was_set(int choice) {
	printf("sleep: %d\n", s.t.kind == SLEEP_OFF ? 0 : choice);
	fflush(stdout);
	s.shown_min = minutes_left();
	timers_sync();
	player_refresh();
	ui_sleep_changed();
	run(false); /* a fade due already starts now */
}

void sleep_choose(int choice) {
	/* The end of what is queued, with ambient on and nothing playing, never comes: ambient would play all night behind
	 * a timer shown as set. Refused, and any timer stays as it was. */
	if (choice == -1 && ambient_on() && !player_playing_soon()) {
		printf("sleep: refused: no music playing\n");
		fflush(stdout);
		ui_toast(tr("Needs music playing"));
		return;
	}
	unfade();
	s.fire_retry = false;
	size_t chapter;
	uint64_t left;
	player_play_t p;
	player_queue_play(&p);
	if (choice == 15 || choice == 30 || choice == 45 || choice == 60) {
		sleep_set_minutes(&s.t, choice, mono_ms(), minute_ms());
	} else if (choice == -1 && end_kind() == SLEEP_END_OF_CHAPTER && book_sleep_place(&chapter, &left)) {
		sleep_set_chapter_end(&s.t, chapter);
	} else if (choice == -1 && p.n) {
		sleep_set_queue_end(&s.t);
	} else {
		sleep_off(&s.t);
	}
	was_set(choice);
}

int sleep_step(void) {
	int minutes = sleep_step_minutes(s.t.kind == SLEEP_MINUTES ? sleep_left_ms(&s.t, mono_ms()) : 0, minute_ms());
	unfade();
	s.fire_retry = false;
	if (minutes) sleep_set_minutes(&s.t, minutes, mono_ms(), minute_ms());
	else sleep_off(&s.t);
	was_set(minutes);
	return minutes;
}

void sleep_state(ui_sleep_t *out) {
	memset(out, 0, sizeof *out);
	out->kind = (int)s.t.kind;
	out->end_kind = (int)end_kind();
	out->chapter = s.t.chapter;
	if (s.t.kind == SLEEP_MINUTES) {
		out->left_ms = sleep_left_ms(&s.t, mono_ms());
	} else if (s.t.kind == SLEEP_END_OF_CHAPTER) {
		size_t i;
		uint64_t left;
		if (book_sleep_place(&i, &left)) out->left_ms = left == UINT64_MAX ? 0 : left;
	} else if (s.t.kind == SLEEP_END_OF_QUEUE) {
		sleep_queue_t q = queue_now();
		if (q.pos < q.n && q.pos == sleep_queue_end(q.pos, q.n, q.repeat) && q.left_ms != UINT64_MAX)
			out->left_ms = q.left_ms;
	}
}
