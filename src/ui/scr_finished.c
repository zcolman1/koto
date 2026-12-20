#include "src/ui/scr_finished.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "src/core/lang.h"
#include "src/core/prefs.h"
#include "src/ui/azstrip.h"
#include "src/ui/bookprog.h"
#include "src/ui/fmt.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/kit.h"
#include "src/ui/nav.h"
#include "src/ui/rowcache.h"
#include "src/ui/rows.h"
#include "src/ui/scr_books.h"
#include "src/ui/theme.h"
#include "src/ui/ui.h"
#include "src/ui/vlist.h"

#define LINE_BAND_H 40 /* the "this year · in all" line's band under the large title */

/* One of the two views, as on the Audiobooks page: each list's header holds its own title and line. */
typedef struct {
	lv_obj_t *body, *line;
	vlist_t *list;
} view_t;

static struct {
	nav_screen_t scr;
	view_t grid, list;
	lv_obj_t *header, *toggle_label;
	rowcache_t *cache;
	bool grid_shown;
	size_t count; /* the finished books listed */
} s;

static view_t *active(void) {
	return s.grid_shown ? &s.grid : &s.list;
}

static size_t fetch(void *ud, size_t offset, size_t limit, void *out) {
	(void)ud;
	return ui_library() ? library_shelf_books(ui_library(), LIB_SHELF_FINISHED, offset, limit, out) : 0;
}

/* The cover grid's fast-scroll bubble: the place of the top row's first book. */
static void on_grid_label(void *ud, size_t row, char *buf, size_t cap) {
	(void)ud;
	fmt_place(buf, cap, row * 2 + 1, s.count);
}

static void make_list(view_t *v, bool grid) {
	int32_t header_h = KIT_LARGE_TITLE_H + LINE_BAND_H;
	v->list = grid ? vlist_create(v->body, ROWS_GRID_H, header_h, books_make_pair, books_bind_pair, s.cache)
				   : vlist_create(v->body, KIT_ROW_BOOK_H, header_h, books_make_row, books_bind_row, s.cache);
	if (grid) vlist_set_fastscroll_overlay(v->list, true, azstrip_autohide()); /* on the covers, as Albums' strip */
	vlist_set_fastscroll(v->list, grid ? on_grid_label : NULL, NULL);
	lv_obj_t *header = vlist_header(v->list);
	kit_large_title(header, tr("Finished"), 0);
	v->line = kit_label(header, type_secondary, ROLE_TEXT_DIM, 480 - 2 * KIT_MARGIN);
	lv_obj_set_pos(v->line, KIT_MARGIN, KIT_LARGE_TITLE_H);
}

static size_t finished_count(void) {
	return ui_library() ? library_shelf_count(ui_library(), LIB_SHELF_FINISHED) : 0;
}

/* Still on top and still empty: back to the Audiobooks page. */
static void back_if_empty(void *ud) {
	(void)ud;
	if (nav_current_id() == SCR_FINISHED && !nav_preview() && finished_count() == 0) nav_back();
}

/* The line and the rows of the shown view. With no finished book (its last one started again) the page
 * goes back, once the show or the change that emptied it is done (not from a swipe's preview). */
static void refresh(void) {
	library_t *lib = ui_library();
	size_t all = finished_count();
	if (all == 0 && !nav_preview()) lv_async_call(back_if_empty, NULL);
	size_t year = lib ? library_finished_since(lib, bookprog_year_start((int64_t)time(NULL))) : 0;
	char line[256], ny[96], na[96];
	snprintf(ny, sizeof ny, trn("%zu this year", "%zu this year", (long)year), year);
	snprintf(na, sizeof na, trn("%zu in all", "%zu in all", (long)all), all);
	snprintf(line, sizeof line, "%s \xc2\xb7 %s", ny, na);
	rowcache_clear(s.cache);
	s.count = all;
	view_t *v = active();
	lv_label_set_text(v->line, line);
	vlist_set_count(v->list, s.grid_shown ? (all + 1) / 2 : all);
}

/* Only the view in use is visible; the grid's list is made the first time it is shown. */
static void show_view(void) {
	if (s.grid_shown && !s.grid.list) make_list(&s.grid, true);
	lv_obj_add_flag(s.grid_shown ? s.list.body : s.grid.body, LV_OBJ_FLAG_HIDDEN);
	lv_obj_remove_flag(active()->body, LV_OBJ_FLAG_HIDDEN);
	if (s.grid.list) vlist_set_fastscroll_overlay(s.grid.list, true, azstrip_autohide()); /* the pref may have changed */
	nav_header_track(s.header, vlist_scroller(active()->list));
	lv_label_set_text(s.toggle_label, s.grid_shown ? ICON_LIST : ICON_SQUARES_FOUR); /* the view it switches to */
}

/* The other view, from the top; the choice is the Audiobooks page's too. */
static void on_toggle(lv_event_t *e) {
	(void)e;
	s.grid_shown = !s.grid_shown;
	prefs_set("books.view", s.grid_shown ? "grid" : "list");
	show_view();
	refresh();
	vlist_scroll_to(active()->list, 0);
}

static void show(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	s.grid_shown = strcmp(prefs_get("books.view", "list"), "grid") == 0;
	show_view();
	refresh();
	vlist_scroll_to(active()->list, scroll_y);
}

static int32_t scroll_y(void) {
	return vlist_scroll_y(active()->list);
}

/* The scan moved, or a book's place did: a book begun again leaves the shelf. */
static void changed(void) {
	if (!lv_obj_has_flag(s.scr.root, LV_OBJ_FLAG_HIDDEN)) refresh();
}

static void art_ready(void) {
	vlist_rebind(active()->list);
}

void finished_page_create(void) {
	lv_obj_t *root = nav_make_root();
	s.scr = (nav_screen_t){
		.root = root,
		.show = show,
		.scroll_y = scroll_y,
		.library_changed = changed,
		.art_ready = art_ready,
		.book_saved = changed,
	};
	s.header = nav_header(root, tr("Finished"), true);
	nav_header_set_large_title(s.header, true);
	nav_header_set_right(s.header, KIT_BAR_TARGET); /* the toggle */
	s.toggle_label = lv_obj_get_child(kit_icon_button(s.header, ICON_SQUARES_FOUR, 480 - KIT_BAR_TARGET, 0, on_toggle, NULL), 0);
	s.cache = rowcache_create(sizeof(lib_book_t), 32, 4, fetch, NULL);
	s.grid.body = rows_body(root);
	s.list.body = rows_body(root);
	make_list(&s.list, false);
	show_view();
	nav_register(SCR_FINISHED, &s.scr);
}
