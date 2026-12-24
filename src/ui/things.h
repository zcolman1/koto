/* The person's own things a button can be set to: a playlist, an album, an artist, a genre or a radio station. Listed
 * for the picker (scr_buttons.c), and found again and played or opened when the button is pressed (keyact.c) by a key
 * that a rescan does not change (thing_row_t.key), never by a row id. */
#ifndef R1_UI_THINGS_H
#define R1_UI_THINGS_H

#include <stdbool.h>
#include <stddef.h>

#include "src/app/keybind.h"

typedef struct {
	char name[128], line[160];
	char key[512]; /* a playlist's path under the root, an album's identity, an artist's name, a genre's key, a station's uuid */
} thing_row_t;

size_t things_count(kb_kind_t kind);
/* Up to limit rows from offset, by name (stations: in the person's order); how many. */
size_t things_fetch(kb_kind_t kind, size_t offset, size_t limit, thing_row_t *out);

/* Each does it to the thing with this key, name being what to call it, and says in a toast what plays or why it cannot.
 * True when it was done. */
bool thing_play(kb_kind_t kind, const char *key, const char *name, bool shuffle);
bool thing_open(kb_kind_t kind, const char *key, const char *name);
/* The song playing, at the end of the playlist. */
bool thing_add_playing(const char *playlist_key, const char *name);

/* One album from its start: any at random, or the one added last. */
bool things_play_an_album(bool newest);
/* The songs played most, shuffled. */
bool things_shuffle_most_played(void);

/* A file or a folder was renamed or moved (paths under the root): the buttons set to a playlist at or under it follow,
 * and those set to an album whose identity changed with it (n of them, old and new in step). */
void things_moved(const char *old_rel, const char *new_rel, const char *const *old_ids, const char *const *new_ids, size_t n);

#endif
