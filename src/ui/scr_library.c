#include "src/ui/scr_library.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "src/core/lang.h"
#include "src/ui/fmt.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/kit.h"
#include "src/ui/libshuffle.h"
#include "src/ui/nav.h"
#include "src/ui/nowplaying.h"
#include "src/ui/rows.h"
#include "src/ui/scr_album.h"
#include "src/ui/scr_albums.h"
#include "src/ui/scr_history.h"
#include "src/ui/scr_playlist.h"
#include "src/ui/scr_search.h"
#include "src/ui/sheet.h"
#include "src/ui/theme.h"
#include "src/ui/ui.h"
#include "src/ui/vlist.h"

enum { ROW_ALBUMS, ROW_ARTISTS, ROW_TRACKS, ROW_PLAYLISTS, ROW_FOLDERS, N_ROWS };
#define ROW_H 88 /* under the hub rows' 100: with a mini player the first covers' tops show over it, so there is more below */
#define SEARCH_W 132 /* the bar's Search target */
#define BAR_GLYPH_W 32 /* a kit_icon_button's glyph, of icons_r32 */

/* Recently added: the newest albums as Albums' grid shows them, under the rows. The page is a list of these pairs; the
 * title and the rows are its header. */
#define ADDED_N 12
#define ADDED_Y (KIT_LARGE_TITLE_H + N_ROWS * ROW_H) /* where the rows end */
#define ADDED_HEAD_GAP 16 /* from the rows to the heading */
#define ADDED_HEAD_H 64   /* and to the covers */

static struct {
	nav_screen_t scr;
	lv_obj_t *row[N_ROWS];
	char count[N_ROWS][24]; /* what each row shows: a refresh that changes nothing sets nothing */
	vlist_t *list;
	lv_obj_t *added_name; /* the heading */
	lib_album_t added[ADDED_N];
	size_t n_added;
	bool loaded;
	library_t *loaded_lib;
	uint32_t loaded_gen;
} lp;

static void on_row(lv_event_t *e) {
	nav_go((screen_id_t)(intptr_t)lv_event_get_user_data(e), 0);
}

static void on_search(lv_event_t *e) {
	(void)e;
	search_reset();
	nav_go(SCR_SEARCH, 0);
}

/* ---- the header's heart and shuffle ------------------------------------------ */

static size_t fav_albums(void) {
	lib_album_query_t q = {.favourites = true};
	return ui_library() ? library_album_count(ui_library(), &q) : 0;
}

static bool fav_tracks(void) {
	return library_has_favourites(ui_library());
}

enum { FAV_ALBUMS, FAV_TRACKS };

static void on_fav_sheet(void *ud, int choice) {
	(void)ud;
	if (choice == FAV_ALBUMS && fav_albums()) {
		nav_go(SCR_ALBUMS, ALBUMS_FAVOURITES);
	} else if (choice == FAV_TRACKS && fav_tracks()) {
		nav_go(SCR_PLAYLIST, 0); /* the Favourites page */
	}
}

static void on_history(lv_event_t *e) {
	sheet_pop_from(lv_event_get_current_target_obj(e));
	history_open_sheet();
}

static void on_heart(lv_event_t *e) {
	sheet_pop_from(lv_event_get_current_target_obj(e));
	sheet_row_t rows[2] = {
		[FAV_ALBUMS] = {.kind = SHEET_ROW_VALUE, .text = tr("Favourite albums"), .dim = fav_albums() == 0},
		[FAV_TRACKS] = {.kind = SHEET_ROW_VALUE, .text = tr("Favourite tracks"), .dim = !fav_tracks()},
	};
	sheet_open_rows(tr("Favourites"), rows, 2, on_fav_sheet, NULL);
	playlist_favourites_prepare();
}

enum { SH_FAV_ALBUMS = LIBRARY_SHUFFLE_FAV_ALBUMS, SH_FAV_TRACKS = LIBRARY_SHUFFLE_FAV_TRACKS,
	SH_ALBUMS = LIBRARY_SHUFFLE_ALBUMS, SH_TRACKS = LIBRARY_SHUFFLE_TRACKS };

/* The query's albums played in a random order, each one's tracks together and in track order, with the engine's
 * shuffle off: as many of them, at random, as LIB_QUEUE_PLAY_MAX tracks need. */
static bool shuffle_albums(bool favourites, bool open) {
	library_t *lib = ui_library();
	const ui_actions_t *act = ui_actions();
	if (!lib || !act) return false;
	bool played = false;
	lib_album_query_t q = {.favourites = favourites};
	size_t na = library_album_count(lib, &q);
	lib_album_t *albums = na ? malloc(na * sizeof *albums) : NULL;
	na = albums ? library_albums(lib, &q, 0, na, albums) : 0;
	size_t *counts = na ? malloc(na * sizeof *counts) : NULL;
	size_t *picked = na ? malloc(na * sizeof *picked) : NULL;
	char ***paths = na ? calloc(na, sizeof *paths) : NULL;
	size_t total = 0;
	if (counts && picked && paths) {
		for (size_t i = 0; i < na; i++) counts[i] = (size_t)albums[i].tracks;
		na = albums_pick(counts, na, (uint32_t)rand() ^ lv_tick_get(), LIB_QUEUE_PLAY_MAX, picked);
		for (size_t i = 0; i < na; i++) {
			lib_track_query_t tq = {.scope = LIB_TRACKS_ALBUM, .id = albums[picked[i]].id};
			counts[i] = library_track_paths(lib, &tq, &paths[i]);
			total += counts[i];
		}
	} else {
		na = 0;
	}
	size_t *order = total ? malloc(total * sizeof *order) : NULL;
	const char **flat = total ? malloc(total * sizeof *flat) : NULL;
	if (order && flat && album_blocks(counts, na, (uint32_t)rand() ^ lv_tick_get(), order) == total) {
		size_t k = 0;
		for (size_t i = 0; i < na; i++)
			for (size_t j = 0; j < counts[i]; j++) flat[k++] = paths[i][j];
		const char **play = malloc(total * sizeof *play);
		if (play) {
			for (size_t i = 0; i < total; i++) play[i] = flat[order[i]];
			act->play(play, total, 0, 0, favourites ? tr("Favourite albums") : tr("Albums"), "");
			if (open) nowplaying_open_soon();
			played = true;
			free(play);
		}
	}
	for (size_t i = 0; paths && i < na; i++) library_free_paths(paths[i], counts[i]);
	free(paths);
	free(counts);
	free(picked);
	free(albums);
	free(order);
	free(flat);
	return played;
}

static bool shuffle_tracks(bool favourites, bool open) {
	library_t *lib = ui_library();
	if (!lib) return false;
	lib_track_query_t q = {.scope = LIB_TRACKS_ALL, .favourites = favourites};
	size_t n = library_track_count(lib, &q);
	if (!n) return false;
	rows_play(&q, (size_t)rand() % n, 1, favourites ? tr("Favourite tracks") : tr("Tracks"));
	if (open) nowplaying_open_soon();
	return true;
}

bool library_page_shuffle(library_shuffle_t kind, bool open) {
	if (!ui_library()) return false;
	bool fav = kind == LIBRARY_SHUFFLE_FAV_ALBUMS || kind == LIBRARY_SHUFFLE_FAV_TRACKS;
	bool albums = kind == LIBRARY_SHUFFLE_FAV_ALBUMS || kind == LIBRARY_SHUFFLE_ALBUMS;
	return albums ? shuffle_albums(fav, open) : shuffle_tracks(fav, open);
}

static void on_shuffle_sheet(void *ud, int choice) {
	(void)ud;
	if (choice >= 0) library_page_shuffle((library_shuffle_t)choice, true);
}

static void on_shuffle(lv_event_t *e) {
	sheet_pop_from(lv_event_get_current_target_obj(e));
	bool fa = fav_albums() > 0, ft = fav_tracks();
	lib_counts_t c = {0};
	if (ui_library()) library_counts(ui_library(), &c);
	bool aa = c.albums > 0, at = c.tracks > 0; /* an empty card, or a first scan with nothing found yet: dim */
	sheet_row_t rows[4] = {
		[SH_FAV_ALBUMS] = {.kind = fa ? SHEET_ROW_ACTION : SHEET_ROW_VALUE, .text = tr("Favourite albums"), .dim = !fa},
		[SH_FAV_TRACKS] = {.kind = ft ? SHEET_ROW_ACTION : SHEET_ROW_VALUE, .text = tr("Favourite tracks"), .dim = !ft},
		[SH_ALBUMS] = {.kind = aa ? SHEET_ROW_ACTION : SHEET_ROW_VALUE, .text = tr("All albums"), .dim = !aa},
		[SH_TRACKS] = {.kind = at ? SHEET_ROW_ACTION : SHEET_ROW_VALUE, .text = tr("All tracks"), .dim = !at},
	};
	sheet_open_rows(tr("Shuffle"), rows, 4, on_shuffle_sheet, NULL);
}

static void set_count(int i, size_t n) {
	char buf[24];
	fmt_count(buf, sizeof buf, n);
	if (strcmp(buf, lp.count[i]) == 0) return;
	snprintf(lp.count[i], sizeof lp.count[i], "%s", buf);
	kit_hub_row_set(lp.row[i], NULL, ROLE_TEXT_DIM, buf);
}

static void refresh_counts(void) {
	library_t *lib = ui_library();
	if (!lib) return;
	lib_counts_t c;
	library_counts(lib, &c);
	set_count(ROW_ALBUMS, c.albums);
	set_count(ROW_ARTISTS, c.artists);
	set_count(ROW_TRACKS, c.tracks);
	set_count(ROW_PLAYLISTS, library_playlist_count(lib));
}

/* ---- Recently added ------------------------------------------------------------- */

static void refresh_added(void) {
	static const lib_album_query_t q = {.sort = LIB_SORT_RECENT};
	lp.n_added = ui_library() ? library_albums(ui_library(), &q, 0, ADDED_N, lp.added) : 0;
	lv_obj_set_flag(lp.added_name, LV_OBJ_FLAG_HIDDEN, lp.n_added == 0);
	vlist_set_header_h(lp.list, ADDED_Y + (lp.n_added ? ADDED_HEAD_H : 0));
	vlist_set_count(lp.list, (lp.n_added + 1) / 2);
}

static const lib_album_t *cell_album(lv_obj_t *cell) {
	size_t i = vlist_index_of(lv_obj_get_parent(cell)) * 2 + (size_t)lv_obj_get_index(cell);
	return i < lp.n_added ? &lp.added[i] : NULL;
}

static void on_cell_press(lv_event_t *e) {
	album_prepare(cell_album(lv_event_get_current_target_obj(e)));
}

static void on_cell_tap(lv_event_t *e) {
	lv_obj_t *cell = lv_event_get_current_target_obj(e);
	const lib_album_t *a = cell_album(cell);
	if (!a) return;
	nav_hero_from(lv_obj_get_child(cell, 0));
	nav_go(SCR_ALBUM, (intptr_t)a->id);
}

static void on_cell_long(lv_obj_t *cell) {
	const lib_album_t *a = cell_album(cell);
	if (a) rows_album_sheet(a, NULL);
}

static lv_obj_t *make_pair(void *ud, lv_obj_t *parent) {
	lv_obj_t *r = rows_make_album_pair(ud, parent);
	for (int c = 0; c < 2; c++) {
		lv_obj_t *cell = lv_obj_get_child(r, c);
		lv_obj_add_event_cb(cell, on_cell_tap, LV_EVENT_SHORT_CLICKED, NULL);
		lv_obj_add_event_cb(cell, on_cell_press, LV_EVENT_PRESSED, NULL);
		rows_on_long_press(cell, on_cell_long);
	}
	return r;
}

static void bind_pair(void *ud, lv_obj_t *row, size_t index) {
	(void)ud;
	for (size_t c = 0; c < 2; c++) {
		size_t i = index * 2 + c;
		rows_bind_album_cell(row, (int)c, i < lp.n_added ? &lp.added[i] : NULL, NULL);
	}
}

static bool library_visible(void) {
	return !lv_obj_has_flag(lp.scr.root, LV_OBJ_FLAG_HIDDEN);
}

static void library_art_ready(void) {
	if (library_visible()) vlist_rebind(lp.list);
}

static void library_show(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	library_t *lib = ui_library();
	uint32_t gen = ui_library_gen();
	if (!lp.loaded || lp.loaded_lib != lib || lp.loaded_gen != gen) {
		refresh_counts();
		refresh_added();
		lp.loaded = true;
		lp.loaded_lib = lib;
		lp.loaded_gen = gen;
	} else if (lib) {
		set_count(ROW_PLAYLISTS, library_playlist_count(lib)); /* one made or deleted does not move the generation */
	}
	if (vlist_scroll_y(lp.list) != scroll_y) vlist_scroll_to(lp.list, scroll_y);
}

static void library_changed(void) {
	if (!library_visible()) {
		lp.loaded = false;
		return;
	}
	refresh_counts();
	refresh_added();
	lp.loaded = true;
	lp.loaded_lib = ui_library();
	lp.loaded_gen = ui_library_gen();
}

static int32_t library_scroll_y(void) {
	return vlist_scroll_y(lp.list);
}

void library_page_create(void) {
	lv_obj_t *root = nav_make_root();
	lp.scr = (nav_screen_t){
		.root = root,
		.show = library_show,
		.scroll_y = library_scroll_y,
		.library_changed = library_changed,
		.art_ready = library_art_ready,
	};
	lv_obj_t *header = nav_header(root, tr("Library"), true);
	nav_header_set_large_title(header, true);
	nav_header_set_right(header, SEARCH_W); /* the small title keeps clear of Search */
	lp.list = vlist_create(rows_body(root), ROWS_GRID_H, ADDED_Y, make_pair, bind_pair, NULL);
	nav_header_track(header, vlist_scroller(lp.list));
	lv_obj_t *top = vlist_header(lp.list);
	kit_large_title(top, tr("Library"), 0);
	/* Search: accent text in the bar's right end, as a playlist's Edit. */
	lv_obj_t *search = lv_obj_create(header);
	lv_obj_remove_style_all(search);
	lv_obj_set_size(search, SEARCH_W, KIT_TOPBAR_H);
	lv_obj_set_pos(search, 480 - SEARCH_W, 0);
	lv_obj_set_style_radius(search, KIT_R_BUTTON, 0);
	style_apply(search, PROP_BG, ROLE_SURFACE, LV_STATE_PRESSED);
	lv_obj_remove_flag(search, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(search, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(search, on_search, LV_EVENT_CLICKED, NULL);
	lv_obj_t *search_label = lv_label_create(search);
	style_text(search_label, type_label, ROLE_HEADER); /* as the back label */
	lv_label_set_text(search_label, tr("Search"));
	lv_obj_center(search_label);
	/* The shuffle, the heart and History's clock at the right end of the large title's block, as tall as it: the list
	 * would cut a 72 px target at its top. In from the edge by what ends the last one's glyph level with Search's text. */
	lv_point_t sz;
	lv_text_get_size(&sz, tr("Search"), type_label, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
	int32_t in = LV_MAX((SEARCH_W - sz.x) / 2 - (KIT_BAR_TARGET - BAR_GLYPH_W) / 2, 0);
	static const struct {
		const char *glyph;
		lv_event_cb_t cb;
	} btns[] = {{ICON_SHUFFLE, on_shuffle}, {ICON_HEART, on_heart}, {ICON_CLOCK_COUNTER_CLOCKWISE, on_history}};
	for (int i = 0; i < 3; i++) {
		lv_obj_t *b = kit_icon_button(top, btns[i].glyph, 480 - in - (i + 1) * KIT_BAR_TARGET, 0, btns[i].cb, NULL);
		lv_obj_set_height(b, KIT_LARGE_TITLE_H);
	}

	static const struct {
		const char *glyph, *name;
		screen_id_t target;
	} defs[N_ROWS] = {
		{ICON_VINYL_RECORD, TR_MARK("Albums"), SCR_ALBUMS},
		{ICON_MICROPHONE_STAGE, TR_MARK("Artists"), SCR_ARTISTS},
		{ICON_MUSIC_NOTE, TR_MARK("Tracks"), SCR_TRACKS},
		{ICON_PLAYLIST, TR_MARK("Playlists"), SCR_PLAYLISTS},
		{ICON_FOLDER_SIMPLE, TR_MARK("Folders"), SCR_FOLDERS},
	};
	for (int i = 0; i < N_ROWS; i++) {
		lp.row[i] = kit_hub_row(top, defs[i].glyph, tr(defs[i].name), KIT_LARGE_TITLE_H + i * ROW_H, i == N_ROWS - 1, on_row,
			(void *)(intptr_t)defs[i].target);
		kit_hub_row_set_height(lp.row[i], ROW_H);
	}
	lp.added_name = kit_label(top, type_title, ROLE_TEXT, 480 - 2 * KIT_MARGIN);
	lv_obj_set_pos(lp.added_name, KIT_MARGIN, ADDED_Y + ADDED_HEAD_GAP);
	lv_label_set_text(lp.added_name, tr("Recently added"));
	refresh_added();
	nav_register(SCR_LIBRARY, &lp.scr);
}
