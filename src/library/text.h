#ifndef R1_LIBRARY_TEXT_H
#define R1_LIBRARY_TEXT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The library's text rules: sort keys, the audiobook rule, album identity
 * and the format label. */

/* The sort key of a UTF-8 string, compared bytewise: leading ASCII
 * punctuation and spaces are dropped, and so (with strip_articles) is a
 * leading "the ", "a " or "an " (any case) when something follows it; ASCII
 * is lowercased and the Latin letters U+00C0-U+017F are folded to their base
 * letters (ß -> ss, æ -> ae, ø -> o, ł -> l). Other characters are copied,
 * so digits sort before letters and other scripts after them. An empty key
 * is "\xff", which sorts last. The key is cut on a character boundary to fit
 * cap - 1 bytes and NUL-terminated (nothing is written when cap is 0).
 * Returns its length. */
size_t lib_sortkey(const char *utf8, bool strip_articles, char *out, size_t cap);
/* The library's articles rule (the library.strip_articles pref): what every
 * sort key but a genre's takes as strip_articles. On by default; safe from
 * any thread. The writer takes it once, as it opens (library_writer_rekey). */
void lib_set_strip_articles(bool on);
bool lib_strip_articles(void);
/* The configured library folders, relative to the SD card root (normalized: no
 * leading/trailing slashes; ".." paths are rejected and reset to the default).
 * Safe from any thread.
 *   music_dir: "" (default) scans the whole card; a relative folder ("Music")
 *              restricts music scanning to that folder.
 *   books_dir: "Audiobooks" (default); files under it are classified as books.
 *              "" disables folder-based classification (only .m4b and Audiobook
 *              genre apply). */
#define LIB_DIR_MAX 256
void lib_set_music_dir(const char *rel);
void lib_music_dir(char *out, size_t cap);
void lib_set_books_dir(const char *rel);
void lib_books_dir(char *out, size_t cap);
/* lib_sortkey's lowercasing and folding alone: nothing is dropped (leading
 * punctuation, spaces and articles are kept), and an empty string gives "".
 * For matching what a person typed against the keys. Cut and terminated as
 * lib_sortkey; returns its length. */
size_t lib_foldkey(const char *utf8, char *out, size_t cap);

/* True for a directory entry the scanner and the Folders screen leave out: a hidden
 * one (leading '.'), "System Volume Information" or "$RECYCLE.BIN" (any case, as FAT
 * names are case-insensitive). */
bool lib_skipped_name(const char *name);

/* True for an audiobook: the extension is .m4b, the genre is "Audiobook", or
 * the relative path starts with "Audiobooks/" (all case-insensitive). */
bool lib_is_book(const char *rel_path, const char *genre);

/* A series part's sort value (media_tags_t.series_part, as tagged): true with
 * its leading decimal number after any spaces ("2/5" -> 2, "1.5" -> 1.5,
 * " 3 " -> 3, "0" -> 0); false when it does not start with a digit ("",
 * "Book Two", "-1"). */
bool lib_series_num(const char *part, double *out);
/* What a book row leads with for a series part: "Book " and the number's text
 * up to a '/' when it has a number ("2/5" -> "Book 2", "1.5" -> "Book 1.5"),
 * else "Book " and the part ("Two" -> "Book Two"; a part that starts with
 * "Book " is kept as it is); "" for an empty part. Cut on a character
 * boundary to fit cap - 1 bytes and NUL-terminated (nothing is written when
 * cap is 0). */
void lib_series_lead(const char *part, char *out, size_t cap);

/* The identity an album's tracks share: "a\x1f<album>\x1f<album_artist>"
 * when it has an album tag and an album artist, else
 * "f\x1f<album>\x1f<folder>" (an empty album when it has no album tag). Cut
 * on a character boundary to fit cap - 1 bytes. */
void lib_album_identity(const char *album, const char *album_artist, const char *folder, char *out, size_t cap);

/* The format label: "FLAC 16/44.1", "WAV 24/96" for lossless (bits > 0),
 * "AAC 320k" for lossy (just the codec when kbps is 0). */
void lib_format(char *out, size_t cap, const char *codec, int bits, uint32_t rate, uint32_t kbps);

#endif
