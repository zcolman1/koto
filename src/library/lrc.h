#ifndef R1_LIBRARY_LRC_H
#define R1_LIBRARY_LRC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Lyrics text, plain or synced (.lrc). Pure: nothing here touches the filesystem. */

#define LRC_MAX_BYTES 65536 /* text read; the rest is ignored */
#define LRC_MAX_LINES 2000

typedef struct {
	int64_t ms;		  /* the line's time, -1 for plain text */
	const char *text; /* NUL-terminated, in the lrc_t's buffer; "" for an empty line */
} lrc_line_t;

typedef struct {
	lrc_line_t *lines;
	size_t n;
	bool synced;
	char *buf; /* owns the text */
} lrc_t;

/* Parses len bytes of UTF-8 (a leading byte order mark skipped; at most LRC_MAX_BYTES read; a NUL ends it): synced
 * (at least half the non-empty lines, not counting metadata tags like [ar:...], start with a time tag [mm:ss],
 * [mm:ss.xx] or [mm:ss.xxx]) gives timed lines sorted by time (equal times keep file order), one per tag on a line,
 * untimed lines, metadata tags and enhanced LRC's word tags <mm:ss.xx> dropped, [offset:+-ms] applied (held to +-1 h;
 * a time below 0 becomes 0); plain gives one line per text line (CRLF, CR and LF all end a line), ms -1, tags left in
 * the text. False only when out of memory (*out empty). */
bool lrc_parse(const char *text, size_t len, lrc_t *out);
void lrc_free(lrc_t *l);

/* The index of the last line whose ms <= ms, or -1 before the first (and for plain text). */
long lrc_line_at(const lrc_t *l, int64_t ms);

#endif
