#include "src/library/lrc.h"

#include <stdlib.h>
#include <string.h>

#define MAX_TAGS 64 /* time tags read from one line */

/* The next line of the NUL-terminated buffer from *p: ends it with a NUL in place, moves *p past the line break
 * (CRLF, CR or LF) and returns the line's start; NULL at the end of the text. */
static char *next_line(char **p) {
	char *s = *p;
	if (*s == '\0')
		return NULL;
	char *e = s;
	while (*e != '\0' && *e != '\r' && *e != '\n')
		e++;
	if (*e == '\r' && e[1] == '\n') {
		*e = '\0';
		*p = e + 2;
	} else if (*e != '\0') {
		*e = '\0';
		*p = e + 1;
	} else {
		*p = e;
	}
	return s;
}

static int digit(char c) {
	return c >= '0' && c <= '9' ? c - '0' : -1;
}

/* A time "mm:ss", "mm:ss.x" to "mm:ss.xxx" between open and close at s: its time in ms into *ms and the length
 * consumed; 0 when s is not one. */
static size_t stamp(const char *s, char open, char close, int64_t *ms) {
	if (s[0] != open)
		return 0;
	size_t i = 1;
	int64_t min = 0;
	size_t nd = 0;
	while (digit(s[i]) >= 0 && nd < 4) {
		min = min * 10 + digit(s[i]);
		i++;
		nd++;
	}
	if (nd == 0 || s[i] != ':' || digit(s[i + 1]) < 0 || digit(s[i + 2]) < 0)
		return 0;
	int64_t t = min * 60000 + (digit(s[i + 1]) * 10 + digit(s[i + 2])) * 1000;
	i += 3;
	if (s[i] == '.') {
		i++;
		int64_t scale = 100;
		size_t nf = 0;
		while (digit(s[i]) >= 0 && nf < 3) {
			t += digit(s[i]) * scale;
			scale /= 10;
			i++;
			nf++;
		}
		if (nf == 0)
			return 0;
	}
	if (s[i] != close)
		return 0;
	*ms = t;
	return i + 1;
}

/* A time tag "[mm:ss]", "[mm:ss.x]" to "[mm:ss.xxx]" at s (see stamp). */
static size_t time_tag(const char *s, int64_t *ms) {
	return stamp(s, '[', ']', ms);
}

/* Drops enhanced (A2) LRC's word tags "<mm:ss.xx>" from s, in place. */
static void strip_word_tags(char *s) {
	char *w = s;
	int64_t ms;
	for (const char *r = s; *r != '\0';) {
		size_t used = *r == '<' ? stamp(r, '<', '>', &ms) : 0;
		if (used)
			r += used;
		else
			*w++ = *r++;
	}
	*w = '\0';
}

/* A metadata tag "[name:value]" at s (not a time tag): the length consumed; 0 when s is not one. */
static size_t meta_tag(const char *s) {
	if (s[0] != '[' || !((s[1] >= 'a' && s[1] <= 'z') || (s[1] >= 'A' && s[1] <= 'Z')))
		return 0;
	const char *c = strchr(s, ']');
	const char *col = strchr(s, ':');
	if (!c || !col || col > c)
		return 0;
	return (size_t)(c - s) + 1;
}

static bool is_space(char c) {
	return c == ' ' || c == '\t';
}

/* Reads the leading time tags of the line into t (at most MAX_TAGS) and returns how many; *rest is the text after
 * them, without the leading blanks. */
static size_t line_tags(char *s, int64_t *t, char **rest) {
	size_t n = 0;
	size_t used;
	while (n < MAX_TAGS && (used = time_tag(s, &t[n])) != 0) {
		s += used;
		n++;
	}
	while (is_space(*s))
		s++;
	*rest = s;
	return n;
}

static void trim_end(char *s) {
	size_t n = strlen(s);
	while (n > 0 && is_space(s[n - 1]))
		s[--n] = '\0';
}

static int by_time(const void *a, const void *b) {
	const lrc_line_t *x = a, *y = b;
	if (x->ms != y->ms)
		return x->ms < y->ms ? -1 : 1;
	/* Equal times keep file order: the text pointers rise through the buffer. */
	return x->text < y->text ? -1 : x->text > y->text ? 1 : 0;
}

/* An offset is held to an hour either way: strtol saturates at LONG_MIN/MAX, and a time less that would overflow. */
#define OFFSET_MAX_MS 3600000

/* "[offset:+500]" at s: true with its value in ms. */
static bool offset_tag(const char *s, int64_t *ms) {
	if (strncmp(s, "[offset:", 8) != 0)
		return false;
	char *end;
	long v = strtol(s + 8, &end, 10);
	if (end == s + 8 || *end != ']')
		return false;
	*ms = v < -OFFSET_MAX_MS ? -OFFSET_MAX_MS : v > OFFSET_MAX_MS ? OFFSET_MAX_MS : v;
	return true;
}

bool lrc_parse(const char *text, size_t len, lrc_t *out) {
	memset(out, 0, sizeof *out);
	/* A UTF-8 byte order mark (as some taggers and editors write) is not text. */
	if (len >= 3 && memcmp(text, "\xef\xbb\xbf", 3) == 0) {
		text += 3;
		len -= 3;
	}
	if (len > LRC_MAX_BYTES)
		len = LRC_MAX_BYTES;
	size_t n = 0;
	while (n < len && text[n] != '\0')
		n++;
	out->buf = malloc(n + 1);
	out->lines = malloc(LRC_MAX_LINES * sizeof *out->lines);
	char **starts = malloc((n + 1) * sizeof *starts); /* a line is at least one byte */
	if (!out->buf || !out->lines || !starts) {
		free(starts);
		lrc_free(out);
		return false;
	}
	memcpy(out->buf, text, n);
	out->buf[n] = '\0';

	/* Split in place, and count for the half rule: lines that start with a time tag against the other non-empty
	 * lines (metadata tags count for neither). */
	size_t nl = 0, timed = 0, nonempty = 0;
	int64_t t[MAX_TAGS], offset = 0, v;
	char *p = out->buf, *line, *rest;
	while ((line = next_line(&p)) != NULL) {
		starts[nl++] = line;
		if (line_tags(line, t, &rest) > 0) {
			timed++;
			nonempty++;
		} else if (offset_tag(rest, &v)) {
			offset = v;
		} else if (*rest != '\0' && meta_tag(rest) == 0) {
			nonempty++;
		}
	}
	out->synced = timed > 0 && timed * 2 >= nonempty;

	for (size_t i = 0; i < nl && out->n < LRC_MAX_LINES; i++) {
		line = starts[i];
		if (!out->synced) {
			trim_end(line);
			out->lines[out->n].ms = -1;
			out->lines[out->n].text = line;
			out->n++;
			continue;
		}
		size_t nt = line_tags(line, t, &rest);
		strip_word_tags(rest);
		while (is_space(*rest))
			rest++;
		trim_end(rest);
		for (size_t k = 0; k < nt && out->n < LRC_MAX_LINES; k++) {
			out->lines[out->n].ms = t[k] - offset < 0 ? 0 : t[k] - offset;
			out->lines[out->n].text = rest;
			out->n++;
		}
	}
	free(starts);
	if (out->synced)
		qsort(out->lines, out->n, sizeof *out->lines, by_time);
	return true;
}

void lrc_free(lrc_t *l) {
	free(l->lines);
	free(l->buf);
	memset(l, 0, sizeof *l);
}

long lrc_line_at(const lrc_t *l, int64_t ms) {
	long lo = 0, hi = (long)l->n; /* the first line after ms */
	if (!l->synced)
		return -1;
	while (lo < hi) {
		long mid = lo + (hi - lo) / 2;
		if (l->lines[mid].ms <= ms)
			lo = mid + 1;
		else
			hi = mid;
	}
	return lo - 1;
}
