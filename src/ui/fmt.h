/* Display formatting for the list screens. Pure. */
#ifndef R1_UI_FMT_H
#define R1_UI_FMT_H

#include <stddef.h>
#include <stdint.h>

#include "src/library/library.h"

/* "m:ss", or "h:mm:ss" from an hour. Truncates to cap, always terminated. */
void fmt_duration(char *out, size_t cap, uint64_t ms);
/* Listening time: "45 min", "3 h", "3 h 10 min"; minutes truncated, over 0 is at least "1 min", 0 is "None". */
void fmt_listen(char *out, size_t cap, uint64_t ms);
/* A book's or an episode's length: "45 min", "3 h", "3 h 10 min"; to the nearest minute, over 0 at least "1 min", 0 is "". */
void fmt_minutes(char *out, size_t cap, uint64_t ms);
/* What is left of one, or of the sleep timer: "3 h 10 min left"; "" for 0. */
void fmt_left(char *out, size_t cap, uint64_t ms);
/* "Artist · 2019 · 12 tracks"; the year is left out when 0, "1 track" alone. */
void fmt_album_line(char *out, size_t cap, const lib_album_t *a);
/* "2019 · 12 tracks" (the year left out when 0): a header row in an artist's grouped tracks. */
void fmt_group_line(char *out, size_t cap, const lib_album_t *a);
/* "2019 · 12 tracks · 48:12\nFLAC": the format is its own line, so a wrap never
 * leaves a separator at a line start (year and format left out when empty). */
void fmt_album_meta(char *out, size_t cap, const lib_album_t *a);

/* "4,083": n with comma thousands. Truncates to cap, always terminated. */
void fmt_count(char *out, size_t cap, size_t n);
/* "5,104 tracks", "1 album", "1,204 songs", "1 episode". */
void fmt_tracks(char *out, size_t cap, size_t n);
void fmt_albums(char *out, size_t cap, size_t n);
void fmt_songs(char *out, size_t cap, size_t n);
void fmt_episodes(char *out, size_t cap, size_t n);
/* "1,240 / 4,083": a place from 1 in a count, the fast-scroll bar's bubble on a list with no sort to name (on a
 * grid the top row's first item and the item count). */
void fmt_place(char *out, size_t cap, size_t n, size_t total);
/* The fast-scroll bar's sort labels. "2019", "Undated" for 0. */
void fmt_year(char *out, size_t cap, int year);
/* "Mar 2024" in local time; "" for 0 (no bubble). */
void fmt_month_year(char *out, size_t cap, int64_t when);
/* "12 Mar 2024" in local time; "" for 0. */
void fmt_date(char *out, size_t cap, int64_t when);

/* What to show for a stored name: tr() of the English stand-ins the library and the app store ("Unknown artist",
 * "Various Artists", "Various authors"), "Chapter <n>" re-made through tr("Chapter %zu") into buf; any other name
 * is returned as is (same pointer). NULL gives NULL. Storage, comparisons and Last.fm keep the English. */
const char *fmt_shown_name(const char *stored, char *buf, size_t cap);

#endif
