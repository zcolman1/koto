/* A book's hold sheet (spec 4a §3): a hold on a book's row or cell (Audiobooks, Finished) or on the
 * Continue card opens it, titled with the book's title. */
#ifndef R1_UI_BOOKHOLD_H
#define R1_UI_BOOKHOLD_H

#include "src/library/library.h"

/* "Listened", the book's own listening time ("None yet" for none), dim and inert; then "Mark as
 * finished" for a book not finished, and "Start again" for a finished one or one with a place (a
 * saved file other than its first, or a position in it). Without a user.db, "Listened" alone. A
 * choice goes to the book_mark action. */
void bookhold_open(const lib_book_t *b);

#endif
