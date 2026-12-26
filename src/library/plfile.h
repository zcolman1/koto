#ifndef R1_LIBRARY_PLFILE_H
#define R1_LIBRARY_PLFILE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "src/library/m3u.h"

/* Playlist files on the card (.m3u8 made here, .m3u and .m3u8 found): load one, change it in memory, save it. No
 * database here (the library's playlists row follows a change: library_playlist_saved and the like). root is the
 * library's root, without a trailing slash; every path is absolute under it. */

typedef enum { PL_OK, PL_BAD_NAME, PL_EXISTS, PL_FULL, PL_IO, PL_UNREADABLE } pl_err_t;

#define PL_MAX_ENTRIES M3U_MAX_ENTRIES /* 10000 */
#define PL_NAME_MAX 100 /* bytes, after trimming */
#define PL_FILE_MAX (8u << 20) /* bytes: a playlist file bigger than this, itself or as UTF-8, is not read */

typedef struct {
	char *path;		 /* the playlist file */
	char *dir;		 /* its folder */
	char **entries;	 /* absolute track paths, in order; NULL when n is 0 */
	size_t n;
	bool truncated;	 /* the file has more than were read (PL_MAX_ENTRIES): it is not saved over */
	bool unreadable; /* a line holds a NUL (a binary file, UTF-16 without its byte order mark), its UTF-16 is broken
					  * (m3u_to_utf8), or no entry came of lines that list some (URLs only, all outside the card, or
					  * memory ran out): it is not saved over either */
	bool mark;		 /* the file starts with a byte order mark, UTF-8's or UTF-16's */
} plfile_t;

/* A save keeps the old file as "<file>" PL_BACKUP_SUFFIX while the new one is renamed in (an exFAT rename onto a file
 * is a delete, then a rename): one of the two is always there. */
#define PL_BACKUP_SUFFIX ".koto-old"

/* A name's characters: false for control characters (C0, DEL, C1, the line and paragraph separators) and for the
 * ones a FAT-family card refuses, \ / : * ? " < > |. The keyboard filters with it as the person types. */
bool plname_char_ok(uint32_t cp);
/* A name as typed: trimmed (ASCII white space) on a copy, then 1 to PL_NAME_MAX bytes of valid UTF-8, every
 * character plname_char_ok. PL_OK or PL_BAD_NAME. */
pl_err_t plname_check(const char *name);

/* Reads the playlist at abs_path (entries as m3u_parse resolves them, so ones outside the root are dropped), after
 * plfile_recover. PL_IO when it cannot be read. Free with plfile_free (also after a failure: out is then empty). */
pl_err_t plfile_load(const char *abs_path, const char *root, plfile_t *out);
/* The same for the file's first max entries at most, read from its start only (max lines of path and #EXTINF of
 * M3U_LINE_MAX each: the last may be cut short). For a look at a playlist, never saved (truncated is set). */
pl_err_t plfile_load_head(const char *abs_path, const char *root, size_t max, plfile_t *out);
void plfile_free(plfile_t *p);

/* Appends the paths of abs[0..n) that are not in the playlist yet (nor earlier in abs), in order; returns how many
 * were added. *skipped (if not NULL) is how many were already there. When the playlist would pass PL_MAX_ENTRIES,
 * nothing is added: *err (if not NULL) is PL_FULL, else PL_OK (PL_IO when memory ran out). */
size_t plfile_add(plfile_t *p, const char *const *abs, size_t n, size_t *skipped, pl_err_t *err);
/* Entry i out; false when i is out of range. */
bool plfile_remove_at(plfile_t *p, size_t i);
/* Entry from moves to position to (the others keep their order); false when either is out of range. */
bool plfile_move(plfile_t *p, size_t from, size_t to);

/* Writes the first line of an entry's #EXTINF ("<seconds>,<text>") into out: false when there is none (then the
 * entry is written "-1,<file name>"). Control characters in what it returns are replaced by spaces. */
typedef bool (*plfile_extinf_fn)(void *ud, const char *abs, char *out, size_t cap);
/* Writes the playlist to its file (m3u_write), always as UTF-8. One that had a byte order mark gets UTF-8's: without
 * it, other players may take a .m3u for the computer's own code page. <file>.tmp written and fsynced; the file renamed to its backup
 * (PL_BACKUP_SUFFIX), the .tmp to the file, the backup removed, the folder fsynced between the steps. A power cut at
 * any point leaves the old file or the new one, under its name or as the backup (plfile_recover). On failure the .tmp
 * is gone and the file is as it was: PL_IO; PL_FULL for one truncated at its load (its tail would be lost);
 * PL_UNREADABLE for one with lines it could not read. fn may be NULL. */
pl_err_t plfile_save(const plfile_t *p, const char *root, plfile_extinf_fn fn, void *ud);
/* Sets *now, malloc'd, to where the file at abs (under the root) is now, and leaves it when it has not moved. False when
 * that cannot be told (memory, a read error). */
typedef bool (*plfile_moved_fn)(void *ud, const char *abs, char **now);
/* Points the playlist's entries that fn says have moved at their new places, in the file itself and written as a save
 * is; one that lists a new place already goes, with its #EXTINF line, so that no song is there twice for it. Only those
 * lines change, each kept in its own form (relative, from the card's root or a drive, '\\' or '/'): comments, URLs, line
 * ends and every other entry stay byte for byte, unlike a load and a save. *changed (may be NULL) is how many moved;
 * with none the file is not written. All or nothing: PL_IO when memory ran out, fn could not tell or the file cannot be
 * read or written; PL_UNREADABLE as for a save; PL_FULL when the file is, or would be, too big to read. */
pl_err_t plfile_follow(const char *abs_path, const char *root, plfile_moved_fn fn, void *ud, size_t *changed);
/* After a power cut in a save: abs_path missing but its backup there, the backup is renamed back; both there (the
 * save was done), the backup is removed, and a .tmp left beside the file too. Safe beside a save on another thread.
 * True when abs_path is there afterwards. */
bool plfile_recover(const char *abs_path);

/* <root>/Playlists/<name>.m3u8 with "#EXTM3U\n" only (the folder is made if need be); the path to out_path.
 * PL_BAD_NAME, PL_EXISTS (a playlist of that name, in any case, is there), PL_IO. */
pl_err_t plfile_create(const char *root, const char *name, char *out_path, size_t cap);
/* Renames the playlist to name in its folder, keeping its extension (.m3u or .m3u8). Same errors; a name that
 * differs from the old one only in case is allowed. */
pl_err_t plfile_rename(const char *abs_path, const char *name, char *out_path, size_t cap);
/* Removes the playlist, and any backup or .tmp of it (so that no backup brings it back). */
pl_err_t plfile_delete(const char *abs_path);

#endif
