/* Name and path checks for the Files screen. */
#ifndef R1_LIBRARY_FNAME_H
#define R1_LIBRARY_FNAME_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The bytes a name may hold, at most (FAT and exFAT's limit, as fname_check keeps to). */
#define FNAME_MAX_BYTES 255

/* True when a character (a code point) may be in a file name: not a control character (below 0x20, or 0x7f) and none
 * of '/', '\', ':', '*', '?', '"', '<', '>', '|' (exFAT's forbidden set). */
bool fname_char_ok(uint32_t cp);

/* True when name is a usable file name: 1 to FNAME_MAX_BYTES bytes, not "." or "..", every character fname_char_ok. The
 * limit on the full path is the caller's. */
bool fname_check(const char *name);

/* True when dir holds an entry other than `except` (NULL: none; compared exactly) whose name equals `name` ignoring ASCII
 * case. */
bool fname_taken(const char *dir, const char *name, const char *except);

/* A folder's names, read once (the Rename page checks each keystroke against them, not the card). */
typedef struct {
	char **names;
	size_t n;
} fname_list_t;

/* dir's names but "." and ".." into out (malloc'd; fname_list_free). False when it cannot be read whole (out then
 * holds what was read). */
bool fname_list_read(const char *dir, fname_list_t *out);
/* fname_taken's answer from the list: a name other than except (compared exactly) equals name ignoring ASCII case. */
bool fname_list_taken(const fname_list_t *l, const char *name, const char *except);
void fname_list_free(fname_list_t *l);

/* True when abs is <root>/.koto or lies under it (both lexically cleaned: "//", "." and ".." resolved). */
bool fname_protected(const char *root, const char *abs);

/* The bytes a normal user can still write on dir's filesystem (f_bavail * f_frsize); false when statvfs fails. */
bool fname_free_bytes(const char *dir, uint64_t *out);

/* What a copy needs on the card beyond its bytes, per file: its last cluster rounded up (exFAT's clusters are up to
 * 128 KB on a big card). */
#define FNAME_CLUSTER_SLACK (128u * 1024u)
/* And once: the folders' entries, and room left for the card's own files. */
#define FNAME_SPACE_MARGIN (8u * 1024u * 1024u)

/* A copy of `files` files, `bytes` bytes in all, fits free_bytes: bytes + files * FNAME_CLUSTER_SLACK +
 * FNAME_SPACE_MARGIN <= free_bytes. */
bool fname_copy_fits(size_t files, uint64_t bytes, uint64_t free_bytes);

#endif
