/* A virtualised list: a fixed pool of row objects over a scroll container
 * sized for n rows. Rows are made once and only re-bound as they scroll. */
#ifndef R1_UI_VLIST_H
#define R1_UI_VLIST_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "lvgl.h"
#include "src/ui/kit.h"

/* A vlist's content ends this far past its last row unless vlist_set_bottom_pad says otherwise, so at
 * the end of the list the last row clears the mini player's card (spec 6.7). Also while the card is hidden, but not
 * when there is none (kit_set_mini_place). */
#define VLIST_BOTTOM_PAD kit_bottom_pad()

typedef struct vlist vlist_t;

/* The pool is ceil(view_h / row_h) + 2 rows, where view_h is the parent's
 * height (give the parent its size first). make_row builds one empty row;
 * the vlist sizes and places it. bind_row fills a row for an index. */
vlist_t *vlist_create(lv_obj_t *parent, int32_t row_h, int32_t header_h, lv_obj_t *(*make_row)(void *ud, lv_obj_t *parent),
		void (*bind_row)(void *ud, lv_obj_t *row, size_t index), void *ud);
/* Deletes the list's objects and frees it. */
void vlist_destroy(vlist_t *);
/* Container header_h tall that scrolls with the rows; NULL when header_h is 0. */
lv_obj_t *vlist_header(vlist_t *);
void vlist_set_count(vlist_t *, size_t n);
/* Right after vlist_create: up to max (8 at most) rows of the list may be short_h tall, not row_h. Makes the
 * rows the pool then needs more, so none is made while scrolling. False (out of memory): the rows stay row_h tall. */
bool vlist_set_short_h(vlist_t *, int32_t short_h, size_t max);
/* vlist_set_count, with the rows at at[0..k), ascending, short_h tall. vlist_set_count leaves none short. */
void vlist_set_count_short(vlist_t *, size_t n, const size_t *at, size_t k);
/* The space past the last row, for a page with no mini player under it: pad, whatever VLIST_BOTTOM_PAD is. */
void vlist_set_bottom_pad(vlist_t *, int32_t pad);
/* VLIST_BOTTOM_PAD and extra more (0 at first), for something of the page's own under the rows. */
void vlist_set_bottom_extra(vlist_t *, int32_t extra);
/* After kit_set_mini_place: every live list's space past its last row, unless it has its own, and its bar's column. */
void vlist_bottom_changed(void);
/* The header's height changed (a page whose header follows its contents): the rows move with it. */
void vlist_set_header_h(vlist_t *, int32_t header_h);
/* Re-binds every visible row (data changed). */
void vlist_rebind(vlist_t *);
/* Re-binds the visible rows whose index match says, for a page whose binding queries (the rest stay as they are). */
void vlist_rebind_if(vlist_t *, bool (*match)(void *ud, size_t index));
/* vlist_rebind on every live list, shown or not, as after an appearance switch. */
void vlist_rebind_all(void);
/* Reserves a column beside the rows, leaving the scrolling header full width.
 * A changed inset resizes the existing pool, without allocating or binding:
 * rows that place labels when bound (grouped rows) need the caller's rebind,
 * which follows anyway once the query that changed the inset is applied. */
void vlist_set_right_inset(vlist_t *, int32_t inset);
int32_t vlist_scroll_y(vlist_t *);
void vlist_scroll_to(vlist_t *, int32_t y);
/* Puts row `index` at the top, clamped to the end of the list (its bottom pad in view); index 0 is
 * the very top (the header too). */
void vlist_scroll_to_index(vlist_t *, size_t index);
/* As above, for an item offset in a grid: lands on its containing row. */
void vlist_scroll_to_item(vlist_t *, size_t item, size_t columns);
/* Hides or shows the list: its scroller and its fast-scroll bar's column together (shown again, the bar keeps
 * its own rules). */
void vlist_set_hidden(vlist_t *, bool hidden);
/* The scrolling container, for its scroll events. */
lv_obj_t *vlist_scroller(vlist_t *);
/* The index the vlist last bound to this row. */
size_t vlist_index_of(lv_obj_t *row);

/* The fast-scroll bar: a column AZSTRIP_W wide at the parent's right edge (a sibling of the scroller), shown
 * while the rows run past 3 views and hidden again below 2. Beside a list it narrows the rows; an overlay (a
 * cover grid) sits on the strip's pill over full-width rows. label writes the bubble's text for row index;
 * NULL gives "1,240 / 4,083" (the top row's place, from 1, and the count). Off until this is called. */
void vlist_set_fastscroll(vlist_t *, void (*label)(void *ud, size_t index, char *buf, size_t cap), void *ud);
/* False while the page's A-Z strip shows: the two never show together. */
void vlist_set_fastscroll_allowed(vlist_t *, bool allowed);
/* Rows with controls at their right edge (drag handles): while the bar shows, in any mode, they give it AZSTRIP_ROWS_W,
 * and only the right FS_CLEAR_W of its column takes touches, so a press on a handle's icon is never the bar's. */
enum { FS_CLEAR_W = 32 };
void vlist_set_fastscroll_clear(vlist_t *, bool clear);
void vlist_set_fastscroll_overlay(vlist_t *, bool overlay, bool autohide);
/* The bar's column runs to the parent's bottom (no mini player under the list: a sheet, the recap) rather than
 * ending above the mini player. Off by default. */
void vlist_set_fastscroll_to_bottom(vlist_t *, bool to_bottom);
/* A clickable part of the header that is no button (the Show page's head, for its hold): under the column, a
 * press on it is the bar's, as on the header's plain parts. */
void vlist_set_fastscroll_over(vlist_t *, lv_obj_t *part);
/* After the ui.fastscroll pref changes. */
void vlist_fastscroll_refresh_all(void);
/* Now Playing covers the page: an auto-hiding overlay goes at once. */
void vlist_fastscroll_hide_now_all(void);
/* A shown bar's column (an overlay's only while revealed) on a live list whose scroller is visible holds this
 * screen point, and no button of the list's header lies under it (the column leaves those their taps): nav's page
 * swipe. A page under a sheet stays visible to LVGL, so a sheet asks of its own lists
 * with vlist_fastscroll_hit. */
bool vlist_fastscroll_at(int32_t x, int32_t y);
/* As vlist_fastscroll_at, for this one list. */
bool vlist_fastscroll_hit(vlist_t *, int32_t x, int32_t y);
/* verify: one "fsbar:" line per live list whose scroller is visible. */
void vlist_fastscroll_dump(void);

#endif
