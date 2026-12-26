#include "src/app/standby.h"

static void set_cfg(standby_t *s, const standby_cfg_t *c) {
	s->cfg = *c;
	if (s->cfg.standby_after_ms < SB_STANDBY_MIN_MS)
		s->cfg.standby_after_ms = SB_STANDBY_MIN_MS;
}

void standby_init(standby_t *s, const standby_cfg_t *c, uint64_t now) {
	*s = (standby_t){0};
	set_cfg(s, c);
	s->screen_on = true;
	s->activity_at = now;
	s->countdown_at = now;
	s->play = SB_PLAY_STOPPED;
	s->jack = -1;
}

void standby_start_dark(standby_t *s, uint64_t now) {
	s->screen_on = false;
	s->countdown_at = now;
}

void standby_configure(standby_t *s, const standby_cfg_t *c, uint64_t now) {
	set_cfg(s, c);
	s->countdown_at = now;
}

void standby_power_double(standby_t *s, bool on) {
	s->power_double = on;
}

/* Every suspend condition (spec "Standby"). */
static bool may_suspend(const standby_t *s) {
	return !s->screen_on && s->cfg.standby_on && s->cfg.suspend_available && !s->suspending &&
		   (s->play == SB_PLAY_STOPPED || s->play == SB_PLAY_PAUSED) && !s->cable && !s->busy &&
		   !s->power_down && s->instant_wakes < SB_INSTANT_WAKES_MAX;
}

static bool hold_pending(const standby_t *s) {
	return s->power_down && !s->hold_fired;
}

static uint64_t min_u64(uint64_t a, uint64_t b) {
	return a < b ? a : b;
}

static bool screen_timeout_enabled(const standby_t *s) {
	return s->screen_on && !s->keep_screen_on && s->cfg.screen_timeout_ms > 0;
}

uint64_t standby_deadline(const standby_t *s) {
	uint64_t d = UINT64_MAX;
	if (screen_timeout_enabled(s))
		d = min_u64(d, s->activity_at + s->cfg.screen_timeout_ms);
	if (hold_pending(s))
		d = min_u64(d, s->power_down_at + SB_HOLD_MS);
	if (s->tap == SB_TAP_OFF)
		d = min_u64(d, s->power_down_at + SB_DOUBLE_MS);
	if (may_suspend(s))
		d = min_u64(d, s->countdown_at + s->cfg.standby_after_ms);
	return d;
}

bool standby_screen_on(const standby_t *s) {
	return s->screen_on;
}

bool standby_remote_allowed(const standby_t *s, uint64_t now) {
	return !s->suspending && now >= s->remote_quiet_until;
}

static unsigned screen_on(standby_t *s, uint64_t now) {
	s->activity_at = now;
	s->instant_wakes = 0; /* standby may run again */
	if (s->screen_on)
		return 0;
	s->screen_on = true;
	unsigned low = s->low_owed ? SB_DO_LOW_TOAST : 0;
	s->low_owed = false;
	return SB_DO_SCREEN_ON | low;
}

static unsigned screen_off(standby_t *s, uint64_t now) {
	s->tap = SB_TAP_NONE;
	if (!s->screen_on)
		return 0;
	s->screen_on = false;
	s->countdown_at = now;
	return SB_DO_SCREEN_OFF;
}

/* A key press (power included): activity with the screen on, and the
 * countdown restarts. */
static void key(standby_t *s, uint64_t now) {
	if (s->screen_on)
		s->activity_at = now;
	s->countdown_at = now;
}

/* The 1 s hold; its release does nothing. */
static unsigned hold(standby_t *s, uint64_t now) {
	s->hold_fired = true;
	key(s, now);
	return SB_DO_POWER_HOLD;
}

static unsigned power_down(standby_t *s, uint64_t now, bool second) {
	bool twice = second && s->power_double && s->screen_on && s->tap != SB_TAP_NONE;
	s->tap = SB_TAP_NONE;
	if (twice) {
		/* Acted on as it goes down: its release, and holding it, do nothing. */
		s->woke = s->swallowing = false;
		s->power_down = s->hold_fired = true;
		s->power_down_at = now;
		key(s, now);
		return SB_DO_POWER_DOUBLE;
	}
	if (s->woke && now - s->woke_at < SB_SWALLOW_MS) {
		/* The press that woke the device: it and its release are dropped. */
		s->woke = false;
		s->swallowing = true;
		s->power_down = false;
		return 0;
	}
	s->woke = false;
	s->swallowing = false;
	s->power_down = true;
	s->power_down_at = now;
	s->hold_fired = false;
	key(s, now);
	return 0;
}

static unsigned power_up(standby_t *s, uint64_t now) {
	if (s->swallowing) {
		s->swallowing = false;
		s->tap = SB_TAP_ON; /* it turned the screen on: a second press may follow */
		return 0;
	}
	if (!s->power_down)
		return 0; /* its press was never seen */
	s->power_down = false;
	if (s->hold_fired)
		return 0;
	if (now - s->power_down_at >= SB_HOLD_MS)
		return hold(s, now); /* held past 1 s, its tick not yet in */
	if (!s->screen_on) {
		s->tap = SB_TAP_ON;
		return screen_on(s, now);
	}
	if (s->power_double && now - s->power_down_at < SB_DOUBLE_MS) {
		s->tap = SB_TAP_OFF;
		return 0;
	}
	return screen_off(s, now);
}

static unsigned playback(standby_t *s, uint64_t now, int value) {
	sb_play_t p = (sb_play_t)value;
	if (p == s->play)
		return 0;
	s->play = p;
	s->countdown_at = now;
	/* Anything but the pause the unplug asked for is a change: no resume. */
	if (p != SB_PLAY_PAUSED)
		s->replug_pending = false;
	return 0;
}

static unsigned jack(standby_t *s, int value) {
	int plugged = value ? 1 : 0;
	if (plugged == s->jack)
		return 0;
	bool first = s->jack < 0;
	s->jack = plugged;
	/* The first reading is the state at start, not a change: it only records. */
	if (first)
		return 0;
	if (!plugged) {
		if (s->cfg.pause_on_unplug && (s->play == SB_PLAY_PLAYING || s->play == SB_PLAY_LOADING)) {
			s->replug_pending = true;
			return SB_DO_PAUSE;
		}
		return 0;
	}
	bool resume = s->replug_pending && s->cfg.resume_on_replug;
	s->replug_pending = false;
	return resume ? SB_DO_RESUME : 0;
}

static unsigned battery(standby_t *s, int pct, bool external, bool held) {
	if (external) {
		s->low_done = s->low_owed = false;
		if (pct > SB_BATTERY_CRITICAL) {
			s->cable_level_ok = true;
			s->critical_done = false;
			return 0;
		}
		/* Unknown, held off (nothing to charge it), or not yet above it on this cable: a charger, as before. */
		if (pct < 0 || held || !s->cable_level_ok) {
			s->critical_done = false;
			return 0;
		}
		if (s->critical_done)
			return 0;
		s->critical_done = true; /* the cable cannot carry the load */
		s->low_done = true;
		return SB_DO_POWER_OFF;
	}
	s->cable_level_ok = false;
	if (pct < 0)
		return 0;
	if (pct <= SB_BATTERY_CRITICAL) {
		if (s->critical_done)
			return 0;
		s->critical_done = true;
		s->low_done = true; /* no toast for a device about to power off */
		s->low_owed = false;
		return SB_DO_POWER_OFF;
	}
	if (pct <= SB_BATTERY_LOW && !s->low_done) {
		s->low_done = true;
		s->low_owed = !s->screen_on;
		return s->low_owed ? 0 : SB_DO_LOW_TOAST;
	}
	return 0;
}

static unsigned voltage(standby_t *s, int mv, bool external, bool held, uint64_t now) {
	if (!external)
		s->cable_volt_ok = false;
	else if (mv > SB_BATTERY_CRITICAL_MV)
		s->cable_volt_ok = true;
	/* On the cable it counts only with charging on, after a reading above it on this cable (the level's rule). */
	bool counts = !external || (!held && s->cable_volt_ok);
	if (!counts || mv <= 0 || mv > SB_BATTERY_CRITICAL_MV) {
		s->volt_low = false;
		return 0;
	}
	if (!s->volt_low) {
		s->volt_low = true;
		s->volt_low_at = now;
		s->volt_low_reads = 1;
		return 0;
	}
	s->volt_low_reads++;
	if (now - s->volt_low_at < SB_BATTERY_SAG_MS || s->volt_low_reads < SB_BATTERY_SAG_READS || s->critical_done)
		return 0;
	s->critical_done = true; /* once, as the level's */
	s->low_done = true;
	s->low_owed = false;
	return SB_DO_POWER_OFF;
}

static unsigned suspended(standby_t *s, const sb_event_t *ev) {
	s->suspending = false;
	s->countdown_at = ev->now;
	if (ev->skipped) {
		/* The release was not acknowledged: the device never slept. */
		s->remote_quiet_until = 0;
		return 0;
	}
	s->remote_quiet_until = ev->now + SB_REMOTE_QUIET_MS;
	if (ev->refused || ev->slept_ms < SB_INSTANT_WAKE_MS) {
		s->instant_wakes++;
		return 0;
	}
	s->woke = true;
	s->woke_at = ev->now;
	return screen_on(s, ev->now);
}

static unsigned tick(standby_t *s, uint64_t now) {
	if (hold_pending(s) && now >= s->power_down_at + SB_HOLD_MS)
		return hold(s, now); /* the hold counts as activity: no timeout now */
	if (s->tap == SB_TAP_OFF && now >= s->power_down_at + SB_DOUBLE_MS)
		return screen_off(s, now);
	if (screen_timeout_enabled(s) && now >= s->activity_at + s->cfg.screen_timeout_ms)
		return screen_off(s, now); /* the countdown starts now: no suspend yet */
	if (may_suspend(s) && now >= s->countdown_at + s->cfg.standby_after_ms) {
		s->suspending = true;
		return SB_DO_SUSPEND;
	}
	return 0;
}

unsigned standby_handle(standby_t *s, const sb_event_t *ev) {
	switch (ev->type) {
	case SB_EV_TOUCH:
		if (s->screen_on)
			s->activity_at = ev->now;
		return 0;
	case SB_EV_KEY:
		key(s, ev->now);
		return 0;
	case SB_EV_POWER_DOWN:
		return power_down(s, ev->now, ev->flag);
	case SB_EV_POWER_UP:
		return power_up(s, ev->now);
	case SB_EV_TRANSPORT:
		s->replug_pending = false;
		return 0;
	case SB_EV_PLAYBACK:
		return playback(s, ev->now, ev->value);
	case SB_EV_CABLE:
		if (s->cable != (ev->value != 0)) {
			s->cable = ev->value != 0;
			s->countdown_at = ev->now;
		}
		return 0;
	case SB_EV_BUSY:
		if (s->busy != (ev->value != 0)) {
			s->busy = ev->value != 0;
			s->countdown_at = ev->now;
		}
		return 0;
	case SB_EV_KEEP_SCREEN_ON:
		s->keep_screen_on = ev->value != 0;
		if (!s->keep_screen_on) s->activity_at = ev->now;
		return 0;
	case SB_EV_JACK:
		return jack(s, ev->value);
	case SB_EV_BATTERY:
		return battery(s, ev->value, ev->flag, ev->held);
	case SB_EV_VOLTAGE:
		return voltage(s, ev->value, ev->flag, ev->held, ev->now);
	case SB_EV_SUSPENDED:
		return suspended(s, ev);
	case SB_EV_TICK:
		return tick(s, ev->now);
	case SB_EV_WAKE:
		s->countdown_at = ev->now;
		return screen_on(s, ev->now);
	}
	return 0;
}

bool standby_side_key_allowed(const standby_t *s, bool keys_screen_off) {
	return s->screen_on || keys_screen_off;
}
