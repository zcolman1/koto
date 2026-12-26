/* Files' Rename and Move: the rename(2) itself and the path follow after it (spec "The path follow"), on the UI
 * thread: library.db, user.db and the card's playlists. The queue and the engine are the caller's. */
#ifndef R1_APP_FILEMOVE_H
#define R1_APP_FILEMOVE_H

#include "src/library/library.h"
#include "src/library/userdata.h"

typedef enum { FM_OK, FM_RENAME_FAILED, FM_FOLLOW_PARTIAL, FM_WAITS } fm_result_t;

/* Called right after the rename succeeds, before the follow below: what plays (the queue, the engine) follows first,
 * so a track change during the follow never opens a stale path. */
typedef void (*fm_renamed_fn)(void *ctx, const char *old_abs, const char *new_abs);
/* Called after the databases have followed, with the paths under the root and the n album identities that changed, old
 * and new in step: for what else is kept by either. */
typedef void (*fm_followed_fn)(void *ctx, const char *old_rel, const char *new_rel, const char *const *old_ids,
							   const char *const *new_ids, size_t n);

/* Renames old_abs to new_abs (both absolute under lib's root; the caller has checked them, an existing new_abs among
 * them: rename(2) would replace it, unless it is old_abs's own file under another case). Two names of one file (a
 * change of case on the card, which ignores case) are renamed through a temporary name, as
 * filemove_rename_two_step. The rename counts as made only when new_abs's last part is then in its folder byte for
 * byte (filemove_listed; else it is put back as far as it can be). Both folders are synced, then renamed (may be
 * NULL) is called, then the rename is followed:
 * - the library's playlists at or under old_abs are loaded before the rename, and saved at their new place after it,
 *   their entries repathed (an entry is written relative to its playlist's folder, so a playlist that moves would
 *   otherwise lose them);
 * - library_paths_moved, then userdata_paths_moved with the album identities it changed (user.db follows even when
 *   the library could not: the next scan then finds the files where user.db has them);
 * - followed (may be NULL) is called, unless lib is NULL;
 * - every other library playlist with an entry at or under old_abs is saved with those entries repathed.
 * What scans found moved is followed before all that (filemove_follow_scan). When some of it cannot be yet, nothing is
 * renamed: FM_WAITS (a playlist is given up after five times, so not for ever).
 * Truncated and unreadable playlists are skipped (logged). FM_RENAME_FAILED (errno logged) changes nothing;
 * FM_FOLLOW_PARTIAL when the rename was made but a database or a playlist could not follow (logged: the next scan
 * repairs what it can). lib and ud may be NULL (nothing of theirs follows). The whole follow's time is logged. */
fm_result_t filemove_run(library_t *lib, userdata_t *ud, const char *old_abs, const char *new_abs,
						 fm_renamed_fn renamed, fm_followed_fn followed, void *ctx);

/* old_abs renamed to new_abs in two steps through a temporary name in new_abs's folder, ".<name>.koto-renaming"
 * (".koto-renaming" when that would pass 255 bytes): a rename between two spellings of one name, which the card
 * would take as no change. False (logged) when the temporary name is taken, or a step fails (the second one failing,
 * or leaving the temporary name there, puts the first back). */
bool filemove_rename_two_step(const char *old_abs, const char *new_abs);

/* abs's last part is in its folder's listing, compared byte for byte (the card's lookups ignore case; its listing
 * keeps each name as written). False when the folder cannot be read. */
bool filemove_listed(const char *abs);

/* In place of rename(2) for the renames above (NULL: rename(2) again), for tests. */
void filemove_rename_fn_for_test(int (*fn)(const char *, const char *));

/* user.db follows the files the last scans found moved on a computer (library_moves): favourites, plays, book places.
 * After a whole scan (library_scan_whole) the library's playlists follow too, only the lines of the files moved
 * changing (plfile_follow); before one, the files may have moved again. A playlist that itself moved is read from where
 * it is now, so its relative entries may name nothing that moved. A file gone whose path another took loses its history
 * and its places in playlists.
 * followed (may be NULL) hears of the album identities that changed, its paths "/". True when user.db
 * changed. Each does so once, whatever the power does in between; what fails is tried again at the next call, a playlist
 * five times. To be called at start-up, during a scan (library.db is then left alone) and again at its end;
 * filemove_run does. */
bool filemove_follow_scan(library_t *lib, userdata_t *ud, fm_followed_fn followed, void *ctx);

#endif
