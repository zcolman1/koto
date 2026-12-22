#include "src/ui/vwindow.h"

vwindow_t vwindow_of(int32_t scroll_y, int32_t view_h, int32_t header_h, int32_t row_h, size_t n, size_t pool) {
	(void)view_h;
	vwindow_t w = {0, n < pool ? n : pool};
	int32_t off = scroll_y - header_h;
	if (off > 0 && row_h > 0)
		w.first = (size_t)(off / row_h);
	if (w.first > n - w.count)
		w.first = n - w.count;
	return w;
}

bool vshorts_has(const vshorts_t *s, size_t i) {
	for (size_t k = 0; k < s->n; k++)
		if (s->at[k] == i) return true;
	return false;
}

int64_t vshorts_y(const vshorts_t *s, int32_t row_h, size_t i) {
	int64_t y = (int64_t)i * row_h;
	for (size_t k = 0; k < s->n && s->at[k] < i; k++) y -= s->delta;
	return y;
}

size_t vshorts_row(const vshorts_t *s, int32_t row_h, int32_t y) {
	if (y <= 0) return 0;
	int64_t at = y; /* y, had the short rows above it been row_h tall */
	for (size_t k = 0; k < s->n; k++) {
		int64_t top = (int64_t)s->at[k] * row_h;
		if (at < top) break;
		if (at < top + row_h - s->delta) return s->at[k];
		at += s->delta;
	}
	return (size_t)(at / row_h);
}
