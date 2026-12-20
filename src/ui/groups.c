#include "src/ui/groups.h"

#include <stdlib.h>

bool groups_build(groups_t *g, const size_t *counts, const unsigned char *first, size_t n) {
	*g = (groups_t){0};
	g->group = malloc((n + 1) * sizeof *g->group);
	g->start = malloc((n + 1) * sizeof *g->start);
	g->before = malloc((n + 1) * sizeof *g->before);
	g->first = malloc(n + 1);
	if (!g->group || !g->start || !g->before || !g->first) {
		groups_free(g);
		return false;
	}
	size_t tracks = 0;
	for (size_t i = 0; i < n; i++) {
		if (counts[i] == 0)
			continue;
		g->group[g->n] = i;
		g->start[g->n] = g->rows;
		g->before[g->n] = tracks;
		g->first[g->n] = first[i];
		g->n++;
		g->rows += 1 + counts[i];
		tracks += counts[i];
	}
	return true;
}

void groups_free(groups_t *g) {
	free(g->group);
	free(g->start);
	free(g->before);
	free(g->first);
	*g = (groups_t){0};
}

size_t groups_rows(const groups_t *g) {
	return g->rows;
}

size_t groups_count(const groups_t *g) {
	return g->n;
}

/* The kept group holding a row: the last whose header is at or above it. */
static size_t kept_of(const groups_t *g, size_t row) {
	size_t lo = 0, hi = g->n;
	while (hi - lo > 1) {
		size_t mid = (lo + hi) / 2;
		if (g->start[mid] <= row)
			lo = mid;
		else
			hi = mid;
	}
	return lo;
}

bool groups_locate(const groups_t *g, size_t row, size_t *group, size_t *offset) {
	if (g->n == 0 || row >= g->rows) {
		*group = *offset = 0;
		return false;
	}
	size_t k = kept_of(g, row);
	*group = g->group[k];
	*offset = row == g->start[k] ? 0 : row - g->start[k] - 1;
	return row == g->start[k];
}

size_t groups_track_index(const groups_t *g, size_t row) {
	if (g->n == 0 || row >= g->rows)
		return 0;
	size_t k = kept_of(g, row);
	return g->before[k] + (row > g->start[k] ? row - g->start[k] - 1 : 0);
}

size_t groups_row_of_letter(const groups_t *g, char letter) {
	if (g->n == 0)
		return 0;
	if (letter < 'a' || letter > 'z')
		return 0;
	for (size_t k = 0; k < g->n; k++)
		if (g->first[k] >= (unsigned char)letter)
			return g->start[k];
	return g->start[g->n - 1];
}
