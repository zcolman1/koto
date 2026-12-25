/* A swipe on a track in a list: right plays it next (behind others lined up so), left makes it a favourite (or no more one). The band
 * beside the row (rowact.h) says which before the finger lets go, and the row springs back. A finger that turns round
 * takes the row through its place to the other side, and the other action.
 *
 * Only a press on the title begins one, what is right of it included: on the cover or the number before it a swipe is
 * the page's (Back, Forward), as everywhere else on the page. Where a swipe left opens Now Playing (nav_np_swipe), one
 * from the duration still does. */
#ifndef R1_UI_TRACKSWIPE_H
#define R1_UI_TRACKSWIPE_H

#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"
#include "src/library/library.h"

/* Settings > Lists and gestures: on unless "0", read at each press. */
#define TRACKSWIPE_PREF "gesture.track_actions"

typedef struct {
	bool (*track)(lv_obj_t *row, lib_track_t *out); /* the track the row shows now; false: none, the swipe is the page's */
	void (*changed)(void); /* a favourite was saved and the row is back in its place; may be NULL */
} trackswipe_row_t;

/* A row of a vlist takes the swipes; its children in the order of rows.h (1 the title, 3 the duration). The table
 * keeps the pointer. */
void trackswipe_row(lv_obj_t *row, const trackswipe_row_t *def);

/* Search can replace a result at the same index while the row is being dragged. */
void trackswipe_rebind(lv_obj_t *row);

/* nav's: a press begins (a row still on its way back is put there), and every reading of it that is the page's. True
 * while the touch is a row's: the page's own swipe does not hear it. */
void trackswipe_press(void);
bool trackswipe_touch(bool pressed, int32_t x, int32_t y, uint32_t now);
/* The touch is taken away: the row goes back and nothing is done. */
void trackswipe_cancel(void);

#endif
