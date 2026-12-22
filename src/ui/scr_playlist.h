#ifndef R1_UI_SCR_PLAYLIST_H
#define R1_UI_SCR_PLAYLIST_H

#include <stddef.h>
#include <stdint.h>

/* Builds and registers the Playlist screen (SCR_PLAYLIST): arg 0 is
 * Favourites, else the id of a scanned playlist (lib_playlist_t.id), whose
 * file is read and resolved (src/library/m3u.h) each time it is opened. The
 * header is the artist page's (PAGEHDR_*, the backdrop from the first cover):
 * the name, the tracks and their total time, Play and Shuffle; then a row per
 * track. Favourites', once a favourite has a cover, is wallhdr.h's: the covers
 * of those added last, across the top. A file playlist's bar has Edit (handles to drag the rows by, and a
 * button on each that removes it) and More (the queue, Rename, Delete). */
void playlist_create(void);
/* A scanned playlist's tracks' absolute paths in its order (the entries that are on the card), in a malloc'd array
 * (NULL when none); free with library_free_paths. */
size_t playlist_paths(int64_t id, char ***out);
/* Favourites is about to be opened (its row shows): its covers start loading. */
void playlist_favourites_prepare(void);

#endif
