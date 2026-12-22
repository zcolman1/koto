/* Search's recent queries, newest first, and the one line of settings.ini that keeps them: the queries with a tab
 * between, as a query holds no control character. Pure. */
#ifndef R1_UI_RECENTS_H
#define R1_UI_RECENTS_H

#include <stdbool.h>
#include <stddef.h>

#include "src/library/library.h"

#define RECENTS_MAX 8
#define RECENTS_LINE_CAP (RECENTS_MAX * (LIB_SEARCH_MAX_BYTES + 1)) /* recents_line's longest, and its NUL */

typedef struct {
	size_t n;
	char q[RECENTS_MAX][LIB_SEARCH_MAX_BYTES + 1];
} recents_t;

/* From a line of recents_line's. An entry that is empty, too long, no UTF-8 or there already is left out, as is each
 * after the first RECENTS_MAX. */
void recents_parse(recents_t *r, const char *line);
/* Puts query, without its leading and trailing spaces, first. One that differs only in ASCII case goes; so does the
 * oldest of RECENTS_MAX. False when nothing changed: it is first already, or not one recents_parse would take. */
bool recents_add(recents_t *r, const char *query);
/* The line, into out (RECENTS_LINE_CAP); "" for none. */
void recents_line(const recents_t *r, char *out, size_t cap);

#endif
