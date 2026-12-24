#ifndef R1_APP_KEYBIND_H
#define R1_APP_KEYBIND_H

#include <stdbool.h>
#include <stdint.h>

#include "src/device/keys.h"

/* What the side buttons and the in-line remote do (Settings > Controls > Button actions): an action for each button's
 * press, double press and hold, and for one, two and three clicks of the remote. At first next's hold is the
 * previous track, as the R1 has no button for that (a double press would have every single one wait for a second). The power button has its hold alone, the power page at first; its
 * press is the screen, and both are standby.h's to tell apart. A button with neither a double press nor a hold acts as it goes down; one with either waits to see which
 * it is. Pure: times are CLOCK_MONOTONIC ms. */

#define KEYBIND_HOLD_MS 500u   /* held this long: its hold */
#define KEYBIND_DOUBLE_MS 350u /* a second press within this of the first: its double press */

typedef enum {
	KB_NOTHING,
	KB_PLAYPAUSE,
	KB_NEXT,
	KB_PREV,
	KB_VOL_UP, /* volume actions repeat while the button that did them stays down */
	KB_VOL_DOWN,
	KB_FORWARD, /* 30 s on */
	KB_BACK,    /* 15 s back */
	KB_SHUFFLE,
	KB_FAVOURITE, /* a book or an episode: a bookmark */
	KB_EQ,
	KB_NIGHT,
	KB_REPEAT,
	KB_AMBIENT,
	KB_SHUFFLE_FAVOURITES, /* start playing: the favourite songs, every song, or whole albums in a random order */
	KB_SHUFFLE_SONGS,
	KB_SHUFFLE_ALBUMS,
	KB_CONTINUE_BOOK, /* the audiobook heard last goes on */
	KB_SLEEP, /* the sleep timer: 15 more minutes, to 60, then off */
	KB_SPEED, /* a book's or an episode's speed: the next of a few */
	KB_SHUFFLE_FAV_ALBUMS,
	KB_SHUFFLE_MOST, /* the songs played most */
	KB_ALBUM_RANDOM, /* one album from its start: any, or the one added last */
	KB_ALBUM_NEWEST,
	KB_CONTINUE_PODCAST, /* the episode heard last goes on */
	KB_NEWEST_EPISODE,
	KB_EQ_NEXT, /* the next equalizer preset */
	KB_BLUETOOTH,
	KB_WIFI,
	KB_APPEARANCE, /* light or dark */
	KB_POWER_PAGE, /* the page that powers off or restarts */
	KB_PLAYLIST_PLAY, /* from here to KB_STATION_PLAY: one thing of the person's, the slot's keybind_what (keybind_thing) */
	KB_PLAYLIST_SHUFFLE,
	KB_PLAYLIST_OPEN,
	KB_PLAYLIST_ADD, /* the song playing, into it */
	KB_ALBUM_PLAY,
	KB_ALBUM_SHUFFLE,
	KB_ALBUM_OPEN,
	KB_ARTIST_PLAY,
	KB_ARTIST_SHUFFLE,
	KB_ARTIST_OPEN,
	KB_GENRE_PLAY,
	KB_GENRE_SHUFFLE,
	KB_STATION_PLAY,
	KB_OPEN_NOW_PLAYING, /* from here on: a page opened, in ui_page_t's order (ui.h) */
	KB_OPEN_QUEUE,
	KB_OPEN_FAVOURITES,
	KB_OPEN_PLAYLISTS,
	KB_OPEN_BOOKS,
	KB_OPEN_PODCASTS,
	KB_OPEN_RADIO,
	KB_OPEN_SPOTIFY,
	KB_OPEN_TIDAL,
	KB_OPEN_SEARCH,
	KB_OPEN_HOME,
	KB_OPEN_LYRICS,
	KB_OPEN_SONG_ALBUM, /* of the song playing */
	KB_OPEN_SONG_ARTIST,
	KB_OPEN_ALBUMS,
	KB_OPEN_ARTISTS,
	KB_OPEN_TRACKS,
	KB_OPEN_FOLDERS,
	KB_OPEN_EQ,
	KB_OPEN_BLUETOOTH,
	KB_OPEN_SETTINGS,
	KB_ACTION_COUNT
} kb_action_t;
#define KB_OPEN_FIRST KB_OPEN_NOW_PLAYING

/* What an action on one thing does, and to what kind of thing. */
typedef enum { KB_KIND_PLAYLIST, KB_KIND_ALBUM, KB_KIND_ARTIST, KB_KIND_GENRE, KB_KIND_STATION, KB_KINDS } kb_kind_t;
typedef enum { KB_DO_PLAY, KB_DO_SHUFFLE, KB_DO_OPEN, KB_DO_ADD, KB_DOS } kb_do_t;

typedef enum { KB_BTN_PLAY, KB_BTN_NEXT, KB_BTN_VOL_UP, KB_BTN_VOL_DOWN, KB_BTN_POWER, KB_BTN_COUNT } kb_button_t;
typedef enum { KB_PRESS, KB_DOUBLE, KB_HOLD, KB_GESTURES } kb_gesture_t;

/* A slot is one choice: a button's gesture, then the remote's clicks. */
#define KB_SLOT(button, gesture) ((int)(button) * KB_GESTURES + (int)(gesture))
#define KB_SLOT_REMOTE(clicks) (KB_BTN_COUNT * KB_GESTURES + (clicks) - 1) /* 1-3 clicks */
#define KB_SLOTS (KB_BTN_COUNT * KB_GESTURES + 3)

typedef struct {
	kb_action_t act[KB_SLOTS];
} keybind_map_t;

/* The slot's pref ("buttons.play.press"); NULL for one that is not offered and always KB_NOTHING: the volume buttons'
 * double press, as quick presses are how the volume is changed, and the power button's press and double press. */
const char *keybind_pref(int slot);
kb_action_t keybind_default(int slot);
/* False for an action that needs no thing. */
bool keybind_thing(kb_action_t a, kb_kind_t *kind, kb_do_t *what);
/* KB_NOTHING when the kind cannot do that. */
kb_action_t keybind_thing_action(kb_kind_t kind, kb_do_t what);
/* Beside a slot's pref, the thing its action is on, "buttons.play.hold.what": what finds it again after a rescan (a
 * playlist's path under the root, an album's identity, an artist's name, a genre's key, a station's uuid); and its name
 * for showing, "buttons.play.hold.name". false when the slot is not offered. */
#define KEYBIND_PREF_CAP 40
bool keybind_what_pref(int slot, char out[KEYBIND_PREF_CAP]);
bool keybind_name_pref(int slot, char out[KEYBIND_PREF_CAP]);
/* The action's name in the prefs ("playpause"). */
const char *keybind_name(kb_action_t a);
/* The pref's value: the slot's default for NULL or a name it does not know. */
kb_action_t keybind_parse(int slot, const char *value);
/* Every slot from the prefs (get is prefs_get). */
void keybind_load(keybind_map_t *m, const char *(*get)(const char *key, const char *def));
/* Every side button does what it did at first (the remote is not looked at). */
bool keybind_sides_default(const keybind_map_t *m);
/* The side button behind a key; -1 for the power key (its hold is standby.h's), none, or previous, which the R1 has no button for. */
int keybind_button(key_action_t key);
/* The key an action is (KEY_ACT_NONE for the ones that are not a key's). */
key_action_t keybind_key(kb_action_t a);

typedef struct {
	struct {
		enum { KB_IDLE, KB_DOWN, KB_BETWEEN } state; /* BETWEEN: let go, a second press may come */
		bool down;                                   /* it is held, whether or not it has acted */
		uint64_t hold_at, due;                       /* UINT64_MAX: none */
	} b[KB_BTN_COUNT];
} keybind_t; /* zeroed: idle */

/* Each returns the slot to act on now, or -1. Call keybind_take until it is -1 before a press, so that what is due comes
 * first. */
int keybind_press(keybind_t *k, const keybind_map_t *m, int button, uint64_t now);
int keybind_release(keybind_t *k, int button, uint64_t now);
int keybind_take(keybind_t *k, uint64_t now);
/* When to call keybind_take; UINT64_MAX when nothing waits. */
uint64_t keybind_deadline(const keybind_t *k);
/* The slot's button is held (never the remote's). */
bool keybind_held(const keybind_t *k, int slot);
/* Forgets every press under way: its release does nothing. */
void keybind_reset(keybind_t *k);

#endif
