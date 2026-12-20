/* The fast-scroll bar's arithmetic: thumb geometry, finger -> scroll, show/hide. Pure. */
#ifndef R1_UI_FSMATH_H
#define R1_UI_FSMATH_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
	int32_t y, len;
} fs_thumb_t;

/* The thumb in a column track_h tall, for content content_h tall (scroll range content_h - view_h). */
fs_thumb_t fs_thumb(int32_t view_h, int32_t content_h, int32_t scroll_y, int32_t track_h, int32_t min_len);

/* The scroll y that puts the thumb's centre under finger_y, clamped to [0, content_h - view_h]. */
int32_t fs_scroll_for(int32_t finger_y, int32_t track_h, int32_t thumb_len, int32_t view_h, int32_t content_h);

/* For a press that began on the thumb, at scroll0: the scroll y once the finger has moved dy from where it
 * pressed, the thumb keeping its place under the finger (no jump at the press, however far off centre it
 * landed), clamped to [0, content_h - view_h]. */
int32_t fs_scroll_moved(int32_t scroll0, int32_t dy, int32_t track_h, int32_t thumb_len, int32_t view_h, int32_t content_h);

/* Shown above 3 views of rows, hidden below 2, else was_shown. */
bool fs_shown(bool was_shown, int32_t view_h, int64_t rows_h);

#endif
