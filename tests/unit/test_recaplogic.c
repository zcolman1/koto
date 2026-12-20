#include <stdio.h>
#include <string.h>

#include "src/core/lang.h"
#include "src/core/utf8.h"
#include "src/library/plfile.h"
#include "src/ui/recaplogic.h"
#include "tests/unit/test.h"

static void test_recap_range(void) {
	char f[11], t[11];
	recap_range((recap_period_t){2026, 10}, f, t);
	CHECK(strcmp(f, "2026-10-01") == 0 && strcmp(t, "2026-11-01") == 0);
	recap_range((recap_period_t){2026, 12}, f, t);
	CHECK(strcmp(f, "2026-12-01") == 0 && strcmp(t, "2027-01-01") == 0);
	recap_range((recap_period_t){2026, 0}, f, t);
	CHECK(strcmp(f, "2026-01-01") == 0 && strcmp(t, "2027-01-01") == 0);
}

static void test_recap_finished(void) {
	CHECK(recap_finished((recap_period_t){2026, 10}, 2026, 11));
	CHECK(!recap_finished((recap_period_t){2026, 10}, 2026, 10));
	CHECK(!recap_finished((recap_period_t){2026, 0}, 2026, 12));
	CHECK(recap_finished((recap_period_t){2026, 0}, 2027, 1));
}

static void test_recap_periods_year_placement(void) {
	const char months[3][8] = {"2026-01", "2025-12", "2025-11"};
	recap_period_t o[8];
	size_t n = recap_periods(months, 3, 2026, 3, o, 8);
	CHECK(n == 4);
	CHECK(o[0].year == 2026 && o[0].month == 1);
	CHECK(o[1].year == 2025 && o[1].month == 0);
	CHECK(o[2].year == 2025 && o[2].month == 12);
	CHECK(o[3].year == 2025 && o[3].month == 11);
	n = recap_periods(months, 3, 2025, 12, o, 8);
	CHECK(n == 1 && o[0].year == 2025 && o[0].month == 11);
	n = recap_periods(months, 3, 2026, 3, o, 2);
	CHECK(n == 2);
}

static void test_recap_latest(void) {
	const char months[][8] = {"2026-02", "2026-01", "2025-12"};
	recap_period_t latest;
	CHECK(recap_periods(months, 1, 2026, 2, &latest, 1) == 0);
	CHECK(recap_periods(months, 3, 2026, 2, &latest, 1) == 1);
	CHECK(recap_is_new(latest, "2025"));
	CHECK(!recap_is_new(latest, "2026-01"));
	CHECK(recap_periods(months, 3, 2026, 1, &latest, 1) == 1);
	CHECK(recap_is_new(latest, "2025-12"));
	CHECK(!recap_is_new(latest, "2025"));
}

static void test_recap_names_translated(void) {
	char b[64];
	CHECK(lang_set("xx"));
	recap_ready_line(2026, 11, b, sizeof b);
	CHECK(strcmp(b, "M11's recap is ready on 1 M12.") == 0);
	recap_ready_line(2026, 12, b, sizeof b);
	CHECK(strcmp(b, "Your year in music is ready on 1 M1.") == 0);
	recap_month_short(0, b, sizeof b);
	CHECK(strcmp(b, "m1.") == 0);
	recap_title((recap_period_t){2026, 1}, b, sizeof b);
	CHECK(strcmp(b, "M1 2026") == 0);
	CHECK(lang_set("en"));
}

static void test_recap_playlist_name_english(void) {
	char en[64], x[64];
	CHECK(lang_set("en"));
	recap_playlist_name((recap_period_t){2026, 10}, en, sizeof en);
	CHECK(strcmp(en, "Top 100 \xC2\xB7 October 2026") == 0);
	CHECK(lang_set("xx"));
	recap_playlist_name((recap_period_t){2026, 10}, x, sizeof x);
	CHECK(strcmp(x, en) == 0);
	recap_playlist_name((recap_period_t){2026, 0}, x, sizeof x);
	CHECK(strcmp(x, "Top 100 \xC2\xB7 2026") == 0);
	CHECK(lang_set("en"));
}

static void test_recap_month_initial_whole(void) {
	char b[64];
	CHECK(lang_set("en"));
	recap_month_initial(0, b, sizeof b);
	CHECK(strcmp(b, "J") == 0);
	recap_month_initial(1, b, sizeof b);
	CHECK(strcmp(b, "F") == 0);
	CHECK(lang_set("pseudo"));
	for (int m = 0; m < 12; m++) {
		recap_month_initial(m, b, sizeof b);
		CHECK(b[0] && utf8_valid((const uint8_t *)b, strlen(b)));
	}
	CHECK(lang_set("en"));
}

static void test_recap_ordinal_text(void) {
	static const struct { int n; const char *want; } c[] = {
		{1, "1st"}, {2, "2nd"}, {3, "3rd"}, {4, "4th"}, {11, "11th"}, {12, "12th"}, {13, "13th"},
		{21, "21st"}, {22, "22nd"}, {23, "23rd"}, {101, "101st"}, {111, "111th"}, {10, "10th"}, {30, "30th"}};
	char b[32];
	lang_set("en");
	for (size_t i = 0; i < sizeof c / sizeof *c; i++) {
		recap_ordinal_text(c[i].n, b, sizeof b);
		CHECK(strcmp(b, c[i].want) == 0);
	}
}

static void test_recap_playlist_name_valid(void) {
	char b[64];
	recap_playlist_name((recap_period_t){2026, 10}, b, sizeof b);
	CHECK(plname_check(b) == PL_OK);
	recap_playlist_name((recap_period_t){2026, 0}, b, sizeof b);
	CHECK(plname_check(b) == PL_OK);
}

static void test_recap_is_new(void) {
	recap_period_t m = {2026, 10}, y = {2026, 0};
	CHECK(recap_is_new(m, NULL));
	CHECK(recap_is_new(m, ""));
	CHECK(recap_is_new(m, "2026-09"));
	CHECK(!recap_is_new(m, "2026-10"));
	CHECK(!recap_is_new(m, "2026-11"));
	CHECK(recap_is_new(y, "2026-12"));
	CHECK(!recap_is_new(y, "2026"));
	CHECK(recap_is_new((recap_period_t){2027, 1}, "2026"));
	CHECK(!recap_is_new(m, "2026"));
}

static void test_recap_fit_scale(void) {
	CHECK(recap_fit_scale(300, 426) == 256); /* fits */
	CHECK(recap_fit_scale(426, 426) == 256);
	CHECK(recap_fit_scale(512, 426) == 213); /* "1234": 426 * 256 / 512 */
	CHECK(recap_fit_scale(512, 426) * 512 / 256 <= 426);
	CHECK(recap_fit_scale(1000, 0) == 1);
}

static void test_recap_countdown_steps(void) {
	CHECK(recap_countdown_steps(5) == 5);
	for (int k = 0; k < 5; k++) CHECK(recap_countdown_tap(k, 5, 300) == k + 1);
	CHECK(recap_countdown_tap(5, 5, 300) == RECAP_CD_ON);
	for (int k = 0; k <= 5; k++) CHECK(recap_countdown_tap(k, 5, 100) == RECAP_CD_BACK);
	CHECK(recap_countdown_shows(5, 1, 5));
	CHECK(!recap_countdown_shows(4, 1, 5));
	CHECK(!recap_countdown_shows(1, 4, 5));
	CHECK(recap_countdown_shows(1, 5, 5));
	CHECK(!recap_countdown_shows(5, 0, 5));
}

static void test_recap_countdown_one_song(void) {
	CHECK(recap_countdown_tap(0, 1, 300) == 1);
	CHECK(recap_countdown_tap(1, 1, 300) == RECAP_CD_ON);
	CHECK(recap_countdown_shows(1, 1, 1));
	CHECK(!recap_countdown_shows(2, 1, 1));
	CHECK(recap_countdown_steps(12) == 5);
	CHECK(recap_countdown_tap(4, 12, 300) == 5);
	CHECK(recap_countdown_tap(5, 12, 300) == RECAP_CD_ON);
}

static void test_recap_countdown_entry(void) {
	CHECK(recap_countdown_entry(false, 5) == 0);
	CHECK(recap_countdown_entry(true, 5) == 5);
	CHECK(recap_countdown_entry(true, 2) == 2);
}

static void test_recap_longest_run(void) {
	recap_run_t r = recap_longest_run(NULL, 0);
	CHECK(r.len == 0);
	static const char one[][11] = {"2026-03-01"};
	CHECK(recap_longest_run(one, 1).len == 1);
	static const char a[][11] = {"2026-01-30", "2026-01-31", "2026-02-01", "2026-02-05"};
	r = recap_longest_run(a, 4);
	CHECK(r.len == 3 && strcmp(r.first, "2026-01-30") == 0 && strcmp(r.last, "2026-02-01") == 0);
	static const char b[][11] = {"2026-03-01", "2026-03-02", "2026-03-10", "2026-03-11"};
	r = recap_longest_run(b, 4);
	CHECK(r.len == 2 && strcmp(r.first, "2026-03-01") == 0 && strcmp(r.last, "2026-03-02") == 0);
	static const char c[][11] = {"2028-02-28", "2028-02-29", "2028-03-01"};
	CHECK(recap_longest_run(c, 3).len == 3);
}

static void test_recap_year_days(void) {
	CHECK(recap_year_days(2025) == 365);
	CHECK(recap_year_days(2028) == 366);
	CHECK(recap_year_days(2100) == 365);
	CHECK(recap_year_days(2000) == 366);
}

static void test_recap_quietest_one_month(void) {
	uint64_t ms[12] = {0};
	bool pl[12] = {false};
	pl[3] = true;
	ms[3] = 3600000ull;
	CHECK(recap_quietest(ms, pl) == -1);
	pl[2] = pl[6] = pl[9] = true;
	pl[3] = false;
	ms[2] = 5 * 3600000ull;
	ms[6] = ms[9] = 3600000ull;
	CHECK(recap_quietest(ms, pl) == 6); /* unplayed months with 0 ms never win */
	ms[6] = 0; /* played, but its listening time was reset: no quietest line */
	CHECK(recap_quietest(ms, pl) == -1);
}

static void test_recap_wall_order_skips(void) {
	bool has[3] = {true, false, true};
	int out[5];
	CHECK(recap_wall_order(has, 3, out, 5) == 5);
	static const int want[5] = {0, 2, 0, 2, 0};
	for (int i = 0; i < 5; i++) CHECK(out[i] == want[i]);
}

static void test_recap_wall_order_none(void) {
	bool has[3] = {false, false, false};
	int out[4];
	CHECK(recap_wall_order(has, 3, out, 4) == 0);
	CHECK(recap_wall_order(has, 0, out, 4) == 0);
}

typedef struct {
	ud_top_row_t songs[6], artists[3], albums[2];
	ud_recap_year_t year;
	recap_songs_in_t in;
} songs_fx_t;

static void fx_init(songs_fx_t *f) {
	static const char *const art[6] = {"A", "B", "A", "C", "B", "D"}, *const alb[6] = {"x", "y", "x", "z", "y", "w"};
	memset(f, 0, sizeof *f);
	for (int i = 0; i < 6; i++) {
		snprintf(f->songs[i].path, sizeof f->songs[i].path, "s%d", i + 1);
		snprintf(f->songs[i].artist, sizeof f->songs[i].artist, "%s", art[i]);
		snprintf(f->songs[i].album_identity, sizeof f->songs[i].album_identity, "%s", alb[i]);
		f->songs[i].plays = 10 - i;
	}
	const char *const an[3] = {"A", "B", "C"};
	for (int i = 0; i < 3; i++) snprintf(f->artists[i].title, sizeof f->artists[i].title, "%s", an[i]);
	snprintf(f->albums[0].album_identity, sizeof f->albums[0].album_identity, "y");
	snprintf(f->albums[1].album_identity, sizeof f->albums[1].album_identity, "x");
	snprintf(f->year.month_top[2].path, sizeof f->year.month_top[2].path, "m3");
	f->year.month_top[2].plays = 4;
	snprintf(f->year.month_top[9].path, sizeof f->year.month_top[9].path, "s2");
	f->year.month_top[9].plays = 5;
	snprintf(f->year.first.path, sizeof f->year.first.path, "f");
	f->year.first.plays = 1;
	snprintf(f->year.last.path, sizeof f->year.last.path, "s1");
	f->year.last.plays = 1;
	f->in = (recap_songs_in_t){.songs = f->songs, .artists = f->artists, .albums = f->albums, .nsongs = 6, .nartists = 3,
		.nalbums = 2, .best_month = 2};
}

/* Whether the candidates of card are exactly the n paths in want, in order. */
static bool songs_are(recap_card_t card, int step, const recap_songs_in_t *in, const char *const *want, size_t n) {
	const char *got[16];
	size_t k = recap_card_songs(card, step, in, got, 16);
	if (k != n) return false;
	for (size_t i = 0; i < n; i++)
		if (strcmp(got[i], want[i]) != 0) return false;
	return true;
}

static void test_recap_card_songs_month_cards(void) {
	songs_fx_t f;
	fx_init(&f);
	const char *all[] = {"s1", "s2", "s3", "s4", "s5", "s6"};
	CHECK(songs_are(RC_HOURS, 0, &f.in, all, 6));
	CHECK(songs_are(RC_SONGS, 0, &f.in, all, 6));
	CHECK(songs_are(RC_SUMMARY, 0, &f.in, all, 6));
	const char *artist[] = {"s1", "s3", "s2", "s4", "s5", "s6"};
	CHECK(songs_are(RC_ARTIST, 0, &f.in, artist, 6));
	const char *artists[] = {"s2", "s5", "s1", "s3", "s4", "s6"};
	CHECK(songs_are(RC_ARTISTS, 0, &f.in, artists, 6));
	const char *album[] = {"s2", "s5", "s1", "s3", "s4", "s6"};
	CHECK(songs_are(RC_ALBUM, 0, &f.in, album, 6));
	f.in.nartists = 1; /* a lone artist is the second card's too */
	const char *lone[] = {"s1", "s3", "s2", "s4", "s5", "s6"};
	CHECK(songs_are(RC_ARTISTS, 0, &f.in, lone, 6));
}

static void test_recap_card_songs_year_cards(void) {
	songs_fx_t f;
	fx_init(&f);
	f.in.year = &f.year;
	const char *all[] = {"s1", "s2", "s3", "s4", "s5", "s6"};
	CHECK(songs_are(RC_OPENING, 0, &f.in, all, 6));
	const char *months[] = {"m3", "s2", "s1", "s3", "s4", "s5", "s6"}; /* the biggest month's, then the others' */
	CHECK(songs_are(RC_MONTHS, 0, &f.in, months, 7));
	f.year.month_ms[2] = 1;
	f.year.month_ms[9] = 2;
	f.in.best_month = -1;
	const char *by_time[] = {"s2", "m3", "s1", "s3", "s4", "s5", "s6"};
	CHECK(songs_are(RC_MONTHS, 0, &f.in, by_time, 7));
	f.in.best_month = 2;
	const char *numbers[] = {"s2", "s1", "s3", "s4", "s5", "s6"};
	CHECK(songs_are(RC_NUMBERS, 0, &f.in, numbers, 6));
	const char *tops[] = {"s2", "m3", "s1", "s3", "s4", "s5", "s6"};
	CHECK(songs_are(RC_MONTH_TOPS, 0, &f.in, tops, 7));
	const char *fl[] = {"f", "s1", "s2", "s3", "s4", "s5", "s6"};
	CHECK(songs_are(RC_FIRST_LAST, 0, &f.in, fl, 7));
}

static void test_recap_card_songs_countdown(void) {
	songs_fx_t f;
	fx_init(&f);
	const char *s5[] = {"s5"}, *s2[] = {"s2"}, *s1[] = {"s1"}, *s3[] = {"s3"};
	CHECK(songs_are(RC_COUNTDOWN, 1, &f.in, s5, 1));
	CHECK(songs_are(RC_COUNTDOWN, 4, &f.in, s2, 1));
	CHECK(songs_are(RC_COUNTDOWN, 5, &f.in, s1, 1));
	f.in.nsongs = 3;
	CHECK(songs_are(RC_COUNTDOWN, 1, &f.in, s3, 1));
	CHECK(songs_are(RC_COUNTDOWN, 3, &f.in, s1, 1));
	CHECK(recap_card_keeps(RC_COUNTDOWN, 0));
	CHECK(!recap_card_keeps(RC_COUNTDOWN, 1));
	CHECK(!recap_card_keeps(RC_SONGS, 0));
}

static void test_recap_card_songs_fallbacks(void) {
	songs_fx_t f;
	fx_init(&f);
	snprintf(f.artists[0].title, sizeof f.artists[0].title, "Q");
	const char *all[] = {"s1", "s2", "s3", "s4", "s5", "s6"};
	CHECK(songs_are(RC_ARTIST, 0, &f.in, all, 6));
	f.in.year = &f.year;
	f.in.best_month = -1; /* the months' #1s still lead */
	const char *months[] = {"m3", "s2", "s1", "s3", "s4", "s5", "s6"};
	CHECK(songs_are(RC_MONTHS, 0, &f.in, months, 7));
	f.in.best_month = 5; /* a month without plays */
	CHECK(songs_are(RC_MONTHS, 0, &f.in, months, 7));
	const char *got[16];
	recap_songs_in_t none = {0};
	CHECK(recap_card_songs(RC_HOURS, 0, &none, got, 16) == 0);
	CHECK(recap_card_songs(RC_SONGS, 0, &f.in, got, 2) == 2);
	f.songs[0].path[0] = '\0'; /* an empty path is never a candidate */
	CHECK(recap_card_songs(RC_SONGS, 0, &f.in, got, 16) == 5 && strcmp(got[0], "s2") == 0);
}

static void test_recap_card_songs_one_play(void) {
	songs_fx_t f;
	fx_init(&f);
	f.in.nsongs = 1;
	f.in.year = &f.year;
	snprintf(f.year.first.path, sizeof f.year.first.path, "s1");
	const char *one[] = {"s1"};
	CHECK(songs_are(RC_FIRST_LAST, 0, &f.in, one, 1));
}

static void test_recap_card_songs_no_year(void) {
	songs_fx_t f;
	fx_init(&f);
	const char *all[] = {"s1", "s2", "s3", "s4", "s5", "s6"};
	CHECK(songs_are(RC_MONTHS, 0, &f.in, all, 6));
	CHECK(songs_are(RC_MONTH_TOPS, 0, &f.in, all, 6));
	CHECK(songs_are(RC_FIRST_LAST, 0, &f.in, all, 6));
}

/* Songs in avoid go last within the card's subject and within the rest; the countdown keeps its step's. */
static void test_recap_card_songs_avoid(void) {
	songs_fx_t f;
	fx_init(&f);
	const char *av[] = {"s1", "s2"};
	f.in.avoid = av;
	f.in.navoid = 2;
	const char *hours[] = {"s3", "s4", "s5", "s6", "s1", "s2"};
	CHECK(songs_are(RC_HOURS, 0, &f.in, hours, 6));
	const char *artist[] = {"s3", "s1", "s4", "s5", "s6", "s2"}; /* A's s3, A's s1, then the rest */
	CHECK(songs_are(RC_ARTIST, 0, &f.in, artist, 6));
	const char *s5[] = {"s5"};
	CHECK(songs_are(RC_COUNTDOWN, 1, &f.in, s5, 1));
	const char *s1[] = {"s1"};
	CHECK(songs_are(RC_COUNTDOWN, 5, &f.in, s1, 1));
}

/* The artist and album cards take their songs from all the plays first, then from the songs list. */
static void test_recap_card_songs_subject_rows(void) {
	songs_fx_t f;
	fx_init(&f);
	ud_top_row_t rows[2] = {0};
	snprintf(rows[0].path, sizeof rows[0].path, "q9");
	rows[0].plays = 3;
	snprintf(rows[1].path, sizeof rows[1].path, "s3");
	rows[1].plays = 2;
	f.in.artist_songs[0] = rows;
	f.in.nartist_songs[0] = 2;
	const char *artist[] = {"q9", "s3", "s1", "s2", "s4", "s5", "s6"};
	CHECK(songs_are(RC_ARTIST, 0, &f.in, artist, 7));
	f.in.album_songs = rows;
	f.in.nalbum_songs = 1;
	const char *album[] = {"q9", "s2", "s5", "s1", "s3", "s4", "s6"};
	CHECK(songs_are(RC_ALBUM, 0, &f.in, album, 7));
}

/* The first song each card of a story plays (its first candidate after recap_story_avoid). */
static void story_firsts(recap_period_t p, recap_songs_in_t *in, const char **first, int *n) {
	recap_card_t cards[RECAP_MAX_CARDS];
	*n = (int)recap_cards(p, cards);
	for (int at = 0; at < *n; at++) {
		const char *av[48];
		in->navoid = recap_story_avoid(cards, *n, at, in, av, 48);
		in->avoid = av;
		int step = cards[at] == RC_COUNTDOWN ? 1 : 0;
		first[at] = recap_card_songs(cards[at], step, in, &first[at], 1) ? first[at] : "";
	}
	in->avoid = NULL;
	in->navoid = 0;
}

static void test_recap_story_month(void) {
	songs_fx_t f;
	fx_init(&f);
	recap_card_t cards[RECAP_MAX_CARDS];
	int n = (int)recap_cards((recap_period_t){2026, 10}, cards);
	const char *av[48];
	CHECK(recap_story_avoid(cards, n, 0, &f.in, av, 48) == 1 && strcmp(av[0], "s1") == 0); /* the #1, for Top songs */
	const char *first[RECAP_MAX_CARDS];
	story_firsts((recap_period_t){2026, 10}, &f.in, first, &n);
	/* Hours, top artist (A), top artists (B), top album (y: only s2 and s5, both taken, its own s2 again), top
	   songs (the #1, first heard here), summary. */
	const char *want[] = {"s2", "s3", "s5", "s2", "s1", "s4"};
	CHECK(n == 6);
	for (int i = 0; i < n && i < 6; i++) CHECK(strcmp(first[i], want[i]) == 0);
}

static void test_recap_story_year(void) {
	songs_fx_t f;
	fx_init(&f);
	f.in.year = &f.year;
	recap_card_t cards[RECAP_MAX_CARDS];
	const char *first[RECAP_MAX_CARDS];
	int n;
	story_firsts((recap_period_t){2025, 0}, &f.in, first, &n);
	recap_cards((recap_period_t){2025, 0}, cards);
	int cd = -1;
	for (int i = 0; i < n; i++)
		if (cards[i] == RC_COUNTDOWN) cd = i;
	CHECK(cd > 0);
	CHECK(cards[0] == RC_OPENING && strcmp(first[0], "s6") == 0); /* s1..s5 are the countdown's */
	for (int i = 0; i < n; i++)
		if (cards[i] == RC_FIRST_LAST) CHECK(strcmp(first[i], "f") == 0);
	const char *av[48];
	size_t k = recap_story_avoid(cards, n, cd + 1, &f.in, av, 48); /* after the countdown: all five heard */
	int heard = 0;
	for (size_t i = 0; i < k; i++)
		for (int j = 1; j <= 5; j++) {
			char p[4];
			snprintf(p, sizeof p, "s%d", j);
			if (strcmp(av[i], p) == 0) heard++;
		}
	CHECK(heard == 5);
}

void run_recaplogic_tests(void) {
	RUN(test_recap_range);
	RUN(test_recap_finished);
	RUN(test_recap_periods_year_placement);
	RUN(test_recap_latest);
	RUN(test_recap_names_translated);
	RUN(test_recap_playlist_name_valid);
	RUN(test_recap_playlist_name_english);
	RUN(test_recap_month_initial_whole);
	RUN(test_recap_is_new);
	RUN(test_recap_fit_scale);
	RUN(test_recap_countdown_steps);
	RUN(test_recap_countdown_one_song);
	RUN(test_recap_countdown_entry);
	RUN(test_recap_longest_run);
	RUN(test_recap_year_days);
	RUN(test_recap_quietest_one_month);
	RUN(test_recap_wall_order_skips);
	RUN(test_recap_wall_order_none);
	RUN(test_recap_card_songs_month_cards);
	RUN(test_recap_card_songs_year_cards);
	RUN(test_recap_card_songs_countdown);
	RUN(test_recap_card_songs_fallbacks);
	RUN(test_recap_card_songs_one_play);
	RUN(test_recap_card_songs_no_year);
	RUN(test_recap_card_songs_avoid);
	RUN(test_recap_card_songs_subject_rows);
	RUN(test_recap_story_month);
	RUN(test_recap_story_year);
	RUN(test_recap_ordinal_text);
}
