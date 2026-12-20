#include "src/app/listen.h"

#include <time.h>

#define LISTEN_DUE_MS 60000

static uint64_t running(const listen_t *l, uint64_t mono_ms) {
	if (!l->playing || mono_ms < l->since_ms) return 0;
	return mono_ms - l->since_ms;
}

static void credit(listen_t *l, uint64_t mono_ms) {
	uint64_t ms = running(l, mono_ms);
	if (!ms) return;
	if (!l->pending_ms) l->pending_kind = l->kind;
	l->pending_ms += ms;
}

void listen_state(listen_t *l, bool playing, listen_kind_t kind, uint64_t mono_ms) {
	credit(l, mono_ms);
	l->playing = playing;
	l->kind = kind;
	l->since_ms = mono_ms;
}

bool listen_due(const listen_t *l, uint64_t mono_ms) {
	return l->pending_ms + running(l, mono_ms) >= LISTEN_DUE_MS;
}

uint64_t listen_take(listen_t *l, uint64_t mono_ms, listen_kind_t *kind) {
	credit(l, mono_ms);
	l->since_ms = mono_ms;
	uint64_t ms = l->pending_ms;
	l->pending_ms = 0;
	if (kind) *kind = l->pending_kind;
	return ms;
}

static void local_day(int64_t t, int back_days, int to_first, char out[11]) {
	time_t tt = (time_t)t;
	struct tm tm;
	out[0] = 0;
	if (!localtime_r(&tt, &tm)) return;
	if (to_first) tm.tm_mday = 1;
	tm.tm_mday -= back_days;
	tm.tm_isdst = -1;
	mktime(&tm); /* normalises the date */
	if (!strftime(out, 11, "%Y-%m-%d", &tm)) out[0] = 0;
}

void listen_day(int64_t t, char out[11]) {
	local_day(t, 0, 0, out);
}

void listen_tomorrow(int64_t t, char out[11]) {
	local_day(t, -1, 0, out);
}

void listen_week_start(int64_t now, char out[11]) {
	time_t tt = (time_t)now;
	struct tm tm;
	int back = 0;
	if (localtime_r(&tt, &tm)) back = (tm.tm_wday + 6) % 7; /* Monday is 0 */
	local_day(now, back, 0, out);
}

void listen_month_start(int64_t now, char out[11]) {
	local_day(now, 0, 1, out);
}
