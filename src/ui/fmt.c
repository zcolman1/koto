#include "src/ui/fmt.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "src/core/lang.h"
#include "src/core/utf8.h"

#define SEP " \xc2\xb7 " /* U+00B7 middle dot */

void fmt_duration(char *out, size_t cap, uint64_t ms) {
	if (!cap) return;
	unsigned long long s = ms / 1000, h = s / 3600, m = s / 60 % 60;
	if (h)
		snprintf(out, cap, "%llu:%02llu:%02llu", h, m, s % 60);
	else
		snprintf(out, cap, "%llu:%02llu", m, s % 60);
}

void fmt_listen(char *out, size_t cap, uint64_t ms) {
	if (!cap) return;
	unsigned long long m = ms / 60000, h = m / 60;
	if (!ms) {
		snprintf(out, cap, "%s", tr("None"));
		return;
	}
	if (!m) m = 1;
	/* TR: minutes only, "12 min". */
	if (!h) snprintf(out, cap, tr("%llu min"), m);
	/* TR: hours then minutes, "1 h 5 min". */
	else if (m % 60) snprintf(out, cap, tr("%1$llu h %2$llu min"), h, m % 60);
	/* TR: whole hours, "2 h". */
	else snprintf(out, cap, tr("%llu h"), h);
}

void fmt_minutes(char *out, size_t cap, uint64_t ms) {
	if (ms == 0) {
		snprintf(out, cap, "%s", "");
		return;
	}
	unsigned long long min = (ms + 30000) / 60000;
	if (min < 1) min = 1;
	/* TR: minutes only, "12 min". */
	if (min < 60) snprintf(out, cap, tr("%llu min"), min);
	/* TR: whole hours, "2 h". */
	else if (min % 60 == 0) snprintf(out, cap, tr("%llu h"), min / 60);
	/* TR: hours then minutes, "1 h 5 min". */
	else snprintf(out, cap, tr("%1$llu h %2$llu min"), min / 60, min % 60);
}

void fmt_left(char *out, size_t cap, uint64_t ms) {
	char t[96];
	fmt_minutes(t, sizeof t, ms);
	/* TR: %s is a time such as "12 min" or "1 h 5 min": "12 min left". */
	if (t[0]) snprintf(out, cap, tr("%s left"), t);
	else snprintf(out, cap, "%s", "");
}

static void append(char *out, size_t cap, const char *fmt, ...) __attribute__((format(printf, 3, 4)));

static void append(char *out, size_t cap, const char *fmt, ...) {
	size_t len = strlen(out);
	if (len + 1 >= cap) return;
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(out + len, cap - len, fmt, ap);
	va_end(ap);
	utf8_cut_end(out + len); /* cut between characters */
}

void fmt_album_line(char *out, size_t cap, const lib_album_t *a) {
	if (!cap) return;
	char t[96];
	fmt_tracks(t, sizeof t, a->tracks);
	out[0] = 0;
	char shown[128];
	append(out, cap, "%s", fmt_shown_name(a->artist, shown, sizeof shown));
	if (a->year) append(out, cap, SEP "%d", a->year);
	append(out, cap, SEP "%s", t);
}

void fmt_group_line(char *out, size_t cap, const lib_album_t *a) {
	if (!cap) return;
	char t[96];
	fmt_tracks(t, sizeof t, a->tracks);
	out[0] = 0;
	if (a->year) append(out, cap, "%d" SEP, a->year);
	append(out, cap, "%s", t);
}

void fmt_album_meta(char *out, size_t cap, const lib_album_t *a) {
	if (!cap) return;
	char t[96], d[24];
	fmt_tracks(t, sizeof t, a->tracks);
	fmt_duration(d, sizeof d, a->duration_ms);
	out[0] = 0;
	if (a->year) append(out, cap, "%d" SEP, a->year);
	append(out, cap, "%s" SEP "%s", t, d);
	if (a->format[0]) append(out, cap, "\n%s", a->format);
}

void fmt_count(char *out, size_t cap, size_t n) {
	if (!cap) return;
	char d[24];
	int len = snprintf(d, sizeof d, "%zu", n);
	size_t o = 0;
	for (int i = 0; i < len && o + 1 < cap; i++) {
		if (i > 0 && (len - i) % 3 == 0) {
			out[o++] = ',';
			if (o + 1 >= cap) break;
		}
		out[o++] = d[i];
	}
	out[o] = 0;
}

void fmt_tracks(char *out, size_t cap, size_t n) {
	char d[24];
	fmt_count(d, sizeof d, n);
	/* TR: %s is a count, "1,204" */
	snprintf(out, cap, trn("%s track", "%s tracks", (long)n), d);
}

void fmt_albums(char *out, size_t cap, size_t n) {
	char d[24];
	fmt_count(d, sizeof d, n);
	/* TR: %s is a count, "1,204" */
	snprintf(out, cap, trn("%s album", "%s albums", (long)n), d);
}

void fmt_songs(char *out, size_t cap, size_t n) {
	char d[24];
	fmt_count(d, sizeof d, n);
	/* TR: %s is a count, "1,204" */
	snprintf(out, cap, trn("%s song", "%s songs", (long)n), d);
}

void fmt_episodes(char *out, size_t cap, size_t n) {
	char d[24];
	fmt_count(d, sizeof d, n);
	/* TR: %s is a count, "1,204" */
	snprintf(out, cap, trn("%s episode", "%s episodes", (long)n), d);
}

void fmt_place(char *out, size_t cap, size_t n, size_t total) {
	char a[16], b[16];
	fmt_count(a, sizeof a, n);
	fmt_count(b, sizeof b, total);
	if (cap) snprintf(out, cap, "%s / %s", a, b);
}

void fmt_year(char *out, size_t cap, int year) {
	if (!cap) return;
	if (year) snprintf(out, cap, "%d", year);
	else snprintf(out, cap, "%s", tr("Undated"));
}

void fmt_month_year(char *out, size_t cap, int64_t when) {
	if (!cap) return;
	out[0] = 0;
	time_t t = (time_t)when;
	struct tm tm;
	/* TR: short month, year: "Nov 2026". */
	if (when && localtime_r(&t, &tm)) snprintf(out, cap, tr("%1$s %2$d"), lang_month(tm.tm_mon, true), tm.tm_year + 1900);
}

void fmt_date(char *out, size_t cap, int64_t when) {
	if (!cap) return;
	out[0] = 0;
	time_t t = (time_t)when;
	struct tm tm;
	/* TR: day (two digits), short month, year: "05 Nov 2026". */
	if (when && localtime_r(&t, &tm)) snprintf(out, cap, tr("%1$02d %2$s %3$d"), tm.tm_mday, lang_month_in_date(tm.tm_mon, true), tm.tm_year + 1900);
}

const char *fmt_shown_name(const char *stored, char *buf, size_t cap) {
	if (!stored) return NULL;
	if (strcmp(stored, UNKNOWN_ARTIST) == 0) return tr("Unknown artist");
	if (strcmp(stored, VARIOUS_ARTISTS) == 0) return tr("Various Artists");
	if (strcmp(stored, VARIOUS_AUTHORS) == 0) return tr("Various authors");
	if (strncmp(stored, "Chapter ", 8) == 0 && stored[8] >= '1' && stored[8] <= '9') {
		char *end;
		unsigned long long n = strtoull(stored + 8, &end, 10);
		char back[32];
		snprintf(back, sizeof back, "Chapter %llu", n);
		if (*end == '\0' && strcmp(back, stored) == 0) {
			snprintf(buf, cap, tr("Chapter %zu"), (size_t)n);
			return buf;
		}
	}
	return stored;
}
