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
		char d[32];
		fmt_duration(d, sizeof d, total > done ? total - done : 0);
		/* TR: %s is a time such as "3:12:05"; the time left in a book. */
		snprintf(t, sizeof t, tr("%s left"), d);
	} else fmt_duration(t, sizeof t, total);
	snprintf(out, cap, "%s", t);
}

void bookprog_line(char *out, size_t cap, const char *author, uint64_t done, uint64_t total, const userdata_book_t *saved) {
	char t[128];
	bookprog_time(t, sizeof t, done, total, saved);
	if (author && *author) snprintf(out, cap, "%s \xc2\xb7 %s", author, t);
	else snprintf(out, cap, "%s", t);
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
	uint64_t min = ((total > done ? total - done : 0) + 30000) / 60000;
	if (min < 1) min = 1;
	if (min >= 60) /* TR: time left in a book, hours then minutes: "3 h 12 min left". */
		snprintf(out, cap, tr("%1$llu h %2$llu min left"), (unsigned long long)(min / 60), (unsigned long long)(min % 60));
	else snprintf(out, cap, tr("%llu min left"), (unsigned long long)min);
}
