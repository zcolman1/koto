#include "src/app/bookspeed.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#define DEFAULT_X100 100

int bookspeed_parse(const char *pref) {
	if (!pref || !*pref) return DEFAULT_X100;
	char *end;
	long v = strtol(pref, &end, 10);
	if (*end || v < BOOKSPEED_MIN || v > BOOKSPEED_MAX || v % BOOKSPEED_STEP) return DEFAULT_X100;
	return (int)v;
}

const int bookspeed_skips[BOOKSPEED_SKIPS] = {5, 10, 15, 30, 45, 60, 90};

int bookspeed_skip_s(const char *pref, bool forward) {
	for (int i = 0; pref && i < BOOKSPEED_SKIPS; i++) {
		char s[8];
		snprintf(s, sizeof s, "%d", bookspeed_skips[i]);
		if (strcmp(pref, s) == 0) return bookspeed_skips[i];
	}
	return forward ? 30 : 15;
}

int bookspeed_step(int x100, int dir) {
	int v = x100 + (dir > 0 ? BOOKSPEED_STEP : dir < 0 ? -BOOKSPEED_STEP : 0);
	return v < BOOKSPEED_MIN ? BOOKSPEED_MIN : v > BOOKSPEED_MAX ? BOOKSPEED_MAX : v;
}

void bookspeed_format(char *out, size_t cap, int x100) {
	int whole = x100 / 100, frac = x100 % 100;
	if (frac == 0) snprintf(out, cap, "%d\xC3\x97", whole);
	else if (frac % 10 == 0) snprintf(out, cap, "%d.%d\xC3\x97", whole, frac / 10);
	else snprintf(out, cap, "%d.%02d\xC3\x97", whole, frac);
}

bool bookspeed_offer(bookspeed_merge_t *m, int x100, uint64_t now_ms) {
	if (m->sent_once && now_ms - m->last_sent_ms < BOOKSPEED_MERGE_MS) {
		m->pending = x100;
		m->have_pending = true;
		return false;
	}
	m->have_pending = false;
	m->sent_once = true;
	m->last_sent_ms = now_ms;
	return true;
}

bool bookspeed_due(bookspeed_merge_t *m, uint64_t now_ms, int *x100) {
	if (!m->have_pending || now_ms - m->last_sent_ms < BOOKSPEED_MERGE_MS) return false;
	*x100 = m->pending;
	m->have_pending = false;
	m->last_sent_ms = now_ms;
	return true;
}
