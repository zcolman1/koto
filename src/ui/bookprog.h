/* An audiobook's progress from its saved place. Pure but for bookprog_time's clock. */
#ifndef R1_UI_BOOKPROG_H
#define R1_UI_BOOKPROG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "src/library/userdata.h"

/* dur[i], rel[i]: the n files' durations and relative paths in play order. done: the
 * durations of the files before the saved file plus the position in it (at most its
 * duration); all of total when saved->finished; 0 when saved is NULL or its file is not
 * among them. */
void bookprog_compute(const uint64_t *dur, const char *const *rel, size_t n, const userdata_book_t *saved, uint64_t *done,
		uint64_t *total);
/* "Finished 12 Oct": the local date of at (wall-clock seconds), with the year when it is not now's
 * ("Finished 3 Mar 2025"). */
void bookprog_finished(char *out, size_t cap, int64_t at, int64_t now);
/* 1 January 00:00 of now's year, local time. */
int64_t bookprog_year_start(int64_t now);
/* The time under a title: "Finished 12 Oct" (saved->finished; its played_at, against the clock),
 * "1 h 24 min left" (a place saved and something done), else the total, "10 min". */
void bookprog_time(char *out, size_t cap, uint64_t done, uint64_t total, const userdata_book_t *saved);
/* "Author \xc2\xb7 1 h 24 min left", "Author \xc2\xb7 Finished 12 Oct", or "Author \xc2\xb7 10 min" (the total) when
 * there is no saved place or nothing is done; the author and separator are left out when "". */
void bookprog_line(char *out, size_t cap, const char *author, uint64_t done, uint64_t total, const userdata_book_t *saved);

/* What is left, short: "3 h 12 min left", "3 h left", "45 min left" under an hour; "Finished" only when the book is
 * marked finished. The minutes round to the nearest and are at least 1, so a place at the very end of a
 * book not marked finished still reads "1 min left"; "" when the total is 0 (nothing to count). */
void bookprog_left_short(char *out, size_t cap, uint64_t done, uint64_t total, bool finished);

#endif
