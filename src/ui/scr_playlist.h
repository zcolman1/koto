#ifndef R1_UI_SCR_PLAYLIST_H
#define R1_UI_SCR_PLAYLIST_H

#include <stddef.h>
#include <stdint.h>

/* Builds and registers the Playlist screen (SCR_PLAYLIST): arg 0 is
 * Favourites, else the id of a scanned playlist (lib_playlist_t.id), whose
 * file is read and resolved (src/library/m3u.h) each time it is opened. The
 * header has Play and Shuffle, then a row per track. */
void playlist_create(void);
/* A scanned playlist's tracks' absolute paths in its order (the entries that are on the card), in a malloc'd array
 * (NULL when none); free with library_free_paths. */
size_t playlist_paths(int64_t id, char ***out);

#endif
