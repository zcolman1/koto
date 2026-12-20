/* A library book's progress, which needs the library (bookprog.h has the pure maths). */
#ifndef R1_UI_BOOKLOAD_H
#define R1_UI_BOOKLOAD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "src/library/library.h"
#include "src/library/userdata.h"

/* Reads the book's files (LIB_TRACKS_BOOK) only when a place is saved and unfinished; else
 * done is 0 (or all of total when finished) and total the book's own duration. */
void bookload_progress(library_t *lib, const lib_book_t *book, const userdata_book_t *saved, uint64_t *done, uint64_t *total);

/* The unfinished book played last that is still in the library: its key, saved place and row. Later ones no longer on
 * the card are passed over. False when there is none (or no library). */
bool bookload_latest(library_t *lib, char *key, size_t cap, userdata_book_t *saved, lib_book_t *book);

#endif
