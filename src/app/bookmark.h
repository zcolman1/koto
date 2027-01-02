#ifndef R1_APP_BOOKMARK_H
#define R1_APP_BOOKMARK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "src/library/userdata.h"

/* Book positions: where a book resumes, and when it counts as finished.
 * Pure: no I/O, so the decisions can be tested on their own. Times are
 * wall-clock seconds, positions milliseconds. The module also holds the
 * bookmark list's place decisions. */

/* A save point within this much of the end of a book's last file is finished. */
#define BOOK_FINISH_MS 30000

/* How far a pause rewinds (book.rewind, Settings > Controls > Rewind after a pause): OFF not at all; SHORT, as it comes,
 * 2 s after a minute or more and 10 s after an hour or more; LONG 10 s and 30 s. */
typedef enum { BOOKMARK_REWIND_OFF, BOOKMARK_REWIND_SHORT, BOOKMARK_REWIND_LONG, BOOKMARK_REWIND_COUNT } bookmark_rewind_t;
#define BOOKMARK_REWIND_PREF "book.rewind"
bookmark_rewind_t bookmark_rewind_parse(const char *pref); /* anything else, NULL too: SHORT */
const char *bookmark_rewind_name(bookmark_rewind_t r);     /* as saved */

/* pos_ms rewound for the pause since paused_at, as rewind says, never below 0. paused_at 0 (it was playing when
 * saved) or a pause of 0 or less (the clock went backwards) rewinds nothing. */
uint64_t bookmark_resume_ms(uint64_t pos_ms, int64_t paused_at, int64_t now, bookmark_rewind_t rewind);

/* Whether a save point at pos_ms in file file_index of a book of files files
 * finishes it: the last file, within BOOK_FINISH_MS of its end. file_ms 0 (the
 * length is not known) is never finished. */
bool bookmark_finished(size_t file_index, size_t files, uint64_t pos_ms, uint64_t file_ms);

/* Whether the end of a book's queue finishes the book: only when it drained
 * (played_out, EV_QUEUE_END), on the book's last file (index, of files), and
 * not after an error on the file (failed). A Next on the last file, files
 * that would not open, or a read error never finish it; the save point then
 * keeps its place (bookmark_finished still applies to it). */
bool bookmark_end_finishes(bool played_out, bool failed, long index, size_t files);

/* Where to start a book whose files are rels (relative paths, in play order;
 * a NULL entry matches nothing) from its saved place (have false: none): the
 * saved file's index with its position rewound for the pause until now.
 * Nothing saved, a finished book, or a saved file no longer in the book
 * starts at file 0, position 0. */
void bookmark_start(const userdata_book_t *saved, bool have, char *const *rels, size_t n, int64_t now,
					bookmark_rewind_t rewind, size_t *index, uint64_t *pos_ms);

/* Two bookmarks this close in one file are one place. */
#define BOOKMARK_NEAR_MS 2000

/* Whether two places (a file's index in the book, a position in it) are the
 * same file and no more than BOOKMARK_NEAR_MS apart. */
bool bookmark_near(size_t file_a, uint64_t ms_a, size_t file_b, uint64_t ms_b);

/* <0, 0 or >0 as place a is before, the same as or after place b in the book. */
int bookmark_place_cmp(size_t file_a, uint64_t ms_a, size_t file_b, uint64_t ms_b);

/* ms when it is inside its chapter; the chapter's start when the chapter's
 * length is known (chapter_dur_ms > 0) and ms is at or past its end (a
 * replaced, shorter file). */
uint64_t bookmark_clamp_ms(uint64_t ms, uint64_t chapter_file_ms, uint64_t chapter_dur_ms);

#endif
