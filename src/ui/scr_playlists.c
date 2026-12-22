#include "src/ui/scr_playlists.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "src/core/lang.h"
#include "src/core/prefs.h"
#include "src/library/plfile.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/kit.h"
#include "src/ui/mosaic.h"
#include "src/ui/nav.h"
#include "src/ui/rowcache.h"
#include "src/ui/rows.h"
#include "src/ui/sheet.h"
#include "src/ui/sortsheet.h"
#include "src/ui/scr_plname.h"
#include "src/ui/scr_playlist.h"
#include "src/ui/theme.h"
#include "src/ui/ui.h"
#include "src/ui/vlist.h"

#define CHIP_H 48
#define ART_SIZE 64    /* the row's mosaic, at x KIT_MARGIN; the text, and the hairline, start at ROWS_TEXT_X */
#define CHIP_CHILD 5   /* the icon of a playlist with no covers, after the text row's five children */
#define MOSAIC_CHILD 6

#define SORTS 3
static const struct {
	const char *pref, *label;
	lib_playlist_sort_t sort;
} sorts[SORTS] = {
	{"name", TR_MARK("Name"), LIB_PL_SORT_NAME},
	{"played", TR_MARK("Recently played"), LIB_PL_SORT_PLAYED},
	{"changed", TR_MARK("Recently changed"), LIB_PL_SORT_CHANGED},
};

/* Row i is the scanned playlist i, in the chosen sort. */
static struct {
	nav_screen_t scr;
	lv_obj_t *header, *empty;
	vlist_t *list;
	rowcache_t *cache;
	int sort; /* an index into sorts */
} s;

static size_t fetch(void *ud, size_t offset, size_t limit, void *out) {
	(void)ud;
	return ui_library() ? library_playlists_sorted(ui_library(), sorts[s.sort].sort, offset, limit, out) : 0;
}

/* The sort from the prefs (an unknown one is Name). */
static void read_sort(void) {
	const char *pref = prefs_get("playlists.sort", "name");
	s.sort = 0;
	for (int i = 0; i < SORTS; i++)
		if (strcmp(pref, sorts[i].pref) == 0) s.sort = i;
}

static void on_tap(lv_event_t *e) {
	const lib_playlist_t *p = rowcache_get(s.cache, vlist_index_of(lv_event_get_current_target(e)));
	if (p) nav_go(SCR_PLAYLIST, (intptr_t)p->id);
}

static void refresh(void);

/* The open file playlist's sheet: what Play next and Add to queue take (read when one is chosen), and the playlist
 * for Rename and Delete. */
static struct {
	char **paths;
	size_t n;
	char file[1100], name[128];
	int64_t id;
	void (*changed)(void);
} sh;

static void sh_free_paths(void) {
	library_free_paths(sh.paths, sh.n);
	sh.paths = NULL;
	sh.n = 0;
}

static void delete_chosen(void *ud, int choice) {
	(void)ud;
	library_t *lib = ui_library();
	if (choice != 0 || !lib) return;
	if (plfile_delete(sh.file) != PL_OK) {
		ui_toast(tr("Could not delete the playlist"));
		return;
	}
	library_playlist_removed(lib, sh.id);
	if (sh.changed) sh.changed();
}

static void sheet_chosen(void *ud, int choice) {
	(void)ud;
	const ui_actions_t *act = ui_actions();
	/* Read (and every entry stat'ed) only now, not at the hold: a long playlist on the card takes a while. */
	if (choice == 0 || choice == 1) {
		sh_free_paths();
		sh.n = playlist_paths(sh.id, &sh.paths);
		if (!sh.n) ui_toast(tr("Nothing to play here"));
	}
	if ((choice == 0 || choice == 1) && act && act->queue_add && sh.n) {
		act->queue_add((const char *const *)sh.paths, sh.n, choice == 0, sh.name);
	} else if (choice == 2) {
		plname_open_rename(sh.file, sh.id);
	} else if (choice == 3) {
		char title[160];
		snprintf(title, sizeof title, tr("Delete %s?"), sh.name);
		sheet_row_t rows[] = {{.kind = SHEET_ROW_ACTION, .text = tr("Delete"), .red = true}, {.kind = SHEET_ROW_ACTION, .text = tr("Cancel")}};
		sheet_open_rows(title, rows, 2, delete_chosen, NULL);
	}
	sh_free_paths();
}

void playlists_sheet(const lib_playlist_t *p, void (*changed)(void)) {
	sheet_close();
	sh_free_paths();
	snprintf(sh.file, sizeof sh.file, "%s", p->path);
	snprintf(sh.name, sizeof sh.name, "%s", p->name);
	sh.id = p->id;
	sh.changed = changed;
	sheet_row_t rows[] = {{.kind = SHEET_ROW_ACTION, .text = tr("Play next")},
		{.kind = SHEET_ROW_ACTION, .text = tr("Add to queue")},
		{.kind = SHEET_ROW_ACTION, .text = tr("Rename\xe2\x80\xa6")},
		{.kind = SHEET_ROW_ACTION, .text = tr("Delete"), .red = true},
		{.kind = SHEET_ROW_ACTION, .text = tr("Cancel")}};
	sheet_open_rows(p->name, rows, 5, sheet_chosen, NULL);
}

static void on_long(lv_obj_t *row) {
	const lib_playlist_t *p = rowcache_get(s.cache, vlist_index_of(row));
	if (p) playlists_sheet(p, refresh);
}

static void on_sort_chosen(void *ud, int choice) {
	(void)ud;
	if (choice < 0 || choice >= SORTS || choice == s.sort) return; /* cancelled, or the sort shown */
	s.sort = choice;
	prefs_set("playlists.sort", sorts[s.sort].pref);
	refresh();
	vlist_scroll_to(s.list, 0);
}

static void on_sort(lv_event_t *e) {
	sheet_row_t rows[SORTS];
	for (int i = 0; i < SORTS; i++) rows[i] = (sheet_row_t){.kind = SHEET_ROW_CHECK, .text = tr(sorts[i].label), .checked = i == s.sort};
	sheet_pop_from(lv_event_get_current_target_obj(e));
	sheet_open_rows(tr("Sort"), rows, SORTS, on_sort_chosen, NULL);
}

static void on_plus(lv_event_t *e) {
	(void)e;
	plname_open_create(NULL, 0);
}

static lv_obj_t *make_row(void *ud, lv_obj_t *parent) {
	lv_obj_t *r = rows_make_text(ud, parent);
	rows_text_inset(r, ROWS_TEXT_X);
	/* CHIP_CHILD, centred where the mosaic goes; MOSAIC_CHILD. */
	lv_obj_set_pos(kit_icon_chip(r, ICON_PLAYLIST, false), KIT_MARGIN + (ART_SIZE - CHIP_H) / 2, (KIT_ROW_H - CHIP_H) / 2);
	lv_obj_set_pos(mosaic_create_sized(r, ART_SIZE), KIT_MARGIN, (KIT_ROW_H - ART_SIZE) / 2);
	lv_obj_add_event_cb(r, on_tap, LV_EVENT_SHORT_CLICKED, NULL);
	rows_on_long_press(r, on_long);
	return r;
}

void playlists_lead(lv_obj_t *m, lv_obj_t *chip, const lib_playlist_t *p) {
	lib_album_t covers[LIB_PLAYLIST_COVERS] = {0};
	bool any = false;
	for (size_t k = 0; p && k < p->n_covers; k++) {
		snprintf(covers[k].cover, sizeof covers[k].cover, "%s", p->covers[k].cover);
		covers[k].color = p->covers[k].color;
		any = any || covers[k].cover[0];
	}
	lv_obj_set_flag(chip, LV_OBJ_FLAG_HIDDEN, any || !p);
	lv_obj_set_flag(m, LV_OBJ_FLAG_HIDDEN, !any);
	if (any) mosaic_bind(m, covers, p->n_covers);
}

void playlists_folder(const char *path, char *out, size_t cap) {
	const char *root = ui_library() ? library_root(ui_library()) : ""; /* the card can go under Search's results */
	size_t rl = strlen(root);
	const char *rel = strncmp(path, root, rl) == 0 && path[rl] == '/' ? path + rl + 1 : path;
	const char *slash = strrchr(rel, '/');
	snprintf(out, cap, "%.*s", slash ? (int)(slash - rel) : 0, rel);
}

static void bind_row(void *ud, lv_obj_t *row, size_t i) {
	(void)ud;
	char line[160];
	const lib_playlist_t *p = rowcache_get(s.cache, i);
	playlists_lead(lv_obj_get_child(row, MOSAIC_CHILD), lv_obj_get_child(row, CHIP_CHILD), p);
	if (!p) {
		rows_clear(row);
		return;
	}
	playlists_folder(p->path, line, sizeof line);
	rows_bind(row, NULL, p->name, ROLE_TEXT, line, NULL);
}

static void refresh(void) {
	size_t n = ui_library() ? library_playlist_count(ui_library()) : 0;
	rowcache_clear(s.cache);
	vlist_set_count(s.list, n);
	lv_obj_set_flag(s.empty, LV_OBJ_FLAG_HIDDEN, n > 0 || !ui_library());
}

static void show(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	read_sort();
	refresh();
	vlist_scroll_to(s.list, scroll_y);
}

static int32_t scroll_y(void) {
	return vlist_scroll_y(s.list);
}

static void library_changed(void) {
	if (!lv_obj_has_flag(s.scr.root, LV_OBJ_FLAG_HIDDEN)) refresh();
}

static void art_ready(void) {
	if (!lv_obj_has_flag(s.scr.root, LV_OBJ_FLAG_HIDDEN)) vlist_rebind(s.list);
}

void playlists_create(void) {
	lv_obj_t *root = nav_make_root();
	s.scr = (nav_screen_t){.root = root, .show = show, .scroll_y = scroll_y, .library_changed = library_changed, .art_ready = art_ready};
	s.header = nav_header(root, tr("Playlists"), true);
	s.cache = rowcache_create(sizeof(lib_playlist_t), 32, 4, fetch, NULL);
	s.list = vlist_create(rows_body(root), KIT_ROW_H, 0, make_row, bind_row, NULL);
	vlist_set_fastscroll(s.list, NULL, NULL);
	nav_header_track(s.header, vlist_scroller(s.list));
	nav_header_set_right(s.header, 2 * KIT_BAR_TARGET); /* the "+", then the sort button at the edge (as Albums') */
	kit_icon_button(s.header, ICON_PLUS, 480 - 2 * KIT_BAR_TARGET, 0, on_plus, NULL);
	sortsheet_button(s.header, 480 - KIT_BAR_TARGET, on_sort, NULL);
	/* the empty-list line, at the top of the body */
	s.empty = lv_label_create(root);
	style_text(s.empty, type_body, ROLE_TEXT_DIM);
	lv_label_set_long_mode(s.empty, LV_LABEL_LONG_MODE_WRAP);
	lv_obj_set_width(s.empty, 480 - 2 * KIT_MARGIN);
	lv_obj_set_pos(s.empty, KIT_MARGIN, KIT_TOPBAR_H + 24);
	lv_obj_remove_flag(s.empty, LV_OBJ_FLAG_CLICKABLE);
	lv_label_set_text(s.empty, tr("No playlists yet. Tap + to make one."));
	lv_obj_add_flag(s.empty, LV_OBJ_FLAG_HIDDEN);
	nav_register(SCR_PLAYLISTS, &s.scr);
}
