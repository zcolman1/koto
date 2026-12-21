#include "src/ui/scr_pladd.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "src/core/lang.h"
#include "src/library/plfile.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/kit.h"
#include "src/ui/nav.h"
#include "src/ui/rowcache.h"
#include "src/ui/rows.h"
#include "src/ui/scr_plname.h"
#include "src/ui/theme.h"
#include "src/ui/ui.h"
#include "src/ui/vlist.h"

#define CHIP_X 90 /* the text starts after the 48 px chip at x KIT_MARGIN */
#define CHIP_H 48
#define PLUS_CHILD 5 /* the "New playlist..." chip, after the text row's five children */

/* Row 0 is "New playlist...", row i the scanned playlist i - 1. For a streamed song (spotify): the account's
 * playlists that it can change, sp.pl, after a New playlist... row for a Spotify song (TIDAL's page has none); with
 * none to show, a row says why (loading; failed, which a tap asks for again; none, on TIDAL's). */
static struct {
	nav_screen_t scr;
	lv_obj_t *header;
	vlist_t *list;
	rowcache_t *cache;
	char **paths; /* what the tap adds: kept until the next open, so a swipe back and forward still has them */
	size_t n;
	bool spotify;
} s;

typedef struct {
	char id[sizeof ((ui_sp_item_t *)0)->id], name[sizeof ((ui_sp_item_t *)0)->title];
} sp_pl_t;

static struct {
	char path[96]; /* the song's, kept as s.paths are */
	sp_pl_t *pl;   /* copied: the list's items go with ui_spotify_changed */
	size_t n;
	ui_sp_list_t state;
} sp;

/* The Spotify playlists the account can change, from the playlists list. */
static void sp_read(void) {
	const ui_actions_t *a = ui_actions();
	const ui_sp_item_t *it = NULL;
	size_t n = 0, k = 0;
	sp.state = a && a->sp_list ? a->sp_list(sp_service_of(sp.path) == SVC_TIDAL ? "tidal:playlists" : "playlists", &it, &n) : UI_SP_FAILED;
	free(sp.pl);
	sp.pl = NULL;
	sp.n = 0;
	if (sp.state != UI_SP_READY) return;
	for (size_t i = 0; i < n; i++) k += it[i].editable;
	if (!k || !(sp.pl = calloc(k, sizeof *sp.pl))) return;
	for (size_t i = 0; i < n; i++)
		if (it[i].editable) {
			snprintf(sp.pl[sp.n].id, sizeof sp.pl[sp.n].id, "%s", it[i].id);
			snprintf(sp.pl[sp.n].name, sizeof sp.pl[sp.n].name, "%s", it[i].title);
			sp.n++;
		}
}

static void paths_free(void) {
	for (size_t i = 0; i < s.n; i++)
		free(s.paths[i]);
	free(s.paths);
	s.paths = NULL;
	s.n = 0;
}

bool pladd_append(const char *playlist_abs, const char *name, const char *const *abs, size_t n) {
	library_t *lib = ui_library();
	if (!lib) {
		ui_toast(tr("Playlists need the card"));
		return false;
	}
	plfile_t p;
	pl_err_t err = plfile_load(playlist_abs, library_root(lib), &p);
	size_t skipped = 0, added = 0;
	if (err == PL_OK) added = plfile_add(&p, abs, n, &skipped, &err);
	if (err == PL_OK && added) {
		err = plfile_save(&p, library_root(lib), library_extinf, lib);
		/* 0: the row could not be made; -1: pending, the file is saved and the next scan's end records it */
		if (err == PL_OK && library_playlist_saved(lib, playlist_abs) == 0) fprintf(stderr, "playlist row not saved: %s\n", playlist_abs);
	}
	plfile_free(&p);
	if (err == PL_FULL)
		/* TR: %s is the playlist's name (library data). */
		ui_toast(tr("%s is full"), name);
	else if (err == PL_UNREADABLE)
		ui_toast(tr("Playlist is damaged"));
	else if (err != PL_OK)
		ui_toast(tr("Could not save the playlist"));
	else if (!added)
		/* TR: %s is the playlist's name (library data). */
		ui_toast(tr("Already in %s"), name);
	else if (skipped)
	{
		char head[256], tail[64];
		/* TR: %zu is the number of tracks added, %s the playlist's name (library data): "Added 3 to Road trip". */
		snprintf(head, sizeof head, trn("Added %zu to %s", "Added %zu to %s", (long)added), added, name);
		/* TR: follows "Added 3 to Road trip": the number of tracks that were already in the playlist. */
		snprintf(tail, sizeof tail, trn("(%zu already there)", "(%zu already there)", (long)skipped), skipped);
		ui_toast("%s %s", head, tail);
	}
	else
		/* TR: %s is the playlist's name (library data). */
		ui_toast(tr("Added to %s"), name);
	return err == PL_OK || err == PL_FULL;
}

static size_t fetch(void *ud, size_t offset, size_t limit, void *out) {
	(void)ud;
	return ui_library() ? library_playlists(ui_library(), offset, limit, out) : 0;
}

static void refresh(void);

/* For a streamed song: 1 when the page has its New playlist... row first (Spotify's; TIDAL's has none), else 0. */
static size_t sp_new_rows(void) {
	return sp_service_of(sp.path) == SVC_SPOTIFY;
}

static void on_tap(lv_event_t *e) {
	size_t i = vlist_index_of(lv_event_get_current_target(e));
	if (s.spotify) {
		const ui_actions_t *a = ui_actions();
		size_t off = sp_new_rows();
		if (i < off) {
			plname_open_sp_create(sp.path);
		} else if (i - off < sp.n) {
			if (a && a->sp_pl_edit && a->sp_pl_edit(sp.path, sp.pl[i - off].id, true)) nav_back(); /* toasted either way */
		} else if (sp.state == UI_SP_FAILED) {
			refresh(); /* the failure was shown: this asks again */
		}
		return;
	}
	if (i == 0) {
		plname_open_create((const char *const *)s.paths, s.n);
		return;
	}
	const lib_playlist_t *p = rowcache_get(s.cache, i - 1);
	if (p && pladd_append(p->path, p->name, (const char *const *)s.paths, s.n)) nav_back();
}

static lv_obj_t *lead_chip(lv_obj_t *row, const char *glyph) {
	lv_obj_t *c = kit_icon_chip(row, glyph, false);
	lv_obj_set_pos(c, KIT_MARGIN, (KIT_ROW_H - CHIP_H) / 2);
	return c;
}

static lv_obj_t *make_row(void *ud, lv_obj_t *parent) {
	lv_obj_t *r = rows_make_text(ud, parent);
	rows_text_inset(r, CHIP_X);
	lead_chip(r, ICON_PLUS); /* PLUS_CHILD */
	lead_chip(r, ICON_PLAYLIST);
	lv_obj_add_event_cb(r, on_tap, LV_EVENT_SHORT_CLICKED, NULL);
	return r;
}

static void bind_row(void *ud, lv_obj_t *row, size_t i) {
	(void)ud;
	lv_obj_t *plus = lv_obj_get_child(row, PLUS_CHILD), *list = lv_obj_get_child(row, PLUS_CHILD + 1);
	size_t off = s.spotify ? sp_new_rows() : 1; /* the New playlist... rows */
	lv_obj_set_flag(plus, LV_OBJ_FLAG_HIDDEN, i >= off);
	lv_obj_set_flag(list, LV_OBJ_FLAG_HIDDEN, i < off || (s.spotify && i - off >= sp.n));
	if (i >= off && s.spotify) {
		if (i - off < sp.n) rows_bind(row, NULL, sp.pl[i - off].name, ROLE_TEXT, NULL, NULL);
		else if (sp.state == UI_SP_FAILED) rows_bind(row, NULL, tr("Couldn't load. Tap to retry"), ROLE_TEXT_DIM, NULL, NULL);
		else if (sp.state == UI_SP_READY) rows_bind(row, NULL, tr("No playlists you can add to"), ROLE_TEXT_DIM, NULL, NULL);
		else rows_bind(row, NULL, tr("Loading\xe2\x80\xa6"), ROLE_TEXT_DIM, NULL, NULL);
		return;
	}
	if (i == 0) {
		rows_bind(row, NULL, tr("New playlist\xe2\x80\xa6"), ROLE_TEXT, NULL, NULL);
		return;
	}
	const lib_playlist_t *p = rowcache_get(s.cache, i - 1);
	if (!p) {
		rows_clear(row);
		return;
	}
	rows_bind(row, NULL, p->name, ROLE_TEXT, NULL, NULL);
}

static void refresh(void) {
	if (s.spotify) {
		sp_read();
		/* With none to show, a row says why: loading, failed, or (with no New playlist... row) none. */
		size_t off = sp_new_rows();
		vlist_set_count(s.list, off + (sp.n ? sp.n : (sp.state != UI_SP_READY || !off)));
		vlist_rebind(s.list); /* the same count may have other texts */
		return;
	}
	rowcache_clear(s.cache);
	vlist_set_count(s.list, 1 + (ui_library() ? library_playlist_count(ui_library()) : 0));
}

static void show(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	refresh();
	vlist_scroll_to(s.list, scroll_y);
}

static int32_t scroll_y(void) {
	return vlist_scroll_y(s.list);
}

static void library_changed(void) {
	if (!s.spotify && !lv_obj_has_flag(s.scr.root, LV_OBJ_FLAG_HIDDEN)) refresh();
}

void pladd_spotify_changed(void) {
	if (s.spotify && s.list && !lv_obj_has_flag(s.scr.root, LV_OBJ_FLAG_HIDDEN)) refresh();
}

static bool available(intptr_t arg, const char *state) {
	(void)arg;
	(void)state;
	return s.spotify ? sp.path[0] != '\0' : ui_library() && s.n;
}

void sp_pladd_open(const char *path) {
	if (!path || strlen(path) >= sizeof sp.path) return;
	snprintf(sp.path, sizeof sp.path, "%s", path);
	s.spotify = true;
	nav_go(SCR_PLAYLIST_ADD, 0);
}

void pladd_open(const char *const *abs, size_t n) {
	if (!ui_library() || !n || !abs) {
		ui_toast(tr("Playlists need the card"));
		return;
	}
	paths_free();
	s.spotify = false;
	s.paths = calloc(n, sizeof *s.paths);
	if (!s.paths) return;
	for (size_t i = 0; i < n; i++) {
		if (!(s.paths[i] = strdup(abs[i]))) {
			paths_free();
			return;
		}
		s.n = i + 1;
	}
	nav_go(SCR_PLAYLIST_ADD, 0);
}

void pladd_create(void) {
	lv_obj_t *root = nav_make_root();
	s.scr = (nav_screen_t){.root = root, .show = show, .scroll_y = scroll_y, .library_changed = library_changed, .available = available};
	s.header = nav_header(root, tr("Add to playlist"), true);
	s.cache = rowcache_create(sizeof(lib_playlist_t), 32, 4, fetch, NULL);
	s.list = vlist_create(rows_body(root), KIT_ROW_H, 0, make_row, bind_row, NULL);
	vlist_set_fastscroll(s.list, NULL, NULL);
	nav_header_track(s.header, vlist_scroller(s.list));
	nav_register(SCR_PLAYLIST_ADD, &s.scr);
}
