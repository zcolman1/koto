#ifndef R1_UI_SCR_PLAYLISTS_H
#define R1_UI_SCR_PLAYLISTS_H

#include <stddef.h>

#include "lvgl.h"
#include "src/library/library.h"

/* Builds and registers the Playlists screen (SCR_PLAYLISTS): the playlists the
 * scan found, by name. A row opens SCR_PLAYLIST. */
void playlists_create(void);
/* The sheet a hold on the playlist opens: Play next, Add to queue, Rename and Delete. changed (may be NULL) is called
 * after a Delete, with the sheet closed; a Rename is a page of its own (plname_open_rename). */
void playlists_sheet(const lib_playlist_t *p, void (*changed)(void));
/* A playlist's folder relative to the card's root ("" at the root), its row's second line. */
void playlists_folder(const char *path, char *out, size_t cap);
/* The mosaic m shows p's covers and chip, the icon in its place, hides; with no cover that has a picture, the other way
 * round (p NULL: neither shows). */
void playlists_lead(lv_obj_t *m, lv_obj_t *chip, const lib_playlist_t *p);

#endif
