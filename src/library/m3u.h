#ifndef R1_LIBRARY_M3U_H
#define R1_LIBRARY_M3U_H

#include <stdbool.h>
#include <stddef.h>

/* .m3u and .m3u8 playlists. Pure: nothing here touches the filesystem.
 *
 * The text (len bytes, not necessarily NUL-terminated) is split into lines at
 * CR, LF or CRLF, after a leading UTF-8 byte order mark. A line that is valid
 * UTF-8 is used byte for byte; any other line is read as Windows-1252 (bytes
 * it leaves undefined become U+FFFD). Leading and trailing spaces and tabs
 * are trimmed. Empty lines, comments ('#', which covers #EXTM3U and #EXTINF),
 * URLs ("scheme://"), and lines holding a NUL are skipped.
 *
 * An entry may be:
 *   - relative to playlist_dir (the playlist's folder, absolute);
 *   - on the card: "/data/mnt/sd_0/...", "/mnt/sd_0/...", "/sdcard/..." or
 *     "<root>/...", or any other path from '/', taken from the root;
 *   - a Windows path: '\' is '/', and a drive letter ("C:", any case) is
 *     dropped, the rest taken from the root.
 * "." and ".." are resolved lexically and repeated slashes collapsed. An
 * entry that resolves to the root itself or outside it (including relative
 * entries of a playlist_dir not under root) is skipped.
 *
 * A line of M3U_LINE_MAX bytes or more, and an entry whose path would be that
 * long, are skipped: no path is.
 *
 * Returns the number of entries, in the playlist's order, and sets *paths to
 * a malloc'd array of malloc'd absolute paths "<root>/<path>" (root without a
 * trailing slash), NULL when there are none or memory ran out (then 0). Free
 * with m3u_free. At most M3U_MAX_ENTRIES are read, and paths of at most
 * M3U_BYTES_MAX in all: the rest of the file is not. */
#define M3U_MAX_ENTRIES 10000
#define M3U_LINE_MAX 4096
#define M3U_BYTES_MAX (4u << 20) /* 10000 entries of 400 bytes */
size_t m3u_parse(const char *text, size_t len, const char *playlist_dir, const char *root, char ***paths);
/* The same, reading at most max entries: *more (if not NULL) is set when the
 * file has more than were read (past max, or M3U_BYTES_MAX). */
size_t m3u_parse_max(const char *text, size_t len, const char *playlist_dir, const char *root, size_t max, bool *more,
					 char ***paths);
/* m3u_parse, and *listed set to the entries the whole file lists (those past what was read included). */
size_t m3u_parse_listed(const char *text, size_t len, const char *playlist_dir, const char *root, size_t *listed,
						char ***paths);
void m3u_free(char **paths, size_t n);

/* One playlist entry to write: path absolute under the root; extinf "<secs>,<text>" without the "#EXTINF:", or
 * NULL for no #EXTINF line. */
typedef struct {
	const char *path;
	const char *extinf;
} m3u_entry_t;

/* The playlist's text for e (n entries): "#EXTM3U", then per entry its #EXTINF line and its path relative to
 * playlist_dir ('/' separators, ".." up to the folders they share), each line ending in LF. m3u_parse reads it back to
 * the same paths. playlist_dir and every path are absolute under root (no trailing slash). Returns it malloc'd and
 * NUL-terminated, *len its length in bytes; NULL when memory ran out. */
char *m3u_write(const m3u_entry_t *e, size_t n, const char *playlist_dir, const char *root, size_t *len);

#endif
