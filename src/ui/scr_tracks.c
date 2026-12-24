#include "src/ui/scr_tracks.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "src/core/lang.h"
#include "src/core/prefs.h"
#include "src/library/text.h"
#include "src/ui/azstrip.h"
#include "src/ui/kit.h"
#include "src/ui/fmt.h"
#include "src/ui/groups.h"
#include "src/ui/nav.h"
#include "src/ui/rowcache.h"
#include "src/ui/rows.h"
#include "src/ui/scr_album.h"
#include "src/ui/scr_artist.h"
#include "src/ui/scr_genres.h"
#include "src/ui/sheet.h"
#include "src/ui/sortsheet.h"
#include "src/ui/theme.h"
#include "src/ui/trackswipe.h"
#include "src/ui/ui.h"
#include "src/ui/vlist.h"

/* The sort button's sheet. Every track has the sorts, Favourites only and a Genre; an artist's tracks also have Sort by A-Z / By album, which groups the tracks under a
 * header row per album. The rows' indexes, for each: */
#define SORTS 6
enum { ALL_SORT0, ALL_SHOW = ALL_SORT0 + SORTS, ALL_FAV, ALL_GENRE, ALL_ROWS };

static const struct {
	const char *pref, *label;
	lib_track_sort_t sort;
} sorts[SORTS] = {
	{"title", TR_MARK("Title"), LIB_TRACK_SORT_TITLE},
	{"artist", TR_MARK("Artist"), LIB_TRACK_SORT_ARTIST},
	{"album", TR_MARK("Album"), LIB_TRACK_SORT_ALBUM},
	{"recent", TR_MARK("Recently added"), LIB_TRACK_SORT_ADDED},
	{"year", TR_MARK("Year"), LIB_TRACK_SORT_YEAR},
	{"length", TR_MARK("Length"), LIB_TRACK_SORT_LENGTH},
};
enum { ART_AZ, ART_ALBUM, ART_SHOW, ART_FAV, ART_ROWS };

static struct {
	nav_screen_t scr;
	lv_obj_t *header, *sort_button, *strip, *empty;
	lv_obj_t *all_body, *artist_body; /* one view each: every track as art rows, an artist's as grouped rows */
	vlist_t *list_all, *list_artist; /* the artist view's list is made when first needed */
	rowcache_t *cache;
	lib_track_query_t q;
	int64_t artist; /* 0: every track */
	bool by_album, favourites;
	int sort; /* every track's sort, an index into sorts */
	char genre_key[256], genre_name[256]; /* every track's genre filter; s.q points at the key */
	/* The sort and genre the every-tracks list was last shown with, to scroll to the top when they changed. */
	int applied_sort;
	bool applied_fav;
	char applied_genre[256];
	bool restored_name;
	groups_t groups; /* the grouped view's rows */
	lib_album_t *albums; /* its albums, by the groups' own index */
	char label[128];
	size_t rows; /* the list's rows, an artist's headers too; 0 has no strip */
	size_t count; /* every track's list: the tracks listed */
	bool loaded;
	int64_t loaded_artist;
	bool loaded_by_album, loaded_fav;
	int loaded_sort;
	char loaded_genre[256];
	library_t *loaded_lib;
	uint32_t loaded_gen;
} s;

static lv_obj_t *make_grouped_row(void *ud, lv_obj_t *parent);
static void bind_grouped_row(void *ud, lv_obj_t *row, size_t index);

/* The list in use: every track's art rows, or the artist's grouped rows (made on first use, so a
 * user who never opens an artist's tracks never pays for their pool). */
static vlist_t *active(void) {
	if (s.artist && !s.list_artist) {
		s.list_artist = vlist_create(s.artist_body, KIT_ROW_H, 0, make_grouped_row, bind_grouped_row, NULL);
		vlist_set_fastscroll(s.list_artist, NULL, NULL);
	}
	return s.artist ? s.list_artist : s.list_all;
}

/* Only the view in use is visible, and the top bar's hairline follows its scroll. */
static void show_view(void) {
	if (s.artist) {
		lv_obj_remove_flag(s.artist_body, LV_OBJ_FLAG_HIDDEN);
		lv_obj_add_flag(s.all_body, LV_OBJ_FLAG_HIDDEN);
	} else {
		lv_obj_remove_flag(s.all_body, LV_OBJ_FLAG_HIDDEN);
		lv_obj_add_flag(s.artist_body, LV_OBJ_FLAG_HIDDEN);
	}
	nav_header_track(s.header, vlist_scroller(active()));
}

static bool grouped(void) {
	return s.artist && s.by_album;
}

static size_t fetch(void *ud, size_t offset, size_t limit, void *out) {
	(void)ud;
	return ui_library() ? library_tracks(ui_library(), &s.q, offset, limit, out) : 0;
}

/* ---- controls ------------------------------------------------------------------ */

/* The sort button's dot (Favourites only is on) and the strip (not beside an empty list). */
static void update_controls(void) {
	sortsheet_set_dot(s.sort_button, s.favourites || (!s.artist && s.genre_key[0]));
	show_view();
	lib_track_sort_t sort = sorts[s.sort].sort;
	bool eligible = s.rows && (s.artist || sort == LIB_TRACK_SORT_TITLE || sort == LIB_TRACK_SORT_ARTIST || sort == LIB_TRACK_SORT_ALBUM);
	int inset = azstrip_apply(s.strip, eligible);
	vlist_set_right_inset(active(), inset);
	vlist_set_fastscroll_allowed(active(), inset == 0); /* the fast-scroll bar, where the strip is not */
	lv_obj_set_width(s.empty, 480 - 2 * KIT_MARGIN - inset);
}

/* The dim line for an empty list: the favourites', else for every track the library's (scanning, or no music on
 * the card); an artist's list with no tracks (the artist gone) has no line. */
static void update_empty(size_t n) {
	char text[300] = "", shown[128];
	if (n == 0 && !s.favourites && !s.artist) {
		ui_library_empty_line(UI_EMPTY_TRACKS, text, sizeof text); /* an empty genre is ignored (check_genre) */
	} else if (n == 0 && s.favourites) {
		if (s.artist) snprintf(text, sizeof text, tr("No favourite tracks by %s"), fmt_shown_name(s.label, shown, sizeof shown));
		else if (s.genre_key[0]) snprintf(text, sizeof text, tr("No favourite tracks in %s"), s.genre_name);
		else snprintf(text, sizeof text, "%s", tr("No favourite tracks yet. Long-press a track to add it."));
	}
	lv_label_set_text(s.empty, text);
	if (text[0]) lv_obj_remove_flag(s.empty, LV_OBJ_FLAG_HIDDEN);
	else lv_obj_add_flag(s.empty, LV_OBJ_FLAG_HIDDEN);
}

/* ---- data ---------------------------------------------------------------------- */

static void set_query(void) {
	s.q = (lib_track_query_t){.scope = s.artist ? LIB_TRACKS_ARTIST : LIB_TRACKS_ALL,
							  .id = s.artist,
							  .sort = s.artist ? (grouped() ? LIB_TRACK_SORT_ALBUM : LIB_TRACK_SORT_TITLE) : sorts[s.sort].sort,
							  .genre_key = !s.artist && s.genre_key[0] ? s.genre_key : NULL,
							  .favourites = s.favourites};
}

/* A saved genre with no tracks is ignored for this show; the saved key stays, so a later show
 * applies it again. Else the genre's name is found for the sheet. */
static void check_genre(void) {
	s.genre_name[0] = '\0';
	library_t *lib = ui_library();
	set_query();
	if (!s.genre_key[0] || !lib) {
		snprintf(s.genre_name, sizeof s.genre_name, "%s", s.genre_key);
		return;
	}
	lib_track_query_t any = s.q; /* the genre itself, whatever the heart says */
	any.favourites = false;
	if (library_track_count(lib, &any) == 0) {
		s.genre_key[0] = '\0';
		set_query();
		return;
	}
	if (!library_genre_name(lib, s.genre_key, s.genre_name, sizeof s.genre_name) || !s.genre_name[0])
		snprintf(s.genre_name, sizeof s.genre_name, "%s", s.genre_key);
}

static void free_groups(void) {
	groups_free(&s.groups);
	free(s.albums);
	s.albums = NULL;
}

/* The artist's albums with their share of tracks, as header rows. */
static size_t build_groups(void) {
	library_t *lib = ui_library();
	free_groups();
	size_t na = lib ? library_album_count(lib, &(lib_album_query_t){.artist_id = s.artist, .sort = LIB_SORT_TITLE}) : 0;
	s.albums = na ? malloc(na * sizeof *s.albums) : NULL;
	na = s.albums ? library_artist_album_groups(lib, s.artist, s.favourites, s.albums, na) : 0;
	size_t *counts = malloc((na + 1) * sizeof *counts);
	unsigned char *first = malloc(na + 1);
	if (counts && first) {
		for (size_t i = 0; i < na; i++) {
			char key[16];
			lib_sortkey(s.albums[i].title, lib_strip_articles(), key, sizeof key);
			counts[i] = (size_t)s.albums[i].tracks;
			first[i] = (unsigned char)key[0];
		}
		if (!groups_build(&s.groups, counts, first, na)) na = 0;
	} else {
		na = 0;
	}
	free(counts);
	free(first);
	if (na == 0) free_groups();
	return groups_rows(&s.groups);
}

static void refresh(void) {
	set_query();
	rowcache_clear(s.cache);
	size_t n = 0;
	if (grouped()) n = build_groups();
	else {
		free_groups();
		n = ui_library() ? library_track_count(ui_library(), &s.q) : 0;
		if (!s.artist) s.count = n;
	}
	bool was_empty = !s.rows;
	s.rows = n;
	if (was_empty != !n) update_controls(); /* the strip goes with the list */
	vlist_set_count(active(), n);
	update_empty(n);
	s.loaded = true;
	s.loaded_artist = s.artist;
	s.loaded_by_album = s.by_album;
	s.loaded_fav = s.favourites;
	s.loaded_sort = s.sort;
	snprintf(s.loaded_genre, sizeof s.loaded_genre, "%s", s.genre_key);
	s.loaded_lib = ui_library();
	s.loaded_gen = ui_library_gen();
}

/* A new sort or filter: a different list, from the top. */
static void reset(void) {
	update_controls();
	refresh();
	vlist_scroll_to(active(), 0);
}

static void on_sheet(void *ud, int choice) {
	(void)ud;
	if (choice < 0) return; /* cancelled */
	if (!s.artist && choice == ALL_GENRE) {
		nav_go(SCR_GENRES, GENRES_TRACKS);
		return;
	}
	if (choice == (s.artist ? ART_FAV : ALL_FAV)) {
		s.favourites = !s.favourites;
		prefs_set(s.artist ? "artist_tracks.favourites" : "tracks.favourites", s.favourites ? "1" : "0");
		s.applied_fav = s.favourites;
	} else if (!s.artist && choice >= ALL_SORT0 && choice < ALL_SORT0 + SORTS) {
		s.sort = choice - ALL_SORT0;
		prefs_set("tracks.sort", sorts[s.sort].pref);
		s.applied_sort = s.sort;
	} else if (s.artist && (choice == ART_AZ || choice == ART_ALBUM)) {
		if ((choice == ART_ALBUM) == s.by_album) return; /* already the sort: nothing changes */
		s.by_album = choice == ART_ALBUM;
		prefs_set("artist_tracks.sort", s.by_album ? "album" : "title");
	} else {
		return;
	}
	reset();
}

static void on_sort(lv_event_t *e) {
	sheet_pop_from(lv_event_get_current_target_obj(e));
	if (s.artist) {
		const sheet_row_t rows[ART_ROWS] = {
			[ART_AZ] = {.kind = SHEET_ROW_CHECK, .text = tr("A\xe2\x80\x93Z"), .checked = !s.by_album},
			[ART_ALBUM] = {.kind = SHEET_ROW_CHECK, .text = tr("By album"), .checked = s.by_album},
			[ART_SHOW] = {.kind = SHEET_ROW_LABEL, .text = tr("Show")},
			[ART_FAV] = {.kind = SHEET_ROW_CHECK, .text = tr("Favourites only"), .checked = s.favourites},
		};
		sheet_open_rows(tr("Sort & filter"), rows, ART_ROWS, on_sheet, NULL);
	} else {
		sheet_row_t rows[ALL_ROWS] = {
			[ALL_SHOW] = {.kind = SHEET_ROW_LABEL, .text = tr("Show")},
			[ALL_FAV] = {.kind = SHEET_ROW_CHECK, .text = tr("Favourites only"), .checked = s.favourites},
			[ALL_GENRE] = {.kind = SHEET_ROW_VALUE, .text = tr("Genre"), .value = s.genre_key[0] ? s.genre_name : tr("All")},
		};
		for (int i = 0; i < SORTS; i++) rows[ALL_SORT0 + i] = (sheet_row_t){.kind = SHEET_ROW_CHECK, .text = tr(sorts[i].label), .checked = i == s.sort};
		sheet_open_rows(tr("Sort & filter"), rows, ALL_ROWS, on_sheet, NULL);
	}
}

/* ---- rows ------------------------------------------------------------------------ */

/* A track was added to or removed from Favourites: with the heart on, the list is now another list. */
static void after_favourite(void) {
	if (s.favourites) refresh();
}

/* The track a row stands for (NULL for a header or a failed fetch), and its album group. */
static const lib_track_t *track_at(size_t row, size_t *album) {
	if (!grouped()) return rowcache_get(s.cache, row);
	size_t g, off;
	if (groups_locate(&s.groups, row, &g, &off)) {
		*album = g;
		return NULL;
	}
	return rowcache_get(s.cache, groups_track_index(&s.groups, row));
}

static bool is_header(size_t row, size_t *album) {
	size_t off;
	return grouped() && groups_locate(&s.groups, row, album, &off);
}

static void on_tap(lv_event_t *e) {
	lv_obj_t *r = lv_event_get_current_target(e);
	size_t row = vlist_index_of(r), album = 0;
	if (is_header(row, &album)) {
		nav_hero_from(lv_obj_get_child(r, 0));
		nav_go(SCR_ALBUM, (intptr_t)s.albums[album].id);
		return;
	}
	rows_play(&s.q, grouped() ? groups_track_index(&s.groups, row) : row, 0, s.label);
}

/* A press on an album's header: its page's backdrop starts building. */
static void on_press(lv_event_t *e) {
	size_t album = 0;
	if (is_header(vlist_index_of(lv_event_get_current_target(e)), &album)) album_prepare(&s.albums[album]);
}

static void on_long(lv_obj_t *r) {
	size_t row = vlist_index_of(r), album = 0;
	if (is_header(row, &album)) rows_album_sheet(&s.albums[album], NULL);
	else rows_track_sheet(track_at(row, &album), after_favourite);
}

static bool swiped(lv_obj_t *r, lib_track_t *out) {
	size_t album = 0;
	const lib_track_t *t = track_at(vlist_index_of(r), &album);
	if (t) *out = *t;
	return t;
}

static const trackswipe_row_t swipes = {.track = swiped, .changed = after_favourite};

static lv_obj_t *make_all_row(void *ud, lv_obj_t *parent) {
	lv_obj_t *r = rows_make_track_art(ud, parent);
	lv_obj_add_event_cb(r, on_tap, LV_EVENT_SHORT_CLICKED, NULL);
	lv_obj_add_event_cb(r, on_press, LV_EVENT_PRESSED, NULL);
	rows_on_long_press(r, on_long);
	trackswipe_row(r, &swipes);
	return r;
}

static lv_obj_t *make_grouped_row(void *ud, lv_obj_t *parent) {
	lv_obj_t *r = rows_make_grouped(ud, parent);
	lv_obj_add_event_cb(r, on_tap, LV_EVENT_SHORT_CLICKED, NULL);
	lv_obj_add_event_cb(r, on_press, LV_EVENT_PRESSED, NULL);
	rows_on_long_press(r, on_long);
	trackswipe_row(r, &swipes);
	return r;
}

/* Every track: the album's cover, the title, "artist . album" and the duration. */
static void bind_all_row(void *ud, lv_obj_t *row, size_t index) {
	(void)ud;
	const lib_track_t *t = rowcache_get(s.cache, index);
	if (!t) {
		rows_clear(row);
		return;
	}
	lib_album_t album = {.color = t->color};
	snprintf(album.cover, sizeof album.cover, "%s", t->cover);
	rows_art_bind(lv_obj_get_child(row, 0), &album);
	char line[300], dur[24];
	char shown[128];
	snprintf(line, sizeof line, "%s \xc2\xb7 %s", fmt_shown_name(t->artist, shown, sizeof shown), t->album);
	fmt_duration(dur, sizeof dur, t->duration_ms);
	rows_bind(row, NULL, t->title, strcmp(t->path, ui_playing_path()) == 0 ? ROLE_ACCENT : ROLE_TEXT, line, dur);
}

/* An artist's tracks: an album header row, or a track (two-line, or numbered under its header). */
static void bind_grouped_row(void *ud, lv_obj_t *row, size_t index) {
	(void)ud;
	size_t album = 0;
	if (is_header(index, &album)) {
		char line[64];
		fmt_group_line(line, sizeof line, &s.albums[album]);
		rows_bind_group_header(row, &s.albums[album], line);
		return;
	}
	const lib_track_t *t = track_at(index, &album);
	if (!t) {
		rows_bind_group_track(row, "", ROLE_TEXT, "", "");
		return;
	}
	char dur[24];
	fmt_duration(dur, sizeof dur, t->duration_ms);
	role_t role = strcmp(t->path, ui_playing_path()) == 0 ? ROLE_ACCENT : ROLE_TEXT;
	if (grouped()) {
		char number[12] = "";
		if (t->number > 0) snprintf(number, sizeof number, "%d", t->number);
		rows_bind_group_numbered(row, number, t->title, role, dur);
	} else {
		rows_bind_group_track(row, t->title, role, t->album, dur);
	}
}

/* Every track's fast-scroll bubble for the top row: the sort's value (the album's year and added, the track's
 * length), else the track's place. */
static void on_label(void *ud, size_t row, char *buf, size_t cap) {
	(void)ud;
	const lib_track_t *t = rowcache_get(s.cache, row);
	lib_track_sort_t sort = sorts[s.sort].sort;
	if (sort == LIB_TRACK_SORT_YEAR) {
		if (t) fmt_year(buf, cap, t->year);
	} else if (sort == LIB_TRACK_SORT_ADDED) {
		if (t) fmt_month_year(buf, cap, t->added);
	} else if (sort == LIB_TRACK_SORT_LENGTH) {
		if (t) fmt_duration(buf, cap, t->duration_ms);
	} else {
		fmt_place(buf, cap, row + 1, s.count);
	}
}

static void on_jump(void *ud, char letter) {
	(void)ud;
	if (!ui_library()) return;
	if (grouped()) {
		vlist_scroll_to_index(active(), groups_row_of_letter(&s.groups, letter));
	} else {
		size_t off = library_track_offset(ui_library(), &s.q, letter);
		size_t need = (!s.artist && s.count > 10 && off + 10 > s.count) ? 10 : 9;
		size_t first = (!s.artist && s.count > need && off + need > s.count) ? s.count - need : off;
		rowcache_prime_n(s.cache, first, need);
		vlist_scroll_to_index(active(), off);
	}
}

/* ---- screen ------------------------------------------------------------------------ */

static void show(intptr_t arg, int32_t scroll_y) {
	s.artist = (int64_t)arg;
	if (arg) {
		if (!s.restored_name) snprintf(s.label, sizeof s.label, "%s", artist_name());
		s.by_album = strcmp(prefs_get("artist_tracks.sort", "title"), "album") == 0;
		s.favourites = strcmp(prefs_get("artist_tracks.favourites", "0"), "1") == 0;
		s.genre_key[0] = '\0';
		s.genre_name[0] = '\0';
	} else {
		snprintf(s.label, sizeof s.label, "%s", tr("Tracks"));
		s.by_album = false;
		s.favourites = strcmp(prefs_get("tracks.favourites", "0"), "1") == 0;
		const char *sort = prefs_get("tracks.sort", "title");
		s.sort = 0;
		for (int i = 0; i < SORTS; i++)
			if (strcmp(sort, sorts[i].pref) == 0) s.sort = i;
		snprintf(s.genre_key, sizeof s.genre_key, "%s", prefs_get("tracks.genre", ""));
	}
	bool same = s.loaded && s.loaded_artist == s.artist && s.loaded_by_album == s.by_album &&
		s.loaded_fav == s.favourites && s.loaded_sort == s.sort && strcmp(s.loaded_genre, s.genre_key) == 0 &&
		s.loaded_lib == ui_library() && s.loaded_gen == ui_library_gen() &&
		(arg != 0 || (s.sort == s.applied_sort && s.favourites == s.applied_fav && strcmp(s.genre_key, s.applied_genre) == 0));
	if (same) {
		s.restored_name = false;
		set_query();
		char shown[128];
		rows_header_title(s.header, fmt_shown_name(s.label, shown, sizeof shown));
		update_controls();
		if (vlist_scroll_y(active()) != scroll_y) vlist_scroll_to(active(), scroll_y);
		return;
	}
	check_genre();
	if (!arg) {
		if (s.sort != s.applied_sort || s.favourites != s.applied_fav || strcmp(s.genre_key, s.applied_genre) != 0)
			scroll_y = 0; /* back from Genres with a new filter */
		s.applied_sort = s.sort;
		s.applied_fav = s.favourites;
		snprintf(s.applied_genre, sizeof s.applied_genre, "%s", s.genre_key);
	}
	s.restored_name = false;
	char shown[128];
	rows_header_title(s.header, fmt_shown_name(s.label, shown, sizeof shown));
	update_controls();
	refresh();
	vlist_scroll_to(active(), scroll_y);
}

static int32_t scroll_y(void) {
	return vlist_scroll_y(active());
}

static void library_changed(void) {
	if (!lv_obj_has_flag(s.scr.root, LV_OBJ_FLAG_HIDDEN)) refresh();
	else s.loaded = false;
}

static void now_playing_changed(void) {
	if (!lv_obj_has_flag(s.scr.root, LV_OBJ_FLAG_HIDDEN)) vlist_rebind(active());
}

static void save_state(char *out, size_t cap) {
	snprintf(out, cap, "%s", s.artist ? s.label : "");
}

static void restore_state(const char *state) {
	snprintf(s.label, sizeof s.label, "%s", state);
	s.restored_name = true;
}

static void art_ready(void) {
	if (!lv_obj_has_flag(s.scr.root, LV_OBJ_FLAG_HIDDEN)) vlist_rebind(active());
}

/* All tracks always; an artist's while the artist has some. */
static bool available(intptr_t arg, const char *state) {
	(void)state;
	return ui_library() && (arg == 0 || library_track_count(ui_library(), &(lib_track_query_t){.scope = LIB_TRACKS_ARTIST, .id = (int64_t)arg}) > 0);
}

void tracks_create(void) {
	lv_obj_t *root = nav_make_root();
	s.scr = (nav_screen_t){.root = root, .show = show, .scroll_y = scroll_y,
		.library_changed = library_changed, .now_playing_changed = now_playing_changed,
		.art_ready = art_ready, .save_state = save_state, .restore_state = restore_state, .available = available};
	s.q = (lib_track_query_t){.scope = LIB_TRACKS_ALL};
	s.header = nav_header(root, tr("Tracks"), true);
	nav_header_set_right(s.header, KIT_BAR_TARGET); /* the sort button */
	s.sort_button = sortsheet_button(s.header, 480 - KIT_BAR_TARGET, on_sort, NULL);
	s.cache = rowcache_create(sizeof(lib_track_t), 8, 16, fetch, NULL);
	s.all_body = rows_body(root);
	s.list_all = vlist_create(s.all_body, KIT_ROW_H, 0, make_all_row, bind_all_row, NULL);
	vlist_set_fastscroll(s.list_all, on_label, NULL);
	s.artist_body = rows_body(root);
	lv_obj_add_flag(s.artist_body, LV_OBJ_FLAG_HIDDEN);
	s.strip = azstrip_create(root, on_jump, NULL);
	s.scr.azstrip = s.strip;
	lv_obj_set_y(s.strip, KIT_TOPBAR_H); /* beside both views, under the top bar */
	lv_obj_set_height(s.strip, kit_content_bottom() - KIT_STATUS_H - KIT_TOPBAR_H); /* ends above the mini player */

	/* the empty-list line, at the top of the body */
	s.empty = lv_label_create(root);
	style_text(s.empty, type_body, ROLE_TEXT_DIM);
	lv_label_set_long_mode(s.empty, LV_LABEL_LONG_MODE_WRAP);
	lv_obj_set_width(s.empty, 480 - 2 * KIT_MARGIN - AZSTRIP_W);
	lv_obj_set_pos(s.empty, KIT_MARGIN, KIT_TOPBAR_H + 24);
	lv_obj_remove_flag(s.empty, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_flag(s.empty, LV_OBJ_FLAG_HIDDEN);
	update_controls();
	nav_register(SCR_TRACKS, &s.scr);
}
