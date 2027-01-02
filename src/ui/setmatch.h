/* What the settings search finds: whether a query matches a setting, and which match is the better one. Case and
 * accents are ignored as the library search ignores them (lib_foldkey). Pure. */
#ifndef R1_UI_SETMATCH_H
#define R1_UI_SETMATCH_H

#include <stddef.h>
#include <stdint.h>

/* One setting, in the person's language. name NULL: left out of every search. */
typedef struct {
	const char *name;
	const char *words;   /* more words to find it by, separated by commas, or NULL */
	const char *section; /* the heading it is under, when that is part of what it is, or NULL: found as words are */
} setmatch_t;

/* Best first. */
typedef enum {
	SETMATCH_START,  /* the name starts with the query */
	SETMATCH_WORD,   /* a later word of the name does */
	SETMATCH_INSIDE, /* it is elsewhere in the name */
	SETMATCH_WORDS,  /* only the words or the section have it */
	SETMATCH_NONE
} setmatch_rank_t;

/* How well query matches. Its spaces at either end are ignored. One of several words that is nowhere as it stands
 * matches by its words, in any order, as well as the worst of them does. Away from a word's start, one of those, and a
 * query in the item's words or section, needs three letters: fewer would match by chance. One
 * character of three bytes in UTF-8 (Chinese, Japanese, Korean) is enough. An empty query matches nothing. */
setmatch_rank_t setmatch_rank(const setmatch_t *item, const char *query);

/* The items that match, best first and otherwise in their order: their indexes into out, which has room for n.
 * Returns how many. */
size_t setmatch_find(const setmatch_t *items, size_t n, const char *query, uint8_t *out);
#define SETMATCH_MAX 160 /* the most items setmatch_find takes */

#endif
