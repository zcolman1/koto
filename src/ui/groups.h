/* The rows of an album-grouped track list: one header row per group, then
 * that group's tracks. Groups with no tracks have no rows. Pure. */
#ifndef R1_UI_GROUPS_H
#define R1_UI_GROUPS_H

#include <stdbool.h>
#include <stddef.h>

typedef struct {
	size_t n, rows; /* kept groups, and rows in all */
	size_t *group;	/* by kept group: the caller's index of it */
	size_t *start;	/* by kept group: its header's row */
	size_t *before; /* by kept group: tracks in the groups before it */
	unsigned char *first; /* by kept group: the first byte of its sort key */
} groups_t;

/* counts[i] tracks in group i, whose sort key starts with first[i] (groups in key
 * order). False when out of memory. */
bool groups_build(groups_t *g, const size_t *counts, const unsigned char *first, size_t n);
void groups_free(groups_t *g);
size_t groups_rows(const groups_t *g);
size_t groups_count(const groups_t *g);
/* The group a row belongs to (the caller's index) and, for a track row, the
 * track's place in it. True for a header row (offset 0). */
bool groups_locate(const groups_t *g, size_t row, size_t *group, size_t *offset);
/* A track row's place among all the tracks, headers not counted (the play position). */
size_t groups_track_index(const groups_t *g, size_t row);
/* The header row of the first group whose key starts at or after the letter ('#' is
 * before all); the last header when none does; 0 without groups. */
size_t groups_row_of_letter(const groups_t *g, char letter);

#endif
