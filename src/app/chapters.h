#ifndef R1_APP_CHAPTERS_H
#define R1_APP_CHAPTERS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* A book's chapter list, built across its files in play order, and the
 * arithmetic for moving around it. Pure: no I/O; the app feeds it each file's
 * duration, marks and fallback title. A place is a file index and ms in that
 * file. Times are milliseconds. */

#define CHAPTER_TITLE 128

typedef struct {
	size_t file;      /* index into the book's files, play order */
	uint64_t file_ms; /* start within that file */
	uint64_t book_ms; /* start within the whole book */
	uint64_t dur_ms;  /* to the next chapter's start or the file's end */
	char title[CHAPTER_TITLE];
} chapter_t;

typedef struct {
	uint64_t dur_ms;                         /* the file's duration (the library's) */
	size_t n_marks;                          /* 0: no marks, or not an MP4-family file, or unreadable */
	const uint64_t *mark_ms;                 /* n_marks starts, ascending */
	const char (*mark_title)[CHAPTER_TITLE]; /* n_marks titles; "" = untitled */
	const char *fallback;                    /* title for a file without marks: its tag title, else its name sans extension */
} chapter_file_t;

typedef struct {
	chapter_t *ch;
	size_t n;
	uint64_t total_ms;
} chapters_t;

typedef struct {
	size_t file;
	uint64_t ms;
} book_place_t;

/* Builds the list: each mark is a chapter (untitled: "Chapter N", N its
 * 1-based number in the book); a first mark after 0 gets a leading "Chapter N"
 * for [0, mark); a mark at 0 is not doubled; a file without marks is one
 * chapter titled by its fallback. Marks that are not after the one before, or
 * at or past a known file end, are dropped. Allocates once; false on OOM (out
 * is then empty). No files: true, an empty list. */
bool chapters_build(chapters_t *out, const chapter_file_t *files, size_t n_files);
void chapters_free(chapters_t *c);

/* The index of the chapter containing the place (the last one starting at or
 * before it); 0 for an empty list. */
size_t chapters_at(const chapters_t *c, size_t file, uint64_t ms);

/* A place's time in the whole book, within [0, total]. */
uint64_t chapters_book_ms(const chapters_t *c, size_t file, uint64_t ms);

/* The place at a whole-book time, clamped to [0, total]. The end is the last
 * file's dur_ms. */
book_place_t chapters_place(const chapters_t *c, uint64_t book_ms);

/* The place for the previous-chapter key: the current chapter's start, or the
 * previous chapter's within its first 3 s (as the engine's previous does). The
 * first chapter goes to its own start. */
book_place_t chapters_prev(const chapters_t *c, size_t file, uint64_t ms);

/* The next chapter's start; false (out untouched) on the last chapter. */
bool chapters_next(const chapters_t *c, size_t file, uint64_t ms, book_place_t *out);

/* The place delta_ms later (negative: earlier) in the whole book, crossing
 * chapters and files, clamped to the book's start and end. */
book_place_t chapters_skip(const chapters_t *c, size_t file, uint64_t ms, int64_t delta_ms);

/* The time left in the whole book at the place, divided by the speed
 * (speed_x100 100 = 1.0x; 0 or less counts as 100). */
uint64_t chapters_left_ms(const chapters_t *c, size_t file, uint64_t ms, int speed_x100);

#endif
