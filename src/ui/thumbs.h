/* Cover thumbnails for the UI: a loader thread that reads .r1c files
 * (thumb_read, which decodes a size's blocks; a library cover without one is
 * read from its old .r1t of that size, until the cover pass converts it) in
 * front of a 2 MiB thumbcache. Everything but the thread belongs to the UI
 * thread. */
#ifndef R1_UI_THUMBS_H
#define R1_UI_THUMBS_H

#include <stdbool.h>
#include <stdint.h>

/* Starts the loader over the thumbnails in covers_dir (library_covers_dir).
 * False when the thread or its queue cannot be made. */
bool thumbs_init(const char *covers_dir);
/* Readable while finished loads wait for thumbs_dispatch; -1 before init. */
int thumbs_event_fd(void);
/* For the main loop: moves the finished loads into the cache, then calls the
 * ready callback once if any pixels came in. */
void thumbs_dispatch(void);
void thumbs_set_ready_cb(void (*ready)(void));
/* Keys "S<15 hex>" (Spotify's covers, spcovers.h) are read from <dir>/0<15 hex>.r1c: the library's cover
 * pass deletes unknown files in its own directory, so Spotify's live in their own. Call after thumbs_init
 * (it is forgotten by thumbs_shutdown); without one such a key is never loaded. */
void thumbs_set_spotify_dir(const char *dir);
/* key: the album's cover (16 hex digits, or a Spotify key); size: one of thumb_sizes, or one between them (read at
 * the next size up and scaled down on the loader thread). True
 * when the size x size pixels were copied into px. Else false and, unless
 * the load failed before (a missing or bad file: not tried again until
 * thumbs_forget; running out of memory is not remembered), queued: newest
 * first, at most 32 (the oldest is dropped), one entry per key and size,
 * none for the one loading now. */
bool thumbs_copy(const char *key, int size, uint16_t *px);
/* The cached pixels of key at size (valid until the next thumbs_dispatch,
 * thumbs_load_now, thumbs_forget or thumbs_shutdown), or NULL if absent. Never
 * queues a load. */
const uint16_t *thumbs_cached(const char *key, int size);
/* The dominant colour (0x00RRGGBB) of a Spotify key's cover ("S...": no library has it), known once the cover was read at
 * any size, for the last COLORS of them; 0: not known. */
uint32_t thumbs_color(const char *key);
/* Queues key at size on the loader thread (newest first) unless it is already
 * cached or failed. */
void thumbs_prefetch(const char *key, int size);
/* thumbs_copy's, but a thumbnail not in the cache is read now, on this thread, and cached (taken off the queue): for
 * the page that must show it in its first frame. False when it cannot be read (remembered, as a failed load). */
bool thumbs_load_now(const char *key, int size, uint16_t *px);
/* True when thumbs_copy can never give key at size: not a key, a Spotify key without the Spotify directory, a load
 * that failed (until thumbs_forget or thumbs_forget_failed), or no loader. */
bool thumbs_failed(const char *key, int size);
/* Empties the cache, the queue and the failed loads (the covers directory
 * changed or the library was rebuilt); loads in flight are dropped. */
void thumbs_forget(void);
/* Forgets only the failed loads, keeping the cache: thumbnails were just made
 * (the cover pass), so a key that had no file may have one now. */
void thumbs_forget_failed(void);
/* Stops and joins the thread and frees everything. */
void thumbs_shutdown(void);

/* For tests: called on the loader thread as it takes a load, before reading. */
extern void (*thumbs_load_hook)(const char *key, int size);

#endif
