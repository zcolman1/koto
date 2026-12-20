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
