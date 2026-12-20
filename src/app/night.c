#include "src/app/night.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "src/app/clock.h"
#include "src/core/prefs.h"
#include "src/ui/ui.h"

#define DEF_WARMTH UI_NIGHT_WARMTH_DEFAULT
#define DEF_FROM 1260 /* 21:00 */
#define DEF_TO 420    /* 07:00 */

static night_t g = {.warmth = DEF_WARMTH, .from_min = DEF_FROM, .to_min = DEF_TO, .last_eval = -1};
static bool g_eff; /* the state the display has */

static bool in_window(int from, int to, int m) {
	if (from == to) return false; /* never */
	return from < to ? m >= from && m < to : m >= from || m < to;
}

/* The edge e was passed going from last (exclusive) to now (inclusive), midnight wrapping. */
static bool crossed(int e, int last, int now) {
	int de = (e - last + 1440) % 1440, dn = (now - last + 1440) % 1440;
	return de != 0 && de <= dn;
}

bool night_effective(night_t *n, int minute_of_day, bool clock_set) {
	bool by_schedule = n->schedule && clock_set && n->from_min != n->to_min;
	if (by_schedule && n->override_set && n->last_eval >= 0 &&
		(crossed(n->from_min, n->last_eval, minute_of_day) || crossed(n->to_min, n->last_eval, minute_of_day)))
		n->override_set = false;
	n->last_eval = minute_of_day;
	if (!by_schedule) return n->on;
	return n->override_set ? n->override_on : in_window(n->from_min, n->to_min, minute_of_day);
}

/* "HH:MM" to minutes; anything else is def. */
static int parse_hm(const char *s, int def) {
	int h, m, len = 0;
	if (sscanf(s, "%d:%d%n", &h, &m, &len) != 2 || len != 5 || s[2] != ':' || h < 0 || h > 23 || m < 0 || m > 59)
		return def;
	return h * 60 + m;
}

static void save_hm(const char *key, int minutes) {
	char v[16];
	snprintf(v, sizeof v, "%02d:%02d", minutes / 60, minutes % 60);
	prefs_set(key, v);
}

static bool clock_is_set(void) {
	return strcmp(prefs_get("setup.done", ""), "1") == 0; /* Setup sets the clock; the status bar shows it from then */
}

static int now_minute(void) {
	time_t t = clock_now();
	struct tm lt;
	return localtime_r(&t, &lt) ? lt.tm_hour * 60 + lt.tm_min : 0;
}

/* True when the effective state changed. */
static bool evaluate(int minute) {
	bool was = g_eff;
	g_eff = night_effective(&g, minute, clock_is_set());
	return g_eff != was;
}

night_t night_state(void) {
	return g;
}

void night_init(void) {
	const char *w = prefs_get("night.warmth", NULL);
	g = (night_t){.last_eval = -1}; /* the override is never restored: the schedule decides */
	g.on = strcmp(prefs_get("night.on", "0"), "1") == 0;
	g.schedule = strcmp(prefs_get("night.schedule", "0"), "1") == 0;
	g.warmth = DEF_WARMTH;
	if (w && (w[0] == '-' || (w[0] >= '0' && w[0] <= '9'))) {
		int v = atoi(w);
		g.warmth = v < 1 ? 1 : v > 100 ? 100 : v;
	}
	g.from_min = parse_hm(prefs_get("night.from", ""), DEF_FROM);
	g.to_min = parse_hm(prefs_get("night.to", ""), DEF_TO);
	g_eff = false;
	evaluate(now_minute());
}

void night_minute(int minute_of_day) {
	if (evaluate(minute_of_day)) ui_night_changed();
}

bool night_now(void) {
	night_t copy = g;
	return night_effective(&copy, now_minute(), clock_is_set());
}

/* ---- the UI's actions ---- */

void night_get(ui_night_t *out) {
	bool by_schedule = g.schedule && clock_is_set() && g.from_min != g.to_min;
	*out = (ui_night_t){.on = g_eff,
						.schedule = g.schedule,
						.scheduled_now = by_schedule && !g.override_set,
						.clock_set = clock_is_set(),
						.warmth = g.warmth,
						.from_min = g.from_min,
						.to_min = g.to_min};
}

void night_set_on(bool on) {
	if (g.schedule && clock_is_set() && g.from_min != g.to_min) {
		g.override_set = true; /* held until the next schedule edge; not saved */
		g.override_on = on;
	} else {
		g.on = on;
		g.override_set = false;
		prefs_set("night.on", on ? "1" : "0");
	}
	if (evaluate(now_minute())) ui_night_changed();
}

void night_set_warmth(int warmth, bool save) {
	warmth = warmth < 1 ? 1 : warmth > 100 ? 100 : warmth;
	bool changed = warmth != g.warmth;
	g.warmth = warmth;
	if (save) {
		char v[8];
		snprintf(v, sizeof v, "%d", warmth);
		prefs_set("night.warmth", v);
	}
	bool eff = evaluate(now_minute());
	if ((changed && g_eff) || eff) ui_night_changed();
}

void night_set_schedule(bool on, int from_min, int to_min) {
	g.schedule = on;
	g.from_min = from_min < 0 || from_min > 1439 ? DEF_FROM : from_min;
	g.to_min = to_min < 0 || to_min > 1439 ? DEF_TO : to_min;
	g.override_set = false; /* a new schedule decides afresh */
	prefs_set("night.schedule", on ? "1" : "0");
	save_hm("night.from", g.from_min);
	save_hm("night.to", g.to_min);
	if (evaluate(now_minute())) ui_night_changed();
}
