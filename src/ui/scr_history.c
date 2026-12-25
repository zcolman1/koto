#include "src/ui/scr_history.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "src/core/lang.h"
#include "src/library/userdata.h"
#include "src/ui/azstrip.h"
#include "src/ui/fmt.h"
#include "src/ui/kit.h"
#include "src/ui/nav.h"
#include "src/ui/rows.h"
#include "src/ui/scr_album.h"
#include "src/ui/sheet.h"
#include "src/ui/theme.h"
#include "src/ui/trackswipe.h"
#include "src/ui/ui.h"
#include "src/ui/vlist.h"

static const struct {
	const char *title, *empty;
	bool albums;
	int count; /* library_history_count's kind: whether the list has anything */
} kinds[HIST_KINDS] = {
	[HIST_RECENT_ALBUMS] = {TR_MARK("Recent albums"), TR_MARK("Nothing played yet"), true, 1},
	[HIST_RECENT_TRACKS] = {TR_MARK("Recent tracks"), TR_MARK("Nothing played yet"), false, 0},
	[HIST_MOST_ALBUMS] = {TR_MARK("Most played albums"), TR_MARK("Nothing played yet"), true, 1},
	[HIST_MOST_TRACKS] = {TR_MARK("Most played tracks"), TR_MARK("Nothing played yet"), false, 0},
	[HIST_LATELY] = {TR_MARK("Not played lately"), TR_MARK("Nothing older than 30 days"), true, 2},
};

/* ---- Clear history (Settings) ---------------------------------------------------- */

static void clear_chosen(void *ud, int choice) {
	(void)ud;
	if (choice != 0 || !ui_userdata()) return;
	if (!userdata_clear_plays(ui_userdata())) ui_toast(tr("Could not clear the history"));
}

void history_open_clear(void) {
	library_t *lib = ui_library();
	userdata_t *ud = ui_userdata();
	/* the recaps' log counts too: it outlives plays whose files the library no longer has */
	if (!ud || !lib || (!library_history_any(lib, 0, (int64_t)time(NULL)) && !userdata_has_play_log(ud))) {
		ui_toast(tr("No history to clear"));
		return;
	}
	sheet_row_t rows[] = {{.kind = SHEET_ROW_ACTION, .text = tr("Clear history"), .red = true},
		{.kind = SHEET_ROW_ACTION, .text = tr("Cancel")}};
	sheet_set_body(tr("Clears Recently played, Most played and your recaps. This cannot be undone."));
	sheet_open_rows(tr("Clear history?"), rows, 2, clear_chosen, NULL);
}

/* ---- the sheet ----------------------------------------------------------------- */

static void sheet_chosen(void *ud, int choice) {
	(void)ud;
	if (choice == HIST_KINDS) history_open_listening();
	else if (choice >= 0 && choice < HIST_KINDS) nav_go(SCR_HISTORY_LIST, (intptr_t)choice);
}

void history_open_sheet(void) {
	library_t *lib = ui_library();
	int64_t now = (int64_t)time(NULL);
	bool any[3] = {false, false, false};
	if (lib) {
		any[0] = any[1] = library_history_any(lib, 0, now);
		any[2] = any[0] && library_history_any(lib, 2, now);
	}
	sheet_row_t rows[HIST_KINDS + 1];
	for (int i = 0; i < HIST_KINDS; i++) {
		bool none = !any[kinds[i].count]; /* grey and inert */
		rows[i] = (sheet_row_t){.kind = SHEET_ROW_VALUE, .text = tr(kinds[i].title), .dim = none};
	}
	rows[HIST_KINDS] = (sheet_row_t){.kind = SHEET_ROW_VALUE, .text = tr("Listening stats")};
	sheet_open_rows(tr("History"), rows, HIST_KINDS + 1, sheet_chosen, NULL);
}

/* ---- a list ------------------------------------------------------------------- */

#define PAIR_CELLS 2

static struct {
	nav_screen_t scr;
	lv_obj_t *header, *grid_body, *track_body, *empty;
	vlist_t *grid, *tracks_list;
	int kind;
	lib_track_t *tracks;
	lib_album_t *albums;
	int *counts;
	size_t n;
} ls;

static void free_items(void) {
	free(ls.tracks);
	free(ls.albums);
	free(ls.counts);
	ls.tracks = NULL;
	ls.albums = NULL;
	ls.counts = NULL;
	ls.n = 0;
}

static void load(void) {
	free_items();
	library_t *lib = ui_library();
	if (!lib) return;
	if (kinds[ls.kind].albums) {
		ls.albums = malloc(LIB_HIST_MAX * sizeof *ls.albums);
		if (!ls.albums) return;
		if (ls.kind == HIST_LATELY) ls.n = library_lately_albums(lib, (int64_t)time(NULL), 0, LIB_HIST_MAX, ls.albums);
		else ls.n = library_history_albums(lib, ls.kind == HIST_MOST_ALBUMS ? LIB_HIST_MOST : LIB_HIST_RECENT, 0, LIB_HIST_MAX, ls.albums);
	} else {
		ls.tracks = malloc(LIB_HIST_MAX * sizeof *ls.tracks);
		ls.counts = malloc(LIB_HIST_MAX * sizeof *ls.counts);
		if (!ls.tracks || !ls.counts) return;
		ls.n = library_history_tracks(lib, ls.kind == HIST_MOST_TRACKS ? LIB_HIST_MOST : LIB_HIST_RECENT, 0, LIB_HIST_MAX, ls.tracks, ls.counts);
	}
}

static void on_track_tap(lv_event_t *e) {
	size_t start = vlist_index_of(lv_event_get_current_target(e));
	const ui_actions_t *act = ui_actions();
	if (!act || !act->play || start >= ls.n) return;
	const char **paths = malloc(ls.n * sizeof *paths);
	if (!paths) return;
	for (size_t i = 0; i < ls.n; i++) paths[i] = ls.tracks[i].path;
	act->play(paths, ls.n, start, -1, tr(kinds[ls.kind].title), "");
	free(paths);
}

static void on_track_long(lv_obj_t *row) {
	size_t i = vlist_index_of(row);
	if (i < ls.n) rows_track_sheet(&ls.tracks[i], NULL);
}

static bool swiped(lv_obj_t *row, lib_track_t *out) {
	size_t i = vlist_index_of(row);
	if (i >= ls.n) return false;
	*out = ls.tracks[i];
	return true;
}

static const trackswipe_row_t swipes = {.track = swiped};

static lv_obj_t *make_track_row(void *ud, lv_obj_t *parent) {
	lv_obj_t *r = rows_make_track_art(ud, parent);
	lv_obj_add_event_cb(r, on_track_tap, LV_EVENT_SHORT_CLICKED, NULL);
	rows_on_long_press(r, on_track_long);
	trackswipe_row(r, &swipes);
	return r;
}

static void bind_track_row(void *ud, lv_obj_t *row, size_t i) {
	(void)ud;
	if (i >= ls.n) {
		rows_clear(row);
		return;
	}
	const lib_track_t *t = &ls.tracks[i];
	lib_album_t album = {.color = t->color};
	snprintf(album.cover, sizeof album.cover, "%s", t->cover);
	rows_art_bind(lv_obj_get_child(row, 0), &album);
	char line[300], right[24];
	char shown[128];
	snprintf(line, sizeof line, "%s \xc2\xb7 %s", fmt_shown_name(t->artist, shown, sizeof shown), t->album);
	if (ls.kind == HIST_MOST_TRACKS) snprintf(right, sizeof right, "%d", ls.counts[i]);
	else fmt_duration(right, sizeof right, t->duration_ms);
	rows_bind(row, NULL, t->title, strcmp(t->path, ui_playing_path()) == 0 ? ROLE_ACCENT : ROLE_TEXT, line, right);
}

static const lib_album_t *cell_album(lv_obj_t *cell) {
	size_t i = vlist_index_of(lv_obj_get_parent(cell)) * PAIR_CELLS + (size_t)lv_obj_get_index(cell);
	return i < ls.n ? &ls.albums[i] : NULL;
}

static void on_cell_tap(lv_event_t *e) {
	lv_obj_t *cell = lv_event_get_current_target(e);
	const lib_album_t *a = cell_album(cell);
	if (a) {
		nav_hero_from(lv_obj_get_child(cell, 0));
		nav_go(SCR_ALBUM, (intptr_t)a->id);
	}
}

static void on_cell_press(lv_event_t *e) {
	album_prepare(cell_album(lv_event_get_current_target(e)));
}

static void on_cell_long(lv_obj_t *cell) {
	const lib_album_t *a = cell_album(cell);
	if (a) rows_album_sheet(a, NULL);
}

static lv_obj_t *make_pair_row(void *ud, lv_obj_t *parent) {
	lv_obj_t *r = rows_make_album_pair(ud, parent);
	for (int c = 0; c < PAIR_CELLS; c++) {
		lv_obj_add_event_cb(lv_obj_get_child(r, c), on_cell_tap, LV_EVENT_SHORT_CLICKED, NULL);
		lv_obj_add_event_cb(lv_obj_get_child(r, c), on_cell_press, LV_EVENT_PRESSED, NULL);
		rows_on_long_press(lv_obj_get_child(r, c), on_cell_long);
	}
	return r;
}

static void bind_pair_row(void *ud, lv_obj_t *row, size_t i) {
	(void)ud;
	for (int c = 0; c < PAIR_CELLS; c++) {
		size_t k = i * PAIR_CELLS + (size_t)c;
		rows_bind_album_cell(row, c, k < ls.n ? &ls.albums[k] : NULL, NULL);
	}
}

/* The cover grid's fast-scroll bubble: the place of the top row's first album. */
static void on_grid_label(void *ud, size_t row, char *buf, size_t cap) {
	(void)ud;
	fmt_place(buf, cap, row * PAIR_CELLS + 1, ls.n);
}

static vlist_t *active(void) {
	return kinds[ls.kind].albums ? ls.grid : ls.tracks_list;
}

static void list_show(intptr_t arg, int32_t scroll_y) {
	ls.kind = arg >= 0 && arg < HIST_KINDS ? (int)arg : HIST_RECENT_ALBUMS;
	nav_header_set_title(ls.header, tr(kinds[ls.kind].title));
	bool albums = kinds[ls.kind].albums;
	lv_obj_set_flag(ls.grid_body, LV_OBJ_FLAG_HIDDEN, !albums);
	lv_obj_set_flag(ls.track_body, LV_OBJ_FLAG_HIDDEN, albums);
	nav_header_track(ls.header, vlist_scroller(active()));
	vlist_set_fastscroll_overlay(ls.grid, true, azstrip_autohide()); /* on the covers, as Albums' strip */
	load();
	lv_label_set_text(ls.empty, tr(kinds[ls.kind].empty));
	if (ls.n) lv_obj_add_flag(ls.empty, LV_OBJ_FLAG_HIDDEN);
	else lv_obj_remove_flag(ls.empty, LV_OBJ_FLAG_HIDDEN);
	vlist_set_count(active(), albums ? (ls.n + 1) / 2 : ls.n);
	vlist_scroll_to(active(), scroll_y);
}

static int32_t list_scroll_y(void) {
	return vlist_scroll_y(active());
}

/* Left: the lists let go (up to 200 tracks or albums, some 300 KB); the next show reads them again. */
static void list_hide(void) {
	free_items();
	vlist_set_count(ls.grid, 0);
	vlist_set_count(ls.tracks_list, 0);
}

static void list_art_ready(void) {
	vlist_rebind(active());
}

static void list_now_playing_changed(void) {
	if (!lv_obj_has_flag(ls.scr.root, LV_OBJ_FLAG_HIDDEN)) vlist_rebind(active());
}

void history_create(void) {
	listening_stats_create();
	lv_obj_t *root = nav_make_root();
	ls.scr = (nav_screen_t){.root = root, .show = list_show, .scroll_y = list_scroll_y,
		.now_playing_changed = list_now_playing_changed, .art_ready = list_art_ready, .hide = list_hide};
	ls.header = nav_header(root, tr("History"), true);
	ls.grid_body = rows_body(root);
	ls.grid = vlist_create(ls.grid_body, ROWS_GRID_H, 0, make_pair_row, bind_pair_row, NULL);
	ls.track_body = rows_body(root);
	ls.tracks_list = vlist_create(ls.track_body, KIT_ROW_H, 0, make_track_row, bind_track_row, NULL);
	vlist_set_fastscroll_overlay(ls.grid, true, azstrip_autohide());
	vlist_set_fastscroll(ls.grid, on_grid_label, NULL);
	vlist_set_fastscroll(ls.tracks_list, NULL, NULL);
	ls.empty = lv_label_create(root);
	style_text(ls.empty, type_body, ROLE_TEXT_DIM);
	lv_label_set_long_mode(ls.empty, LV_LABEL_LONG_MODE_WRAP);
	lv_obj_set_width(ls.empty, 480 - 2 * KIT_MARGIN);
	lv_obj_set_pos(ls.empty, KIT_MARGIN, KIT_TOPBAR_H + 24);
	lv_obj_remove_flag(ls.empty, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_flag(ls.empty, LV_OBJ_FLAG_HIDDEN);
	nav_register(SCR_HISTORY_LIST, &ls.scr);
}
