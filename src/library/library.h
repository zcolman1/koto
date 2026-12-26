#ifndef R1_LIBRARY_LIBRARY_H
#define R1_LIBRARY_LIBRARY_H

#include "src/decoders/tags.h"
#include "src/library/userdata.h"

#include <stdbool.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>

#define UNKNOWN_ARTIST "Unknown artist" /* a track's artist when it has no such tag */
#define VARIOUS_ARTISTS "Various Artists" /* an album's artist when its tracks differ; stored English */
#define VARIOUS_AUTHORS "Various authors" /* a series' author when its books differ; stored English */

/* The music library: a SQLite index of the files under a root. The database
 * holds paths relative to the root; every path the API returns is absolute.
 *
 * Connections: library_open opens the UI thread's read-only connection, which
 * every query below uses, so the queries belong to the thread that opened the
 * library. Each writer has its own connection and belongs to the thread that
 * opened it (the scanner). Books (src/library/text.h) are stored but left out
 * of every query except library_counts' books. */

typedef struct library library_t;

/* Opens (creating the directory and the schema) the database at db_path for
 * the files under root. A database of user_version 2, 3, 4 or 5 is migrated to 6
 * in one transaction, keeping every row. The file is deleted (with its -wal and
 * -shm) and built again when it is not a database, its user_version is not 2,
 * 3, 4, 5 or 6, its tracks cannot be counted, the migration finds it damaged, or
 * "<db_path>.rebuild" exists (that marker is removed once the new database is
 * made). NULL on failure, with a message in err; a database that is busy or
 * cannot be read is never deleted. */
library_t *library_open(const char *root, const char *db_path, char *err, size_t errlen);
/* Cancels a running scan and waits for its thread (the cancelled scan sends
 * no DONE and removes nothing), then closes the library. */
void library_close(library_t *l);
/* A second handle on l's library, for reading on another thread: its own read-only connection, no scanner. NULL on
 * failure. Close with library_close. */
library_t *library_reader(library_t *l);
/* Makes what l is running end as a failure, soon; from any thread, while l is open. */
void library_interrupt(library_t *l);
/* The journal mode in use: "wal", or the default SQLite fell back to. */
const char *library_journal_mode(library_t *l);
/* Copies the WAL into the database and truncates it (wal_checkpoint(TRUNCATE)),
 * before a suspend. The UI's connection is read-only, which SQLite does not
 * let checkpoint, so a short-lived read-write connection does it, without
 * waiting: false (logged) when a scan's writer or a reader holds the WAL, or
 * on any error. */
bool library_checkpoint(library_t *l);
/* Where the cover thumbnails are (src/library/thumb.h): "covers" beside the
 * database. */
const char *library_covers_dir(library_t *l);

/* Rows. Strings are cut on character boundaries. An album's artist is its
 * album artist, else its tracks' one artist, else "Various Artists"; a
 * track's is its own artist, else its album artist, else "Unknown artist".
 * An album without an album tag is titled with its folder's name. An
 * album's cover is the key of its thumbnails (thumb_path, as 16 hex digits),
 * "" when it has none; color is its cover's dominant colour (0x00RRGGBB), 0
 * without one. */
typedef struct {
	int64_t id;
	char title[128], artist[128];
	int year, tracks;
	uint64_t duration_ms;
	char format[24];
	char cover[17];
	uint32_t color;
	int64_t added; /* when a track was last added, unix seconds */
} lib_album_t;
typedef struct {
	int64_t id;
	char name[128];
	int albums, tracks;
} lib_artist_t;
typedef enum { LIB_ARTIST_SORT_NAME, LIB_ARTIST_SORT_TRACKS, LIB_ARTIST_SORT_ALBUMS, LIB_ARTIST_SORT_COUNT } lib_artist_sort_t;
typedef struct {
	lib_artist_sort_t sort;
	const char *genre_key; /* NULL or "": any genre; kept by the caller while it is used */
	bool favourites;
} lib_artist_query_t;
typedef struct {
	int64_t id;
	char path[512], title[128], artist[128], album[128];
	int disc, number;
	uint64_t duration_ms;
	char cover[17]; /* the album's ready thumbnail key, as for lib_album_t */
	uint32_t color;
	char format[24]; /* "FLAC 16/44.1", "AAC 256k" (lib_format) */
	int year;		 /* the album's year, 0 undated */
	int64_t added;	 /* the album's added, unix seconds */
} lib_track_t;
typedef enum { LIB_TRACKS_ALL, LIB_TRACKS_ALBUM, LIB_TRACKS_ARTIST, LIB_TRACKS_BOOK } lib_track_scope_t;
/* ALL scope: every sort. TITLE: title key, path. LENGTH: longest first, ties by id. The others keep an album's tracks
 * together: after their own key, by album title key and id, then disc, number, title key and path. ALBUM has no key of its
 * own. ARTIST: the track's own artist by name key. ADDED: the album's added, newest first. YEAR: the album's year, newest
 * first, undated last. ARTIST scope: TITLE or ALBUM, any other being TITLE. */
typedef enum {
	LIB_TRACK_SORT_TITLE,
	LIB_TRACK_SORT_ALBUM,
	LIB_TRACK_SORT_ARTIST,
	LIB_TRACK_SORT_ADDED,
	LIB_TRACK_SORT_YEAR,
	LIB_TRACK_SORT_LENGTH,
	LIB_TRACK_SORT_COUNT
} lib_track_sort_t;
/* favourites: only tracks in user.favourites (needs library_attach_userdata; before it, none). genre_key: ALL scope only,
 * only tracks of that genre key, NULL or "" being all; it must last until the call returns. */
typedef struct {
	lib_track_scope_t scope;
	int64_t id;
	lib_track_sort_t sort;
	bool favourites;
	const char *genre_key;
} lib_track_query_t;
typedef struct {
	size_t albums, artists, tracks, books;
} lib_counts_t;

/* Albums in a sort order: TITLE by title key then artist key, ARTIST by
 * artist key, year and title key, RECENT by when a track was last added
 * (newest first), YEAR newest first with the undated last, LENGTH longest first. artist_id (0 =
 * all) keeps the albums holding that artist's tracks; genre_key (NULL or ""
 * = all) those with a non-book track of that genre key. A NULL query is all
 * albums by TITLE. Each list call fills up to limit rows from offset and
 * returns how many it filled (0 on error). */
typedef enum { LIB_SORT_TITLE, LIB_SORT_ARTIST, LIB_SORT_RECENT, LIB_SORT_YEAR, LIB_SORT_LENGTH, LIB_SORT_COUNT } lib_album_sort_t;
typedef struct {
	int64_t artist_id;
	lib_album_sort_t sort;
	const char *genre_key;
	bool favourites; /* only albums whose identity is in user.favourite_albums (needs library_attach_userdata) */
} lib_album_query_t;
size_t library_album_count(library_t *l, const lib_album_query_t *q);
size_t library_albums(library_t *l, const lib_album_query_t *q, size_t offset, size_t limit, lib_album_t *out);
/* Genres by key (articles kept); name is the spelling most of the genre's
 * tracks use, albums how many albums have one; books and the empty genre
 * are left out. As of the last scan's end (library_writer_refresh_summary), but
 * for a genre whose last track has gone since, which is not listed. */
typedef struct {
	char name[64], key[256];
	int albums;
} lib_genre_t;
size_t library_genre_count(library_t *l);
size_t library_genres(library_t *l, size_t offset, size_t limit, lib_genre_t *out);
/* The name library_genres gives the genre with this key, looked up alone; false (out "") when no music track
 * has the key. */
bool library_genre_name(library_t *l, const char *key, char *out, size_t cap);
/* The A-Z strip: the number of rows (under the query's filter) whose key
 * is below letter ('a'..'z'; '#' is 0). Albums: TITLE and ARTIST sorts
 * only (0 for the others); tracks: as library_track_offset says. */
size_t library_album_offset(library_t *l, const lib_album_query_t *q, char letter);
size_t library_artist_offset(library_t *l, const lib_artist_query_t *q, char letter);
/* Tracks: the ALL scope with the TITLE, ARTIST or ALBUM sort (the tracks whose title, artist or album key is below the
 * letter), or the ARTIST scope with the TITLE sort (that artist's titles below the letter), under the query's favourites
 * and genre filters; 0 for any other query. NULL is all tracks. */
size_t library_track_offset(library_t *l, const lib_track_query_t *q, char letter);
/* For tests only: the EXPLAIN QUERY PLAN of an album page (or the Tracks
 * page), one line per step. */
size_t library_plan(library_t *l, const lib_album_query_t *q, bool tracks, char *out, size_t cap);
/* The same for a query of tracks (NULL: all of them): its page, or with paths its library_track_paths. */
size_t library_track_plan(library_t *l, const lib_track_query_t *q, bool paths, char *out, size_t cap);
/* Artists by the query's sort (NAME: name key; TRACKS, ALBUMS: the most first, ties by name key); an artist whose tracks
 * are all books is left out. A genre keeps those with a music track of it; favourites, those with a favourite track or a
 * track on a favourite album. The counts in each row stay the artist's whole library. A NULL query is all by NAME. */
size_t library_artist_count(library_t *l, const lib_artist_query_t *q);
/* The artist of exactly this name with a music track; false when none. */
bool library_artist_by_name(library_t *l, const char *name, lib_artist_t *out);
size_t library_artists(library_t *l, const lib_artist_query_t *q, size_t offset, size_t limit, lib_artist_t *out);
/* For tests only: the EXPLAIN QUERY PLAN of an artist page. */
size_t library_artist_plan(library_t *l, const lib_artist_query_t *q, char *out, size_t cap);
/* Tracks: ALL by the query's sort (TITLE, the zero value: title key and path; see lib_track_sort_t), ALBUM (id = album) by
 * disc, number, title key and path, ARTIST (id = artist) by the query's sort (TITLE; ALBUM: album title key, disc, number,
 * title key and path), BOOK (id = album id, as lib_book_t.album_id) the book's files, and
 * only those, by disc, number and path. A NULL query means ALL. */
size_t library_track_count(library_t *l, const lib_track_query_t *q);
size_t library_tracks(library_t *l, const lib_track_query_t *q, size_t offset, size_t limit, lib_track_t *out);
/* Every absolute path of the query, in the same order, in a malloc'd array of
 * malloc'd strings (NULL when there are none); free with library_free_paths. */
size_t library_track_paths(library_t *l, const lib_track_query_t *q, char ***paths);
/* What a play of the query's list queues: LIB_QUEUE_PLAY_MAX is about a month of music, and past it a huge library
 * would cost more memory than the player has. All of it when it fits in max. Otherwise, with spread NULL, max rows
 * around the row *start (a tenth of them before it); with spread (a seed, for a shuffle), at most max rows drawn evenly
 * from the whole list. *start becomes that row's place in the result (spread: any place in it). As
 * library_track_paths otherwise. */
enum { LIB_QUEUE_PLAY_MAX = 10000 };
size_t library_track_queue(library_t *l, const lib_track_query_t *q, size_t max, size_t *start, const uint32_t *spread,
						   char ***paths);
void library_free_paths(char **paths, size_t n);
/* The tracks at rel_prefix (a file) or under it (a folder: the rel paths "<rel_prefix>/..."; "" is all), counted, and
 * their absolute paths in Folders' order (dirlist_read's, walked): component by component, at the first that differs a
 * folder before a file, else by name key. Free the paths with library_free_paths. */
size_t library_track_count_under(library_t *l, const char *rel_prefix);
size_t library_track_paths_under(library_t *l, const char *rel_prefix, char ***paths);
bool library_album(library_t *l, int64_t id, lib_album_t *out);
/* The one artist of every track on the album (its artists page id); 0 when its tracks have more than one (Various
 * Artists), or it is not found. */
int64_t library_album_artist(library_t *l, int64_t album_id);
/* An album's discs in disc order (0, untagged, first): each one's music tracks and their length. Fills up to cap
 * and returns how many; 0 when the album has no music tracks, or on error. */
typedef struct {
	int disc, tracks;
	uint64_t duration_ms;
} lib_disc_t;
size_t library_album_discs(library_t *l, int64_t album_id, lib_disc_t *out, size_t cap);
/* The albums holding an artist's tracks, in album title key order (the ARTIST scope's ALBUM
 * order), with only that artist's tracks counted: tracks and duration_ms are that artist's share
 * (a compilation counts its own). favourites: only favourite tracks count, and an album with
 * none is left out. Fills up to cap rows and returns how many. */
size_t library_artist_album_groups(library_t *l, int64_t artist_id, bool favourites, lib_album_t *out, size_t cap);
/* The album's identity text (albums.identity), the key of a favourite album: byte for
 * byte, false when it does not fit cap. */
bool library_album_identity(library_t *l, int64_t album_id, char *out, size_t cap);
/* The album with this identity (albums.identity) that still has tracks; false when none. */
bool library_album_by_identity(library_t *l, const char *identity, lib_album_t *out);
/* ATTACHes user.db read-only as "user" on the UI connection (once; false when
 * it fails or is already attached, logged). Until then the favourites
 * filter and the library_*favourite* reads below find nothing. Writes made through ud are
 * seen at once (shared WAL). */
bool library_attach_userdata(library_t *l, userdata_t *ud);
/* Whether any favourite is a music track of the library's: no count of them, which reads them all. */
bool library_has_favourites(library_t *l);
/* The favourites' absolute paths, newest first (user.db's order), the first `limit` of them (0: all), in a malloc'd
 * array (library_free_paths; NULL when none). A favourite whose file is gone, and a book, is among them: library_has_paths
 * (music) tells, a slice at a time where there are thousands. */
size_t library_favourite_paths(library_t *l, size_t limit, char ***paths);

/* History, from user.plays (needs library_attach_userdata; before it, nothing): only music tracks the library has
 * (a played file that is gone, or a book, is left out). RECENT is last play newest first, MOST is play count
 * highest first then last play newest. Albums: an album's count is the sum of its tracks' counts, its last the max
 * of theirs. Every list stops at LIB_HIST_MAX rows (offset + limit never reach past it), and so do the counts.
 * counts (may be NULL) gets each track's play count. library_lately_albums: albums whose last play is more than
 * LIB_HIST_LATELY_S before now, oldest first. library_history_count kind: 0 tracks played, 1 albums played,
 * 2 lately albums. */
typedef enum { LIB_HIST_RECENT, LIB_HIST_MOST } lib_hist_t;
#define LIB_HIST_MAX 200
#define LIB_HIST_LATELY_S 2592000
size_t library_history_tracks(library_t *l, lib_hist_t h, size_t offset, size_t limit, lib_track_t *out,
							  int *counts);
size_t library_history_albums(library_t *l, lib_hist_t h, size_t offset, size_t limit, lib_album_t *out);
size_t library_lately_albums(library_t *l, int64_t now, size_t offset, size_t limit, lib_album_t *out);
size_t library_history_count(library_t *l, int kind, int64_t now);
/* Fast existence check for library_history_count(l, kind, now) > 0 (stops at the first match). */
bool library_history_any(library_t *l, int kind, int64_t now);
/* Whether user.plays has more than a small handful of rows (so UI widgets can offload full history queries). */
bool library_history_plays_many(library_t *l);
/* SQLite data_version for library.db (main_ver) and attached user.db (user_ver, 0 when detached). */
bool library_versions(library_t *l, int64_t *main_ver, int64_t *user_ver);
/* Folders' Delete: forgets what is gone from the card at rel_prefix (a file) or under it (a folder: the paths
 * starting "<rel_prefix>/"; trailing slashes are ignored): each track and playlist there whose file lstat no longer
 * finds, then the albums and artists left with no tracks, refreshing the albums that lost some (as a scan's
 * removal). One transaction, on a short-lived writer that waits only 100 ms for a busy database (the UI thread's;
 * a running scan holds it across its batches): then false and *busy (may be NULL) set, to be called again once the
 * scan is done. gone_albums (may be NULL): the identities of the albums deleted, a malloc'd array of malloc'd strings
 * (NULL when none), freed with library_free_paths; *n_gone their count. False (logged; the database as it was,
 * nothing returned) on error, or for an empty rel_prefix: never the whole card. */
bool library_forget_prefix(library_t *l, const char *rel_prefix, char ***gone_albums, size_t *n_gone, bool *busy);
/* Files' Rename and Move, after the rename(2) succeeded: the rows at old_rel (a file) or under it ("<old_rel>/...";
 * trailing slashes are ignored) follow it to new_rel, in one transaction on the same short-lived writer as
 * library_forget_prefix (busy as there). tracks.path and tracks.folder, track_marks.path and playlists.path are
 * rewritten, and a playlist file itself renamed gets its new name and name_key. Rows already at or under new_rel
 * (and not under old_rel) are leftovers of files gone: they go first, so the paths stay unique. A folder album
 * ("f\x1f" identity) whose tracks moved and are all in one folder takes the identity lib_album_identity gives from
 * one of its tracks in that folder (an untagged one the folder's name as its title, as a scan). When another album
 * already has that identity and tracks (the folder's own album), the moved tracks join it instead and this album
 * goes, with no pair; when it has none (a leftover), it goes. Its cover_src (a key, not a path) is left to the next
 * covers pass. old_ids/new_ids (may be NULL): the identities changed, old and new in step, malloc'd arrays of
 * malloc'd strings (NULL when none), each freed with library_free_paths; *n_ids their count. A file moved on its own
 * is re-read by the next scan (mtime -1: its title may come from its name, and its album from its folder), and so
 * is everything moved when the move changes what the path says of a book (into or out of "Audiobooks/", by
 * lib_is_book; is_book is stored). A change of case alone is rewritten too. False (logged; the database as it was, nothing returned) on error, or for an
 * empty path either side, or one path under the other. */
bool library_paths_moved(library_t *l, const char *old_rel, const char *new_rel, char ***old_ids, char ***new_ids,
						 size_t *n_ids, bool *busy);
/* The track at an absolute path under the root (a book too). */
bool library_track_by_path(library_t *l, const char *abs_path, lib_track_t *out);
/* The title, shown artist, duration and album cover of each path in a batch, in one read transaction:
 * for lists keyed by path (the Queue). found[i] is true when abs_paths[i] is in the library. */
typedef struct {
	char title[256];
	char artist[256];
	uint64_t duration_ms;
	char cover[17]; /* the album's, as lib_track_t's */
	uint32_t color;
} lib_track_brief_t;
void library_tracks_brief(library_t *l, const char *const *abs_paths, size_t n, lib_track_brief_t *out, bool *found);
/* As below, optionally reading durations, stopping between lookups at a CLOCK_MONOTONIC deadline in ms (0: all).
 * Returns the number processed (at least one for a nonempty batch with found); only that prefix is written. */
size_t library_lookup_paths_until(library_t *l, const char *const *abs_paths, size_t n, bool music, uint64_t *durations,
                                  bool *found, int64_t deadline_ms);
/* Each path's duration_ms in a batch, in one read transaction (0 and found[i]=false when not in the library). */
void library_tracks_durations(library_t *l, const char *const *abs_paths, size_t n, uint64_t *durations, bool *found);
/* Whether the library has a track (with `music`, one that is not a book) at each absolute path under the root, in one
 * read transaction: an index lookup each, no file read. False too on a database error (a scan holding it). */
void library_has_paths(library_t *l, const char *const *abs_paths, size_t n, bool music, bool *found);
/* Where the music track at an absolute path under the root belongs: its album's id, and the id and name its artist
 * has in the Artists list (the album artist, else the track's artist). False for a book or a path not in the library. */
bool library_track_place(library_t *l, const char *abs_path, int64_t *album_id, int64_t *artist_id, char *artist, size_t cap);
void library_counts(library_t *l, lib_counts_t *out);
/* library_counts' albums and tracks only (Home's line), from the albums' own track counts: the tracks are not
 * read. Either pointer may be NULL; 0s on error. */
void library_music_counts(library_t *l, size_t *albums, size_t *tracks);

/* Books: the book tracks (src/library/text.h) that share one album. key is
 * the relative path of the book's first file (by disc, number, path); title
 * is the album's; author is the album artist, else the artist, of that first
 * file ("" when it has neither); cover is the album's cover key, as for
 * lib_album_t; files and duration_ms cover the book's files. series and
 * series_part are that first file's series tags ("" without them; the part
 * as tagged, lib_series_num and lib_series_lead read it); series_key and
 * author_key are the lib_sortkeys of the series and the author by the
 * library's articles rule ("" when there is none), as the author and series
 * queries below take them. */
typedef struct {
	int64_t album_id;
	char key[512];
	char title[128], author[128];
	char cover[17];
	int files;
	uint64_t duration_ms;
	char series[128], series_part[32], series_key[64], author_key[64];
} lib_book_t;
size_t library_book_count(library_t *l);
/* Books by title key, then key. Fills up to limit rows from offset. */
size_t library_books(library_t *l, size_t offset, size_t limit, lib_book_t *out);
/* The book whose first file is at relative path key. */
bool library_book_by_key(library_t *l, const char *key, lib_book_t *out);
/* The Audiobooks page's shelves, by user.db's books (ATTACHed by library_attach_userdata): UNFINISHED the books
 * with no saved place or one not finished, by title key then key (as library_books); FINISHED the finished ones,
 * the latest played_at first, then key. Without user.db attached every book is unfinished and none finished. */
typedef enum { LIB_SHELF_UNFINISHED, LIB_SHELF_FINISHED } lib_shelf_t;
size_t library_shelf_count(library_t *l, lib_shelf_t shelf);
size_t library_shelf_books(library_t *l, lib_shelf_t shelf, size_t offset, size_t limit, lib_book_t *out);
/* How many of the library's books are finished with played_at (wall-clock seconds) at or after since; 0 without
 * user.db attached. */
size_t library_finished_since(library_t *l, int64_t since);

/* Books by author and by series: every book, finished or not, a book's author and series being its first file's.
 * The author list: each author key a book has (a book with no author is in none), A-Z by key, with the name most of
 * its books spell it (the least bytewise on a tie) and its number of books. The series list: each series key a book
 * has, A-Z by key, with its most common spelling, its number of books, author the author of its first book (in series
 * order) that has an author key, or "Various authors" when two of its books' author keys differ (a book with none not
 * counting; "" when none has one), and cover its first book's cover (as lib_book_t's). A series' books are in series
 * order: by number (lib_series_num; those without one last), then title key, then key. An author's books: those with
 * a series first, the series A-Z by key and each in series order, then those with no series by title key, then key.
 * Each list fills up to limit rows from offset. A series or author whose sort key is empty (a series tagged "The" with
 * articles stripped, punctuation only) is left out, and keys longer than 63 bytes compare by their first 63.
 * library_book_series_below: the number of series whose key is less (bytewise) than key, the Series list's index of
 * the first at or after it (0 for an empty key). */
typedef struct {
	char key[64], name[128];
	size_t books;
} lib_book_author_t;
typedef struct {
	char key[64], name[128], author[128], cover[17];
	size_t books;
} lib_book_series_t;
size_t library_book_author_count(library_t *l);
size_t library_book_authors(library_t *l, size_t offset, size_t limit, lib_book_author_t *out);
size_t library_book_series_count(library_t *l);
size_t library_book_series(library_t *l, size_t offset, size_t limit, lib_book_series_t *out);
size_t library_book_series_below(library_t *l, const char *key);
size_t library_author_book_count(library_t *l, const char *author_key);
size_t library_author_books(library_t *l, const char *author_key, size_t offset, size_t limit, lib_book_t *out);
size_t library_series_book_count(library_t *l, const char *series_key);
size_t library_series_books(library_t *l, const char *series_key, size_t offset, size_t limit, lib_book_t *out);

/* Playlists: the .m3u and .m3u8 files the scan found (their entries are read
 * when one is opened: src/library/m3u.h). name is the file name without its
 * extension; path is absolute. covers are its first distinct albums' covers, as
 * lib_album_t's, kept from the last scan or save (none until then). Listed by
 * name key (lib_sortkey, with the articles rule), then path; each list call
 * fills up to limit rows from offset. */
#define LIB_PLAYLIST_COVERS 4
typedef struct {
	int64_t id;
	char path[512], name[128];
	size_t n_covers;
	struct {
		char cover[17];
		uint32_t color;
	} covers[LIB_PLAYLIST_COVERS];
} lib_playlist_t;
size_t library_playlist_count(library_t *l);
size_t library_playlists(library_t *l, size_t offset, size_t limit, lib_playlist_t *out);
/* The same, in another order, then by name key and path. PLAYED: user.playlist_plays' last (userdata_playlist_played),
 * newest first, the playlists never played after them (needs library_attach_userdata; before it, as NAME). CHANGED:
 * the file's mtime (a scan's or the last save's), newest first. */
typedef enum { LIB_PL_SORT_NAME, LIB_PL_SORT_PLAYED, LIB_PL_SORT_CHANGED } lib_playlist_sort_t;
size_t library_playlists_sorted(library_t *l, lib_playlist_sort_t sort, size_t offset, size_t limit, lib_playlist_t *out);
bool library_playlist(library_t *l, int64_t id, lib_playlist_t *out);
/* The playlist whose file is at rel (relative to the root); false when none. */
bool library_playlist_by_path(library_t *l, const char *rel, lib_playlist_t *out);
/* The playlists row after a plfile change (src/library/plfile.h), on a short-lived read-write connection as
 * library_forget_prefix, but waiting only 100 ms for the database: a running scan holds it across batches. Then the
 * change is queued, in order, inside the library ("pending"), and applied by library_playlist_retry_pending, which the
 * UI calls when a scan ends.
 * saved: inserts or updates the row of the file at abs_path (under the root) from lstat, its name from the file
 * name; returns the row's id, 0 on error, -1 when pending (the row is not there yet; a path already pending is not
 * queued twice). renamed: the row id now at new_abs_path (a row of that path made meanwhile is dropped); removed:
 * deletes the row. Both return true when done or queued. A scan running meanwhile keeps a saved row (its
 * delete-unseen spares rows saved since it began); the next scan decides by the walk. */
int64_t library_playlist_saved(library_t *l, const char *abs_path);
/* The id of the playlist named name (ASCII case ignored, as plfile_create's PL_EXISTS); 0 when none. */
int64_t library_playlist_find(library_t *l, const char *name);
bool library_playlist_renamed(library_t *l, int64_t id, const char *new_abs_path);
bool library_playlist_removed(library_t *l, int64_t id);
/* Applies the pending changes in order, stopping at the first the database is still busy for. True when none is
 * left (a change that fails for another reason, such as a file gone, is dropped). Each public call above first
 * retries what is pending, so changes apply in the order they were made. */
bool library_playlist_retry_pending(library_t *l);
/* A plfile_extinf_fn (ud = the library_t *): "<seconds>,<artist> - <title>" (control characters as spaces) for the
 * track at abs; false when the library lacks it (plfile then writes "-1,<file name>"). */
bool library_extinf(void *l, const char *abs, char *out, size_t cap);

/* Search (spec 6): q is what the person typed, raw UTF-8. Its first 64 bytes
 * (cut on a character boundary, then trimmed of ASCII white space) are folded as
 * the keys are (lib_foldkey: case and accents, punctuation and articles
 * kept), and also taken as a sort key (lib_sortkey: leading punctuation, and
 * with the articles rule a leading article, dropped, as the keys have them); a
 * key matches when it starts with or holds either, the LIKE wildcards % _ \ in them matching only
 * themselves. Artists and playlists (the card's files) match by name; albums by title or shown artist; tracks
 * by title, artist (artists' row: the album artist, else the artist) or album
 * title. Within each group: a match on the result's own name starting with
 * the query, then one holding it, then (albums and tracks) a match on the
 * artist or album starting with it, then holding it; each by key. Books are
 * left out. An empty q (after the cut and trim) finds nothing. False (with
 * out zeroed) when l or out is NULL or a query fails. */
typedef struct {
	lib_artist_t artists[5];
	size_t n_artists;
	lib_album_t albums[10];
	size_t n_albums;
	lib_playlist_t playlists[5];
	size_t n_playlists;
	lib_track_t tracks[50];
	size_t n_tracks;
} lib_search_t;
#define LIB_SEARCH_MAX_BYTES 64
bool library_search(library_t *l, const char *q, lib_search_t *out);

/* The root, without a trailing slash. */
const char *library_root(library_t *l);
/* abs made relative to the root, into rel; false when abs is not under the
 * root (or is the root) or does not fit. */
bool library_rel(library_t *l, const char *abs, char *rel, size_t cap);

/* The scanner (src/library/scan.c): a thread at nice 10 with its own writer
 * that walks the root depth-first, skipping hidden entries, "System Volume
 * Information", "$RECYCLE.BIN", symlinks and anything more than 24
 * directory levels deep. A file is a candidate when it is regular and
 * media_kind_of is not MEDIA_NONE; one stored with the same mtime and size is
 * only marked seen, others are read with tags_read and put. It commits every
 * 200 candidates and sends PROGRESS after each commit. A .m3u or .m3u8 file
 * (any case) is a playlist, not a candidate: it is put with put_playlist, its
 * path fitting lib_playlist_t.path (else skipped and logged), and kept or
 * removed by the same rules as tracks. Tracks are removed only
 * after a walk that read every directory: a directory it cannot open or read
 * keeps its tracks, a root it cannot read fails the scan untouched, and a
 * root that is gone or another directory when the walk ends (the card was
 * unmounted) fails it before anything is removed.
 *   STARTED   first, with every count 0
 *   PROGRESS  the counts so far; dropped when the queue is full
 *   DONE      the totals; removed counts the tracks deleted
 *   FAILED    message says why: "library root not readable", "library
 *             database damaged; rebuilt at next start" (PRAGMA quick_check
 *             failed at the start: <db_path>.rebuild was made), or a
 *             database error
 * files counts the candidates; failed those with too long a path (their
 * absolute path does not fit lib_track_t.path) or that tags_read refused; ms
 * is the time since the scan began.
 *
 * After a walk that read every directory and its removals, before DONE, the
 * cover pass (src/library/covers.c) gives each album whose cover source
 * changed its thumbnails. Its events are in their own counts:
 *   COVERS_PROGRESS  after every 20 albums; dropped when the queue is full
 *   COVERS_DONE      the totals (not sent when the pass is cancelled or a
 *                    database write fails)
 * total is the number of albums the pass will check, counted once before it.
 * The pass sends a COVERS_PROGRESS with files 0 at its start (so total is
 * known at once) and another each time it makes a thumbnail set, besides the
 * one after every 20 albums. A pass that makes nothing (every album current)
 * sends none with added > 0: a display shows cover text only from added > 0.
 * files counts the albums checked, added the thumbnail sets made, failed the
 * covers refused (not an image, too large, empty, cut short: not tried again
 * until the source changes); ms is the time since the pass began. A cover
 * that could not be read or written for now is retried at the next scan. */
typedef enum {
	LIB_SCAN_STARTED,
	LIB_SCAN_PROGRESS,
	LIB_SCAN_DONE,
	LIB_SCAN_FAILED,
	LIB_COVERS_PROGRESS,
	LIB_COVERS_DONE
} lib_event_type_t;
typedef struct {
	lib_event_type_t type;
	size_t files, added, updated, removed, failed;
	size_t total; /* COVERS_PROGRESS and COVERS_DONE: the albums the pass checks; else 0 */
	uint64_t ms;
	char message[128];
} lib_event_t;

/* Starts a scan. False while one runs (or the thread cannot be made). Call
 * from the thread that opened the library. */
bool library_scan_start(library_t *l);
/* fn (NULL: none) is called in every library_scan_start that starts one, before the scan reads or writes a thing. */
void library_on_scan_start(library_t *l, void (*fn)(void *ctx), void *ctx);
/* A scan runs: from library_scan_start until just before its last event.
 * Call from the thread that opened the library. */
bool library_scan_running(library_t *l);

/* What whole scans found moved, in the order they did (a batch is one scan's). FILE: the file that was at olds[k][i] is
 * at news[k][i], paths relative to the root, and nothing is at the old one; ALBUM: the identities that changed with them;
 * TAKEN: old paths of earlier batches where another file is now (olds and news alike).
 * They are kept in library.db until library_moves_taken, so a power cut loses none. All three are the UI thread's. */
enum { LIB_MOVED_FILE, LIB_MOVED_ALBUM, LIB_MOVED_TAKEN, LIB_MOVED_KINDS };
typedef struct {
	int64_t batch; /* its number, not 0 */
	char **olds[LIB_MOVED_KINDS], **news[LIB_MOVED_KINDS];
	size_t n[LIB_MOVED_KINDS];
} lib_batch_t;
typedef struct {
	lib_batch_t *v;
	size_t n;
	int64_t last;
} lib_moves_t;
/* False when there are none, or on an error (logged; *ok, may be NULL, is false then); else free with library_moves_free. */
bool library_moves(library_t *l, lib_moves_t *out, bool *ok);
void library_moves_free(lib_moves_t *m);
/* Forgets those moves. False when a scan holds the database (waits up to 100 ms): they come again. */
bool library_moves_taken(library_t *l, const lib_moves_t *m);
/* The key of the book the file at rel (relative to the root) is in, its first file: 1; 0 when it is in none (or the key is
 * longer than cap), -1 on an error (logged). */
int library_book_of(library_t *l, const char *rel, char *key, size_t cap);
/* Files were put since the last whole scan (or that cannot be told): the next one may find that they moved. */
bool library_moves_noted(library_t *l);
/* The absolute paths of every playlist, for library_free_paths (also when false: an error, logged). */
bool library_playlist_paths(library_t *l, char ***out, size_t *n);

/* A snapshot for the setup screen, independent of database commits and the
 * event queue. The file count stays put while the cover pass updates the
 * most recent artist and album. Reset on each new scan. */
typedef struct {
	size_t files;
	char artist[128], album[128];
} lib_scan_preview_t;
lib_scan_preview_t library_scan_preview(library_t *l);
/* Readable while events are pending; always drain with library_poll_event
 * until it returns false (STARTED, DONE and FAILED that do not fit the queue
 * of 64 are held, and handed out once it is empty). The scanner never waits
 * for the reader. */
int library_event_fd(library_t *l);
bool library_poll_event(library_t *l, lib_event_t *ev);

/* The writer, for the scanner: its own read-write connection, used only on
 * the thread that opened it. It does not refer to the library_t afterwards.
 * Album and artist ids are stable: put upserts them by identity and name, so
 * a track put again keeps its album's and artist's ids. */
typedef struct library_writer library_writer_t;
library_writer_t *library_writer_open(library_t *l);
bool library_writer_begin(library_writer_t *w);
bool library_writer_commit(library_writer_t *w);
/* The writer computes every key (but a genre's) with the articles rule it
 * took as it opened (lib_strip_articles). When the database's keys were made
 * with the other rule (its meta table says which), recomputes the artists',
 * albums', tracks' and playlists' keys with the writer's and records it, in
 * one transaction of its own (call outside one); ids are untouched. *changed
 * (may be NULL) says whether it did. False on error, the database as it was. */
bool library_writer_rekey(library_writer_t *w, bool *changed);
/* Stores the file at rel_path (relative to the root) as seen in scan_id, and
 * refreshes its album's aggregates (and its old album's, when it moved). A
 * file with no title, artist, album or album artist tag joins the album of
 * the tagged files stored in its folder when they are all in one. */
bool library_writer_put(library_writer_t *w, const char *rel_path, int64_t mtime, int64_t size, const media_tags_t *t,
						uint32_t scan_id);
/* Stores the playlist at rel_path with its mtime and size, as seen in scan_id. */
bool library_writer_put_playlist(library_writer_t *w, const char *rel_path, int64_t mtime, int64_t size,
								 uint32_t scan_id);
/* 1 when rel_path is stored with this mtime and size (it is marked seen in
 * scan_id), 0 when it must be read and put, -1 on error. The mark is kept by
 * the writer, in memory, for its remove_unseen: the row is not written. */
int library_writer_check(library_writer_t *w, const char *rel_path, int64_t mtime, int64_t size, uint32_t scan_id);
/* 1 when rel_path is stored, 0 when not, -1 on error. */
int library_writer_has(library_writer_t *w, const char *rel_path);
/* A scan id above every one stored, for tracks and playlists (1 for an empty
 * index), 0 on error. Also ages the playlists library_playlist_saved made (seen 0) so this scan's walk decides
 * them. */
uint32_t library_writer_new_scan_id(library_writer_t *w);
/* PRAGMA quick_check: 1 when it says "ok", 0 when the database is damaged,
 * -1 when it could not run (busy, I/O). */
int library_writer_quick_check(library_writer_t *w);
/* Copies the write-ahead log into the database and empties it (a no-op
 * without WAL): the UI's read-only connection, closing last, cannot. False
 * when readers kept it from finishing. */
bool library_writer_checkpoint(library_writer_t *w);
/* Re-checks the untagged files stored directly in rel_dir ("" for the root):
 * each joins the folder's album when its tagged files all share one (taking
 * its number from the file name), else is in the folder's own album. Call
 * once a folder is done: a put already joins an untagged file to the tagged
 * files stored before it, this catches those that come after, or changed. */
bool library_writer_join_untagged(library_writer_t *w, const char *rel_dir);
/* Marks every track and playlist under rel_dir ("" for the root) seen in
 * scan_id: for a directory the scan could not read. */
bool library_writer_mark_seen_under(library_writer_t *w, const char *rel_dir, uint32_t scan_id);
/* Deletes the tracks and playlists not seen in scan_id, then the albums and
 * artists with no tracks left, and refreshes the albums that lost tracks.
 * *removed (may be NULL) gets the number of tracks deleted. A deleted track whose file is still on the card under
 * another path (moved on a computer) is noted for library_moves, when it is certain which file that is. */
bool library_writer_remove_unseen(library_writer_t *w, uint32_t scan_id, size_t *removed);
/* A rebuild (a damaged database, or another version's) sets the old one aside as <db>.old, and the scan's writer
 * (library_writer_open) reads it: a track put new takes the added it had there, by path, so Recently added survives.
 * Once a scan has walked the whole card, this detaches and removes it. */
void library_writer_drop_old(library_writer_t *w);
/* Makes the stored summary again (the Genres page's rows, the All tracks list's marks and length, each artist's counts),
 * when a track was written since it last was; nothing otherwise. It reads every track, so the scan thread does it, at
 * the scan's end.
 * False leaves it as it was, still due. */
bool library_writer_refresh_summary(library_writer_t *w);
/* Works out every playlist's covers again from its file (after the covers pass, which makes the thumbnails), writing
 * those that changed. Stops when *cancel is set; a failure is logged and the next scan tries again. */
void library_writer_playlist_covers(library_writer_t *w, const atomic_bool *cancel);

/* For the cover pass. An album's cover_state is one of these, for the
 * source whose key (16 hex digits) is its cover_src. */
enum { LIB_COVER_PENDING, LIB_COVER_READY, LIB_COVER_NONE, LIB_COVER_FAILED };
/* An album and the track its cover comes from: its first track that is not
 * a book (by disc, number, path) with an embedded cover, else its first
 * track that is not a book (whose folder may hold a cover image). An album
 * of books alone takes the same from its book tracks. */
typedef struct {
	int64_t id;
	char title[128], artist[128];
	char cover_src[17];
	int cover_state;
	bool has_track; /* false when the album has no track */
	char track[512]; /* relative to the root, byte for byte */
	int64_t mtime, size;
	uint64_t cover_offset;
	uint32_t cover_length; /* 0: no embedded cover */
} lib_cover_album_t;
/* The album after after_id, by id: 1, 0 when there is none, -1 on error. */
int library_writer_next_album(library_writer_t *w, int64_t after_id, lib_cover_album_t *out);
/* The number of albums, which the cover pass checks. */
bool library_writer_album_count(library_writer_t *w, size_t *n);
/* Sets an album's cover_src (the source's key, "" when it has none), its
 * cover_state and its colour. */
bool library_writer_set_cover(library_writer_t *w, int64_t album_id, const char *src, int state, uint32_t color);
/* When meta 'cover_gen' (absent: 0) is below gen, marks every LIB_COVER_FAILED album
 * LIB_COVER_PENDING and sets cover_gen to gen, inside the writer's open transaction. False on a
 * database error. */
bool library_writer_retry_refused_covers(library_writer_t *w, int64_t gen);
/* The cover_src of every album whose cover is ready, without repeats,
 * sorted bytewise, in a malloc'd array (NULL when there are none). */
typedef struct {
	char hex[17];
} lib_cover_key_t;
bool library_writer_cover_keys(library_writer_t *w, lib_cover_key_t **keys, size_t *n);
void library_writer_close(library_writer_t *w);

#endif
