#include "src/ui/recents.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "src/core/utf8.h"

/* Entry text[0..len) trimmed into out; false for one that is not kept. */
static bool clean(const char *text, size_t len, char out[LIB_SEARCH_MAX_BYTES + 1]) {
	while (len && *text == ' ') {
		text++;
		len--;
	}
	while (len && text[len - 1] == ' ') len--;
	if (!len || len > LIB_SEARCH_MAX_BYTES || !utf8_valid((const uint8_t *)text, len)) return false;
	for (size_t i = 0; i < len; i++)
		if ((unsigned char)text[i] < 0x20 || text[i] == 0x7f) return false;
	memcpy(out, text, len);
	out[len] = '\0';
	return true;
}

static size_t find(const recents_t *r, const char *q) {
	size_t i = 0;
	while (i < r->n && strcasecmp(r->q[i], q) != 0) i++; /* the C locale: ASCII */
	return i;
}

void recents_parse(recents_t *r, const char *line) {
	r->n = 0;
	while (r->n < RECENTS_MAX) {
		size_t len = strcspn(line, "\t");
		char *q = r->q[r->n];
		if (clean(line, len, q) && find(r, q) == r->n) r->n++;
		if (!line[len]) break;
		line += len + 1;
	}
}

bool recents_add(recents_t *r, const char *query) {
	char q[LIB_SEARCH_MAX_BYTES + 1];
	if (!clean(query, strlen(query), q)) return false;
	if (r->n && strcmp(r->q[0], q) == 0) return false;
	size_t i = find(r, q);
	if (i == r->n) {
		if (r->n < RECENTS_MAX) r->n++;
		else i--;
	}
	memmove(r->q[1], r->q[0], i * sizeof r->q[0]);
	strcpy(r->q[0], q);
	return true;
}

void recents_line(const recents_t *r, char *out, size_t cap) {
	size_t at = 0;
	out[0] = '\0';
	for (size_t i = 0; i < r->n && at < cap; i++) at += (size_t)snprintf(out + at, cap - at, "%s%s", i ? "\t" : "", r->q[i]);
}
