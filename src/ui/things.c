#include "src/ui/things.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "src/core/fsutil.h"
#include "src/core/lang.h"
#include "src/core/prefs.h"
#include "src/library/library.h"
#include "src/library/userdata.h"
#include "src/ui/fmt.h"
#include "src/ui/nav.h"
#include "src/ui/origin.h"
#include "src/ui/scr_artist.h"
#include "src/ui/scr_pladd.h"
#include "src/ui/scr_playlist.h"
#include "src/ui/ui.h"

/* ---- the lists ------------------------------------------------------------- */

size_t things_count(kb_kind_t kind) {
	library_t *lib = ui_library();
	const ui_actions_t *a = ui_actions();
	switch (kind) {
	case KB_KIND_PLAYLIST: return lib ? library_playlist_count(lib) : 0;
	case KB_KIND_ALBUM: return lib ? library_album_count(lib, NULL) : 0;
	case KB_KIND_ARTIST: return lib ? library_artist_count(lib, NULL) : 0;
	case KB_KIND_GENRE: return lib ? library_genre_count(lib) : 0;
	case KB_KIND_STATION: {
		ui_station_t *st = malloc(UD_STATIONS_MAX * sizeof *st);
		size_t n = st && a && a->radio_stations ? a->radio_stations(st, UD_STATIONS_MAX) : 0;
		free(st);
		return n;
	}
	default: return 0;
	}
}

static void put_playlist(thing_row_t *r, const lib_playlist_t *p) {
	snprintf(r->name, sizeof r->name, "%s", p->name);
	library_rel(ui_library(), p->path, r->key, sizeof r->key);
}

static void put_album(thing_row_t *r, const lib_album_t *al) {
	char shown[128];
	snprintf(r->name, sizeof r->name, "%s", al->title);
	snprintf(r->line, sizeof r->line, "%s", fmt_shown_name(al->artist, shown, sizeof shown));
	library_album_identity(ui_library(), al->id, r->key, sizeof r->key);
}

static void put_artist(thing_row_t *r, const lib_artist_t *ar) {
	char shown[128], albums[64], tracks[64];
	snprintf(r->name, sizeof r->name, "%s", fmt_shown_name(ar->name, shown, sizeof shown));
	fmt_albums(albums, sizeof albums, (size_t)ar->albums);
	fmt_tracks(tracks, sizeof tracks, (size_t)ar->tracks);
	snprintf(r->line, sizeof r->line, "%s \xc2\xb7 %s", albums, tracks);
	snprintf(r->key, sizeof r->key, "%s", ar->name);
}

static void put_genre(thing_row_t *r, const lib_genre_t *g) {
	snprintf(r->name, sizeof r->name, "%s", g->name);
	fmt_albums(r->line, sizeof r->line, (size_t)g->albums);
	snprintf(r->key, sizeof r->key, "%s", g->key);
}

size_t things_fetch(kb_kind_t kind, size_t offset, size_t limit, thing_row_t *out) {
	library_t *lib = ui_library();
	const ui_actions_t *a = ui_actions();
	size_t n = 0;
	memset(out, 0, limit * sizeof *out);
	if (kind == KB_KIND_STATION) {
		ui_station_t *st = malloc(UD_STATIONS_MAX * sizeof *st);
		size_t all = st && a && a->radio_stations ? a->radio_stations(st, UD_STATIONS_MAX) : 0;
		for (size_t i = offset; i < all && n < limit; i++, n++) {
			snprintf(out[n].name, sizeof out[n].name, "%s", st[i].name);
			snprintf(out[n].line, sizeof out[n].line, "%s", st[i].line);
			snprintf(out[n].key, sizeof out[n].key, "%s", st[i].uuid);
		}
		free(st);
		return n;
	}
	if (!lib) return 0;
#define FETCH(type, query, put)                              \
	do {                                                     \
		type *v = malloc(limit * sizeof *v);                 \
		n = v ? query : 0;                                   \
		for (size_t i = 0; i < n; i++) put(&out[i], &v[i]);  \
		free(v);                                             \
	} while (0)
	switch (kind) {
	case KB_KIND_PLAYLIST: FETCH(lib_playlist_t, library_playlists(lib, offset, limit, v), put_playlist); break;
	case KB_KIND_ALBUM: FETCH(lib_album_t, library_albums(lib, NULL, offset, limit, v), put_album); break;
	case KB_KIND_ARTIST: FETCH(lib_artist_t, library_artists(lib, NULL, offset, limit, v), put_artist); break;
	case KB_KIND_GENRE: FETCH(lib_genre_t, library_genres(lib, offset, limit, v), put_genre); break;
	default: break;
	}
#undef FETCH
	return n;
}

/* ---- play and open --------------------------------------------------------- */

static bool gone(const char *name) {
	if (!ui_library()) ui_toast("%s", tr("No card"));
	/* TR: a toast: a button's playlist, album, artist, genre or station is no longer there; %s is its name */
	else ui_toast(tr("Can't find %s"), name);
	return false;
}

/* What plays, as the screen may show anything. */
static bool said(const char *name, bool shuffle) {
	/* TR: a toast; %s is a playlist, an album, an artist or a genre */
	if (shuffle) ui_toast(tr("Shuffling %s"), name);
	else ui_toast("%s", name);
	return true;
}

static bool play_query(const lib_track_query_t *q, bool shuffle, const char *label, const char *origin) {
	const ui_actions_t *a = ui_actions();
	size_t n = library_track_count(ui_library(), q), start = shuffle && n ? (size_t)rand() % n : 0;
	if (!n || !a) return false;
	char **paths;
	uint32_t seed = (uint32_t)rand();
	n = library_track_queue(ui_library(), q, LIB_QUEUE_PLAY_MAX, &start, shuffle ? &seed : NULL, &paths);
	if (n) a->play((const char *const *)paths, n, start, shuffle, label, origin);
	library_free_paths(paths, n);
	return n > 0;
}

static bool play_album(const lib_album_t *al, bool shuffle) {
	char origin[64];
	origin_of(origin, sizeof origin, SCR_ALBUM, (intptr_t)al->id, "");
	lib_track_query_t q = {.scope = LIB_TRACKS_ALBUM, .id = al->id};
	return play_query(&q, shuffle, al->title, origin);
}

static bool play_playlist(const lib_playlist_t *p, const char *rel, bool shuffle) {
	const ui_actions_t *a = ui_actions();
	char **paths, origin[64];
	size_t n = playlist_paths(p->id, &paths);
	origin_of(origin, sizeof origin, SCR_PLAYLIST, (intptr_t)p->id, "");
	if (n && a) {
		a->play((const char *const *)paths, n, shuffle ? (size_t)rand() % n : 0, shuffle, p->name, origin);
		userdata_playlist_played(ui_userdata(), rel, (int64_t)time(NULL)); /* for Playlists' Recently played */
	}
	library_free_paths(paths, n);
	return n > 0;
}

bool thing_play(kb_kind_t kind, const char *key, const char *name, bool shuffle) {
	library_t *lib = ui_library();
	const ui_actions_t *a = ui_actions();
	if (!lib || !a || !key[0]) return gone(name);
	bool played = false;
	switch (kind) {
	case KB_KIND_PLAYLIST: {
		lib_playlist_t p;
		if (!library_playlist_by_path(lib, key, &p)) return gone(name);
		if (!play_playlist(&p, key, shuffle)) {
			ui_toast("%s", tr("Nothing to play here"));
			return false;
		}
		played = true;
		break;
	}
	case KB_KIND_ALBUM: {
		lib_album_t al;
		played = library_album_by_identity(lib, key, &al) && play_album(&al, shuffle);
		break;
	}
	case KB_KIND_ARTIST: {
		lib_artist_t ar;
		if (!library_artist_by_name(lib, key, &ar)) return gone(name);
		char origin[256];
		origin_of(origin, sizeof origin, SCR_ARTIST, (intptr_t)ar.id, ar.name);
		lib_track_query_t q = artist_tracks_query(ar.id);
		played = play_query(&q, shuffle, name, origin);
		break;
	}
	case KB_KIND_GENRE: {
		lib_track_query_t q = {.scope = LIB_TRACKS_ALL, .sort = LIB_TRACK_SORT_ALBUM, .genre_key = key};
		played = play_query(&q, shuffle, name, "");
		break;
	}
	case KB_KIND_STATION: {
		ud_station_t *st = malloc(sizeof *st);
		played = st && a->radio_play && userdata_station_get(ui_userdata(), key, st);
		free(st);
		if (played) a->radio_play(key);
		break;
	}
	default: break;
	}
	return played ? said(name, shuffle) : gone(name);
}

bool thing_open(kb_kind_t kind, const char *key, const char *name) {
	library_t *lib = ui_library();
	lib_playlist_t p;
	lib_album_t al;
	lib_artist_t ar;
	if (!lib || !key[0]) return gone(name);
	if (kind == KB_KIND_PLAYLIST && library_playlist_by_path(lib, key, &p)) return ui_open_route(SCR_PLAYLIST, (intptr_t)p.id, NULL);
	if (kind == KB_KIND_ALBUM && library_album_by_identity(lib, key, &al)) return ui_open_route(SCR_ALBUM, (intptr_t)al.id, NULL);
	if (kind == KB_KIND_ARTIST && library_artist_by_name(lib, key, &ar)) return ui_open_route(SCR_ARTIST, (intptr_t)ar.id, ar.name);
	return gone(name);
}

bool thing_add_playing(const char *playlist_key, const char *name) {
	const char *path = ui_playing_path();
	lib_playlist_t p;
	lib_track_t t;
	if (!path[0]) {
		ui_toast("%s", tr("Not playing"));
		return false;
	}
	if (*ui_playing_book() || !ui_library() || !library_track_by_path(ui_library(), path, &t)) {
		ui_toast("%s", tr("Not in the library"));
		return false;
	}
	if (!library_playlist_by_path(ui_library(), playlist_key, &p)) return gone(name);
	return pladd_append(p.path, p.name, &path, 1); /* it says what came of it */
}

bool things_play_an_album(bool newest) {
	library_t *lib = ui_library();
	size_t n = lib ? library_album_count(lib, NULL) : 0;
	lib_album_query_t q = {.sort = newest ? LIB_SORT_RECENT : LIB_SORT_TITLE};
	lib_album_t al;
	if (!n || library_albums(lib, &q, newest ? 0 : (size_t)rand() % n, 1, &al) != 1 || !play_album(&al, false)) {
		ui_toast("%s", lib ? tr("No music yet") : tr("No card"));
		return false;
	}
	return said(al.title, false);
}

bool things_shuffle_most_played(void) {
	library_t *lib = ui_library();
	const ui_actions_t *a = ui_actions();
	lib_track_t *t = lib && a ? malloc(LIB_HIST_MAX * sizeof *t) : NULL;
	size_t n = t ? library_history_tracks(lib, LIB_HIST_MOST, 0, LIB_HIST_MAX, t, NULL) : 0;
	const char **paths = n ? malloc(n * sizeof *paths) : NULL;
	if (paths) {
		for (size_t i = 0; i < n; i++) paths[i] = t[i].path;
		a->play(paths, n, (size_t)rand() % n, 1, tr("Most played tracks"), "");
		ui_toast("%s", tr("Shuffling your most played"));
	} else {
		ui_toast("%s", lib ? tr("Nothing played yet") : tr("No card"));
	}
	bool played = paths != NULL;
	free(paths);
	free(t);
	return played;
}

/* What a button is set to, after the move; false when it is not of it. name: what to call it now. */
static bool moved_to(kb_kind_t kind, const char *key, const char *old_rel, const char *new_rel, const char *const *old_ids,
					 const char *const *new_ids, size_t n, thing_row_t *to) {
	if (kind == KB_KIND_PLAYLIST) {
		if (!fs_repath(key, old_rel, new_rel, to->key, sizeof to->key)) return false;
		const char *slash = strrchr(to->key, '/'), *base = slash ? slash + 1 : to->key, *dot = strrchr(base, '.');
		snprintf(to->name, sizeof to->name, "%.*s", dot && dot > base ? (int)(dot - base) : (int)strlen(base), base);
		return true;
	}
	for (size_t i = 0; kind == KB_KIND_ALBUM && i < n; i++) {
		if (strcmp(key, old_ids[i]) != 0 || strlen(new_ids[i]) >= sizeof to->key) continue;
		strcpy(to->key, new_ids[i]);
		lib_album_t al;
		if (library_album_by_identity(ui_library(), to->key, &al)) snprintf(to->name, sizeof to->name, "%s", al.title);
		return true;
	}
	return false;
}

void things_moved(const char *old_rel, const char *new_rel, const char *const *old_ids, const char *const *new_ids, size_t n) {
	const ui_actions_t *a = ui_actions();
	keybind_map_t m;
	keybind_load(&m, prefs_get);
	for (int i = 0; a && a->set_button && i < KB_SLOTS; i++) {
		char what[KEYBIND_PREF_CAP], name[KEYBIND_PREF_CAP];
		kb_kind_t kind;
		if (!keybind_thing(m.act[i], &kind, NULL) || !keybind_what_pref(i, what) || !keybind_name_pref(i, name)) continue;
		thing_row_t to = {0};
		snprintf(to.name, sizeof to.name, "%s", prefs_get(name, ""));
		if (moved_to(kind, prefs_get(what, ""), old_rel, new_rel, old_ids, new_ids, n, &to))
			a->set_button(i, (int)m.act[i], to.key, to.name);
	}
}
