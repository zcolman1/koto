#include "src/library/library.h"

#include "src/core/utf8.h"
#include "src/library/plfile.h"
#include "src/library/scanner.h"
#include "src/library/text.h"
#include "src/library/userdata.h"
#include "third_party/sqlite/sqlite3.h"

#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define KEY_CAP 256
/* A book's series and author keys are cut to fit lib_book_t's, so that a key read back finds its rows. */
#define BOOK_KEY_CAP sizeof(((lib_book_t *)0)->series_key)
_Static_assert(sizeof(((lib_book_t *)0)->author_key) == BOOK_KEY_CAP &&
				   sizeof(((lib_book_author_t *)0)->key) == BOOK_KEY_CAP &&
				   sizeof(((lib_book_series_t *)0)->key) == BOOK_KEY_CAP,
			   "a book key is the same size wherever it is kept");
#define MARK_EVERY 1024 /* tracks between two track_marks: a page walks at most this many */
/* Tracks between two group marks, at least (group_marks). A scroll bar drag reads a page a frame: on the R1 a Year page
 * from a mark up to 256 tracks back took 7.5 ms warm, from one up to 64 back 6.1. */
#define GROUP_MARK_EVERY 64
#define MARK_EVERY_TEXT "1024"

/* The schema is version 2 (step 3a's) and the migrations after it, so a new
 * database and a migrated one are the same. A schema change is a migration,
 * never a rebuild.
 *
 * Version 2. Paths are relative to the root; keys come from lib_sortkey and
 * are compared bytewise. An album's aggregates (artist, year, tracks,
 * duration_ms, format) cover its tracks that are not books; artist_id is
 * NULL when its tracks have more than one artist. */
#define SCHEMA_2                                                                                                   \
	"CREATE TABLE IF NOT EXISTS artists("                                                                          \
	" id INTEGER PRIMARY KEY, name TEXT NOT NULL UNIQUE, name_key TEXT NOT NULL);"                                 \
	"CREATE TABLE IF NOT EXISTS albums("                                                                           \
	" id INTEGER PRIMARY KEY, identity TEXT NOT NULL UNIQUE, title TEXT NOT NULL, title_key TEXT NOT NULL,"        \
	" artist TEXT NOT NULL DEFAULT '', artist_key TEXT NOT NULL DEFAULT '', artist_id INTEGER,"                    \
	" year INTEGER NOT NULL DEFAULT 0, tracks INTEGER NOT NULL DEFAULT 0, duration_ms INTEGER NOT NULL DEFAULT 0," \
	" format TEXT NOT NULL DEFAULT '');"                                                                           \
	"CREATE TABLE IF NOT EXISTS tracks("                                                                           \
	" id INTEGER PRIMARY KEY, path TEXT NOT NULL UNIQUE, folder TEXT NOT NULL, mtime INTEGER NOT NULL,"            \
	" size INTEGER NOT NULL, title TEXT NOT NULL, artist TEXT NOT NULL, album_artist TEXT NOT NULL,"               \
	" album TEXT NOT NULL, genre TEXT NOT NULL, disc INTEGER NOT NULL, number INTEGER NOT NULL,"                   \
	" year INTEGER NOT NULL, duration_ms INTEGER NOT NULL, rate INTEGER NOT NULL, bits INTEGER NOT NULL,"          \
	" channels INTEGER NOT NULL, codec TEXT NOT NULL, kbps INTEGER NOT NULL, is_book INTEGER NOT NULL,"            \
	" cover_offset INTEGER NOT NULL, cover_length INTEGER NOT NULL, cover_mime TEXT NOT NULL,"                     \
	" title_key TEXT NOT NULL, album_id INTEGER NOT NULL, artist_id INTEGER NOT NULL, seen INTEGER NOT NULL);"     \
	"CREATE INDEX IF NOT EXISTS tracks_title_key ON tracks(title_key, path);"                                      \
	"CREATE INDEX IF NOT EXISTS tracks_album_id ON tracks(album_id);"                                              \
	"CREATE INDEX IF NOT EXISTS tracks_artist_id ON tracks(artist_id);"                                            \
	"CREATE INDEX IF NOT EXISTS tracks_seen ON tracks(seen);"                                                      \
	"CREATE INDEX IF NOT EXISTS albums_title_key ON albums(title_key, artist_key);"                                \
	"CREATE INDEX IF NOT EXISTS artists_name_key ON artists(name_key);"

/* Version 3: when a track was first indexed (a migrated one's mtime stands
 * in) and its genre's sort key (r1_key: lib_sortkey keeping articles); an
 * album's latest added track that is not a book, and its cover: the key
 * (16 hex digits) of the source its cover_state is for, the state
 * (LIB_COVER_*) and the cover's dominant colour (0x00RRGGBB, 0 without one).
 * Indexes for the album sorts, the genre filter and the Tracks pages. */
#define MIGRATE_3                                                                                                  \
	"ALTER TABLE tracks ADD COLUMN added INTEGER NOT NULL DEFAULT 0;"                                              \
	"ALTER TABLE tracks ADD COLUMN genre_key TEXT NOT NULL DEFAULT '';"                                            \
	"ALTER TABLE albums ADD COLUMN added INTEGER NOT NULL DEFAULT 0;"                                              \
	"ALTER TABLE albums ADD COLUMN cover_src TEXT NOT NULL DEFAULT '';"                                            \
	"ALTER TABLE albums ADD COLUMN cover_state INTEGER NOT NULL DEFAULT 0;"                                        \
	"ALTER TABLE albums ADD COLUMN color INTEGER NOT NULL DEFAULT 0;"                                              \
	"UPDATE tracks SET added = mtime, genre_key = r1_key(genre);"                                                  \
	"UPDATE albums SET added ="                                                                                    \
	" coalesce((SELECT max(added) FROM tracks WHERE album_id = albums.id AND is_book = 0), 0);"                    \
	"CREATE INDEX tracks_genre_key ON tracks(genre_key);"                                                          \
	"CREATE INDEX tracks_book_title ON tracks(is_book, title_key, path);"                                          \
	"CREATE INDEX albums_added ON albums(added DESC, title_key);"                                                  \
	"CREATE INDEX albums_year ON albums((year = 0), year DESC, title_key);"                                       \
	"CREATE INDEX albums_artist_year ON albums(artist_key, year, title_key);"                                      \
	"PRAGMA user_version = 3;"

/* Version 4: the playlists the scan found (paths relative to the root; name
 * is the file name without its extension, name_key its lib_sortkey). Rows
 * without an artist, album or album artist tag may be untagged files that
 * now join their folder's album: mtime -1 has the next scan re-read them
 * (an unchanged file is otherwise never re-read). */
#define MIGRATE_4                                                                                                  \
	"CREATE TABLE playlists(id INTEGER PRIMARY KEY, path TEXT NOT NULL UNIQUE, name TEXT NOT NULL,"                \
	" name_key TEXT NOT NULL, mtime INTEGER NOT NULL, size INTEGER NOT NULL, seen INTEGER NOT NULL);"              \
	"CREATE INDEX playlists_name_key ON playlists(name_key, path);"                                                \
	"UPDATE tracks SET mtime = -1 WHERE artist = '' AND album = '' AND album_artist = '';"                         \
	"PRAGMA user_version = 4;"

/* Version 5: NULL means unknown ReplayGain. Re-read every file on the next
 * scan; path upserts preserve track IDs and the other rows stay in place. */
#define MIGRATE_5                                                                                            \
	"ALTER TABLE tracks ADD COLUMN rg_track_gain REAL;"                                                      \
	"ALTER TABLE tracks ADD COLUMN rg_track_peak REAL;"                                                      \
	"ALTER TABLE tracks ADD COLUMN rg_album_gain REAL;"                                                      \
	"ALTER TABLE tracks ADD COLUMN rg_album_peak REAL;"                                                      \
	"UPDATE tracks SET mtime = -1;"                                                                          \
	"PRAGMA user_version = 5;"

/* Version 6: what the keys were made with. strip_articles is the articles
 * rule (lib_strip_articles) the keys but the genres' follow, 1 when a leading
 * article was dropped (as every key before this version was made); the
 * writer's re-key keeps it (library_writer_rekey). */
#define MIGRATE_6                                                                                            \
	"CREATE TABLE meta(name TEXT PRIMARY KEY, value INTEGER NOT NULL);"                                      \
	"INSERT INTO meta VALUES('strip_articles', 1);"                                                          \
	"PRAGMA user_version = 6;"

/* Version 7: fragmented MP4s (moov > mvex) were read as 0 ms long: the next
 * scan re-reads every MP4 track of 0 ms. */
#define MIGRATE_7                                                                                            \
	"UPDATE tracks SET mtime = -1 WHERE duration_ms = 0 AND codec IN ('AAC', 'ALAC');"                      \
	"PRAGMA user_version = 7;"

/* Version 8: the covers a playlist's row shows, so the list need not read its file: per album
 * "<cover>:<color in hex>", space-separated (library_writer_playlist_covers). NULL until worked out. */
#define MIGRATE_8                                                                                            \
	"ALTER TABLE playlists ADD COLUMN covers TEXT;"                                                          \
	"PRAGMA user_version = 8;"

/* Version 9: what the big pages need without reading every track. A scan makes it at its end
 * (library_writer_refresh_summary), when summary_stale says a track may have changed; the triggers set that, so no path
 * that writes a track has to. While it is set a list is walked, not read off marks out of date. The first scan after
 * this migration fills them.
 *  genres: the Genres page's rows.
 *  track_marks: every MARK_EVERY'th track of the All tracks list (its place from 0), for a deep page or A-Z jump to
 *  start from: OFFSET walks every row before it. music_tracks and music_artists in meta: that list's length, and how
 *  many artists have music.
 * The albums' indexes hold only albums with tracks, as every list asks: OFFSET then reads no row to test that. */
#define SUMMARY_STALE_TRIGGER(name, event)                                                                   \
	"CREATE TRIGGER " name " AFTER " event " ON tracks"                                                      \
	" BEGIN UPDATE meta SET value = 1 WHERE name = 'summary_stale' AND value = 0; END;"
#define MIGRATE_9                                                                                            \
	"CREATE TABLE genres(genre_key TEXT PRIMARY KEY, name TEXT NOT NULL, albums INTEGER NOT NULL);"          \
	"CREATE TABLE track_marks(place INTEGER PRIMARY KEY, title_key TEXT NOT NULL, path TEXT NOT NULL);"      \
	"INSERT INTO meta VALUES('summary_stale', 1);"                                                           \
	"INSERT INTO meta VALUES('music_tracks', 0);"                                                            \
	"INSERT INTO meta VALUES('music_artists', 0);"                                                           \
	SUMMARY_STALE_TRIGGER("tracks_summary_insert", "INSERT")                                                 \
	SUMMARY_STALE_TRIGGER("tracks_summary_delete", "DELETE")                                                 \
	SUMMARY_STALE_TRIGGER("tracks_summary_update", "UPDATE OF genre, genre_key, album_id, is_book, title_key, path") \
	"DROP INDEX albums_title_key;"                                                                           \
	"DROP INDEX albums_added;"                                                                               \
	"DROP INDEX albums_year;"                                                                                \
	"DROP INDEX albums_artist_year;"                                                                         \
	"CREATE INDEX albums_title_key ON albums(title_key, artist_key) WHERE tracks > 0;"                       \
	"CREATE INDEX albums_added ON albums(added DESC, title_key) WHERE tracks > 0;"                           \
	"CREATE INDEX albums_year ON albums((year = 0), year DESC, title_key) WHERE tracks > 0;"                 \
	"CREATE INDEX albums_artist_year ON albums(artist_key, year, title_key) WHERE tracks > 0;"               \
	"PRAGMA user_version = 9;"

/* Version 10: covers refused (LIB_COVER_FAILED) before a progressive JPEG's limit followed its subsampling are pending
 * (LIB_COVER_PENDING), so the next scan tries them once more. */
#define MIGRATE_10                                                                                           \
	"UPDATE albums SET cover_state = 0 WHERE cover_state = 3;"                                               \
	"PRAGMA user_version = 10;"

/* Version 11: what the count and length sorts read. An artist's tracks and albums are its tracks that are not books,
 * as of the last refresh (library_writer_refresh_summary): marking the summary stale has the first scan after this
 * migration fill them. A change of only a track's artist now marks it stale too. */
#define MIGRATE_11                                                                                           \
	"ALTER TABLE artists ADD COLUMN tracks INTEGER NOT NULL DEFAULT 0;"                                      \
	"ALTER TABLE artists ADD COLUMN albums INTEGER NOT NULL DEFAULT 0;"                                      \
	"CREATE INDEX artists_tracks ON artists(tracks DESC, name_key);"                                         \
	"CREATE INDEX artists_albums ON artists(albums DESC, name_key);"                                         \
	"CREATE INDEX tracks_length ON tracks(duration_ms DESC) WHERE is_book = 0;"                              \
	"CREATE INDEX albums_length ON albums(duration_ms DESC, title_key) WHERE tracks > 0;"                    \
	"DROP TRIGGER tracks_summary_update;"                                                                    \
	SUMMARY_STALE_TRIGGER("tracks_summary_update", "UPDATE OF genre, genre_key, album_id, artist_id, is_book, title_key, path") \
	"UPDATE meta SET value = 1 WHERE name = 'summary_stale';"                                                \
	"PRAGMA user_version = 11;"

/* Version 12: a track's series (media_tags_t.series and series_part, as tagged), its series' key and its author's (the
 * album artist, else the artist): lib_sortkeys by the articles rule, cut to fit lib_book_t's, '' when there is no
 * series or author; series_num the part's number (lib_series_num), NULL without one. Used for books only. The next
 * scan re-reads the books to fill them; the music, whose rows these do not change, is left. The indexes hold the
 * books only: one on (is_book, ...) would offer the planner a seek on is_book = 0, taken ahead of a better index
 * (see tracks_length). */
#define MIGRATE_12                                                                                           \
	"ALTER TABLE tracks ADD COLUMN series TEXT NOT NULL DEFAULT '';"                                         \
	"ALTER TABLE tracks ADD COLUMN series_part TEXT NOT NULL DEFAULT '';"                                    \
	"ALTER TABLE tracks ADD COLUMN series_key TEXT NOT NULL DEFAULT '';"                                     \
	"ALTER TABLE tracks ADD COLUMN author_key TEXT NOT NULL DEFAULT '';"                                     \
	"ALTER TABLE tracks ADD COLUMN series_num REAL;"                                                         \
	"UPDATE tracks SET mtime = -1 WHERE is_book = 1;"                                                        \
	"CREATE INDEX tracks_book_series ON tracks(series_key) WHERE is_book = 1;"                               \
	"CREATE INDEX tracks_book_author ON tracks(author_key) WHERE is_book = 1;"                               \
	"PRAGMA user_version = 12;"

/* The covers of songs whose own image is not their album's: one row for each embedded image of an album's music that has
 * another size in bytes than the album cover's image (images of one size are taken for the same one, so that no file is
 * read to tell). A row of length 0 is a folder image that was refused, so that it is not tried at every scan (no track
 * shows it: it is never ready). cover_src, cover_state and color are as in albums. Made by the cover pass; a song without a ready row
 * shows its album's cover. The table is made as a library is opened, not by a version: an older koto leaves it alone,
 * where it would build a library of a newer version again. */
#define SONG_COVERS_TABLE(schema)                                                                            \
	"CREATE TABLE IF NOT EXISTS " schema ".song_covers(album_id INTEGER NOT NULL, length INTEGER NOT NULL,"             \
	" cover_src TEXT NOT NULL, cover_state INTEGER NOT NULL, color INTEGER NOT NULL,"                        \
	" PRIMARY KEY(album_id, length)) WITHOUT ROWID;"

static const char create_sql[] =
	"BEGIN IMMEDIATE;" SCHEMA_2 MIGRATE_3 MIGRATE_4 MIGRATE_5 MIGRATE_6 MIGRATE_7 MIGRATE_8 MIGRATE_9 MIGRATE_10 MIGRATE_11 MIGRATE_12 "COMMIT;";
static const char migrate2_sql[] = "BEGIN IMMEDIATE;" MIGRATE_3 MIGRATE_4 MIGRATE_5 MIGRATE_6 MIGRATE_7 MIGRATE_8 MIGRATE_9 MIGRATE_10 MIGRATE_11 MIGRATE_12 "COMMIT;";
static const char migrate3_sql[] = "BEGIN IMMEDIATE;" MIGRATE_4 MIGRATE_5 MIGRATE_6 MIGRATE_7 MIGRATE_8 MIGRATE_9 MIGRATE_10 MIGRATE_11 MIGRATE_12 "COMMIT;";
static const char migrate4_sql[] = "BEGIN IMMEDIATE;" MIGRATE_5 MIGRATE_6 MIGRATE_7 MIGRATE_8 MIGRATE_9 MIGRATE_10 MIGRATE_11 MIGRATE_12 "COMMIT;";
static const char migrate5_sql[] = "BEGIN IMMEDIATE;" MIGRATE_6 MIGRATE_7 MIGRATE_8 MIGRATE_9 MIGRATE_10 MIGRATE_11 MIGRATE_12 "COMMIT;";
static const char migrate6_sql[] = "BEGIN IMMEDIATE;" MIGRATE_7 MIGRATE_8 MIGRATE_9 MIGRATE_10 MIGRATE_11 MIGRATE_12 "COMMIT;";
static const char migrate7_sql[] = "BEGIN IMMEDIATE;" MIGRATE_8 MIGRATE_9 MIGRATE_10 MIGRATE_11 MIGRATE_12 "COMMIT;";
static const char migrate8_sql[] = "BEGIN IMMEDIATE;" MIGRATE_9 MIGRATE_10 MIGRATE_11 MIGRATE_12 "COMMIT;";
static const char migrate9_sql[] = "BEGIN IMMEDIATE;" MIGRATE_10 MIGRATE_11 MIGRATE_12 "COMMIT;";
static const char migrate10_sql[] = "BEGIN IMMEDIATE;" MIGRATE_11 MIGRATE_12 "COMMIT;";
static const char migrate11_sql[] = "BEGIN IMMEDIATE;" MIGRATE_12 "COMMIT;";

/* A book's series or author key (BOOK_KEY_CAP bytes): the name's lib_sortkey, cut to fit; '' for no name. */
static void book_key(const char *name, bool strip, char *out) {
	if (!name || !name[0])
		out[0] = '\0';
	else
		lib_sortkey(name, strip, out, BOOK_KEY_CAP);
}

/* --- the UI connection's queries ------------------------------------------ */

/* Every list query takes ?1 = the scope's id (when it has one), ?2 = limit,
 * ?3 = offset; the search queries take their own (SEARCH_STARTS). */
enum {
	Q_ALBUM,
	Q_ALBUM_ARTIST,
	Q_ALBUM_DISCS,
	Q_ARTIST_COUNT,
	Q_TRACK_COUNT_ALBUM,
	Q_TRACK_COUNT_BOOK,
	Q_TRACKS_ALBUM,
	Q_TRACKS_BOOK,
	Q_TRACK_PATHS_ALBUM,
	Q_TRACK_PATHS_BOOK,
	Q_SUMMARY_FRESH,
	Q_MUSIC_TRACKS,
	Q_MUSIC_ARTISTS,
	Q_ARTIST_ALBUMS_STORED,
	Q_ARTIST_TRACKS_STORED,
	Q_COUNTS_STORED,
	Q_MARK_AT,
	Q_MARK_BELOW,
	Q_DATA_VERSION,
	Q_USER_DATA_VERSION,
	Q_ALBUM_MARKS_TITLE,
	Q_ALBUM_MARKS_ARTIST,
	Q_ALBUMS_TITLE_MARK,
	Q_ALBUMS_ARTIST_MARK,
	Q_ALBUM_AZ_TITLE,
	Q_ALBUM_AZ_ARTIST,
	Q_ARTIST_AZ,
	Q_TRACK_FIRST_AT,
	Q_TRACK_KEY_BY_ID,
	Q_ALBUM_TRACKS_BELOW,
	Q_ARTIST_TRACKS_BELOW,
	Q_ALBUM_GROUPS,
	Q_ARTIST_GROUPS,
	Q_ADDED_GROUPS,
	Q_YEAR_GROUPS,
	Q_BOOK_COUNT,
	Q_BOOKS,
	Q_BOOK_BY_KEY,
	Q_BOOKS_OF_COUNT,
	Q_BOOKS_OF,
	Q_FINISHED_SINCE,
	Q_SHELF_FINISHED,
	Q_GENRE_COUNT,
	Q_GENRES,
	Q_TRACK_BY_PATH,
	Q_TRACK_BRIEF,
	Q_TRACK_DURATION,
	Q_BEGIN,
	Q_END,
	Q_HAS_PATH,
	Q_HAS_MUSIC_PATH,
	Q_TRACK_PLACE,
	Q_COUNTS,
	Q_MUSIC_COUNTS,
	Q_GENRE_NAME,
	Q_FAV_PATHS,
	Q_FAV_ANY,
	Q_FAV_COVERS,
	Q_HIST_TRACKS_RECENT,
	Q_HIST_TRACKS_MOST,
	Q_HIST_ALBUMS_RECENT,
	Q_HIST_ALBUMS_SINCE,
	Q_HIST_LAST_AT,
	Q_HIST_ALBUMS_MOST,
	Q_LATELY_ALBUMS,
	Q_HIST_TRACK_COUNT,
	Q_HIST_ALBUM_COUNT,
	Q_LATELY_COUNT,
	Q_HIST_ANY_PLAYED,
	Q_HIST_ANY_LATELY,
	Q_HIST_PLAYS_MANY,
	Q_ALBUM_IDENTITY,
	Q_ALBUM_BY_IDENTITY,
	Q_ARTIST_BY_NAME,
	Q_PLAYLIST_BY_PATH,
	Q_PLAYLIST_FIND,
	Q_PLAYLIST_COUNT,
	Q_PLAYLISTS,
	Q_PLAYLISTS_CHANGED,
	Q_PLAYLISTS_PLAYED,
	Q_PLAYLIST,
	Q_SEARCH_ARTISTS,
	Q_SEARCH_ARTISTS_STORED,
	Q_SEARCH_ARTISTS_PREFIX1,
	Q_SEARCH_ALBUMS,
	Q_SEARCH_ALBUMS_PREFIX1,
	Q_SEARCH_ALBUMS_PREFIX2,
	Q_SEARCH_PLAYLISTS,
	Q_SEARCH_TRACKS,
	Q_SEARCH_TRACKS_PREFIX1,
	Q_SEARCH_TRACKS_PREFIX2,
	Q_SEARCH_TRACKS_INDEX,
	Q_BOOK_AUTHOR_COUNT,
	Q_BOOK_AUTHORS,
	Q_BOOK_SERIES_COUNT,
	Q_BOOK_SERIES,
	Q_BOOK_SERIES_BELOW,
	Q_AUTHOR_BOOK_COUNT,
	Q_AUTHOR_BOOKS,
	Q_SERIES_BOOK_COUNT,
	Q_SERIES_BOOKS,
	Q_COUNT
};

#define ALBUM_COLS                                                                                                 \
	"SELECT id, title, artist, year, tracks, duration_ms, format, CASE WHEN cover_state = 1 THEN cover_src "       \
	"ELSE '' END, color, added FROM albums"
/* A genre key of "\xff" is an empty genre (?1); the list leaves it out. A
 * genre's name is the spelling most of its non-book tracks use (the least
 * bytewise on a tie). A genre's tracks are found by its index, named: with
 * no ANALYZE, and the tracks' rows as wide as they are since version 12,
 * SQLite would take tracks_book_title's seek on is_book = 0 instead and read
 * every music track. */
#define GENRE_KEYS "FROM tracks t WHERE is_book = 0 AND genre_key NOT IN ('', ?1)"
#define GENRE_TRACKS "tracks INDEXED BY tracks_genre_key"
#define GENRE_NAME(k)                                                                                              \
	"SELECT genre FROM tracks t2 INDEXED BY tracks_genre_key WHERE t2.genre_key = " k " AND t2.is_book = 0"        \
	" GROUP BY genre"                                                                                              \
	" ORDER BY count(*) DESC, genre LIMIT 1"
/* A stored genre whose last track went since the table was made is not listed. */
#define GENRE_HAS_MUSIC "EXISTS (SELECT 1 FROM " GENRE_TRACKS " WHERE genre_key = g.genre_key AND is_book = 0)"
#define ARTIST_HAS_MUSIC "EXISTS (SELECT 1 FROM tracks WHERE artist_id = ar.id AND is_book = 0)"
/* A track's cover and its colour (t, its album a): its own when song_covers has it ready, else its album's. */
#define SONG_COVER(col)                                                                                            \
	"(SELECT sc." col " FROM song_covers sc WHERE sc.album_id = t.album_id AND sc.length = t.cover_length"        \
	" AND sc.cover_state = 1 AND t.is_book = 0)"
#define TRACK_COVER                                                                                                \
	"coalesce(" SONG_COVER("cover_src") ", CASE WHEN a.cover_state = 1 THEN a.cover_src ELSE '' END),"            \
	" coalesce(" SONG_COVER("color") ", a.color)"
#define TRACK_FIELDS                                                                                               \
	"t.id, t.path, t.title, CASE WHEN t.artist <> '' THEN t.artist WHEN t.album_artist <> '' THEN "        \
	"t.album_artist ELSE coalesce((SELECT name FROM artists WHERE id = t.artist_id), '" UNKNOWN_ARTIST "') END, a.title, t.disc, t.number, t.duration_ms," \
	" " TRACK_COVER ", t.codec, t.bits, t.rate, t.kbps, a.year, a.added"
#define TRACK_COLS "SELECT " TRACK_FIELDS " FROM tracks t JOIN albums a ON a.id = t.album_id"
/* History (user.plays, ATTACHed as user): the music tracks the library has that were played; a track's count is
 * column 16 (after the shared fields). An album's count is the sum of its tracks' counts, its last the max of theirs (h.c, h.l).
 * CROSS JOIN keeps the plays the outer loop, as for the favourites below: the planner would walk every music track of
 * the library and look each up in the plays. Where every play is read, they are read in path order (their own index),
 * which is also the tracks' order: neighbours share their pages, where the order of first playing jumps about the card. */
#define HIST_JOIN " CROSS JOIN tracks t ON t.path = p.path"
#define HIST_TRACKS(from) \
	"SELECT " TRACK_FIELDS ", p.count FROM " from HIST_JOIN " JOIN albums a ON a.id = t.album_id WHERE t.is_book = 0"
#define HIST_SUB_OF(plays, more)                                                                                   \
	"(SELECT t.album_id aid, sum(p.count) c, max(p.last) l FROM " plays HIST_JOIN " WHERE t.is_book = 0" more      \
	" GROUP BY t.album_id)"
#define HIST_SUB HIST_SUB_OF("user.plays p INDEXED BY sqlite_autoindex_plays_1", "")
#define HIST_ALBUMS HIST_ALBUMS_OF(HIST_SUB)
/* A count that only has to reach LIB_HIST_MAX: it stops there. */
#define HIST_COUNT(rows) "SELECT count(*) FROM (" rows " LIMIT " HIST_STR(LIB_HIST_MAX) ")"
#define HIST_STR(n) HIST_STR_(n)
#define HIST_STR_(n) #n
#define HIST_ALBUMS_OF(sub)                                                                                        \
	"SELECT a.id, a.title, a.artist, a.year, a.tracks, a.duration_ms, a.format,"                                   \
	" CASE WHEN a.cover_state = 1 THEN a.cover_src ELSE '' END, a.color, a.added FROM albums a JOIN " sub " h"              \
	" ON h.aid = a.id"
#define TRACKS_PAGE " LIMIT ?2 OFFSET ?3"
/* A book is the book tracks of one album; f is its first file. */
#define BOOK_FROM                                                                                                  \
	" FROM albums a JOIN tracks f ON f.id = (SELECT id FROM tracks WHERE album_id = a.id AND is_book = 1"          \
	" ORDER BY disc, number, path LIMIT 1) WHERE a.id IN (SELECT album_id FROM tracks WHERE is_book = 1)"
/* A book's author: its first file's album artist, else its artist. */
#define BOOK_AUTHOR "CASE WHEN f.album_artist <> '' THEN f.album_artist ELSE f.artist END"
#define BOOK_COVER "CASE WHEN a.cover_state = 1 THEN a.cover_src ELSE '' END"
#define BOOK_COLS                                                                                                  \
	"SELECT a.id, f.path, a.title, " BOOK_AUTHOR ", " BOOK_COVER ","                                                \
	" (SELECT count(*) FROM tracks WHERE album_id = a.id AND is_book = 1),"                                        \
	" (SELECT coalesce(sum(duration_ms), 0) FROM tracks WHERE album_id = a.id AND is_book = 1),"                   \
	" f.series, f.series_part, f.series_key, f.author_key" BOOK_FROM
/* The books to show (?4, a lib_book_show_t), by user.books (ATTACHed as user): 3 finished when its key's row says so,
 * else 1 begun with a saved place past the book's very start, else 2 new; 0 is 1 and 2. */
#define BOOK_SHOW                                                                                                  \
	" AND coalesce((SELECT CASE WHEN u.finished = 1 THEN 3 WHEN u.pos_ms > 0 OR u.file <> u.key THEN 1 ELSE 2 END"  \
	" FROM user.books u WHERE u.key = f.path), 2) BETWEEN max(?4, 1) AND CASE ?4 WHEN 0 THEN 2 ELSE ?4 END"
/* Their order (?1, a lib_book_sort_t): a term is NULL, the same for every book, in the other sorts. By author as an
 * author's page lists them, the books with none last; by played_at or added the latest first, those never played last. */
#define BOOK_SORT                                                                                                  \
	" ORDER BY CASE ?1 WHEN 1 THEN f.author_key = '' WHEN 2 THEN"                                                  \
	" coalesce((SELECT -played_at FROM user.books WHERE key = f.path), 0) WHEN 3 THEN -f.added END,"               \
	" CASE ?1 WHEN 1 THEN f.author_key END, CASE ?1 WHEN 1 THEN f.series_key = '' END,"                            \
	" CASE ?1 WHEN 1 THEN f.series_key END, CASE ?1 WHEN 1 THEN f.series_num IS NULL END,"                         \
	" CASE ?1 WHEN 1 THEN f.series_num END, a.title_key, f.path"
#define BOOK_FINISHED(cond) " AND f.path IN (SELECT key FROM user.books WHERE finished = 1" cond ")"
/* By author and by series (?1 = the key), every book finished or not. The books' albums are found by the key's index
 * first (any file of theirs having it), then kept when their first file has it. A series' order: by number (none
 * last), title key, key. */
#define BOOK_OF_AUTHOR                                                                                             \
	" AND a.id IN (SELECT album_id FROM tracks WHERE is_book = 1 AND author_key = ?1) AND f.author_key = ?1"
#define BOOK_OF_SERIES                                                                                             \
	" AND a.id IN (SELECT album_id FROM tracks WHERE is_book = 1 AND series_key = ?1) AND f.series_key = ?1"
#define SERIES_ORDER "f.series_num IS NULL, f.series_num, a.title_key, f.path"
/* A name's most common spelling among the books b(k, n) of each key (the least bytewise on a tie), with the key's
 * number of books: the rows of names where i = 1. */
#define BOOK_NAMES                                                                                                 \
	" g AS (SELECT k, n, count(*) c FROM b GROUP BY k, n),"                                                        \
	" names AS (SELECT k, n, sum(c) OVER (PARTITION BY k) books,"                                                  \
	" row_number() OVER (PARTITION BY k ORDER BY c DESC, n) i FROM g)"

/* The search queries take the LIKE patterns of the query's two keys (see
 * library_search): ?1 and ?3 match a key starting with them, ?2 matches the full
 * folded query anywhere. Only a prefix can have lost a leading article. ?5 = limit. */
#define SEARCH_STARTS(k) "(" k " LIKE ?1 ESCAPE '\\' OR " k " LIKE ?3 ESCAPE '\\')"
#define SEARCH_HOLDS(k) "(" k " LIKE ?2 ESCAPE '\\' OR " k " LIKE ?3 ESCAPE '\\')"
#define ARTIST_COLS                                                                                                \
	"SELECT ar.id, ar.name,"                                                                                       \
	" (SELECT count(DISTINCT album_id) FROM tracks WHERE artist_id = ar.id AND is_book = 0),"                      \
	" (SELECT count(*) FROM tracks WHERE artist_id = ar.id AND is_book = 0) FROM artists ar"
/* While the summary is fresh an artist's stored counts are those (library_writer_refresh_summary): a page reads them
 * instead of counting each row's tracks, and tracks > 0 is ARTIST_HAS_MUSIC. */
#define ARTIST_COLS_STORED "SELECT ar.id, ar.name, ar.albums, ar.tracks FROM artists ar"
#define ARTIST_HAS_MUSIC_STORED "ar.tracks > 0"

static const char *const ui_sql[Q_COUNT] = {
	[Q_ALBUM] = ALBUM_COLS " WHERE id = ?1",
	[Q_ALBUM_ARTIST] = "SELECT artist_id FROM albums WHERE id = ?1 AND artist_id IS NOT NULL",
	[Q_ALBUM_DISCS] = "SELECT disc, count(*), coalesce(sum(duration_ms), 0) FROM tracks WHERE album_id = ?1 AND is_book = 0"
					  " GROUP BY disc ORDER BY disc LIMIT ?2",
	[Q_ARTIST_COUNT] = "SELECT count(*) FROM artists ar WHERE " ARTIST_HAS_MUSIC,
	[Q_TRACK_COUNT_ALBUM] = "SELECT count(*) FROM tracks WHERE album_id = ?1 AND is_book = 0",
	[Q_TRACKS_ALBUM] = TRACK_COLS " WHERE t.album_id = ?1 AND t.is_book = 0"
								  " ORDER BY t.disc, t.number, t.title_key, t.path" TRACKS_PAGE,
	[Q_TRACK_COUNT_BOOK] = "SELECT count(*) FROM tracks WHERE album_id = ?1 AND is_book = 1",
	[Q_TRACKS_BOOK] = TRACK_COLS " WHERE t.album_id = ?1 AND t.is_book = 1 ORDER BY t.disc, t.number, t.path" TRACKS_PAGE,
	[Q_TRACK_PATHS_ALBUM] = "SELECT path FROM tracks WHERE album_id = ?1 AND is_book = 0"
							" ORDER BY disc, number, title_key, path" TRACKS_PAGE,
	[Q_TRACK_PATHS_BOOK] = "SELECT path FROM tracks WHERE album_id = ?1 AND is_book = 1 ORDER BY disc, number, path"
						   TRACKS_PAGE,
	[Q_SUMMARY_FRESH] = "SELECT 1 FROM meta WHERE name = 'summary_stale' AND value = 0",
	[Q_MUSIC_TRACKS] = "SELECT value FROM meta WHERE name = 'music_tracks'",
	[Q_MUSIC_ARTISTS] = "SELECT value FROM meta WHERE name = 'music_artists'",
	[Q_ARTIST_ALBUMS_STORED] = "SELECT coalesce((SELECT albums FROM artists WHERE id = ?1), 0)",
	[Q_ARTIST_TRACKS_STORED] = "SELECT coalesce((SELECT tracks FROM artists WHERE id = ?1), 0)",
	[Q_COUNTS_STORED] = "SELECT (SELECT count(*) FROM albums WHERE tracks > 0),"
						" (SELECT value FROM meta WHERE name = 'music_artists'),"
						" (SELECT value FROM meta WHERE name = 'music_tracks'),"
						" (SELECT count(*) FROM tracks WHERE is_book = 1)",
	[Q_MARK_AT] = "SELECT place, title_key, path FROM track_marks WHERE place <= ?1 ORDER BY place DESC LIMIT 1",
	[Q_MARK_BELOW] = "SELECT place, title_key, path FROM track_marks WHERE title_key < ?1 ORDER BY place DESC LIMIT 1",
	/* Changes when another connection (the writer) commits: caches and marks are then built again. */
	[Q_DATA_VERSION] = "PRAGMA main.data_version",
	[Q_USER_DATA_VERSION] = "PRAGMA user.data_version",
	[Q_ALBUM_MARKS_TITLE] = "SELECT title_key, artist_key, id FROM albums INDEXED BY albums_title_key"
							" WHERE tracks > 0 ORDER BY title_key, artist_key, id",
	[Q_ALBUM_MARKS_ARTIST] = "SELECT artist_key, year, title_key, id FROM albums INDEXED BY albums_artist_year"
							 " WHERE tracks > 0 ORDER BY artist_key, year, title_key, id",
	[Q_ALBUMS_TITLE_MARK] = ALBUM_COLS " INDEXED BY albums_title_key WHERE tracks > 0 AND title_key >= ?6"
									   " AND (title_key, artist_key, id) >= (?6, ?7, ?8)"
									   " ORDER BY title_key, artist_key, id LIMIT ?2 OFFSET ?3",
	[Q_ALBUMS_ARTIST_MARK] = ALBUM_COLS " INDEXED BY albums_artist_year WHERE tracks > 0 AND artist_key >= ?6"
										" AND (artist_key, year, title_key, id) >= (?6, ?9, ?7, ?8)"
										" ORDER BY artist_key, year, title_key, id LIMIT ?2 OFFSET ?3",
	[Q_ALBUM_AZ_TITLE] = "SELECT substr(title_key, 1, 1), count(*) FROM albums INDEXED BY albums_title_key"
						 " WHERE tracks > 0 GROUP BY 1",
	[Q_ALBUM_AZ_ARTIST] = "SELECT substr(artist_key, 1, 1), count(*) FROM albums INDEXED BY albums_artist_year"
						  " WHERE tracks > 0 GROUP BY 1",
	[Q_ARTIST_AZ] = "SELECT substr(name_key, 1, 1), count(*) FROM artists WHERE tracks > 0 GROUP BY 1",
	[Q_TRACK_FIRST_AT] = "SELECT title_key, path FROM tracks INDEXED BY tracks_book_title"
						 " WHERE is_book = 0 AND title_key >= ?1 ORDER BY title_key, path LIMIT 1",
	[Q_TRACK_KEY_BY_ID] = "SELECT title_key, path FROM tracks WHERE id = ?1",
	/* The All tracks list by album or by artist, below a letter: the stored counts of the albums (refresh_album) or
	 * artists (the summary) before it, so an A-Z jump reads no track. */
	[Q_ALBUM_TRACKS_BELOW] = "SELECT coalesce(sum(tracks), 0) FROM albums WHERE tracks > 0 AND title_key < ?1",
	[Q_ARTIST_TRACKS_BELOW] = "SELECT coalesce(sum(tracks), 0) FROM artists WHERE name_key < ?1",
	/* The groups of those lists, in their order, with their lengths: what the group marks are made from. */
	[Q_ALBUM_GROUPS] = "SELECT title_key, id, tracks FROM albums INDEXED BY albums_title_key WHERE tracks > 0"
					   " ORDER BY title_key, id",
	[Q_ARTIST_GROUPS] = "SELECT name_key, id, tracks FROM artists INDEXED BY artists_name_key WHERE tracks > 0"
						" ORDER BY name_key, id",
	/* By added and by year, the albums with the value they sort by. */
	[Q_ADDED_GROUPS] = "SELECT title_key, id, tracks, added FROM albums INDEXED BY albums_added WHERE tracks > 0"
					   " ORDER BY added DESC, title_key, id",
	[Q_YEAR_GROUPS] = "SELECT title_key, id, tracks, year FROM albums INDEXED BY albums_year WHERE tracks > 0"
					  " ORDER BY year = 0, year DESC, title_key, id",
	[Q_BOOK_COUNT] = "SELECT count(DISTINCT album_id) FROM tracks WHERE is_book = 1",
	[Q_BOOKS] = BOOK_COLS " ORDER BY a.title_key, f.path LIMIT ?2 OFFSET ?3",
	[Q_BOOK_BY_KEY] = BOOK_COLS " AND f.path = ?1",
	[Q_BOOKS_OF_COUNT] = "SELECT count(*)" BOOK_FROM BOOK_SHOW,
	[Q_BOOKS_OF] = BOOK_COLS BOOK_SHOW BOOK_SORT " LIMIT ?2 OFFSET ?3",
	[Q_FINISHED_SINCE] = "SELECT count(*)" BOOK_FROM BOOK_FINISHED(" AND played_at >= ?1"),
	[Q_SHELF_FINISHED] = BOOK_COLS BOOK_FINISHED("")
						 " ORDER BY (SELECT played_at FROM user.books WHERE key = f.path) DESC, f.path LIMIT ?2 OFFSET ?3",
	[Q_GENRE_COUNT] = "SELECT count(*) FROM genres g WHERE " GENRE_HAS_MUSIC,
	[Q_GENRES] = "SELECT g.genre_key, g.name, g.albums FROM genres g WHERE " GENRE_HAS_MUSIC
				 " ORDER BY g.genre_key LIMIT ?2 OFFSET ?3",
	[Q_TRACK_BY_PATH] = TRACK_COLS " WHERE t.path = ?1",
	[Q_TRACK_BRIEF] = "SELECT t.title, CASE WHEN t.artist <> '' THEN t.artist WHEN t.album_artist <> '' THEN "
					  "t.album_artist ELSE coalesce((SELECT name FROM artists WHERE id = t.artist_id), '" UNKNOWN_ARTIST "') END,"
					  " t.duration_ms, " TRACK_COVER
					  " FROM tracks t LEFT JOIN albums a ON a.id = t.album_id WHERE t.path = ?1",
	[Q_TRACK_DURATION] = "SELECT duration_ms FROM tracks WHERE path = ?1",
	[Q_BEGIN] = "BEGIN",
	[Q_END] = "COMMIT",
	[Q_HAS_PATH] = "SELECT 1 FROM tracks WHERE path = ?1",
	[Q_HAS_MUSIC_PATH] = "SELECT duration_ms FROM tracks WHERE path = ?1 AND is_book = 0",
	[Q_TRACK_PLACE] = "SELECT t.album_id, t.artist_id, ar.name FROM tracks t JOIN artists ar ON ar.id = t.artist_id"
					  " WHERE t.path = ?1 AND t.is_book = 0",
	[Q_COUNTS] = "SELECT (SELECT count(*) FROM albums WHERE tracks > 0),"
				 " (SELECT count(*) FROM artists ar WHERE " ARTIST_HAS_MUSIC "),"
				 " (SELECT count(*) FROM tracks WHERE is_book = 0),"
				 " (SELECT count(*) FROM tracks WHERE is_book = 1)",
	/* An album's tracks count its non-book tracks (refresh_album), so their sum is the music tracks' count
	 * without reading the tracks. */
	[Q_MUSIC_COUNTS] = "SELECT count(*), coalesce(sum(tracks), 0) FROM albums WHERE tracks > 0",
	[Q_GENRE_NAME] = GENRE_NAME("?1"),
	/* user.db's favourites (ATTACHed as user), newest first as userdata lists them. The library is not asked here: a
	 * join, and a sort of what it gave, for each page of thousands took longer than a frame, many times over. */
	[Q_FAV_PATHS] = "SELECT path FROM user.favourites ORDER BY added DESC, rowid DESC LIMIT ?1",
	/* CROSS JOIN keeps the favourites the outer loop: the planner would otherwise walk every music track and look each
	 * up in favourites, which stalled the start of a swipe into the Favourites page. */
	[Q_FAV_ANY] = "SELECT 1 FROM user.favourites f CROSS JOIN tracks t ON t.path = f.path WHERE t.is_book = 0 LIMIT 1",
	/* The favourites are cut to the newest before the library is asked. */
	[Q_FAV_COVERS] = "SELECT a.id, a.title, " TRACK_COVER ", f.added AS at, f.r AS r, 0 AS k FROM"
					 " (SELECT path, added, rowid AS r FROM user.favourites ORDER BY added DESC, rowid DESC LIMIT 64) f"
					 " CROSS JOIN tracks t ON t.path = f.path JOIN albums a ON a.id = t.album_id WHERE t.is_book = 0"
					 " UNION ALL SELECT a.id, a.title, CASE WHEN a.cover_state = 1 THEN a.cover_src ELSE '' END, a.color,"
					 " f.added, f.r, 1 FROM"
					 " (SELECT identity, added, rowid AS r FROM user.favourite_albums ORDER BY added DESC, rowid DESC LIMIT 64) f"
					 " CROSS JOIN albums a ON a.identity = f.identity WHERE a.tracks > 0 ORDER BY at DESC, k, r DESC",
	[Q_HIST_TRACKS_RECENT] = HIST_TRACKS("user.plays p") " ORDER BY p.last DESC, p.rowid DESC" TRACKS_PAGE,
	/* Only the ?4 most played (-1 all) are looked up in the library: library_history_tracks asks again for more. */
	[Q_HIST_TRACKS_MOST] = HIST_TRACKS("(SELECT rowid AS r FROM user.plays ORDER BY count DESC, last DESC, rowid DESC"
									   " LIMIT ?4) top CROSS JOIN user.plays p ON p.rowid = top.r") " ORDER BY p.count DESC, p.last DESC, p.rowid DESC" TRACKS_PAGE,
	[Q_HIST_ALBUMS_RECENT] = HIST_ALBUMS " ORDER BY h.l DESC, a.id" TRACKS_PAGE,
	/* The same from the plays since ?1 alone: the albums whose last play is among them, with that last play. */
	[Q_HIST_ALBUMS_SINCE] = HIST_ALBUMS_OF(HIST_SUB_OF("user.plays p", " AND p.last >= ?1")) " ORDER BY h.l DESC, a.id" TRACKS_PAGE,
	[Q_HIST_LAST_AT] = "SELECT last FROM user.plays ORDER BY last DESC LIMIT 1 OFFSET ?1",
	[Q_HIST_ALBUMS_MOST] = HIST_ALBUMS " ORDER BY h.c DESC, h.l DESC, a.id" TRACKS_PAGE,
	/* ?1 = the time before which the last play must be */
	[Q_LATELY_ALBUMS] = HIST_ALBUMS " WHERE h.l < ?1 ORDER BY h.l, a.id" TRACKS_PAGE,
	[Q_HIST_TRACK_COUNT] = HIST_COUNT("SELECT 1 FROM user.plays p" HIST_JOIN " WHERE t.is_book = 0"),
	[Q_HIST_ALBUM_COUNT] = HIST_COUNT("SELECT DISTINCT t.album_id FROM user.plays p" HIST_JOIN " WHERE t.is_book = 0"),
	[Q_LATELY_COUNT] = HIST_COUNT("SELECT DISTINCT t.album_id FROM user.plays p" HIST_JOIN
								  " WHERE t.is_book = 0 AND p.last < ?1 AND t.album_id NOT IN (SELECT t.album_id"
								  " FROM user.plays p" HIST_JOIN " WHERE t.is_book = 0 AND p.last >= ?1)"),
	[Q_HIST_ANY_PLAYED] = "SELECT 1 FROM user.plays p" HIST_JOIN " WHERE t.is_book = 0 LIMIT 1",
	[Q_HIST_ANY_LATELY] = "SELECT 1 FROM user.plays p INDEXED BY plays_last" HIST_JOIN
						  " WHERE t.is_book = 0 AND p.last < ?1 AND NOT EXISTS ("
						  "SELECT 1 FROM tracks t2 INDEXED BY tracks_album_id"
						  " JOIN user.plays p2 ON p2.path = t2.path"
						  " WHERE t2.album_id = t.album_id AND t2.is_book = 0 AND p2.last >= ?1) LIMIT 1",
	[Q_HIST_PLAYS_MANY] = "SELECT 1 FROM user.plays LIMIT 1 OFFSET 64",
	[Q_ALBUM_IDENTITY] = "SELECT identity FROM albums WHERE id = ?1",
	[Q_ARTIST_BY_NAME] = ARTIST_COLS " WHERE ar.name = ?1 AND " ARTIST_HAS_MUSIC,
	[Q_PLAYLIST_BY_PATH] = "SELECT id, path, name, covers FROM playlists WHERE path = ?1",
	[Q_ALBUM_BY_IDENTITY] = ALBUM_COLS " WHERE identity = ?1 AND tracks > 0",
	[Q_PLAYLIST_FIND] = "SELECT id FROM playlists WHERE lower(name) = lower(?1) ORDER BY id LIMIT 1",
	[Q_PLAYLIST_COUNT] = "SELECT count(*) FROM playlists",
	[Q_PLAYLISTS] = "SELECT id, path, name, covers FROM playlists ORDER BY name_key, path LIMIT ?2 OFFSET ?3",
	/* never played last, by name */
	[Q_PLAYLISTS_PLAYED] = "SELECT p.id, p.path, p.name, p.covers FROM playlists p LEFT JOIN user.playlist_plays u"
						   " ON u.path = p.path ORDER BY u.last IS NULL, u.last DESC, p.name_key, p.path LIMIT ?2 OFFSET ?3",
	[Q_PLAYLISTS_CHANGED] = "SELECT id, path, name, covers FROM playlists ORDER BY mtime DESC, name_key, path LIMIT ?2 OFFSET ?3",
	[Q_PLAYLIST] = "SELECT id, path, name, covers FROM playlists WHERE id = ?1",
	[Q_SEARCH_ARTISTS] = ARTIST_COLS " WHERE " SEARCH_HOLDS("ar.name_key") " AND " ARTIST_HAS_MUSIC
									 " ORDER BY NOT " SEARCH_STARTS("ar.name_key") ", ar.name_key, ar.id LIMIT ?5",
	[Q_SEARCH_ARTISTS_STORED] = ARTIST_COLS_STORED " WHERE " SEARCH_HOLDS("ar.name_key") " AND " ARTIST_HAS_MUSIC_STORED
												   " ORDER BY NOT " SEARCH_STARTS("ar.name_key") ", ar.name_key, ar.id LIMIT ?5",
	[Q_SEARCH_ARTISTS_PREFIX1] = ARTIST_COLS_STORED " INDEXED BY artists_name_key WHERE " ARTIST_HAS_MUSIC_STORED
													" AND ar.name_key >= ?1 AND ar.name_key < ?2"
													" ORDER BY ar.name_key, ar.id LIMIT ?5",
	[Q_SEARCH_ALBUMS] = ALBUM_COLS " WHERE tracks > 0 AND (" SEARCH_HOLDS("title_key") " OR " SEARCH_HOLDS("artist_key") ")"
								   " ORDER BY CASE WHEN " SEARCH_STARTS("title_key") " THEN 0 WHEN " SEARCH_HOLDS("title_key")
								   " THEN 1 WHEN " SEARCH_STARTS("artist_key") " THEN 2 ELSE 3 END, title_key, artist_key, id"
								   " LIMIT ?5",
	[Q_SEARCH_ALBUMS_PREFIX1] = ALBUM_COLS " INDEXED BY albums_title_key WHERE tracks > 0"
										   " AND title_key >= ?1 AND title_key < ?2"
										   " ORDER BY title_key, artist_key, id LIMIT ?5",
	[Q_SEARCH_ALBUMS_PREFIX2] = ALBUM_COLS " WHERE id IN (SELECT id FROM ("
										   "SELECT id, title_key, artist_key FROM albums INDEXED BY albums_title_key"
										   " WHERE tracks > 0 AND title_key >= ?1 AND title_key < ?2"
										   " UNION SELECT id, title_key, artist_key FROM albums INDEXED BY albums_title_key"
										   " WHERE tracks > 0 AND title_key >= ?3 AND title_key < ?4"
										   " ORDER BY title_key, artist_key, id LIMIT ?5)) ORDER BY title_key, artist_key, id",
	[Q_SEARCH_PLAYLISTS] = "SELECT id, path, name, covers FROM playlists WHERE " SEARCH_HOLDS("name_key")
						   " ORDER BY NOT " SEARCH_STARTS("name_key") ", name_key, path LIMIT ?5",
	/* Fallback for punctuation/edge keys where prefix bounds cannot be formed. */
	[Q_SEARCH_TRACKS] = TRACK_COLS " LEFT JOIN artists ar ON ar.id = t.artist_id WHERE +t.is_book = 0 AND ("
								   SEARCH_HOLDS("t.title_key") " OR t.artist_id IN (SELECT id FROM artists WHERE "
								   SEARCH_HOLDS("name_key") ") OR t.album_id IN (SELECT id FROM albums WHERE "
								   SEARCH_HOLDS("title_key") ")) ORDER BY CASE WHEN " SEARCH_STARTS("t.title_key")
								   " THEN 0 WHEN " SEARCH_HOLDS("t.title_key") " THEN 1 WHEN " SEARCH_STARTS("ar.name_key")
								   " OR " SEARCH_STARTS("a.title_key") " THEN 2 ELSE 3 END, t.title_key, t.path LIMIT ?5",
	/* Stage 1 (priority 0): direct O(log N) prefix range seek on tracks_book_title with no temp sort. */
	[Q_SEARCH_TRACKS_PREFIX1] = "SELECT " TRACK_FIELDS " FROM tracks t INDEXED BY tracks_book_title"
								" JOIN albums a ON a.id = t.album_id"
								" WHERE t.is_book = 0 AND t.title_key >= ?1 AND t.title_key < ?2"
								" ORDER BY t.title_key, t.path LIMIT ?5",
	[Q_SEARCH_TRACKS_PREFIX2] = TRACK_COLS " WHERE t.id IN (SELECT id FROM ("
										   "SELECT id, title_key, path FROM tracks INDEXED BY tracks_book_title"
										   " WHERE is_book = 0 AND title_key >= ?1 AND title_key < ?2"
										   " UNION SELECT id, title_key, path FROM tracks INDEXED BY tracks_book_title"
										   " WHERE is_book = 0 AND title_key >= ?3 AND title_key < ?4"
										   " ORDER BY title_key, path LIMIT ?5)) ORDER BY t.title_key, t.path",
	/* Stage 2: covering-index UNION using instr() (keys are always lowercase), fetching full tracks rows only for matches. */
	[Q_SEARCH_TRACKS_INDEX] = "WITH matched(id) AS ("
							  "SELECT id FROM tracks INDEXED BY tracks_book_title"
							  " WHERE is_book = 0 AND (instr(title_key, ?1) > 0 OR (title_key >= ?2 AND title_key < ?4))"
							  " UNION SELECT id FROM tracks INDEXED BY tracks_artist_id"
							  " WHERE is_book = 0 AND artist_id IN (SELECT id FROM artists WHERE instr(name_key, ?1) > 0 OR (name_key >= ?2 AND name_key < ?4))"
							  " UNION SELECT id FROM tracks INDEXED BY tracks_album_id"
							  " WHERE is_book = 0 AND album_id IN (SELECT id FROM albums WHERE tracks > 0 AND (instr(title_key, ?1) > 0 OR (title_key >= ?2 AND title_key < ?4)))"
							  ") " TRACK_COLS " LEFT JOIN artists ar ON ar.id = t.artist_id"
							  " WHERE t.id IN (SELECT id FROM matched)"
							  " ORDER BY CASE WHEN (t.title_key >= ?1 AND t.title_key < ?3) OR (t.title_key >= ?2 AND t.title_key < ?4) THEN 0"
							  " WHEN instr(t.title_key, ?1) > 0 THEN 1"
							  " WHEN (ar.name_key >= ?1 AND ar.name_key < ?3) OR (ar.name_key >= ?2 AND ar.name_key < ?4)"
							  " OR (a.title_key >= ?1 AND a.title_key < ?3) OR (a.title_key >= ?2 AND a.title_key < ?4) THEN 2"
							  " ELSE 3 END, t.title_key, t.path LIMIT ?5",
	[Q_BOOK_AUTHOR_COUNT] = "SELECT count(DISTINCT f.author_key)" BOOK_FROM " AND f.author_key <> ''",
	[Q_BOOK_AUTHORS] = "WITH b(k, n) AS (SELECT f.author_key, " BOOK_AUTHOR BOOK_FROM " AND f.author_key <> '')," BOOK_NAMES
					   " SELECT k, n, books FROM names WHERE i = 1 ORDER BY k LIMIT ?2 OFFSET ?3",
	[Q_BOOK_SERIES_COUNT] = "SELECT count(DISTINCT f.series_key)" BOOK_FROM " AND f.series_key <> ''",
	/* A series' cover is its first book's in series order (firsts.i = 1), its author the first book's in series order
	 * that has an author key (writers.i = 1): "Various authors" when two of its books' author keys differ, a book
	 * with none not counting; "" when no book has one. */
	[Q_BOOK_SERIES] = "WITH b(k, n, ak, an, cover, num, tk, p) AS (SELECT f.series_key, f.series, f.author_key, "
					  BOOK_AUTHOR ", " BOOK_COVER ", f.series_num, a.title_key, f.path" BOOK_FROM
					  " AND f.series_key <> '')," BOOK_NAMES ","
					  " firsts AS (SELECT k, cover, row_number() OVER (PARTITION BY k ORDER BY num IS NULL, num, tk, p) i"
					  " FROM b), writers AS (SELECT k, an, row_number() OVER (PARTITION BY k ORDER BY ak = '',"
					  " num IS NULL, num, tk, p) i FROM b), authors AS (SELECT k, count(DISTINCT NULLIF(ak, '')) na"
					  " FROM b GROUP BY k)"
					  " SELECT names.k, names.n, CASE WHEN authors.na > 1 THEN '" VARIOUS_AUTHORS "' WHEN authors.na = 0"
					  " THEN '' ELSE writers.an END, firsts.cover, names.books FROM names"
					  " JOIN firsts ON firsts.k = names.k AND firsts.i = 1 JOIN writers ON writers.k = names.k AND"
					  " writers.i = 1 JOIN authors ON authors.k = names.k WHERE names.i = 1 ORDER BY names.k"
					  " LIMIT ?2 OFFSET ?3",
	/* The Series list's index of the first series at or after ?1: the series keys less than it (bytewise). */
	[Q_BOOK_SERIES_BELOW] = "SELECT count(DISTINCT f.series_key)" BOOK_FROM " AND f.series_key <> '' AND f.series_key < ?1",
	[Q_AUTHOR_BOOK_COUNT] = "SELECT count(*)" BOOK_FROM BOOK_OF_AUTHOR,
	[Q_AUTHOR_BOOKS] = BOOK_COLS BOOK_OF_AUTHOR " ORDER BY f.series_key = '', f.series_key, " SERIES_ORDER
					   " LIMIT ?2 OFFSET ?3",
	[Q_SERIES_BOOK_COUNT] = "SELECT count(*)" BOOK_FROM BOOK_OF_SERIES,
	[Q_SERIES_BOOKS] = BOOK_COLS BOOK_OF_SERIES " ORDER BY " SERIES_ORDER " LIMIT ?2 OFFSET ?3",
};

/* The album queries vary by kind, sort, artist and genre filter: 4 kinds x LIB_SORT_COUNT sorts x 8 = 192 slots,
 * each built on first use (album_stmt). */
typedef enum { AK_LIST, AK_COUNT, AK_OFFSET_TITLE, AK_OFFSET_ARTIST } album_kind_t;
enum { AQ_COUNT = 4 * LIB_SORT_COUNT * 2 * 2 * 2 };
/* The ALL and ARTIST track queries vary by kind, scope, sort, favourites and genre: 8 x 2 x LIB_TRACK_SORT_COUNT x 2 x 2 =
 * 384 slots, each built on first use (track_stmt). */
typedef enum { TK_LIST, TK_COUNT, TK_OFFSET, TK_PATHS, TK_SPREAD, TK_LIST_MARK, TK_OFFSET_MARK, TK_PATHS_MARK } track_kind_t;
enum { TQ_COUNT = 8 * 2 * LIB_TRACK_SORT_COUNT * 2 * 2 };

/* The artist queries vary by kind, sort, favourites, genre and whether the stored counts are good: 3 kinds x
 * LIB_ARTIST_SORT_COUNT sorts x 8 = 72 slots, each built on first use (artist_stmt). */
typedef enum { RK_LIST, RK_COUNT, RK_OFFSET } artist_kind_t;
enum { RQ_COUNT = 3 * LIB_ARTIST_SORT_COUNT * 2 * 2 * 2 };

/* A playlist row change waiting for the database. */
typedef struct pending_pl {
	enum { PEND_SAVED, PEND_RENAMED, PEND_REMOVED } op;
	int64_t id;
	char *path; /* absolute; NULL for a removal */
} pending_pl_t;

/* A place in the All tracks list by album, artist, added or year where a group (an album, an artist) starts: a deep page
 * of those lists starts from the nearest one before it, not from the top (OFFSET walks every track before it). */
typedef struct {
	size_t place;
	char *key; /* the group's title_key or name_key */
	int64_t id;
	int64_t value; /* by added or year, the album's: what the list sorts by before its key */
} group_mark_t;

/* The lists with group marks, by the sort they are in. */
typedef enum { GM_ALBUM, GM_ARTIST, GM_ADDED, GM_YEAR, GM_COUNT } group_list_t;

typedef struct {
	bool built;
	int64_t version; /* the data_version they were built at */
	size_t n;
	group_mark_t *v;
} group_marks_t;

#define ALBUM_MARK_EVERY 32
#define DYN_MARKS_MAX 128
#define HIST_CACHE_MAX 16

typedef struct {
	size_t place;
	char *k1, *k2; /* TITLE: title_key, artist_key; ARTIST: artist_key, title_key */
	int64_t id, year;
} album_mark_t;

typedef struct {
	bool built;
	int64_t version;
	size_t n;
	album_mark_t *v;
} album_marks_t;

typedef struct {
	bool valid;
	int64_t version;
	size_t off[26]; /* 'a'..'z' */
} az_cache_t;

typedef struct {
	int64_t version;
	uint32_t mask; /* bit i = 'a' + i cached */
	size_t off[26];
} track_az_cache_t;

typedef struct {
	size_t place;
	char *key, *path;
} dyn_mark_t;

typedef struct {
	int64_t version;
	size_t n;
	dyn_mark_t v[DYN_MARKS_MAX];
} dyn_marks_t;

typedef struct {
	bool valid, complete;
	int64_t main_ver, user_ver;
	size_t n;
	lib_album_t items[HIST_CACHE_MAX];
} hist_album_cache_t;

struct library {
	sqlite3 *db; /* the UI thread's read-only connection */
	group_marks_t marks[GM_COUNT]; /* a group_list_t's */
	album_marks_t amarks[2]; /* 0: TITLE, 1: ARTIST */
	az_cache_t album_az[2]; /* 0: TITLE, 1: ARTIST */
	az_cache_t artist_az;
	track_az_cache_t track_az;
	dyn_marks_t dyn_marks;
	hist_album_cache_t hist_albums[2]; /* 0: LIB_HIST_RECENT, 1: LIB_HIST_MOST */
	sqlite3_stmt *q[Q_COUNT];
	sqlite3_stmt *aq[AQ_COUNT]; /* the album queries, built by album_stmt */
	sqlite3_stmt *tq[TQ_COUNT]; /* the track queries, built by track_stmt */
	sqlite3_stmt *arq[RQ_COUNT]; /* the artist queries, built by artist_stmt */
	char *root;	   /* without a trailing slash */
	char *db_path;
	char *covers_dir;
	char journal[16];
	bool user_attached; /* user.db is ATTACHed as "user" */
	lib_scanner_t *scanner;
	pending_pl_t *pending; /* playlist row changes a busy database made wait (library_playlist_retry_pending) */
	size_t npending, pending_cap;
};

static void set_err(char *err, size_t errlen, const char *fmt, ...) {
	if (!err || errlen == 0)
		return;
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(err, errlen, fmt, ap);
	va_end(ap);
}

static void log_db(sqlite3 *db, const char *what) {
	fprintf(stderr, "library: %s: %s\n", what, sqlite3_errmsg(db));
}

static sqlite3_int64 i64(size_t v) {
#if SIZE_MAX > INT64_MAX
	if (v > INT64_MAX)
		return INT64_MAX;
#endif
	return (sqlite3_int64)v;
}

/* Reset a statement for its next use (also dropping its bindings, which
 * may point at the caller's buffers). */
static void done(sqlite3_stmt *s) {
	userdata_doubt(sqlite3_reset(s)); /* the last step's error: some of these read user.db */
	sqlite3_clear_bindings(s);
}

/* A text column, cut on a character boundary. */
static void col_text(sqlite3_stmt *s, int i, char *out, size_t cap) {
	const char *t = (const char *)sqlite3_column_text(s, i);
	utf8_sanitize(t ? t : "", t ? (size_t)sqlite3_column_bytes(s, i) : 0, out, cap);
}

/* A key byte for byte, as it is looked up again: col_text would trim the space a cut one can end in. One that does not
 * fit is "" (cannot be: they are made to the size they are kept in). */
static void col_key(sqlite3_stmt *s, int i, char *out, size_t cap) {
	const char *t = (const char *)sqlite3_column_text(s, i);
	size_t n = t ? (size_t)sqlite3_column_bytes(s, i) : 0;
	if (n >= cap)
		n = 0;
	memcpy(out, t ? t : "", n);
	out[n] = '\0';
}

/* root + "/" + rel, malloc'd. */
static char *join_path(const char *root, const char *rel) {
	size_t rl = strlen(root), n = strlen(rel);
	char *p = malloc(rl + 1 + n + 1);
	if (p) {
		memcpy(p, root, rl);
		p[rl] = '/';
		memcpy(p + rl + 1, rel, n + 1);
	}
	return p;
}

/* The absolute path of rel into out: copied byte for byte (a file name need
 * not be valid UTF-8), cut on a character boundary when it does not fit. No heap allocation. */
static void row_path(const library_t *l, const char *rel, char *out, size_t cap) {
	if (!cap)
		return;
	size_t rl = strlen(l->root), n = strlen(rel), total = rl + 1 + n;
	size_t keep = total < cap ? total : cap - 1;
	if (total >= cap) {
		while (keep > 0) {
			unsigned char b = (unsigned char)(keep < rl ? l->root[keep] : keep == rl ? '/' : rel[keep - rl - 1]);
			if ((b & 0xC0) != 0x80)
				break;
			keep--;
		}
	}
	size_t c1 = rl < keep ? rl : keep;
	memcpy(out, l->root, c1);
	if (c1 < keep) {
		out[c1] = '/';
		size_t c2 = keep - c1 - 1;
		memcpy(out + c1 + 1, rel, c2);
	}
	out[keep] = '\0';
}

static sqlite3_stmt *query(library_t *l, int which) {
	if (!l)
		return NULL;
	if (!l->q[which] && sqlite3_prepare_v3(l->db, ui_sql[which], -1, SQLITE_PREPARE_PERSISTENT, &l->q[which], NULL) !=
							SQLITE_OK) {
		log_db(l->db, "prepare");
		l->q[which] = NULL;
	}
	return l->q[which];
}

/* The single integer a count query gives, or 0 on error. */
static size_t count_of(library_t *l, int which, int64_t id) {
	sqlite3_stmt *s = query(l, which);
	if (!s)
		return 0;
	sqlite3_bind_int64(s, 1, id);
	size_t n = 0;
	if (sqlite3_step(s) == SQLITE_ROW)
		n = (size_t)sqlite3_column_int64(s, 0);
	else
		log_db(l->db, "count");
	done(s);
	return n;
}

static void read_album(sqlite3_stmt *s, lib_album_t *a) {
	a->id = sqlite3_column_int64(s, 0);
	col_text(s, 1, a->title, sizeof a->title);
	col_text(s, 2, a->artist, sizeof a->artist);
	a->year = sqlite3_column_int(s, 3);
	a->tracks = sqlite3_column_int(s, 4);
	a->duration_ms = (uint64_t)sqlite3_column_int64(s, 5);
	col_text(s, 6, a->format, sizeof a->format);
	col_text(s, 7, a->cover, sizeof a->cover);
	a->color = (uint32_t)sqlite3_column_int64(s, 8);
	a->added = sqlite3_column_int64(s, 9);
}

static void read_artist(sqlite3_stmt *s, lib_artist_t *a) {
	a->id = sqlite3_column_int64(s, 0);
	col_text(s, 1, a->name, sizeof a->name);
	a->albums = sqlite3_column_int(s, 2);
	a->tracks = sqlite3_column_int(s, 3);
}

static void read_track(const library_t *l, sqlite3_stmt *s, lib_track_t *t) {
	t->id = sqlite3_column_int64(s, 0);
	const char *rel = (const char *)sqlite3_column_text(s, 1);
	row_path(l, rel ? rel : "", t->path, sizeof t->path);
	col_text(s, 2, t->title, sizeof t->title);
	col_text(s, 3, t->artist, sizeof t->artist);
	col_text(s, 4, t->album, sizeof t->album);
	t->disc = sqlite3_column_int(s, 5);
	t->number = sqlite3_column_int(s, 6);
	t->duration_ms = (uint64_t)sqlite3_column_int64(s, 7);
	col_text(s, 8, t->cover, sizeof t->cover);
	t->color = (uint32_t)sqlite3_column_int64(s, 9);
	char codec[16];
	col_text(s, 10, codec, sizeof codec);
	lib_format(t->format, sizeof t->format, codec, sqlite3_column_int(s, 11), (uint32_t)sqlite3_column_int64(s, 12),
			   (uint32_t)sqlite3_column_int64(s, 13));
	t->year = sqlite3_column_int(s, 14);
	t->added = sqlite3_column_int64(s, 15);
}

/* The SQL of an album query: ?1 = the artist, ?2 = limit, ?3 = offset,
 * ?4 = the letter, ?5 = the genre key. */
static void album_sql(char *sql, size_t cap, album_kind_t kind, const lib_album_query_t *q, bool user_attached) {
	static const char *const order[] = {
		[LIB_SORT_TITLE] = "title_key, artist_key, id",
		[LIB_SORT_ARTIST] = "artist_key, year, title_key, id",
		[LIB_SORT_RECENT] = "added DESC, title_key, id",
		[LIB_SORT_YEAR] = "year = 0, year DESC, title_key, id",
		[LIB_SORT_LENGTH] = "duration_ms DESC, title_key, id",
		[LIB_SORT_FAVOURITED] = "(SELECT added FROM user.favourite_albums f WHERE f.identity = albums.identity) DESC, title_key, id",
	};
	lib_album_sort_t sort = q ? q->sort : LIB_SORT_TITLE;
	if (sort == LIB_SORT_FAVOURITED && !(q->favourites && user_attached))
		sort = LIB_SORT_TITLE;
	bool artist = q && q->artist_id, genre = q && q->genre_key && q->genre_key[0];
	bool fav = q && q->favourites;
	int n = snprintf(sql, cap, "%s FROM albums WHERE tracks > 0%s%s%s%s",
					 kind == AK_LIST	? "SELECT id, title, artist, year, tracks, duration_ms, format,"
										  " CASE WHEN cover_state = 1 THEN cover_src ELSE '' END, color, added"
										: "SELECT count(*)",
					 artist ? " AND id IN (SELECT album_id FROM tracks WHERE artist_id = ?1 AND is_book = 0)" : "",
					 genre ? " AND id IN (SELECT album_id FROM tracks INDEXED BY tracks_genre_key"
							 " WHERE genre_key = ?5 AND is_book = 0)"
						   : "",
					 fav ? (user_attached ? " AND identity IN (SELECT identity FROM user.favourite_albums)" : " AND 0")
						 : "",
					 kind == AK_OFFSET_TITLE	? " AND title_key < ?4"
					 : kind == AK_OFFSET_ARTIST ? " AND artist_key < ?4"
												: "");
	if (kind == AK_LIST && n > 0 && (size_t)n < cap)
		snprintf(sql + n, cap - (size_t)n, " ORDER BY %s LIMIT ?2 OFFSET ?3", order[sort]);
}

/* The album query of a kind and filter, prepared on first use. */
static sqlite3_stmt *album_stmt(library_t *l, album_kind_t kind, const lib_album_query_t *q) {
	if (!l)
		return NULL;
	lib_album_sort_t sort = q ? q->sort : LIB_SORT_TITLE;
	bool artist = q && q->artist_id, genre = q && q->genre_key && q->genre_key[0];
	bool fav = q && q->favourites;
	int slot = (((kind * LIB_SORT_COUNT + (kind == AK_LIST ? (int)sort : 0)) * 2 + artist) * 2 + genre) * 2 + fav;
	if (slot < 0 || slot >= AQ_COUNT)
		return NULL;
	if (!l->aq[slot]) {
		char sql[640];
		album_sql(sql, sizeof sql, kind, q, l->user_attached);
		if (sqlite3_prepare_v3(l->db, sql, -1, SQLITE_PREPARE_PERSISTENT, &l->aq[slot], NULL) != SQLITE_OK) {
			log_db(l->db, "prepare");
			l->aq[slot] = NULL;
		}
	}
	sqlite3_stmt *s = l->aq[slot];
	if (s) {
		sqlite3_bind_int64(s, 1, q ? q->artist_id : 0);
		if (genre)
			sqlite3_bind_text(s, 5, q->genre_key, -1, SQLITE_STATIC);
	}
	return s;
}

/* The SQL of an artist query: ?2 = limit, ?3 = offset, ?4 = the letter, ?5 = the genre key. An unfiltered count
 * order reads its index. A filter starts from its own rows, told how: left to itself SQLite can walk every track for
 * is_book = 0. It then reads the artists it found by id and sorts those. With stored (the summary fresh) it reads the
 * artists' stored counts. */
static void artist_sql(char *sql, size_t cap, artist_kind_t kind, const lib_artist_query_t *q, bool user_attached,
					   bool stored) {
	static const char *const order[] = {
		[LIB_ARTIST_SORT_NAME] = "ar.name_key, ar.id",
		[LIB_ARTIST_SORT_TRACKS] = "ar.tracks DESC, ar.name_key, ar.id",
		[LIB_ARTIST_SORT_ALBUMS] = "ar.albums DESC, ar.name_key, ar.id",
	};
	lib_artist_sort_t sort = q ? q->sort : LIB_ARTIST_SORT_NAME;
	bool genre = q && q->genre_key && q->genre_key[0], fav = q && q->favourites;
	const char *by = !genre && !fav && sort == LIB_ARTIST_SORT_TRACKS	 ? " INDEXED BY artists_tracks"
					 : !genre && !fav && sort == LIB_ARTIST_SORT_ALBUMS ? " INDEXED BY artists_albums"
																		: "";
	int n = snprintf(
		sql, cap, "%s%s WHERE %s%s%s%s",
		kind != RK_LIST ? "SELECT count(*) FROM artists ar" : stored ? ARTIST_COLS_STORED : ARTIST_COLS,
		kind == RK_LIST ? by : "", stored ? ARTIST_HAS_MUSIC_STORED : ARTIST_HAS_MUSIC,
		genre ? " AND ar.id IN (SELECT artist_id FROM tracks INDEXED BY tracks_genre_key"
				" WHERE genre_key = ?5 AND is_book = 0)"
			  : "",
		fav ? (user_attached
				   ? " AND ar.id IN (SELECT t.artist_id FROM user.favourites f CROSS JOIN tracks t ON t.path = f.path"
					 " WHERE t.is_book = 0 UNION SELECT t.artist_id FROM user.favourite_albums fa"
					 " CROSS JOIN albums a ON a.identity = fa.identity"
					 " CROSS JOIN tracks t INDEXED BY tracks_album_id ON t.album_id = a.id WHERE t.is_book = 0)"
				   : " AND 0")
			: "",
		kind == RK_OFFSET ? " AND ar.name_key < ?4" : "");
	if (kind == RK_LIST && n > 0 && (size_t)n < cap)
		snprintf(sql + n, cap - (size_t)n, " ORDER BY %s LIMIT ?2 OFFSET ?3", order[sort]);
}

static bool summary_fresh(library_t *l);

/* The artist query of a kind and filter, prepared on first use. */
static sqlite3_stmt *artist_stmt(library_t *l, artist_kind_t kind, const lib_artist_query_t *q) {
	if (!l)
		return NULL;
	lib_artist_sort_t sort = q ? q->sort : LIB_ARTIST_SORT_NAME;
	bool genre = q && q->genre_key && q->genre_key[0], fav = q && q->favourites;
	bool stored = summary_fresh(l);
	int slot = (((kind * LIB_ARTIST_SORT_COUNT + (kind == RK_LIST ? (int)sort : 0)) * 2 + fav) * 2 + genre) * 2 + stored;
	if (slot < 0 || slot >= RQ_COUNT)
		return NULL;
	if (!l->arq[slot]) {
		char sql[1024];
		artist_sql(sql, sizeof sql, kind, q, l->user_attached, stored);
		if (sqlite3_prepare_v3(l->db, sql, -1, SQLITE_PREPARE_PERSISTENT, &l->arq[slot], NULL) != SQLITE_OK) {
			log_db(l->db, "prepare");
			l->arq[slot] = NULL;
		}
	}
	sqlite3_stmt *s = l->arq[slot];
	if (s && genre)
		sqlite3_bind_text(s, 5, q->genre_key, -1, SQLITE_STATIC);
	return s;
}

static size_t single_count(library_t *l, sqlite3_stmt *s) {
	size_t n = 0;
	if (!s)
		return 0;
	if (sqlite3_step(s) == SQLITE_ROW)
		n = (size_t)sqlite3_column_int64(s, 0);
	else
		log_db(l->db, "count");
	done(s);
	return n;
}

/* The order a query's rows are in: an artist's page has only TITLE and ALBUM, and anything else is TITLE. */
static lib_track_sort_t track_sort(const lib_track_query_t *q) {
	if ((unsigned)q->sort >= LIB_TRACK_SORT_COUNT || (q->scope == LIB_TRACKS_ARTIST && q->sort != LIB_TRACK_SORT_ALBUM))
		return LIB_TRACK_SORT_TITLE;
	return q->sort;
}

/* The genre filter is on: the ALL scope's alone. */
static bool track_genre(const lib_track_query_t *q) {
	return q->scope == LIB_TRACKS_ALL && q->genre_key && q->genre_key[0];
}

/* What a list in a sort's order reads from, with its filter off: it walks an index in that order, so that a page sorts
 * only the rows of one key as they pass and never the whole library. Told how, since left to itself SQLite sorted all of
 * it for the Artist order. The albums' indexes hold only albums with tracks, so these queries say a.tracks > 0. */
#define TRACKS_OF_ALBUMS(index)                                                                                    \
	"albums a INDEXED BY " index " CROSS JOIN tracks t INDEXED BY tracks_album_id ON t.album_id = a.id"
static const char *const track_walk[LIB_TRACK_SORT_COUNT] = {
	[LIB_TRACK_SORT_TITLE] = "tracks t",
	[LIB_TRACK_SORT_ALBUM] = TRACKS_OF_ALBUMS("albums_title_key"),
	[LIB_TRACK_SORT_ARTIST] = "artists ar INDEXED BY artists_name_key CROSS JOIN tracks t INDEXED BY tracks_artist_id"
							  " ON t.artist_id = ar.id CROSS JOIN albums a ON a.id = t.album_id",
	[LIB_TRACK_SORT_ADDED] = TRACKS_OF_ALBUMS("albums_added"),
	[LIB_TRACK_SORT_YEAR] = TRACKS_OF_ALBUMS("albums_year"),
	[LIB_TRACK_SORT_LENGTH] = "tracks t INDEXED BY tracks_length",
};
/* An album's tracks stay together and in order, in every sort that reads the album. */
#define ALBUM_ORDER "a.title_key, a.id, t.disc, t.number, t.title_key, t.path"
static const char *const track_order[LIB_TRACK_SORT_COUNT] = {
	[LIB_TRACK_SORT_TITLE] = " ORDER BY t.title_key, t.path",
	[LIB_TRACK_SORT_ALBUM] = " ORDER BY " ALBUM_ORDER,
	[LIB_TRACK_SORT_ARTIST] = " ORDER BY ar.name_key, ar.id, " ALBUM_ORDER,
	[LIB_TRACK_SORT_ADDED] = " ORDER BY a.added DESC, " ALBUM_ORDER,
	[LIB_TRACK_SORT_YEAR] = " ORDER BY a.year = 0, a.year DESC, " ALBUM_ORDER,
	[LIB_TRACK_SORT_LENGTH] = " ORDER BY t.duration_ms DESC, t.id",
};

/* The SQL of an ALL or ARTIST track query: ?1 = the artist, ?2 = limit, ?3 = offset,
 * ?4 = the letter (TK_SPREAD: every ?4th track by id, from ?5). A *_MARK kind starts from a mark: its key ?6 and path ?7
 * (by album or artist, a group mark: the group's key ?6 and id ?7; by added or year, also the album's added or year ?9,
 * the descending columns spelt out so that the walk still reads its index in order),
 * ?3 and the count then being from there; ?8 = the genre key. A page picks its ids first, from the tracks alone (and what
 * its order reads), then makes the rows of those ids only: OFFSET makes every row it skips, so with the rows' columns
 * and the artists subquery a page near the end of 2400 tracks took 40 ms on the R1. TK_PATHS is the
 * list's order with the path alone: a play takes every row, and needs nothing else of them. An artist's query
 * is told its index: left to itself SQLite walks every title in order, looking for that artist's. A filtered list starts
 * from the filter's rows and sorts those: the favourites when they are on (a genre then only tests each one), else the
 * genre's index. A count of the keys below a letter, with no filter, starts from the tracks. */
static void track_sql(char *sql, size_t cap, track_kind_t kind, const lib_track_query_t *q, bool user_attached) {
	bool artist = q->scope == LIB_TRACKS_ARTIST, genre = track_genre(q);
	lib_track_sort_t sort = track_sort(q);
	bool letter = kind == TK_OFFSET || kind == TK_OFFSET_MARK;
	bool reads_album = sort != LIB_TRACK_SORT_TITLE && sort != LIB_TRACK_SORT_LENGTH;
	bool walk = !artist && !genre && !q->favourites && !letter;
	bool by_albums = walk && reads_album && sort != LIB_TRACK_SORT_ARTIST;
	bool from_favourites = !artist && q->favourites && user_attached;
	char from[256];
	if (walk)
		snprintf(from, sizeof from, "%s", track_walk[sort]);
	else if (artist)
		snprintf(from, sizeof from, "tracks t INDEXED BY tracks_artist_id%s",
				 reads_album ? " JOIN albums a ON a.id = t.album_id" : "");
	else
		snprintf(from, sizeof from, "%s%s%s%s",
				 from_favourites ? "user.favourites f CROSS JOIN tracks t ON t.path = f.path" : "tracks t",
				 genre && !q->favourites ? " INDEXED BY tracks_genre_key" : "",
				 reads_album ? " CROSS JOIN albums a ON a.id = t.album_id" : "",
				 sort == LIB_TRACK_SORT_ARTIST ? " CROSS JOIN artists ar ON ar.id = t.artist_id" : "");
	const char *below = sort == LIB_TRACK_SORT_ARTIST  ? " AND ar.name_key < ?4"
						: sort == LIB_TRACK_SORT_ALBUM ? " AND a.title_key < ?4"
													   : " AND t.title_key < ?4";
	char where[512];
	snprintf(where, sizeof where, " WHERE t.is_book = 0%s%s%s%s%s%s", artist ? " AND t.artist_id = ?1" : "",
			 by_albums ? " AND a.tracks > 0" : "",
			 !q->favourites || from_favourites ? ""
			 : user_attached				   ? " AND t.path IN (SELECT path FROM user.favourites)"
											   : " AND 0",
			 genre ? " AND t.genre_key = ?8" : "", letter ? below : kind == TK_SPREAD ? " AND t.id % ?4 = ?5" : "",
			 kind < TK_LIST_MARK			? ""
			 : sort == LIB_TRACK_SORT_ALBUM	? " AND a.title_key >= ?6 AND (a.title_key, a.id) >= (?6, ?7)"
			 : sort == LIB_TRACK_SORT_ARTIST ? " AND ar.name_key >= ?6 AND (ar.name_key, ar.id) >= (?6, ?7)"
			 : sort == LIB_TRACK_SORT_ADDED	 ? " AND a.added <= ?9 AND (a.added < ?9 OR (a.title_key, a.id) >= (?6, ?7))"
			 : sort == LIB_TRACK_SORT_YEAR
				 ? " AND (a.year = 0) >= (?9 = 0) AND ((a.year = 0) > (?9 = 0) OR a.year < ?9"
				   " OR (a.year = ?9 AND (a.title_key, a.id) >= (?6, ?7)))"
				 : " AND (t.title_key, t.path) >= (?6, ?7)");
	const char *order = track_order[sort];
	if (kind == TK_PATHS || kind == TK_SPREAD || kind == TK_PATHS_MARK)
		snprintf(sql, cap, "SELECT t.path FROM %s%s%s" TRACKS_PAGE, from, where, order);
	else if (kind != TK_LIST && kind != TK_LIST_MARK)
		snprintf(sql, cap, "SELECT count(*) FROM %s%s", from, where);
	else
		snprintf(sql, cap, TRACK_COLS "%s WHERE t.id IN (SELECT t.id FROM %s%s%s" TRACKS_PAGE ")%s",
				 sort == LIB_TRACK_SORT_ARTIST ? " JOIN artists ar ON ar.id = t.artist_id" : "", from, where, order, order);
}

/* The ALL or ARTIST track query of a kind and filter, prepared on first use. A count is of the same rows in any order, so
 * every sort shares TITLE's. done() clears the bindings, so the genre key, which the caller keeps, is bound for each use. */
static sqlite3_stmt *track_stmt(library_t *l, track_kind_t kind, const lib_track_query_t *q) {
	if (!l)
		return NULL;
	lib_track_query_t shape = {.scope = LIB_TRACKS_ALL};
	if (q)
		shape = *q;
	shape.sort = kind == TK_COUNT ? LIB_TRACK_SORT_TITLE : track_sort(&shape);
	bool artist = shape.scope == LIB_TRACKS_ARTIST, genre = track_genre(&shape);
	int slot = (((kind * 2 + artist) * LIB_TRACK_SORT_COUNT + (int)shape.sort) * 2 + (shape.favourites ? 1 : 0)) * 2 + genre;
	if (!l->tq[slot]) {
		char sql[2048];
		track_sql(sql, sizeof sql, kind, &shape, l->user_attached);
		if (sqlite3_prepare_v3(l->db, sql, -1, SQLITE_PREPARE_PERSISTENT, &l->tq[slot], NULL) != SQLITE_OK) {
			log_db(l->db, "prepare");
			l->tq[slot] = NULL;
		}
	}
	sqlite3_stmt *s = l->tq[slot];
	if (s && artist)
		sqlite3_bind_int64(s, 1, shape.id);
	if (s && genre)
		sqlite3_bind_text(s, 8, shape.genre_key, -1, SQLITE_STATIC);
	return s;
}

/* The plan of sql, which starts EXPLAIN QUERY PLAN, one line per step. */
static size_t explain(library_t *l, const char *sql, char *out, size_t cap) {
	sqlite3_stmt *s = NULL;
	size_t len = 0;
	out[0] = '\0';
	if (sqlite3_prepare_v2(l->db, sql, -1, &s, NULL) != SQLITE_OK)
		return 0;
	while (sqlite3_step(s) == SQLITE_ROW) {
		const char *d = (const char *)sqlite3_column_text(s, 3);
		int w = snprintf(out + len, cap - len, "%s\n", d ? d : "");
		if (w < 0 || (size_t)w >= cap - len)
			break;
		len += (size_t)w;
	}
	sqlite3_finalize(s);
	return len;
}

size_t library_plan(library_t *l, const lib_album_query_t *q, bool tracks, char *out, size_t cap) {
	if (!l || !out || cap == 0)
		return 0;
	char sql[2048] = "EXPLAIN QUERY PLAN ";
	size_t pre = strlen(sql);
	if (tracks)
		track_sql(sql + pre, sizeof sql - pre, TK_LIST, &(lib_track_query_t){.scope = LIB_TRACKS_ALL}, l->user_attached);
	else
		album_sql(sql + pre, sizeof sql - pre, AK_LIST, q, l->user_attached);
	return explain(l, sql, out, cap);
}

size_t library_track_plan(library_t *l, const lib_track_query_t *q, bool paths, char *out, size_t cap) {
	if (!l || !out || cap == 0)
		return 0;
	char sql[2048] = "EXPLAIN QUERY PLAN ";
	size_t pre = strlen(sql);
	track_sql(sql + pre, sizeof sql - pre, paths ? TK_PATHS : TK_LIST, q ? q : &(lib_track_query_t){.scope = LIB_TRACKS_ALL},
			  l->user_attached);
	return explain(l, sql, out, cap);
}

size_t library_artist_plan(library_t *l, const lib_artist_query_t *q, char *out, size_t cap) {
	if (!l || !out || cap == 0)
		return 0;
	char sql[1100] = "EXPLAIN QUERY PLAN ";
	size_t pre = strlen(sql);
	artist_sql(sql + pre, sizeof sql - pre, RK_LIST, q, l->user_attached, summary_fresh(l));
	return explain(l, sql, out, cap);
}

size_t library_album_count(library_t *l, const lib_album_query_t *q) {
	if (l && q && q->artist_id && !q->favourites && !(q->genre_key && q->genre_key[0]) && summary_fresh(l))
		return count_of(l, Q_ARTIST_ALBUMS_STORED, q->artist_id);
	return single_count(l, album_stmt(l, AK_COUNT, q));
}

static bool data_version_of(library_t *l, int which, int64_t *out) {
	sqlite3_stmt *v = query(l, which);
	if (!v)
		return false;
	bool ok = sqlite3_step(v) == SQLITE_ROW;
	if (ok)
		*out = sqlite3_column_int64(v, 0);
	done(v);
	return ok;
}

bool library_versions(library_t *l, int64_t *main_ver, int64_t *user_ver) {
	if (!l)
		return false;
	int64_t mv = 0, uv = 0;
	if (!data_version_of(l, Q_DATA_VERSION, &mv))
		return false;
	if (l->user_attached && !data_version_of(l, Q_USER_DATA_VERSION, &uv))
		return false;
	if (main_ver)
		*main_ver = mv;
	if (user_ver)
		*user_ver = uv;
	return true;
}

static void album_marks_clear(album_marks_t *m) {
	for (size_t i = 0; i < m->n; i++) {
		free(m->v[i].k1);
		free(m->v[i].k2);
	}
	free(m->v);
	*m = (album_marks_t){0};
}

static const album_marks_t *album_marks(library_t *l, int which_sort) {
	int64_t ver = 0;
	if (!data_version_of(l, Q_DATA_VERSION, &ver))
		return NULL;
	album_marks_t *m = &l->amarks[which_sort];
	if (m->built && m->version == ver)
		return m;
	album_marks_clear(m);
	m->built = true;
	m->version = ver;
	sqlite3_stmt *s = query(l, which_sort == 0 ? Q_ALBUM_MARKS_TITLE : Q_ALBUM_MARKS_ARTIST);
	if (!s)
		return m;
	size_t idx = 0, cap = 0;
	bool ok = true;
	while (ok && sqlite3_step(s) == SQLITE_ROW) {
		if (idx > 0 && idx % ALBUM_MARK_EVERY == 0) {
			if (m->n == cap) {
				size_t ncap = cap ? cap * 2 : 32;
				album_mark_t *nv = realloc(m->v, ncap * sizeof *nv);
				ok = nv != NULL;
				if (ok) {
					m->v = nv;
					cap = ncap;
				}
			}
			const char *c1 = (const char *)sqlite3_column_text(s, 0);
			const char *c2 = (const char *)sqlite3_column_text(s, which_sort == 0 ? 1 : 2);
			char *k1 = ok ? strdup(c1 ? c1 : "") : NULL;
			char *k2 = ok && k1 ? strdup(c2 ? c2 : "") : NULL;
			if (!k1 || !k2) {
				free(k1);
				free(k2);
				ok = false;
			} else {
				m->v[m->n++] = (album_mark_t){
					.place = idx,
					.k1 = k1,
					.k2 = k2,
					.id = sqlite3_column_int64(s, which_sort == 0 ? 2 : 3),
					.year = which_sort == 0 ? 0 : sqlite3_column_int64(s, 1),
				};
			}
		}
		idx++;
	}
	done(s);
	if (!ok) {
		album_marks_clear(m);
		m->built = true;
		m->version = ver;
	}
	return m;
}

size_t library_albums(library_t *l, const lib_album_query_t *q, size_t offset, size_t limit, lib_album_t *out) {
	if (!l || !out || limit == 0)
		return 0;
	lib_album_sort_t sort = q ? q->sort : LIB_SORT_TITLE;
	bool unfiltered = !q || (!q->artist_id && !(q->genre_key && q->genre_key[0]) && !q->favourites);
	if (unfiltered && offset >= ALBUM_MARK_EVERY && (sort == LIB_SORT_TITLE || sort == LIB_SORT_ARTIST)) {
		int ws = sort == LIB_SORT_TITLE ? 0 : 1;
		const album_marks_t *m = album_marks(l, ws);
		if (m && m->n && m->v[0].place <= offset) {
			size_t lo = 0, hi = m->n;
			while (hi - lo > 1) {
				size_t mid = lo + (hi - lo) / 2;
				if (m->v[mid].place <= offset)
					lo = mid;
				else
					hi = mid;
			}
			const album_mark_t *mk = &m->v[lo];
			sqlite3_stmt *s = query(l, ws == 0 ? Q_ALBUMS_TITLE_MARK : Q_ALBUMS_ARTIST_MARK);
			if (s) {
				sqlite3_bind_int64(s, 2, i64(limit));
				sqlite3_bind_int64(s, 3, i64(offset - mk->place));
				sqlite3_bind_text(s, 6, mk->k1, -1, SQLITE_STATIC);
				sqlite3_bind_text(s, 7, mk->k2, -1, SQLITE_STATIC);
				sqlite3_bind_int64(s, 8, mk->id);
				if (ws == 1)
					sqlite3_bind_int64(s, 9, mk->year);
				size_t n = 0;
				while (n < limit && sqlite3_step(s) == SQLITE_ROW)
					read_album(s, &out[n++]);
				done(s);
				return n;
			}
		}
	}
	sqlite3_stmt *s = album_stmt(l, AK_LIST, q);
	if (!s)
		return 0;
	sqlite3_bind_int64(s, 2, i64(limit));
	sqlite3_bind_int64(s, 3, i64(offset));
	size_t n = 0;
	while (n < limit && sqlite3_step(s) == SQLITE_ROW)
		read_album(s, &out[n++]);
	done(s);
	return n;
}

/* user.db, read-only, as "user" on the UI connection. The favourites queries
 * see its WAL commits. Without it they find nothing, with no SQL error. */
bool library_attach_userdata(library_t *l, userdata_t *ud) {
	if (!l || !ud || l->user_attached)
		return false;
	sqlite3_stmt *s = NULL;
	bool ok = sqlite3_prepare_v2(l->db, "ATTACH DATABASE ?1 AS user", -1, &s, NULL) == SQLITE_OK;
	if (ok) {
		sqlite3_bind_text(s, 1, userdata_path(ud), -1, SQLITE_STATIC);
		ok = sqlite3_step(s) == SQLITE_DONE;
	}
	if (!ok)
		log_db(l->db, "attach user.db");
	sqlite3_finalize(s);
	if (ok) sqlite3_exec(l->db, "PRAGMA user.cache_size = -128", NULL, NULL, NULL);
	/* An album query prepared before this has an old shape: build them again. */
	for (int i = 0; ok && i < AQ_COUNT; i++) {
		sqlite3_finalize(l->aq[i]);
		l->aq[i] = NULL;
	}
	for (int i = 0; ok && i < TQ_COUNT; i++) {
		sqlite3_finalize(l->tq[i]);
		l->tq[i] = NULL;
	}
	for (int i = 0; ok && i < RQ_COUNT; i++) {
		sqlite3_finalize(l->arq[i]);
		l->arq[i] = NULL;
	}
	l->user_attached = ok;
	if (ok) {
		l->hist_albums[0].valid = false;
		l->hist_albums[1].valid = false;
	}
	return ok;
}

bool library_has_favourites(library_t *l) {
	sqlite3_stmt *s = l && l->user_attached ? query(l, Q_FAV_ANY) : NULL;
	if (!s) return false;
	int rc = sqlite3_step(s);
	if (rc != SQLITE_ROW && rc != SQLITE_DONE) log_db(l->db, "favourite lookup");
	done(s);
	return rc == SQLITE_ROW;
}

/* Whether each channel of two colours (0xRRGGBB) is within what a re-encoding of a picture changes. */
static bool color_near(uint32_t a, uint32_t b) {
	for (int shift = 0; shift < 24; shift += 8)
		if (abs((int)(a >> shift & 255) - (int)(b >> shift & 255)) > 24) return false;
	return true;
}

size_t library_favourite_covers(library_t *l, size_t max, lib_album_t *out) {
	sqlite3_stmt *s = l && l->user_attached ? query(l, Q_FAV_COVERS) : NULL;
	if (!s) return 0;
	size_t n = 0;
	int rc = SQLITE_DONE;
	while (n < max && (rc = sqlite3_step(s)) == SQLITE_ROW) {
		lib_album_t *a = &out[n];
		memset(a, 0, sizeof *a);
		a->id = sqlite3_column_int64(s, 0);
		col_text(s, 1, a->title, sizeof a->title);
		col_text(s, 2, a->cover, sizeof a->cover);
		a->color = (uint32_t)sqlite3_column_int64(s, 3);
		bool seen = !a->cover[0];
		for (size_t i = 0; i < n && !seen; i++)
			seen = strcmp(out[i].cover, a->cover) == 0 || (out[i].id == a->id && color_near(out[i].color, a->color));
		n += !seen;
	}
	if (rc != SQLITE_ROW && rc != SQLITE_DONE) log_db(l->db, "favourite covers");
	done(s);
	return n;
}

size_t library_favourite_paths(library_t *l, size_t limit, char ***paths) {
	if (!paths)
		return 0;
	*paths = NULL;
	sqlite3_stmt *s = l && l->user_attached ? query(l, Q_FAV_PATHS) : NULL;
	if (!s)
		return 0;
	sqlite3_bind_int64(s, 1, limit ? i64(limit) : -1);
	char **v = NULL;
	size_t n = 0, cap = 0;
	bool ok = true;
	int rc = SQLITE_DONE;
	while (ok && (rc = sqlite3_step(s)) == SQLITE_ROW) {
		if (n == cap) {
			size_t ncap = cap ? cap * 2 : 64;
			char **nv = realloc(v, ncap * sizeof *nv);
			if (!(ok = nv != NULL))
				break;
			v = nv;
			cap = ncap;
		}
		const char *rel = (const char *)sqlite3_column_text(s, 0);
		ok = (v[n] = join_path(l->root, rel ? rel : "")) != NULL;
		n += ok;
	}
	if (ok && rc != SQLITE_DONE) {
		log_db(l->db, "favourite paths");
		ok = false;
	}
	done(s);
	if (!ok || n == 0) {
		library_free_paths(v, n);
		return 0;
	}
	*paths = v;
	return n;
}

/* offset and limit cut to the first LIB_HIST_MAX rows; 0 when nothing is left. */
static size_t hist_limit(size_t offset, size_t limit) {
	return offset >= LIB_HIST_MAX ? 0 : limit < LIB_HIST_MAX - offset ? limit : LIB_HIST_MAX - offset;
}

size_t library_history_tracks(library_t *l, lib_hist_t h, size_t offset, size_t limit, lib_track_t *out, int *counts) {
	limit = hist_limit(offset, limit);
	if (!l || !l->user_attached || !out || limit == 0)
		return 0;
	sqlite3_stmt *s = query(l, h == LIB_HIST_MOST ? Q_HIST_TRACKS_MOST : Q_HIST_TRACKS_RECENT);
	if (!s)
		return 0;
	/* Most played: twice as many plays as rows wanted, then all of them when too many of those were of books and of
	 * files the library lacks. */
	for (int64_t top = 2 * i64(offset + limit);; top = -1) {
		sqlite3_bind_int64(s, 2, i64(limit));
		sqlite3_bind_int64(s, 3, i64(offset));
		if (h == LIB_HIST_MOST)
			sqlite3_bind_int64(s, 4, top);
		size_t n = 0;
		while (n < limit && sqlite3_step(s) == SQLITE_ROW) {
			if (counts)
				counts[n] = sqlite3_column_int(s, 16);
			read_track(l, s, &out[n++]);
		}
		done(s);
		if (n == limit || top < 0 || h != LIB_HIST_MOST)
			return n;
	}
}

static size_t hist_albums(library_t *l, int which, int64_t before, size_t offset, size_t limit, lib_album_t *out) {
	limit = hist_limit(offset, limit);
	if (!l || !l->user_attached || !out || limit == 0)
		return 0;
	sqlite3_stmt *s = query(l, which);
	if (!s)
		return 0;
	sqlite3_bind_int64(s, 1, before);
	sqlite3_bind_int64(s, 2, i64(limit));
	sqlite3_bind_int64(s, 3, i64(offset));
	size_t n = 0;
	while (n < limit && sqlite3_step(s) == SQLITE_ROW)
		read_album(s, &out[n++]);
	done(s);
	return n;
}

/* The time of the nth newest play (0 the newest); false when there are fewer. */
static bool hist_last_at(library_t *l, int64_t nth, int64_t *at) {
	sqlite3_stmt *s = l && l->user_attached ? query(l, Q_HIST_LAST_AT) : NULL;
	if (!s)
		return false;
	sqlite3_bind_int64(s, 1, nth);
	bool ok = sqlite3_step(s) == SQLITE_ROW;
	if (ok)
		*at = sqlite3_column_int64(s, 0);
	done(s);
	return ok;
}

static size_t hist_albums_fetch(library_t *l, lib_hist_t h, size_t offset, size_t limit, lib_album_t *out) {
	/* Most recent: start with a small window proportional to the rows wanted and expand only if needed. */
	int64_t since;
	int64_t start_nth = i64(offset + limit) * 12;
	if (start_nth < 64)
		start_nth = 64;
	for (int64_t nth = start_nth; h == LIB_HIST_RECENT && limit && nth <= 4096 && hist_last_at(l, nth, &since); nth *= 4) {
		size_t n = hist_albums(l, Q_HIST_ALBUMS_SINCE, since, offset, limit, out);
		if (n == limit)
			return n;
	}
	return hist_albums(l, h == LIB_HIST_MOST ? Q_HIST_ALBUMS_MOST : Q_HIST_ALBUMS_RECENT, 0, offset, limit, out);
}

size_t library_history_albums(library_t *l, lib_hist_t h, size_t offset, size_t limit, lib_album_t *out) {
	limit = hist_limit(offset, limit);
	if (!l || !l->user_attached || !out || limit == 0)
		return 0;
	int slot = h == LIB_HIST_MOST ? 1 : 0;
	int64_t mv = 0, uv = 0;
	bool have_ver = offset + limit <= HIST_CACHE_MAX && library_versions(l, &mv, &uv);
	if (have_ver) {
		hist_album_cache_t *c = &l->hist_albums[slot];
		if (c->valid && c->main_ver == mv && c->user_ver == uv && (offset + limit <= c->n || c->complete)) {
			if (offset >= c->n)
				return 0;
			size_t n = c->n - offset;
			if (n > limit)
				n = limit;
			memcpy(out, c->items + offset, n * sizeof *out);
			return n;
		}
		if (offset == 0) {
			size_t want = limit > 8 ? limit : (h == LIB_HIST_MOST ? HIST_CACHE_MAX : limit);
			if (want > HIST_CACHE_MAX)
				want = HIST_CACHE_MAX;
			size_t got = hist_albums_fetch(l, h, 0, want, c->items);
			c->valid = true;
			c->complete = got < want;
			c->main_ver = mv;
			c->user_ver = uv;
			c->n = got;
			size_t n = got < limit ? got : limit;
			memcpy(out, c->items, n * sizeof *out);
			return n;
		}
	}
	return hist_albums_fetch(l, h, offset, limit, out);
}

size_t library_lately_albums(library_t *l, int64_t now, size_t offset, size_t limit, lib_album_t *out) {
	return hist_albums(l, Q_LATELY_ALBUMS, now - LIB_HIST_LATELY_S, offset, limit, out);
}

bool library_history_any(library_t *l, int kind, int64_t now) {
	if (!l || !l->user_attached || kind < 0 || kind > 2)
		return false;
	sqlite3_stmt *s = query(l, kind == 2 ? Q_HIST_ANY_LATELY : Q_HIST_ANY_PLAYED);
	if (!s)
		return false;
	if (kind == 2)
		sqlite3_bind_int64(s, 1, now - LIB_HIST_LATELY_S);
	bool found = sqlite3_step(s) == SQLITE_ROW;
	done(s);
	return found;
}

bool library_history_plays_many(library_t *l) {
	if (!l || !l->user_attached)
		return false;
	sqlite3_stmt *s = query(l, Q_HIST_PLAYS_MANY);
	if (!s)
		return false;
	bool many = sqlite3_step(s) == SQLITE_ROW;
	done(s);
	return many;
}

size_t library_history_count(library_t *l, int kind, int64_t now) {
	if (!l || !l->user_attached || kind < 0 || kind > 2)
		return 0;
	int which = kind == 0 ? Q_HIST_TRACK_COUNT : kind == 1 ? Q_HIST_ALBUM_COUNT : Q_LATELY_COUNT;
	sqlite3_stmt *s = query(l, which);
	if (!s)
		return 0;
	sqlite3_bind_int64(s, 1, now - LIB_HIST_LATELY_S);
	size_t n = 0;
	if (sqlite3_step(s) == SQLITE_ROW)
		n = (size_t)sqlite3_column_int64(s, 0);
	else
		log_db(l->db, "count");
	done(s);
	return n < LIB_HIST_MAX ? n : LIB_HIST_MAX;
}

bool library_album_identity(library_t *l, int64_t album_id, char *out, size_t cap) {
	if (!l || !out || cap == 0)
		return false;
	sqlite3_stmt *s = query(l, Q_ALBUM_IDENTITY);
	if (!s)
		return false;
	sqlite3_bind_int64(s, 1, album_id);
	bool found = sqlite3_step(s) == SQLITE_ROW;
	if (found) { /* byte for byte: a folder name need not be valid UTF-8; a cut one would match nothing */
		size_t n = (size_t)sqlite3_column_bytes(s, 0);
		const char *t = (const char *)sqlite3_column_text(s, 0);
		found = t && n < cap;
		if (found)
			memcpy(out, t, n), out[n] = '\0';
	}
	done(s);
	return found;
}

/* The rows of a query whose key is below the letter; '#' (and anything that
 * is not a..z) is 0. The keys are lowercase, so digits come before 'a'. */
static bool letter_ok(char letter) {
	return letter >= 'a' && letter <= 'z';
}

static bool az_cache_fill(library_t *l, az_cache_t *c, int which_sql) {
	int64_t ver = 0;
	if (!data_version_of(l, Q_DATA_VERSION, &ver))
		return false;
	if (c->valid && c->version == ver)
		return true;
	sqlite3_stmt *s = query(l, which_sql);
	if (!s)
		return false;
	size_t buckets[27] = {0}; /* 0: < 'a', 1..26: 'a'..'z' */
	while (sqlite3_step(s) == SQLITE_ROW) {
		const unsigned char *ch = sqlite3_column_text(s, 0);
		size_t cnt = (size_t)sqlite3_column_int64(s, 1);
		unsigned char b = ch ? ch[0] : 0;
		if (b < 'a')
			buckets[0] += cnt;
		else if (b <= 'z')
			buckets[1 + (b - 'a')] += cnt;
	}
	done(s);
	size_t sum = buckets[0];
	for (int i = 0; i < 26; i++) {
		c->off[i] = sum;
		sum += buckets[i + 1];
	}
	c->version = ver;
	c->valid = true;
	return true;
}

size_t library_album_offset(library_t *l, const lib_album_query_t *q, char letter) {
	lib_album_sort_t sort = q ? q->sort : LIB_SORT_TITLE;
	if (!l || !letter_ok(letter) || (sort != LIB_SORT_TITLE && sort != LIB_SORT_ARTIST))
		return 0;
	bool unfiltered = !q || (!q->artist_id && !(q->genre_key && q->genre_key[0]) && !q->favourites);
	if (unfiltered) {
		int ws = sort == LIB_SORT_TITLE ? 0 : 1;
		if (az_cache_fill(l, &l->album_az[ws], ws == 0 ? Q_ALBUM_AZ_TITLE : Q_ALBUM_AZ_ARTIST))
			return l->album_az[ws].off[letter - 'a'];
	}
	sqlite3_stmt *s = album_stmt(l, sort == LIB_SORT_TITLE ? AK_OFFSET_TITLE : AK_OFFSET_ARTIST, q);
	if (s)
		sqlite3_bind_text(s, 4, &letter, 1, SQLITE_TRANSIENT);
	return single_count(l, s);
}

size_t library_artist_offset(library_t *l, const lib_artist_query_t *q, char letter) {
	if (!l || !letter_ok(letter) || (q && q->sort != LIB_ARTIST_SORT_NAME))
		return 0;
	bool unfiltered = !q || (!q->favourites && !(q->genre_key && q->genre_key[0]));
	if (unfiltered && summary_fresh(l) && az_cache_fill(l, &l->artist_az, Q_ARTIST_AZ))
		return l->artist_az.off[letter - 'a'];
	sqlite3_stmt *s = artist_stmt(l, RK_OFFSET, q);
	if (s)
		sqlite3_bind_text(s, 4, &letter, 1, SQLITE_TRANSIENT);
	return single_count(l, s);
}

static bool summary_fresh(library_t *l) {
	sqlite3_stmt *s = query(l, Q_SUMMARY_FRESH);
	bool fresh = s && sqlite3_step(s) == SQLITE_ROW;
	if (s)
		done(s);
	return fresh;
}

/* A place in the All tracks list to start from, when the stored summary is good; by album or artist, a group mark
 * (path NULL, the group's id); by added or year, with the album's value. */
typedef struct {
	size_t place;
	char *key, *path;
	int64_t id, value;
	bool valued;
} track_mark_t;

static void mark_free(track_mark_t *m) {
	free(m->key);
	free(m->path);
}

/* The query is of every music track, in any order: the stored count is its count. */
static bool music_tracks_only(const lib_track_query_t *q) {
	return !q || (q->scope == LIB_TRACKS_ALL && !q->favourites && !track_genre(q));
}

/* The query is of every music track by title: the list the marks are places in. */
static bool all_tracks(const lib_track_query_t *q) {
	return music_tracks_only(q) && (!q || q->sort == LIB_TRACK_SORT_TITLE);
}

/* The mark s (bound, Q_MARK_*) finds, s done. False: none, or memory ran out. */
static bool read_mark(sqlite3_stmt *s, track_mark_t *m) {
	bool ok = false;
	if (sqlite3_step(s) == SQLITE_ROW) {
		m->place = (size_t)sqlite3_column_int64(s, 0);
		m->id = 0;
		m->value = 0;
		m->valued = false;
		m->key = strdup((const char *)sqlite3_column_text(s, 1));
		m->path = strdup((const char *)sqlite3_column_text(s, 2));
		ok = m->key && m->path;
		if (!ok)
			mark_free(m);
	}
	done(s);
	return ok;
}

static void group_marks_clear(group_marks_t *g) {
	for (size_t i = 0; i < g->n; i++)
		free(g->v[i].key);
	free(g->v);
	*g = (group_marks_t){0};
}

/* The group marks of the All tracks list by album (artist, added, year), as of now: built again when the writer has
 * committed since. A start every GROUP_MARK_EVERY tracks or so, at the first group past it, so a page walks at most
 * that many and one group's. An artist's count is the summary's: while it is stale there are none. NULL when the
 * database's version cannot be read. */
static const group_marks_t *group_marks(library_t *l, group_list_t list) {
	sqlite3_stmt *v = query(l, Q_DATA_VERSION);
	if (!v)
		return NULL;
	bool read = sqlite3_step(v) == SQLITE_ROW;
	int64_t version = read ? sqlite3_column_int64(v, 0) : 0;
	done(v);
	if (!read)
		return NULL;
	group_marks_t *g = &l->marks[list];
	if (g->built && g->version == version)
		return g;
	group_marks_clear(g);
	g->built = true;
	g->version = version;
	static const int groups[GM_COUNT] = {Q_ALBUM_GROUPS, Q_ARTIST_GROUPS, Q_ADDED_GROUPS, Q_YEAR_GROUPS};
	sqlite3_stmt *s = list == GM_ARTIST && !summary_fresh(l) ? NULL : query(l, groups[list]);
	if (!s)
		return g;
	size_t place = 0, next = GROUP_MARK_EVERY, cap = 0;
	bool ok = true;
	while (ok && sqlite3_step(s) == SQLITE_ROW) {
		if (place >= next) {
			if (g->n == cap) {
				size_t ncap = cap ? cap * 2 : 16;
				group_mark_t *nv = realloc(g->v, ncap * sizeof *nv);
				ok = nv != NULL;
				if (ok) {
					g->v = nv;
					cap = ncap;
				}
			}
			char *key = ok ? strdup((const char *)sqlite3_column_text(s, 0)) : NULL;
			ok = key != NULL;
			if (ok)
				g->v[g->n++] = (group_mark_t){.place = place,
											  .key = key,
											  .id = sqlite3_column_int64(s, 1),
											  .value = list >= GM_ADDED ? sqlite3_column_int64(s, 3) : 0};
			next = place + GROUP_MARK_EVERY;
		}
		place += (size_t)sqlite3_column_int64(s, 2);
	}
	done(s);
	if (!ok) { /* memory ran out: none, until the next change */
		group_marks_clear(g);
		g->built = true;
		g->version = version;
	}
	return g;
}

/* The nearest group mark at or before offset. */
static bool group_mark_for(library_t *l, group_list_t list, size_t offset, track_mark_t *m) {
	const group_marks_t *g = offset < GROUP_MARK_EVERY ? NULL : group_marks(l, list);
	if (!g || !g->n || g->v[0].place > offset)
		return false;
	size_t lo = 0, hi = g->n; /* the last with place <= offset is in [lo, hi) */
	while (hi - lo > 1) {
		size_t mid = lo + (hi - lo) / 2;
		if (g->v[mid].place <= offset)
			lo = mid;
		else
			hi = mid;
	}
	*m = (track_mark_t){.place = g->v[lo].place,
						.key = strdup(g->v[lo].key),
						.id = g->v[lo].id,
						.value = g->v[lo].value,
						.valued = list >= GM_ADDED};
	return m->key != NULL;
}

static void dyn_marks_clear(dyn_marks_t *d) {
	for (size_t i = 0; i < d->n; i++) {
		free(d->v[i].key);
		free(d->v[i].path);
	}
	d->n = 0;
}

static void dyn_marks_sync(library_t *l, int64_t ver) {
	if (l->dyn_marks.version != ver) {
		dyn_marks_clear(&l->dyn_marks);
		l->dyn_marks.version = ver;
	}
}

static void dyn_marks_add(library_t *l, int64_t ver, size_t place, const char *key, const char *path) {
	if (!key || !path)
		return;
	dyn_marks_sync(l, ver);
	dyn_marks_t *d = &l->dyn_marks;
	/* Find insertion point in sorted array. */
	size_t lo = 0, hi = d->n;
	while (lo < hi) {
		size_t mid = lo + (hi - lo) / 2;
		if (d->v[mid].place < place)
			lo = mid + 1;
		else
			hi = mid;
	}
	if (lo < d->n && d->v[lo].place == place)
		return; /* already present */
	char *k = strdup(key), *p = strdup(path);
	if (!k || !p) {
		free(k);
		free(p);
		return;
	}
	if (d->n == DYN_MARKS_MAX) {
		/* Evict the interior mark with the smallest gap to its predecessor to preserve broad coverage. */
		size_t victim = 1, best_gap = SIZE_MAX;
		for (size_t i = 1; i + 1 < d->n; i++) {
			size_t gap = d->v[i + 1].place - d->v[i - 1].place;
			if (gap < best_gap) {
				best_gap = gap;
				victim = i;
			}
		}
		free(d->v[victim].key);
		free(d->v[victim].path);
		memmove(&d->v[victim], &d->v[victim + 1], (d->n - victim - 1) * sizeof d->v[0]);
		d->n--;
		if (lo > victim)
			lo--;
	}
	memmove(&d->v[lo + 1], &d->v[lo], (d->n - lo) * sizeof d->v[0]);
	d->v[lo] = (dyn_mark_t){.place = place, .key = k, .path = p};
	d->n++;
}

static bool dyn_marks_find(library_t *l, int64_t ver, size_t offset, track_mark_t *m) {
	dyn_marks_sync(l, ver);
	const dyn_marks_t *d = &l->dyn_marks;
	if (!d->n || d->v[0].place > offset)
		return false;
	size_t lo = 0, hi = d->n;
	while (hi - lo > 1) {
		size_t mid = lo + (hi - lo) / 2;
		if (d->v[mid].place <= offset)
			lo = mid;
		else
			hi = mid;
	}
	char *k = strdup(d->v[lo].key), *p = strdup(d->v[lo].path);
	if (!k || !p) {
		free(k);
		free(p);
		return false;
	}
	*m = (track_mark_t){.place = d->v[lo].place, .key = k, .path = p};
	return true;
}

/* The nearest mark at or before offset, in a list that has them. */
static bool mark_for(library_t *l, const lib_track_query_t *q, size_t offset, track_mark_t *m) {
	if (music_tracks_only(q) && q) {
		group_list_t list = q->sort == LIB_TRACK_SORT_ALBUM	  ? GM_ALBUM
							: q->sort == LIB_TRACK_SORT_ARTIST ? GM_ARTIST
							: q->sort == LIB_TRACK_SORT_ADDED  ? GM_ADDED
							: q->sort == LIB_TRACK_SORT_YEAR   ? GM_YEAR
															   : GM_COUNT;
		if (list != GM_COUNT)
			return group_mark_for(l, list, offset, m);
	}
	if (offset == 0 || !all_tracks(q) || !summary_fresh(l))
		return false;
	int64_t ver = 0;
	bool have_ver = data_version_of(l, Q_DATA_VERSION, &ver);
	track_mark_t dm = {0};
	bool have_dm = have_ver && dyn_marks_find(l, ver, offset, &dm);
	if (have_dm && offset - dm.place < 64) {
		*m = dm;
		return true;
	}
	if (offset >= MARK_EVERY) {
		sqlite3_stmt *s = query(l, Q_MARK_AT);
		if (s) {
			sqlite3_bind_int64(s, 1, i64(offset));
			track_mark_t sm = {0};
			if (read_mark(s, &sm)) {
				if (have_dm && dm.place >= sm.place) {
					mark_free(&sm);
					*m = dm;
				} else {
					if (have_dm)
						mark_free(&dm);
					*m = sm;
				}
				return true;
			}
		}
	}
	if (have_dm) {
		*m = dm;
		return true;
	}
	return false;
}

/* s is a *_MARK kind's: where it starts. SQLite copies them. */
static void bind_mark(sqlite3_stmt *s, const track_mark_t *m) {
	sqlite3_bind_text(s, 6, m->key, -1, SQLITE_TRANSIENT);
	if (m->path)
		sqlite3_bind_text(s, 7, m->path, -1, SQLITE_TRANSIENT);
	else
		sqlite3_bind_int64(s, 7, m->id);
	if (m->valued)
		sqlite3_bind_int64(s, 9, m->value);
}

size_t library_track_offset(library_t *l, const lib_track_query_t *q, char letter) {
	bool all = !q || q->scope == LIB_TRACKS_ALL, artist = q && q->scope == LIB_TRACKS_ARTIST;
	lib_track_sort_t sort = q ? q->sort : LIB_TRACK_SORT_TITLE;
	bool by_name = sort == LIB_TRACK_SORT_ARTIST || sort == LIB_TRACK_SORT_ALBUM;
	if (!l || !letter_ok(letter) || !(sort == LIB_TRACK_SORT_TITLE ? all || artist : all && by_name))
		return 0;
	/* By album or artist, the stored counts: an album's are always kept, an artist's only with the summary. */
	if (by_name && music_tracks_only(q) && (sort == LIB_TRACK_SORT_ALBUM || summary_fresh(l))) {
		sqlite3_stmt *below = query(l, sort == LIB_TRACK_SORT_ALBUM ? Q_ALBUM_TRACKS_BELOW : Q_ARTIST_TRACKS_BELOW);
		if (below) {
			sqlite3_bind_text(below, 1, &letter, 1, SQLITE_TRANSIENT);
			return single_count(l, below);
		}
	}
	bool all_title = all_tracks(q) && summary_fresh(l);
	int64_t ver = 0;
	bool have_ver = all_title && data_version_of(l, Q_DATA_VERSION, &ver);
	if (have_ver) {
		if (l->track_az.version != ver) {
			l->track_az.version = ver;
			l->track_az.mask = 0;
		}
		if (l->track_az.mask & (1u << (letter - 'a')))
			return l->track_az.off[letter - 'a'];
	}
	track_mark_t m;
	bool marked = false;
	if (all_title) {
		sqlite3_stmt *below = query(l, Q_MARK_BELOW);
		if (below) {
			sqlite3_bind_text(below, 1, &letter, 1, SQLITE_TRANSIENT);
			marked = read_mark(below, &m);
		}
	}
	sqlite3_stmt *s = track_stmt(l, marked ? TK_OFFSET_MARK : TK_OFFSET, q);
	if (s)
		sqlite3_bind_text(s, 4, &letter, 1, SQLITE_TRANSIENT);
	size_t res;
	if (!marked) {
		res = single_count(l, s);
	} else {
		if (s)
			bind_mark(s, &m);
		size_t place = m.place;
		mark_free(&m);
		res = place + single_count(l, s);
	}
	if (have_ver) {
		l->track_az.off[letter - 'a'] = res;
		l->track_az.mask |= 1u << (letter - 'a');
		/* Seed dyn_marks with the exact (title_key, path) at res so the immediately-following page fetch is OFFSET 0. */
		sqlite3_stmt *first = query(l, Q_TRACK_FIRST_AT);
		if (first) {
			sqlite3_bind_text(first, 1, &letter, 1, SQLITE_TRANSIENT);
			if (sqlite3_step(first) == SQLITE_ROW) {
				dyn_marks_add(l, ver, res, (const char *)sqlite3_column_text(first, 0),
							  (const char *)sqlite3_column_text(first, 1));
			}
			done(first);
		}
	}
	return res;
}

size_t library_genre_count(library_t *l) {
	return single_count(l, query(l, Q_GENRE_COUNT));
}

size_t library_genres(library_t *l, size_t offset, size_t limit, lib_genre_t *out) {
	sqlite3_stmt *s = query(l, Q_GENRES);
	if (!s || !out || limit == 0)
		return 0;
	sqlite3_bind_int64(s, 2, i64(limit));
	sqlite3_bind_int64(s, 3, i64(offset));
	size_t n = 0;
	while (n < limit && sqlite3_step(s) == SQLITE_ROW) {
		lib_genre_t *g = &out[n++];
		col_text(s, 0, g->key, sizeof g->key);
		col_text(s, 1, g->name, sizeof g->name);
		g->albums = sqlite3_column_int(s, 2);
	}
	done(s);
	return n;
}

bool library_genre_name(library_t *l, const char *key, char *out, size_t cap) {
	if (!out || cap == 0)
		return false;
	out[0] = '\0';
	sqlite3_stmt *s = key && *key ? query(l, Q_GENRE_NAME) : NULL;
	if (!s)
		return false;
	sqlite3_bind_text(s, 1, key, -1, SQLITE_TRANSIENT);
	bool found = sqlite3_step(s) == SQLITE_ROW;
	if (found)
		col_text(s, 0, out, cap);
	done(s);
	return found;
}

bool library_album_by_identity(library_t *l, const char *identity, lib_album_t *out) {
	sqlite3_stmt *s = identity && out ? query(l, Q_ALBUM_BY_IDENTITY) : NULL;
	if (!s)
		return false;
	sqlite3_bind_text(s, 1, identity, -1, SQLITE_STATIC);
	bool found = sqlite3_step(s) == SQLITE_ROW;
	if (found)
		read_album(s, out);
	done(s);
	return found;
}

bool library_album(library_t *l, int64_t id, lib_album_t *out) {
	sqlite3_stmt *s = query(l, Q_ALBUM);
	if (!s || !out)
		return false;
	sqlite3_bind_int64(s, 1, id);
	bool found = sqlite3_step(s) == SQLITE_ROW;
	if (found)
		read_album(s, out);
	done(s);
	return found;
}

int64_t library_album_artist(library_t *l, int64_t album_id) {
	sqlite3_stmt *s = query(l, Q_ALBUM_ARTIST);
	if (!s)
		return 0;
	sqlite3_bind_int64(s, 1, album_id);
	int64_t id = sqlite3_step(s) == SQLITE_ROW ? sqlite3_column_int64(s, 0) : 0;
	done(s);
	return id;
}

size_t library_album_discs(library_t *l, int64_t album_id, lib_disc_t *out, size_t cap) {
	if (!l || !out || cap == 0)
		return 0;
	sqlite3_stmt *s = query(l, Q_ALBUM_DISCS);
	if (!s)
		return 0;
	sqlite3_bind_int64(s, 1, album_id);
	sqlite3_bind_int64(s, 2, i64(cap));
	size_t n = 0;
	while (n < cap && sqlite3_step(s) == SQLITE_ROW) {
		out[n].disc = sqlite3_column_int(s, 0);
		out[n].tracks = sqlite3_column_int(s, 1);
		out[n].duration_ms = (uint64_t)sqlite3_column_int64(s, 2);
		n++;
	}
	done(s);
	return n;
}

size_t library_artist_album_groups(library_t *l, int64_t artist_id, bool favourites, lib_album_t *out, size_t cap) {
	if (!l || !out || cap == 0)
		return 0;
	char sql[768];
	snprintf(sql, sizeof sql,
			 "SELECT a.id, a.title, a.artist, a.year, count(*), coalesce(sum(t.duration_ms), 0), a.format,"
			 " CASE WHEN a.cover_state = 1 THEN a.cover_src ELSE '' END, a.color, a.added"
			 " FROM tracks t JOIN albums a ON a.id = t.album_id WHERE t.artist_id = ?1 AND t.is_book = 0%s"
			 " GROUP BY a.id ORDER BY a.title_key, a.id LIMIT ?2",
			 favourites ? (l->user_attached ? " AND t.path IN (SELECT path FROM user.favourites)" : " AND 0") : "");
	sqlite3_stmt *s = NULL;
	if (sqlite3_prepare_v2(l->db, sql, -1, &s, NULL) != SQLITE_OK) {
		log_db(l->db, "prepare");
		return 0;
	}
	sqlite3_bind_int64(s, 1, artist_id);
	sqlite3_bind_int64(s, 2, i64(cap));
	size_t n = 0;
	while (n < cap && sqlite3_step(s) == SQLITE_ROW)
		read_album(s, &out[n++]);
	sqlite3_finalize(s);
	return n;
}

size_t library_artist_count(library_t *l, const lib_artist_query_t *q) {
	if (!q || (!q->favourites && !(q->genre_key && q->genre_key[0]))) {
		if (summary_fresh(l))
			return single_count(l, query(l, Q_MUSIC_ARTISTS));
		return count_of(l, Q_ARTIST_COUNT, 0);
	}
	return single_count(l, artist_stmt(l, RK_COUNT, q));
}

size_t library_artists(library_t *l, const lib_artist_query_t *q, size_t offset, size_t limit, lib_artist_t *out) {
	if (!out || limit == 0)
		return 0;
	sqlite3_stmt *s = artist_stmt(l, RK_LIST, q);
	if (!s)
		return 0;
	sqlite3_bind_int64(s, 2, i64(limit));
	sqlite3_bind_int64(s, 3, i64(offset));
	size_t n = 0;
	while (n < limit && sqlite3_step(s) == SQLITE_ROW)
		read_artist(s, &out[n++]);
	done(s);
	return n;
}

bool library_artist_by_name(library_t *l, const char *name, lib_artist_t *out) {
	sqlite3_stmt *s = name && out ? query(l, Q_ARTIST_BY_NAME) : NULL;
	if (!s)
		return false;
	sqlite3_bind_text(s, 1, name, -1, SQLITE_STATIC);
	bool found = sqlite3_step(s) == SQLITE_ROW;
	if (found)
		read_artist(s, out);
	done(s);
	return found;
}

/* The list query (or with count, the count query) of a scope that has a static one. */
static int track_query(const lib_track_query_t *q, bool count) {
	lib_track_scope_t scope = q ? q->scope : LIB_TRACKS_ALL;
	if (scope == LIB_TRACKS_ALBUM)
		return count ? Q_TRACK_COUNT_ALBUM : Q_TRACKS_ALBUM;
	return count ? Q_TRACK_COUNT_BOOK : Q_TRACKS_BOOK;
}

static bool track_dynamic(const lib_track_query_t *q) {
	return !q || q->scope == LIB_TRACKS_ALL || q->scope == LIB_TRACKS_ARTIST;
}

size_t library_track_count(library_t *l, const lib_track_query_t *q) {
	if (music_tracks_only(q) && summary_fresh(l)) {
		sqlite3_stmt *s = query(l, Q_MUSIC_TRACKS);
		if (s)
			return single_count(l, s);
	}
	if (l && q && q->scope == LIB_TRACKS_ARTIST && !q->favourites && summary_fresh(l))
		return count_of(l, Q_ARTIST_TRACKS_STORED, q->id);
	if (track_dynamic(q))
		return single_count(l, track_stmt(l, TK_COUNT, q));
	return count_of(l, track_query(q, true), q ? q->id : 0);
}

/* The track scope's statement, bound for rows offset .. offset + limit
 * (limit -1: all of them). */
static sqlite3_stmt *tracks_stmt(library_t *l, const lib_track_query_t *q, sqlite3_int64 offset, sqlite3_int64 limit) {
	sqlite3_stmt *s = track_dynamic(q) ? track_stmt(l, TK_LIST, q) : query(l, track_query(q, false));
	if (s) {
		if (!track_dynamic(q))
			sqlite3_bind_int64(s, 1, q->id);
		sqlite3_bind_int64(s, 2, limit);
		sqlite3_bind_int64(s, 3, offset);
	}
	return s;
}

size_t library_tracks(library_t *l, const lib_track_query_t *q, size_t offset, size_t limit, lib_track_t *out) {
	if (!out || limit == 0)
		return 0;
	track_mark_t m;
	bool marked = mark_for(l, q, offset, &m);
	sqlite3_stmt *s = marked ? track_stmt(l, TK_LIST_MARK, q) : tracks_stmt(l, q, i64(offset), i64(limit));
	if (marked) {
		if (s) {
			sqlite3_bind_int64(s, 2, i64(limit));
			sqlite3_bind_int64(s, 3, i64(offset - m.place));
			bind_mark(s, &m);
		}
		mark_free(&m);
	}
	if (!s)
		return 0;
	size_t n = 0;
	while (n < limit && sqlite3_step(s) == SQLITE_ROW)
		read_track(l, s, &out[n++]);
	done(s);
	/* Record the page's tail in dyn_marks so scrolling forward to the next page is OFFSET 1 instead of walking up to MARK_EVERY. */
	if (n > 0 && all_tracks(q) && summary_fresh(l)) {
		int64_t ver = 0;
		if (data_version_of(l, Q_DATA_VERSION, &ver)) {
			sqlite3_stmt *ks = query(l, Q_TRACK_KEY_BY_ID);
			if (ks) {
				sqlite3_bind_int64(ks, 1, out[n - 1].id);
				if (sqlite3_step(ks) == SQLITE_ROW) {
					dyn_marks_add(l, ver, offset + n - 1, (const char *)sqlite3_column_text(ks, 0),
								  (const char *)sqlite3_column_text(ks, 1));
				}
				done(ks);
			}
		}
	}
	return n;
}

void library_free_paths(char **paths, size_t n) {
	if (!paths)
		return;
	for (size_t i = 0; i < n; i++)
		free(paths[i]);
	free(paths);
}

/* The paths of a query's rows, offset .. offset + limit (limit -1: all of them). */
static sqlite3_stmt *paths_stmt(library_t *l, const lib_track_query_t *q, sqlite3_int64 offset, sqlite3_int64 limit) {
	sqlite3_stmt *s;
	track_mark_t m;
	if (mark_for(l, q, (size_t)offset, &m)) {
		s = track_stmt(l, TK_PATHS_MARK, q);
		if (s) {
			sqlite3_bind_int64(s, 2, limit);
			sqlite3_bind_int64(s, 3, offset - (sqlite3_int64)m.place);
			bind_mark(s, &m);
		}
		mark_free(&m);
		return s;
	}
	if (track_dynamic(q)) {
		s = track_stmt(l, TK_PATHS, q);
	} else {
		s = query(l, q->scope == LIB_TRACKS_ALBUM ? Q_TRACK_PATHS_ALBUM : Q_TRACK_PATHS_BOOK);
		if (s)
			sqlite3_bind_int64(s, 1, q->id);
	}
	if (s) {
		sqlite3_bind_int64(s, 2, limit);
		sqlite3_bind_int64(s, 3, offset);
	}
	return s;
}

/* The absolute paths s gives, in column 0, and s done. */
static size_t read_paths(library_t *l, sqlite3_stmt *s, char ***paths) {
	if (!s)
		return 0;
	char **v = NULL;
	size_t n = 0, cap = 0;
	bool ok = true;
	int rc;
	while ((rc = sqlite3_step(s)) == SQLITE_ROW) {
		if (n == cap) {
			size_t ncap = cap ? cap * 2 : 64;
			char **nv = realloc(v, ncap * sizeof *nv);
			if (!nv) {
				ok = false;
				break;
			}
			v = nv;
			cap = ncap;
		}
		const char *rel = (const char *)sqlite3_column_text(s, 0);
		if (!(v[n] = join_path(l->root, rel ? rel : ""))) {
			ok = false;
			break;
		}
		n++;
	}
	if (ok && rc != SQLITE_DONE) {
		log_db(l->db, "track paths");
		ok = false;
	}
	done(s);
	if (!ok) {
		library_free_paths(v, n);
		return 0;
	}
	*paths = v;
	return n;
}

size_t library_track_paths(library_t *l, const lib_track_query_t *q, char ***paths) {
	if (!paths)
		return 0;
	*paths = NULL;
	return read_paths(l, paths_stmt(l, q, 0, -1), paths);
}

size_t library_track_queue(library_t *l, const lib_track_query_t *q, size_t max, size_t *start, const uint32_t *spread,
						   char ***paths) {
	if (!paths || !start)
		return 0;
	*paths = NULL;
	size_t total = library_track_count(l, q);
	if (total <= max)
		return read_paths(l, paths_stmt(l, q, 0, -1), paths);
	if (spread && track_dynamic(q)) {
		uint32_t every = (uint32_t)(total / max + (total % max != 0));
		sqlite3_stmt *s = track_stmt(l, TK_SPREAD, q);
		if (s) {
			sqlite3_bind_int64(s, 2, i64(max));
			sqlite3_bind_int64(s, 3, 0);
			sqlite3_bind_int64(s, 4, every);
			sqlite3_bind_int64(s, 5, *spread % every);
		}
		size_t n = read_paths(l, s, paths);
		if (n > 0) { /* else (ids with gaps just there) the window, below */
			*start %= n;
			return n;
		}
	}
	if (*start >= total)
		*start = total - 1;
	size_t lead = max / 10, from = *start > lead ? *start - lead : 0;
	if (from > total - max)
		from = total - max;
	*start -= from;
	return read_paths(l, paths_stmt(l, q, i64(from), i64(max)), paths);
}

/* The rows at rel (a file) or under it ("rel/..."), as the scan and library_forget_prefix bound them: path >= "rel/"
 * AND path < "rel0" (BINARY). An empty rel is every row. Binds into s from ?1 (rel), ?2 (lo), ?3 (hi). */
#define UNDER_SQL " FROM tracks WHERE ?1 = '' OR path = ?1 OR (path >= ?2 AND path < ?3)"

static sqlite3_stmt *under_stmt(library_t *l, const char *what, const char *rel, char *lo, char *hi) {
	size_t n = strlen(rel);
	while (n > 0 && rel[n - 1] == '/')
		n--;
	if (n + 2 > 2048)
		return NULL;
	memcpy(lo, rel, n);
	memcpy(hi, rel, n);
	lo[n] = '/';
	hi[n] = '/' + 1;
	lo[n + 1] = hi[n + 1] = '\0';
	char sql[96];
	snprintf(sql, sizeof sql, "SELECT %s" UNDER_SQL, what);
	sqlite3_stmt *s = NULL;
	if (sqlite3_prepare_v2(l->db, sql, -1, &s, NULL) != SQLITE_OK) {
		log_db(l->db, "tracks under");
		return NULL;
	}
	sqlite3_bind_text(s, 1, lo, (int)n, SQLITE_STATIC);
	sqlite3_bind_text(s, 2, lo, -1, SQLITE_STATIC);
	sqlite3_bind_text(s, 3, hi, -1, SQLITE_STATIC);
	return s;
}

size_t library_track_count_under(library_t *l, const char *rel_prefix) {
	char lo[2048], hi[2048];
	sqlite3_stmt *s = l && rel_prefix ? under_stmt(l, "COUNT(*)", rel_prefix, lo, hi) : NULL;
	if (!s)
		return 0;
	size_t n = sqlite3_step(s) == SQLITE_ROW ? (size_t)sqlite3_column_int64(s, 0) : 0;
	sqlite3_finalize(s);
	return n;
}

/* The next component of *p (up to '/' or the end) and whether more follow; *p moves past it. */
static const char *next_comp(const char **p, size_t *len, bool *more) {
	const char *c = *p, *slash = strchr(c, '/');
	*len = slash ? (size_t)(slash - c) : strlen(c);
	*more = slash != NULL;
	*p = slash ? slash + 1 : c + *len;
	return c;
}

/* Folders' order (dirlist.c's by_key): component by component; at the first that differs a directory sorts before a
 * file, else by lib_sortkey, ties bytewise. */
static int folders_cmp(const void *a, const void *b) {
	const char *x = *(char *const *)a, *y = *(char *const *)b;
	for (;;) {
		size_t xl, yl;
		bool xm, ym;
		const char *xc = next_comp(&x, &xl, &xm), *yc = next_comp(&y, &yl, &ym);
		if (xl == yl && memcmp(xc, yc, xl) == 0 && xm == ym) {
			if (!xm)
				return 0;
			continue;
		}
		if (xm != ym)
			return xm ? -1 : 1;
		char xn[512], yn[512], xk[300], yk[300];
		snprintf(xn, sizeof xn, "%.*s", (int)xl, xc);
		snprintf(yn, sizeof yn, "%.*s", (int)yl, yc);
		lib_sortkey(xn, lib_strip_articles(), xk, sizeof xk);
		lib_sortkey(yn, lib_strip_articles(), yk, sizeof yk);
		int c = strcmp(xk, yk);
		return c ? c : strcmp(xn, yn);
	}
}

size_t library_track_paths_under(library_t *l, const char *rel_prefix, char ***paths) {
	if (!paths)
		return 0;
	*paths = NULL;
	char lo[2048], hi[2048];
	sqlite3_stmt *s = l && rel_prefix ? under_stmt(l, "path", rel_prefix, lo, hi) : NULL;
	if (!s)
		return 0;
	char **v = NULL;
	size_t n = 0, cap = 0;
	bool ok = true;
	int rc;
	while ((rc = sqlite3_step(s)) == SQLITE_ROW) {
		if (n == cap) {
			size_t ncap = cap ? cap * 2 : 64;
			char **nv = realloc(v, ncap * sizeof *nv);
			if (!nv) {
				ok = false;
				break;
			}
			v = nv;
			cap = ncap;
		}
		const char *rel = (const char *)sqlite3_column_text(s, 0);
		if (!(v[n] = strdup(rel ? rel : ""))) {
			ok = false;
			break;
		}
		n++;
	}
	if (ok && rc != SQLITE_DONE) {
		log_db(l->db, "track paths under");
		ok = false;
	}
	sqlite3_finalize(s);
	if (ok) {
		if (n > 1)
			qsort(v, n, sizeof *v, folders_cmp);
		for (size_t i = 0; ok && i < n; i++) { /* relative to absolute */
			char *full = join_path(l->root, v[i]);
			ok = full != NULL;
			if (ok) {
				free(v[i]);
				v[i] = full;
			}
		}
	}
	if (!ok) {
		library_free_paths(v, n);
		return 0;
	}
	*paths = v;
	return n;
}

bool library_track_by_path(library_t *l, const char *abs_path, lib_track_t *out) {
	if (!l || !abs_path || !out)
		return false;
	size_t rl = strlen(l->root);
	if (strncmp(abs_path, l->root, rl) != 0 || abs_path[rl] != '/')
		return false;
	sqlite3_stmt *s = query(l, Q_TRACK_BY_PATH);
	if (!s)
		return false;
	sqlite3_bind_text(s, 1, abs_path + rl + 1, -1, SQLITE_STATIC);
	bool found = sqlite3_step(s) == SQLITE_ROW;
	if (found)
		read_track(l, s, out);
	done(s);
	return found;
}

/* One read transaction for a batch of point lookups: avoids a WAL header check per row. */
static bool read_tx_begin(library_t *l) {
	if (!sqlite3_get_autocommit(l->db))
		return false;
	sqlite3_stmt *s = query(l, Q_BEGIN);
	if (!s)
		return false;
	bool ok = sqlite3_step(s) == SQLITE_DONE;
	done(s);
	return ok;
}

static void read_tx_end(library_t *l) {
	sqlite3_stmt *s = query(l, Q_END);
	if (!s)
		return;
	sqlite3_step(s);
	done(s);
}

void library_tracks_brief(library_t *l, const char *const *abs_paths, size_t n, lib_track_brief_t *out, bool *found) {
	if (!out || !found)
		return;
	for (size_t i = 0; i < n; i++)
		found[i] = false;
	if (!l || !abs_paths || n == 0)
		return;
	sqlite3_stmt *s = query(l, Q_TRACK_BRIEF);
	if (!s)
		return;
	size_t rl = strlen(l->root);
	bool tx = n > 1 && read_tx_begin(l);
	for (size_t i = 0; i < n; i++) {
		const char *p = abs_paths[i];
		if (!p || strncmp(p, l->root, rl) != 0 || p[rl] != '/')
			continue;
		sqlite3_bind_text(s, 1, p + rl + 1, -1, SQLITE_STATIC);
		if (sqlite3_step(s) == SQLITE_ROW) {
			col_text(s, 0, out[i].title, sizeof out[i].title);
			col_text(s, 1, out[i].artist, sizeof out[i].artist);
			out[i].duration_ms = (uint64_t)sqlite3_column_int64(s, 2);
			col_text(s, 3, out[i].cover, sizeof out[i].cover);
			out[i].color = (uint32_t)sqlite3_column_int64(s, 4);
			found[i] = true;
		}
		done(s);
	}
	if (tx)
		read_tx_end(l);
}

size_t library_lookup_paths_until(library_t *l, const char *const *abs_paths, size_t n, bool music, uint64_t *durations,
                                  bool *found, int64_t deadline_ms) {
	if (!found || !n) return 0;
	int which = music ? Q_HAS_MUSIC_PATH : durations ? Q_TRACK_DURATION : Q_HAS_PATH;
	sqlite3_stmt *s = l && abs_paths ? query(l, which) : NULL;
	if (!s) {
		memset(found, 0, n * sizeof *found);
		if (durations) memset(durations, 0, n * sizeof *durations);
		return n;
	}
	size_t rl = strlen(l->root), i = 0;
	bool tx = n > 1 && read_tx_begin(l);
	for (; i < n; i++) {
		if (deadline_ms && i) {
			struct timespec ts;
			clock_gettime(CLOCK_MONOTONIC, &ts);
			if ((int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000 >= deadline_ms) break;
		}
		found[i] = false;
		if (durations) durations[i] = 0;
		const char *p = abs_paths[i];
		if (!p || strncmp(p, l->root, rl) != 0 || p[rl] != '/') continue;
		sqlite3_bind_text(s, 1, p + rl + 1, -1, SQLITE_STATIC);
		found[i] = sqlite3_step(s) == SQLITE_ROW;
		if (durations && found[i]) durations[i] = (uint64_t)sqlite3_column_int64(s, 0);
		done(s);
	}
	if (tx) read_tx_end(l);
	return i;
}

void library_tracks_durations(library_t *l, const char *const *abs_paths, size_t n, uint64_t *durations, bool *found) {
	if (durations) library_lookup_paths_until(l, abs_paths, n, false, durations, found, 0);
}

void library_has_paths(library_t *l, const char *const *abs_paths, size_t n, bool music, bool *found) {
	library_lookup_paths_until(l, abs_paths, n, music, NULL, found, 0);
}

bool library_track_place(library_t *l, const char *abs_path, int64_t *album_id, int64_t *artist_id, char *artist, size_t cap) {
	if (!l || !abs_path)
		return false;
	size_t rl = strlen(l->root);
	if (strncmp(abs_path, l->root, rl) != 0 || abs_path[rl] != '/')
		return false;
	sqlite3_stmt *s = query(l, Q_TRACK_PLACE);
	if (!s)
		return false;
	sqlite3_bind_text(s, 1, abs_path + rl + 1, -1, SQLITE_STATIC);
	bool found = sqlite3_step(s) == SQLITE_ROW;
	if (found) {
		*album_id = sqlite3_column_int64(s, 0);
		*artist_id = sqlite3_column_int64(s, 1);
		col_text(s, 2, artist, cap);
	}
	done(s);
	return found;
}

void library_counts(library_t *l, lib_counts_t *out) {
	if (!out)
		return;
	memset(out, 0, sizeof *out);
	sqlite3_stmt *s = query(l, summary_fresh(l) ? Q_COUNTS_STORED : Q_COUNTS);
	if (!s)
		return;
	if (sqlite3_step(s) == SQLITE_ROW) {
		out->albums = (size_t)sqlite3_column_int64(s, 0);
		out->artists = (size_t)sqlite3_column_int64(s, 1);
		out->tracks = (size_t)sqlite3_column_int64(s, 2);
		out->books = (size_t)sqlite3_column_int64(s, 3);
	} else {
		log_db(l->db, "counts");
	}
	done(s);
}

void library_music_counts(library_t *l, size_t *albums, size_t *tracks) {
	if (albums)
		*albums = 0;
	if (tracks)
		*tracks = 0;
	sqlite3_stmt *s = query(l, Q_MUSIC_COUNTS);
	if (!s)
		return;
	if (sqlite3_step(s) == SQLITE_ROW) {
		if (albums)
			*albums = (size_t)sqlite3_column_int64(s, 0);
		if (tracks)
			*tracks = (size_t)sqlite3_column_int64(s, 1);
	} else {
		log_db(l->db, "music counts");
	}
	done(s);
}

static void read_book(sqlite3_stmt *s, lib_book_t *b) {
	memset(b, 0, sizeof *b);
	b->album_id = sqlite3_column_int64(s, 0);
	/* The key byte for byte: it is looked up by path. */
	const char *key = (const char *)sqlite3_column_text(s, 1);
	size_t n = key ? (size_t)sqlite3_column_bytes(s, 1) : 0;
	if (n >= sizeof b->key)
		n = 0; /* cannot be: the scan refuses paths that do not fit lib_track_t.path */
	if (n)
		memcpy(b->key, key, n);
	col_text(s, 2, b->title, sizeof b->title);
	col_text(s, 3, b->author, sizeof b->author);
	col_text(s, 4, b->cover, sizeof b->cover);
	b->files = sqlite3_column_int(s, 5);
	b->duration_ms = (uint64_t)sqlite3_column_int64(s, 6);
	col_text(s, 7, b->series, sizeof b->series);
	col_text(s, 8, b->series_part, sizeof b->series_part);
	col_key(s, 9, b->series_key, sizeof b->series_key);
	col_key(s, 10, b->author_key, sizeof b->author_key);
}

size_t library_book_count(library_t *l) {
	return count_of(l, Q_BOOK_COUNT, 0);
}

/* A page of books from a query of the books' shape (?1 = key when not NULL, ?2 = limit, ?3 = offset). */
static size_t book_page_of(library_t *l, int which, const char *key, size_t offset, size_t limit, lib_book_t *out) {
	if (!out || limit == 0)
		return 0;
	sqlite3_stmt *s = query(l, which);
	if (!s)
		return 0;
	if (key)
		sqlite3_bind_text(s, 1, key, -1, SQLITE_TRANSIENT);
	sqlite3_bind_int64(s, 2, i64(limit));
	sqlite3_bind_int64(s, 3, i64(offset));
	size_t n = 0;
	while (n < limit && sqlite3_step(s) == SQLITE_ROW)
		read_book(s, &out[n++]);
	done(s);
	return n;
}

static size_t book_page(library_t *l, int which, size_t offset, size_t limit, lib_book_t *out) {
	return book_page_of(l, which, NULL, offset, limit, out);
}

size_t library_books(library_t *l, size_t offset, size_t limit, lib_book_t *out) {
	return book_page(l, Q_BOOKS, offset, limit, out);
}

/* Unattached, the shelves' queries (which name user.books) are never prepared: every book is unfinished and none begun. */
size_t library_books_count_of(library_t *l, lib_book_show_t show) {
	if (!l || !l->user_attached)
		return show == LIB_BOOKS_BEGUN || show == LIB_BOOKS_FINISHED ? 0 : library_book_count(l);
	sqlite3_stmt *s = query(l, Q_BOOKS_OF_COUNT);
	if (!s)
		return 0;
	sqlite3_bind_int(s, 4, (int)show);
	size_t n = sqlite3_step(s) == SQLITE_ROW ? (size_t)sqlite3_column_int64(s, 0) : 0;
	done(s);
	return n;
}

size_t library_books_of(library_t *l, lib_book_sort_t sort, lib_book_show_t show, size_t offset, size_t limit,
								lib_book_t *out) {
	if (!l || !l->user_attached)
		return show == LIB_BOOKS_BEGUN || show == LIB_BOOKS_FINISHED ? 0 : book_page(l, Q_BOOKS, offset, limit, out);
	sqlite3_stmt *s = query(l, Q_BOOKS_OF);
	if (!s)
		return 0;
	sqlite3_bind_int(s, 1, (int)sort);
	sqlite3_bind_int(s, 4, (int)show);
	return book_page(l, Q_BOOKS_OF, offset, limit, out);
}

size_t library_shelf_count(library_t *l, lib_shelf_t shelf) {
	if (shelf == LIB_SHELF_UNFINISHED)
		return library_books_count_of(l, LIB_BOOKS_UNFINISHED);
	return library_finished_since(l, INT64_MIN);
}

size_t library_shelf_books(library_t *l, lib_shelf_t shelf, size_t offset, size_t limit, lib_book_t *out) {
	if (shelf == LIB_SHELF_UNFINISHED)
		return library_books_of(l, LIB_BOOK_SORT_TITLE, LIB_BOOKS_UNFINISHED, offset, limit, out);
	return l && l->user_attached ? book_page(l, Q_SHELF_FINISHED, offset, limit, out) : 0;
}

size_t library_finished_since(library_t *l, int64_t since) {
	return l && l->user_attached ? count_of(l, Q_FINISHED_SINCE, since) : 0;
}

bool library_book_by_key(library_t *l, const char *key, lib_book_t *out) {
	if (!key || !out)
		return false;
	sqlite3_stmt *s = query(l, Q_BOOK_BY_KEY);
	if (!s)
		return false;
	sqlite3_bind_text(s, 1, key, -1, SQLITE_STATIC);
	bool found = sqlite3_step(s) == SQLITE_ROW;
	if (found)
		read_book(s, out);
	done(s);
	return found;
}

size_t library_book_author_count(library_t *l) {
	return single_count(l, query(l, Q_BOOK_AUTHOR_COUNT));
}

size_t library_book_authors(library_t *l, size_t offset, size_t limit, lib_book_author_t *out) {
	if (!out || limit == 0)
		return 0;
	sqlite3_stmt *s = query(l, Q_BOOK_AUTHORS);
	if (!s)
		return 0;
	sqlite3_bind_int64(s, 2, i64(limit));
	sqlite3_bind_int64(s, 3, i64(offset));
	size_t n = 0;
	while (n < limit && sqlite3_step(s) == SQLITE_ROW) {
		lib_book_author_t *a = &out[n++];
		col_key(s, 0, a->key, sizeof a->key);
		col_text(s, 1, a->name, sizeof a->name);
		a->books = (size_t)sqlite3_column_int64(s, 2);
	}
	done(s);
	return n;
}

size_t library_book_series_count(library_t *l) {
	return single_count(l, query(l, Q_BOOK_SERIES_COUNT));
}

size_t library_book_series(library_t *l, size_t offset, size_t limit, lib_book_series_t *out) {
	if (!out || limit == 0)
		return 0;
	sqlite3_stmt *s = query(l, Q_BOOK_SERIES);
	if (!s)
		return 0;
	sqlite3_bind_int64(s, 2, i64(limit));
	sqlite3_bind_int64(s, 3, i64(offset));
	size_t n = 0;
	while (n < limit && sqlite3_step(s) == SQLITE_ROW) {
		lib_book_series_t *r = &out[n++];
		col_key(s, 0, r->key, sizeof r->key);
		col_text(s, 1, r->name, sizeof r->name);
		col_text(s, 2, r->author, sizeof r->author);
		col_text(s, 3, r->cover, sizeof r->cover);
		r->books = (size_t)sqlite3_column_int64(s, 4);
	}
	done(s);
	return n;
}

/* The count of a query by key (?1); 0 for no key: an empty one names no author or series. */
static size_t count_of_key(library_t *l, int which, const char *key) {
	if (!key || !key[0])
		return 0;
	sqlite3_stmt *s = query(l, which);
	if (s)
		sqlite3_bind_text(s, 1, key, -1, SQLITE_TRANSIENT);
	return single_count(l, s);
}

size_t library_book_series_below(library_t *l, const char *key) {
	return count_of_key(l, Q_BOOK_SERIES_BELOW, key);
}

size_t library_author_book_count(library_t *l, const char *author_key) {
	return count_of_key(l, Q_AUTHOR_BOOK_COUNT, author_key);
}

size_t library_author_books(library_t *l, const char *author_key, size_t offset, size_t limit, lib_book_t *out) {
	return author_key && author_key[0] ? book_page_of(l, Q_AUTHOR_BOOKS, author_key, offset, limit, out) : 0;
}

size_t library_series_book_count(library_t *l, const char *series_key) {
	return count_of_key(l, Q_SERIES_BOOK_COUNT, series_key);
}

size_t library_series_books(library_t *l, const char *series_key, size_t offset, size_t limit, lib_book_t *out) {
	return series_key && series_key[0] ? book_page_of(l, Q_SERIES_BOOKS, series_key, offset, limit, out) : 0;
}

static void read_playlist(const library_t *l, sqlite3_stmt *s, lib_playlist_t *p) {
	p->id = sqlite3_column_int64(s, 0);
	const char *rel = (const char *)sqlite3_column_text(s, 1);
	row_path(l, rel ? rel : "", p->path, sizeof p->path);
	col_text(s, 2, p->name, sizeof p->name);
	p->n_covers = 0;
	const char *c = (const char *)sqlite3_column_text(s, 3);
	while (c && *c && p->n_covers < LIB_PLAYLIST_COVERS) {
		const char *colon = strchr(c, ':');
		if (!colon)
			break;
		snprintf(p->covers[p->n_covers].cover, sizeof p->covers[0].cover, "%.*s", (int)(colon - c), c);
		char *end;
		p->covers[p->n_covers++].color = (uint32_t)strtoul(colon + 1, &end, 16);
		c = *end ? end + 1 : end;
	}
}

size_t library_playlist_count(library_t *l) {
	return count_of(l, Q_PLAYLIST_COUNT, 0);
}

size_t library_playlists(library_t *l, size_t offset, size_t limit, lib_playlist_t *out) {
	return library_playlists_sorted(l, LIB_PL_SORT_NAME, offset, limit, out);
}

size_t library_playlists_sorted(library_t *l, lib_playlist_sort_t sort, size_t offset, size_t limit, lib_playlist_t *out) {
	if (!out || limit == 0)
		return 0;
	int which = sort == LIB_PL_SORT_CHANGED						 ? Q_PLAYLISTS_CHANGED
				: sort == LIB_PL_SORT_PLAYED && l && l->user_attached ? Q_PLAYLISTS_PLAYED
																	   : Q_PLAYLISTS;
	sqlite3_stmt *s = query(l, which);
	if (!s)
		return 0;
	sqlite3_bind_int64(s, 2, i64(limit));
	sqlite3_bind_int64(s, 3, i64(offset));
	size_t n = 0;
	while (n < limit && sqlite3_step(s) == SQLITE_ROW)
		read_playlist(l, s, &out[n++]);
	done(s);
	return n;
}

bool library_playlist(library_t *l, int64_t id, lib_playlist_t *out) {
	sqlite3_stmt *s = query(l, Q_PLAYLIST);
	if (!s || !out)
		return false;
	sqlite3_bind_int64(s, 1, id);
	bool found = sqlite3_step(s) == SQLITE_ROW;
	if (found)
		read_playlist(l, s, out);
	done(s);
	return found;
}

bool library_playlist_by_path(library_t *l, const char *rel, lib_playlist_t *out) {
	sqlite3_stmt *s = rel && out ? query(l, Q_PLAYLIST_BY_PATH) : NULL;
	if (!s)
		return false;
	sqlite3_bind_text(s, 1, rel, -1, SQLITE_STATIC);
	bool found = sqlite3_step(s) == SQLITE_ROW;
	if (found)
		read_playlist(l, s, out);
	done(s);
	return found;
}

/* --- search ---------------------------------------------------------------- */

/* The LIKE patterns of a key: starts with it ("k%") and holds it ("%k%"),
 * with % _ \ escaped by \. Each needs 2 * strlen(key) + 3 bytes. */
static void search_patterns(const char *key, char *starts, char *holds) {
	char *a = starts;
	for (const char *p = key; *p; p++) {
		if (*p == '%' || *p == '_' || *p == '\\')
			*a++ = '\\';
		*a++ = *p;
	}
	memcpy(a, "%", 2);
	if (holds) {
		holds[0] = '%';
		memcpy(holds + 1, starts, (size_t)(a - starts) + 2);
	}
}

static bool is_space(char c) {
	return c == ' ' || (c >= '\t' && c <= '\r');
}

/* Runs a search query over the patterns, reading each row with read into
 * out (rows of size bytes, at most cap); false on an error. */
static bool search_run(library_t *l, int which, char pat[3][2 * LIB_SEARCH_MAX_BYTES + 3], void *out, size_t size,
					   size_t cap, size_t *n, void (*read)(const library_t *, sqlite3_stmt *, void *)) {
	*n = 0;
	sqlite3_stmt *s = query(l, which);
	if (!s)
		return false;
	for (int i = 0; i < 3; i++)
		sqlite3_bind_text(s, i + 1, pat[i], -1, SQLITE_STATIC);
	sqlite3_bind_int64(s, 5, i64(cap));
	int rc = SQLITE_DONE;
	while (*n < cap && (rc = sqlite3_step(s)) == SQLITE_ROW)
		read(l, s, (char *)out + (*n)++ * size);
	bool ok = *n == cap || rc == SQLITE_DONE;
	if (!ok && rc != SQLITE_INTERRUPT)
		log_db(l->db, "search");
	done(s);
	return ok;
}

static void search_artist(const library_t *l, sqlite3_stmt *s, void *row) {
	(void)l;
	read_artist(s, row);
}

static void search_album(const library_t *l, sqlite3_stmt *s, void *row) {
	(void)l;
	read_album(s, row);
}

static void search_playlist(const library_t *l, sqlite3_stmt *s, void *row) {
	read_playlist(l, s, row);
}

static void search_track(const library_t *l, sqlite3_stmt *s, void *row) {
	read_track(l, s, row);
}

/* Lexicographical upper bound for prefix range queries (key >= k AND key < hi). False if key is empty or all 0xFF. */
static bool prefix_upper(const char *key, char *hi, size_t cap) {
	size_t len = strlen(key);
	if (len == 0 || len >= cap)
		return false;
	memcpy(hi, key, len + 1);
	for (size_t i = len; i > 0; i--) {
		unsigned char b = (unsigned char)hi[i - 1];
		if (b < 0xFF) {
			hi[i - 1] = (char)(b + 1);
			hi[i] = '\0';
			return true;
		}
	}
	return false;
}

static bool search_artists_fast(library_t *l, const char *folded, const char *sorted,
								char pat[3][2 * LIB_SEARCH_MAX_BYTES + 3], lib_artist_t *out, size_t cap, size_t *n) {
	*n = 0;
	bool fresh = summary_fresh(l);
	char f_hi[LIB_SEARCH_MAX_BYTES + 2];
	if (fresh && strcmp(folded, sorted) == 0 && prefix_upper(folded, f_hi, sizeof f_hi)) {
		sqlite3_stmt *s = query(l, Q_SEARCH_ARTISTS_PREFIX1);
		if (!s)
			return false;
		sqlite3_bind_text(s, 1, folded, -1, SQLITE_STATIC);
		sqlite3_bind_text(s, 2, f_hi, -1, SQLITE_STATIC);
		sqlite3_bind_int64(s, 5, i64(cap));
		int rc = SQLITE_DONE;
		while (*n < cap && (rc = sqlite3_step(s)) == SQLITE_ROW)
			read_artist(s, &out[(*n)++]);
		bool ok = *n == cap || rc == SQLITE_DONE;
		if (!ok && rc != SQLITE_INTERRUPT)
			log_db(l->db, "search artists prefix");
		done(s);
		if (!ok)
			return false;
		if (*n == cap)
			return true;
	}
	return search_run(l, fresh ? Q_SEARCH_ARTISTS_STORED : Q_SEARCH_ARTISTS, pat, out, sizeof out[0], cap, n, search_artist);
}

static bool search_albums_fast(library_t *l, const char *folded, const char *sorted,
							   char pat[3][2 * LIB_SEARCH_MAX_BYTES + 3], lib_album_t *out, size_t cap, size_t *n) {
	*n = 0;
	char f_hi[LIB_SEARCH_MAX_BYTES + 2], s_hi[LIB_SEARCH_MAX_BYTES + 2];
	if (prefix_upper(folded, f_hi, sizeof f_hi) && prefix_upper(sorted, s_hi, sizeof s_hi)) {
		bool same = strcmp(folded, sorted) == 0;
		sqlite3_stmt *s = query(l, same ? Q_SEARCH_ALBUMS_PREFIX1 : Q_SEARCH_ALBUMS_PREFIX2);
		if (!s)
			return false;
		sqlite3_bind_text(s, 1, folded, -1, SQLITE_STATIC);
		sqlite3_bind_text(s, 2, f_hi, -1, SQLITE_STATIC);
		if (!same) {
			sqlite3_bind_text(s, 3, sorted, -1, SQLITE_STATIC);
			sqlite3_bind_text(s, 4, s_hi, -1, SQLITE_STATIC);
		}
		sqlite3_bind_int64(s, 5, i64(cap));
		int rc = SQLITE_DONE;
		while (*n < cap && (rc = sqlite3_step(s)) == SQLITE_ROW)
			read_album(s, &out[(*n)++]);
		bool ok = *n == cap || rc == SQLITE_DONE;
		if (!ok && rc != SQLITE_INTERRUPT)
			log_db(l->db, "search albums prefix");
		done(s);
		if (!ok)
			return false;
		if (*n == cap)
			return true;
	}
	return search_run(l, Q_SEARCH_ALBUMS, pat, out, sizeof out[0], cap, n, search_album);
}

static bool search_tracks_fast(library_t *l, const char *folded, const char *sorted,
							   char pat[3][2 * LIB_SEARCH_MAX_BYTES + 3], lib_track_t *out, size_t cap, size_t *n) {
	*n = 0;
	char f_hi[LIB_SEARCH_MAX_BYTES + 2], s_hi[LIB_SEARCH_MAX_BYTES + 2];
	bool f_ok = prefix_upper(folded, f_hi, sizeof f_hi);
	bool s_ok = prefix_upper(sorted, s_hi, sizeof s_hi);
	if (!f_ok || !s_ok)
		return search_run(l, Q_SEARCH_TRACKS, pat, out, sizeof out[0], cap, n, search_track);

	/* Stage 1: pure B-tree prefix seek on tracks_book_title. If this fills cap, no full scan is needed. */
	bool same = strcmp(folded, sorted) == 0;
	sqlite3_stmt *s = query(l, same ? Q_SEARCH_TRACKS_PREFIX1 : Q_SEARCH_TRACKS_PREFIX2);
	if (!s)
		return false;
	sqlite3_bind_text(s, 1, folded, -1, SQLITE_STATIC);
	sqlite3_bind_text(s, 2, f_hi, -1, SQLITE_STATIC);
	if (!same) {
		sqlite3_bind_text(s, 3, sorted, -1, SQLITE_STATIC);
		sqlite3_bind_text(s, 4, s_hi, -1, SQLITE_STATIC);
	}
	sqlite3_bind_int64(s, 5, i64(cap));
	int rc = SQLITE_DONE;
	while (*n < cap && (rc = sqlite3_step(s)) == SQLITE_ROW)
		read_track(l, s, &out[(*n)++]);
	bool ok = *n == cap || rc == SQLITE_DONE;
	if (!ok && rc != SQLITE_INTERRUPT)
		log_db(l->db, "search prefix");
	done(s);
	if (!ok)
		return false;
	if (*n == cap)
		return true;

	/* Stage 2: covering-index UNION with instr() so non-matching tracks never read the tracks table. */
	*n = 0;
	s = query(l, Q_SEARCH_TRACKS_INDEX);
	if (!s)
		return false;
	sqlite3_bind_text(s, 1, folded, -1, SQLITE_STATIC);
	sqlite3_bind_text(s, 2, sorted, -1, SQLITE_STATIC);
	sqlite3_bind_text(s, 3, f_hi, -1, SQLITE_STATIC);
	sqlite3_bind_text(s, 4, s_hi, -1, SQLITE_STATIC);
	sqlite3_bind_int64(s, 5, i64(cap));
	rc = SQLITE_DONE;
	while (*n < cap && (rc = sqlite3_step(s)) == SQLITE_ROW)
		read_track(l, s, &out[(*n)++]);
	ok = *n == cap || rc == SQLITE_DONE;
	if (!ok && rc != SQLITE_INTERRUPT)
		log_db(l->db, "search index");
	done(s);
	return ok;
}

bool library_search(library_t *l, const char *q, lib_search_t *out) {
	if (!out)
		return false;
	memset(out, 0, sizeof *out);
	if (!l)
		return false;
	/* The first LIB_SEARCH_MAX_BYTES, cut before a continuation byte, then trimmed. */
	const char *p = q ? q : "";
	size_t n = strlen(p);
	if (n > LIB_SEARCH_MAX_BYTES) {
		n = LIB_SEARCH_MAX_BYTES;
		while (n > 0 && ((unsigned char)p[n] & 0xC0) == 0x80)
			n--;
	}
	while (n > 0 && is_space(*p)) {
		p++;
		n--;
	}
	while (n > 0 && is_space(p[n - 1]))
		n--;
	if (n == 0)
		return true;
	char text[LIB_SEARCH_MAX_BYTES + 1], folded[LIB_SEARCH_MAX_BYTES + 1], sorted[LIB_SEARCH_MAX_BYTES + 1];
	memcpy(text, p, n);
	text[n] = '\0';
	/* Folding never lengthens a string, so both keys fit. The sort key of
	 * punctuation alone is empty ("\xff"): the folded text stands in for it. */
	lib_foldkey(text, folded, sizeof folded);
	lib_sortkey(text, lib_strip_articles(), sorted, sizeof sorted);
	if (strcmp(sorted, "\xff") == 0)
		memcpy(sorted, folded, sizeof sorted);
	char pat[3][2 * LIB_SEARCH_MAX_BYTES + 3];
	search_patterns(folded, pat[0], pat[1]);
	search_patterns(sorted, pat[2], NULL);
	bool ok = search_artists_fast(l, folded, sorted, pat, out->artists, sizeof out->artists / sizeof out->artists[0], &out->n_artists) &&
			  search_albums_fast(l, folded, sorted, pat, out->albums, sizeof out->albums / sizeof out->albums[0], &out->n_albums) &&
			  search_run(l, Q_SEARCH_PLAYLISTS, pat, out->playlists, sizeof out->playlists[0], sizeof out->playlists / sizeof out->playlists[0],
						 &out->n_playlists, search_playlist) &&
			  search_tracks_fast(l, folded, sorted, pat, out->tracks, sizeof out->tracks / sizeof out->tracks[0], &out->n_tracks);
	if (!ok)
		memset(out, 0, sizeof *out);
	return ok;
}

bool library_rel(library_t *l, const char *abs, char *rel, size_t cap) {
	if (!l || !abs || !rel || cap == 0)
		return false;
	size_t rl = strlen(l->root);
	if (strncmp(abs, l->root, rl) != 0 || abs[rl] != '/' || !abs[rl + 1])
		return false;
	size_t n = strlen(abs + rl + 1);
	if (n >= cap)
		return false;
	memcpy(rel, abs + rl + 1, n + 1);
	return true;
}

/* --- opening --------------------------------------------------------------- */

/* Creates every directory above the file at path. */
static bool make_parent_dirs(const char *path) {
	char *p = strdup(path);
	if (!p)
		return false;
	bool ok = true;
	for (char *c = p + 1; *c && ok; c++) {
		if (*c != '/')
			continue;
		*c = '\0';
		if (mkdir(p, 0755) != 0 && errno != EEXIST)
			ok = false;
		*c = '/';
	}
	free(p);
	return ok;
}

/* Deletes the database with its -wal and -shm files. */
static bool remove_db(const char *db_path) {
	static const char *const suffixes[] = {"", "-wal", "-shm"};
	bool ok = true;
	for (size_t i = 0; i < 3; i++) {
		char *p = malloc(strlen(db_path) + 5);
		if (!p)
			return false;
		sprintf(p, "%s%s", db_path, suffixes[i]);
		if (unlink(p) != 0 && errno != ENOENT) {
			fprintf(stderr, "library: cannot delete %s: %s\n", p, strerror(errno));
			ok = false;
		}
		free(p);
	}
	return ok;
}

/* "<db_path>.old": the database a rebuild set aside (set_aside), read by the next full scan for each track's added. */
static char *old_path_of(const char *db_path) {
	char *p = malloc(strlen(db_path) + sizeof ".old");
	if (p)
		sprintf(p, "%s.old", db_path);
	return p;
}

/* Before a rebuild: the database, its -wal first, then the file, to <db_path>.old, so that the scan that fills the
 * new one keeps each track's added (Recently added). One set aside earlier is still there only when no full scan has
 * finished since (it goes at the end of one): it holds the older added, and the database now is what that unfinished
 * rebuild had filled, so it stays and the database is removed. Else, or when the rename fails, removed as before.
 * False when it could not be removed either. */
static bool set_aside(const char *db_path) {
	char *old = old_path_of(db_path);
	struct stat st;
	if (old && stat(old, &st) == 0) {
		fprintf(stderr, "library: %s kept from an unfinished rebuild; %s goes\n", old, db_path);
		free(old);
		return remove_db(db_path);
	}
	bool kept = old && remove_db(old); /* its -wal and -shm, left without it */
	static const char *const suffixes[] = {"-wal", "-shm", ""};
	for (size_t i = 0; kept && i < 3; i++) {
		char *from = malloc(strlen(db_path) + 5), *to = malloc(strlen(old) + 5);
		if (from && to) {
			sprintf(from, "%s%s", db_path, suffixes[i]);
			sprintf(to, "%s%s", old, suffixes[i]);
			kept = rename(from, to) == 0 || errno == ENOENT;
		} else {
			kept = false;
		}
		free(from);
		free(to);
	}
	if (kept)
		fprintf(stderr, "library: %s set aside as %s until it is built again\n", db_path, old);
	else if (old)
		remove_db(old);
	free(old);
	return remove_db(db_path); /* what is left of it (nothing, once set aside) */
}

/* Runs a statement giving one integer. */
static int int_query(sqlite3 *db, const char *sql, int64_t *v) {
	sqlite3_stmt *s = NULL;
	int rc = sqlite3_prepare_v2(db, sql, -1, &s, NULL);
	if (rc == SQLITE_OK) {
		rc = sqlite3_step(s);
		if (rc == SQLITE_ROW) {
			*v = sqlite3_column_int64(s, 0);
			rc = SQLITE_OK;
		} else if (rc == SQLITE_DONE) {
			rc = SQLITE_ERROR;
		}
	}
	sqlite3_finalize(s);
	return rc;
}

/* Sets the pragmas every connection has; the journal mode SQLite settled on
 * goes to mode. */
static void set_pragmas(sqlite3 *db, int busy_ms, char *mode, size_t cap) {
	sqlite3_busy_timeout(db, busy_ms);
	/* 1 MiB page cache keeps large-library B-tree interior pages and hot index leaves warm. */
	sqlite3_exec(db, "PRAGMA cache_size = -1024; PRAGMA journal_size_limit = 4194304", NULL, NULL, NULL);
	sqlite3_stmt *s = NULL;
	if (cap)
		mode[0] = '\0';
	if (sqlite3_prepare_v2(db, "PRAGMA journal_mode = WAL", -1, &s, NULL) == SQLITE_OK && sqlite3_step(s) == SQLITE_ROW &&
		cap) {
		const char *m = (const char *)sqlite3_column_text(s, 0);
		snprintf(mode, cap, "%s", m ? m : "");
	}
	sqlite3_finalize(s);
}

/* DB_V2 through DB_V11: a version to migrate. */
typedef enum { DB_OK, DB_FRESH, DB_V2, DB_V3, DB_V4, DB_V5, DB_V6, DB_V7, DB_V8, DB_V9, DB_V10, DB_V11, DB_BAD, DB_FAIL } db_state_t;

/* Damage, as opposed to a database we cannot get at just now. */
static bool damaged(int rc) {
	rc &= 0xff;
	return rc == SQLITE_ERROR || rc == SQLITE_CORRUPT || rc == SQLITE_NOTADB || rc == SQLITE_SCHEMA;
}

static db_state_t check_db(sqlite3 *db) {
	int64_t version = 0, n = 0;
	int rc = int_query(db, "PRAGMA user_version", &version);
	if (rc != SQLITE_OK)
		return damaged(rc) ? DB_BAD : DB_FAIL;
	if (version == 0) {
		rc = int_query(db, "SELECT count(*) FROM sqlite_schema", &n);
		if (rc != SQLITE_OK)
			return damaged(rc) ? DB_BAD : DB_FAIL;
		return n == 0 ? DB_FRESH : DB_BAD;
	}
	if (version < 2 || version > 12)
		return DB_BAD;
	rc = int_query(db, "SELECT count(*) FROM (SELECT 1 FROM tracks LIMIT 1)", &n);
	if (rc != SQLITE_OK)
		return damaged(rc) ? DB_BAD : DB_FAIL;
	return version == 2    ? DB_V2
		   : version == 3  ? DB_V3
		   : version == 4  ? DB_V4
		   : version == 5  ? DB_V5
		   : version == 6  ? DB_V6
		   : version == 7  ? DB_V7
		   : version == 8  ? DB_V8
		   : version == 9  ? DB_V9
		   : version == 10 ? DB_V10
		   : version == 11 ? DB_V11
						   : DB_OK;
}

/* r1_key(text): its sort key, articles kept (for the migration's genres). */
static void r1_key(sqlite3_context *ctx, int argc, sqlite3_value **argv) {
	(void)argc;
	const char *t = (const char *)sqlite3_value_text(argv[0]);
	char key[KEY_CAP];
	lib_sortkey(t ? t : "", false, key, sizeof key);
	sqlite3_result_text(ctx, key, -1, SQLITE_TRANSIENT);
}

/* The setup connection's pragmas, logging a journal other than WAL. */
static void pragmas(sqlite3 *db, char *journal, size_t jcap) {
	set_pragmas(db, 2000, journal, jcap);
	if (strcmp(journal, "wal") != 0)
		fprintf(stderr, "library: journal %s\n", journal[0] ? journal : "unknown");
}

/* Makes the schema of a new database (DB_FRESH) or migrates versions 2-11
 * to 12 in one transaction: DB_OK when done;
 * DB_BAD (logged) when the migration finds the database damaged; else DB_FAIL
 * with a message in err. */
static db_state_t setup_schema(sqlite3 *db, const char *db_path, db_state_t state, char *err, size_t errlen) {
	if (sqlite3_create_function_v2(db, "r1_key", 1, SQLITE_UTF8 | SQLITE_DETERMINISTIC, NULL, r1_key, NULL, NULL,
								   NULL) != SQLITE_OK) {
		set_err(err, errlen, "cannot set up %s: %s", db_path, sqlite3_errmsg(db));
		return DB_FAIL;
	}
	/* what to run, and the version it migrates from, for each state */
	const char *sql = create_sql;
	int from = 0;
	if (state == DB_V2) {
		sql = migrate2_sql;
		from = 2;
	} else if (state == DB_V3) {
		sql = migrate3_sql;
		from = 3;
	} else if (state == DB_V4) {
		sql = migrate4_sql;
		from = 4;
	} else if (state == DB_V5) {
		sql = migrate5_sql;
		from = 5;
	} else if (state == DB_V6) {
		sql = migrate6_sql;
		from = 6;
	} else if (state == DB_V7) {
		sql = migrate7_sql;
		from = 7;
	} else if (state == DB_V8) {
		sql = migrate8_sql;
		from = 8;
	} else if (state == DB_V9) {
		sql = migrate9_sql;
		from = 9;
	} else if (state == DB_V10) {
		sql = migrate10_sql;
		from = 10;
	} else if (state == DB_V11) {
		sql = migrate11_sql;
		from = 11;
	}
	int rc = sqlite3_exec(db, sql, NULL, NULL, NULL);
	if (rc == SQLITE_OK) {
		if (from)
			fprintf(stderr, "library: %s migrated from version %d to 12\n", db_path, from);
		return DB_OK;
	}
	bool bad = state != DB_FRESH && damaged(rc);
	if (bad)
		fprintf(stderr, "library: cannot migrate %s: %s\n", db_path, sqlite3_errmsg(db));
	else
		set_err(err, errlen, "cannot %s %s: %s", state == DB_FRESH ? "create the schema in" : "migrate", db_path,
				sqlite3_errmsg(db));
	sqlite3_exec(db, "ROLLBACK", NULL, NULL, NULL);
	return bad ? DB_BAD : DB_FAIL;
}

/* The read-write connection that makes the schema, closed by the caller
 * once the UI connection is open; NULL on failure. */
static sqlite3 *open_setup(const char *db_path, char *journal, size_t jcap, char *err, size_t errlen) {
	for (int attempt = 0;; attempt++) {
		sqlite3 *db = NULL;
		int rc = sqlite3_open_v2(db_path, &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, NULL);
		if (rc != SQLITE_OK) {
			set_err(err, errlen, "cannot open %s: %s", db_path, db ? sqlite3_errmsg(db) : sqlite3_errstr(rc));
			sqlite3_close(db);
			return NULL;
		}
		sqlite3_busy_timeout(db, 2000);
		db_state_t state = check_db(db);
		bool setup = state == DB_FRESH || state == DB_V2 || state == DB_V3 || state == DB_V4 || state == DB_V5 ||
					 state == DB_V6 || state == DB_V7 || state == DB_V8 || state == DB_V9 || state == DB_V10 ||
					 state == DB_V11;
		if (state == DB_OK || setup)
			pragmas(db, journal, jcap);
		/* Damage the migration finds rebuilds, as check_db's does. */
		if (setup)
			state = setup_schema(db, db_path, state, err, errlen);
		if (state == DB_OK) {
			/* Without it (a full card) the songs show their albums' covers: need_song_covers. */
			if (sqlite3_exec(db, SONG_COVERS_TABLE("main"), NULL, NULL, NULL) != SQLITE_OK)
				log_db(db, "song covers");
			return db;
		}
		if (state == DB_BAD && attempt == 0) {
			fprintf(stderr, "library: %s is damaged or of another version; building it again\n", db_path);
			sqlite3_close(db);
			if (!set_aside(db_path)) {
				set_err(err, errlen, "cannot delete %s", db_path);
				return NULL;
			}
			continue;
		}
		if (state == DB_BAD || !setup)
			set_err(err, errlen, "cannot read %s: %s", db_path, sqlite3_errmsg(db));
		sqlite3_close(db);
		return NULL;
	}
}

/* A connection whose library has no song_covers (it could not be made: the card is full) gets an empty one of its own,
 * so that the queries that look in it still run. (main's is asked for: the scan's writer may have another library's
 * attached, one set aside for a rebuild.) */
static void need_song_covers(sqlite3 *db) {
	sqlite3_stmt *s = NULL;
	if (sqlite3_prepare_v2(db, "SELECT 1 FROM main.song_covers", -1, &s, NULL) != SQLITE_OK)
		sqlite3_exec(db, SONG_COVERS_TABLE("temp"), NULL, NULL, NULL);
	sqlite3_finalize(s);
}

library_t *library_open(const char *root, const char *db_path, char *err, size_t errlen) {
	set_err(err, errlen, "%s", "");
	if (!root || !db_path) {
		set_err(err, errlen, "no root or database path");
		return NULL;
	}
	library_t *l = calloc(1, sizeof *l);
	char *marker = malloc(strlen(db_path) + sizeof ".rebuild");
	const char *slash = strrchr(db_path, '/');
	size_t dir_len = slash ? (size_t)(slash - db_path) + 1 : 0;
	if (!l || !marker || !(l->root = strdup(root)) || !(l->db_path = strdup(db_path)) ||
		!(l->covers_dir = malloc(dir_len + sizeof "covers"))) {
		set_err(err, errlen, "out of memory");
		goto fail;
	}
	memcpy(l->covers_dir, db_path, dir_len);
	memcpy(l->covers_dir + dir_len, "covers", sizeof "covers");
	size_t rl = strlen(l->root);
	while (rl > 0 && l->root[rl - 1] == '/')
		l->root[--rl] = '\0';
	sprintf(marker, "%s.rebuild", db_path);

	if (!make_parent_dirs(db_path)) {
		set_err(err, errlen, "cannot create the directory of %s: %s", db_path, strerror(errno));
		goto fail;
	}
	bool rebuild = access(marker, F_OK) == 0;
	if (rebuild) {
		fprintf(stderr, "library: %s asks for a rebuild\n", marker);
		if (!set_aside(db_path)) {
			set_err(err, errlen, "cannot delete %s", db_path);
			goto fail;
		}
	}
	sqlite3 *setup = open_setup(db_path, l->journal, sizeof l->journal, err, errlen);
	if (!setup)
		goto fail;
	if (rebuild)
		unlink(marker);

	/* Opened before the setup connection closes, so the -wal and -shm files
	 * stay. */
	int rc = sqlite3_open_v2(db_path, &l->db, SQLITE_OPEN_READONLY, NULL);
	if (rc != SQLITE_OK) {
		set_err(err, errlen, "cannot open %s to read: %s", db_path,
				l->db ? sqlite3_errmsg(l->db) : sqlite3_errstr(rc));
		sqlite3_close(setup);
		goto fail;
	}
	set_pragmas(l->db, 200, NULL, 0);
	need_song_covers(l->db);
	sqlite3_close(setup);
	if (!(l->scanner = lib_scanner_create(l))) {
		set_err(err, errlen, "cannot create the scanner's event queue");
		goto fail;
	}
	free(marker);
	return l;

fail:
	free(marker);
	library_close(l);
	return NULL;
}

library_t *library_reader(library_t *l) {
	library_t *r = l ? calloc(1, sizeof *r) : NULL;
	if (!r)
		return NULL;
	if (!(r->root = strdup(l->root)) || !(r->db_path = strdup(l->db_path)) || !(r->covers_dir = strdup(l->covers_dir)) ||
		sqlite3_open_v2(l->db_path, &r->db, SQLITE_OPEN_READONLY, NULL) != SQLITE_OK) {
		library_close(r);
		return NULL;
	}
	set_pragmas(r->db, 200, NULL, 0);
	need_song_covers(r->db);
	return r;
}

void library_interrupt(library_t *l) {
	if (l && l->db)
		sqlite3_interrupt(l->db);
}

void library_close(library_t *l) {
	if (!l)
		return;
	lib_scanner_destroy(l->scanner);
	for (size_t i = 0; i < l->npending; i++)
		free(l->pending[i].path);
	free(l->pending);
	for (int i = 0; i < Q_COUNT; i++)
		sqlite3_finalize(l->q[i]);
	for (int i = 0; i < AQ_COUNT; i++)
		sqlite3_finalize(l->aq[i]);
	for (int i = 0; i < TQ_COUNT; i++)
		sqlite3_finalize(l->tq[i]);
	for (int i = 0; i < RQ_COUNT; i++)
		sqlite3_finalize(l->arq[i]);
	for (int i = 0; i < GM_COUNT; i++)
		group_marks_clear(&l->marks[i]);
	for (int i = 0; i < 2; i++)
		album_marks_clear(&l->amarks[i]);
	dyn_marks_clear(&l->dyn_marks);
	sqlite3_close(l->db);
	free(l->root);
	free(l->db_path);
	free(l->covers_dir);
	free(l);
}

const char *library_journal_mode(library_t *l) {
	return l ? l->journal : "";
}

bool library_checkpoint(library_t *l) {
	if (!l)
		return false;
	sqlite3 *db = NULL;
	const char *step = "open for a checkpoint";
	bool ok = sqlite3_open_v2(l->db_path, &db, SQLITE_OPEN_READWRITE, NULL) == SQLITE_OK;
	/* A new connection opens the WAL at its first read; until then a
	 * checkpoint does nothing (and says SQLITE_OK). */
	if (ok) {
		step = "read for a checkpoint";
		ok = sqlite3_exec(db, "SELECT count(*) FROM sqlite_master", NULL, NULL, NULL) == SQLITE_OK;
	}
	if (ok) {
		step = "checkpoint";
		ok = sqlite3_wal_checkpoint_v2(db, NULL, SQLITE_CHECKPOINT_TRUNCATE, NULL, NULL) == SQLITE_OK;
	}
	if (!ok)
		log_db(db, step);
	sqlite3_close(db);
	return ok;
}

const char *library_covers_dir(library_t *l) {
	return l ? l->covers_dir : "";
}

lib_scanner_t *library_scanner(library_t *l) {
	return l ? l->scanner : NULL;
}

const char *library_root(library_t *l) {
	return l->root;
}

const char *library_db_path(library_t *l) {
	return l->db_path;
}

/* --- the writer ------------------------------------------------------------ */

enum {
	W_CHECK,
	W_SUMMARY_STALE,
	W_GENRES_FILL,
	W_CHECKED,
	W_SEEN_ALL,
	W_SEEN_UNDER,
	W_ARTIST,
	W_ALBUM,
	W_OLD_ALBUM,
	W_TRACK,
	W_AGGREGATE,
	W_ARTIST_NAME,
	W_ALBUM_SET,
	W_UNSEEN_ALBUMS,
	W_DELETE_UNSEEN,
	W_DELETE_ALBUMS,
	W_DELETE_ARTISTS,
	W_HAS,
	W_MAX_SEEN,
	W_NEXT_ALBUM,
	W_SET_COVER,
	W_RETRY_REFUSED,
	W_RETRY_REFUSED_SONGS,
	W_SONG_IMAGES,
	W_SONG_IMAGE,
	W_SET_SONG_COVER,
	W_DROP_SONG_COVER,
	W_DROP_STALE_SONG_COVERS,
	W_DROP_LOST_SONG_COVERS,
	W_DROP_ALBUM_SONG_COVERS,
	W_SONG_COVER,
	W_FOLDER_SHARED,
	W_SET_COVER_GEN,
	W_COVER_KEYS,
	W_ALBUM_COUNT,
	W_FOLDER_TAGGED,
	W_FOLDER_UNTAGGED,
	W_TRACK_JOIN,
	W_PLAYLIST,
	W_PLAYLIST_NEXT,
	W_PLAYLIST_TRACK,
	W_PLAYLIST_COVERS,
	W_PLAYLISTS_SEEN_ALL,
	W_PLAYLISTS_SEEN_UNDER,
	W_DELETE_UNSEEN_PLAYLISTS,
	W_COUNT
};

static const char *const writer_sql[W_COUNT] = {
	/* A track found unchanged is not written: it goes into temp.checked
	 * (the writer's own, in memory) as seen in the scan. A track is seen in
	 * scan s when its row's seen is s (put, mark_seen_under) or it is in
	 * temp.checked for s. */
	[W_SUMMARY_STALE] = "SELECT value FROM meta WHERE name = 'summary_stale'",
	[W_GENRES_FILL] = "INSERT INTO genres(genre_key, name, albums)"
					  " SELECT g.k, g.n, (SELECT count(DISTINCT album_id) FROM " GENRE_TRACKS " WHERE genre_key = g.k AND is_book = 0)"
					  " FROM (SELECT genre_key k, (" GENRE_NAME("t.genre_key") ") n " GENRE_KEYS " GROUP BY genre_key) g",
	[W_CHECK] = "SELECT id FROM tracks WHERE path = ?1 AND mtime = ?2 AND size = ?3",
	[W_CHECKED] = "INSERT OR REPLACE INTO temp.checked(id, scan) VALUES(?1, ?2)",
	[W_SEEN_ALL] = "UPDATE tracks SET seen = ?1",
	/* Every path starting "<dir>/": from "<dir>/" up to "<dir>0" ('/' + 1). */
	[W_SEEN_UNDER] = "UPDATE tracks SET seen = ?1 WHERE path >= ?2 AND path < ?3",
	[W_ARTIST] = "INSERT INTO artists(name, name_key) VALUES(?1, ?2)"
				 " ON CONFLICT(name) DO UPDATE SET name_key = excluded.name_key RETURNING id",
	[W_ALBUM] = "INSERT INTO albums(identity, title, title_key) VALUES(?1, ?2, ?3)"
				" ON CONFLICT(identity) DO UPDATE SET title = excluded.title, title_key = excluded.title_key"
				" RETURNING id",
	[W_OLD_ALBUM] = "SELECT album_id FROM tracks WHERE path = ?1",
	[W_TRACK] = "INSERT INTO tracks(path, folder, mtime, size, title, artist, album_artist, album, genre, disc, number,"
				" year, duration_ms, rate, bits, channels, codec, kbps, is_book, cover_offset, cover_length, cover_mime,"
				" title_key, album_id, artist_id, seen, genre_key, added,"
				" rg_track_gain, rg_track_peak, rg_album_gain, rg_album_peak, series, series_part, series_key, author_key,"
				" series_num) VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13, ?14, ?15, ?16, ?17, ?18, ?19,"
				" ?20, ?21, ?22, ?23, ?24, ?25, ?26, ?27, ?28, ?29, ?30, ?31, ?32, ?33, ?34, ?35, ?36, ?37)"
				" ON CONFLICT(path) DO UPDATE SET"
				" folder = excluded.folder, mtime = excluded.mtime, size = excluded.size, title = excluded.title,"
				" artist = excluded.artist, album_artist = excluded.album_artist, album = excluded.album,"
				" genre = excluded.genre, disc = excluded.disc, number = excluded.number, year = excluded.year,"
				" duration_ms = excluded.duration_ms, rate = excluded.rate, bits = excluded.bits,"
				" channels = excluded.channels, codec = excluded.codec, kbps = excluded.kbps,"
				" is_book = excluded.is_book, cover_offset = excluded.cover_offset,"
				" cover_length = excluded.cover_length, cover_mime = excluded.cover_mime,"
				" title_key = excluded.title_key, album_id = excluded.album_id, artist_id = excluded.artist_id,"
				" seen = excluded.seen, genre_key = excluded.genre_key,"
				" rg_track_gain = excluded.rg_track_gain, rg_track_peak = excluded.rg_track_peak,"
				" rg_album_gain = excluded.rg_album_gain, rg_album_peak = excluded.rg_album_peak,"
				" series = excluded.series, series_part = excluded.series_part, series_key = excluded.series_key,"
				" author_key = excluded.author_key, series_num = excluded.series_num",
	[W_AGGREGATE] = "SELECT count(*), coalesce(sum(duration_ms), 0), coalesce(min(CASE WHEN year > 0 THEN year END), 0),"
					" count(DISTINCT artist_id), min(artist_id), count(DISTINCT codec), min(codec),"
					" count(DISTINCT bits), min(bits), count(DISTINCT rate), min(rate), coalesce(avg(kbps), 0),"
					" coalesce(max(added), 0) FROM tracks WHERE album_id = ?1 AND is_book = 0",
	[W_ARTIST_NAME] = "SELECT name, name_key FROM artists WHERE id = ?1",
	[W_ALBUM_SET] = "UPDATE albums SET artist = ?2, artist_key = ?3, artist_id = ?4, year = ?5, tracks = ?6,"
					" duration_ms = ?7, format = ?8, added = ?9 WHERE id = ?1",
	[W_UNSEEN_ALBUMS] = "SELECT DISTINCT album_id FROM tracks WHERE seen <> ?1 AND id NOT IN"
						" (SELECT id FROM temp.checked WHERE scan = ?1)",
	[W_DELETE_UNSEEN] = "DELETE FROM tracks WHERE seen <> ?1 AND id NOT IN (SELECT id FROM temp.checked WHERE scan = ?1)",
	[W_DELETE_ALBUMS] = "DELETE FROM albums WHERE NOT EXISTS (SELECT 1 FROM tracks WHERE album_id = albums.id)",
	[W_DELETE_ARTISTS] = "DELETE FROM artists WHERE NOT EXISTS (SELECT 1 FROM tracks WHERE artist_id = artists.id)",
	[W_HAS] = "SELECT 1 FROM tracks WHERE path = ?1",
	[W_MAX_SEEN] = "SELECT max(coalesce((SELECT max(seen) FROM tracks), 0),"
				   " coalesce((SELECT max(scan) FROM temp.checked), 0), coalesce((SELECT max(seen) FROM playlists), 0))",
	/* The cover's track: the first non-book track with an embedded cover,
	 * else the first; an album of books alone uses its book tracks. */
	[W_NEXT_ALBUM] = "SELECT a.id, a.title, a.cover_src, a.cover_state, t.path, t.mtime, t.size, t.cover_offset,"
					 " t.cover_length, a.artist, t.is_book FROM albums a LEFT JOIN tracks t ON t.id = (SELECT id FROM tracks WHERE"
					 " album_id = a.id AND (is_book = 0 OR NOT EXISTS (SELECT 1 FROM tracks WHERE album_id = a.id AND is_book = 0))"
					 " ORDER BY cover_length = 0, disc, number, path LIMIT 1)"
					 " WHERE a.id > ?1 ORDER BY a.id LIMIT 1",
	[W_SET_COVER] = "UPDATE albums SET cover_src = ?2, cover_state = ?3, color = ?4 WHERE id = ?1",
	[W_RETRY_REFUSED] = "UPDATE albums SET cover_state = 0 WHERE cover_state = 3"
						" AND coalesce((SELECT value FROM meta WHERE name = 'cover_gen'), 0) < ?1",
	[W_RETRY_REFUSED_SONGS] = "UPDATE song_covers SET cover_state = 0 WHERE cover_state = 3"
							  " AND coalesce((SELECT value FROM meta WHERE name = 'cover_gen'), 0) < ?1",
	/* The images embedded in the album's (?1) music, one row a size, each with the first track that has it. In one read:
	 * an album of loose files may hold thousands. */
	[W_SONG_IMAGES] = "SELECT i.id, i.cover_length, coalesce(sc.cover_src, ''), coalesce(sc.cover_state, 0) FROM"
					  " (SELECT id, cover_length, row_number() OVER (PARTITION BY cover_length ORDER BY disc, number, path) n"
					  " FROM tracks WHERE album_id = ?1 AND is_book = 0 AND cover_length > 0) i"
					  " LEFT JOIN song_covers sc ON sc.album_id = ?1 AND sc.length = i.cover_length"
					  " WHERE i.n = 1 ORDER BY i.cover_length",
	[W_SONG_IMAGE] = "SELECT path, mtime, size, cover_offset, cover_length FROM tracks WHERE id = ?1",
	[W_SET_SONG_COVER] = "INSERT OR REPLACE INTO song_covers(album_id, length, cover_src, cover_state, color)"
						 " VALUES(?1, ?2, ?3, ?4, ?5)",
	[W_DROP_SONG_COVER] = "DELETE FROM song_covers WHERE album_id = ?1 AND length = ?2",
	/* (Neither reads a track or an album unless there is a row to test.) */
	[W_DROP_STALE_SONG_COVERS] = "DELETE FROM song_covers WHERE album_id = ?1 AND length > 0 AND length NOT IN"
								 " (SELECT cover_length FROM tracks WHERE album_id = ?1 AND is_book = 0)",
	[W_DROP_LOST_SONG_COVERS] = "DELETE FROM song_covers WHERE album_id NOT IN (SELECT id FROM albums)",
	[W_DROP_ALBUM_SONG_COVERS] = "DELETE FROM song_covers WHERE album_id = ?1 AND length > 0",
	[W_SONG_COVER] = "SELECT cover_src, cover_state FROM song_covers WHERE album_id = ?1 AND length = ?2",
	/* A track stored in the folder (as W_FOLDER_TAGGED's) that is of another album than ?4. */
	[W_FOLDER_SHARED] = "SELECT 1 FROM tracks WHERE path >= ?2 AND path < ?3 AND folder = ?1 AND album_id <> ?4 LIMIT 1",
	/* (Written only when it rises: not a WAL frame every pass.) */
	[W_SET_COVER_GEN] = "INSERT OR REPLACE INTO meta(name, value) SELECT 'cover_gen', ?1"
						" WHERE coalesce((SELECT value FROM meta WHERE name = 'cover_gen'), 0) < ?1",
	[W_COVER_KEYS] = "SELECT cover_src FROM albums WHERE cover_state = 1"
					 " UNION SELECT cover_src FROM song_covers WHERE cover_state = 1 ORDER BY cover_src",
	[W_ALBUM_COUNT] = "SELECT count(*) FROM albums",
	/* The files stored directly in a folder (?1; the paths between ?2 and ?3
	 * are those under it) that carry an artist, album or album artist tag:
	 * how many albums and artists they are in. */
	[W_FOLDER_TAGGED] = "SELECT count(DISTINCT album_id), min(album_id), count(DISTINCT artist_id), min(artist_id)"
						" FROM tracks WHERE path >= ?2 AND path < ?3 AND folder = ?1"
						" AND (artist <> '' OR album <> '' OR album_artist <> '')",
	[W_FOLDER_UNTAGGED] = "SELECT id, path, title, number, album_id, artist_id FROM tracks"
						  " WHERE path >= ?2 AND path < ?3 AND folder = ?1 AND artist = '' AND album = ''"
						  " AND album_artist = ''",
	[W_TRACK_JOIN] = "UPDATE tracks SET album_id = ?2, artist_id = ?3, number = ?4 WHERE id = ?1",
	/* Playlists are few: each is written as seen, changed or not. */
	[W_PLAYLIST] = "INSERT INTO playlists(path, name, name_key, mtime, size, seen) VALUES(?1, ?2, ?3, ?4, ?5, ?6)"
				   " ON CONFLICT(path) DO UPDATE SET name = excluded.name, name_key = excluded.name_key,"
				   " mtime = excluded.mtime, size = excluded.size, seen = excluded.seen",
	[W_PLAYLIST_NEXT] = "SELECT id, path, covers FROM playlists WHERE id > ?1 ORDER BY id LIMIT 1",
	[W_PLAYLIST_TRACK] = "SELECT a.title, " TRACK_COVER
						 " FROM tracks t JOIN albums a ON a.id = t.album_id WHERE t.path = ?1",
	[W_PLAYLIST_COVERS] = "UPDATE playlists SET covers = ?2 WHERE id = ?1",
	[W_PLAYLISTS_SEEN_ALL] = "UPDATE playlists SET seen = ?1",
	[W_PLAYLISTS_SEEN_UNDER] = "UPDATE playlists SET seen = ?1 WHERE path >= ?2 AND path < ?3",
	/* seen 0: saved by the UI (library_playlist_saved) since this scan began; new_scan_id ages them. */
	[W_DELETE_UNSEEN_PLAYLISTS] = "DELETE FROM playlists WHERE seen <> ?1 AND seen <> 0",
};

#define PLAYLIST_COVER_SCAN 64 /* entries looked at for a playlist's covers (the Playlist page's COVER_SCAN) */

/* Files moved on a computer (follow_rows). Both tables are made as the first whole scan ends: until then a path is new
 * only to this library. fresh is each path put since the last whole scan, noted in the transaction that writes the
 * track, so that scans cut short forget none: kind 0 is one that was there (its file, or its tags, are others now), 1 a
 * new one, 2 a new one whose title is its file's name. moves is what the last scan that found moves recorded, for
 * library_moves: batch is random (user.db remembers it, and may outlive this file); kind 0 is a file, 1 an album. */
#define FOLLOW_TABLES                                                                                            \
	"CREATE TABLE IF NOT EXISTS fresh(path TEXT PRIMARY KEY, kind INTEGER NOT NULL) WITHOUT ROWID;"              \
	"CREATE TABLE IF NOT EXISTS moves(batch INTEGER NOT NULL, kind INTEGER NOT NULL,"                            \
	" old TEXT NOT NULL, new TEXT NOT NULL);"
#define FOLLOW_NOTE                                                                                              \
	"INSERT INTO fresh(path, kind) VALUES(?1, CASE WHEN EXISTS(SELECT 1 FROM tracks WHERE path = ?1) THEN 0 ELSE ?2 END)" \
	" ON CONFLICT(path) DO UPDATE SET kind = CASE WHEN kind = 0 THEN 0 ELSE ?2 END"

struct library_writer {
	sqlite3 *db;
	sqlite3_stmt *s[W_COUNT];
	char *root;			 /* the library's root, to re-read untagged files */
	char root_name[256]; /* the title of the root folder's untagged album */
	int64_t max_added;	 /* the largest added so far: new tracks stay above it, whatever the clock says */
	bool strip;			 /* the articles rule every key but a genre's is made with, taken at open */
	char *old_path;		 /* the database a rebuild set aside (set_aside), when there is one */
	sqlite3_stmt *note;		 /* FOLLOW_NOTE, for the scan's writer; NULL: nothing is followed */
	sqlite3_stmt *old_added; /* a track's added in it, by path (it attached as "old"), when it can be read */
	int64_t due[64];		 /* the albums put has changed since their last refresh_album, in this transaction */
	size_t ndue;
};

/* The database a rebuild set aside, attached as "old" (a small cache; only read) with the statement for a track's
 * added in it; nothing when there is none, or it cannot be read (damaged, a later build's). */
static void attach_old(library_writer_t *w, const char *db_path) {
	if (!(w->old_path = old_path_of(db_path)) || access(w->old_path, F_OK) != 0)
		return;
	sqlite3_stmt *a = NULL;
	bool ok = sqlite3_prepare_v2(w->db, "ATTACH DATABASE ?1 AS old", -1, &a, NULL) == SQLITE_OK &&
			  sqlite3_bind_text(a, 1, w->old_path, -1, SQLITE_STATIC) == SQLITE_OK && sqlite3_step(a) == SQLITE_DONE;
	sqlite3_finalize(a);
	ok = ok && sqlite3_exec(w->db, "PRAGMA old.cache_size = -64", NULL, NULL, NULL) == SQLITE_OK &&
		 sqlite3_prepare_v3(w->db, "SELECT added FROM old.tracks WHERE path = ?1", -1, SQLITE_PREPARE_PERSISTENT,
							&w->old_added, NULL) == SQLITE_OK;
	if (!ok) {
		log_db(w->db, "the set-aside database");
		sqlite3_finalize(w->old_added);
		w->old_added = NULL;
		sqlite3_exec(w->db, "DETACH DATABASE old", NULL, NULL, NULL);
	}
}

/* The added rel had in the database a rebuild set aside, else 0. */
static int64_t old_added(library_writer_t *w, const char *rel) {
	if (!w->old_added)
		return 0;
	sqlite3_bind_text(w->old_added, 1, rel, -1, SQLITE_STATIC);
	int64_t added = sqlite3_step(w->old_added) == SQLITE_ROW ? sqlite3_column_int64(w->old_added, 0) : 0;
	done(w->old_added);
	return added;
}

void library_writer_drop_old(library_writer_t *w) {
	if (!w || !w->old_path)
		return;
	if (w->old_added) {
		sqlite3_finalize(w->old_added);
		w->old_added = NULL;
		if (sqlite3_exec(w->db, "DETACH DATABASE old", NULL, NULL, NULL) != SQLITE_OK)
			log_db(w->db, "detach the set-aside database");
	}
	if (access(w->old_path, F_OK) == 0 && remove_db(w->old_path))
		fprintf(stderr, "library: %s removed (built again)\n", w->old_path);
	free(w->old_path);
	w->old_path = NULL;
}

static uint64_t sig_more(uint64_t h, const void *p, size_t n) { /* FNV-1a */
	for (size_t i = 0; i < n; i++)
		h = (h ^ ((const unsigned char *)p)[i]) * 1099511628211u;
	return h;
}

/* r1_file_sig(named, FOLLOW_SIG's columns): a number two rows share when they are one file wherever it is: by its size,
 * codec, its artist and album, and its title or, named (the title is the file's name: folder moves follow,
 * renames do not), its file name and mtime. NULL when that cannot be told. */
static void r1_file_sig(sqlite3_context *ctx, int argc, sqlite3_value **argv) {
	(void)argc;
	bool named = sqlite3_value_int(argv[0]) != 0;
	int64_t n[2] = {sqlite3_value_int64(argv[2]), 0};
	const char *t[5]; /* path, codec, title, artist, album */
	static const int at[5] = {1, 3, 4, 5, 6};
	for (int i = 0; i < 5; i++)
		if (!(t[i] = (const char *)sqlite3_value_text(argv[at[i]])))
			return;
	if (n[0] <= 0)
		return;
	if (named) {
		char name[256];
		tags_title_from_name(t[0], name, sizeof name);
		if (strcmp(t[2], name) != 0 || (n[1] = sqlite3_value_int64(argv[7])) <= 0)
			return;
		const char *slash = strrchr(t[0], '/');
		t[2] = slash ? slash + 1 : t[0];
	}
	uint64_t h = sig_more(14695981039346656037u, n, sizeof n);
	h = sig_more(h, t[1], strlen(t[1]) + 1);
	for (int i = 2; i < 5; i++)
		h = sig_more(h, t[i], strlen(t[i]) + 1);
	sqlite3_result_int64(ctx, (sqlite3_int64)h);
}

/* The tables of moved files are there: 1 or 0, -1 on an error (logged). */
static int follows(library_writer_t *w) {
	int64_t there = 0;
	if (int_query(w->db, "SELECT count(*) FROM main.sqlite_schema WHERE name IN ('fresh', 'moves')", &there) != SQLITE_OK) {
		log_db(w->db, "moved files");
		return -1;
	}
	return there == 2;
}

/* library_writer_open, waiting up to busy_ms for a busy database (from the open on); with old, the database a
 * rebuild set aside attached (the scan's writer). */
static library_writer_t *writer_open(library_t *l, int busy_ms, bool old) {
	if (!l)
		return NULL;
	library_writer_t *w = calloc(1, sizeof *w);
	if (!w)
		return NULL;
	const char *slash = strrchr(l->root, '/');
	snprintf(w->root_name, sizeof w->root_name, "%s", slash ? slash + 1 : l->root);
	if (!(w->root = strdup(l->root))) {
		free(w);
		return NULL;
	}
	w->strip = lib_strip_articles();
	if (sqlite3_open_v2(l->db_path, &w->db, SQLITE_OPEN_READWRITE, NULL) != SQLITE_OK) {
		log_db(w->db, "writer open");
		library_writer_close(w);
		return NULL;
	}
	set_pragmas(w->db, busy_ms, NULL, 0);
	/* Temporary data in memory: each put's savepoint journals the pages it
	 * changes (some 60 KB), which would otherwise go to a temporary file. */
	sqlite3_exec(w->db, "PRAGMA temp_store = MEMORY", NULL, NULL, NULL);
	if (old)
		attach_old(w, l->db_path);
	if (sqlite3_exec(w->db, "CREATE TEMP TABLE checked(id INTEGER PRIMARY KEY, scan INTEGER NOT NULL)", NULL, NULL,
					 NULL) != SQLITE_OK) {
		log_db(w->db, "writer temp table");
		library_writer_close(w);
		return NULL;
	}
	need_song_covers(w->db);
	for (int i = 0; i < W_COUNT; i++) {
		if (sqlite3_prepare_v3(w->db, writer_sql[i], -1, SQLITE_PREPARE_PERSISTENT, &w->s[i], NULL) != SQLITE_OK) {
			log_db(w->db, "writer prepare");
			library_writer_close(w);
			return NULL;
		}
	}
	sqlite3_stmt *m = NULL;
	if (sqlite3_prepare_v2(w->db, "SELECT coalesce(max(added), 0) FROM tracks", -1, &m, NULL) == SQLITE_OK &&
		sqlite3_step(m) == SQLITE_ROW)
		w->max_added = sqlite3_column_int64(m, 0);
	sqlite3_finalize(m);
	if (old && follows(w) == 1 &&
		(sqlite3_create_function_v2(w->db, "r1_file_sig", 8, SQLITE_UTF8 | SQLITE_DETERMINISTIC, NULL, r1_file_sig, NULL,
									NULL, NULL) != SQLITE_OK ||
		 sqlite3_prepare_v3(w->db, FOLLOW_NOTE, -1, SQLITE_PREPARE_PERSISTENT, &w->note, NULL) != SQLITE_OK))
		log_db(w->db, "moved files are not followed");
	return w;
}

library_writer_t *library_writer_open(library_t *l) {
	return writer_open(l, 2000, true);
}

void library_writer_close(library_writer_t *w) {
	if (!w)
		return;
	for (int i = 0; i < W_COUNT; i++)
		sqlite3_finalize(w->s[i]);
	sqlite3_finalize(w->old_added);
	sqlite3_finalize(w->note);
	free(w->old_path);
	sqlite3_close(w->db);
	free(w->root);
	free(w);
}

static bool exec(library_writer_t *w, const char *sql) {
	if (sqlite3_exec(w->db, sql, NULL, NULL, NULL) == SQLITE_OK)
		return true;
	log_db(w->db, sql);
	return false;
}

static bool refresh_album(library_writer_t *w, int64_t album_id);

/* Each album put has changed, once. */
static bool refresh_due(library_writer_t *w) {
	bool ok = true;
	for (size_t i = 0; ok && i < w->ndue; i++)
		ok = refresh_album(w, w->due[i]);
	w->ndue = 0;
	return ok;
}

/* An album whose tracks put changed: its aggregates read all of its tracks again, so a scan does that once an album and
 * transaction, not once a track. At once when no transaction is open, which would otherwise end without it. */
static bool album_due(library_writer_t *w, int64_t album_id, bool at_once) {
	if (at_once)
		return refresh_album(w, album_id);
	for (size_t i = w->ndue; i-- > 0;)
		if (w->due[i] == album_id)
			return true;
	w->due[w->ndue++] = album_id; /* library_writer_put keeps room for it */
	return true;
}

bool library_writer_begin(library_writer_t *w) {
	if (!w || !exec(w, "BEGIN IMMEDIATE"))
		return false;
	w->ndue = 0; /* what an undone transaction left */
	return true;
}

bool library_writer_commit(library_writer_t *w) {
	return w && refresh_due(w) && exec(w, "COMMIT");
}

/* r1_rekey(text): its sort key with the writer's articles rule. */
static void r1_rekey(sqlite3_context *ctx, int argc, sqlite3_value **argv) {
	(void)argc;
	const library_writer_t *w = sqlite3_user_data(ctx);
	const char *t = (const char *)sqlite3_value_text(argv[0]);
	char key[KEY_CAP];
	lib_sortkey(t ? t : "", w->strip, key, sizeof key);
	sqlite3_result_text(ctx, key, -1, SQLITE_TRANSIENT);
}

/* r1_bookkey(text): its book key (book_key) with the writer's articles rule. */
static void r1_bookkey(sqlite3_context *ctx, int argc, sqlite3_value **argv) {
	(void)argc;
	const library_writer_t *w = sqlite3_user_data(ctx);
	const char *t = (const char *)sqlite3_value_text(argv[0]);
	char key[BOOK_KEY_CAP];
	book_key(t ? t : "", w->strip, key);
	sqlite3_result_text(ctx, key, -1, SQLITE_TRANSIENT);
}

static void r1_is_book(sqlite3_context *ctx, int argc, sqlite3_value **argv) {
	(void)argc;
	const char *path = (const char *)sqlite3_value_text(argv[0]);
	const char *genre = (const char *)sqlite3_value_text(argv[1]);
	sqlite3_result_int(ctx, lib_is_book(path ? path : "", genre ? genre : "") ? 1 : 0);
}

bool library_writer_rekey(library_writer_t *w, bool *changed) {
	if (changed)
		*changed = false;
	if (!w)
		return false;
	/* When the audiobooks folder changed, any stored track whose path-based
	 * book classification flipped gets mtime -1 so this scan re-puts it and
	 * refreshes its album aggregates. When unchanged, this matches 0 rows. */
	if (sqlite3_create_function_v2(w->db, "r1_is_book", 2, SQLITE_UTF8 | SQLITE_DETERMINISTIC, NULL, r1_is_book, NULL,
								   NULL, NULL) != SQLITE_OK) {
		log_db(w->db, "is_book function");
		return false;
	}
	if (!exec(w, "UPDATE tracks SET mtime = -1 WHERE mtime >= 0 AND is_book != r1_is_book(path, genre);"))
		return false;
	/* The rule the keys hold, -1 when it is not recorded: re-made either way. */
	int64_t held = -1;
	if (int_query(w->db, "SELECT coalesce((SELECT value FROM meta WHERE name = 'strip_articles'), -1)", &held) !=
		SQLITE_OK) {
		log_db(w->db, "articles rule");
		return false;
	}
	if (held >= 0 && (held != 0) == w->strip)
		return true;
	if (sqlite3_create_function_v2(w->db, "r1_rekey", 1, SQLITE_UTF8 | SQLITE_DETERMINISTIC, w, r1_rekey, NULL, NULL,
								   NULL) != SQLITE_OK ||
		sqlite3_create_function_v2(w->db, "r1_bookkey", 1, SQLITE_UTF8 | SQLITE_DETERMINISTIC, w, r1_bookkey, NULL,
								   NULL, NULL) != SQLITE_OK) {
		log_db(w->db, "rekey function");
		return false;
	}
	/* The same keys put makes: each from the text it is made from. */
	char sql[768];
	snprintf(sql, sizeof sql,
			 "BEGIN IMMEDIATE;"
			 "UPDATE artists SET name_key = r1_rekey(name);"
			 "UPDATE albums SET title_key = r1_rekey(title), artist_key = r1_rekey(artist);"
			 "UPDATE tracks SET title_key = r1_rekey(title), series_key = r1_bookkey(series),"
			 " author_key = r1_bookkey(CASE WHEN album_artist <> '' THEN album_artist ELSE artist END);"
			 "UPDATE playlists SET name_key = r1_rekey(name);"
			 "INSERT OR REPLACE INTO meta VALUES('strip_articles', %d);"
			 "COMMIT;",
			 w->strip);
	if (!exec(w, sql)) {
		sqlite3_exec(w->db, "ROLLBACK", NULL, NULL, NULL);
		return false;
	}
	fprintf(stderr, "library: keys re-made %s articles\n", w->strip ? "without" : "with");
	if (changed)
		*changed = true;
	return true;
}

/* Steps a statement that changes rows (to SQLITE_DONE) and resets it. */
static bool run(library_writer_t *w, sqlite3_stmt *s) {
	int rc = sqlite3_step(s);
	done(s);
	if (rc == SQLITE_DONE)
		return true;
	log_db(w->db, "write");
	return false;
}

/* Steps a statement giving one integer row (an upsert's RETURNING id). */
static bool run_id(library_writer_t *w, sqlite3_stmt *s, int64_t *id) {
	int rc = sqlite3_step(s);
	if (rc == SQLITE_ROW)
		*id = sqlite3_column_int64(s, 0);
	done(s);
	if (rc == SQLITE_ROW)
		return true;
	log_db(w->db, "upsert");
	return false;
}

static void bind_text(sqlite3_stmt *s, int i, const char *t) {
	sqlite3_bind_text(s, i, t, -1, SQLITE_STATIC);
}

/* Recomputes an album's aggregates from its tracks that are not books. */
static bool refresh_album(library_writer_t *w, int64_t album_id) {
	sqlite3_stmt *s = w->s[W_AGGREGATE];
	sqlite3_bind_int64(s, 1, album_id);
	if (sqlite3_step(s) != SQLITE_ROW) {
		log_db(w->db, "album aggregates");
		done(s);
		return false;
	}
	int64_t tracks = sqlite3_column_int64(s, 0), duration = sqlite3_column_int64(s, 1);
	int64_t year = sqlite3_column_int64(s, 2), n_artists = sqlite3_column_int64(s, 3);
	int64_t artist_id = sqlite3_column_int64(s, 4), n_codecs = sqlite3_column_int64(s, 5);
	char codec[16];
	col_text(s, 6, codec, sizeof codec);
	int64_t n_bits = sqlite3_column_int64(s, 7), bits = sqlite3_column_int64(s, 8);
	int64_t n_rates = sqlite3_column_int64(s, 9), rate = sqlite3_column_int64(s, 10);
	double kbps = sqlite3_column_double(s, 11);
	int64_t added = sqlite3_column_int64(s, 12);
	done(s);

	char format[24] = "";
	if (n_codecs == 1 && bits > 0) {
		if (n_bits == 1 && n_rates == 1)
			lib_format(format, sizeof format, codec, (int)bits, (uint32_t)rate, 0);
		else
			snprintf(format, sizeof format, "Mixed");
	} else if (n_codecs == 1) {
		lib_format(format, sizeof format, codec, 0, (uint32_t)rate, (uint32_t)(kbps + 0.5));
	} else if (n_codecs > 1) {
		snprintf(format, sizeof format, "Mixed");
	}

	/* The shown artist: the one artist of every track (the album artist,
	 * when there is one, is every track's artist), else Various Artists. */
	char artist[256] = VARIOUS_ARTISTS, artist_key[KEY_CAP];
	bool one_artist = n_artists == 1;
	if (one_artist) {
		sqlite3_stmt *a = w->s[W_ARTIST_NAME];
		sqlite3_bind_int64(a, 1, artist_id);
		one_artist = sqlite3_step(a) == SQLITE_ROW;
		if (one_artist)
			col_text(a, 0, artist, sizeof artist);
		done(a);
	}
	lib_sortkey(artist, w->strip, artist_key, sizeof artist_key);

	s = w->s[W_ALBUM_SET];
	sqlite3_bind_int64(s, 1, album_id);
	bind_text(s, 2, artist);
	bind_text(s, 3, artist_key);
	if (one_artist)
		sqlite3_bind_int64(s, 4, artist_id);
	else
		sqlite3_bind_null(s, 4);
	sqlite3_bind_int64(s, 5, year);
	sqlite3_bind_int64(s, 6, tracks);
	sqlite3_bind_int64(s, 7, duration);
	bind_text(s, 8, format);
	sqlite3_bind_int64(s, 9, added);
	return run(w, s);
}

/* --- untagged files ------------------------------------------------------- */

/* True for a file with no title, artist, album or album artist tag. */
static bool untagged(const media_tags_t *t) {
	return t->title_from_name && !t->artist[0] && !t->album[0] && !t->album_artist[0];
}

/* The track number a file name starts with ("05 - x", " 5. x"), else 0. */
static int name_number(const char *rel_path) {
	const char *slash = strrchr(rel_path, '/');
	const char *p = slash ? slash + 1 : rel_path;
	while (*p == ' ' || *p == '\t')
		p++;
	if (*p < '0' || *p > '9')
		return 0;
	long v = strtol(p, NULL, 10);
	return v > 0 && v <= 99999 ? (int)v : 0;
}

/* The paths directly or deeper under a folder, as the bounds of an index
 * range: lo .. hi. The root is every path, up to a blob (above any text). */
static void bind_folder(sqlite3_stmt *s, const char *folder, char *lo, char *hi, size_t cap) {
	static const unsigned char top[1] = {0xff};
	bind_text(s, 1, folder);
	if (!folder[0]) {
		sqlite3_bind_text(s, 2, "", -1, SQLITE_STATIC);
		sqlite3_bind_blob(s, 3, top, sizeof top, SQLITE_STATIC);
		return;
	}
	snprintf(lo, cap, "%s/", folder);
	snprintf(hi, cap, "%s0", folder); /* '/' + 1 */
	bind_text(s, 2, lo);
	bind_text(s, 3, hi);
}

/* 1 when the tagged files stored in a folder are all in one album: its id,
 * and in *artist_id their one artist (0 when they have several). 0 when they
 * are not (or there are none), -1 on error. */
static int folder_album(library_writer_t *w, const char *folder, int64_t *album_id, int64_t *artist_id) {
	size_t cap = strlen(folder) + 2;
	char *bounds = malloc(2 * cap);
	if (!bounds)
		return -1;
	sqlite3_stmt *s = w->s[W_FOLDER_TAGGED];
	bind_folder(s, folder, bounds, bounds + cap, cap);
	int rc = sqlite3_step(s), found = 0;
	if (rc == SQLITE_ROW && sqlite3_column_int64(s, 0) == 1) {
		found = 1;
		*album_id = sqlite3_column_int64(s, 1);
		*artist_id = sqlite3_column_int64(s, 2) == 1 ? sqlite3_column_int64(s, 3) : 0;
	}
	done(s);
	free(bounds);
	if (rc == SQLITE_ROW)
		return found;
	log_db(w->db, "folder album");
	return -1;
}

/* An artist's or album's id, made when it is not there yet. */
static bool artist_id_of(library_writer_t *w, const char *name, int64_t *id) {
	char key[KEY_CAP];
	sqlite3_stmt *s = w->s[W_ARTIST];
	bind_text(s, 1, name);
	lib_sortkey(name, w->strip, key, sizeof key);
	bind_text(s, 2, key);
	return run_id(w, s, id);
}

/* The id of the album of a file with these tags in folder: by identity (the
 * album tag with the album artist, else with the folder), titled with the
 * album tag, else the folder's name (the root's own for the root). */
static bool album_of(library_writer_t *w, const char *album, const char *album_artist, const char *folder,
					 int64_t *id) {
	const char *slash = strrchr(folder, '/');
	const char *folder_name = folder[0] ? (slash ? slash + 1 : folder) : w->root_name;
	size_t icap = strlen(album) + strlen(album_artist) + strlen(folder) + 8;
	char *identity = malloc(icap);
	if (!identity)
		return false;
	lib_album_identity(album, album_artist, folder, identity, icap);
	char key[KEY_CAP];
	const char *title = album[0] ? album : folder_name;
	sqlite3_stmt *s = w->s[W_ALBUM];
	bind_text(s, 1, identity);
	bind_text(s, 2, title);
	lib_sortkey(title, w->strip, key, sizeof key);
	bind_text(s, 3, key);
	bool ok = run_id(w, s, id);
	free(identity);
	return ok;
}

/* The body of put, inside its savepoint. */
static bool put_rows(library_writer_t *w, const char *rel_path, const char *folder, int64_t mtime, int64_t size,
					 const media_tags_t *t, uint32_t scan_id, bool at_once) {
	const char *artist = t->album_artist[0] ? t->album_artist : t->artist[0] ? t->artist : UNKNOWN_ARTIST;
	char key[KEY_CAP];

	/* An untagged file joins the album its folder's tagged files are in, when
	 * they are all in one, with their artist and its number from its name. */
	sqlite3_stmt *s;
	int64_t artist_id = 0, album_id = 0, old_album = 0, join_artist = 0;
	int number = t->track;
	int joined = 0;
	if (untagged(t)) {
		joined = folder_album(w, folder, &album_id, &join_artist);
		if (joined < 0)
			return false;
		if (joined) {
			artist_id = join_artist;
			number = name_number(rel_path);
		}
	}
	if (!artist_id && !artist_id_of(w, artist, &artist_id))
		return false;
	if (!joined && !album_of(w, t->album, t->album_artist, folder, &album_id))
		return false;

	s = w->s[W_OLD_ALBUM];
	bind_text(s, 1, rel_path);
	int rc = sqlite3_step(s);
	if (rc == SQLITE_ROW)
		old_album = sqlite3_column_int64(s, 0);
	done(s);
	if (rc != SQLITE_ROW && rc != SQLITE_DONE) {
		log_db(w->db, "put");
		return false;
	}

	if ((s = w->note)) {
		bind_text(s, 1, rel_path);
		sqlite3_bind_int(s, 2, t->title_from_name ? 2 : 1);
		if (!run(w, s))
			return false;
	}

	s = w->s[W_TRACK];
	bind_text(s, 1, rel_path);
	bind_text(s, 2, folder);
	sqlite3_bind_int64(s, 3, mtime);
	sqlite3_bind_int64(s, 4, size);
	bind_text(s, 5, t->title);
	bind_text(s, 6, t->artist);
	bind_text(s, 7, t->album_artist);
	bind_text(s, 8, t->album);
	bind_text(s, 9, t->genre);
	sqlite3_bind_int(s, 10, t->disc);
	sqlite3_bind_int(s, 11, number);
	sqlite3_bind_int(s, 12, t->year);
	sqlite3_bind_int64(s, 13, (sqlite3_int64)t->duration_ms);
	sqlite3_bind_int64(s, 14, t->rate);
	sqlite3_bind_int(s, 15, t->bits);
	sqlite3_bind_int(s, 16, t->channels);
	bind_text(s, 17, t->codec);
	sqlite3_bind_int64(s, 18, t->kbps);
	sqlite3_bind_int(s, 19, lib_is_book(rel_path, t->genre));
	sqlite3_bind_int64(s, 20, (sqlite3_int64)t->cover_offset);
	sqlite3_bind_int64(s, 21, t->cover_length);
	bind_text(s, 22, t->cover_mime);
	lib_sortkey(t->title, w->strip, key, sizeof key);
	bind_text(s, 23, key);
	sqlite3_bind_int64(s, 24, album_id);
	sqlite3_bind_int64(s, 25, artist_id);
	sqlite3_bind_int64(s, 26, scan_id);
	char genre_key[KEY_CAP];
	lib_sortkey(t->genre, false, genre_key, sizeof genre_key);
	bind_text(s, 27, genre_key);
	/* Kept when the track is put again. After a rebuild, the one it had before; else above every earlier added,
	 * so that Recent stays in order when the clock is behind the migrated mtimes. */
	int64_t added = old_added(w, rel_path);
	if (added <= 0) {
		added = (int64_t)time(NULL);
		if (added <= w->max_added)
			added = w->max_added + 1;
	}
	sqlite3_bind_int64(s, 28, (sqlite3_int64)added);
	const float gain[] = {t->gain.track_db, t->gain.track_peak, t->gain.album_db, t->gain.album_peak};
	for (int i = 0; i < 4; i++) {
		if (isfinite(gain[i]))
			sqlite3_bind_double(s, 29 + i, gain[i]);
		else
			sqlite3_bind_null(s, 29 + i);
	}
	bind_text(s, 33, t->series);
	bind_text(s, 34, t->series_part);
	char series_key[BOOK_KEY_CAP], author_key[BOOK_KEY_CAP];
	book_key(t->series, w->strip, series_key);
	bind_text(s, 35, series_key);
	book_key(t->album_artist[0] ? t->album_artist : t->artist, w->strip, author_key);
	bind_text(s, 36, author_key);
	double series_num;
	if (lib_series_num(t->series_part, &series_num))
		sqlite3_bind_double(s, 37, series_num);
	else
		sqlite3_bind_null(s, 37);
	if (!run(w, s))
		return false;
	if (added > w->max_added)
		w->max_added = added;

	if (!album_due(w, album_id, at_once))
		return false;
	return old_album == 0 || old_album == album_id || album_due(w, old_album, at_once);
}

/* Ends the savepoint a writer call began: kept when ok, else undone. */
static bool end_savepoint(library_writer_t *w, bool ok) {
	if (ok)
		return exec(w, "RELEASE lib");
	exec(w, "ROLLBACK TO lib");
	exec(w, "RELEASE lib");
	return false;
}

bool library_writer_put(library_writer_t *w, const char *rel_path, int64_t mtime, int64_t size, const media_tags_t *t,
						uint32_t scan_id) {
	if (!w || !rel_path || !t)
		return false;
	/* Room for the two albums a track can change; outside its savepoint, which may be undone. */
	if (w->ndue + 2 > sizeof w->due / sizeof w->due[0] && !refresh_due(w))
		return false;
	const char *slash = strrchr(rel_path, '/');
	char *folder = strndup(rel_path, slash ? (size_t)(slash - rel_path) : 0);
	if (!folder)
		return false;
	bool ok = false, alone = sqlite3_get_autocommit(w->db) != 0;
	if (exec(w, "SAVEPOINT lib"))
		ok = end_savepoint(w, put_rows(w, rel_path, folder, mtime, size, t, scan_id, alone));
	free(folder);
	return ok;
}

/* Whether the file at rel_path is untagged: re-read, since the index keeps
 * only the title the file name gave it. The stored title is compared first,
 * so that only files that may be untagged are opened. */
static bool reread_untagged(library_writer_t *w, const char *rel_path, const char *title) {
	char name[256];
	tags_title_from_name(rel_path, name, sizeof name);
	if (strcmp(title, name) != 0)
		return false;
	char *full = join_path(w->root, rel_path);
	if (!full)
		return false;
	media_tags_t t;
	char err[128];
	bool ok = tags_read_text(full, &t, err, sizeof err) && untagged(&t);
	free(full);
	return ok;
}

/* The body of join_untagged, inside its savepoint. */
static bool join_rows(library_writer_t *w, const char *folder) {
	int64_t album = 0, artist = 0;
	int joined = folder_album(w, folder, &album, &artist);
	if (joined < 0)
		return false;

	/* The folder's untagged files, read out first: they are updated after. */
	typedef struct {
		int64_t id, album, artist;
		int stored, number; /* the track number it has, and the one it should have */
		bool moved;
	} row_t;
	row_t *rows = NULL;
	size_t n = 0, cap = 0;
	bool ok = true;
	size_t bcap = strlen(folder) + 2;
	char *bounds = malloc(2 * bcap);
	if (!bounds)
		return false;
	sqlite3_stmt *s = w->s[W_FOLDER_UNTAGGED];
	bind_folder(s, folder, bounds, bounds + bcap, bcap);
	int rc;
	while ((rc = sqlite3_step(s)) == SQLITE_ROW) {
		const char *path = (const char *)sqlite3_column_text(s, 1);
		char title[256];
		col_text(s, 2, title, sizeof title);
		if (!path || !reread_untagged(w, path, title))
			continue;
		if (n == cap) {
			size_t ncap = cap ? cap * 2 : 8;
			row_t *nr = realloc(rows, ncap * sizeof *nr);
			if (!nr) {
				ok = false;
				break;
			}
			rows = nr;
			cap = ncap;
		}
		int stored = sqlite3_column_int(s, 3);
		/* Joined, the number is the name's; alone, the one it has. */
		rows[n++] = (row_t){sqlite3_column_int64(s, 0), sqlite3_column_int64(s, 4), sqlite3_column_int64(s, 5), stored,
							joined ? name_number(path) : stored, false};
	}
	done(s);
	free(bounds);
	if (ok && rc != SQLITE_DONE) {
		log_db(w->db, "untagged files");
		ok = false;
	}

	/* Where they belong: the tagged files' album, else the folder's own. */
	int64_t target_artist = 0;
	if (ok && n > 0) {
		if (joined && artist)
			target_artist = artist;
		else
			ok = artist_id_of(w, UNKNOWN_ARTIST, &target_artist);
	}
	if (ok && n > 0 && !joined)
		ok = album_of(w, "", "", folder, &album);
	bool changed = false;
	for (size_t i = 0; ok && i < n; i++) {
		if (rows[i].album == album && rows[i].artist == target_artist && rows[i].stored == rows[i].number)
			continue;
		s = w->s[W_TRACK_JOIN];
		sqlite3_bind_int64(s, 1, rows[i].id);
		sqlite3_bind_int64(s, 2, album);
		sqlite3_bind_int64(s, 3, target_artist);
		sqlite3_bind_int(s, 4, rows[i].number);
		ok = run(w, s);
		rows[i].moved = true;
		changed = true;
	}
	/* Each album the files left, once. */
	for (size_t i = 0; ok && i < n; i++) {
		bool again = false;
		for (size_t j = 0; j < i && !again; j++)
			again = rows[j].moved && rows[j].album == rows[i].album;
		if (rows[i].moved && !again && rows[i].album != album)
			ok = refresh_album(w, rows[i].album);
	}
	if (ok && changed)
		ok = refresh_album(w, album);
	free(rows);
	return ok;
}

bool library_writer_join_untagged(library_writer_t *w, const char *rel_dir) {
	if (!w || !rel_dir || !exec(w, "SAVEPOINT lib"))
		return false;
	return end_savepoint(w, join_rows(w, rel_dir));
}

int library_writer_check(library_writer_t *w, const char *rel_path, int64_t mtime, int64_t size, uint32_t scan_id) {
	if (!w || !rel_path)
		return -1;
	sqlite3_stmt *s = w->s[W_CHECK];
	bind_text(s, 1, rel_path);
	sqlite3_bind_int64(s, 2, mtime);
	sqlite3_bind_int64(s, 3, size);
	int rc = sqlite3_step(s);
	int64_t id = rc == SQLITE_ROW ? sqlite3_column_int64(s, 0) : 0;
	done(s);
	if (rc == SQLITE_DONE)
		return 0;
	if (rc != SQLITE_ROW) {
		log_db(w->db, "check");
		return -1;
	}
	s = w->s[W_CHECKED];
	sqlite3_bind_int64(s, 1, id);
	sqlite3_bind_int64(s, 2, scan_id);
	return run(w, s) ? 1 : -1;
}

/* A playlist row's name (the file name up to its last '.', as UTF-8 for display) and sort key. */
static void playlist_name(const library_writer_t *w, const char *rel_path, char *name, size_t ncap, char *key,
						  size_t kcap) {
	const char *base = strrchr(rel_path, '/');
	base = base ? base + 1 : rel_path;
	const char *dot = strrchr(base, '.');
	size_t bl = dot && dot > base ? (size_t)(dot - base) : strlen(base);
	utf8_sanitize(base, bl, name, ncap);
	lib_sortkey(name, w->strip, key, kcap);
}

bool library_writer_put_playlist(library_writer_t *w, const char *rel_path, int64_t mtime, int64_t size,
								 uint32_t scan_id) {
	if (!w || !rel_path)
		return false;
	char name[sizeof(((lib_playlist_t *)0)->name)], key[KEY_CAP];
	playlist_name(w, rel_path, name, sizeof name, key, sizeof key);
	sqlite3_stmt *s = w->s[W_PLAYLIST];
	bind_text(s, 1, rel_path);
	bind_text(s, 2, name);
	bind_text(s, 3, key);
	sqlite3_bind_int64(s, 4, mtime);
	sqlite3_bind_int64(s, 5, size);
	sqlite3_bind_int64(s, 6, scan_id);
	return run(w, s);
}

int library_writer_has(library_writer_t *w, const char *rel_path) {
	if (!w || !rel_path)
		return -1;
	sqlite3_stmt *s = w->s[W_HAS];
	bind_text(s, 1, rel_path);
	int rc = sqlite3_step(s);
	done(s);
	if (rc == SQLITE_ROW)
		return 1;
	if (rc == SQLITE_DONE)
		return 0;
	log_db(w->db, "has");
	return -1;
}

uint32_t library_writer_new_scan_id(library_writer_t *w) {
	if (!w)
		return 0;
	sqlite3_stmt *s = w->s[W_MAX_SEEN];
	int rc = sqlite3_step(s);
	int64_t max = rc == SQLITE_ROW ? sqlite3_column_int64(s, 0) : -1;
	done(s);
	if (max < 0 || max >= (int64_t)UINT32_MAX) {
		if (rc != SQLITE_ROW)
			log_db(w->db, "scan id");
		return 0;
	}
	/* Rows the UI saved before this scan began are the walk's to keep or drop now: given a generation that is not
	 * this scan's (the one above it, which the next scan's id passes), so remove_unseen no longer spares them. */
	char sql[64];
	snprintf(sql, sizeof sql, "UPDATE playlists SET seen = %lld WHERE seen = 0", (long long)max + 2);
	if (sqlite3_exec(w->db, sql, NULL, NULL, NULL) != SQLITE_OK)
		log_db(w->db, "scan id: age saved playlists");
	return (uint32_t)max + 1;
}

int library_writer_quick_check(library_writer_t *w) {
	if (!w)
		return -1;
	sqlite3_stmt *s = NULL;
	/* main's alone: not a database a rebuild set aside, which the scan's writer may have attached */
	int rc = sqlite3_prepare_v2(w->db, "PRAGMA main.quick_check", -1, &s, NULL);
	int result = -1;
	if (rc == SQLITE_OK) {
		/* One row "ok", else a row per problem found. */
		rc = sqlite3_step(s);
		if (rc == SQLITE_ROW) {
			const char *r = (const char *)sqlite3_column_text(s, 0);
			result = r && strcmp(r, "ok") == 0 && sqlite3_step(s) == SQLITE_DONE;
			if (!result)
				fprintf(stderr, "library: quick_check: %s\n", r ? r : "?");
		}
	}
	if (result < 0) {
		log_db(w->db, "quick_check");
		if (damaged(rc))
			result = 0;
	}
	sqlite3_finalize(s);
	return result;
}

bool library_writer_checkpoint(library_writer_t *w) {
	if (!w)
		return false;
	if (sqlite3_wal_checkpoint_v2(w->db, NULL, SQLITE_CHECKPOINT_TRUNCATE, NULL, NULL) == SQLITE_OK)
		return true;
	log_db(w->db, "checkpoint");
	return false;
}

bool library_writer_mark_seen_under(library_writer_t *w, const char *rel_dir, uint32_t scan_id) {
	if (!w || !rel_dir)
		return false;
	size_t n = strlen(rel_dir);
	while (n > 0 && rel_dir[n - 1] == '/')
		n--;
	if (n == 0) {
		sqlite3_bind_int64(w->s[W_SEEN_ALL], 1, scan_id);
		sqlite3_bind_int64(w->s[W_PLAYLISTS_SEEN_ALL], 1, scan_id);
		return run(w, w->s[W_SEEN_ALL]) && run(w, w->s[W_PLAYLISTS_SEEN_ALL]);
	}
	char *lo = malloc(2 * (n + 2));
	if (!lo)
		return false;
	char *hi = lo + n + 2;
	memcpy(lo, rel_dir, n);
	memcpy(hi, rel_dir, n);
	lo[n] = '/';
	hi[n] = '/' + 1;
	lo[n + 1] = hi[n + 1] = '\0';
	bool ok = true;
	for (int k = 0; ok && k < 2; k++) {
		sqlite3_stmt *s = w->s[k ? W_PLAYLISTS_SEEN_UNDER : W_SEEN_UNDER];
		sqlite3_bind_int64(s, 1, scan_id);
		bind_text(s, 2, lo);
		bind_text(s, 3, hi);
		ok = run(w, s);
	}
	free(lo);
	return ok;
}

/* --- files moved while koto was not looking (on a computer) ------------------- */

/* Run by remove_unseen while the rows of the files gone are still there: which of them are on the card under another
 * path. Only the plain case is followed: nothing is at the old path now, nothing was at the new one at the last whole
 * scan, and each is the only match of the other. A path that changed hands (songs renumbered or swapped) is left out on
 * both sides, as is anything with a copy: what they have then stays with the path, and nothing is ever taken away. */
#define FOLLOW_PAIRS_MAX 100000 /* more is a card of copies, not of files moved: nothing is followed */
#define FOLLOW_PAIRS_TEXT "100000"
#define FOLLOW_SIG(named, t)                                                                                     \
	"r1_file_sig(" named ", " t ".path, " t ".size, " t ".codec, " t ".title, " t ".artist, " \
	t ".album, " t ".mtime)"
#define FOLLOW_DROP                                                                                              \
	"DROP TABLE IF EXISTS temp.unseen; DROP TABLE IF EXISTS temp.gone; DROP TABLE IF EXISTS temp.pairs;"           \
	"DROP TABLE IF EXISTS temp.follow; DROP TABLE IF EXISTS temp.whole;"
/* gone: the files that were there at the last whole scan and are no more, by both signatures (whether a title was a tag
 * is not kept, only that it is the file's name). pairs: each with the new files it may be. */
#define FOLLOW_PAIRS                                                                                             \
	"INSERT INTO temp.gone SELECT t.id, " FOLLOW_SIG("0", "t") " FROM temp.unseen u CROSS JOIN tracks t ON t.id = u.id" \
	" WHERE t.path NOT IN (SELECT path FROM fresh);"                                                             \
	"INSERT INTO temp.gone SELECT t.id, " FOLLOW_SIG("1", "t") " FROM temp.unseen u CROSS JOIN tracks t ON t.id = u.id" \
	" WHERE t.path NOT IN (SELECT path FROM fresh);"                                                             \
	"CREATE INDEX temp.gone_sig ON gone(sig) WHERE sig IS NOT NULL;"                                             \
	"CREATE TEMP TABLE pairs AS SELECT DISTINCT g.id old, n.id new FROM fresh f CROSS JOIN tracks n ON n.path = f.path" \
	" CROSS JOIN temp.gone g ON g.sig = " FOLLOW_SIG("f.kind = 2", "n")                                          \
	" WHERE f.kind > 0 AND n.id NOT IN (SELECT id FROM temp.unseen) LIMIT " FOLLOW_PAIRS_TEXT ";"
#define FOLLOW_ALONE                                                                                             \
	"INSERT INTO temp.follow SELECT old, new FROM temp.pairs WHERE"                                              \
	" old IN (SELECT old FROM temp.pairs GROUP BY old HAVING count(*) = 1) AND"                                  \
	" new IN (SELECT new FROM temp.pairs GROUP BY new HAVING count(*) = 1);"
/* whole: the albums that moved whole, each into a new one made of it alone. */
#define FOLLOW_WHOLE                                                                                             \
	"CREATE TEMP TABLE whole AS SELECT o.album_id was, min(n.album_id) now FROM temp.follow f"                   \
	" JOIN tracks o ON o.id = f.old JOIN tracks n ON n.id = f.new GROUP BY o.album_id HAVING count(DISTINCT n.album_id) = 1;" \
	"DELETE FROM temp.whole WHERE was = now OR now IN (SELECT now FROM temp.whole GROUP BY now HAVING count(*) > 1)" \
	" OR EXISTS (SELECT 1 FROM tracks t WHERE t.album_id = was AND t.id NOT IN (SELECT id FROM temp.unseen))"    \
	" OR EXISTS (SELECT 1 FROM tracks t WHERE t.album_id = now AND t.id NOT IN (SELECT new FROM temp.follow));"

/* A count, or -1 (logged). */
static int64_t follow_count(library_writer_t *w, const char *sql) {
	int64_t n = -1;
	if (int_query(w->db, sql, &n) == SQLITE_OK)
		return n;
	log_db(w->db, "moved files");
	return -1;
}

static int64_t follow_batch(void) {
	int64_t batch;
	sqlite3_randomness(sizeof batch, &batch);
	return (batch & INT64_MAX) | 1; /* never 0: none */
}

static bool follow_rows(library_writer_t *w, uint32_t scan_id) {
	int64_t n = follow_count(w, "SELECT count(*) FROM (SELECT 1 FROM fresh WHERE kind > 0 LIMIT 1)");
	if (n <= 0) /* as after most scans */
		return n == 0;
	char sql[300];
	snprintf(sql, sizeof sql, "INSERT INTO temp.unseen SELECT id FROM tracks WHERE seen <> %u AND"
			 " id NOT IN (SELECT id FROM temp.checked WHERE scan = %u)", (unsigned)scan_id, (unsigned)scan_id);
	if (!exec(w, FOLLOW_DROP "CREATE TEMP TABLE unseen(id INTEGER PRIMARY KEY); CREATE TEMP TABLE gone(id INTEGER, sig INTEGER);"
				 "CREATE TEMP TABLE follow(old INTEGER PRIMARY KEY, new INTEGER UNIQUE)") ||
		!exec(w, sql) || !exec(w, FOLLOW_PAIRS) || (n = follow_count(w, "SELECT count(*) FROM temp.pairs")) < 0)
		return false;
	if (n >= FOLLOW_PAIRS_MAX) {
		fprintf(stderr, "library: too many copies to tell which files moved\n");
		return true;
	}
	if (n == 0 || !exec(w, FOLLOW_ALONE) || (n = follow_count(w, "SELECT count(*) FROM temp.follow")) <= 0)
		return n == 0;
	int64_t batch = follow_batch();
	char *moves = sqlite3_mprintf(
		"DELETE FROM moves;"
		"INSERT INTO moves(batch, kind, old, new) SELECT %lld, 0, o.path, n.path FROM temp.follow f"
		" JOIN tracks o ON o.id = f.old JOIN tracks n ON n.id = f.new;"
		"INSERT INTO moves(batch, kind, old, new) SELECT %lld, 1, a.identity, b.identity FROM temp.whole m"
		" JOIN albums a ON a.id = m.was JOIN albums b ON b.id = m.now;",
		(long long)batch, (long long)batch);
	bool ok = moves && exec(w, FOLLOW_WHOLE) && exec(w, moves);
	sqlite3_free(moves);
	if (ok)
		printf("library: %lld files moved on the card\n", (long long)n);
	return ok;
}

/* follow_rows in a savepoint of its own: when it fails the scan goes on without it. */
static bool follow_moved(library_writer_t *w, uint32_t scan_id) {
	if (w->note) {
		if (!exec(w, "SAVEPOINT follow"))
			return false;
		if (!follow_rows(w, scan_id))
			exec(w, "ROLLBACK TO follow");
		if (!exec(w, "RELEASE follow"))
			return false;
	}
	return exec(w, FOLLOW_DROP FOLLOW_TABLES "DELETE FROM fresh");
}

/* The body of remove_unseen, inside its savepoint. */
static bool remove_rows(library_writer_t *w, uint32_t scan_id, size_t *removed) {
	/* The albums losing tracks, to refresh once they are gone. */
	int64_t *albums = NULL;
	size_t n = 0, cap = 0;
	bool ok = true;
	sqlite3_stmt *s = w->s[W_UNSEEN_ALBUMS];
	sqlite3_bind_int64(s, 1, scan_id);
	int rc;
	while ((rc = sqlite3_step(s)) == SQLITE_ROW) {
		if (n == cap) {
			size_t ncap = cap ? cap * 2 : 16;
			int64_t *na = realloc(albums, ncap * sizeof *na);
			if (!na) {
				ok = false;
				break;
			}
			albums = na;
			cap = ncap;
		}
		albums[n++] = sqlite3_column_int64(s, 0);
	}
	done(s);
	if (ok && rc != SQLITE_DONE) {
		log_db(w->db, "remove");
		ok = false;
	}

	ok = ok && follow_moved(w, scan_id);
	if (ok) {
		s = w->s[W_DELETE_UNSEEN];
		sqlite3_bind_int64(s, 1, scan_id);
		ok = run(w, s);
	}
	if (ok && removed)
		*removed = (size_t)sqlite3_changes(w->db);
	if (ok) {
		s = w->s[W_DELETE_UNSEEN_PLAYLISTS];
		sqlite3_bind_int64(s, 1, scan_id);
		ok = run(w, s);
	}
	ok = ok && run(w, w->s[W_DELETE_ALBUMS]) && run(w, w->s[W_DELETE_ARTISTS]);
	/* A deleted album's refresh changes no row. */
	for (size_t i = 0; ok && i < n; i++)
		ok = refresh_album(w, albums[i]);
	free(albums);
	return ok;
}

bool library_writer_remove_unseen(library_writer_t *w, uint32_t scan_id, size_t *removed) {
	if (removed)
		*removed = 0;
	if (!w)
		return false;
	/* On the card before anyone acts on the moves: found again after a power cut, they would have another number. */
	int64_t sync = 1;
	int_query(w->db, "PRAGMA synchronous", &sync);
	sqlite3_exec(w->db, "PRAGMA synchronous = FULL", NULL, NULL, NULL); /* (refused in a transaction) */
	bool ok = exec(w, "SAVEPOINT lib") && end_savepoint(w, remove_rows(w, scan_id, removed));
	if (sync < 2)
		sqlite3_exec(w->db, "PRAGMA synchronous = NORMAL", NULL, NULL, NULL);
	if (!ok && removed)
		*removed = 0;
	return ok;
}

bool library_writer_refresh_summary(library_writer_t *w) {
	if (!w || !exec(w, "SAVEPOINT lib"))
		return false;
	sqlite3_stmt *stale = w->s[W_SUMMARY_STALE];
	bool ok = sqlite3_step(stale) == SQLITE_ROW;
	bool due = ok && sqlite3_column_int(stale, 0) != 0;
	sqlite3_reset(stale);
	if (due) {
		ok = exec(w, "DELETE FROM genres");
		sqlite3_stmt *fill = w->s[W_GENRES_FILL];
		sqlite3_bind_text(fill, 1, "\xff", 1, SQLITE_STATIC); /* the empty genre's key: left out */
		ok = ok && sqlite3_step(fill) == SQLITE_DONE;
		sqlite3_reset(fill);
		ok = ok && exec(w, "DELETE FROM track_marks");
		ok = ok && exec(w, "INSERT INTO track_marks(place, title_key, path) SELECT n, title_key, path FROM"
						   " (SELECT title_key, path, row_number() OVER (ORDER BY title_key, path) - 1 n"
						   " FROM tracks WHERE is_book = 0) WHERE n % " MARK_EVERY_TEXT " = 0");
		ok = ok && exec(w, "UPDATE meta SET value = (SELECT count(*) FROM tracks WHERE is_book = 0)"
						   " WHERE name = 'music_tracks'");
		ok = ok && exec(w, "UPDATE meta SET value = (SELECT count(*) FROM artists ar WHERE " ARTIST_HAS_MUSIC ")"
						   " WHERE name = 'music_artists'");
		ok = ok && exec(w, "UPDATE artists SET"
						   " tracks = (SELECT count(*) FROM tracks WHERE artist_id = artists.id AND is_book = 0),"
						   " albums = (SELECT count(DISTINCT album_id) FROM tracks WHERE artist_id = artists.id AND is_book = 0)");
		ok = ok && exec(w, "UPDATE meta SET value = 0 WHERE name = 'summary_stale'");
	}
	return end_savepoint(w, ok);
}

/* --- forgetting a deleted path (Folders' Delete) ---------------------------- */

/* The rows at rel (?1) or under it: from "<rel>/" (?2) up to "<rel>0" (?3, '/' + 1). */
#define AT_OR_UNDER " WHERE path = ?1 OR (path >= ?2 AND path < ?3)"

enum { F_TRACKS, F_DEL_TRACK, F_PLAYLISTS, F_DEL_PLAYLIST, F_EMPTIED, F_COUNT };
static const char *const forget_sql[F_COUNT] = {
	[F_TRACKS] = "SELECT id, path, album_id FROM tracks" AT_OR_UNDER,
	[F_DEL_TRACK] = "DELETE FROM tracks WHERE id = ?1",
	[F_PLAYLISTS] = "SELECT id, path FROM playlists" AT_OR_UNDER,
	[F_DEL_PLAYLIST] = "DELETE FROM playlists WHERE id = ?1",
	[F_EMPTIED] = "SELECT identity FROM albums WHERE id = ?1 AND NOT EXISTS (SELECT 1 FROM tracks WHERE album_id = ?1)",
};

typedef struct {
	int64_t *v;
	size_t n, cap;
} ids_t;

static bool ids_add(ids_t *a, int64_t id, bool unique) {
	for (size_t i = 0; unique && i < a->n; i++)
		if (a->v[i] == id)
			return true;
	if (a->n == a->cap) {
		size_t ncap = a->cap ? a->cap * 2 : 16;
		int64_t *nv = realloc(a->v, ncap * sizeof *nv);
		if (!nv)
			return false;
		a->v = nv;
		a->cap = ncap;
	}
	a->v[a->n++] = id;
	return true;
}

/* lstat finds nothing at root/rel (an error that is not "not there" keeps the row). */
static bool file_gone(const char *root, const char *rel) {
	char *full = join_path(root, rel);
	if (!full)
		return false;
	struct stat st;
	bool gone = lstat(full, &st) != 0 && (errno == ENOENT || errno == ENOTDIR);
	free(full);
	return gone;
}

/* The ids of the rows of a select (id, path[, album_id]) whose files are gone; their albums into albums. */
static bool gone_rows(library_writer_t *w, sqlite3_stmt *s, ids_t *ids, ids_t *albums) {
	int rc;
	bool ok = true;
	while (ok && (rc = sqlite3_step(s)) == SQLITE_ROW) {
		const char *rel = (const char *)sqlite3_column_text(s, 1);
		if (!rel || !file_gone(w->root, rel))
			continue;
		ok = ids_add(ids, sqlite3_column_int64(s, 0), false) &&
			 (!albums || ids_add(albums, sqlite3_column_int64(s, 2), true));
	}
	if (ok && rc != SQLITE_DONE) {
		log_db(w->db, "forget");
		ok = false;
	}
	done(s);
	return ok;
}

static bool delete_ids(library_writer_t *w, sqlite3_stmt *s, const ids_t *ids) {
	bool ok = true;
	for (size_t i = 0; ok && i < ids->n; i++) {
		sqlite3_bind_int64(s, 1, ids->v[i]);
		ok = run(w, s);
	}
	return ok;
}

/* The body of library_forget_prefix, inside its transaction. */
static bool forget_rows(library_writer_t *w, sqlite3_stmt **f, const char *rel, size_t n, char ***gone,
						size_t *n_gone) {
	char *bounds = malloc(2 * (n + 2));
	if (!bounds)
		return false;
	char *lo = bounds, *hi = bounds + n + 2;
	memcpy(lo, rel, n);
	memcpy(hi, rel, n);
	lo[n] = '/';
	hi[n] = '/' + 1;
	lo[n + 1] = hi[n + 1] = '\0';
	for (int k = 0; k < 2; k++) {
		sqlite3_stmt *s = f[k ? F_PLAYLISTS : F_TRACKS];
		sqlite3_bind_text(s, 1, rel, (int)n, SQLITE_STATIC);
		bind_text(s, 2, lo);
		bind_text(s, 3, hi);
	}
	ids_t tracks = {0}, albums = {0}, playlists = {0};
	bool ok = gone_rows(w, f[F_TRACKS], &tracks, &albums) && gone_rows(w, f[F_PLAYLISTS], &playlists, NULL) &&
			  delete_ids(w, f[F_DEL_TRACK], &tracks) && delete_ids(w, f[F_DEL_PLAYLIST], &playlists);
	free(bounds);
	/* The albums it empties, before they go: their identities are user.db's keys. */
	size_t cap = 0;
	for (size_t i = 0; ok && i < albums.n; i++) {
		sqlite3_stmt *s = f[F_EMPTIED];
		sqlite3_bind_int64(s, 1, albums.v[i]);
		int rc = sqlite3_step(s);
		if (rc == SQLITE_ROW && gone) {
			if (*n_gone == cap) {
				size_t ncap = cap ? cap * 2 : 8;
				char **ng = realloc(*gone, ncap * sizeof *ng);
				ok = ng != NULL;
				if (ok)
					*gone = ng, cap = ncap;
			}
			const char *t = (const char *)sqlite3_column_text(s, 0);
			size_t len = (size_t)sqlite3_column_bytes(s, 0);
			char *id = ok ? malloc(len + 1) : NULL;
			if (id) { /* byte for byte, as library_album_identity */
				memcpy(id, t ? t : "", len);
				id[len] = '\0';
				(*gone)[(*n_gone)++] = id;
			}
			ok = ok && id;
		} else if (rc != SQLITE_ROW && rc != SQLITE_DONE) {
			log_db(w->db, "forget albums");
			ok = false;
		}
		done(s);
	}
	ok = ok && run(w, w->s[W_DELETE_ALBUMS]) && run(w, w->s[W_DELETE_ARTISTS]);
	/* A deleted album's refresh changes no row. */
	for (size_t i = 0; ok && i < albums.n; i++)
		ok = refresh_album(w, albums.v[i]);
	free(tracks.v);
	free(albums.v);
	free(playlists.v);
	return ok;
}

bool library_forget_prefix(library_t *l, const char *rel_prefix, char ***gone_albums, size_t *n_gone, bool *busy) {
	char **gone = NULL;
	size_t ngone = 0;
	if (gone_albums)
		*gone_albums = NULL;
	if (n_gone)
		*n_gone = 0;
	if (busy)
		*busy = false;
	size_t n = rel_prefix ? strlen(rel_prefix) : 0;
	while (n > 0 && rel_prefix[n - 1] == '/')
		n--;
	if (!l || n == 0)
		return false;
	library_writer_t *w = writer_open(l, 100, false); /* the UI thread's: a scan holds the database across its batches */
	if (!w)
		return false;
	sqlite3_stmt *f[F_COUNT] = {0};
	bool ok = true;
	for (int i = 0; ok && i < F_COUNT; i++)
		ok = sqlite3_prepare_v2(w->db, forget_sql[i], -1, &f[i], NULL) == SQLITE_OK;
	if (!ok)
		log_db(w->db, "forget prepare");
	ok = ok && library_writer_begin(w);
	if (ok) {
		ok = forget_rows(w, f, rel_prefix, n, gone_albums ? &gone : NULL, &ngone);
		if (ok)
			ok = library_writer_commit(w);
		if (!ok)
			exec(w, "ROLLBACK");
	}
	if (!ok && busy)
		*busy = (sqlite3_errcode(w->db) & 0xff) == SQLITE_BUSY;
	for (int i = 0; i < F_COUNT; i++)
		sqlite3_finalize(f[i]);
	library_writer_close(w);
	if (!ok) {
		library_free_paths(gone, ngone);
		return false;
	}
	if (gone_albums)
		*gone_albums = gone;
	if (n_gone)
		*n_gone = ngone;
	return true;
}

/* --- the moves a scan found (follow_moved) ------------------------------------- */

static bool add_pair(char ***olds, char ***news, size_t *n, size_t *cap, const char *old_id, size_t old_len,
					 const char *new_id);

void library_moves_free(lib_moves_t *m) {
	if (!m)
		return;
	library_free_paths(m->olds, m->n);
	library_free_paths(m->news, m->n);
	library_free_paths(m->old_ids, m->n_ids);
	library_free_paths(m->new_ids, m->n_ids);
	memset(m, 0, sizeof *m);
}

/* Column i byte for byte, malloc'd. */
static char *col_dup(sqlite3_stmt *s, int i) {
	const void *t = sqlite3_column_blob(s, i);
	size_t n = (size_t)sqlite3_column_bytes(s, i);
	char *p = malloc(n + 1);
	if (p) {
		if (n)
			memcpy(p, t, n);
		p[n] = '\0';
	}
	return p;
}

bool library_moves(library_t *l, lib_moves_t *out) {
	memset(out, 0, sizeof *out);
	int64_t there = 0;
	if (!l || int_query(l->db, "SELECT count(*) FROM main.sqlite_schema WHERE name = 'moves'", &there) != SQLITE_OK ||
		!there)
		return false;
	sqlite3_stmt *s = NULL;
	bool ok = sqlite3_prepare_v2(l->db, "SELECT batch, kind, old, new FROM main.moves", -1, &s, NULL) == SQLITE_OK;
	int rc = SQLITE_DONE;
	size_t cap = 0, cap_ids = 0;
	while (ok && (rc = sqlite3_step(s)) == SQLITE_ROW) {
		out->batch = sqlite3_column_int64(s, 0);
		int k = sqlite3_column_int(s, 1);
		if (k != 0 && k != 1)
			continue;
		char *old = col_dup(s, 2), *new = col_dup(s, 3);
		ok = old && new &&
			 (k == 0 ? add_pair(&out->olds, &out->news, &out->n, &cap, old, strlen(old), new)
					 : add_pair(&out->old_ids, &out->new_ids, &out->n_ids, &cap_ids, old, strlen(old), new));
		free(old);
		free(new);
	}
	ok = ok && rc == SQLITE_DONE;
	if (!ok) {
		log_db(l->db, "moved files");
		library_moves_free(out);
	}
	sqlite3_finalize(s);
	return ok && (out->n > 0 || out->n_ids > 0);
}

bool library_moves_taken(library_t *l, const lib_moves_t *m) {
	sqlite3 *db = NULL; /* a plain connection: a writer prepares all a scan needs */
	bool ok = sqlite3_open_v2(l->db_path, &db, SQLITE_OPEN_READWRITE, NULL) == SQLITE_OK;
	if (ok) {
		char sql[80];
		sqlite3_busy_timeout(db, 100);
		snprintf(sql, sizeof sql, "DELETE FROM moves WHERE batch = %lld", (long long)m->batch);
		ok = sqlite3_exec(db, sql, NULL, NULL, NULL) == SQLITE_OK;
	}
	if (!ok)
		log_db(db, "moved files taken");
	sqlite3_close(db);
	return ok;
}

int library_book_of(library_t *l, const char *rel, char *key, size_t cap) {
	sqlite3_stmt *s = NULL;
	if (!l || !rel)
		return 0;
	int rc = sqlite3_prepare_v2(l->db, "SELECT path FROM main.tracks WHERE album_id = (SELECT album_id FROM"
		" main.tracks WHERE path = ?1 AND is_book = 1) AND is_book = 1 ORDER BY disc, number, path LIMIT 1", -1, &s, NULL);
	if (rc == SQLITE_OK) {
		sqlite3_bind_text(s, 1, rel, -1, SQLITE_STATIC);
		rc = sqlite3_step(s);
	}
	int got = rc == SQLITE_DONE ? 0 : rc == SQLITE_ROW ? (size_t)sqlite3_column_bytes(s, 0) < cap : -1;
	if (got > 0)
		snprintf(key, cap, "%s", (const char *)sqlite3_column_text(s, 0));
	else if (got < 0)
		log_db(l->db, "book of a file");
	sqlite3_finalize(s);
	return got;
}

bool library_playlist_paths(library_t *l, char ***out, size_t *n) {
	*out = NULL;
	*n = 0;
	sqlite3_stmt *s = NULL;
	if (!l || sqlite3_prepare_v2(l->db, "SELECT path FROM main.playlists ORDER BY path", -1, &s, NULL) != SQLITE_OK) {
		if (l)
			log_db(l->db, "playlists");
		return false;
	}
	size_t cap = 0;
	bool ok = true;
	int rc;
	while (ok && (rc = sqlite3_step(s)) == SQLITE_ROW) {
		if (*n == cap) {
			char **v = realloc(*out, (cap = cap ? cap * 2 : 16) * sizeof *v);
			if (!(ok = v != NULL))
				break;
			*out = v;
		}
		char *rel = col_dup(s, 0);
		ok = rel && ((*out)[*n] = join_path(l->root, rel)) != NULL;
		*n += ok;
		free(rel);
	}
	if (ok && rc != SQLITE_DONE) {
		log_db(l->db, "playlists");
		ok = false;
	}
	sqlite3_finalize(s);
	return ok;
}

/* --- following a moved path (Files' Rename and Move) ------------------------ */

/* The statements below number their parameters alike (move_bind): ?1 the old path, ?2 and ?3 the bounds of the paths
 * under it ("<old>/" up to "<old>0"), ?4 the new path, ?5 the byte after the old path in a path under it (1-based),
 * ?6 the new path's folder, ?7 and ?8 the bounds under the new path. A path moved is the new one and what followed
 * the old one in it, byte for byte. */
#define MOVE_OLD "(path = ?1 OR (path >= ?2 AND path < ?3))"
#define MOVE_NEW "(path = ?4 OR (path >= ?7 AND path < ?8))"
#define MOVED(col) "?4 || CAST(substr(CAST(" col " AS BLOB), ?5) AS TEXT)"

enum {
	M_STALE_ALBUMS,
	M_DEL_STALE,
	M_DEL_STALE_PLAYLISTS,
	M_TRACKS,
	M_REREAD,
	M_REREAD_ALL,
	M_MARKS,
	M_PLAYLISTS,
	M_PLAYLIST_NAME,
	M_ALBUMS,
	M_SPLIT,
	M_BIND_COUNT, /* the ones above take the move's parameters */
	M_ALBUM_FOLDERS = M_BIND_COUNT,
	M_ALBUM_TAGS,
	M_OTHER,
	M_JOIN,
	M_DEL_ALBUM,
	M_SET_ALBUM,
	M_COUNT
};
static const char *const move_sql[M_COUNT] = {
	/* What is at the new path already, and not moving, is a leftover of files gone. */
	[M_STALE_ALBUMS] = "SELECT DISTINCT album_id FROM tracks WHERE " MOVE_NEW " AND NOT " MOVE_OLD,
	[M_DEL_STALE] = "DELETE FROM tracks WHERE " MOVE_NEW " AND NOT " MOVE_OLD,
	[M_DEL_STALE_PLAYLISTS] = "DELETE FROM playlists WHERE " MOVE_NEW " AND NOT " MOVE_OLD,
	[M_TRACKS] = "UPDATE tracks SET path = " MOVED("path") ", folder = CASE WHEN path = ?1 THEN ?6 ELSE "
				 MOVED("folder") " END WHERE " MOVE_OLD,
	/* A file moved on its own: its title may come from its name, its album from its folder. */
	[M_REREAD] = "UPDATE tracks SET mtime = -1 WHERE path = ?4",
	/* Everything moved, when the move changes what its path says of a book (lib_is_book; is_book is stored). */
	[M_REREAD_ALL] = "UPDATE tracks SET mtime = -1 WHERE " MOVE_NEW,
	[M_MARKS] = "UPDATE track_marks SET path = " MOVED("path") " WHERE " MOVE_OLD,
	[M_PLAYLISTS] = "UPDATE playlists SET path = " MOVED("path") " WHERE " MOVE_OLD,
	[M_PLAYLIST_NAME] = "UPDATE playlists SET name = ?9, name_key = ?10 WHERE path = ?4",
	/* The folder albums ("f\x1f" identities) of the tracks moved. */
	[M_ALBUMS] = "SELECT DISTINCT album_id FROM tracks WHERE " MOVE_NEW " AND album_id IN"
				 " (SELECT id FROM albums WHERE substr(identity, 1, 2) = 'f' || char(31))",
	[M_SPLIT] = "UPDATE tracks SET mtime = -1 WHERE album_id = ?9 AND " MOVE_NEW,
	[M_ALBUM_FOLDERS] = "SELECT count(DISTINCT folder), min(folder) FROM tracks WHERE album_id = ?1",
	/* The album tag its identity was made with: an untagged track that joined it has none. */
	[M_ALBUM_TAGS] = "SELECT a.identity, t.album, t.album_artist FROM albums a JOIN tracks t ON t.album_id = a.id"
					 " WHERE a.id = ?1 ORDER BY t.album DESC LIMIT 1",
	/* Another album with the identity, and whether it has tracks (once the leftovers went). */
	[M_OTHER] = "SELECT id, EXISTS(SELECT 1 FROM tracks WHERE album_id = albums.id) FROM albums"
				" WHERE identity = ?1 AND id <> ?2",
	[M_JOIN] = "UPDATE tracks SET album_id = ?2 WHERE album_id = ?1",
	[M_DEL_ALBUM] = "DELETE FROM albums WHERE id = ?1",
	[M_SET_ALBUM] = "UPDATE albums SET identity = ?2, title = ?3, title_key = ?4 WHERE id = ?1",
};

/* A moved path's parts, as move_sql binds them (the strings are the move's own). */
typedef struct {
	const char *old_rel, *new_rel;
	size_t n_old, n_new;
	char *bounds; /* old_lo, old_hi, new_lo, new_hi, new_parent */
	const char *old_lo, *old_hi, *new_lo, *new_hi, *new_parent;
} move_t;

static void move_bind(sqlite3_stmt *s, const move_t *m) {
	int n = sqlite3_bind_parameter_count(s);
	const char *text[] = {m->old_rel, m->old_lo, m->old_hi, m->new_rel, NULL, m->new_parent, m->new_lo, m->new_hi};
	const int len[] = {(int)m->n_old, -1, -1, (int)m->n_new, 0, -1, -1, -1};
	for (int i = 0; i < n && i < 8; i++) {
		if (i == 4)
			sqlite3_bind_int64(s, 5, (int64_t)m->n_old + 1);
		else
			sqlite3_bind_text(s, i + 1, text[i], len[i], SQLITE_STATIC);
	}
}

/* The album ids a select gives, into ids. */
static bool select_ids(library_writer_t *w, sqlite3_stmt *s, ids_t *ids) {
	int rc;
	bool ok = true;
	while (ok && (rc = sqlite3_step(s)) == SQLITE_ROW)
		ok = ids_add(ids, sqlite3_column_int64(s, 0), true);
	if (ok && rc != SQLITE_DONE) {
		log_db(w->db, "moved albums");
		ok = false;
	}
	done(s);
	return ok;
}

/* The pair of identities, appended (each array grown to *cap). */
static bool add_pair(char ***olds, char ***news, size_t *n, size_t *cap, const char *old_id, size_t old_len,
					 const char *new_id) {
	if (*n == *cap) {
		size_t ncap = *cap ? *cap * 2 : 8;
		char **o = realloc(*olds, ncap * sizeof *o);
		if (o)
			*olds = o;
		char **nw = o ? realloc(*news, ncap * sizeof *nw) : NULL;
		if (!nw)
			return false;
		*news = nw;
		*cap = ncap;
	}
	char *a = malloc(old_len + 1), *b = strdup(new_id);
	if (!a || !b) {
		free(a);
		free(b);
		return false;
	}
	memcpy(a, old_id, old_len);
	a[old_len] = '\0';
	(*olds)[*n] = a;
	(*news)[*n] = b;
	(*n)++;
	return true;
}

/* A moved folder album: its identity from its folder now, when its tracks are all in one (else the tracks moved are
 * re-read by the next scan, which puts them in their own); another album with that identity is a leftover, its tracks
 * joining this one. The pair changed into olds/news (when they are not NULL). */
static bool move_album(library_writer_t *w, sqlite3_stmt **f, const move_t *m, int64_t id, char ***olds,
					   char ***news, size_t *n, size_t *cap) {
	sqlite3_stmt *s = f[M_ALBUM_FOLDERS];
	sqlite3_bind_int64(s, 1, id);
	if (sqlite3_step(s) != SQLITE_ROW) {
		log_db(w->db, "moved album");
		done(s);
		return false;
	}
	int64_t folders = sqlite3_column_int64(s, 0);
	const char *t = (const char *)sqlite3_column_text(s, 1);
	char *folder = folders == 1 ? strdup(t ? t : "") : NULL;
	done(s);
	if (folders == 0) /* gone: a leftover another album took in */
		return true;
	if (folders > 1) {
		s = f[M_SPLIT];
		move_bind(s, m);
		sqlite3_bind_int64(s, 9, id);
		return run(w, s);
	}
	if (!folder)
		return false;

	s = f[M_ALBUM_TAGS];
	sqlite3_bind_int64(s, 1, id);
	int rc = sqlite3_step(s);
	bool ok = rc == SQLITE_ROW || rc == SQLITE_DONE;
	if (!ok)
		log_db(w->db, "moved album");
	char *identity = NULL, *old_id = NULL, *title = NULL;
	size_t old_len = 0;
	if (rc == SQLITE_ROW) {
		const char *album = (const char *)sqlite3_column_text(s, 1);
		const char *album_artist = (const char *)sqlite3_column_text(s, 2);
		album = album ? album : "";
		album_artist = album_artist ? album_artist : "";
		/* Made and titled as album_of: titled with the album tag, else the folder's name (the root's own for the
		 * root). */
		size_t icap = strlen(album) + strlen(album_artist) + strlen(folder) + 8;
		const char *slash = strrchr(folder, '/');
		const char *folder_name = folder[0] ? (slash ? slash + 1 : folder) : w->root_name;
		identity = malloc(icap);
		title = strdup(album[0] ? album : folder_name);
		old_len = (size_t)sqlite3_column_bytes(s, 0);
		old_id = malloc(old_len + 1);
		ok = identity && title && old_id;
		if (ok) {
			lib_album_identity(album, album_artist, folder, identity, icap);
			memcpy(old_id, sqlite3_column_blob(s, 0), old_len);
			old_id[old_len] = '\0';
		}
	}
	done(s);
	free(folder);
	if (!ok || !identity || (old_len == strlen(identity) && memcmp(old_id, identity, old_len) == 0)) {
		free(identity);
		free(old_id);
		free(title);
		return ok;
	}

	s = f[M_OTHER];
	bind_text(s, 1, identity);
	sqlite3_bind_int64(s, 2, id);
	rc = sqlite3_step(s);
	int64_t other = rc == SQLITE_ROW ? sqlite3_column_int64(s, 0) : 0;
	bool live = rc == SQLITE_ROW && sqlite3_column_int64(s, 1) != 0;
	done(s);
	if (rc != SQLITE_ROW && rc != SQLITE_DONE) {
		log_db(w->db, "moved album");
		ok = false;
	}
	if (ok && live) {
		/* The folder's own album, with tracks still there: the moved tracks join it, which keeps its id, cover
		 * and identity (no pair: user.db's rows for it stand). */
		s = f[M_JOIN];
		sqlite3_bind_int64(s, 1, id);
		sqlite3_bind_int64(s, 2, other);
		ok = run(w, s);
		s = f[M_DEL_ALBUM];
		sqlite3_bind_int64(s, 1, id);
		ok = ok && run(w, s) && refresh_album(w, other);
		free(identity);
		free(old_id);
		free(title);
		return ok;
	}
	if (ok && other) { /* a leftover with no tracks: this album takes its identity */
		s = f[M_DEL_ALBUM];
		sqlite3_bind_int64(s, 1, other);
		ok = run(w, s);
	}
	if (ok) {
		char key[KEY_CAP];
		lib_sortkey(title, w->strip, key, sizeof key);
		s = f[M_SET_ALBUM];
		sqlite3_bind_int64(s, 1, id);
		bind_text(s, 2, identity);
		bind_text(s, 3, title);
		bind_text(s, 4, key);
		ok = run(w, s);
	}
	ok = ok && (!olds || add_pair(olds, news, n, cap, old_id, old_len, identity));
	free(identity);
	free(old_id);
	free(title);
	return ok;
}

/* What lib_is_book makes of a track under the folder rel[0..n) by its path alone ("Audiobooks/" first, any case). */
static bool book_under(const char *rel, size_t n) {
	char *p = malloc(n + 3);
	if (!p)
		return false;
	memcpy(p, rel, n);
	memcpy(p + n, "/x", 3);
	bool book = lib_is_book(p, NULL);
	free(p);
	return book;
}

/* The body of library_paths_moved, inside its transaction. */
static bool move_rows(library_writer_t *w, sqlite3_stmt **f, const move_t *m, char ***olds, char ***news,
					  size_t *n) {
	for (int i = 0; i < M_BIND_COUNT; i++)
		move_bind(f[i], m);
	ids_t stale = {0}, albums = {0};
	bool ok = select_ids(w, f[M_STALE_ALBUMS], &stale);
	bool book_changed = book_under(m->old_rel, m->n_old) != book_under(m->new_rel, m->n_new);
	ok = ok && run(w, f[M_DEL_STALE]) && run(w, f[M_DEL_STALE_PLAYLISTS]) && run(w, f[M_TRACKS]) &&
		 run(w, f[M_REREAD]) && (!book_changed || run(w, f[M_REREAD_ALL])) && run(w, f[M_MARKS]) &&
		 run(w, f[M_PLAYLISTS]);
	if (ok) { /* a playlist file itself renamed: its name */
		char name[sizeof(((lib_playlist_t *)0)->name)], key[KEY_CAP];
		playlist_name(w, m->new_rel, name, sizeof name, key, sizeof key);
		bind_text(f[M_PLAYLIST_NAME], 9, name);
		bind_text(f[M_PLAYLIST_NAME], 10, key);
		ok = run(w, f[M_PLAYLIST_NAME]);
	}
	ok = ok && select_ids(w, f[M_ALBUMS], &albums);
	size_t cap = 0;
	for (size_t i = 0; ok && i < albums.n; i++)
		ok = move_album(w, f, m, albums.v[i], olds, news, n, &cap);
	ok = ok && run(w, w->s[W_DELETE_ALBUMS]) && run(w, w->s[W_DELETE_ARTISTS]);
	for (size_t i = 0; ok && i < stale.n; i++)
		ok = refresh_album(w, stale.v[i]);
	free(stale.v);
	free(albums.v);
	return ok;
}

/* rel without its trailing slashes: its length. */
static size_t rel_len(const char *rel) {
	size_t n = rel ? strlen(rel) : 0;
	while (n > 0 && rel[n - 1] == '/')
		n--;
	return n;
}

/* Whether the first n bytes of a are b's first or a folder above it. */
static bool at_or_above(const char *a, size_t na, const char *b, size_t nb) {
	return na <= nb && memcmp(a, b, na) == 0 && (na == nb || b[na] == '/');
}

/* What scans noted of the paths moved goes along: in fresh, and in the moves that wait. */
static bool move_followed(library_writer_t *w, const move_t *m) {
	static const char *const sql[] = {
		"DELETE FROM fresh WHERE " MOVE_NEW,
		"UPDATE fresh SET path = " MOVED("path") " WHERE " MOVE_OLD,
		"UPDATE moves SET new = " MOVED("new") " WHERE kind = 0 AND (new = ?1 OR (new >= ?2 AND new < ?3))",
		/* Onto a path that same batch left: no plain move any more (keeps new disjoint from old). */
		"DELETE FROM moves WHERE kind = 0 AND new IN (SELECT old FROM moves WHERE kind = 0)",
	};
	int there = follows(w);
	bool ok = there >= 0;
	for (size_t i = 0; ok && there && i < sizeof sql / sizeof sql[0]; i++) {
		sqlite3_stmt *s = NULL;
		if ((ok = sqlite3_prepare_v2(w->db, sql[i], -1, &s, NULL) == SQLITE_OK)) {
			move_bind(s, m);
			ok = sqlite3_step(s) == SQLITE_DONE;
		}
		if (!ok)
			log_db(w->db, "moved files that wait");
		sqlite3_finalize(s);
	}
	return ok;
}

bool library_paths_moved(library_t *l, const char *old_rel, const char *new_rel, char ***old_ids, char ***new_ids,
						 size_t *n_ids, bool *busy) {
	char **olds = NULL, **news = NULL;
	size_t n = 0;
	bool want = old_ids && new_ids && n_ids; /* the pairs */
	if (old_ids)
		*old_ids = NULL;
	if (new_ids)
		*new_ids = NULL;
	if (n_ids)
		*n_ids = 0;
	if (busy)
		*busy = false;
	move_t m = {.old_rel = old_rel, .new_rel = new_rel, .n_old = rel_len(old_rel), .n_new = rel_len(new_rel)};
	if (!l || m.n_old == 0 || m.n_new == 0)
		return false;
	if (m.n_old == m.n_new && memcmp(old_rel, new_rel, m.n_old) == 0)
		return true; /* nothing moves */
	if (at_or_above(old_rel, m.n_old, new_rel, m.n_new) || at_or_above(new_rel, m.n_new, old_rel, m.n_old))
		return false;
	size_t pn = m.n_new;
	while (pn > 0 && new_rel[pn - 1] != '/')
		pn--;
	pn = pn > 0 ? pn - 1 : 0;
	size_t ob = m.n_old + 2, nb = m.n_new + 2;
	if (!(m.bounds = malloc(2 * ob + 2 * nb + pn + 1)))
		return false;
	char *p = m.bounds;
	const char *src[2] = {old_rel, new_rel};
	size_t len[2] = {m.n_old, m.n_new};
	char *lo[2], *hi[2];
	for (int k = 0; k < 2; k++) {
		lo[k] = p;
		hi[k] = p + len[k] + 2;
		memcpy(lo[k], src[k], len[k]);
		memcpy(hi[k], src[k], len[k]);
		lo[k][len[k]] = '/';
		hi[k][len[k]] = '/' + 1;
		lo[k][len[k] + 1] = hi[k][len[k] + 1] = '\0';
		p += 2 * (len[k] + 2);
	}
	memcpy(p, new_rel, pn);
	p[pn] = '\0';
	m.old_lo = lo[0], m.old_hi = hi[0], m.new_lo = lo[1], m.new_hi = hi[1], m.new_parent = p;

	library_writer_t *w = writer_open(l, 100, false); /* the UI thread's, as library_forget_prefix */
	if (!w) {
		free(m.bounds);
		return false;
	}
	sqlite3_stmt *f[M_COUNT] = {0};
	bool ok = true;
	for (int i = 0; ok && i < M_COUNT; i++)
		ok = sqlite3_prepare_v2(w->db, move_sql[i], -1, &f[i], NULL) == SQLITE_OK;
	if (!ok)
		log_db(w->db, "move prepare");
	ok = ok && library_writer_begin(w);
	if (ok) {
		ok = move_rows(w, f, &m, want ? &olds : NULL, &news, &n) && move_followed(w, &m);
		if (ok)
			ok = library_writer_commit(w);
		if (!ok)
			exec(w, "ROLLBACK");
	}
	if (!ok && busy)
		*busy = (sqlite3_errcode(w->db) & 0xff) == SQLITE_BUSY;
	for (int i = 0; i < M_COUNT; i++)
		sqlite3_finalize(f[i]);
	library_writer_close(w);
	free(m.bounds);
	if (!ok || !want) {
		library_free_paths(olds, n);
		library_free_paths(news, n);
		return ok;
	}
	*old_ids = olds;
	*new_ids = news;
	*n_ids = n;
	return true;
}

/* --- the covers a playlist's row shows --------------------------------------- */

/* The playlist at rel's first distinct albums among its first PLAYLIST_COVER_SCAN entries (as the Playlist page picks
 * them: one cover is shown once, and an album without one once, by its title; entries the library does not have are
 * passed over), in the covers column's form. Only the file's start is read. False when it cannot be read. */
static bool playlist_covers_text(library_writer_t *w, const char *rel, char *out, size_t cap) {
	char file[1100];
	plfile_t p;
	snprintf(file, sizeof file, "%s/%s", w->root, rel);
	bool ok = plfile_load_head(file, w->root, PLAYLIST_COVER_SCAN, &p) == PL_OK;
	struct {
		char title[128], cover[17];
	} seen[LIB_PLAYLIST_COVERS];
	size_t n = 0, len = 0, skip = strlen(w->root) + 1;
	out[0] = '\0';
	sqlite3_stmt *s = w->s[W_PLAYLIST_TRACK];
	for (size_t i = 0; ok && i < p.n && n < LIB_PLAYLIST_COVERS; i++) {
		bind_text(s, 1, p.entries[i] + skip);
		if (sqlite3_step(s) == SQLITE_ROW) {
			char title[128], cover[17];
			col_text(s, 0, title, sizeof title);
			col_text(s, 1, cover, sizeof cover);
			bool dup = false;
			for (size_t k = 0; k < n && !dup; k++) {
				bool covers = seen[k].cover[0] && cover[0];
				dup = strcmp(covers ? seen[k].cover : seen[k].title, covers ? cover : title) == 0;
			}
			if (!dup) {
				snprintf(seen[n].title, sizeof seen[n].title, "%s", title);
				snprintf(seen[n].cover, sizeof seen[n].cover, "%s", cover);
				n++;
				len += (size_t)snprintf(out + len, cap - len, "%s%s:%x", len ? " " : "", cover,
										(unsigned)sqlite3_column_int64(s, 2));
			}
		}
		done(s);
	}
	plfile_free(&p);
	return ok;
}

/* Writes the row's covers when they differ from old (NULL: none worked out yet). A failure is logged: the next scan
 * works them out again. */
static void update_playlist_covers(library_writer_t *w, int64_t id, const char *rel, const char *old) {
	char text[LIB_PLAYLIST_COVERS * 28];
	if (!playlist_covers_text(w, rel, text, sizeof text) || (old && strcmp(old, text) == 0))
		return;
	sqlite3_stmt *s = w->s[W_PLAYLIST_COVERS];
	sqlite3_bind_int64(s, 1, id);
	bind_text(s, 2, text);
	run(w, s);
}

void library_writer_playlist_covers(library_writer_t *w, const atomic_bool *cancel) {
	int64_t after = 0;
	while (w && !atomic_load(cancel)) {
		sqlite3_stmt *s = w->s[W_PLAYLIST_NEXT];
		sqlite3_bind_int64(s, 1, after);
		int rc = sqlite3_step(s);
		if (rc != SQLITE_ROW) {
			if (rc != SQLITE_DONE)
				log_db(w->db, "playlist covers");
			done(s);
			return;
		}
		after = sqlite3_column_int64(s, 0);
		char rel[1024], old[LIB_PLAYLIST_COVERS * 28];
		col_key(s, 1, rel, sizeof rel); /* a file's path: not made NFC or valid UTF-8 */
		col_text(s, 2, old, sizeof old);
		bool had = sqlite3_column_type(s, 2) != SQLITE_NULL;
		done(s);
		if (rel[0])
			update_playlist_covers(w, after, rel, had ? old : NULL);
	}
}

/* --- the playlists row after a plfile change -------------------------------- */

/* abs_path under the library's root as a relative path, or NULL. */
static const char *rel_of(const library_t *l, const char *abs_path) {
	size_t rl = strlen(l->root);
	if (!abs_path || strncmp(abs_path, l->root, rl) != 0 || abs_path[rl] != '/' || !abs_path[rl + 1])
		return NULL;
	return abs_path + rl + 1;
}

/* One statement of sql on w's connection (autocommit, waiting up to the busy timeout), binding the texts then the
 * integers given; true when it ran. */
static bool run_once(library_writer_t *w, const char *sql, int ntext, const char *const *text, int nint,
					 const int64_t *num) {
	sqlite3_stmt *s = NULL;
	if (sqlite3_prepare_v2(w->db, sql, -1, &s, NULL) != SQLITE_OK) {
		log_db(w->db, "playlist row");
		return false;
	}
	for (int i = 0; i < ntext; i++)
		bind_text(s, i + 1, text[i]);
	for (int i = 0; i < nint; i++)
		sqlite3_bind_int64(s, ntext + i + 1, num[i]);
	int rc = sqlite3_step(s);
	if (rc != SQLITE_DONE && rc != SQLITE_ROW)
		log_db(w->db, "playlist row");
	sqlite3_finalize(s);
	return rc == SQLITE_DONE || rc == SQLITE_ROW;
}

/* How one change went: done, waiting for a busy database (a scan holds it across batches), or failed. */
typedef enum { PL_APPLIED, PL_BUSY, PL_FAILED } pl_result_t;

/* A short-lived writer that gives up on a busy database after 100 ms: the UI thread must not stall. */
static library_writer_t *playlist_writer(library_t *l) {
	return writer_open(l, 100, false);
}

static bool db_busy(const library_writer_t *w) {
	return (sqlite3_errcode(w->db) & 0xff) == SQLITE_BUSY;
}

/* The rows saved by the UI have seen 0: a running scan's delete-unseen spares them (W_DELETE_UNSEEN_PLAYLISTS),
 * and the next scan's start ages them (library_writer_new_scan_id). */
static pl_result_t apply_saved(library_t *l, const char *abs_path, int64_t *id_out) {
	const char *rel = rel_of(l, abs_path);
	struct stat st;
	if (!rel || lstat(abs_path, &st) != 0 || !S_ISREG(st.st_mode))
		return PL_FAILED;
	library_writer_t *w = playlist_writer(l);
	if (!w)
		return PL_FAILED;
	pl_result_t r = PL_FAILED;
	if (library_writer_put_playlist(w, rel, (int64_t)st.st_mtime, (int64_t)st.st_size, 0)) {
		sqlite3_stmt *s = NULL;
		if (sqlite3_prepare_v2(w->db, "SELECT id FROM playlists WHERE path = ?1", -1, &s, NULL) == SQLITE_OK) {
			bind_text(s, 1, rel);
			if (sqlite3_step(s) == SQLITE_ROW) {
				*id_out = sqlite3_column_int64(s, 0);
				r = PL_APPLIED;
			}
		}
		sqlite3_finalize(s);
		if (r == PL_APPLIED)
			update_playlist_covers(w, *id_out, rel, NULL);
	} else if (db_busy(w)) {
		r = PL_BUSY;
	}
	library_writer_close(w);
	return r;
}

static pl_result_t apply_renamed(library_t *l, int64_t id, const char *new_abs_path) {
	const char *rel = rel_of(l, new_abs_path);
	struct stat st;
	if (!rel || lstat(new_abs_path, &st) != 0 || !S_ISREG(st.st_mode))
		return PL_FAILED;
	library_writer_t *w = playlist_writer(l);
	if (!w)
		return PL_FAILED;
	char name[sizeof(((lib_playlist_t *)0)->name)], key[KEY_CAP];
	playlist_name(w, rel, name, sizeof name, key, sizeof key);
	const char *text[] = {rel, name, key};
	const int64_t num[] = {(int64_t)st.st_mtime, (int64_t)st.st_size, id};
	/* A row a scan already made for the new path goes; this one takes its place. */
	bool ok = exec(w, "BEGIN IMMEDIATE") &&
			  run_once(w, "DELETE FROM playlists WHERE path = ?1 AND id <> ?2", 1, text, 1, &num[2]) &&
			  run_once(w,
					   "UPDATE playlists SET path = ?1, name = ?2, name_key = ?3, mtime = ?4, size = ?5, seen = 0"
					   " WHERE id = ?6",
					   3, text, 3, num) &&
			  sqlite3_changes(w->db) == 1 && exec(w, "COMMIT");
	bool busy = !ok && db_busy(w);
	if (!ok)
		exec(w, "ROLLBACK");
	library_writer_close(w);
	return ok ? PL_APPLIED : busy ? PL_BUSY : PL_FAILED;
}

static pl_result_t apply_removed(library_t *l, int64_t id) {
	library_writer_t *w = playlist_writer(l);
	if (!w)
		return PL_FAILED;
	bool ok = run_once(w, "DELETE FROM playlists WHERE id = ?1", 0, NULL, 1, &id);
	bool busy = !ok && db_busy(w);
	library_writer_close(w);
	return ok ? PL_APPLIED : busy ? PL_BUSY : PL_FAILED;
}

/* Queues a change (path copied; a saved path already queued is not queued again, unless a rename or a removal
 * queued after it would then undo the later save). */
static bool pend(library_t *l, int op, int64_t id, const char *path) {
	for (size_t i = l->npending; op == PEND_SAVED && i-- > 0 && l->pending[i].op == PEND_SAVED;)
		if (strcmp(l->pending[i].path, path) == 0)
			return true;
	if (l->npending == l->pending_cap) {
		size_t nc = l->pending_cap ? l->pending_cap * 2 : 4;
		pending_pl_t *v = realloc(l->pending, nc * sizeof *v);
		if (!v)
			return false;
		l->pending = v;
		l->pending_cap = nc;
	}
	char *copy = path ? strdup(path) : NULL;
	if (path && !copy)
		return false;
	l->pending[l->npending++] = (pending_pl_t){.op = op, .id = id, .path = copy};
	return true;
}

bool library_playlist_retry_pending(library_t *l) {
	if (!l)
		return false;
	size_t keep = 0;
	bool busy = false;
	for (size_t i = 0; i < l->npending; i++) {
		pending_pl_t *e = &l->pending[i];
		pl_result_t r = PL_BUSY;
		if (!busy) {
			int64_t id;
			r = e->op == PEND_SAVED ? apply_saved(l, e->path, &id)
				: e->op == PEND_RENAMED ? apply_renamed(l, e->id, e->path)
										: apply_removed(l, e->id);
		}
		if (r == PL_BUSY) {
			busy = true; /* keep this and the rest, in order */
			l->pending[keep++] = *e;
		} else {
			free(e->path);
		}
	}
	l->npending = keep;
	return keep == 0;
}

int64_t library_playlist_saved(library_t *l, const char *abs_path) {
	if (!l || !abs_path)
		return 0;
	int64_t id = 0;
	pl_result_t r = l->npending && !library_playlist_retry_pending(l) ? PL_BUSY : apply_saved(l, abs_path, &id);
	if (r == PL_BUSY)
		return pend(l, PEND_SAVED, 0, abs_path) ? -1 : 0;
	return r == PL_APPLIED ? id : 0;
}

int64_t library_playlist_find(library_t *l, const char *name) {
	sqlite3_stmt *s = name ? query(l, Q_PLAYLIST_FIND) : NULL;
	if (!s)
		return 0;
	sqlite3_bind_text(s, 1, name, -1, SQLITE_STATIC);
	int64_t id = sqlite3_step(s) == SQLITE_ROW ? sqlite3_column_int64(s, 0) : 0;
	done(s);
	return id;
}

bool library_playlist_renamed(library_t *l, int64_t id, const char *new_abs_path) {
	if (!l || !new_abs_path)
		return false;
	pl_result_t r = l->npending && !library_playlist_retry_pending(l) ? PL_BUSY : apply_renamed(l, id, new_abs_path);
	if (r == PL_BUSY)
		return pend(l, PEND_RENAMED, id, new_abs_path);
	return r == PL_APPLIED;
}

bool library_playlist_removed(library_t *l, int64_t id) {
	if (!l)
		return false;
	pl_result_t r = l->npending && !library_playlist_retry_pending(l) ? PL_BUSY : apply_removed(l, id);
	if (r == PL_BUSY)
		return pend(l, PEND_REMOVED, id, NULL);
	return r == PL_APPLIED;
}

bool library_extinf(void *l, const char *abs, char *out, size_t cap) {
	lib_track_t t;
	if (!l || !abs || !out || cap == 0 || !library_track_by_path(l, abs, &t))
		return false;
	char text[sizeof t.artist + sizeof t.title + 4];
	const char *artist = strcmp(t.artist, UNKNOWN_ARTIST) == 0 ? "" : t.artist; /* a stand-in, not a tag */
	snprintf(text, sizeof text, "%s%s%s", artist, artist[0] && t.title[0] ? " - " : "", t.title);
	if (!text[0])
		return false;
	for (char *c = text; *c; c++)
		if ((unsigned char)*c < 0x20 || *c == 0x7F)
			*c = ' ';
	int n = snprintf(out, cap, "%llu,%s", (unsigned long long)((t.duration_ms + 500) / 1000), text);
	return n > 0 && (size_t)n < cap;
}

/* --- the cover pass's rows ------------------------------------------------ */

int library_writer_next_album(library_writer_t *w, int64_t after_id, lib_cover_album_t *out) {
	if (!w || !out)
		return -1;
	sqlite3_stmt *s = w->s[W_NEXT_ALBUM];
	sqlite3_bind_int64(s, 1, after_id);
	int rc = sqlite3_step(s);
	if (rc == SQLITE_ROW) {
		memset(out, 0, sizeof *out);
		out->id = sqlite3_column_int64(s, 0);
		col_text(s, 1, out->title, sizeof out->title);
		col_text(s, 2, out->cover_src, sizeof out->cover_src);
		out->cover_state = sqlite3_column_int(s, 3);
		col_text(s, 9, out->artist, sizeof out->artist);
		out->book = sqlite3_column_int(s, 10) != 0;
		/* The path byte for byte (a file name need not be valid UTF-8). */
		const char *path = (const char *)sqlite3_column_text(s, 4);
		size_t n = path ? (size_t)sqlite3_column_bytes(s, 4) : 0;
		if (path && n < sizeof out->track) {
			memcpy(out->track, path, n + 1);
			out->has_track = true;
			out->mtime = sqlite3_column_int64(s, 5);
			out->size = sqlite3_column_int64(s, 6);
			out->cover_offset = (uint64_t)sqlite3_column_int64(s, 7);
			out->cover_length = (uint32_t)sqlite3_column_int64(s, 8);
		}
	}
	done(s);
	if (rc == SQLITE_ROW)
		return 1;
	if (rc == SQLITE_DONE)
		return 0;
	log_db(w->db, "next album");
	return -1;
}

bool library_writer_album_count(library_writer_t *w, size_t *n) {
	if (!w || !n)
		return false;
	sqlite3_stmt *s = w->s[W_ALBUM_COUNT];
	bool ok = sqlite3_step(s) == SQLITE_ROW;
	if (ok)
		*n = (size_t)sqlite3_column_int64(s, 0);
	else
		log_db(w->db, "album count");
	done(s);
	return ok;
}

bool library_writer_set_cover(library_writer_t *w, int64_t album_id, const char *src, int state, uint32_t color) {
	if (!w || !src)
		return false;
	sqlite3_stmt *s = w->s[W_SET_COVER];
	sqlite3_bind_int64(s, 1, album_id);
	bind_text(s, 2, src);
	sqlite3_bind_int(s, 3, state);
	sqlite3_bind_int64(s, 4, color);
	return run(w, s);
}

bool library_writer_song_images(library_writer_t *w, int64_t album_id, lib_song_image_t **images, size_t *n) {
	if (!w || !images || !n)
		return false;
	*images = NULL;
	*n = 0;
	lib_song_image_t *v = NULL;
	size_t count = 0, cap = 0;
	bool ok = true;
	sqlite3_stmt *s = w->s[W_SONG_IMAGES];
	sqlite3_bind_int64(s, 1, album_id);
	int rc;
	while ((rc = sqlite3_step(s)) == SQLITE_ROW) {
		if (count == cap) {
			size_t ncap = cap ? cap * 2 : 4;
			lib_song_image_t *nv = realloc(v, ncap * sizeof *nv);
			if (!nv) {
				ok = false;
				break;
			}
			v = nv;
			cap = ncap;
		}
		lib_song_image_t *o = &v[count++];
		o->track_id = sqlite3_column_int64(s, 0);
		o->length = (uint32_t)sqlite3_column_int64(s, 1);
		col_text(s, 2, o->cover_src, sizeof o->cover_src);
		o->cover_state = sqlite3_column_int(s, 3);
	}
	done(s);
	if (ok && rc != SQLITE_DONE) {
		log_db(w->db, "song images");
		ok = false;
	}
	if (!ok) {
		free(v);
		return false;
	}
	*images = v;
	*n = count;
	return true;
}

bool library_writer_song_image(library_writer_t *w, int64_t album_id, const lib_song_image_t *image,
							   lib_cover_album_t *out) {
	if (!w || !image || !out)
		return false;
	memset(out, 0, sizeof *out);
	out->id = album_id;
	memcpy(out->cover_src, image->cover_src, sizeof out->cover_src);
	out->cover_state = image->cover_state;
	sqlite3_stmt *s = w->s[W_SONG_IMAGE];
	sqlite3_bind_int64(s, 1, image->track_id);
	int rc = sqlite3_step(s);
	if (rc == SQLITE_ROW) {
		const char *path = (const char *)sqlite3_column_text(s, 0); /* byte for byte, as an album's */
		size_t n = path ? (size_t)sqlite3_column_bytes(s, 0) : 0;
		if (path && n < sizeof out->track) {
			memcpy(out->track, path, n + 1);
			out->has_track = true;
		}
		out->mtime = sqlite3_column_int64(s, 1);
		out->size = sqlite3_column_int64(s, 2);
		out->cover_offset = (uint64_t)sqlite3_column_int64(s, 3);
		out->cover_length = (uint32_t)sqlite3_column_int64(s, 4);
	}
	done(s);
	if (rc == SQLITE_ROW)
		return true;
	log_db(w->db, "song image");
	return false;
}

bool library_writer_set_song_cover(library_writer_t *w, int64_t album_id, uint32_t length, const char *src, int state,
								   uint32_t color) {
	if (!w || !src)
		return false;
	sqlite3_stmt *s = w->s[W_SET_SONG_COVER];
	sqlite3_bind_int64(s, 1, album_id);
	sqlite3_bind_int64(s, 2, length);
	bind_text(s, 3, src);
	sqlite3_bind_int(s, 4, state);
	sqlite3_bind_int64(s, 5, color);
	return run(w, s);
}

bool library_writer_drop_song_cover(library_writer_t *w, int64_t album_id, uint32_t length) {
	if (!w)
		return false;
	sqlite3_stmt *s = w->s[W_DROP_SONG_COVER];
	sqlite3_bind_int64(s, 1, album_id);
	sqlite3_bind_int64(s, 2, length);
	return run(w, s);
}

bool library_writer_drop_album_song_covers(library_writer_t *w, int64_t album_id) {
	if (!w)
		return false;
	sqlite3_stmt *s = w->s[W_DROP_ALBUM_SONG_COVERS];
	sqlite3_bind_int64(s, 1, album_id);
	return run(w, s);
}

int library_writer_song_cover(library_writer_t *w, int64_t album_id, uint32_t length, char src[17], int *state) {
	if (!w)
		return -1;
	sqlite3_stmt *s = w->s[W_SONG_COVER];
	sqlite3_bind_int64(s, 1, album_id);
	sqlite3_bind_int64(s, 2, length);
	int rc = sqlite3_step(s);
	if (rc == SQLITE_ROW) {
		col_text(s, 0, src, 17);
		*state = sqlite3_column_int(s, 1);
	}
	done(s);
	if (rc == SQLITE_ROW || rc == SQLITE_DONE)
		return rc == SQLITE_ROW;
	log_db(w->db, "song cover");
	return -1;
}

int library_writer_folder_shared(library_writer_t *w, const char *track, int64_t album_id) {
	if (!w || !track)
		return -1;
	const char *slash = strrchr(track, '/');
	size_t n = slash ? (size_t)(slash - track) : 0, cap = n + 2;
	char *b = malloc(n + 1 + 2 * cap);
	if (!b)
		return -1;
	memcpy(b, track, n);
	b[n] = '\0';
	sqlite3_stmt *s = w->s[W_FOLDER_SHARED];
	bind_folder(s, b, b + n + 1, b + n + 1 + cap, cap);
	sqlite3_bind_int64(s, 4, album_id);
	int rc = sqlite3_step(s);
	done(s);
	free(b);
	if (rc == SQLITE_ROW || rc == SQLITE_DONE)
		return rc == SQLITE_ROW;
	log_db(w->db, "folder shared");
	return -1;
}

bool library_writer_drop_stale_song_covers(library_writer_t *w, int64_t album_id) {
	if (!w)
		return false;
	sqlite3_stmt *s = w->s[W_DROP_STALE_SONG_COVERS];
	sqlite3_bind_int64(s, 1, album_id);
	return run(w, s);
}

bool library_writer_drop_lost_song_covers(library_writer_t *w) {
	return w && run(w, w->s[W_DROP_LOST_SONG_COVERS]);
}

bool library_writer_retry_refused_covers(library_writer_t *w, int64_t gen) {
	if (!w)
		return false;
	sqlite3_stmt *s = w->s[W_RETRY_REFUSED];
	sqlite3_bind_int64(s, 1, gen);
	if (!run(w, s))
		return false;
	s = w->s[W_RETRY_REFUSED_SONGS];
	sqlite3_bind_int64(s, 1, gen);
	if (!run(w, s))
		return false;
	s = w->s[W_SET_COVER_GEN];
	sqlite3_bind_int64(s, 1, gen);
	return run(w, s);
}

bool library_writer_cover_keys(library_writer_t *w, lib_cover_key_t **keys, size_t *n) {
	if (!w || !keys || !n)
		return false;
	*keys = NULL;
	*n = 0;
	lib_cover_key_t *v = NULL;
	size_t count = 0, cap = 0;
	bool ok = true;
	sqlite3_stmt *s = w->s[W_COVER_KEYS];
	int rc;
	while ((rc = sqlite3_step(s)) == SQLITE_ROW) {
		if (count == cap) {
			size_t ncap = cap ? cap * 2 : 64;
			lib_cover_key_t *nv = realloc(v, ncap * sizeof *nv);
			if (!nv) {
				ok = false;
				break;
			}
			v = nv;
			cap = ncap;
		}
		col_text(s, 0, v[count++].hex, sizeof v->hex);
	}
	done(s);
	if (ok && rc != SQLITE_DONE) {
		log_db(w->db, "cover keys");
		ok = false;
	}
	if (!ok) {
		free(v);
		return false;
	}
	*keys = v;
	*n = count;
	return true;
}
