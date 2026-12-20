/* Directory helpers for files that are written as temp + rename. */
#ifndef R1_CORE_FSUTIL_H
#define R1_CORE_FSUTIL_H

#include <stdbool.h>
#include <stddef.h>

/* mkdir -p: true when `dir` is a directory afterwards. */
bool fs_make_dirs(const char *dir);

/* fsyncs the directory itself, so a rename in it survives a power cut. Best
 * effort: a failure is ignored. */
void fs_sync_dir(const char *dir);

/* Moves a folder to its new name once (r1player's to koto's): when `old` is a folder (not a link)
 * and `new` is missing or an empty folder, old is renamed to new (fsynced). With `link`, old is
 * then a symlink to new's last part (old and new sit in one folder), so a build that still uses the old name finds the same
 * folder; it is put back if it is missing while new is a folder. Nothing else is touched: a
 * new that holds anything is kept as it is, and old with it. False when a rename or a
 * link failed (logged); true otherwise, moved or not. */
bool fs_move_old_dir(const char *old, const char *new_dir, bool link);

/* True when path is old_prefix or lies under it (starts with old_prefix + "/"); out then holds new_prefix followed by the
 * rest of path. False, with out untouched, otherwise or when the result does not fit in cap. */
bool fs_repath(const char *path, const char *old_prefix, const char *new_prefix, char *out, size_t cap);

#endif
