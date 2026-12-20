#include "src/ui/fmt.h"
#include "src/ui/scr_bookauthors.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "src/core/lang.h"
#include "src/ui/azstrip.h"
#include "src/ui/bookhold.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/groups.h"
#include "src/ui/kit.h"
#include "src/ui/nav.h"
#include "src/ui/rowcache.h"
#include "src/ui/rows.h"
#include "src/ui/scr_books.h"
#include "src/ui/theme.h"
#include "src/ui/ui.h"
#include "src/ui/vlist.h"

#define STATE_SEP '\x1f' /* the author page's state: the key, this, the name */

/* ---- an author's books ---------------------------------------------------------------------------- */

typedef struct {
	char name[128];
} group_name_t;

static struct {
	nav_screen_t scr;
	lv_obj_t *header;
	vlist_t *list;
	rowcache_t *cache;
	char key[64], name[128];
	size_t books;
	groups_t groups; /* the series (and the other books) as header rows; none without a series */
	group_name_t *names;
	bool grouped;
	int32_t title_x, title_y; /* the book row's title, which a header row moves */
} ap;

static size_t author_fetch(void *ud, size_t offset, size_t limit, void *out) {
	(void)ud;
	return ui_library() ? library_author_books(ui_library(), ap.key, offset, limit, out) : 0;
}

static void free_groups(void) {
	groups_free(&ap.groups);
	free(ap.names);
	ap.names = NULL;
	ap.grouped = false;
}

/* The author's books come grouped by series (A-Z) and then the others; each run of one series_key is a section.
 * An author with no series book has no sections. */
static void build_groups(void) {
	free_groups();
	library_t *lib = ui_library();
	if (!lib || !ap.books) return;
	enum { CHUNK = 64 };
	lib_book_t *buf = malloc(CHUNK * sizeof *buf);
	size_t *counts = malloc(ap.books * sizeof *counts);
	unsigned char *first = malloc(ap.books);
	group_name_t *names = malloc(ap.books * sizeof *names);
	size_t runs = 0;
	bool any_series = false;
	char last[64] = "";
	if (buf && counts && first && names) {
		/* No more than the ap.books counted, which size the arrays: a scan committing between the count and a chunk
		 * (a re-read's batches) may have added books since; the next refresh counts them. */
		for (size_t off = 0; off < ap.books; off += CHUNK) {
			size_t got = library_author_books(lib, ap.key, off, CHUNK, buf);
			if (got > ap.books - off) got = ap.books - off;
			for (size_t i = 0; i < got; i++) {
				if (runs == 0 || strcmp(last, buf[i].series_key) != 0) {
					snprintf(last, sizeof last, "%s", buf[i].series_key);
					counts[runs] = 0;
					first[runs] = (unsigned char)buf[i].series_key[0];
					snprintf(names[runs].name, sizeof names[runs].name, "%s", buf[i].series_key[0] ? buf[i].series : tr("Other books"));
					if (buf[i].series_key[0]) any_series = true;
					runs++;
				}
				counts[runs - 1]++;
			}
			if (!got || off + got >= ap.books) break;
		}
	}
	if (any_series && groups_build(&ap.groups, counts, first, runs)) {
		ap.names = names;
		ap.grouped = true;
		names = NULL;
	}
	free(buf);
	free(counts);
	free(first);
	free(names);
}

/* What a row is: a section header (true, its group) or a book (false, its index among the author's books). */
static bool locate(size_t row, size_t *group, size_t *book) {
	if (!ap.grouped) {
		*book = row;
		return false;
	}
	size_t off;
	if (groups_locate(&ap.groups, row, group, &off)) return true;
	*book = groups_track_index(&ap.groups, row);
	return false;
}

static const lib_book_t *row_book(lv_obj_t *row) {
	size_t g, b;
	if (locate(vlist_index_of(row), &g, &b)) return NULL;
	return rowcache_get(ap.cache, b);
}

static void on_book_tap(lv_event_t *e) {
	const lib_book_t *b = row_book(lv_event_get_current_target_obj(e));
	if (b && ui_actions() && ui_actions()->play_book) ui_actions()->play_book(b->key);
}

static void on_book_hold(lv_event_t *e) {
	const lib_book_t *b = row_book(lv_event_get_current_target_obj(e));
	if (b) bookhold_open(b);
}

static lv_obj_t *make_book(void *ud, lv_obj_t *parent) {
	(void)ud;
	/* The usual book row; its tap and hold are ours, for the shifted index (books_make_lead_row's read the cache at
	 * the vlist index). */
	lv_obj_t *r = rows_make_book(NULL, parent);
	lv_obj_t *title = lv_obj_get_child(r, 1);
	ap.title_x = lv_obj_get_style_x(title, 0);
	ap.title_y = lv_obj_get_style_y(title, 0);
	lv_obj_add_event_cb(r, on_book_tap, LV_EVENT_SHORT_CLICKED, NULL);
	lv_obj_add_event_cb(r, on_book_hold, LV_EVENT_LONG_PRESSED, NULL);
	return r;
}

/* On a row: it is in its header form. On a row's child: the header form hid it, and the book form shows it again
 * (only those: the book row's hidden stand-in, child 3, is a clickable 130 px square that would take the taps). */
#define HEADER_FORM LV_OBJ_FLAG_USER_3

/* A row is in its header form or its book form: the header keeps the title alone on the surface band, as the artist
 * page's album groups; the book shows again what the header hid. */
static void set_form(lv_obj_t *row, bool header) {
	if (lv_obj_has_flag(row, HEADER_FORM) == header) return;
	uint32_t n = lv_obj_get_child_count(row);
	for (uint32_t i = 0; i < n; i++) {
		if (i == 1) continue;
		lv_obj_t *c = lv_obj_get_child(row, (int32_t)i);
		if (header && !lv_obj_has_flag(c, LV_OBJ_FLAG_HIDDEN)) lv_obj_add_flag(c, LV_OBJ_FLAG_HIDDEN | HEADER_FORM);
		else if (!header && lv_obj_has_flag(c, HEADER_FORM)) lv_obj_remove_flag(c, LV_OBJ_FLAG_HIDDEN | HEADER_FORM);
	}
	if (header) lv_obj_add_flag(row, HEADER_FORM);
	else lv_obj_remove_flag(row, HEADER_FORM);
	if (header) {
		style_pressable(row, ROLE_SURFACE, ROLE_SURFACE);
		lv_obj_remove_flag(row, LV_OBJ_FLAG_CLICKABLE); /* a drag or a tap on it is the list's */
	} else {
		style_press_only(row, ROLE_SURFACE);
		lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
	}
}

static void place_title(lv_obj_t *row, bool header) {
	lv_obj_t *title = lv_obj_get_child(row, 1);
	int32_t x = header ? KIT_MARGIN : ap.title_x;
	int32_t y = header ? (KIT_ROW_BOOK_H - lv_font_get_line_height(type_body)) / 2 : ap.title_y;
	int32_t w = lv_obj_get_width(row) - KIT_MARGIN - x;
	if (lv_obj_get_style_x(title, 0) != x || lv_obj_get_style_y(title, 0) != y) lv_obj_set_pos(title, x, y);
	if (w > 0 && lv_obj_get_width(title) != w) lv_obj_set_width(title, w);
}

static void bind_book(void *ud, lv_obj_t *row, size_t index) {
	(void)ud;
	size_t g, b;
	if (locate(index, &g, &b)) {
		set_form(row, true);
		place_title(row, true);
		rows_bind(row, NULL, ap.names[g].name, ROLE_TEXT, "", NULL);
		return;
	}
	set_form(row, false);
	place_title(row, false);
	books_bind_lead_row(ap.cache, row, b);
}

static void back_if_empty(void *ud) {
	(void)ud;
	if (nav_current_id() == SCR_BOOK_AUTHOR && !nav_preview() && ap.books == 0) nav_back();
}

/* The books and their sections; with no book left (a rescan, a retag) the page goes back, once the show or the change
 * is done and not from a swipe's preview. */
static void refresh(void) {
	library_t *lib = ui_library();
	ap.books = lib ? library_author_book_count(lib, ap.key) : 0;
	if (ap.books == 0 && !nav_preview()) lv_async_call(back_if_empty, NULL);
	rowcache_clear(ap.cache);
	build_groups();
	vlist_set_count(ap.list, ap.grouped ? groups_rows(&ap.groups) : ap.books);
}

static void show(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	char shown[128];
	rows_header_title(ap.header, fmt_shown_name(ap.name, shown, sizeof shown));
	refresh();
	vlist_scroll_to(ap.list, scroll_y);
}

static int32_t scroll_y(void) {
	return vlist_scroll_y(ap.list);
}

static void changed(void) {
	if (!lv_obj_has_flag(ap.scr.root, LV_OBJ_FLAG_HIDDEN)) refresh();
}

static void art_ready(void) {
	vlist_rebind(ap.list);
}

static void save_state(char *out, size_t cap) {
	snprintf(out, cap, "%s%c%s", ap.key, STATE_SEP, ap.name);
}

static void restore_state(const char *state) {
	const char *sep = strchr(state, STATE_SEP);
	size_t n = sep ? (size_t)(sep - state) : strlen(state);
	snprintf(ap.key, sizeof ap.key, "%.*s", (int)n, state);
	snprintf(ap.name, sizeof ap.name, "%s", sep ? sep + 1 : "");
}

static bool available(intptr_t arg, const char *state) {
	(void)arg;
	char key[sizeof ap.key];
	const char *sep = strchr(state, STATE_SEP);
	snprintf(key, sizeof key, "%.*s", (int)(sep ? (size_t)(sep - state) : strlen(state)), state);
	return ui_library() && key[0] && library_author_book_count(ui_library(), key) > 0;
}

static void author_create(void) {
	lv_obj_t *root = nav_make_root();
	ap.scr = (nav_screen_t){.root = root, .show = show, .scroll_y = scroll_y, .library_changed = changed, .art_ready = art_ready,
		.book_saved = changed, .save_state = save_state, .restore_state = restore_state, .available = available};
	ap.header = nav_header(root, "", true);
	ap.cache = rowcache_create(sizeof(lib_book_t), 32, 4, author_fetch, NULL);
	lv_obj_t *body = rows_body(root);
	ap.list = vlist_create(body, KIT_ROW_BOOK_H, 0, make_book, bind_book, NULL);
	nav_header_track(ap.header, vlist_scroller(ap.list));
	nav_register(SCR_BOOK_AUTHOR, &ap.scr);
}

void bookauthors_pages_create(void) {
	author_create();
}
