#include "src/ui/recaplogic.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "src/core/lang.h"

/* 1..12 -> the month's name in the current language; "?" out of range. */
static const char *month_date_name(int m) { return (m >= 1 && m <= 12) ? lang_month_in_date(m - 1, false) : "?"; }
static const char *month_name(int m) { return (m >= 1 && m <= 12) ? lang_month(m - 1, false) : "?"; }

void recap_range(recap_period_t p, char from[11], char to[11]) {
	/* Clamped so each date fits its 10 characters: a year 0..9998 (its next fits 4 digits too), a month 1..12. */
	int y = p.year < 0 ? 0 : p.year > 9998 ? 9998 : p.year;
	if (p.month == 0) {
		snprintf(from, 11, "%04d-01-01", y);
		snprintf(to, 11, "%04d-01-01", y + 1);
		return;
	}
	int m = p.month < 1 ? 1 : p.month > 12 ? 12 : p.month;
	snprintf(from, 11, "%04d-%02d-01", y, m);
	if (m == 12)
		snprintf(to, 11, "%04d-01-01", y + 1);
	else
		snprintf(to, 11, "%04d-%02d-01", y, m + 1);
}

bool recap_finished(recap_period_t p, int today_year, int today_month) {
	if (p.month == 0) return today_year > p.year;
	return p.year * 12 + p.month < today_year * 12 + today_month;
}

size_t recap_periods(const char (*months)[8], size_t n, int today_year, int today_month, recap_period_t *out,
					 size_t cap) {
	size_t k = 0;
	int last_year = 0;
	for (size_t i = 0; i < n; i++) {
		int y = atoi(months[i]);
		int m = atoi(months[i] + 5);
		recap_period_t mp = {y, m};
		if (m < 1 || m > 12 || !recap_finished(mp, today_year, today_month)) continue;
		if (y != last_year) {
			last_year = y;
			recap_period_t yp = {y, 0};
			if (recap_finished(yp, today_year, today_month)) {
				if (k >= cap) return k;
				out[k++] = yp;
			}
		}
		if (k >= cap) return k;
		out[k++] = mp;
	}
	return k;
}

void recap_title(recap_period_t p, char *out, size_t cap) {
	if (p.month == 0)
		snprintf(out, cap, "%d", p.year);
	else
		/* TR: month name, year: "March 2026". */
		snprintf(out, cap, tr("%1$s %2$d"), month_name(p.month), p.year);
}

void recap_key(recap_period_t p, char out[8]) {
	if (p.month == 0)
		snprintf(out, 8, "%04d", p.year);
	else
		snprintf(out, 8, "%04d-%02d", p.year, p.month);
}

static long order_of(recap_period_t p) { return (long)p.year * 100 + (p.month == 0 ? 13 : p.month); }

bool recap_is_new(recap_period_t p, const char *seen) {
	if (!seen || !*seen) return true;
	recap_period_t s = {atoi(seen), strlen(seen) >= 7 ? atoi(seen + 5) : 0};
	return order_of(p) > order_of(s);
}

void recap_ready_line(int today_year, int today_month, char *out, size_t cap) {
	(void)today_year;
	if (today_month == 12) {
		/* TR: %s is January in a date. */
		snprintf(out, cap, tr("Your year in music is ready on 1 %s."), month_date_name(1));
		return;
	}
	int next = today_month + 1;
	/* TR: %1$s is this month, %2$s the next: "November's recap is ready on 1 December." */
	snprintf(out, cap, tr("%1$s's recap is ready on 1 %2$s."), month_name(today_month), month_date_name(next));
}

/* The playlist is a file koto makes on the card: its name is English in every language (never translated), so the
 * one made under one language is found under another. */
void recap_playlist_name(recap_period_t p, char *out, size_t cap) {
	static const char *const en[12] = {"January", "February", "March", "April", "May", "June", "July", "August",
		"September", "October", "November", "December"};
	if (p.month >= 1 && p.month <= 12) snprintf(out, cap, "Top 100 \xC2\xB7 %s %d", en[p.month - 1], p.year);
	else snprintf(out, cap, "Top 100 \xC2\xB7 %d", p.year);
}

void recap_amount(uint64_t ms, char *num, size_t cap, const char **unit) {
	uint64_t h = ms / 3600000u;
	if (h >= 1) {
		snprintf(num, cap, "%llu", (unsigned long long)h);
		/* TR: the unit under the big number of hours on a recap card ("28" over "hours"). */
		*unit = trn("hour", "hours", (long)h);
	} else {
		uint64_t m = ms / 60000u;
		snprintf(num, cap, "%llu", (unsigned long long)m);
		/* TR: the unit under the big number of minutes on a recap card ("45" over "minutes"). */
		*unit = trn("minute", "minutes", (long)m);
	}
}

void recap_commas(unsigned long long v, char *out, size_t cap) {
	char raw[32];
	int n = snprintf(raw, sizeof raw, "%llu", v);
	size_t o = 0;
	for (int i = 0; i < n && o + 2 < cap; i++) {
		if (i > 0 && (n - i) % 3 == 0) out[o++] = ',';
		out[o++] = raw[i];
	}
	if (cap) out[o < cap ? o : cap - 1] = 0;
}

void recap_minutes_line(uint64_t music_ms, unsigned plays, char *out, size_t cap) {
	char a[32], b[32], mins[96], pl[96];
	recap_commas(music_ms / 60000u, a, sizeof a);
	recap_commas(plays, b, sizeof b);
	/* TR: %s is the number of minutes listened, with thousands separators: "1,682 minutes of music". */
	snprintf(mins, sizeof mins, trn("%s minute of music", "%s minutes of music", (long)(music_ms / 60000u)), a);
	/* TR: %s is the number of plays, with thousands separators: "448 plays". */
	snprintf(pl, sizeof pl, trn("%s play", "%s plays", (long)plays), b);
	/* TR: first the minutes part, then the plays part: "1,682 minutes of music, 448 plays." */
	snprintf(out, cap, tr("%1$s, %2$s."), mins, pl);
}

void recap_short_amount(uint64_t ms, char *out, size_t cap) {
	/* TR: whole hours, "28 h". */
	if (ms >= 3600000u) snprintf(out, cap, tr("%llu h"), (unsigned long long)(ms / 3600000u));
	/* TR: whole minutes, "45 min". */
	else snprintf(out, cap, tr("%llu min"), (unsigned long long)(ms / 60000u));
}

/* A day with its ordinal ending ("7th"). English picks the ending; other languages translate the four forms
 * (all the same, "%d.", in German). */
void recap_ordinal_text(int d, char *out, size_t cap) {
	int r = d % 100 >= 11 && d % 100 <= 13 ? 0 : d % 10;
	/* TR: a day of the month or a rank with its ordinal ending (1st); write e.g. "%d." in German. */
	if (r == 1) snprintf(out, cap, trc("ordinal", "%dst"), d);
	/* TR: a day of the month or a rank with its ordinal ending (2nd); write e.g. "%d." in German. */
	else if (r == 2) snprintf(out, cap, trc("ordinal", "%dnd"), d);
	/* TR: a day of the month or a rank with its ordinal ending (3rd); write e.g. "%d." in German. */
	else if (r == 3) snprintf(out, cap, trc("ordinal", "%drd"), d);
	/* TR: a day of the month or a rank with its ordinal ending (4th); write e.g. "%d." in German. */
	else snprintf(out, cap, trc("ordinal", "%dth"), d);
}

void recap_best_line(recap_period_t p, const ud_recap_totals_t *t, char *out, size_t cap) {
	char amt[32], ord[64];
	if (cap) out[0] = 0;
	if (p.month != 0) {
		if (!t->best_day[0]) return;
		struct tm tm = {0};
		tm.tm_year = atoi(t->best_day) - 1900;
		tm.tm_mon = atoi(t->best_day + 5) - 1;
		tm.tm_mday = atoi(t->best_day + 8);
		tm.tm_hour = 12;
		tm.tm_isdst = -1;
		if (mktime(&tm) == (time_t)-1) return;
		recap_short_amount(t->best_day_ms, amt, sizeof amt);
		recap_ordinal_text(tm.tm_mday, ord, sizeof ord);
		/* TR: weekday, day of month with its ordinal ending, listening time: "Your longest day was Wednesday the 7th: 9 h." */
		snprintf(out, cap, tr("Your longest day was %1$s the %2$s: %3$s."), lang_weekday(tm.tm_wday, false), ord, amt);
	} else {
		if (!t->best_month[0]) return;
		recap_short_amount(t->best_month_ms, amt, sizeof amt);
		/* TR: month name, listening time: "Your longest month was August: 41 h." */
		snprintf(out, cap, tr("Your longest month was %1$s: %2$s."), month_name(atoi(t->best_month + 5)), amt);
	}
}

int recap_share(unsigned part, unsigned total) {
	if (total == 0) return 0;
	return (int)(((uint64_t)part * 100 + total / 2) / total);
}

int recap_tap_card(int card, int n, int32_t x) {
	int to = x < 240 ? card - 1 : card + 1;
	return to >= 0 && to < n ? to : -1;
}

int recap_fit_scale(int32_t w, int32_t avail) {
	if (w <= avail) return 256;
	int64_t k = (int64_t)(avail > 0 ? avail : 0) * 256 / w;
	return k < 1 ? 1 : (int)k;
}

size_t recap_cards(recap_period_t p, recap_card_t *out) {
	static const recap_card_t month[] = {RC_HOURS, RC_ARTIST, RC_ARTISTS, RC_ALBUM, RC_SONGS, RC_SUMMARY};
	static const recap_card_t year[] = {RC_OPENING, RC_MONTHS,     RC_NUMBERS,   RC_ARTIST,     RC_ARTISTS,
										RC_ALBUM,   RC_MONTH_TOPS, RC_COUNTDOWN, RC_FIRST_LAST, RC_SUMMARY};
	const recap_card_t *src = p.month == 0 ? year : month;
	size_t n = p.month == 0 ? sizeof year / sizeof *year : sizeof month / sizeof *month;
	memcpy(out, src, n * sizeof *src);
	return n;
}

int recap_countdown_steps(size_t n) { return n < 5 ? (int)n : 5; }

int recap_countdown_tap(int step, size_t n, int32_t x) {
	if (x < 240) return RECAP_CD_BACK;
	return step < recap_countdown_steps(n) ? step + 1 : RECAP_CD_ON;
}

bool recap_countdown_shows(int rank, int step, size_t n) {
	int total = recap_countdown_steps(n);
	return rank >= 1 && rank <= total && rank > total - step;
}

int recap_countdown_entry(bool from_after, size_t n) { return from_after ? recap_countdown_steps(n) : 0; }

/* Days since the epoch of a YYYY-MM-DD, via timegm at noon. */
static long day_number(const char *d) {
	struct tm tm = {0};
	tm.tm_year = atoi(d) - 1900;
	tm.tm_mon = atoi(d + 5) - 1;
	tm.tm_mday = atoi(d + 8);
	tm.tm_hour = 12;
	return (long)(timegm(&tm) / 86400);
}

recap_run_t recap_longest_run(const char (*days)[11], size_t n) {
	recap_run_t best = {0, "", ""};
	size_t start = 0;
	for (size_t i = 0; i < n; i++) {
		if (i > 0 && day_number(days[i]) != day_number(days[i - 1]) + 1) start = i;
		unsigned len = (unsigned)(i - start + 1);
		if (len > best.len) {
			best.len = len;
			memcpy(best.first, days[start], 11);
			memcpy(best.last, days[i], 11);
		}
	}
	return best;
}

int recap_year_days(int year) { return (year % 4 == 0 && (year % 100 != 0 || year % 400 == 0)) ? 366 : 365; }

int recap_quietest(const uint64_t ms[12], const bool played[12]) {
	int best = -1, count = 0;
	for (int i = 0; i < 12; i++) {
		if (!played[i]) continue;
		count++;
		if (best < 0 || ms[i] < ms[best]) best = i;
	}
	return count < 2 || ms[best] == 0 ? -1 : best; /* 0: plays but no listening time (Reset listening time) */
}

size_t recap_wall_order(const bool *has, size_t n, int *out, size_t tiles) {
	size_t with = 0;
	for (size_t i = 0; i < n; i++) with += has[i];
	if (!with) return 0;
	size_t i = 0;
	for (size_t k = 0; k < tiles; k++) {
		while (!has[i]) i = (i + 1) % n;
		out[k] = (int)i;
		i = (i + 1) % n;
	}
	return tiles;
}

/* "2 June" from YYYY-MM-DD. */
/* TR: day of month, month name: "2 June". */
static void day_month(const char *d, char *out, size_t cap) { snprintf(out, cap, tr("%1$d %2$s"), atoi(d + 8), month_date_name(atoi(d + 5))); }

void recap_run_line(const recap_run_t *r, char *out, size_t cap) {
	if (r->len < 2) {
		if (cap) out[0] = 0;
		return;
	}
	char a[32], b[32];
	day_month(r->first, a, sizeof a);
	day_month(r->last, b, sizeof b);
	/* TR: first is the number of days, then the first and last day of the run: "Your longest run: 12 days in a row, 2 June – 13 June". */
	snprintf(out, cap, trn("Your longest run: %1$u day in a row, %2$s \xE2\x80\x93 %3$s",
		"Your longest run: %1$u days in a row, %2$s \xE2\x80\x93 %3$s", (long)r->len), r->len, a, b);
}

void recap_days_line(unsigned days, int year, char *out, size_t cap) {
	/* TR: days with plays, then the days in the year: "You listened on 241 of 365 days". */
	snprintf(out, cap, trn("You listened on %1$u of %2$d day", "You listened on %1$u of %2$d days",
		(long)recap_year_days(year)), days, recap_year_days(year));
}

void recap_when(const struct tm *tm, char *out, size_t cap) {
	/* TR: day, month name, hour, minute (24-hour): "1 January, 00:14". */
	snprintf(out, cap, tr("%1$d %2$s, %3$02d:%4$02d"), tm->tm_mday, month_date_name(tm->tm_mon + 1), tm->tm_hour, tm->tm_min);
}

void recap_month_short(int m0, char *out, size_t cap) {
	snprintf(out, cap, "%s", (m0 >= 0 && m0 < 12) ? lang_month(m0, true) : "?");
}

/* The short month's first whole UTF-8 character ("J"), never half of one. */
void recap_month_initial(int m0, char *out, size_t cap) {
	recap_month_short(m0, out, cap);
	if (!cap || !out[0]) return;
	size_t n = 1;
	while (out[n] && ((unsigned char)out[n] & 0xC0) == 0x80) n++;
	out[n] = 0;
}

typedef struct {
	const char **out;
	size_t cap, n;
} cand_t;

/* Appends path unless it is empty, already there or the list is full. */
static void cand_add(cand_t *c, const char *path) {
	if (!path || !path[0] || c->n >= c->cap) return;
	for (size_t i = 0; i < c->n; i++)
		if (strcmp(c->out[i], path) == 0) return;
	c->out[c->n++] = path;
}

static void cand_song(cand_t *c, const recap_songs_in_t *in, size_t i) {
	if (i < in->nsongs) cand_add(c, in->songs[i].path);
}

static void cand_rest(cand_t *c, const recap_songs_in_t *in) {
	for (size_t i = 0; i < in->nsongs; i++) cand_add(c, in->songs[i].path);
}

static void cand_play(cand_t *c, const ud_top_row_t *r) {
	if (r->plays > 0) cand_add(c, r->path);
}

bool recap_card_keeps(recap_card_t card, int cd_step) { return card == RC_COUNTDOWN && cd_step == 0; }

static void cand_rows(cand_t *c, const ud_top_row_t *rows, size_t n) {
	for (size_t i = 0; rows && i < n; i++) cand_play(c, &rows[i]);
}

/* The songs list's songs by artist (by name) or on album (by identity). */
static void cand_songs_where(cand_t *c, const recap_songs_in_t *in, const char *artist, const char *album) {
	for (size_t i = 0; i < in->nsongs; i++)
		if ((artist && strcmp(in->songs[i].artist, artist) == 0) ||
			(album && strcmp(in->songs[i].album_identity, album) == 0))
			cand_add(c, in->songs[i].path);
}

static bool avoided(const recap_songs_in_t *in, const char *path) {
	for (size_t i = 0; i < in->navoid; i++)
		if (in->avoid[i] && strcmp(in->avoid[i], path) == 0) return true;
	return false;
}

#define CAND_MAX 192 /* songs list (100) + an artist's or album's songs + the months' */

size_t recap_card_songs(recap_card_t card, int cd_step, const recap_songs_in_t *in, const char **out, size_t cap) {
	const char *all[CAND_MAX];
	cand_t c = {all, CAND_MAX, 0};
	const ud_recap_year_t *y = in->year;
	switch (card) {
	case RC_ARTIST:
	case RC_ARTISTS: {
		size_t k = card == RC_ARTIST || in->nartists < 2 ? 0 : 1;
		if (k < in->nartists) {
			cand_rows(&c, in->artist_songs[k], in->nartist_songs[k]);
			cand_songs_where(&c, in, in->artists[k].title, NULL);
		}
		break;
	}
	case RC_ALBUM:
		if (in->nalbums > 0) {
			cand_rows(&c, in->album_songs, in->nalbum_songs);
			cand_songs_where(&c, in, NULL, in->albums[0].album_identity);
		}
		break;
	case RC_MONTHS:
		if (y) { /* the biggest month's #1, then the other months' by their time */
			if (in->best_month >= 0 && in->best_month < 12) cand_play(&c, &y->month_top[in->best_month]);
			bool done[12] = {false};
			for (int k = 0; k < 12; k++) {
				int m = -1;
				for (int i = 0; i < 12; i++)
					if (!done[i] && (m < 0 || y->month_ms[i] > y->month_ms[m])) m = i;
				done[m] = true;
				cand_play(&c, &y->month_top[m]);
			}
		}
		break;
	case RC_MONTH_TOPS:
		if (y)
			for (int m = 11; m >= 0; m--) cand_play(&c, &y->month_top[m]);
		break;
	case RC_COUNTDOWN: {
		int steps = recap_countdown_steps(in->nsongs);
		if (cd_step < 1) break; /* the step that keeps what plays */
		if (cd_step > steps) cd_step = steps;
		cand_song(&c, in, (size_t)(steps - cd_step));
		size_t n = c.n < cap ? c.n : cap;
		memcpy(out, all, n * sizeof *out);
		return n;
	}
	case RC_FIRST_LAST:
		if (y) {
			cand_play(&c, &y->first);
			cand_play(&c, &y->last);
		}
		break;
	case RC_NUMBERS: /* no subject: #2 first, as #1 has its own cards */
		cand_song(&c, in, 1);
		break;
	default:
		break;
	}
	size_t nsub = card == RC_NUMBERS ? 0 : c.n;
	cand_rest(&c, in);
	/* The subject's songs, then any: within each, those not avoided first. */
	size_t n = 0;
	for (int pass = 0; pass < 4; pass++) {
		size_t lo = pass < 2 ? 0 : nsub, hi = pass < 2 ? nsub : c.n;
		for (size_t i = lo; i < hi && n < cap; i++)
			if (avoided(in, all[i]) == (pass & 1)) out[n++] = all[i];
	}
	return n;
}

static void push_path(const char **out, size_t *n, size_t cap, const char *path) {
	if (!path || !path[0] || *n >= cap) return;
	for (size_t i = 0; i < *n; i++)
		if (strcmp(out[i], path) == 0) return;
	out[(*n)++] = path;
}

/* The songs the cards after at reveal: the Top songs card's #1, the countdown's every step. */
static void reveals_after(const recap_card_t *cards, int ncards, int at, const recap_songs_in_t *in, const char **out,
						  size_t *n, size_t cap) {
	for (int j = at + 1; j < ncards; j++) {
		if (cards[j] == RC_SONGS && in->nsongs) push_path(out, n, cap, in->songs[0].path);
		if (cards[j] == RC_COUNTDOWN)
			for (int i = 0; i < recap_countdown_steps(in->nsongs); i++) push_path(out, n, cap, in->songs[i].path);
	}
}

#define AVOID_MAX 48 /* RECAP_MAX_CARDS first choices + the countdown's 5, with room */

size_t recap_story_avoid(const recap_card_t *cards, int ncards, int at, const recap_songs_in_t *in, const char **out,
						 size_t cap) {
	const char *used[AVOID_MAX];
	size_t nused = 0;
	for (int j = 0; j < at && j < ncards; j++) {
		if (cards[j] == RC_COUNTDOWN) {
			for (int i = 0; i < recap_countdown_steps(in->nsongs); i++)
				push_path(used, &nused, AVOID_MAX, in->songs[i].path);
			continue;
		}
		const char *av[AVOID_MAX];
		size_t nav = nused;
		memcpy(av, used, nused * sizeof *av);
		reveals_after(cards, ncards, j, in, av, &nav, AVOID_MAX);
		recap_songs_in_t sub = *in;
		sub.avoid = av;
		sub.navoid = nav;
		const char *first;
		if (recap_card_songs(cards[j], 0, &sub, &first, 1)) push_path(used, &nused, AVOID_MAX, first);
	}
	size_t n = 0;
	for (size_t i = 0; i < nused; i++) push_path(out, &n, cap, used[i]);
	reveals_after(cards, ncards, at, in, out, &n, cap);
	return n;
}
