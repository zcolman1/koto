/* Spotify's cover thumbnails (step 5g), and since then the podcasts' and the stations' (the log says "covers:"): the
 * covers fetched are made into the four thumbnail sizes and kept on the card, in <library db dir>/spotify-covers/,
 * apart from the library's own covers directory (its cover pass deletes the files it does not know). The thumbnail
 * loader reads them by the key "S<15 hex>" (sp_cover_key, thumbs.h, thumbs_set_spotify_dir): file 0<15 hex>.r1c.
 *
 * Threads: a worker learns the sets on the card, then makes and writes the thumbnails (one at a time, in the
 * background: bgprio, uigate), and syncs them many at once (thumb_sync); everything else is the UI thread's. The worker's finished covers are announced on an fd the main
 * loop polls (spcovers_event_fd), whose handler calls spcovers_dispatch.
 * The directory keeps at most 400 sets: before a write, the oldest by mtime beyond that are deleted
 * (R1_SPOTIFY_COVER_SETS=<n> lowers the number, for the host checks).
 * No card, no covers: spcovers_start is not called without a library, and every cover is a placeholder. */
#ifndef R1_APP_SPCOVERS_H
#define R1_APP_SPCOVERS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SPCOVERS_MAX_SETS 400

/* Makes dir if needed and starts the worker, which learns the sets in it; logs "covers: in <dir> ...". False
 * when the directory or the worker cannot be made (no covers then). */
bool spcovers_start(const char *dir);
/* A cover for key arrived (jpeg is copied): made into thumbnails and written on the worker, then
 * thumbs_forget_failed() and ui_spotify_changed() on the UI thread. Dropped when the queue (8) is full. */
void spcovers_want(const char *key, const uint8_t *jpeg, size_t len);
/* As spcovers_want, for the picture in the file at path, which it takes (renamed into the directory, as
 * <key>.in, and deleted once made or failed): it is read as it decodes (a PNG of up to 32 MiB, a JPEG of
 * 8). The podcasts' covers and the radio's logos. False when it was not taken (not started, busy,
 * the queue full, or the file could not be moved, which is logged): the caller still owns the file. */
bool spcovers_want_file(const char *key, const char *path);
/* Its picture is queued or being made (from spcovers_want until the worker has written it or failed): not
 * asked for or made again meanwhile. */
bool spcovers_busy(const char *key);
/* Its 64 px file exists. */
bool spcovers_have(const char *key);
/* A COVER for key failed, or its picture could not be made: not asked for again for a minute. Without a
 * card (spcovers_start not run) every key counts as failed. */
void spcovers_fail(const char *key);
bool spcovers_failed(const char *key);
/* The worker's last failure for key was the picture itself (not an image, too large, damaged), not the card, the
 * memory or a read: worth remembering for good. */
bool spcovers_unmakeable(const char *key);
/* The fd for the main loop; -1 before spcovers_start. spcovers_dispatch handles what the worker finished. */
int spcovers_event_fd(void);
void spcovers_dispatch(void);
/* Stops and joins the worker. */
void spcovers_shutdown(void);

#endif
