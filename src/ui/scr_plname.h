#ifndef R1_UI_SCR_PLNAME_H
#define R1_UI_SCR_PLNAME_H

#include <stddef.h>
#include <stdint.h>

/* Builds and registers the namer (SCR_PLAYLIST_NAME): a field, the rule line and the keyboard. */
void plname_create(void);
/* New playlist: Create makes <root>/Playlists/<name>.m3u8 holding abs[0..n) (copied; n may be 0), then goes back
 * past the picker (if it is below) to where the add started. */
void plname_open_create(const char *const *abs, size_t n);
/* New streamed playlist: Create makes it on the song's service (Spotify or TIDAL) holding the song (its path, copied; sp_pl_create, which
 * toasts), then goes back past the picker as above. Any character but a control one may be typed. */
void plname_open_sp_create(const char *path);
/* Rename: the field starts with the playlist's name; Rename renames the file (keeping its extension) and the
 * library's row id, then goes back. */
void plname_open_rename(const char *abs_path, int64_t id);

#endif
