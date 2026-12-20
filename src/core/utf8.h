#ifndef R1_CORE_UTF8_H
#define R1_CORE_UTF8_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Text for display and the library: every function here writes valid UTF-8
 * to out, with leading and trailing whitespace (ASCII space, tab, CR, LF, VT,
 * FF) trimmed, cut on a character boundary to fit cap - 1 bytes, and always
 * NUL-terminated (when cap > 0; with cap 0 nothing is written). The input
 * ends at inlen or at its first NUL character, whichever comes first. Each
 * returns the length written, without the NUL. Latin letters followed by
 * combining marks (U+0300-U+036F) are composed to NFC where a precomposed
 * character exists; other sequences are left as they are. Composition runs
 * left to right with no canonical reordering of marks. */

/* Copies valid UTF-8; each byte that is not part of a well-formed sequence
 * (overlong forms, surrogates and code points past U+10FFFF included) becomes
 * U+FFFD. */
size_t utf8_sanitize(const char *in, size_t inlen, char *out, size_t cap);

/* ISO-8859-1: each byte is the code point. */
size_t utf8_from_latin1(const uint8_t *in, size_t inlen, char *out, size_t cap);

/* True when the input (to inlen or its first NUL) is well-formed UTF-8: what
 * utf8_sanitize would copy without replacing a byte. */
bool utf8_valid(const uint8_t *in, size_t inlen);

/* UTF-16 with surrogate pairs; a lone surrogate becomes U+FFFD and an odd
 * last byte is ignored. endian: 1 big-endian, 2 little-endian, 0 by the byte
 * order mark (big-endian without one). A leading byte order mark is never
 * part of the text. */
size_t utf8_from_utf16(const uint8_t *in, size_t inlen, int endian /* 0 BOM-detected, 1 BE, 2 LE */, char *out,
					   size_t cap);

/* Copies in (to its NUL) into out, cut on a character boundary to fit cap - 1 bytes, always NUL-terminated (cap > 0).
 * No other change: unlike the functions above, nothing is trimmed, composed or replaced. Returns the length. */
size_t utf8_copy(char *out, size_t cap, const char *in);

/* A text that a fixed buffer cut short (snprintf's): drops an incomplete UTF-8 character left at its end. Returns the
 * length. */
size_t utf8_cut_end(char *s);

#endif
