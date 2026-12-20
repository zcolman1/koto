#include "src/ui/fsmath.h"

/* len = max(min_len, track_h * view_h / content_h), capped at track_h; y is
 * the scroll's share of the free track, clamped. No range (content <= view)
 * gives a full-track thumb at 0. */
fs_thumb_t fs_thumb(int32_t view_h, int32_t content_h, int32_t scroll_y, int32_t track_h, int32_t min_len) {
	fs_thumb_t t = {0, track_h > 0 ? track_h : 0};
	int64_t range = (int64_t)content_h - view_h;
	if (range <= 0 || track_h <= 0 || view_h <= 0)
		return t;
	int64_t len = (int64_t)track_h * view_h / content_h;
	if (len < min_len)
		len = min_len;
	if (len > track_h)
		len = track_h;
	int64_t s = scroll_y < 0 ? 0 : scroll_y > range ? range : scroll_y;
	t.len = (int32_t)len;
	t.y = (int32_t)((track_h - len) * s / range);
	return t;
}

/* scroll = (finger_y - len / 2) * range / (track_h - len), clamped to [0, range]. */
int32_t fs_scroll_for(int32_t finger_y, int32_t track_h, int32_t thumb_len, int32_t view_h, int32_t content_h) {
	int64_t range = (int64_t)content_h - view_h;
	int64_t free_h = (int64_t)track_h - thumb_len;
	if (range <= 0 || free_h <= 0)
		return 0;
	int64_t s = ((int64_t)finger_y - thumb_len / 2) * range / free_h;
	return (int32_t)(s < 0 ? 0 : s > range ? range : s);
}

/* scroll = scroll0 + dy * range / (track_h - len), clamped to [0, range]: the thumb moves as the finger does. */
int32_t fs_scroll_moved(int32_t scroll0, int32_t dy, int32_t track_h, int32_t thumb_len, int32_t view_h, int32_t content_h) {
	int64_t range = (int64_t)content_h - view_h;
	int64_t free_h = (int64_t)track_h - thumb_len;
	if (range <= 0 || free_h <= 0)
		return 0;
	int64_t s = (int64_t)scroll0 + (int64_t)dy * range / free_h;
	return (int32_t)(s < 0 ? 0 : s > range ? range : s);
}

/* Hysteresis: appears above 3 views of rows, goes away below 2. */
bool fs_shown(bool was_shown, int32_t view_h, int64_t rows_h) {
	if (rows_h > 3 * (int64_t)view_h)
		return true;
	if (rows_h < 2 * (int64_t)view_h)
		return false;
	return was_shown;
}
