#ifndef R1_UI_SCR_LIBRARY_H
#define R1_UI_SCR_LIBRARY_H

#include <stdbool.h>

/* Builds and registers the Library page (spec 6.4): Albums, Artists, Tracks, Playlists and Folders
 * under the large title, then the newest albums' covers, "Recently added"; it all scrolls, with Search in the bar.
 * Needs a library: Home never opens it without one. */
void library_page_create(void);

/* The bar's shuffles, for a button too (keyact.c): favourite or all, as whole albums in a random order or as songs.
 * open: Now Playing opens with it. False when there is nothing of the kind to play, or no library. */
typedef enum { LIBRARY_SHUFFLE_FAV_ALBUMS, LIBRARY_SHUFFLE_FAV_TRACKS, LIBRARY_SHUFFLE_ALBUMS, LIBRARY_SHUFFLE_TRACKS } library_shuffle_t;
bool library_page_shuffle(library_shuffle_t kind, bool open);

#endif
