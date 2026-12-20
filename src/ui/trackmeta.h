#ifndef R1_UI_TRACKMETA_H
#define R1_UI_TRACKMETA_H

#include <stdbool.h>

#include "src/library/library.h"

/* The one lookup of a queued path's title, artist, album, duration and cover for the screens (Now Playing,
 * the mini player, the Queue) and, through them, a car's display: a Spotify path
 * ("spotify:track:<id>") is asked of the app (ui_actions_t.track_meta), any other of the library, then of the app
 * (the podcast episode queued). False when the path is not known (the caller falls back to the file name). */
bool ui_track_meta(const char *path, lib_track_t *out);
/* ui_track_meta for a bind that shows the cover: a Spotify track's cover is also asked for (sp_cover) when it is
 * not made yet. Callers that only read titles or lengths (the Queue's totals) use ui_track_meta. */
bool ui_track_meta_art(const char *path, lib_track_t *out);

/* The cover key ("" for none) of what plays: for a book (book, its key, non-empty) the book's cover, else
 * ui_track_meta_art's for path (NULL: nothing loaded). As the lock screen finds it. True when the key is not "". */
bool ui_cover_key(const char *path, const char *book, char *out, size_t n);

/* A station's path ("radio:<uuid>"). */
bool ui_is_station(const char *path);
/* The line under a station's title (Now Playing, the mini player): "Connecting…" or "Reconnecting…" while it does
 * so, else name (its metadata's artist: the station's name). *busy (may be NULL): it connects or reconnects, so the
 * play button shows pause. Any other path: name, not busy. */
const char *ui_station_line(const char *path, const char *name, bool *busy);

/* path is a streaming service's track (Spotify, TIDAL): no file, its metadata is the app's. */
bool ui_is_stream(const char *path);

#endif
