#include "src/ui/scr_books.h"

#include <stdio.h>
#include <string.h>

#include "src/core/lang.h"
#include "src/core/prefs.h"
#include "src/library/text.h"
#include "src/ui/azstrip.h"
#include "src/ui/bookhold.h"
#include "src/ui/bookload.h"
#include "src/ui/bookprog.h"
#include "src/ui/fmt.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/kit.h"
#include "src/ui/nav.h"
#include "src/ui/rowcache.h"
#include "src/ui/rows.h"
#include "src/ui/theme.h"
#include "src/ui/ui.h"
#include "src/ui/vlist.h"

#define CARD_X 16
#define CARD_W (480 - 2 * CARD_X)
#define CARD_H 144
#define CARD_COVER 112
#define CARD_THUMB 160 /* the thumbnail the cover is scaled from, once, when bound */
#define CARD_PLAY 64
#define CARD_PAD 16
#define CARD_TEXT_X (CARD_PAD + CARD_COVER + CARD_PAD)                        /* 144 */
#define CARD_TEXT_W (CARD_W - CARD_PAD - CARD_PLAY - CARD_PAD - CARD_TEXT_X) /* 208 */
#define CARD_Y (KIT_LARGE_TITLE_H + 16) /* in the list's header, under the large title */
#define BAND_H 48 /* the "All books" label's band under the card */
#define NONE_H 72 /* the note's band under the large title, when there are no books */
#define CARD_BAR_H 5 /* rows.c's progress bar */
#define CARD_BAR_GAP 8 /* between a text line and the bar */
#define FINISHED_H KIT_ROW_TEXT_H /* the "Finished" row after the books */
#define SEG_H 64 /* the Books / Authors / Series tabs */
#define SEG_PAD 4
#define SEG_GAP 16 /* above the tabs */
#define SEG_BELOW 8 /* between the tabs and the first row */
#define SEG_SLOP 12 /* a press this far outside the tabs is still theirs */
#define STATE_SEP '\x1f' /* an author's or a series' page state: the key, this, the name */

enum { TAB_BOOKS, TAB_AUTHORS, TAB_SERIES };
enum { VIEW_GRID, VIEW_LIST, VIEW_AUTHORS, VIEW_SERIES };

/* One of the two views: a body and its vlist. The header scrolls with the list (the large title, the card
 * and the "All books" band), so each list has its own; the one card moves between them. So does the
 * "Finished" row, in the list's scroller after its last row. */
typedef struct {
	lv_obj_t *body;
	vlist_t *list;
	lv_obj_t *finished;
	int32_t header_h, tabs_y; /* tabs_y: the scroll at which the tabs reach the top */
} view_t;

static struct {
	nav_screen_t scr;
	view_t grid, list, auth, ser;
	lv_obj_t *header, *toggle, *toggle_label;
	rowcache_t *cache, *acache, *scache;
	int tab;
	lv_obj_t *card, *art, *title, *chapter, *bar, *left, *play_label;
	lib_book_t book;
	bool grid_shown, card_shown, empty, authors_shown, series_shown;
	size_t count; /* the unfinished books listed */
	size_t authors, series; /* the Authors and Series tabs' counts, as refresh_card read them */
} s;

static view_t *active(void) {
	if (s.tab == TAB_AUTHORS) return &s.auth;
	if (s.tab == TAB_SERIES) return &s.ser;
	return s.grid_shown ? &s.grid : &s.list;
}

static size_t shelf_count(lib_shelf_t shelf) {
	return ui_library() ? library_shelf_count(ui_library(), shelf) : 0;
}

static size_t fetch(void *ud, size_t offset, size_t limit, void *out) {
	(void)ud;
	return ui_library() ? library_shelf_books(ui_library(), LIB_SHELF_UNFINISHED, offset, limit, out) : 0;
}

/* ---- the book rows, shared with the Finished page ---------------------------------------------- */

static void play(const lib_book_t *b) {
	if (b && ui_actions() && ui_actions()->play_book) ui_actions()->play_book(b->key);
}

/* The book of a row or a cell (the event's target). */
static const lib_book_t *row_book(lv_event_t *e) {
	return rowcache_get(lv_event_get_user_data(e), vlist_index_of(lv_event_get_current_target(e)));
}

static const lib_book_t *cell_book(lv_event_t *e) {
	lv_obj_t *cell = lv_event_get_current_target(e);
	lv_obj_t *row = lv_obj_get_parent(cell);
	return rowcache_get(lv_event_get_user_data(e), vlist_index_of(row) * 2 + (size_t)lv_obj_get_index(cell));
}

static void on_tap(lv_event_t *e) {
	play(row_book(e));
}

static void on_cell_tap(lv_event_t *e) {
	play(cell_book(e));
}

static void on_hold(lv_event_t *e) {
	bookhold_open(row_book(e));
}

static void on_cell_hold(lv_event_t *e) {
	bookhold_open(cell_book(e));
}

/* A tap plays the book (SHORT_CLICKED: LVGL sends CLICKED after a hold too); a hold opens its sheet. */

/* A book row's width (narrower beside the fast-scroll bar) is the Finished row's too, so its count and caret keep to
 * the books' right edge and the bar's column stays the bar's. The Finished page's list has no such row. */
static void size_nav_row(lv_obj_t *o, int32_t w) {
	if (o && lv_obj_get_style_width(o, LV_PART_MAIN) != w) lv_obj_set_width(o, w);
}

static void book_row_size(lv_event_t *e) {
	lv_obj_t *r = lv_event_get_target(e), *scroller = lv_obj_get_parent(r);
	int32_t w = lv_obj_get_width(r);
	if (w <= 0) return;
	view_t *views[2] = {&s.grid, &s.list};
	for (int i = 0; i < 2; i++) {
		view_t *v = views[i];
		if (!v->list || vlist_scroller(v->list) != scroller) continue;
		size_nav_row(v->finished, w);
	}
}

lv_obj_t *books_make_row(void *cache, lv_obj_t *parent) {
	lv_obj_t *r = rows_make_book(NULL, parent);
	lv_obj_add_event_cb(r, book_row_size, LV_EVENT_SIZE_CHANGED, NULL);
	lv_obj_add_event_cb(r, on_tap, LV_EVENT_SHORT_CLICKED, cache);
	lv_obj_add_event_cb(r, on_hold, LV_EVENT_LONG_PRESSED, cache);
	return r;
}

lv_obj_t *books_make_lead_row(void *cache, lv_obj_t *parent) {
	return books_make_row(cache, parent);
}

lv_obj_t *books_make_pair(void *cache, lv_obj_t *parent) {
	lv_obj_t *r = rows_make_book_pair(NULL, parent);
	for (int c = 0; c < 2; c++) {
		lv_obj_add_event_cb(lv_obj_get_child(r, c), on_cell_tap, LV_EVENT_SHORT_CLICKED, cache);
		lv_obj_add_event_cb(lv_obj_get_child(r, c), on_cell_hold, LV_EVENT_LONG_PRESSED, cache);
	}
	return r;
}

static const userdata_book_t *saved_of(const lib_book_t *b, userdata_book_t *buf) {
	return ui_userdata() && userdata_book_get(ui_userdata(), b->key, buf) ? buf : NULL;
}

void books_bind_row(void *cache, lv_obj_t *row, size_t index) {
	const lib_book_t *b = rowcache_get(cache, index);
	if (!b) {
		rows_clear(row);
		return;
	}
	userdata_book_t saved;
	rows_bind_book(row, b, saved_of(b, &saved));
}

void books_bind_lead_row(void *cache, lv_obj_t *row, size_t index) {
	const lib_book_t *b = rowcache_get(cache, index);
	if (!b) {
		rows_clear(row);
		return;
	}
	char lead[48];
	lib_series_lead(b->series_part, lead, sizeof lead);
	userdata_book_t saved;
	rows_bind_book_lead(row, b, saved_of(b, &saved), lead);
}

void books_bind_pair(void *cache, lv_obj_t *row, size_t index) {
	for (int c = 0; c < 2; c++) {
		const lib_book_t *b = rowcache_get(cache, index * 2 + (size_t)c);
		userdata_book_t saved;
		rows_bind_book_cell(row, c, b, b ? saved_of(b, &saved) : NULL);
	}
}

/* ---- the Audiobooks page ------------------------------------------------------------------------ */

/* Only the card's book controls this button, even while music is playing. */
static bool card_is_current(void) {
	return ui_playing_path()[0] && strcmp(ui_playing_book(), s.book.key) == 0;
}

static void refresh_play_button(void) {
	bool playing = card_is_current() && ui_is_playing();
	lv_label_set_text(s.play_label, playing ? ICON_PAUSE : ICON_PLAY);
	/* The triangle's visual weight sits left of its bounding-box centre. */
	lv_obj_align(s.play_label, LV_ALIGN_CENTER, playing ? 0 : 1, 0);
}

static void on_card(lv_event_t *e) {
	(void)e;
	const ui_actions_t *a = ui_actions();
	if (!a) return;
	if (card_is_current()) {
		if (a->playpause) a->playpause();
	} else if (a->play_book) {
		a->play_book(s.book.key);
	}
}

static void on_card_hold(lv_event_t *e) {
	(void)e;
	if (s.card_shown) bookhold_open(&s.book);
}

/* The card goes into the shown view's header, under the large title. */
static void place_card(void) {
	if (!s.card_shown) return;
	lv_obj_set_parent(s.card, vlist_header(active()->list));
	lv_obj_set_pos(s.card, CARD_X, CARD_Y);
}

static void on_finished(lv_event_t *e) {
	(void)e;
	nav_go(SCR_FINISHED, 0);
}

/* ---- the Authors and Series tabs' rows --------------------------------------------------------- */

static size_t author_fetch(void *ud, size_t offset, size_t limit, void *out) {
	(void)ud;
	return ui_library() ? library_book_authors(ui_library(), offset, limit, out) : 0;
}

static size_t series_fetch(void *ud, size_t offset, size_t limit, void *out) {
	(void)ud;
	return ui_library() ? library_book_series(ui_library(), offset, limit, out) : 0;
}

static void open_state(screen_id_t id, const char *key, const char *name) {
	char state[64 + 128 + 2];
	snprintf(state, sizeof state, "%s%c%s", key, STATE_SEP, name);
	nav_go_state(id, 0, state);
}

static void on_author_row(lv_event_t *e) {
	const lib_book_author_t *a = rowcache_get(s.acache, vlist_index_of(lv_event_get_current_target(e)));
	if (a) open_state(SCR_BOOK_AUTHOR, a->key, a->name);
}

static void on_series_row(lv_event_t *e) {
	const lib_book_series_t *b = rowcache_get(s.scache, vlist_index_of(lv_event_get_current_target(e)));
	if (b) open_state(SCR_BOOK_SERIES, b->key, b->name);
}

#define CARET_GAP 8

/* An author row's name and count end short of its caret. */
static void author_size(lv_event_t *e) {
	static int32_t caret_w;
	lv_obj_t *r = lv_event_get_target(e);
	if (!caret_w) caret_w = lv_text_get_width(ICON_CARET_RIGHT, (uint32_t)strlen(ICON_CARET_RIGHT), &icons_r24, 0);
	for (int32_t c = 1; c <= 2; c++) {
		lv_obj_t *l = lv_obj_get_child(r, c);
		int32_t w = lv_obj_get_width(r) - KIT_MARGIN - caret_w - CARET_GAP - lv_obj_get_style_x(l, 0);
		if (w > 0 && lv_obj_get_style_width(l, 0) != w) lv_obj_set_width(l, w);
	}
}

static lv_obj_t *make_author_row(void *ud, lv_obj_t *parent) {
	lv_obj_t *r = rows_make_text(ud, parent);
	lv_obj_add_event_cb(r, on_author_row, LV_EVENT_SHORT_CLICKED, NULL);
	lv_obj_add_event_cb(r, author_size, LV_EVENT_SIZE_CHANGED, NULL);
	lv_obj_t *caret = kit_icon(r, &icons_r24, ICON_CARET_RIGHT, ROLE_TEXT_FAINT);
	lv_obj_align(caret, LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
	return r;
}

static void bind_author_row(void *ud, lv_obj_t *row, size_t index) {
	(void)ud;
	const lib_book_author_t *a = rowcache_get(s.acache, index);
	if (!a) {
		rows_clear(row);
		return;
	}
	char line[64];
	snprintf(line, sizeof line, trn("%d book", "%d books", (long)a->books), (int)a->books);
	char shown[128];
	rows_bind(row, NULL, fmt_shown_name(a->name, shown, sizeof shown), ROLE_TEXT, line, NULL);
}

#define BAR_CHILD 5 /* the book row's progress bar, which a series row has no use for */

static lv_obj_t *make_series_row(void *ud, lv_obj_t *parent) {
	lv_obj_t *r = rows_make_book(ud, parent);
	lv_obj_add_flag(lv_obj_get_child(r, BAR_CHILD), LV_OBJ_FLAG_HIDDEN);
	lv_obj_add_event_cb(r, on_series_row, LV_EVENT_SHORT_CLICKED, NULL);
	return r;
}

static void bind_series_row(void *ud, lv_obj_t *row, size_t index) {
	(void)ud;
	const lib_book_series_t *b = rowcache_get(s.scache, index);
	if (!b) {
		rows_clear(row);
		return;
	}
	lib_album_t a;
	memset(&a, 0, sizeof a);
	snprintf(a.cover, sizeof a.cover, "%s", b->cover);
	rows_art_bind(lv_obj_get_child(row, 0), &a);
	char count[64], line[300];
	snprintf(count, sizeof count, trn("%d book", "%d books", (long)b->books), (int)b->books);
	char shown[128];
	if (b->author[0]) snprintf(line, sizeof line, "%s \xc2\xb7 %s", fmt_shown_name(b->author, shown, sizeof shown), count);
	else snprintf(line, sizeof line, "%s", count);
	rows_bind(row, NULL, b->name, ROLE_TEXT, line, NULL);
}

static void on_author_label(void *ud, size_t row, char *buf, size_t cap) {
	(void)ud;
	const lib_book_author_t *a = rowcache_get(s.acache, row);
	snprintf(buf, cap, "%s", a ? a->name : "");
}

static void on_series_label(void *ud, size_t row, char *buf, size_t cap) {
	(void)ud;
	const lib_book_series_t *b = rowcache_get(s.scache, row);
	snprintf(buf, cap, "%s", b ? b->name : "");
}

static void show_view(void);
static void refresh(void);

static void switch_tab(int tab) {
	if (tab == s.tab) return;
	int32_t y = vlist_scroll_y(active()->list), top = active()->tabs_y;
	s.tab = tab;
	show_view();
	refresh();
	vlist_scroll_to(active()->list, y < top ? y : top); /* the tabs stay where they were, or higher */
}

/* The tabs are one target: the bar and SEG_SLOP around it, split evenly between the tabs, so a press near one is
 * never lost in a gap. A tap that wanders up to SEG_WANDER (more than LVGL's 10 px, where the list starts to scroll and
 * a click is dropped) still picks the tab it began on, if it ends on that tab. The tab under the finger shows pressed
 * until the finger wanders, a scroll or a swipe takes the touch, or it lifts. */
#define SEG_WANDER 24

static struct {
	lv_point_t at; /* where the press began */
	lv_obj_t *tab; /* the tab it began on; NULL once it wandered */
} tp;

static lv_obj_t *tab_at(lv_obj_t *bar, const lv_point_t *p) {
	lv_area_t a;
	lv_obj_get_coords(bar, &a);
	int32_t n = (int32_t)lv_obj_get_child_count(bar), x = p->x - a.x1;
	int32_t i = x * n / lv_area_get_width(&a);
	return lv_obj_get_child(bar, i < 0 ? 0 : i >= n ? n - 1 : i);
}

static void tabs_unpress(lv_obj_t *bar) {
	for (uint32_t i = 0; i < lv_obj_get_child_count(bar); i++) lv_obj_remove_state(lv_obj_get_child(bar, i), LV_STATE_PRESSED);
}

static void on_tabs(lv_event_t *e) {
	lv_obj_t *bar = lv_event_get_current_target(e);
	lv_event_code_t code = lv_event_get_code(e);
	lv_indev_t *indev = lv_indev_active();
	lv_point_t p = tp.at;
	if (indev) lv_indev_get_point(indev, &p);
	if (code == LV_EVENT_PRESSED) {
		tp.at = p;
		tp.tab = tab_at(bar, &p);
	} else if (code == LV_EVENT_PRESSING || code == LV_EVENT_RELEASED) {
		int32_t dx = p.x - tp.at.x, dy = p.y - tp.at.y;
		if (tp.tab && (dx * dx + dy * dy > SEG_WANDER * SEG_WANDER || tab_at(bar, &p) != tp.tab)) tp.tab = NULL;
	} else { /* PRESS_LOST, INDEV_RESET (a swipe took the touch) */
		tp.tab = NULL;
	}
	tabs_unpress(bar);
	if (code == LV_EVENT_PRESSED || code == LV_EVENT_PRESSING) {
		if (tp.tab) lv_obj_add_state(tp.tab, LV_STATE_PRESSED);
	} else if (code == LV_EVENT_RELEASED && tp.tab) {
		int tab = (int)(intptr_t)lv_obj_get_user_data(tp.tab);
		tp.tab = NULL;
		switch_tab(tab);
	}
}

/* The segmented control: Books, then Authors and Series while the library has them; the view's own tab selected. */
static void make_tabs(lv_obj_t *header, int32_t y, int selected) {
	int tabs[3], n = 0;
	tabs[n++] = TAB_BOOKS;
	if (s.authors_shown) tabs[n++] = TAB_AUTHORS;
	if (s.series_shown) tabs[n++] = TAB_SERIES;
	static const char *const names[] = {TR_MARK("Books"), TR_MARK("Authors"), TR_MARK("Series")};
	lv_obj_t *c = lv_obj_create(header);
	lv_obj_remove_style_all(c);
	lv_obj_set_size(c, CARD_W, SEG_H);
	lv_obj_set_pos(c, CARD_X, y);
	lv_obj_set_style_radius(c, KIT_R_BUTTON, 0);
	style_bg(c, ROLE_SURFACE);
	lv_obj_remove_flag(c, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(c, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_ext_click_area(c, SEG_SLOP);
	lv_obj_add_event_cb(c, on_tabs, LV_EVENT_PRESSED, NULL);
	lv_obj_add_event_cb(c, on_tabs, LV_EVENT_PRESSING, NULL);
	lv_obj_add_event_cb(c, on_tabs, LV_EVENT_RELEASED, NULL);
	lv_obj_add_event_cb(c, on_tabs, LV_EVENT_PRESS_LOST, NULL);
	lv_obj_add_event_cb(c, on_tabs, LV_EVENT_INDEV_RESET, NULL);
	int32_t w = (CARD_W - 2 * SEG_PAD) / n;
	for (int i = 0; i < n; i++) {
		bool on = tabs[i] == selected;
		lv_obj_t *b = lv_obj_create(c);
		lv_obj_remove_style_all(b);
		lv_obj_set_size(b, w, SEG_H - 2 * SEG_PAD);
		lv_obj_set_pos(b, SEG_PAD + i * w, SEG_PAD);
		lv_obj_set_style_radius(b, KIT_R_BUTTON - SEG_PAD, 0);
		if (on) style_bg(b, ROLE_KEY_DOWN);
		else style_press_only(b, ROLE_PRESSED);
		lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
		lv_obj_set_user_data(b, (void *)(intptr_t)tabs[i]);
		lv_obj_t *l = lv_label_create(b);
		style_text(l, on ? &inter_semibold_26 : &inter_regular_24, on ? ROLE_TEXT : ROLE_TEXT_DIM);
		lv_label_set_text(l, tr(names[tabs[i]]));
		lv_obj_center(l);
	}
}

enum { NAV_NAME, NAV_CARET, NAV_COUNT }; /* a nav row's children */

lv_obj_t *books_nav_row(lv_obj_t *parent, const char *name, int32_t y, lv_event_cb_t cb) {
	lv_obj_t *r = lv_obj_create(parent);
	lv_obj_remove_style_all(r);
	lv_obj_set_size(r, 480, KIT_ROW_TEXT_H);
	lv_obj_set_y(r, y);
	style_press_only(r, ROLE_SURFACE);
	lv_obj_remove_flag(r, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(r, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(r, cb, LV_EVENT_CLICKED, NULL);
	lv_obj_t *label = kit_label(r, type_body, ROLE_TEXT, 240);
	lv_label_set_text(label, name);
	lv_obj_align(label, LV_ALIGN_LEFT_MID, KIT_MARGIN, 0);
	lv_obj_t *caret = kit_icon(r, &icons_r24, ICON_CARET_RIGHT, ROLE_TEXT_FAINT);
	lv_obj_align(caret, LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
	lv_obj_update_layout(caret); /* its width, to place the count */
	lv_obj_t *count = kit_label(r, type_secondary, ROLE_TEXT_DIM, 120);
	lv_obj_set_style_text_align(count, LV_TEXT_ALIGN_RIGHT, 0);
	lv_obj_align(count, LV_ALIGN_RIGHT_MID, -KIT_MARGIN - lv_obj_get_width(caret) - 8, 0);
	return r;
}

void books_nav_row_set(lv_obj_t *row, size_t count, bool shown) {
	char text[24];
	snprintf(text, sizeof text, "%zu", count);
	lv_label_set_text(lv_obj_get_child(row, NAV_COUNT), text);
	if (shown) lv_obj_remove_flag(row, LV_OBJ_FLAG_HIDDEN);
	else lv_obj_add_flag(row, LV_OBJ_FLAG_HIDDEN);
}

/* "Finished" in the list's scroller after its last row; hidden. */
static void make_finished_row(view_t *v) {
	v->finished = books_nav_row(vlist_scroller(v->list), tr("Finished"), 0, on_finished);
	lv_obj_add_flag(v->finished, LV_OBJ_FLAG_HIDDEN);
}

/* The cover grid's fast-scroll bubble: the place of the top row's first book. */
static void on_grid_label(void *ud, size_t row, char *buf, size_t cap) {
	(void)ud;
	fmt_place(buf, cap, row * 2 + 1, s.count);
}

/* A view's list with its scrolling header: the large title, the Continue card while it shows, then the tabs while
 * the library has authors or series (else the "All books" label under the card), or, with no books, the note. */
static void make_view(view_t *v, int kind, bool card, bool empty, bool authors, bool series) {
	bool tabs = !empty && (authors || series);
	int32_t below = card ? CARD_Y + CARD_H : KIT_LARGE_TITLE_H, header_h;
	v->tabs_y = tabs ? below + SEG_GAP : 0;
	if (tabs) header_h = v->tabs_y + SEG_H + SEG_BELOW;
	else header_h = KIT_LARGE_TITLE_H + (card ? CARD_Y - KIT_LARGE_TITLE_H + CARD_H + BAND_H : 0) + (empty ? NONE_H : 0);
	vlist_t *list;
	if (kind == VIEW_GRID) list = vlist_create(v->body, ROWS_GRID_H, header_h, books_make_pair, books_bind_pair, s.cache);
	else if (kind == VIEW_LIST) list = vlist_create(v->body, KIT_ROW_BOOK_H, header_h, books_make_row, books_bind_row, s.cache);
	else if (kind == VIEW_AUTHORS) list = vlist_create(v->body, KIT_ROW_H, header_h, make_author_row, bind_author_row, NULL);
	else list = vlist_create(v->body, KIT_ROW_BOOK_H, header_h, make_series_row, bind_series_row, NULL);
	v->list = list;
	v->finished = NULL;
	v->header_h = header_h;
	if (kind == VIEW_GRID) vlist_set_fastscroll_overlay(list, true, azstrip_autohide()); /* on the covers, as Albums' strip */
	vlist_set_fastscroll(list, kind == VIEW_GRID ? on_grid_label : kind == VIEW_AUTHORS ? on_author_label
							   : kind == VIEW_SERIES ? on_series_label : NULL, NULL);
	if (kind == VIEW_GRID || kind == VIEW_LIST) make_finished_row(v);
	lv_obj_t *header = vlist_header(list);
	kit_large_title(header, tr("Audiobooks"), 0);
	if (tabs) make_tabs(header, v->tabs_y, kind == VIEW_AUTHORS ? TAB_AUTHORS : kind == VIEW_SERIES ? TAB_SERIES : TAB_BOOKS);
	else if (card) kit_section_label(header, tr("All books"), KIT_MARGIN, CARD_Y + CARD_H + BAND_H - lv_font_get_line_height(type_caption) - 8);
	if (empty) {
		lv_obj_t *none = lv_label_create(header);
		style_text(none, type_body, ROLE_TEXT_DIM);
		lv_label_set_text(none, tr("No audiobooks in your library"));
		lv_obj_set_pos(none, KIT_MARGIN, KIT_LARGE_TITLE_H + 16);
	}
}

static void make_list(view_t *v, bool grid, bool card, bool empty, bool authors, bool series) {
	make_view(v, grid ? VIEW_GRID : VIEW_LIST, card, empty, authors, series);
}

/* The books' rows, then the "Finished" row while any book is finished. */
static void set_count(void) {
	view_t *v = active();
	if (v == &s.auth || v == &s.ser) {
		vlist_set_bottom_extra(v->list, 0);
		vlist_set_count(v->list, v == &s.auth ? s.authors : s.series);
		return;
	}
	size_t n = shelf_count(LIB_SHELF_UNFINISHED), rows = s.grid_shown ? (n + 1) / 2 : n;
	size_t finished = shelf_count(LIB_SHELF_FINISHED);
	s.count = n;
	vlist_set_bottom_extra(v->list, finished ? FINISHED_H : 0);
	vlist_set_count(v->list, rows);
	if (finished) {
		books_nav_row_set(v->finished, finished, true);
		lv_obj_set_y(v->finished, v->header_h + (int32_t)rows * (s.grid_shown ? ROWS_GRID_H : KIT_ROW_BOOK_H));
	} else {
		lv_obj_add_flag(v->finished, LV_OBJ_FLAG_HIDDEN);
	}
}

/* Only the view in use is visible, and the top bar's hairline follows its scroll. The grid's list (its
 * pool of 300 px rows is the larger) is made the first time the grid is shown: a user who stays in the
 * list never pays for it. */
static void show_view(void) {
	view_t *v = active();
	if (!v->list) {
		int kind = v == &s.grid ? VIEW_GRID : v == &s.list ? VIEW_LIST : v == &s.auth ? VIEW_AUTHORS : VIEW_SERIES;
		make_view(v, kind, s.card_shown, s.empty, s.authors_shown, s.series_shown);
	}
	view_t *all[4] = {&s.grid, &s.list, &s.auth, &s.ser};
	for (int i = 0; i < 4; i++) {
		if (all[i] == v) lv_obj_remove_flag(all[i]->body, LV_OBJ_FLAG_HIDDEN);
		else lv_obj_add_flag(all[i]->body, LV_OBJ_FLAG_HIDDEN);
	}
	if (s.tab == TAB_BOOKS) lv_obj_remove_flag(s.toggle, LV_OBJ_FLAG_HIDDEN);
	else lv_obj_add_flag(s.toggle, LV_OBJ_FLAG_HIDDEN);
	place_card();
	if (s.grid.list) vlist_set_fastscroll_overlay(s.grid.list, true, azstrip_autohide()); /* the pref may have changed */
	nav_header_track(s.header, vlist_scroller(active()->list));
	lv_label_set_text(s.toggle_label, s.grid_shown ? ICON_LIST : ICON_SQUARES_FOUR); /* the view it switches to */
}

/* Rebuild the lists only when their header changes (the card appears or goes, the books do, or the Authors or Series tab). */
static void layout(bool card, bool empty, bool authors, bool series) {
	if (card == s.card_shown && empty == s.empty && authors == s.authors_shown && series == s.series_shown) return;
	int32_t y = active()->list ? vlist_scroll_y(active()->list) : 0;
	/* The card lives in a list's header: out to the page root before that goes. */
	lv_obj_set_parent(s.card, lv_obj_get_parent(s.grid.body));
	lv_obj_add_flag(s.card, LV_OBJ_FLAG_HIDDEN);
	/* The Finished rows go with their lists; a row resized while its list goes must not reach them. */
	s.grid.finished = s.list.finished = NULL;
	vlist_destroy(s.grid.list); /* made again by show_view when shown */
	vlist_destroy(s.list.list);
	vlist_destroy(s.auth.list);
	vlist_destroy(s.ser.list);
	s.grid.list = s.list.list = s.auth.list = s.ser.list = NULL;
	s.card_shown = card;
	s.empty = empty;
	s.authors_shown = authors;
	s.series_shown = series;
	show_view();
	set_count();
	vlist_scroll_to(active()->list, y);
}

/* The chapter line: the saved file's title for a book of several files (its file name without the
 * extension when the library does not know it), else the author. */
static void chapter_line(const userdata_book_t *saved, char *out, size_t cap) {
	library_t *lib = ui_library();
	char shown[128];
	snprintf(out, cap, "%s", fmt_shown_name(s.book.author, shown, sizeof shown));
	if (s.book.files <= 1 || !lib || !saved->file[0]) return;
	char path[1100];
	lib_track_t t;
	snprintf(path, sizeof path, "%s/%s", library_root(lib), saved->file);
	if (library_track_by_path(lib, path, &t) && t.title[0]) {
		snprintf(out, cap, "%s", t.title);
		return;
	}
	const char *name = strrchr(saved->file, '/');
	name = name ? name + 1 : saved->file;
	const char *dot = strrchr(name, '.');
	snprintf(out, cap, "%.*s", (int)(dot && dot != name ? (size_t)(dot - name) : strlen(name)), name);
}

static void refresh_card(void) {
	library_t *lib = ui_library();
	char key[512];
	userdata_book_t saved;
	bool show = bookload_latest(lib, key, sizeof key, &saved, &s.book);
	s.authors = lib ? library_book_author_count(lib) : 0; /* once a refresh: layout and set_count read them */
	s.series = lib ? library_book_series_count(lib) : 0;
	bool empty = !lib || library_book_count(lib) == 0;
	if (empty || (s.tab == TAB_AUTHORS && !s.authors) || (s.tab == TAB_SERIES && !s.series)) s.tab = TAB_BOOKS; /* its tab went */
	layout(show, !lib || library_book_count(lib) == 0, s.authors > 0, s.series > 0);
	if (show) {
		uint64_t done, total;
		char left[64], chapter[160];
		bookload_progress(lib, &s.book, &saved, &done, &total);
		bookprog_time(left, sizeof left, done, total, &saved);
		chapter_line(&saved, chapter, sizeof chapter);
		kit_label_set(s.title, s.book.title);
		kit_label_set(s.chapter, chapter);
		kit_label_set(s.left, left);
		rows_bar_set(s.bar, done, total);
		rows_art_bind_book(s.art, &s.book);
		refresh_play_button();
		lv_obj_remove_flag(s.card, LV_OBJ_FLAG_HIDDEN);
	} else {
		lv_obj_add_flag(s.card, LV_OBJ_FLAG_HIDDEN);
	}
}

static void refresh(void) {
	rowcache_clear(s.cache);
	rowcache_clear(s.acache);
	rowcache_clear(s.scache);
	refresh_card();
	set_count();
}

/* The other view: a different list, from the top. */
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
	s.grid_shown = strcmp(prefs_get("books.view", "list"), "grid") == 0; /* anything else is the list */
	show_view();
	refresh();
	vlist_scroll_to(active()->list, scroll_y);
}

static int32_t scroll_y(void) {
	return vlist_scroll_y(active()->list);
}

static void library_changed(void) {
	if (!lv_obj_has_flag(s.scr.root, LV_OBJ_FLAG_HIDDEN)) refresh();
}

/* The saved place moved as a book played, paused or ended: one that ended, or began again, changes shelf. */
static void book_saved(void) {
	if (!lv_obj_has_flag(s.scr.root, LV_OBJ_FLAG_HIDDEN)) refresh();
}

static void art_ready(void) {
	vlist_rebind(active()->list);
	if (s.card_shown) rows_art_bind_book(s.art, &s.book);
}

static void now_playing_changed(void) {
	if (!lv_obj_has_flag(s.scr.root, LV_OBJ_FLAG_HIDDEN)) refresh_play_button();
}

/* An appearance switch changes what the card is drawn on: its art's corners are rounded against the
 * new colour (the lists' rows are bound again by rows.c). */
static void appearance_changed(void) {
	if (s.card_shown) rows_art_bind_book(s.art, &s.book);
}

static void make_card(lv_obj_t *root) {
	lv_obj_t *c = lv_obj_create(root);
	lv_obj_remove_style_all(c);
	lv_obj_set_size(c, CARD_W, CARD_H);
	lv_obj_set_style_radius(c, KIT_R_CARD, 0);
	style_pressable(c, ROLE_SURFACE, ROLE_PRESSED);
	lv_obj_remove_flag(c, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(c, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);
	lv_obj_add_event_cb(c, on_card, LV_EVENT_SHORT_CLICKED, NULL); /* not after a hold */
	lv_obj_add_event_cb(c, on_card_hold, LV_EVENT_LONG_PRESSED, NULL);
	s.card = c;

	/* The 160 px thumbnail, scaled once to CARD_COVER when bound and rounded against the card. */
	s.art = rows_art_create(c, CARD_THUMB);
	rows_art_set_bg(s.art, ROLE_SURFACE);
	rows_art_set_shown(s.art, CARD_COVER);
	lv_obj_set_pos(s.art, CARD_PAD, CARD_PAD);

	/* CONTINUE, the title, the chapter, the bar and the time left, centred together beside the cover. */
	int x = CARD_TEXT_X, w = CARD_TEXT_W;
	int cap = lv_font_get_line_height(type_caption), head = lv_font_get_line_height(type_headline);
	int line = lv_font_get_line_height(type_secondary);
	int y = (CARD_H - cap - head - line - CARD_BAR_GAP - CARD_BAR_H - CARD_BAR_GAP - cap) / 2;
	lv_obj_t *cont = kit_section_label(c, tr("Continue"), x, y);
	style_apply(cont, PROP_TEXT, ROLE_ACCENT, 0);
	y += cap;
	s.title = kit_label(c, type_headline, ROLE_TEXT, w);
	lv_obj_set_pos(s.title, x, y);
	y += head;
	s.chapter = kit_label(c, type_secondary, ROLE_TEXT_DIM, w);
	lv_obj_set_pos(s.chapter, x, y);
	y += line + CARD_BAR_GAP;
	s.bar = rows_bar_create(c, x, y, w);
	y += CARD_BAR_H + CARD_BAR_GAP;
	s.left = kit_label(c, type_caption, ROLE_TEXT_DIM, w);
	lv_obj_set_pos(s.left, x, y);

	lv_obj_t *p = lv_obj_create(c);
	lv_obj_remove_style_all(p);
	lv_obj_set_size(p, CARD_PLAY, CARD_PLAY);
	lv_obj_set_pos(p, CARD_W - CARD_PAD - CARD_PLAY, (CARD_H - CARD_PLAY) / 2);
	lv_obj_set_style_radius(p, LV_RADIUS_CIRCLE, 0);
	style_pressable(p, ROLE_CTL_FILL, ROLE_CTL_PRESSED);
	lv_obj_remove_flag(p, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(p, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(p, on_card, LV_EVENT_SHORT_CLICKED, NULL);
	lv_obj_add_event_cb(p, on_card_hold, LV_EVENT_LONG_PRESSED, NULL);
	s.play_label = kit_icon(p, &icons_f36, ICON_PLAY, ROLE_ON_CTL);
	refresh_play_button();
	style_listen(appearance_changed);
}

void books_create(void) {
	lv_obj_t *root = nav_make_root();
	s.scr = (nav_screen_t){
		.root = root,
		.show = show,
		.scroll_y = scroll_y,
		.library_changed = library_changed,
		.now_playing_changed = now_playing_changed,
		.art_ready = art_ready,
		.book_saved = book_saved,
		.play_state_changed = now_playing_changed, /* the card's play button */
	};
	s.header = nav_header(root, tr("Audiobooks"), true);
	nav_header_set_large_title(s.header, true);
	nav_header_set_right(s.header, KIT_BAR_TARGET); /* the toggle */
	s.toggle = kit_icon_button(s.header, ICON_SQUARES_FOUR, 480 - KIT_BAR_TARGET, 0, on_toggle, NULL);
	s.toggle_label = lv_obj_get_child(s.toggle, 0);
	s.cache = rowcache_create(sizeof(lib_book_t), 32, 4, fetch, NULL);
	s.acache = rowcache_create(sizeof(lib_book_author_t), 32, 4, author_fetch, NULL);
	s.scache = rowcache_create(sizeof(lib_book_series_t), 32, 4, series_fetch, NULL);
	s.grid.body = rows_body(root);
	s.list.body = rows_body(root);
	s.auth.body = rows_body(root);
	s.ser.body = rows_body(root);
	make_list(&s.list, false, false, false, false, false);
	make_card(root);
	show_view();
	nav_register(SCR_BOOKS, &s.scr);
}
