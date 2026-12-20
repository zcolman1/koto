#include "src/ui/scr_artists.h"

#include <stdio.h>
#include <string.h>

#include "src/core/lang.h"
#include "src/core/prefs.h"
#include "src/ui/azstrip.h"
#include "src/ui/fmt.h"
#include "src/ui/kit.h"
#include "src/ui/nav.h"
#include "src/ui/rowcache.h"
#include "src/ui/rows.h"
#include "src/ui/scr_artist.h"
#include "src/ui/scr_genres.h"
#include "src/ui/sheet.h"
#include "src/ui/sortsheet.h"
#include "src/ui/theme.h"
#include "src/ui/ui.h"
#include "src/ui/vlist.h"

/* The sort button's sheet: the sorts, Favourites only and a Genre. The rows' indexes: */
#define SORTS 3
enum { SORT0, SHOW = SORT0 + SORTS, FAV, GENRE, ROWS };

static const struct {
	const char *pref, *label;
	lib_artist_sort_t sort;
} sorts[SORTS] = {
	{"name", TR_MARK("Name"), LIB_ARTIST_SORT_NAME},
	{"tracks", TR_MARK("Most tracks"), LIB_ARTIST_SORT_TRACKS},
	{"albums", TR_MARK("Most albums"), LIB_ARTIST_SORT_ALBUMS},
};

static struct {
	nav_screen_t scr;
	lv_obj_t *header, *sort_button, *empty;
	vlist_t *list;
	rowcache_t *cache;
	lib_artist_query_t q;
	bool favourites;
	int sort; /* an index into sorts */
	size_t count; /* the artists listed */
	char genre_key[256], genre_name[256]; /* s.q points at the key */
	/* The sort and filters the list was last shown with, to scroll to the top when they changed. */
	int applied_sort;
	bool applied_fav;
	char applied_genre[256];
	/* What the list currently holds, so swipe-back from an artist skips redundant SQLite queries & rebinds. */
	bool loaded;
	library_t *loaded_lib;
	uint32_t loaded_gen;
	int loaded_sort;
	bool loaded_fav;
	char loaded_genre[256];
} s;

static void set_query(void) {
	s.q = (lib_artist_query_t){.sort = sorts[s.sort].sort, .genre_key = s.genre_key[0] ? s.genre_key : NULL, .favourites = s.favourites};
}

/* A saved genre with no artists is ignored for this show; the saved key stays, so a later show
 * applies it again. Else the genre's name is found for the sheet. */
static void check_genre(void) {
	s.genre_name[0] = '\0';
	library_t *lib = ui_library();
	set_query();
	if (!s.genre_key[0] || !lib) {
		snprintf(s.genre_name, sizeof s.genre_name, "%s", s.genre_key);
		return;
	}
	lib_artist_query_t any = s.q; /* the genre itself, whatever the heart says */
	any.favourites = false;
	if (library_artist_count(lib, &any) == 0) {
		s.genre_key[0] = '\0';
		set_query();
		return;
	}
	if (!library_genre_name(lib, s.genre_key, s.genre_name, sizeof s.genre_name) || !s.genre_name[0])
		snprintf(s.genre_name, sizeof s.genre_name, "%s", s.genre_key);
}

/* The sort button's dot and the strip (Name only). */
static void update_controls(void) {
	sortsheet_set_dot(s.sort_button, s.favourites || s.genre_key[0]);
	int inset = azstrip_apply(s.scr.azstrip, sorts[s.sort].sort == LIB_ARTIST_SORT_NAME);
	vlist_set_right_inset(s.list, inset);
	vlist_set_fastscroll_allowed(s.list, inset == 0); /* the fast-scroll bar, where the strip is not */
	lv_obj_set_width(s.empty, 480 - 2 * KIT_MARGIN - inset);
}

/* The dim line for an empty list: the favourites', else the library's (scanning, or no music on the card). */
static void update_empty(size_t n) {
	char text[300] = "";
	if (n == 0 && !s.favourites) {
		ui_library_empty_line(UI_EMPTY_ARTISTS, text, sizeof text); /* an empty genre is ignored (check_genre) */
	} else if (n == 0) {
		if (s.genre_key[0]) snprintf(text, sizeof text, tr("No artists with favourites in %s"), s.genre_name);
		else snprintf(text, sizeof text, "%s", tr("No artists with favourites yet."));
	}
	lv_label_set_text(s.empty, text);
	if (text[0]) lv_obj_remove_flag(s.empty, LV_OBJ_FLAG_HIDDEN);
	else lv_obj_add_flag(s.empty, LV_OBJ_FLAG_HIDDEN);
}

static size_t fetch(void *ud, size_t offset, size_t limit, void *out) {
	(void)ud;
	return ui_library() ? library_artists(ui_library(), &s.q, offset, limit, out) : 0;
}

static void on_jump(void *ud, char letter) {
	(void)ud;
	if (!ui_library()) return;
	size_t off = library_artist_offset(ui_library(), &s.q, letter);
	size_t first = s.count > 12 && off + 12 > s.count ? s.count - 12 : off;
	rowcache_prime(s.cache, first);
	vlist_scroll_to_index(s.list, off);
}

static void on_tap(lv_event_t *e) {
	const lib_artist_t *a = rowcache_get(s.cache, vlist_index_of(lv_event_get_current_target(e)));
	if (!a) return;
	artist_set_name(a->name);
	nav_go(SCR_ARTIST, (intptr_t)a->id);
}

static void on_press(lv_event_t *e) {
	const lib_artist_t *a = rowcache_get(s.cache, vlist_index_of(lv_event_get_current_target(e)));
	if (a) artist_prepare(a->id);
}

/* An artist's tracks in the order the artist's Tracks page lists them. */
static void on_long(lv_obj_t *row) {
	const lib_artist_t *a = rowcache_get(s.cache, vlist_index_of(row));
	if (!a || !ui_library()) return;
	lib_track_query_t q = artist_tracks_query(a->id);
	char **paths;
	size_t n = library_track_paths(ui_library(), &q, &paths);
	rows_paths_sheet(a->name, paths, n, false, NULL);
	library_free_paths(paths, n);
}

static lv_obj_t *make_row(void *ud, lv_obj_t *parent) {
	lv_obj_t *r = rows_make_text(ud, parent);
	lv_obj_add_event_cb(r, on_tap, LV_EVENT_SHORT_CLICKED, NULL);
	lv_obj_add_event_cb(r, on_press, LV_EVENT_PRESSED, NULL);
	rows_on_long_press(r, on_long);
	return r;
}

static void bind_row(void *ud, lv_obj_t *row, size_t index) {
	(void)ud;
	const lib_artist_t *a = rowcache_get(s.cache, index);
	if (!a) {
		rows_clear(row);
		return;
	}
	char line[160], na[64], nt[64];
	snprintf(na, sizeof na, trn("%d album", "%d albums", (long)a->albums), a->albums);
	snprintf(nt, sizeof nt, trn("%d track", "%d tracks", (long)a->tracks), a->tracks);
	snprintf(line, sizeof line, "%s \xc2\xb7 %s", na, nt);
	char shown[128];
	rows_bind(row, NULL, fmt_shown_name(a->name, shown, sizeof shown), ROLE_TEXT, line, NULL);
}

/* The fast-scroll bar's bubble for the top row: the count the list is sorted by, else the artist's place. */
static void on_label(void *ud, size_t row, char *buf, size_t cap) {
	(void)ud;
	const lib_artist_t *a = rowcache_get(s.cache, row);
	lib_artist_sort_t sort = sorts[s.sort].sort;
	if (sort == LIB_ARTIST_SORT_TRACKS) {
		if (a) snprintf(buf, cap, trn("%d track", "%d tracks", (long)a->tracks), a->tracks);
	} else if (sort == LIB_ARTIST_SORT_ALBUMS) {
		if (a) snprintf(buf, cap, trn("%d album", "%d albums", (long)a->albums), a->albums);
	} else {
		fmt_place(buf, cap, row + 1, s.count);
	}
}

static void refresh(void) {
	set_query();
	rowcache_clear(s.cache);
	size_t n = ui_library() ? library_artist_count(ui_library(), &s.q) : 0;
	s.count = n;
	vlist_set_count(s.list, n);
	update_empty(n);
	s.loaded = true;
	s.loaded_lib = ui_library();
	s.loaded_gen = ui_library_gen();
	s.loaded_sort = s.sort;
	s.loaded_fav = s.favourites;
	snprintf(s.loaded_genre, sizeof s.loaded_genre, "%s", s.genre_key);
}

/* A new sort or filter: a different list, from the top. */
static void reset(void) {
	update_controls();
	refresh();
	vlist_scroll_to(s.list, 0);
}

static void on_sheet(void *ud, int choice) {
	(void)ud;
	if (choice < 0) return; /* cancelled */
	if (choice == GENRE) {
		nav_go(SCR_GENRES, GENRES_ARTISTS);
		return;
	}
	if (choice == FAV) {
		s.favourites = !s.favourites;
		prefs_set("artists.favourites", s.favourites ? "1" : "0");
		s.applied_fav = s.favourites;
	} else if (choice >= SORT0 && choice < SORT0 + SORTS) {
		s.sort = choice - SORT0;
		prefs_set("artists.sort", sorts[s.sort].pref);
		s.applied_sort = s.sort;
	} else {
		return;
	}
	reset();
}

static void on_sort(lv_event_t *e) {
	sheet_row_t rows[ROWS] = {
		[SHOW] = {.kind = SHEET_ROW_LABEL, .text = tr("Show")},
		[FAV] = {.kind = SHEET_ROW_CHECK, .text = tr("Favourites only"), .checked = s.favourites},
		[GENRE] = {.kind = SHEET_ROW_VALUE, .text = tr("Genre"), .value = s.genre_key[0] ? s.genre_name : tr("All")},
	};
	for (int i = 0; i < SORTS; i++) rows[SORT0 + i] = (sheet_row_t){.kind = SHEET_ROW_CHECK, .text = tr(sorts[i].label), .checked = i == s.sort};
	sheet_pop_from(lv_event_get_current_target_obj(e));
	sheet_open_rows(tr("Sort & filter"), rows, ROWS, on_sheet, NULL);
}

static void show(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	s.favourites = strcmp(prefs_get("artists.favourites", "0"), "1") == 0;
	const char *sort = prefs_get("artists.sort", "name");
	s.sort = 0;
	for (int i = 0; i < SORTS; i++)
		if (strcmp(sort, sorts[i].pref) == 0) s.sort = i;
	snprintf(s.genre_key, sizeof s.genre_key, "%s", prefs_get("artists.genre", ""));
	bool same = s.loaded && s.loaded_lib == ui_library() && s.loaded_gen == ui_library_gen() &&
		s.loaded_sort == s.sort && s.loaded_fav == s.favourites && strcmp(s.loaded_genre, s.genre_key) == 0 &&
		s.sort == s.applied_sort && s.favourites == s.applied_fav && strcmp(s.genre_key, s.applied_genre) == 0;
	if (same) {
		set_query();
		update_controls();
		if (vlist_scroll_y(s.list) != scroll_y) vlist_scroll_to(s.list, scroll_y);
		return;
	}
	check_genre();
	if (s.sort != s.applied_sort || s.favourites != s.applied_fav || strcmp(s.genre_key, s.applied_genre) != 0)
		scroll_y = 0; /* back from Genres with a new choice */
	s.applied_sort = s.sort;
	s.applied_fav = s.favourites;
	snprintf(s.applied_genre, sizeof s.applied_genre, "%s", s.genre_key);
	update_controls();
	refresh();
	vlist_scroll_to(s.list, scroll_y);
}

static int32_t scroll_y(void) {
	return vlist_scroll_y(s.list);
}

static void library_changed(void) {
	if (!lv_obj_has_flag(s.scr.root, LV_OBJ_FLAG_HIDDEN)) refresh();
	else s.loaded = false;
}

void artists_create(void) {
	lv_obj_t *root = nav_make_root();
	s.scr = (nav_screen_t){.root = root, .show = show, .scroll_y = scroll_y, .library_changed = library_changed};
	lv_obj_t *bar = nav_header(root, tr("Artists"), true);
	s.header = bar;
	nav_header_set_right(bar, KIT_BAR_TARGET); /* the sort button */
	s.sort_button = sortsheet_button(bar, 480 - KIT_BAR_TARGET, on_sort, NULL);
	s.cache = rowcache_create(sizeof(lib_artist_t), 16, 8, fetch, NULL);
	lv_obj_t *body = rows_body(root);
	s.list = vlist_create(body, KIT_ROW_H, 0, make_row, bind_row, NULL);
	vlist_set_fastscroll(s.list, on_label, NULL);
	nav_header_track(bar, vlist_scroller(s.list));
	s.scr.azstrip = azstrip_create(body, on_jump, NULL);
	lv_obj_set_height(s.scr.azstrip, kit_content_bottom() - KIT_STATUS_H - KIT_TOPBAR_H); /* ends above the mini player */

	/* the empty-list line, at the top of the body */
	s.empty = lv_label_create(root);
	style_text(s.empty, type_body, ROLE_TEXT_DIM);
	lv_label_set_long_mode(s.empty, LV_LABEL_LONG_MODE_WRAP);
	lv_obj_set_width(s.empty, 480 - 2 * KIT_MARGIN - AZSTRIP_W);
	lv_obj_set_pos(s.empty, KIT_MARGIN, KIT_TOPBAR_H + 24);
	lv_obj_remove_flag(s.empty, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_flag(s.empty, LV_OBJ_FLAG_HIDDEN);
	nav_register(SCR_ARTISTS, &s.scr);
}
