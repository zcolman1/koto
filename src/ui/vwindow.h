/* Which rows of a long list are bound to the pool of row objects. Pure. */
#ifndef R1_UI_VWINDOW_H
#define R1_UI_VWINDOW_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
	size_t first, count;
} vwindow_t;

/* Row i sits at y = header_h + i * row_h and lives in pool slot i % pool.
 * first = floor(max(0, scroll_y - header_h) / row_h), clamped to n - count;
 * count = min(pool, n). view_h is unused by the arithmetic (the pool already
 * covers the view) but kept so callers state what they sized the pool for. */
vwindow_t vwindow_of(int32_t scroll_y, int32_t view_h, int32_t header_h, int32_t row_h, size_t n, size_t pool);

/* A list's few shorter rows (section headings): row at[k], ascending, is row_h - delta tall. All zero: none. */
#define VSHORTS_MAX 8
typedef struct {
	size_t at[VSHORTS_MAX], n;
	int32_t delta;
} vshorts_t;
bool vshorts_has(const vshorts_t *s, size_t i);
/* Row i's top, from row 0's: i * row_h less delta for each short row before it. For i the count, the rows' height. */
int64_t vshorts_y(const vshorts_t *s, int32_t row_h, size_t i);
/* The row at y from row 0's top (0 above it; past the end when y is). */
size_t vshorts_row(const vshorts_t *s, int32_t row_h, int32_t y);

#endif
