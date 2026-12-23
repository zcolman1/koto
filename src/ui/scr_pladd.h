#ifndef R1_UI_SCR_PLADD_H
#define R1_UI_SCR_PLADD_H

#include <stdbool.h>
#include <stddef.h>

/* Builds and registers the Add to playlist page (SCR_PLAYLIST_ADD): "New playlist..." first, then the playlists the
 * scan found by name (Favourites is not one). */
void pladd_create(void);
/* Opens the picker for these absolute paths (copied). A tap on a playlist appends them, toasts the outcome and goes
 * back; "New playlist..." opens the namer (scr_plname.h) with them. */
void pladd_open(const char *const *abs, size_t n);
/* After either: the picker was opened from Now Playing, so leaving it backwards, a playlist chosen or not, opens that
 * again. */
void pladd_from_now_playing(void);
/* The picker or its namer is left for another page (their hide). */
void pladd_left(void);
/* Right before either goes back: with Now Playing to come over the page below, that page is shown without a slide. */
void pladd_going_back(void);
/* Appends abs[0..n) to the playlist at playlist_abs (named name in the toast): load, add, save, the library's row.
 * Toasts "Added to <name>", "Added <k> to <name> (<s> already there)", "Already in <name>", "<name> is full" or
 * "Could not save the playlist". False only for the last (the person stays where they are). A save the library could
 * not record yet (a scan runs) is not a failure. */
bool pladd_append(const char *playlist_abs, const char *name, const char *const *abs, size_t n);

/* Opens the picker for a streamed song (its path, copied): New playlist..., then the account's playlists on its
 * service that it can change, by name. A tap adds the song (sp_pl_edit, which toasts) and goes back. */
void sp_pladd_open(const char *path);
/* The streamed playlists changed (ui_spotify_changed): the picker, shown for a streamed song, reads them again. */
void pladd_spotify_changed(void);

#endif
