#ifndef R1_UI_FILES_H
#define R1_UI_FILES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The Files page's hold sheet for a row: abs is its absolute path, dir true for a folder (its size and date are read
 * here). */
void files_hold(const char *abs, bool dir);
/* The hold sheet: the name, "4.2 MB · 12 Nov 2026" (or "Folder"), and Rename, Move to…, Copy to…, Delete and Cancel.
 * Rename and Move are dim for the playing file or a folder holding it and while a library scan runs, Delete for the
 * playing file, and all four under <root>/.koto; the line under the info says why. */
void files_open_sheet(const char *abs, bool dir, int64_t size, int64_t mtime);

/* The Files page's share of the app's file operation results (ui.c forwards them). */
/* A count of abs (fileop_count, as Delete's; abs may be NULL): files and bytes under it; ok false when it could not
 * be read. */
void files_fileop_counted(const char *abs, size_t files, uint64_t bytes, bool ok);
/* A copy of src under way: files and bytes done of the totals (files_done may pass files_total: the total counts
 * symlinks, which a copy skips). */
void files_copy_progress(const char *src, size_t files_done, size_t files_total, uint64_t bytes_done,
						 uint64_t bytes_total);
/* A copy of src ended: at dest when ok; cancelled when Cancel stopped it. */
void files_copied(const char *src, const char *dest, bool ok, bool cancelled);
/* A copy the worker took has not ended yet: a count asked now waits behind it (the confirms say "Waiting for the
 * copy…" in place of "Counting…"). */
bool files_copy_pending(void);
/* The Files page's copy line was tapped: the progress sheet opens again. */
void files_status_tapped(void);

#endif
