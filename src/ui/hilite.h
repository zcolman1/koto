/* Highlighting what a search matched, in LVGL's label recolour syntax ("#RRGGBB text#"). The
 * match uses the library's own folding (lib_foldkey), so what the search found is what is marked.
 * Pure. */
#ifndef R1_UI_HILITE_H
#define R1_UI_HILITE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Finds the first place in text where query matches, folding each character of text on its own
 * (lib_foldkey) and the query as a whole, and gives it as a byte range of text. The query's
 * leading and trailing spaces are ignored, as the search ignores them. False for no match, an
 * empty query, or a text with a '#' in it, which the recolour syntax would misread. */
bool hilite_find(const char *text, const char *query, size_t *start, size_t *len);
/* Writes text with the range [start, start + len) wrapped as "#RRGGBB " ... "#" (rgb as 0xRRGGBB),
 * cut between characters to fit cap - 1 bytes and NUL-terminated. text must have no '#'. */
void hilite_markup(char *out, size_t cap, const char *text, size_t start, size_t len, uint32_t rgb);

#endif
