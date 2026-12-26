#include "src/app/keybind.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

static const struct {
	const char *pref;
	kb_action_t def;
} slots[KB_SLOTS] = {
	[KB_SLOT(KB_BTN_PLAY, KB_PRESS)] = {"buttons.play.press", KB_PLAYPAUSE},
	[KB_SLOT(KB_BTN_PLAY, KB_DOUBLE)] = {"buttons.play.double", KB_NOTHING},
	[KB_SLOT(KB_BTN_PLAY, KB_HOLD)] = {"buttons.play.hold", KB_NOTHING},
	[KB_SLOT(KB_BTN_NEXT, KB_PRESS)] = {"buttons.next.press", KB_NEXT},
	[KB_SLOT(KB_BTN_NEXT, KB_DOUBLE)] = {"buttons.next.double", KB_NOTHING},
	[KB_SLOT(KB_BTN_NEXT, KB_HOLD)] = {"buttons.next.hold", KB_PREV},
	[KB_SLOT(KB_BTN_VOL_UP, KB_PRESS)] = {"buttons.volup.press", KB_VOL_UP},
	[KB_SLOT(KB_BTN_VOL_UP, KB_DOUBLE)] = {"buttons.volup.double", KB_NOTHING},
	[KB_SLOT(KB_BTN_VOL_UP, KB_HOLD)] = {"buttons.volup.hold", KB_NOTHING},
	[KB_SLOT(KB_BTN_VOL_DOWN, KB_PRESS)] = {"buttons.voldown.press", KB_VOL_DOWN},
	[KB_SLOT(KB_BTN_VOL_DOWN, KB_DOUBLE)] = {"buttons.voldown.double", KB_NOTHING},
	[KB_SLOT(KB_BTN_VOL_DOWN, KB_HOLD)] = {"buttons.voldown.hold", KB_NOTHING},
	[KB_SLOT(KB_BTN_POWER, KB_DOUBLE)] = {"buttons.power.double", KB_NOTHING},
	[KB_SLOT(KB_BTN_POWER, KB_HOLD)] = {"buttons.power.hold", KB_POWER_PAGE},
	[KB_SLOT_REMOTE(1)] = {"buttons.remote.one", KB_PLAYPAUSE},
	[KB_SLOT_REMOTE(2)] = {"buttons.remote.two", KB_NEXT},
	[KB_SLOT_REMOTE(3)] = {"buttons.remote.three", KB_PREV},
};

static const char *const names[KB_ACTION_COUNT] = {
	[KB_NOTHING] = "none",
	[KB_PLAYPAUSE] = "playpause",
	[KB_NEXT] = "next",
	[KB_PREV] = "prev",
	[KB_VOL_UP] = "volup",
	[KB_VOL_DOWN] = "voldown",
	[KB_FORWARD] = "forward",
	[KB_BACK] = "back",
	[KB_SHUFFLE] = "shuffle",
	[KB_FAVOURITE] = "favourite",
	[KB_EQ] = "eq",
	[KB_NIGHT] = "night",
	[KB_REPEAT] = "repeat",
	[KB_AMBIENT] = "ambient",
	[KB_SHUFFLE_FAVOURITES] = "shuffle.favourites",
	[KB_SHUFFLE_SONGS] = "shuffle.songs",
	[KB_SHUFFLE_ALBUMS] = "shuffle.albums",
	[KB_CONTINUE_BOOK] = "continue.book",
	[KB_SLEEP] = "sleep",
	[KB_SPEED] = "speed",
	[KB_SHUFFLE_FAV_ALBUMS] = "shuffle.favalbums",
	[KB_SHUFFLE_MOST] = "shuffle.most",
	[KB_ALBUM_RANDOM] = "album.random",
	[KB_ALBUM_NEWEST] = "album.newest",
	[KB_CONTINUE_PODCAST] = "continue.podcast",
	[KB_NEWEST_EPISODE] = "newest.episode",
	[KB_EQ_NEXT] = "eq.next",
	[KB_BLUETOOTH] = "bluetooth",
	[KB_WIFI] = "wifi",
	[KB_APPEARANCE] = "appearance",
	[KB_POWER_PAGE] = "power",
	[KB_PLAYLIST_PLAY] = "playlist.play",
	[KB_PLAYLIST_SHUFFLE] = "playlist.shuffle",
	[KB_PLAYLIST_OPEN] = "playlist.open",
	[KB_PLAYLIST_ADD] = "playlist.add",
	[KB_ALBUM_PLAY] = "album.play",
	[KB_ALBUM_SHUFFLE] = "album.shuffle",
	[KB_ALBUM_OPEN] = "album.open",
	[KB_ARTIST_PLAY] = "artist.play",
	[KB_ARTIST_SHUFFLE] = "artist.shuffle",
	[KB_ARTIST_OPEN] = "artist.open",
	[KB_GENRE_PLAY] = "genre.play",
	[KB_GENRE_SHUFFLE] = "genre.shuffle",
	[KB_STATION_PLAY] = "station.play",
	[KB_OPEN_NOW_PLAYING] = "open.nowplaying",
	[KB_OPEN_QUEUE] = "open.queue",
	[KB_OPEN_FAVOURITES] = "open.favourites",
	[KB_OPEN_PLAYLISTS] = "open.playlists",
	[KB_OPEN_BOOKS] = "open.audiobooks",
	[KB_OPEN_PODCASTS] = "open.podcasts",
	[KB_OPEN_RADIO] = "open.radio",
	[KB_OPEN_SPOTIFY] = "open.spotify",
	[KB_OPEN_TIDAL] = "open.tidal",
	[KB_OPEN_SEARCH] = "open.search",
	[KB_OPEN_HOME] = "open.home",
	[KB_OPEN_LYRICS] = "open.lyrics",
	[KB_OPEN_SONG_ALBUM] = "open.songalbum",
	[KB_OPEN_SONG_ARTIST] = "open.songartist",
	[KB_OPEN_ALBUMS] = "open.albums",
	[KB_OPEN_ARTISTS] = "open.artists",
	[KB_OPEN_TRACKS] = "open.tracks",
	[KB_OPEN_FOLDERS] = "open.folders",
	[KB_OPEN_EQ] = "open.equalizer",
	[KB_OPEN_BLUETOOTH] = "open.bluetooth",
	[KB_OPEN_SETTINGS] = "open.settings",
};

/* KB_NOTHING (0): the kind has none. */
static const kb_action_t things[KB_KINDS][KB_DOS] = {
	[KB_KIND_PLAYLIST] = {[KB_DO_PLAY] = KB_PLAYLIST_PLAY, [KB_DO_SHUFFLE] = KB_PLAYLIST_SHUFFLE,
		[KB_DO_OPEN] = KB_PLAYLIST_OPEN, [KB_DO_ADD] = KB_PLAYLIST_ADD},
	[KB_KIND_ALBUM] = {[KB_DO_PLAY] = KB_ALBUM_PLAY, [KB_DO_SHUFFLE] = KB_ALBUM_SHUFFLE, [KB_DO_OPEN] = KB_ALBUM_OPEN},
	[KB_KIND_ARTIST] = {[KB_DO_PLAY] = KB_ARTIST_PLAY, [KB_DO_SHUFFLE] = KB_ARTIST_SHUFFLE, [KB_DO_OPEN] = KB_ARTIST_OPEN},
	[KB_KIND_GENRE] = {[KB_DO_PLAY] = KB_GENRE_PLAY, [KB_DO_SHUFFLE] = KB_GENRE_SHUFFLE},
	[KB_KIND_STATION] = {[KB_DO_PLAY] = KB_STATION_PLAY},
};

bool keybind_thing(kb_action_t a, kb_kind_t *kind, kb_do_t *what) {
	for (int k = 0; a != KB_NOTHING && k < KB_KINDS; k++)
		for (int d = 0; d < KB_DOS; d++) {
			if (things[k][d] != a) continue;
			if (kind) *kind = (kb_kind_t)k;
			if (what) *what = (kb_do_t)d;
			return true;
		}
	return false;
}

kb_action_t keybind_thing_action(kb_kind_t kind, kb_do_t what) {
	return (unsigned)kind < KB_KINDS && (unsigned)what < KB_DOS ? things[kind][what] : KB_NOTHING;
}

static bool pref_beside(int slot, const char *suffix, char out[KEYBIND_PREF_CAP]) {
	const char *pref = keybind_pref(slot);
	return pref && snprintf(out, KEYBIND_PREF_CAP, "%s.%s", pref, suffix) < KEYBIND_PREF_CAP;
}

bool keybind_what_pref(int slot, char out[KEYBIND_PREF_CAP]) {
	return pref_beside(slot, "what", out);
}

bool keybind_name_pref(int slot, char out[KEYBIND_PREF_CAP]) {
	return pref_beside(slot, "name", out);
}

const char *keybind_pref(int slot) {
	return slot >= 0 && slot < KB_SLOTS ? slots[slot].pref : NULL;
}

kb_action_t keybind_default(int slot) {
	return slot >= 0 && slot < KB_SLOTS ? slots[slot].def : KB_NOTHING;
}

const char *keybind_name(kb_action_t a) {
	return names[(unsigned)a < KB_ACTION_COUNT ? a : KB_NOTHING];
}

kb_action_t keybind_parse(int slot, const char *value) {
	for (int i = 0; value && i < KB_ACTION_COUNT; i++)
		if (strcmp(value, names[i]) == 0) return (kb_action_t)i;
	return keybind_default(slot);
}

void keybind_load(keybind_map_t *m, const char *(*get)(const char *key, const char *def)) {
	for (int i = 0; i < KB_SLOTS; i++)
		m->act[i] = slots[i].pref ? keybind_parse(i, get(slots[i].pref, NULL)) : KB_NOTHING;
}

bool keybind_sides_default(const keybind_map_t *m) {
	for (int i = 0; i < KB_SLOT_REMOTE(1); i++)
		if (m->act[i] != slots[i].def) return false;
	return true;
}

int keybind_button(key_action_t key) {
	switch (key) {
	case KEY_ACT_PLAYPAUSE: return KB_BTN_PLAY;
	case KEY_ACT_NEXT: return KB_BTN_NEXT;
	case KEY_ACT_VOL_UP: return KB_BTN_VOL_UP;
	case KEY_ACT_VOL_DOWN: return KB_BTN_VOL_DOWN;
	default: return -1;
	}
}

key_action_t keybind_key(kb_action_t a) {
	switch (a) {
	case KB_PLAYPAUSE: return KEY_ACT_PLAYPAUSE;
	case KB_NEXT: return KEY_ACT_NEXT;
	case KB_PREV: return KEY_ACT_PREV;
	case KB_VOL_UP: return KEY_ACT_VOL_UP;
	case KB_VOL_DOWN: return KEY_ACT_VOL_DOWN;
	default: return KEY_ACT_NONE;
	}
}

int keybind_press(keybind_t *k, const keybind_map_t *m, int button, uint64_t now) {
	if (button < 0 || button >= KB_BTN_COUNT) return -1;
	k->b[button].down = true;
	if (k->b[button].state == KB_BETWEEN) {
		k->b[button].state = KB_IDLE;
		return KB_SLOT(button, KB_DOUBLE);
	}
	bool dbl = m->act[KB_SLOT(button, KB_DOUBLE)] != KB_NOTHING, hold = m->act[KB_SLOT(button, KB_HOLD)] != KB_NOTHING;
	if (!dbl && !hold) {
		k->b[button].state = KB_IDLE;
		return KB_SLOT(button, KB_PRESS);
	}
	k->b[button].state = KB_DOWN;
	k->b[button].hold_at = hold ? now + KEYBIND_HOLD_MS : UINT64_MAX;
	k->b[button].due = dbl ? now + KEYBIND_DOUBLE_MS : UINT64_MAX;
	return -1;
}

int keybind_release(keybind_t *k, int button, uint64_t now) {
	if (button < 0 || button >= KB_BTN_COUNT) return -1;
	k->b[button].down = false;
	if (k->b[button].state != KB_DOWN) return -1; /* it has acted, or its press was not taken */
	if (now >= k->b[button].hold_at) { /* its timer not yet in */
		k->b[button].state = KB_IDLE;
		return KB_SLOT(button, KB_HOLD);
	}
	if (k->b[button].due != UINT64_MAX && now < k->b[button].due) {
		k->b[button].state = KB_BETWEEN;
		return -1;
	}
	k->b[button].state = KB_IDLE;
	return KB_SLOT(button, KB_PRESS);
}

/* When button i acts if nothing more happens to it: held, its hold when it has one, else its press once no second one
 * can come; let go, its press the same way. */
static uint64_t acts_at(const keybind_t *k, int i) {
	if (k->b[i].state == KB_IDLE) return UINT64_MAX;
	if (k->b[i].state == KB_DOWN && k->b[i].hold_at != UINT64_MAX) return k->b[i].hold_at;
	return k->b[i].due;
}

int keybind_take(keybind_t *k, uint64_t now) {
	for (int i = 0; i < KB_BTN_COUNT; i++) {
		if (now < acts_at(k, i) || k->b[i].state == KB_IDLE) continue;
		bool hold = k->b[i].state == KB_DOWN && k->b[i].hold_at != UINT64_MAX;
		k->b[i].state = KB_IDLE;
		return KB_SLOT(i, hold ? KB_HOLD : KB_PRESS);
	}
	return -1;
}

uint64_t keybind_deadline(const keybind_t *k) {
	uint64_t at = UINT64_MAX;
	for (int i = 0; i < KB_BTN_COUNT; i++)
		if (acts_at(k, i) < at) at = acts_at(k, i);
	return at;
}

bool keybind_held(const keybind_t *k, int slot) {
	return slot >= 0 && slot < KB_BTN_COUNT * KB_GESTURES && k->b[slot / KB_GESTURES].down;
}

void keybind_reset(keybind_t *k) {
	memset(k, 0, sizeof *k);
}
