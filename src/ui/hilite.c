#include "src/ui/hilite.h"

#include <stdio.h>
#include <string.h>

#include "src/library/text.h"

#define FOLD_MAX 160 /* the folded query and a folded run of text; the query is at most 64 bytes */

/* The length of the character a lead byte starts (1 for a stray byte). */
static size_t char_len(unsigned char b) {
	return b >= 0xF0 ? 4 : b >= 0xE0 ? 3 : b >= 0xC0 ? 2 : 1;
}

/* The bytes of the character at s, never past the NUL. */
static size_t char_at(const char *s) {
	size_t n = char_len((unsigned char)*s), k = 1;
	while (k < n && ((unsigned char)s[k] & 0xC0) == 0x80)
		k++;
	return k;
}

static bool is_space(char c) {
	return c == ' ' || c == '\t';
}

bool hilite_find(const char *text, const char *query, size_t *start, size_t *len) {
	if (!text || !query || strchr(text, '#')) return false;
	while (is_space(*query))
		query++;
	size_t qn = strlen(query);
	while (qn > 0 && is_space(query[qn - 1]))
		qn--;
	char q[FOLD_MAX], trimmed[FOLD_MAX];
	if (qn == 0 || qn >= sizeof trimmed) return false;
	memcpy(trimmed, query, qn);
	trimmed[qn] = '\0';
	size_t fq = lib_foldkey(trimmed, q, sizeof q);
	if (fq == 0) return false;
	for (size_t i = 0; text[i]; i += char_at(text + i)) {
		/* The folded characters from i on, until they hold the query or part of them differs. */
		size_t have = 0;
		for (size_t j = i; text[j]; j += char_at(text + j)) {
			char one[5], piece[16];
			size_t n = char_at(text + j);
			memcpy(one, text + j, n);
			one[n] = '\0';
			size_t pn = lib_foldkey(one, piece, sizeof piece);
			if (j == i && pn == 0) break; /* a match does not start on a character that folds to nothing */
			size_t take = pn < fq - have ? pn : fq - have;
			if (memcmp(piece, q + have, take) != 0) break;
			have += take;
			if (have == fq) {
				*start = i;
				*len = j + n - i;
				return true;
			}
		}
	}
	return false;
}

/* Appends s[0..n) to out at o, whole characters only; false once something did not fit. */
static bool put(char *out, size_t cap, size_t *o, const char *s, size_t n) {
	for (size_t k = 0; k < n;) {
		size_t c = char_at(s + k);
		if (k + c > n) c = n - k;
		if (*o + c > cap - 1) return false;
		memcpy(out + *o, s + k, c);
		*o += c;
		k += c;
	}
	return true;
}

void hilite_markup(char *out, size_t cap, const char *text, size_t start, size_t len, uint32_t rgb) {
	if (cap == 0) return;
	char head[16];
	snprintf(head, sizeof head, "#%06X ", (unsigned)(rgb & 0xFFFFFF));
	size_t tn = strlen(text), o = 0;
	if (start > tn) start = tn;
	if (len > tn - start) len = tn - start;
	/* The pieces in order; the first that does not fit ends the text. */
	(void)(put(out, cap, &o, text, start) && put(out, cap, &o, head, strlen(head)) &&
		   put(out, cap, &o, text + start, len) && put(out, cap, &o, "#", 1) &&
		   put(out, cap, &o, text + start + len, tn - start - len));
	out[o] = '\0';
}
