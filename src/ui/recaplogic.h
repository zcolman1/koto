/* The Recap's pure logic: periods, date ranges and wording. No LVGL, no globals. */
#ifndef R1_UI_RECAPLOGIC_H
#define R1_UI_RECAPLOGIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#include "src/library/userdata.h"

typedef struct {
	int year, month;
} recap_period_t; /* month 1..12; 0 = the whole year */

void recap_range(recap_period_t p, char from[11], char to[11]); /* [from, to) */
bool recap_finished(recap_period_t p, int today_year, int today_month);
/* months: userdata_recap_months' list (newest first). The finished periods newest first: months, and each finished
 * year with a month in the list placed just above its newest listed month. */
size_t recap_periods(const char (*months)[8], size_t n, int today_year, int today_month, recap_period_t *out,
					 size_t cap);
void recap_title(recap_period_t p, char *out, size_t cap); /* "October 2026", "2026" */
void recap_key(recap_period_t p, char out[8]);             /* "2026-10", "2026" */
bool recap_is_new(recap_period_t p, const char *seen);     /* later than seen; "" or NULL: true */
void recap_ready_line(int today_year, int today_month, char *out, size_t cap);
void recap_playlist_name(recap_period_t p, char *out, size_t cap); /* "Top 100 · October 2026" */
/* >= 1 h whole hours ("28","hours"), else whole minutes ("45","minutes"). */
void recap_amount(uint64_t ms, char *num, size_t cap, const char **unit);
void recap_commas(unsigned long long v, char *out, size_t cap); /* "4,812" */
/* "28 h" or "45 min": whole hours from 1 h on, else whole minutes. */
void recap_month_initial(int m0, char *out, size_t cap); /* the short month's first character, whole */
void recap_short_amount(uint64_t ms, char *out, size_t cap);
void recap_minutes_line(uint64_t music_ms, unsigned plays, char *out, size_t cap);
void recap_best_line(recap_period_t p, const ud_recap_totals_t *t, char *out, size_t cap);
int recap_share(unsigned part, unsigned total); /* rounded percent; 0 when total is 0 */
/* The stories' tap: x < 240 (the left half) goes back a card, else on. The card a tap on card shows, of n; -1 when
 * it does nothing (the first card's left, the last card's right). */
int recap_tap_card(int card, int n, int32_t x);
/* The scale (256 = none, LVGL's transform_scale) that fits text w px wide into avail: 256 when it fits, else
 * avail * 256 / w rounded down (at least 1). */
int recap_fit_scale(int32_t w, int32_t avail);

typedef enum {
	RC_HOURS, RC_ARTIST, RC_ARTISTS, RC_ALBUM, RC_SONGS, RC_SUMMARY, /* a month's, in this order */
	RC_OPENING, RC_MONTHS, RC_NUMBERS, RC_MONTH_TOPS, RC_COUNTDOWN, RC_FIRST_LAST
} recap_card_t;
#define RECAP_MAX_CARDS 10
/* The period's cards in order into out (RECAP_MAX_CARDS room); how many: 6 for a month, 10 for a year. */
size_t recap_cards(recap_period_t p, recap_card_t *out);

/* The countdown over n songs (n capped at 5): step 0 shows nothing, step k the bottom k of #min(n,5)..#1, so step
 * min(n,5) shows #1 too. A tap at x on step: the next step (>= 0), RECAP_CD_BACK (go to the card before) or
 * RECAP_CD_ON (go to the card after). */
#define RECAP_CD_BACK (-1)
#define RECAP_CD_ON (-2)
int recap_countdown_steps(size_t n); /* min(n, 5) */
int recap_countdown_tap(int step, size_t n, int32_t x);
bool recap_countdown_shows(int rank, int step, size_t n); /* rank 1-based: shown at this step */
/* The step a card shows on arrival: 0 coming from the card before, recap_countdown_steps(n) from the card after. */
int recap_countdown_entry(bool from_after, size_t n);

typedef struct {
	unsigned len;
	char first[11], last[11];
} recap_run_t;
/* The longest run of consecutive days in days (distinct, oldest first, YYYY-MM-DD); ties: the earlier. len 0 when n
 * is 0. */
recap_run_t recap_longest_run(const char (*days)[11], size_t n);
int recap_year_days(int year); /* 365 or 366 */
/* The month (0..11) with the least ms among months with played[i]; ties: the earlier. -1 when fewer than 2 played,
 * or when that least is 0 (plays kept, listening time reset). */
int recap_quietest(const uint64_t ms[12], const bool played[12]);
/* Wall tiles: has[i] whether album i (rank order) has a cover. Fills out[0..tiles-1] with album indexes: those with
 * a cover in order, repeated in order to fill. How many filled: tiles, or 0 when none has a cover. */
size_t recap_wall_order(const bool *has, size_t n, int *out, size_t tiles);

/* Wording. */
void recap_run_line(const recap_run_t *r, char *out, size_t cap);     /* "Your longest run: 34 days in a row, 2 June – 5 July"; "" when len < 2 */
void recap_days_line(unsigned days, int year, char *out, size_t cap); /* "You listened on 241 of 365 days" */
void recap_when(const struct tm *tm, char *out, size_t cap);          /* "1 January, 00:14" */
/* "7th" for 7 (day of month or rank, with its translated ordinal ending). */
void recap_ordinal_text(int d, char *out, size_t cap);
void recap_month_short(int m0, char *out, size_t cap);                /* 0 -> "Jan" */

typedef struct {
	const ud_top_row_t *songs, *artists, *albums; /* the stories' lists, rank order */
	size_t nsongs, nartists, nalbums;
	const ud_recap_year_t *year; /* a year's data; NULL for a month */
	int best_month;              /* 0-11, the month the Month by month card names biggest; -1 none */
	/* The top two artists' and the top album's songs from all the period's plays, rank order (NULL, 0: none; the
	 * cards then look in songs). */
	const ud_top_row_t *artist_songs[2], *album_songs;
	size_t nartist_songs[2], nalbum_songs;
	const char *const *avoid; /* songs put last (recap_story_avoid's); NULL with navoid 0: none */
	size_t navoid;
} recap_songs_in_t;
/* The card's candidate song paths (relative; pointers into in's rows), in fallback order, no repeats, no "" paths;
 * how many (up to cap). cd_step is the countdown's step (ignored for other cards). A card with a subject (an artist,
 * the album, months, first and last) tries the subject's songs first, then any; within each, songs in avoid come
 * last. The countdown plays its step's song whatever avoid says. */
size_t recap_card_songs(recap_card_t card, int cd_step, const recap_songs_in_t *in, const char **out, size_t cap);
/* The songs the story's card at should put last, so a story plays each song once: those the cards before it play
 * (each one's first choice; every countdown step's) and those a later card reveals (the Top songs card's #1, the
 * countdown's). in's avoid is ignored. How many (up to cap); pointers into in's rows. */
size_t recap_story_avoid(const recap_card_t *cards, int ncards, int at, const recap_songs_in_t *in, const char **out,
						 size_t cap);
/* True when the card asks for nothing new (the song playing plays on): the countdown at step 0. */
bool recap_card_keeps(recap_card_t card, int cd_step);

#endif
