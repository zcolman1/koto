#ifndef R1_UI_SEARCHJOB_H
#define R1_UI_SEARCHJOB_H

#include "src/library/library.h"

#include <stdbool.h>
#include <stddef.h>

/* library_search on a thread of its own, so a search of a huge library (seconds on the R1) never holds the UI: only
 * the newest request's result is delivered, and a newer request interrupts the one running. */
typedef struct searchjob searchjob_t;

/* Takes reader (library_reader), and closes it at destroy, also when this fails (NULL). */
searchjob_t *searchjob_create(library_t *reader);
/* A later request replaces this one; the UI thread's. */
void searchjob_request(searchjob_t *j, const char *text);
/* True once the newest request's result is there: *out (library_search's), text the request's (cap bytes), *ok whether
 * the search worked. Once for each result. */
bool searchjob_take(searchjob_t *j, lib_search_t *out, char *text, size_t cap, bool *ok);
/* A request has not been delivered yet. */
bool searchjob_busy(searchjob_t *j);
/* Interrupts a search, and joins the thread. NULL is fine. */
void searchjob_destroy(searchjob_t *j);

#endif
