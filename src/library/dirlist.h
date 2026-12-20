#ifndef R1_LIBRARY_DIRLIST_H
#define R1_LIBRARY_DIRLIST_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

/* One directory listing for the Folders screen. */
typedef struct {
	char *name;
	bool dir;
	int64_t size; /* bytes of a file, 0 for a directory */
	int64_t mtime; /* seconds since the epoch */
} dirent_t;

/* Directories first, then the files media_kind_of accepts (sniffing files without an
 * extension, like the scanner); each group sorted by lib_sortkey (with the library's
 * articles rule, lib_strip_articles), ties bytewise. The scanner's skip rule
 * (lib_skipped_name) applies, and so do its symlink rule (links are left out) and a
 * 511 byte limit on the full path: a longer entry is skipped and logged. *out is NULL
 * when there are no entries. With DIRLIST_TXT the files are those whose names end ".txt", any
 * case (the rest of the rules hold). With DIRLIST_ALL every regular file is listed, whatever it holds. -1 when dir cannot be opened. */
typedef enum { DIRLIST_AUDIO, DIRLIST_TXT, DIRLIST_ALL } dirlist_filter_t;
ssize_t dirlist_read(const char *dir, dirlist_filter_t filter, dirent_t **out); /* TXT: names ending ".txt", any case */
/* dirlist_read, and with hidden true the names lib_skipped_name would skip are listed too. Every entry carries size and
 * mtime, under every filter. */
ssize_t dirlist_read_ex(const char *dir, dirlist_filter_t filter, bool hidden, dirent_t **out);
void dirlist_free(dirent_t *, size_t n);

#endif
