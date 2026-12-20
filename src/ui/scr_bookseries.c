#include "src/ui/scr_bookseries.h"

#include <stdio.h>
#include <string.h>

#include "src/core/lang.h"
#include "src/ui/azstrip.h"
#include "src/ui/fmt.h"
#include "src/ui/kit.h"
#include "src/ui/nav.h"
#include "src/ui/rowcache.h"
#include "src/ui/rows.h"
#include "src/ui/scr_books.h"
#include "src/ui/ui.h"
#include "src/ui/vlist.h"

#define STATE_SEP '\x1f' /* a series page's state: the key, this, the name (as the author page's) */

/* One series' page. */
static struct {
	nav_screen_t scr;
	lv_obj_t *header;
	vlist_t *list;
	rowcache_t *cache;
	char key[64], name[128]; /* the series and its name, as the Series tab spelled it: its route state */
	size_t count;
} pg;

/* ---- a series ---- */

static size_t page_fetch(void *ud, size_t offset, size_t limit, void *out) {
	(void)ud;
	return ui_library() ? library_series_books(ui_library(), pg.key, offset, limit, out) : 0;
}

/* A state's key: up to its separator. */
static void state_key(const char *state, char *key, size_t cap) {
	const char *sep = state ? strchr(state, STATE_SEP) : NULL;
	snprintf(key, cap, "%.*s", (int)(sep ? (size_t)(sep - state) : (state ? strlen(state) : 0)), state ? state : "");
}

static bool page_available(intptr_t arg, const char *state) {
	(void)arg;
	char key[sizeof pg.key];
	state_key(state, key, sizeof key);
	return ui_library() && key[0] && library_series_book_count(ui_library(), key) > 0;
}

static void page_restore(const char *state) {
	const char *sep = state ? strchr(state, STATE_SEP) : NULL;
	state_key(state, pg.key, sizeof pg.key);
	snprintf(pg.name, sizeof pg.name, "%s", sep ? sep + 1 : "");
}

static void page_save(char *out, size_t cap) {
	snprintf(out, cap, "%s%c%s", pg.key, STATE_SEP, pg.name);
}

/* Still on top and still empty: back (to Audiobooks). */
static void page_back_if_empty(void *ud) {
	(void)ud;
	if (nav_current_id() == SCR_BOOK_SERIES && !nav_preview() && !page_available(0, pg.key)) nav_back();
}

static void page_refresh(void) {
	size_t n = ui_library() ? library_series_book_count(ui_library(), pg.key) : 0;
	if (n == 0 && !nav_preview()) lv_async_call(page_back_if_empty, NULL);
	rowcache_clear(pg.cache);
	pg.count = n;
	vlist_set_count(pg.list, n);
}

static void page_show(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	nav_header_set_title(pg.header, pg.name); /* the name the Series tab showed (its most common spelling) */
	page_refresh();
	vlist_scroll_to(pg.list, scroll_y);
}

static int32_t page_scroll_y(void) {
	return vlist_scroll_y(pg.list);
}

static void page_changed(void) {
	if (!lv_obj_has_flag(pg.scr.root, LV_OBJ_FLAG_HIDDEN)) page_refresh();
}

static void page_art_ready(void) {
	vlist_rebind(pg.list);
}

void bookseries_pages_create(void) {
	lv_obj_t *root = nav_make_root();
	pg.scr = (nav_screen_t){
		.root = root,
		.show = page_show,
		.scroll_y = page_scroll_y,
		.library_changed = page_changed,
		.art_ready = page_art_ready,
		.book_saved = page_changed,
		.save_state = page_save,
		.restore_state = page_restore,
		.available = page_available,
	};
	pg.header = nav_header(root, tr("Series"), true);
	pg.cache = rowcache_create(sizeof(lib_book_t), 32, 4, page_fetch, NULL);
	pg.list = vlist_create(rows_body(root), KIT_ROW_BOOK_H, 0, books_make_lead_row, books_bind_lead_row, pg.cache);
	vlist_set_fastscroll(pg.list, NULL, NULL);
	nav_header_track(pg.header, vlist_scroller(pg.list));
	nav_register(SCR_BOOK_SERIES, &pg.scr);
}
