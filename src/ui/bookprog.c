#include "src/ui/bookprog.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "src/core/lang.h"
#include "src/ui/fmt.h"

void bookprog_compute(const uint64_t *dur, const char *const *rel, size_t n, const userdata_book_t *saved, uint64_t *done,
		uint64_t *total) {
	uint64_t sum = 0, before = 0;
	bool found = false;
	for (size_t i = 0; i < n; i++) {
		if (saved && !found && rel[i] && strcmp(rel[i], saved->file) == 0) {
			found = true;
			before = sum + (saved->pos_ms < dur[i] ? saved->pos_ms : dur[i]);
		}
		sum += dur[i];
	}
	*total = sum;
	*done = !saved ? 0 : saved->finished ? sum : found ? before : 0;
}

void bookprog_finished(char *out, size_t cap, int64_t at, int64_t now) {
	time_t a = (time_t)at, n = (time_t)now;
	struct tm ta, tn;
	if (!localtime_r(&a, &ta) || !localtime_r(&n, &tn)) {
		snprintf(out, cap, "%s", tr("Finished"));
		return;
	}
	/* TR: day, short month: "Finished 10 Nov". */
	if (ta.tm_year == tn.tm_year) snprintf(out, cap, tr("Finished %1$d %2$s"), ta.tm_mday, lang_month_in_date(ta.tm_mon, true));
	/* TR: day, short month, year: "Finished 10 Nov 2025". */
	else snprintf(out, cap, tr("Finished %1$d %2$s %3$d"), ta.tm_mday, lang_month_in_date(ta.tm_mon, true), ta.tm_year + 1900);
}

int64_t bookprog_year_start(int64_t now) {
	time_t n = (time_t)now;
	struct tm t;
	if (!localtime_r(&n, &t)) return 0;
	t.tm_mon = 0;
	t.tm_mday = 1;
	t.tm_hour = t.tm_min = t.tm_sec = 0;
	t.tm_isdst = -1;
	return (int64_t)mktime(&t);
}

void bookprog_time(char *out, size_t cap, uint64_t done, uint64_t total, const userdata_book_t *saved) {
	char t[96];
	if (saved && saved->finished) bookprog_finished(t, sizeof t, saved->played_at, (int64_t)time(NULL));
	else if (saved && done > 0) {
		bookprog_left_short(t, sizeof t, done, total, false);
	} else fmt_minutes(t, sizeof t, total);
	snprintf(out, cap, "%s", t);
}

void bookprog_line(char *out, size_t cap, const char *author, uint64_t done, uint64_t total, const userdata_book_t *saved) {
	char t[128];
	bookprog_time(t, sizeof t, done, total, saved);
	bool both = author && *author && t[0];
	snprintf(out, cap, "%s%s%s", author ? author : "", both ? " \xc2\xb7 " : "", t);
}

void bookprog_left_short(char *out, size_t cap, uint64_t done, uint64_t total, bool finished) {
	if (finished) {
		snprintf(out, cap, "%s", tr("Finished"));
		return;
	}
	if (total == 0) {
		snprintf(out, cap, "%s", "");
		return;
	}
	fmt_left(out, cap, total > done ? total - done : 1);
}
