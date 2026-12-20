#ifndef R1_APP_STATE_H
#define R1_APP_STATE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "src/engine/playqueue.h"

/* What the player remembers between runs: the queue (a folder's files), the
 * current track and position, the shuffle order (seed and the track it was
 * built around, and the order itself once known: after a move or remove the
 * seed no longer rebuilds it), repeat and volume, and which book the queue
 * is, if any. */
typedef struct {
	char folder[512]; /* where the queue came from, shown as its label */
	char origin[600]; /* the page the queue came from, opaque text for the UI, or "" */
	char book[512]; /* the book the queue is (its key, src/library/library.h), or "" */
	char **paths; /* malloc'd; n entries */
	size_t n;
	size_t index; /* current track; < n when n > 0, else 0 */
	uint64_t position_ms;
	bool shuffle;
	uint32_t seed;
	size_t shuffle_first; /* valid only if < n (else 0 when n == 0) */
	int repeat; /* a repeat_t: 0 off, 1 one, 2 all */
	int volume; /* 0..100 */
	size_t *order; /* n entries (positions into paths) when shuffle, else NULL */
} app_state_t;

/* Writes <dir>/state.tmp, fsyncs it, renames it to <dir>/state (so a crash
 * leaves the old or the new file) and fsyncs the directory, creating `dir`
 * (and missing parents) first. The position file goes first (the new state
 * holds the place itself; a crash between leaves the old state alone). A
 * path containing a newline is not saved (index and shuffle_first move to
 * the same place in the shorter list), nor is a book key with one (the queue
 * is then saved as not a book). The book line is written only for a book
 * queue, the origin line (after folder) only when not empty (one with a
 * newline is left out), the order line (after the paths:
 * "order=<p0>,<p1>,...", count values) only for a shuffled one with an
 * order; it leaves out the paths not saved and renumbers the rest.
 * False on an invalid `s` (an order that is not a permutation of 0..n-1
 * among them), a folder with a newline, a position file that cannot be
 * removed, or any I/O failure; the old state (and its position file) is then
 * untouched. */
bool state_save(const char *dir, const app_state_t *s);

/* Reads <dir>/state. False on a missing or invalid file (bad header, missing
 * `end`, count not matching the paths, a value out of range, an order line
 * that is not a permutation of 0..count-1 or in an unshuffled file), leaving
 * `s` zeroed. Without an order line `order` is NULL (files from before it: the
 * seed rebuilds the order). Then the position file, when it is whole and was
 * written for this state (the track at its index has its path), gives index,
 * position_ms and, when it has one, volume; a missing, damaged or stale one is
 * ignored. Free with state_free. */
bool state_load(const char *dir, app_state_t *s);

/* The place only, between full saves of a queue that has not changed since
 * the last one: writes <dir>/position.tmp (the current track's index in the
 * state file, its path, position_ms and volume), fsyncs it and renames it to
 * <dir>/position, so a crash leaves the old or the new file (the directory is
 * not synced: either is valid). False on an empty or newline path, or an I/O
 * failure; the old file is then untouched. */
bool state_save_position(const char *dir, size_t index, const char *path, uint64_t position_ms, int volume);

/* The saves on a thread of its own at a low priority (SCHED_BATCH, nice 10), so a write and its fsyncs never hold up
 * the UI thread. One state and one place wait at a time: a newer one replaces one not yet begun, and a place is written
 * after the state it is in. settings.ini goes with them (state_writer_prefs). Start it once; false when the thread
 * cannot be made (the async saves then report false and the caller writes itself). */
bool state_writer_start(void);
/* state_save, its text made here (s may go at once) and written by the thread; false (nothing queued) without a writer,
 * out of memory, or for what state_save would refuse: use state_save then. */
bool state_save_async(const char *dir, const app_state_t *s);
/* Copies the arguments and returns at once; false (nothing queued) without a writer, or for a path state_save_position
 * would refuse or that is too long to copy: write it in place then. */
bool state_save_position_async(const char *dir, size_t index, const char *path, uint64_t position_ms, int volume);
/* For prefs_defer: settings.ini changed. The thread writes it within half a second of the first change it does not
 * have (prefs_flush); without a thread it is written here. */
void state_writer_prefs(void);
/* Returns once the state and the place queued, if any, are written (or failed): call before any write of the same
 * files. settings.ini is not waited for (prefs_flush). */
void state_writer_wait(void);
/* Whether a state or place the thread wrote failed since the last call (cleared by it). */
bool state_writer_failed(void);
/* Writes what is queued, then ends the thread. */
void state_writer_stop(void);

/* A key of what a state file holds but its place (index, position_ms) and
 * volume: while it stays that of the last state written, state_save_position
 * is enough. 0, never a key, for a queue with a path state_save leaves out
 * (the file's numbering is not the list's, so only a full save will do). */
uint32_t state_queue_key(const app_state_t *s);
void state_free(app_state_t *s);

/* What to write at a save: `live` when this session queued something (NULL
 * otherwise), else the `loaded` state read at start-up (so a session that
 * never plays does not forget the saved queue, even when its restore failed),
 * else no queue. Always with `volume`. `out` borrows the paths and the order. */
void state_pick(const app_state_t *live, const app_state_t *loaded, int volume, app_state_t *out);

/* The live queue, compacted: s->paths borrows paths[] in q's list order, index is the
 * list position of track `current`, order (when q->shuffle) maps play positions to
 * those, shuffle_first = the list position of q->order[0]. Allocates the two arrays
 * (free with state_queue_free); false when out of memory or q is empty.
 * paths[] is indexed by q's track indices. Sets n, paths, index, shuffle, seed,
 * shuffle_first and order (NULL unshuffled; shuffle_first 0 then); the other fields
 * are left as they are, except that when `current` is not in q (removed, or
 * SIZE_MAX), index is q's current track and position_ms is set to 0. On false
 * those fields are zeroed. s is overwritten, not freed. */
bool state_from_queue(app_state_t *s, char *const *paths, const playqueue_t *q, size_t current);
/* Frees what state_from_queue allocated (not the strings) and zeroes the fields it sets. */
void state_queue_free(app_state_t *s);

#endif
