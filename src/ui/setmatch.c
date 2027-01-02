#include "src/ui/setmatch.h"

#include <stdbool.h>
#include <string.h>

#include "src/library/text.h"

#define FOLD_MAX 384 /* a folded name or list of words */
#define INSIDE_MIN 3 /* letters: setmatch_rank's */

static size_t next(const char *s, size_t i) {
	do i++;
	while (((unsigned char)s[i] & 0xC0) == 0x80);
	return i;
}

/* The character at s[i] is a letter or a digit. s is folded, so a Latin letter is ASCII, and any other character is one
 * but the punctuation of Latin-1 and U+2000 to U+207F (quotes, dashes, the ellipsis). */
static bool letter_at(const char *s, size_t i) {
	unsigned char a = (unsigned char)s[i], b = a ? (unsigned char)s[i + 1] : 0;
	if (a < 0x80) return (a >= 'a' && a <= 'z') || (a >= '0' && a <= '9');
	return a != 0xC2 && !(a == 0xE2 && (b == 0x80 || b == 0x81));
}

/* A word starts at i, the start of a character. */
static bool word_at(const char *s, size_t i) {
	size_t k = i;
	if (i == 0) return true;
	do k--;
	while (k > 0 && ((unsigned char)s[k] & 0xC0) == 0x80);
	return !letter_at(s, k);
}

/* The best place of q in folded s, as in a name. */
static setmatch_rank_t place(const char *s, const char *q) {
	setmatch_rank_t best = SETMATCH_NONE;
	size_t first = 0; /* where the name's first word starts: after an opening quote, say */
	while (s[first] && !letter_at(s, first)) first = next(s, first);
	for (const char *at = strstr(s, q); at; at = strstr(at + 1, q)) {
		size_t i = (size_t)(at - s);
		setmatch_rank_t r = i <= first ? SETMATCH_START : word_at(s, i) ? SETMATCH_WORD : SETMATCH_INSIDE;
		if (r < best) best = r;
	}
	return best;
}

/* q is long enough to be looked for away from a word's start. A character of three bytes or more says as much as a
 * short word (Chinese, Japanese, Korean) and is enough alone. */
static bool enough(const char *q) {
	int n = 0;
	for (size_t i = 0; q[i]; i = next(q, i)) n += (unsigned char)q[i] >= 0xE0 ? INSIDE_MIN : 1;
	return n >= INSIDE_MIN;
}

static bool in_words(const char *s, const char *q) {
	setmatch_rank_t r = place(s, q);
	return r <= SETMATCH_WORD || (r == SETMATCH_INSIDE && enough(q));
}

typedef struct {
	char name[FOLD_MAX], words[FOLD_MAX], section[FOLD_MAX];
} folded_t;

/* part: q is one word of several. */
static setmatch_rank_t rank_of(const folded_t *f, const char *q, bool part) {
	setmatch_rank_t r = place(f->name, q);
	if (r == SETMATCH_INSIDE && part && !enough(q)) r = SETMATCH_NONE;
	if (r != SETMATCH_NONE) return r;
	return in_words(f->words, q) || in_words(f->section, q) ? SETMATCH_WORDS : SETMATCH_NONE;
}

/* The query folded, without the spaces at its ends. */
static void fold_query(const char *query, char *q, size_t cap) {
	while (*query == ' ') query++;
	size_t n = lib_foldkey(query, q, cap);
	while (n > 0 && q[n - 1] == ' ') q[--n] = '\0';
}

static setmatch_rank_t rank_folded(const setmatch_t *item, const char *q) {
	if (!item->name || !q[0]) return SETMATCH_NONE;
	folded_t f;
	lib_foldkey(item->name, f.name, sizeof f.name);
	lib_foldkey(item->words ? item->words : "", f.words, sizeof f.words);
	lib_foldkey(item->section ? item->section : "", f.section, sizeof f.section);
	setmatch_rank_t r = rank_of(&f, q, false);
	if (r != SETMATCH_NONE || !strchr(q, ' ')) return r;
	char each[FOLD_MAX], *save = NULL;
	strcpy(each, q); /* q is cut to FOLD_MAX */
	r = SETMATCH_START;
	for (char *w = strtok_r(each, " ", &save); w; w = strtok_r(NULL, " ", &save)) {
		setmatch_rank_t one = rank_of(&f, w, true);
		if (one > r) r = one;
	}
	return r;
}

setmatch_rank_t setmatch_rank(const setmatch_t *item, const char *query) {
	char q[FOLD_MAX];
	fold_query(query, q, sizeof q);
	return rank_folded(item, q);
}

size_t setmatch_find(const setmatch_t *items, size_t n, const char *query, uint8_t *out) {
	char q[FOLD_MAX];
	uint8_t rank[SETMATCH_MAX];
	size_t k = 0;
	if (n > SETMATCH_MAX) n = SETMATCH_MAX;
	fold_query(query, q, sizeof q);
	for (size_t i = 0; i < n; i++) rank[i] = (uint8_t)rank_folded(&items[i], q);
	for (int r = SETMATCH_START; r < SETMATCH_NONE; r++)
		for (size_t i = 0; i < n; i++)
			if (rank[i] == r) out[k++] = (uint8_t)i;
	return k;
}
