/* Which rows of a long list are bound to the pool of row objects. Pure. */
#ifndef R1_UI_VWINDOW_H
#define R1_UI_VWINDOW_H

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

#endif
