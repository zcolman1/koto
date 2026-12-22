#include "src/ui/scr_albums.h"

#include <stdio.h>
#include <string.h>

#include "src/core/lang.h"
#include "src/core/prefs.h"
#include "src/ui/azstrip.h"
#include "src/ui/coverflow.h"
#include "src/ui/fmt.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/kit.h"
#include "src/ui/nav.h"
#include "src/ui/rowcache.h"
#include "src/ui/rows.h"
#include "src/ui/scr_album.h"
#include "src/ui/scr_genres.h"
#include "src/ui/sheet.h"
#include "src/ui/sortsheet.h"
#include "src/ui/theme.h"
#include "src/ui/ui.h"
#include "src/ui/vlist.h"

#define SORTS 5
#define SORT_X (480 - KIT_BAR_TARGET) /* the top bar: sort, then the grid/list toggle */
#define TOGGLE_X (SORT_X - KIT_BAR_TARGET)

/* The sheet's rows, in order: the sorts first. */
enum { R_SORT0, R_SHOW = R_SORT0 + SORTS, R_FAV, R_GENRE, R_COUNT };

static const struct {
	const char *pref, *label;
	lib_album_sort_t sort;
} sorts[SORTS] = {
	{"title", TR_MARK("Title"), LIB_SORT_TITLE},
	{"artist", TR_MARK("Artist"), LIB_SORT_ARTIST},
	{"recent", TR_MARK("Recently added"), LIB_SORT_RECENT},
	{"year", TR_MARK("Year"), LIB_SORT_YEAR},
	{"length", TR_MARK("Length"), LIB_SORT_LENGTH},
};

/* One of the views: a body, its vlist (Cover Flow has none) and its empty-list line. */
typedef struct {
	lv_obj_t *body;
	vlist_t *list;
	lv_obj_t *empty;
} view_t;

/* The toggle steps through them in this order. albums.view keeps grid or list (Spotify's Albums page shares it);
 * Cover Flow is albums.flow beside it. */
typedef enum { V_GRID, V_LIST, V_FLOW } albums_view_t;

/* The album the toggle carries from view to view, and the place each view showed it at. A view still at that place
 * has not been moved, so the next toggle carries the same album on: an odd one on the grid, or one too near the end
 * to be a list's top row, is not lost, and round the three views is back to the pixel. */
typedef struct {
	size_t album;
	int32_t at[V_FLOW + 1];
	unsigned seen; /* a bit a view: its at is set */
} held_t;

static struct {
	nav_screen_t scr;
	view_t grid, list, flow;
	lv_obj_t *header, *toggle_label, *sort_button, *strip;
	rowcache_t *cache;
	albums_view_t view;
	held_t held;
	int32_t grid_clear; /* the grid's right titles end this far short: the strip's pill lies over them */
	size_t count; /* the albums listed */
	int sort; /* index into sorts */
	bool favourites; /* the Favourites only filter */
	char genre_key[256], genre_name[256];
	lib_album_query_t q;
	/* The sort and genre the list was last shown with, to scroll to the top when they changed. */
	int applied_sort;
	bool applied_fav;
	char applied_genre[256];
	bool fav_visit;  /* opened with ALBUMS_FAVOURITES: the filter belongs to this history entry */
	int kept_fav;    /* that entry's filter as its state kept it, -1 for none */
	bool prefs_saving; /* async prefs_set pending so taps never fsync synchronously */
	bool save_view_due, save_sort_due, save_fav_due;
	/* What the active view currently holds, so returning via swipe-back skips redundant SQLite queries & rebinds. */
	bool loaded;
	albums_view_t loaded_view;
	library_t *loaded_lib;
	uint32_t loaded_gen;
	int loaded_sort;
	bool loaded_fav;
	char loaded_genre[256];
} s = {.kept_fav = -1};

static view_t *active(void) {
	return s.view == V_GRID ? &s.grid : s.view == V_LIST ? &s.list : &s.flow;
}

/* The view's place: a list's scroll, Cover Flow's album. */
static int32_t place_now(void) {
	return s.view == V_FLOW ? (int32_t)coverflow_index() : vlist_scroll_y(active()->list);
}

static void place_set(int32_t place) {
	if (s.view == V_FLOW) coverflow_scroll_to(place > 0 ? (size_t)place : 0);
	else vlist_scroll_to(active()->list, place);
}

static size_t columns(void) {
	return s.view == V_GRID ? 2 : 1;
}

/* The album at a place: Cover Flow's centred one, else the first of the top row that is at least half in view. */
static size_t album_at(int32_t place) {
	if (place <= 0) return 0;
	if (s.view == V_FLOW) return (size_t)place;
	int32_t h = s.view == V_GRID ? ROWS_GRID_H : KIT_ROW_H;
	return (size_t)((place + h / 2) / h) * columns();
}

static void album_set(size_t album) {
	if (s.view == V_FLOW) coverflow_scroll_to(album);
	else vlist_scroll_to_item(active()->list, album, columns());
}

/* ---- data ----------------------------------------------------------------- */

static size_t fetch(void *ud, size_t offset, size_t limit, void *out) {
	(void)ud;
	return ui_library() ? library_albums(ui_library(), &s.q, offset, limit, out) : 0;
}

static void set_query(void) {
	s.q = (lib_album_query_t){
		.sort = sorts[s.sort].sort, .genre_key = s.genre_key[0] ? s.genre_key : NULL, .favourites = s.favourites};
}

/* The saved view, sort and genre; a value that is not one of ours is the default. Pending async saves keep truth. */
static void load_prefs(void) {
	if (!s.save_view_due) {
		s.view = strcmp(prefs_get("albums.flow", "0"), "1") == 0 ? V_FLOW
			: strcmp(prefs_get("albums.view", "grid"), "list") == 0 ? V_LIST : V_GRID;
	}
	if (!s.save_sort_due) {
		const char *sort = prefs_get("albums.sort", "title");
		s.sort = 0;
		for (int i = 0; i < SORTS; i++)
			if (strcmp(sort, sorts[i].pref) == 0) s.sort = i;
	}
	if (!s.save_fav_due)
		s.favourites = strcmp(prefs_get("albums.favourites", "0"), "1") == 0;
	snprintf(s.genre_key, sizeof s.genre_key, "%s", prefs_get("albums.genre", ""));
}

static void save_prefs_cb(void *ud) {
	(void)ud;
	s.prefs_saving = false;
	if (s.save_view_due) {
		s.save_view_due = false;
		prefs_set("albums.flow", s.view == V_FLOW ? "1" : "0");
		if (s.view != V_FLOW) prefs_set("albums.view", s.view == V_GRID ? "grid" : "list");
	}
	if (s.save_sort_due) {
		s.save_sort_due = false;
		prefs_set("albums.sort", sorts[s.sort].pref);
	}
	if (s.save_fav_due) {
		s.save_fav_due = false;
		prefs_set("albums.favourites", s.favourites ? "1" : "0");
	}
}

static void schedule_prefs_save(void) {
	if (!s.prefs_saving) {
		s.prefs_saving = true;
		lv_async_call(save_prefs_cb, NULL);
	}
}

/* A saved genre with no albums is ignored for this show (the list is unfiltered and
 * the sheet shows "All"); the saved key stays, so a later show applies it again. Else
 * the genre's name is found for the sheet. */
static void check_genre(void) {
	s.genre_name[0] = '\0';
	library_t *lib = ui_library();
	set_query();
	if (!s.genre_key[0] || !lib) {
		snprintf(s.genre_name, sizeof s.genre_name, "%s", s.genre_key);
		return;
	}
	lib_album_query_t any = s.q; /* the genre itself, whatever the heart says */
	any.favourites = false;
	if (library_album_count(lib, &any) == 0) {
		s.genre_key[0] = '\0';
		set_query();
		return;
	}
	if (!library_genre_name(lib, s.genre_key, s.genre_name, sizeof s.genre_name) || !s.genre_name[0])
		snprintf(s.genre_name, sizeof s.genre_name, "%s", s.genre_key);
}

/* ---- controls --------------------------------------------------------------- */

/* The views share one strip and preference. The list view's rows and empty-state line reserve its
 * touch column. The cover grid keeps its full width, so its 220 px covers draw unscaled, and the
 * strip lies over it as a pill, which may fade while the grid is idle; over Cover Flow it stays, bare (the covers
 * keep clear of it). An empty list has none. */
static void update_strip(void) {
	bool eligible = s.count && (sorts[s.sort].sort == LIB_SORT_TITLE || sorts[s.sort].sort == LIB_SORT_ARTIST);
	coverflow_set_letters(eligible); /* over Cover Flow's right edge too, in place of its fast-scroll bar */
	int inset = azstrip_apply(s.strip, eligible);
	azstrip_set_overlay(s.strip, s.view != V_LIST, s.view == V_GRID, s.view == V_GRID && azstrip_autohide());
	if (s.grid_clear != inset) { /* the covers keep their width; the right column's titles stop short of the pill */
		s.grid_clear = inset;
		vlist_rebind(s.grid.list);
	}
	lv_obj_set_width(s.grid.empty, 480 - 2 * KIT_MARGIN - inset);
	vlist_set_right_inset(s.list.list, inset);
	lv_obj_set_width(s.list.empty, 480 - 2 * KIT_MARGIN - inset);
	/* The fast-scroll bar, where the strip is not: beside the list, on the grid's pill (fading as the strip's). */
	vlist_set_fastscroll_allowed(s.grid.list, inset == 0);
	vlist_set_fastscroll_allowed(s.list.list, inset == 0);
	vlist_set_fastscroll_overlay(s.grid.list, true, azstrip_autohide());
}

/* The toggle's glyph (the view it switches to), the sort button's dot (a filter is on) and the strip. */
static void update_controls(void) {
	static const char *const next[] = {[V_GRID] = ICON_LIST, [V_LIST] = ICON_CARDS_THREE, [V_FLOW] = ICON_SQUARES_FOUR};
	lv_label_set_text(s.toggle_label, next[s.view]);
	sortsheet_set_dot(s.sort_button, s.favourites || s.genre_key[0] != '\0');
	update_strip();
}

/* The dim line for an empty list: the favourites', else the library's (scanning, or no music on the card). */
static void update_empty(size_t n) {
	char text[300] = "";
	if (n == 0 && !s.favourites) {
		ui_library_empty_line(UI_EMPTY_ALBUMS, text, sizeof text); /* an empty genre is ignored (check_genre) */
	} else if (n == 0) {
		size_t any = 0;
		if (ui_library()) {
			lib_album_query_t q = s.q;
			q.genre_key = NULL;
			any = library_album_count(ui_library(), &q);
		}
		/* TR: %s is a genre's name (library data). */
		if (any > 0 && s.genre_key[0]) snprintf(text, sizeof text, tr("No favourite albums in %s"), s.genre_name);
		else snprintf(text, sizeof text, "%s", tr("No favourite albums yet. Long-press an album to add it."));
	}
	view_t *views[] = {&s.grid, &s.list, &s.flow};
	for (int k = 0; k < 3; k++) {
		lv_label_set_text(views[k]->empty, text);
		if (text[0]) lv_obj_remove_flag(views[k]->empty, LV_OBJ_FLAG_HIDDEN);
		else lv_obj_add_flag(views[k]->empty, LV_OBJ_FLAG_HIDDEN);
	}
}

static void refresh(void) {
	s.held.seen = 0; /* the albums may be others now */
	rowcache_clear(s.cache);
	size_t n = ui_library() ? library_album_count(ui_library(), &s.q) : 0;
	bool was_empty = !s.count;
	s.count = n;
	if (was_empty != !n) update_strip();
	if (s.view == V_FLOW) coverflow_set_count(n);
	else vlist_set_count(active()->list, s.view == V_GRID ? (n + 1) / 2 : n);
	update_empty(n);
	s.loaded = true;
	s.loaded_view = s.view;
	s.loaded_lib = ui_library();
	s.loaded_gen = ui_library_gen();
	s.loaded_sort = s.sort;
	s.loaded_fav = s.favourites;
	snprintf(s.loaded_genre, sizeof s.loaded_genre, "%s", s.genre_key);
}

/* A new sort or filter: a different list, from the top. */
static void reset(void) {
	refresh();
	place_set(0);
}

/* Only the view in use is visible, and the top bar's hairline follows its scroll. */
static void show_view(void) {
	view_t *views[] = {&s.grid, &s.list, &s.flow};
	for (int k = 0; k < 3; k++) {
		if (views[k] == active()) lv_obj_remove_flag(views[k]->body, LV_OBJ_FLAG_HIDDEN);
		else lv_obj_add_flag(views[k]->body, LV_OBJ_FLAG_HIDDEN);
	}
	/* Cover Flow scrolls nothing under the bar: no hairline. */
	nav_header_track(s.header, s.view == V_FLOW ? NULL : vlist_scroller(active()->list));
}

/* The sheet's choice: a sort, Favourites only (a toggle) or the Genre page. */
static void on_sheet(void *ud, int choice) {
	(void)ud;
	if (choice == R_GENRE) {
		nav_go(SCR_GENRES, GENRES_ALBUMS);
		return;
	}
	if (choice == R_FAV) {
		s.favourites = !s.favourites;
		if (!s.fav_visit) { /* a favourites visit keeps it */
			s.save_fav_due = true;
			schedule_prefs_save();
		}
		s.applied_fav = s.favourites;
	} else if (choice >= R_SORT0 && choice < R_SORT0 + SORTS) {
		s.sort = choice - R_SORT0;
		s.save_sort_due = true;
		schedule_prefs_save();
		s.applied_sort = s.sort;
	} else {
		return; /* cancelled */
	}
	set_query();
	update_controls();
	reset();
}

static void on_sort(lv_event_t *e) {
	sheet_pop_from(lv_event_get_current_target_obj(e));
	sheet_row_t rows[R_COUNT] = {
		[R_SHOW] = {.kind = SHEET_ROW_LABEL, .text = tr("Show")},
		[R_FAV] = {.kind = SHEET_ROW_CHECK, .text = tr("Favourites only"), .checked = s.favourites},
		[R_GENRE] = {.kind = SHEET_ROW_VALUE, .text = tr("Genre"), .value = s.genre_key[0] ? s.genre_name : tr("All")},
	};
	for (int i = 0; i < SORTS; i++) rows[R_SORT0 + i] = (sheet_row_t){.kind = SHEET_ROW_CHECK, .text = tr(sorts[i].label), .checked = i == s.sort};
	sheet_open_rows(tr("Sort & filter"), rows, R_COUNT, on_sheet, NULL);
}

/* The next view, at the same album. */
static void on_toggle(lv_event_t *e) {
	(void)e;
	held_t held = s.held;
	int32_t place = place_now();
	if (!(held.seen & 1u << s.view) || held.at[s.view] != place) { /* moved since the toggle put it there */
		held = (held_t){.album = album_at(place), .seen = 1u << s.view};
		held.at[s.view] = place;
	}
	s.view = s.view == V_GRID ? V_LIST : s.view == V_LIST ? V_FLOW : V_GRID;
	s.save_view_due = true;
	schedule_prefs_save();
	show_view();
	update_controls();
	refresh();
	if (held.seen & 1u << s.view) place_set(held.at[s.view]);
	else album_set(held.album);
	held.seen |= 1u << s.view;
	held.at[s.view] = place_now(); /* as the list clamped it */
	s.held = held;
}

/* The empty-list line, at the top of the body (the lists have no header). */
static void make_empty(view_t *v) {
	v->empty = lv_label_create(v->body);
	style_text(v->empty, type_body, ROLE_TEXT_DIM);
	lv_label_set_long_mode(v->empty, LV_LABEL_LONG_MODE_WRAP);
	lv_obj_set_width(v->empty, 480 - 2 * KIT_MARGIN - AZSTRIP_W);
	lv_obj_set_pos(v->empty, KIT_MARGIN, 24);
	lv_obj_remove_flag(v->empty, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_flag(v->empty, LV_OBJ_FLAG_HIDDEN);
}

/* ---- rows ------------------------------------------------------------------ */

/* An album was added or removed: with the heart on, the list is now another list. */
static void after_favourite(void) {
	if (s.favourites) refresh();
}

static void on_tap(lv_event_t *e) {
	lv_obj_t *cell = lv_event_get_current_target(e);
	const lib_album_t *a = rowcache_get(s.cache, vlist_index_of(cell));
	if (a) {
		nav_hero_from(lv_obj_get_child(cell, 0));
		nav_go(SCR_ALBUM, (intptr_t)a->id);
	}
}

static void on_press(lv_event_t *e) {
	album_prepare(rowcache_get(s.cache, vlist_index_of(lv_event_get_current_target(e))));
}

static void on_long(lv_obj_t *row) {
	rows_album_sheet(rowcache_get(s.cache, vlist_index_of(row)), after_favourite);
}

static void on_cell_long(lv_obj_t *cell) {
	lv_obj_t *row = lv_obj_get_parent(cell);
	rows_album_sheet(rowcache_get(s.cache, vlist_index_of(row) * 2 + (size_t)lv_obj_get_index(cell)), after_favourite);
}

static void on_cell_tap(lv_event_t *e) {
	lv_obj_t *cell = lv_event_get_current_target(e);
	lv_obj_t *row = lv_obj_get_parent(cell);
	size_t index = vlist_index_of(row) * 2 + (size_t)lv_obj_get_index(cell);
	const lib_album_t *a = rowcache_get(s.cache, index);
	if (a) {
		nav_hero_from(lv_obj_get_child(cell, 0));
		nav_go(SCR_ALBUM, (intptr_t)a->id);
	}
}

static void on_cell_press(lv_event_t *e) {
	lv_obj_t *cell = lv_event_get_current_target(e);
	album_prepare(rowcache_get(s.cache, vlist_index_of(lv_obj_get_parent(cell)) * 2 + (size_t)lv_obj_get_index(cell)));
}

static void on_jump(void *ud, char letter) {
	(void)ud;
	if (!ui_library()) return;
	size_t album = library_album_offset(ui_library(), &s.q, letter);
	if (s.view == V_FLOW) {
		coverflow_scroll_to(album);
	} else {
		size_t cols = s.view == V_GRID ? 2 : 1;
		size_t need = s.view == V_GRID ? 6 : 9;
		size_t first = (album / cols) * cols;
		if (s.count > need + cols && first + need + cols > s.count) {
			need += cols;
			first = ((s.count - need) / cols) * cols;
		}
		rowcache_prime_n(s.cache, first, need);
		vlist_scroll_to_item(active()->list, album, cols);
	}
}

/* The cover grid's strip shows while the covers move, and fades after. */
static void on_grid_scroll(lv_event_t *e) {
	(void)e;
	azstrip_reveal(s.strip);
}

static void album_label(size_t i, char *buf, size_t cap) {
	const lib_album_t *a = rowcache_get(s.cache, i);
	lib_album_sort_t sort = sorts[s.sort].sort;
	if (sort == LIB_SORT_YEAR) {
		if (a) fmt_year(buf, cap, a->year);
	} else if (sort == LIB_SORT_RECENT) {
		if (a) fmt_month_year(buf, cap, a->added);
	} else if (sort == LIB_SORT_LENGTH) {
		if (a) fmt_duration(buf, cap, a->duration_ms);
	} else {
		fmt_place(buf, cap, i + 1, s.count);
	}
}

/* The fast-scroll bar's bubble for the top row (on the grid, its first album): the sort's value, else the
 * album's place. */
static void on_label(void *ud, size_t row, char *buf, size_t cap) {
	album_label(ud == &s.grid ? row * 2 : row, buf, cap);
}

static lv_obj_t *make_row(void *ud, lv_obj_t *parent) {
	lv_obj_t *r = rows_make_album(ud, parent);
	lv_obj_add_event_cb(r, on_tap, LV_EVENT_SHORT_CLICKED, NULL);
	lv_obj_add_event_cb(r, on_press, LV_EVENT_PRESSED, NULL);
	rows_on_long_press(r, on_long);
	return r;
}

static void bind_row(void *ud, lv_obj_t *row, size_t index) {
	(void)ud;
	const lib_album_t *a = rowcache_get(s.cache, index);
	if (a) rows_bind_album_brief(row, a);
	else rows_clear(row);
}

static lv_obj_t *make_pair(void *ud, lv_obj_t *parent) {
	lv_obj_t *r = rows_make_album_pair(ud, parent);
	for (int c = 0; c < 2; c++) {
		lv_obj_add_event_cb(lv_obj_get_child(r, c), on_cell_tap, LV_EVENT_SHORT_CLICKED, NULL);
		lv_obj_add_event_cb(lv_obj_get_child(r, c), on_cell_press, LV_EVENT_PRESSED, NULL);
		rows_on_long_press(lv_obj_get_child(r, c), on_cell_long);
	}
	return r;
}

static void bind_pair(void *ud, lv_obj_t *row, size_t index) {
	(void)ud;
	for (int c = 0; c < 2; c++) rows_bind_album_cell(row, c, rowcache_get(s.cache, index * 2 + (size_t)c), NULL);
	rows_album_pair_text_clear(row, s.grid_clear);
}

static bool flow_album(size_t index, lib_album_t *out) {
	const lib_album_t *a = rowcache_get(s.cache, index);
	if (a) *out = *a;
	return a != NULL;
}

static void flow_open(size_t index) {
	const lib_album_t *a = rowcache_get(s.cache, index);
	if (a) {
		lv_area_t area;
		if (coverflow_center_area(&area)) nav_hero_from_area(area);
		nav_go(SCR_ALBUM, (intptr_t)a->id);
	}
}

static void flow_menu(size_t index) {
	rows_album_sheet(rowcache_get(s.cache, index), after_favourite);
}

static void flow_label(size_t index, char *buf, size_t cap) {
	album_label(index, buf, cap);
}

static const coverflow_ops_t flow_ops = {flow_album, flow_open, flow_menu, flow_label};

static bool owns_touch(int32_t x, int32_t y) {
	return s.view == V_FLOW && !sheet_is_open() && coverflow_owns_touch(x, y); /* over a sheet a swipe closes it */
}

/* ---- screen ---------------------------------------------------------------- */

static void show(intptr_t arg, int32_t scroll_y) {
	load_prefs();
	s.fav_visit = arg == ALBUMS_FAVOURITES;
	if (s.fav_visit) s.favourites = s.kept_fav >= 0 ? s.kept_fav == 1 : true; /* on, or as the sheet left it */
	s.kept_fav = -1;
	bool same = s.loaded && s.loaded_view == s.view && s.loaded_lib == ui_library() && s.loaded_gen == ui_library_gen() &&
		s.loaded_sort == s.sort && s.loaded_fav == s.favourites && strcmp(s.loaded_genre, s.genre_key) == 0 &&
		s.sort == s.applied_sort && s.favourites == s.applied_fav && strcmp(s.genre_key, s.applied_genre) == 0;
	if (same) {
		set_query();
		show_view();
		update_controls();
		if (place_now() != scroll_y) place_set(scroll_y);
		else if (s.view == V_FLOW) coverflow_show();
		return;
	}
	check_genre();
	if (s.sort != s.applied_sort || s.favourites != s.applied_fav || strcmp(s.genre_key, s.applied_genre) != 0)
		scroll_y = 0; /* back from Genres with a new filter */
	s.applied_sort = s.sort;
	s.applied_fav = s.favourites;
	snprintf(s.applied_genre, sizeof s.applied_genre, "%s", s.genre_key);
	show_view();
	update_controls();
	refresh();
	place_set(scroll_y);
}

static int32_t scroll_y(void) {
	return place_now();
}

/* A favourites visit keeps its filter in its history entry, so a back to it (or a back swipe's preview) shows
 * it again; any other visit keeps nothing and reads albums.favourites. */
static void save_state(char *out, size_t cap) {
	snprintf(out, cap, "%s", s.fav_visit ? (s.favourites ? "1" : "0") : "");
}

static void restore_state(const char *state) {
	s.kept_fav = state[0] ? state[0] == '1' : -1;
}

static void library_changed(void) {
	if (!lv_obj_has_flag(s.scr.root, LV_OBJ_FLAG_HIDDEN)) refresh();
	else s.loaded = false;
}

static void art_ready(void) {
	if (s.view == V_FLOW) coverflow_art_ready();
	else vlist_rebind(active()->list);
}

void albums_create(void) {
	lv_obj_t *root = nav_make_root();
	/* No now_playing_changed: an album shows no mark for the track playing. */
	s.scr = (nav_screen_t){.root = root, .show = show, .scroll_y = scroll_y, .library_changed = library_changed,
		.art_ready = art_ready, .save_state = save_state, .restore_state = restore_state, .owns_touch = owns_touch};
	s.header = nav_header(root, tr("Albums"), true);
	nav_header_set_right(s.header, 2 * KIT_BAR_TARGET); /* the toggle and the sort button */
	/* Transparent at rest, so the bar's hairline shows through them while a list is scrolled. */
	s.toggle_label = lv_obj_get_child(kit_icon_button(s.header, ICON_LIST, TOGGLE_X, 0, on_toggle, NULL), 0);
	s.sort_button = sortsheet_button(s.header, SORT_X, on_sort, NULL);

	s.cache = rowcache_create(sizeof(lib_album_t), 16, 8, fetch, NULL);
	s.grid.body = rows_body(root);
	s.grid.list = vlist_create(s.grid.body, ROWS_GRID_H, 0, make_pair, bind_pair, NULL);
	s.list.body = rows_body(root);
	s.list.list = vlist_create(s.list.body, KIT_ROW_H, 0, make_row, bind_row, NULL);
	vlist_set_fastscroll_overlay(s.grid.list, true, azstrip_autohide());
	vlist_set_fastscroll(s.grid.list, on_label, &s.grid);
	vlist_set_fastscroll(s.list.list, on_label, &s.list);
	lv_obj_add_event_cb(vlist_scroller(s.grid.list), on_grid_scroll, LV_EVENT_SCROLL, NULL);
	s.flow.body = rows_body(root);
	lv_obj_add_flag(s.flow.body, LV_OBJ_FLAG_HIDDEN); /* first, so its own set-up loads nothing */
	coverflow_create(s.flow.body, &flow_ops);
	s.strip = azstrip_create(root, on_jump, NULL); /* after the views: over them */
	s.scr.azstrip = s.strip;
	lv_obj_set_y(s.strip, KIT_TOPBAR_H); /* beside the views, under the top bar */
	lv_obj_set_height(s.strip, kit_content_bottom() - KIT_STATUS_H - KIT_TOPBAR_H); /* ends above the mini player */
	lv_obj_add_flag(s.list.body, LV_OBJ_FLAG_HIDDEN);
	make_empty(&s.flow);
	make_empty(&s.grid);
	make_empty(&s.list);
	s.view = V_GRID;
	set_query();
	nav_register(SCR_ALBUMS, &s.scr);
}
