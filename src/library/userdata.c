#include "src/library/userdata.h"

#include "src/core/fsutil.h"
#include "src/core/utf8.h"
#include "third_party/sqlite/sqlite3.h"

#include <errno.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Version 2. Paths are relative to the root and kept byte for byte; an
 * album is its albums.identity. A favourite's added, a book's played_at and
 * a play's last only grow (LATEST below), so newest first holds even when
 * the clock goes backwards; paused_at is the caller's wall-clock seconds.
 * A schema change is a migration, never a rebuild: version 1 (no plays)
 * becomes 2 in one transaction, a new file is made as 2 directly. What
 * Part 4a added (the listening table, books.listened_ms) is made at every
 * open if missing (ensure_additions), so the version stays 2 and an older
 * build still opens the file; so are Part 4b's shows and episodes, and the
 * bookmarks. */
#define TABLES_1                                                                                     \
	"CREATE TABLE favourites(path TEXT PRIMARY KEY, added INTEGER NOT NULL);"                        \
	"CREATE TABLE favourite_albums(identity TEXT PRIMARY KEY, added INTEGER NOT NULL);"              \
	"CREATE TABLE books(key TEXT PRIMARY KEY, file TEXT NOT NULL, pos_ms INTEGER NOT NULL,"          \
	" paused_at INTEGER NOT NULL, finished INTEGER NOT NULL DEFAULT 0, played_at INTEGER NOT NULL);"
#define TABLES_2                                                                                     \
	"CREATE TABLE plays(path TEXT PRIMARY KEY, count INTEGER NOT NULL, last INTEGER NOT NULL);"      \
	"CREATE INDEX plays_last ON plays(last);"
#define SCHEMA_2 "BEGIN;" TABLES_1 TABLES_2 "PRAGMA user_version = 2;COMMIT;"
#define MIGRATE_1_TO_2 "BEGIN;" TABLES_2 "PRAGMA user_version = 2;COMMIT;"
#define SCHEMA_VERSION 2
#define TABLE_LISTENING                                                                              \
	"CREATE TABLE IF NOT EXISTS listening(day TEXT NOT NULL, kind INTEGER NOT NULL,"                 \
	" ms INTEGER NOT NULL, PRIMARY KEY(day, kind));"
/* placed orders the episodes with a place by when it was last set (a counter, as the clock may be wrong). The ids
 * are never used again (AUTOINCREMENT): the player's "pod:<id>" outlives its row. Files made before have tables
 * without it (an existing table cannot gain it); the player checks a row's file against the one it queued. */
#define TABLES_PODCASTS                                                                                        \
	"CREATE TABLE IF NOT EXISTS shows(id INTEGER PRIMARY KEY AUTOINCREMENT, feed TEXT NOT NULL UNIQUE,"         \
	" title TEXT NOT NULL, author TEXT NOT NULL, cover_url TEXT NOT NULL, cover_key TEXT NOT NULL,"            \
	" added INTEGER NOT NULL, checked INTEGER NOT NULL, speed INTEGER NOT NULL DEFAULT 0,"                     \
	" cover_failed TEXT NOT NULL DEFAULT '', subscribed INTEGER NOT NULL DEFAULT 1);"                          \
	"CREATE TABLE IF NOT EXISTS episodes(id INTEGER PRIMARY KEY AUTOINCREMENT, show INTEGER NOT NULL,"         \
	" guid TEXT NOT NULL, title TEXT NOT NULL, url TEXT NOT NULL, file TEXT NOT NULL DEFAULT '',"              \
	" published INTEGER NOT NULL, found INTEGER NOT NULL, played_at INTEGER NOT NULL DEFAULT 0,"               \
	" duration_ms INTEGER NOT NULL, size INTEGER NOT NULL, pos_ms INTEGER NOT NULL DEFAULT 0,"                 \
	" listened_ms INTEGER NOT NULL DEFAULT 0, played INTEGER NOT NULL DEFAULT 0, placed INTEGER NOT NULL"      \
	" DEFAULT 0, paused_at INTEGER NOT NULL DEFAULT 0, partial TEXT NOT NULL DEFAULT '', UNIQUE(show, guid));" \
	"CREATE INDEX IF NOT EXISTS episodes_show ON episodes(show, published);"

/* A book's bookmarks, and an episode's under "pod:<id>" (file ''). The trigger needs the episodes table, so this comes
 * after TABLES_PODCASTS; it is the one place that clears an episode's bookmarks, and a new episode never inherits an
 * old one's, even when an id is used again in a file made before they were AUTOINCREMENT. */
#define TABLE_BOOKMARKS                                                                                    \
	"CREATE TABLE IF NOT EXISTS bookmarks(id INTEGER PRIMARY KEY AUTOINCREMENT, key TEXT NOT NULL,"         \
	" file TEXT NOT NULL, pos_ms INTEGER NOT NULL, added INTEGER NOT NULL);"                               \
	"CREATE INDEX IF NOT EXISTS bookmarks_key ON bookmarks(key);"                                          \
	"CREATE TRIGGER IF NOT EXISTS episode_bookmarks AFTER DELETE ON episodes BEGIN"                        \
	" DELETE FROM bookmarks WHERE key = 'pod:' || OLD.id; END;"

/* A favourite's added (a book's played_at) is now, the parameter, or just
 * above the newest one when the clock is behind it, so that newest first
 * holds whatever the clock says. */
#define LATEST(now, column, table) "max(" now ", (SELECT coalesce(max(" column "), 0) + 1 FROM " table "))"
#define ADDED(table) LATEST("?2", "added", table)
#define BOOK_COLS "key, file, pos_ms, paused_at, played_at, finished"

enum {
	Q_IS_FAV,
	Q_ADD_FAV,
	Q_DEL_FAV,
	Q_LIST_FAV,
	Q_IS_ALBUM,
	Q_ADD_ALBUM,
	Q_DEL_ALBUM,
	Q_BOOK_GET,
	Q_BOOK_PUT,
	Q_BOOK_LATEST,
	Q_PLAYED,
	Q_PLAY_COUNT,
	Q_DEL_PLAY,
	Q_CLEAR_PLAYS,
	Q_PLAY_LOG_ADD,
	Q_CLEAR_PLAY_LOG,
	Q_RECAP_SUMMARY_OFF,
	Q_RECAP_COVERS_OFF,
	Q_PLAYLIST_PLAYED,
	Q_PLAYLIST_MOVED,
	Q_CLEAR_PLAYLIST_PLAYS,
	Q_LISTEN_ADD,
	Q_BOOK_LISTEN_ADD,
	Q_LISTEN_TOTALS,
	Q_LISTEN_WEEK,
	Q_LISTEN_RANGE,
	Q_PLAY_LOG_RANGE,
	Q_BOOK_LISTENED,
	Q_SCROBBLE_ADD,
	Q_SCROBBLE_TRIM,
	Q_SCROBBLE_OLDEST,
	Q_SCROBBLE_COUNT,
	Q_SCROBBLE_DEL,
	Q_SCROBBLE_CLEAR,
	Q_STATION_ADD,
	Q_STATION_GET,
	Q_STATION_LIST,
	Q_STATION_COUNT,
	Q_STATION_DEL,
	Q_STATION_CLOSE,
	Q_STATION_SETPOS,
	Q_BOOKMARK_ADD,
	Q_BOOKMARK_DEL,
	Q_BOOKMARK_LIST,
	Q_COUNT
};

#define STATION_COLS "id, uuid, name, url, codec, bitrate, country, favicon, position, homepage"

static const char *const query_sql[Q_COUNT] = {
	[Q_IS_FAV] = "SELECT 1 FROM favourites WHERE path = ?1",
	/* Set again: one row, with the new added. */
	[Q_ADD_FAV] = "INSERT OR REPLACE INTO favourites(path, added) VALUES(?1, " ADDED("favourites") ")",
	[Q_DEL_FAV] = "DELETE FROM favourites WHERE path = ?1",
	[Q_LIST_FAV] = "SELECT path FROM favourites ORDER BY added DESC, rowid DESC",
	[Q_IS_ALBUM] = "SELECT 1 FROM favourite_albums WHERE identity = ?1",
	[Q_ADD_ALBUM] = "INSERT OR REPLACE INTO favourite_albums(identity, added) VALUES(?1, " ADDED("favourite_albums") ")",
	[Q_DEL_ALBUM] = "DELETE FROM favourite_albums WHERE identity = ?1",
	[Q_BOOK_GET] = "SELECT " BOOK_COLS " FROM books WHERE key = ?1",
	/* An upsert, so that listened_ms (not in BOOK_COLS) is kept. */
	[Q_BOOK_PUT] = "INSERT INTO books(" BOOK_COLS ") VALUES(?1, ?2, ?3, ?4, " LATEST("?5", "played_at", "books")
				   ", ?6) ON CONFLICT(key) DO UPDATE SET file = excluded.file, pos_ms = excluded.pos_ms,"
				   " paused_at = excluded.paused_at, played_at = excluded.played_at, finished = excluded.finished",
	[Q_BOOK_LATEST] = "SELECT " BOOK_COLS " FROM books WHERE finished = 0 ORDER BY played_at DESC, rowid DESC LIMIT 1 OFFSET ?1",
	/* A play: count + 1, last only grows. */
	[Q_PLAYED] = "INSERT INTO plays(path, count, last) VALUES(?1, 1, " LATEST("?2", "last", "plays")
				 ") ON CONFLICT(path) DO UPDATE SET count = count + 1, last = excluded.last",
	[Q_PLAY_COUNT] = "SELECT count FROM plays WHERE path = ?1",
	[Q_DEL_PLAY] = "DELETE FROM plays WHERE path = ?1",
	[Q_CLEAR_PLAYS] = "DELETE FROM plays",
	[Q_PLAY_LOG_ADD] = "INSERT INTO play_log(at, day, path, title, artist, album, album_identity, duration_ms)"
					   " VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8)",
	[Q_CLEAR_PLAY_LOG] = "DELETE FROM play_log",
	[Q_RECAP_SUMMARY_OFF] = "DELETE FROM recap_summary WHERE from_day <= ?1 AND to_day > ?1",
	[Q_RECAP_COVERS_OFF] = "DELETE FROM recap_covers WHERE from_day <= ?1 AND to_day > ?1",
	/* last only grows, as a track's */
	[Q_PLAYLIST_PLAYED] = "INSERT INTO playlist_plays(path, last) VALUES(?1, " LATEST("?2", "last", "playlist_plays")
						  ") ON CONFLICT(path) DO UPDATE SET last = excluded.last",
	[Q_PLAYLIST_MOVED] = "UPDATE OR REPLACE playlist_plays SET path = ?2 WHERE path = ?1",
	[Q_CLEAR_PLAYLIST_PLAYS] = "DELETE FROM playlist_plays",
	[Q_LISTEN_ADD] = "INSERT INTO listening(day, kind, ms) VALUES(?1, ?2, ?3)"
					 " ON CONFLICT(day, kind) DO UPDATE SET ms = ms + excluded.ms",
	[Q_BOOK_LISTEN_ADD] = "UPDATE books SET listened_ms = listened_ms + ?2 WHERE key = ?1",
	[Q_LISTEN_TOTALS] = "SELECT kind, coalesce(sum(ms), 0) FROM listening WHERE day >= ?1 GROUP BY kind",
	[Q_LISTEN_WEEK] = "SELECT day, coalesce(sum(ms), 0) FROM listening WHERE day >= ?1 AND day <= ?2 GROUP BY day",
	[Q_LISTEN_RANGE] = "SELECT day, kind, ms FROM listening WHERE day >= ?1 AND day < ?2 AND ms > 0 ORDER BY day",
	[Q_PLAY_LOG_RANGE] = "SELECT path, title, artist, album, album_identity, at FROM play_log WHERE day >= ?1 AND day < ?2",
	[Q_BOOK_LISTENED] = "SELECT listened_ms FROM books WHERE key = ?1",
	[Q_SCROBBLE_ADD] = "INSERT INTO scrobbles(artist, title, album, started, duration_s) VALUES(?1, ?2, ?3, ?4, ?5)",
	/* Everything at or below the id UD_SCROBBLES_MAX rows from the newest. */
	[Q_SCROBBLE_TRIM] = "DELETE FROM scrobbles WHERE id <= (SELECT id FROM scrobbles ORDER BY id DESC LIMIT 1 OFFSET "
						"?1)",
	[Q_SCROBBLE_OLDEST] = "SELECT id, artist, title, album, started, duration_s FROM scrobbles ORDER BY id LIMIT ?1",
	[Q_SCROBBLE_COUNT] = "SELECT count(*) FROM scrobbles",
	[Q_SCROBBLE_DEL] = "DELETE FROM scrobbles WHERE id = ?1",
	[Q_SCROBBLE_CLEAR] = "DELETE FROM scrobbles",
	[Q_STATION_ADD] = "INSERT INTO stations(uuid, name, url, codec, bitrate, country, favicon, position, homepage)"
					  " VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9)",
	[Q_STATION_GET] = "SELECT " STATION_COLS " FROM stations WHERE uuid = ?1",
	[Q_STATION_LIST] = "SELECT " STATION_COLS " FROM stations ORDER BY position, id LIMIT ?1",
	[Q_STATION_COUNT] = "SELECT count(*) FROM stations",
	[Q_STATION_DEL] = "DELETE FROM stations WHERE uuid = ?1",
	[Q_STATION_CLOSE] = "UPDATE stations SET position = position - 1 WHERE position > ?1",
	[Q_STATION_SETPOS] = "UPDATE stations SET position = ?2 WHERE uuid = ?1",
	[Q_BOOKMARK_ADD] = "INSERT INTO bookmarks(key, file, pos_ms, added) VALUES(?1, ?2, ?3, ?4)",
	[Q_BOOKMARK_DEL] = "DELETE FROM bookmarks WHERE id = ?1",
	[Q_BOOKMARK_LIST] = "SELECT id, file, pos_ms, added FROM bookmarks WHERE key = ?1",
};

struct userdata {
	sqlite3 *db; /* the UI thread's connection */
	sqlite3_stmt *q[Q_COUNT];
	char *path;
	unsigned skips; /* full checks left out in a row, this open's included (the clean mark below) */
};

/* SQLite has met damage since the start, in any database: the next open of user.db checks all of it. */
static atomic_bool doubted;

static void log_db(sqlite3 *db, const char *what) {
	userdata_doubt(sqlite3_errcode(db));
	fprintf(stderr, "userdata: %s: %s\n", what, sqlite3_errmsg(db));
}

/* Reset a statement for its next use (also dropping its bindings, which
 * point at the caller's strings). */
static void done(sqlite3_stmt *s) {
	userdata_doubt(sqlite3_reset(s)); /* the last step's error */
	sqlite3_clear_bindings(s);
}

/* --- opening --------------------------------------------------------------- */

/* Damage: not a database, or one SQLite finds corrupt. Not SQLITE_ERROR, which here means a table, column or file
 * format this build does not know (a later build's schema: see state_of), nor a database we cannot get at just now. */
static bool damaged(int rc) {
	rc &= 0xff;
	return rc == SQLITE_CORRUPT || rc == SQLITE_NOTADB;
}

void userdata_doubt(int sqlite_rc) {
	if (damaged(sqlite_rc))
		atomic_store(&doubted, true);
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

typedef enum { UD_OK, UD_BAD, UD_FAIL, UD_NEWER } ud_state_t;

/* UD_BAD for damage; UD_NEWER for SQLITE_ERROR: a sound file whose tables, columns or format this build cannot use (a
 * later build changed them; a downgrade must not shelve the person's data), left alone as a newer version is; else
 * UD_FAIL. A later build must keep to syntax this SQLite (3.46) parses: a schema it cannot parse reads as corrupt. */
static ud_state_t state_of(int rc) {
	return damaged(rc) ? UD_BAD : (rc & 0xff) == SQLITE_ERROR ? UD_NEWER : UD_FAIL;
}

/* PRAGMA quick_check: UD_OK when it says "ok". */
static ud_state_t quick_check(sqlite3 *db) {
	sqlite3_stmt *s = NULL;
	int rc = sqlite3_prepare_v2(db, "PRAGMA quick_check", -1, &s, NULL);
	ud_state_t st = UD_FAIL;
	if (rc == SQLITE_OK) {
		/* One row "ok", else a row per problem found. */
		rc = sqlite3_step(s);
		if (rc == SQLITE_ROW) {
			const char *r = (const char *)sqlite3_column_text(s, 0);
			st = r && strcmp(r, "ok") == 0 && sqlite3_step(s) == SQLITE_DONE ? UD_OK : UD_BAD;
			if (st == UD_BAD)
				fprintf(stderr, "userdata: quick_check: %s\n", r ? r : "?");
			else
				atomic_store(&doubted, false);
		}
	}
	if (rc != SQLITE_ROW) {
		log_db(db, "quick_check");
		st = state_of(rc);
	}
	sqlite3_finalize(s);
	return st;
}

/* table's columns: how many (*cols, 0 for no such table) and whether column is one. SQLITE_DONE, else the error. */
static int table_has(sqlite3 *db, const char *table, const char *column, int *cols, bool *has) {
	char sql[64];
	snprintf(sql, sizeof sql, "PRAGMA table_info(%s)", table);
	sqlite3_stmt *s = NULL;
	int rc = sqlite3_prepare_v2(db, sql, -1, &s, NULL);
	*cols = 0;
	*has = false;
	while (rc == SQLITE_OK && (rc = sqlite3_step(s)) == SQLITE_ROW) {
		const char *name = (const char *)sqlite3_column_text(s, 1);
		*has = *has || (name && strcmp(name, column) == 0);
		(*cols)++;
		rc = SQLITE_OK;
	}
	sqlite3_finalize(s);
	if (rc != SQLITE_DONE) log_db(db, "table_info");
	return rc;
}

/* The podcasts' columns added after their tables were first made: added at open to a file that lacks them. */
static const struct {
	const char *table, *column, *def;
} late_columns[] = {
	{"episodes", "paused_at", "INTEGER NOT NULL DEFAULT 0"},
	{"shows", "cover_failed", "TEXT NOT NULL DEFAULT ''"},
	{"episodes", "partial", "TEXT NOT NULL DEFAULT ''"},
	{"shows", "subscribed", "INTEGER NOT NULL DEFAULT 1"},
	{"stations", "homepage", "TEXT NOT NULL DEFAULT ''"},
};

/* Plays waiting for Last.fm. ids only grow (AUTOINCREMENT), so a send's batch is never touched by a new play. */
#define TABLE_SCROBBLES                                                                                    \
	"CREATE TABLE IF NOT EXISTS scrobbles(id INTEGER PRIMARY KEY AUTOINCREMENT, artist TEXT NOT NULL,"      \
	" title TEXT NOT NULL, album TEXT NOT NULL, started INTEGER NOT NULL, duration_s INTEGER NOT NULL);"

/* The saved radio stations, in position order (0..n-1). The texts are copied at saving. */
#define TABLE_STATIONS                                                                                      \
	"CREATE TABLE IF NOT EXISTS stations(id INTEGER PRIMARY KEY, uuid TEXT NOT NULL UNIQUE,"                 \
	" name TEXT NOT NULL, url TEXT NOT NULL, codec TEXT NOT NULL, bitrate INTEGER NOT NULL,"                 \
	" country TEXT NOT NULL, favicon TEXT NOT NULL, position INTEGER NOT NULL);"

/* One row per counted play, the tags copied (the recap reads it; a rescan or a deleted file changes no past recap). */
#define TABLE_PLAY_LOG                                                                                     \
	"CREATE TABLE IF NOT EXISTS play_log(id INTEGER PRIMARY KEY, at INTEGER NOT NULL, day TEXT NOT NULL,"  \
	" path TEXT NOT NULL, title TEXT NOT NULL, artist TEXT NOT NULL, album TEXT NOT NULL,"                 \
	" album_identity TEXT NOT NULL, duration_ms INTEGER NOT NULL);"                                        \
	"CREATE INDEX IF NOT EXISTS play_log_day ON play_log(day);"

/* A finished period's summary for the recap page, worked out once (cleared with the plays and the listening). */
#define TABLE_RECAP_SUMMARY                                                                                 \
	"CREATE TABLE IF NOT EXISTS recap_summary(from_day TEXT NOT NULL, to_day TEXT NOT NULL,"                  \
	" plays INTEGER NOT NULL, music_ms INTEGER NOT NULL, artist TEXT NOT NULL, album1 TEXT NOT NULL,"         \
	" album2 TEXT NOT NULL, album3 TEXT NOT NULL, album4 TEXT NOT NULL, PRIMARY KEY(from_day, to_day));"

/* The page's hero covers: a finished period's top albums in rank order (cleared with recap_summary). */
#define TABLE_RECAP_COVERS                                                                                  \
	"CREATE TABLE IF NOT EXISTS recap_covers(from_day TEXT NOT NULL, to_day TEXT NOT NULL, rank INTEGER NOT NULL," \
	" album_identity TEXT NOT NULL, PRIMARY KEY(from_day, to_day, rank));"

/* When each playlist was last played from its page, by the file's path relative to the root (the sort Recently
 * played reads it; cleared with the plays). */
#define TABLE_PLAYLIST_PLAYS                                                                                \
	"CREATE TABLE IF NOT EXISTS playlist_plays(path TEXT PRIMARY KEY, last INTEGER NOT NULL);"

/* How far the moves scans found (library_moves) have been followed: the last batch by this file ('files') and by the
 * playlists ('playlists'), but for those that could not be written, each with how far it is (ud_follow_pl_t). */
#define TABLES_FOLLOW                                                                                       \
	"CREATE TABLE IF NOT EXISTS followed(name TEXT PRIMARY KEY, batch INTEGER NOT NULL);"                    \
	"CREATE TABLE IF NOT EXISTS followed_playlists(path TEXT PRIMARY KEY, done INTEGER NOT NULL,"            \
	" plan INTEGER NOT NULL, sum INTEGER NOT NULL, tries INTEGER NOT NULL);"

/* Makes the listening, shows, episodes, bookmarks, scrobbles, stations and playlist_plays tables, books.listened_ms and the late columns
 * (episodes.paused_at, shows.cover_failed, episodes.partial, shows.subscribed, stations.homepage) when missing.
 * UD_BAD when there is no books table (not ours; nothing is written then). */
static ud_state_t ensure_additions(sqlite3 *db) {
	int cols;
	bool has;
	int rc = table_has(db, "books", "listened_ms", &cols, &has);
	if (rc != SQLITE_DONE) return state_of(rc);
	if (cols == 0) {
		fprintf(stderr, "userdata: no books table\n");
		return UD_BAD;
	}
	const char *add = has ? "BEGIN;" TABLE_LISTENING TABLES_PODCASTS TABLE_BOOKMARKS TABLE_SCROBBLES TABLE_STATIONS TABLE_PLAY_LOG TABLE_RECAP_SUMMARY TABLE_RECAP_COVERS TABLE_PLAYLIST_PLAYS TABLES_FOLLOW "COMMIT;"
						  : "BEGIN;" TABLE_LISTENING TABLES_PODCASTS TABLE_BOOKMARKS TABLE_SCROBBLES TABLE_STATIONS TABLE_PLAY_LOG TABLE_RECAP_SUMMARY TABLE_RECAP_COVERS TABLE_PLAYLIST_PLAYS TABLES_FOLLOW
							"ALTER TABLE books ADD COLUMN listened_ms INTEGER NOT NULL DEFAULT 0;COMMIT;";
	if ((rc = sqlite3_exec(db, add, NULL, NULL, NULL)) != SQLITE_OK) {
		log_db(db, "add listening");
		sqlite3_exec(db, "ROLLBACK", NULL, NULL, NULL);
		return state_of(rc);
	}
	for (size_t i = 0; i < sizeof late_columns / sizeof *late_columns; i++) {
		if ((rc = table_has(db, late_columns[i].table, late_columns[i].column, &cols, &has)) != SQLITE_DONE)
			return state_of(rc);
		if (has)
			continue;
		char sql[160];
		snprintf(sql, sizeof sql, "ALTER TABLE %s ADD COLUMN %s %s", late_columns[i].table, late_columns[i].column,
				 late_columns[i].def);
		if ((rc = sqlite3_exec(db, sql, NULL, NULL, NULL)) != SQLITE_OK) {
			log_db(db, "add a late column");
			return state_of(rc);
		}
	}
	return UD_OK;
}

/* cache_size and WAL; the default journal is kept, and logged, when WAL is
 * refused (exFAT). */
static void set_pragmas(sqlite3 *db) {
	sqlite3_exec(db, "PRAGMA cache_size = -256", NULL, NULL, NULL);
	sqlite3_stmt *s = NULL;
	char mode[16] = "";
	if (sqlite3_prepare_v2(db, "PRAGMA journal_mode = WAL", -1, &s, NULL) == SQLITE_OK && sqlite3_step(s) == SQLITE_ROW) {
		const char *m = (const char *)sqlite3_column_text(s, 0);
		snprintf(mode, sizeof mode, "%s", m ? m : "");
	}
	sqlite3_finalize(s);
	bool wal = strcmp(mode, "wal") == 0;
	if (!wal)
		fprintf(stderr, "userdata: journal %s\n", mode[0] ? mode : "unknown");
	/* NORMAL is safe under WAL (a power cut loses at most the last writes);
	 * a rollback journal needs FULL not to risk the file. */
	sqlite3_exec(db, wal ? "PRAGMA synchronous = NORMAL" : "PRAGMA synchronous = FULL", NULL, NULL, NULL);
	/* The log checkpointed every 256 pages (1 MiB), not SQLite's 1000, and cut back to 1 MiB when it starts over: it
	 * no longer stays at its 4 MB high-water mark, and less of the person's data lives only in it. */
	sqlite3_exec(db, "PRAGMA wal_autocheckpoint = 256; PRAGMA journal_size_limit = 1048576", NULL, NULL, NULL);
}

/* --- the clean mark -------------------------------------------------------- */

/* quick_check reads the whole file, and a year of plays is megabytes: seconds of every start. "user.db-clean" beside it
 * says that the last run closed it whole, and which file that was; only then is the check left out. The mark is struck
 * out, and that synced, before user.db is opened: a run that ends any other way (a crash, a flat battery, the card
 * pulled) leaves none, and the next start checks everything. So does one after damage met while running, a file that
 * is not the one marked (an older build wrote it, or another copy was put there), and every CLEAN_SKIPS + 1st start,
 * for a card that decays on its own. One line of one length, written in place: a torn one does not match its sum. */
#define CLEAN_MIN (1024 * 1024) /* below this the check costs no more than the mark's own sync */
#define CLEAN_SKIPS 7
#define CLEAN_LEN 96

typedef struct {
	int64_t size, sec, nsec;
	uint32_t header; /* user.db's first 100 bytes: SQLite's own header, its change counter among them */
} file_id_t;

static uint32_t fnv(const void *data, size_t len) {
	const unsigned char *p = data;
	uint32_t h = 2166136261u;
	for (size_t i = 0; i < len; i++)
		h = (h ^ p[i]) * 16777619u;
	return h;
}

static bool file_id(const char *path, file_id_t *id) {
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return false;
	struct stat st;
	char header[100];
	bool ok = fstat(fd, &st) == 0 && pread(fd, header, sizeof header, 0) == (ssize_t)sizeof header;
	close(fd);
	if (ok)
		*id = (file_id_t){st.st_size, st.st_mtim.tv_sec, st.st_mtim.tv_nsec, fnv(header, sizeof header)};
	return ok;
}

/* now is the file marked as was. The card's exFAT keeps times to 10 ms, or only to 2 s, so after a restart the time
 * may come back cut to either. */
static bool same_file(const file_id_t *was, const file_id_t *now) {
	if (was->size != now->size || was->header != now->header)
		return false;
	if (now->sec == was->sec)
		return now->nsec == was->nsec || now->nsec == was->nsec / 10000000 * 10000000 || now->nsec == 0;
	return now->sec == was->sec / 2 * 2 && now->nsec == 0;
}

/* path with suffix; malloc'd. */
static char *beside(const char *path, const char *suffix) {
	char *s = malloc(strlen(path) + strlen(suffix) + 1);
	if (s)
		sprintf(s, "%s%s", path, suffix);
	return s;
}

/* No file there, or an empty one. */
static bool no_file(const char *path, const char *suffix) {
	char *s = beside(path, suffix);
	struct stat st;
	bool ok = s && (lstat(s, &st) == 0 ? st.st_size == 0 : errno == ENOENT);
	free(s);
	return ok;
}

/* Writes the mark's line over the old one, synced. */
static bool clean_write(const char *mark, int flags, const char *text) {
	char line[CLEAN_LEN + 1];
	snprintf(line, sizeof line, "%-*s", CLEAN_LEN - 10, text);
	snprintf(line + CLEAN_LEN - 10, 11, " %08x\n", fnv(line, CLEAN_LEN - 10));
	int fd = open(mark, O_WRONLY | O_CLOEXEC | flags, 0644);
	if (fd < 0)
		return false;
	bool ok = pwrite(fd, line, CLEAN_LEN, 0) == CLEAN_LEN && fsync(fd) == 0;
	return close(fd) == 0 && ok;
}

/* Before user.db is opened: strikes the mark out, and says whether it stood for this very file, so that the check may
 * be left out (ud->skips then counts this time). Not when it cannot be struck out: it could outlive a crash. */
static bool clean_take(userdata_t *ud) {
	ud->skips = 0;
	char *mark = beside(ud->path, "-clean");
	int fd = mark ? open(mark, O_RDONLY | O_CLOEXEC) : -1;
	if (fd < 0) {
		free(mark);
		return false; /* none: the usual case of a small file */
	}
	char line[CLEAN_LEN + 1] = "";
	bool whole = pread(fd, line, CLEAN_LEN, 0) == CLEAN_LEN;
	close(fd);
	file_id_t was, now;
	unsigned skips = 0, sum = 0;
	long long size, sec, nsec;
	bool clean = whole && sscanf(line + CLEAN_LEN - 10, "%x", &sum) == 1 && sum == fnv(line, CLEAN_LEN - 10) &&
				 sscanf(line, "clean %lld %lld %lld %x %u", &size, &sec, &nsec, &was.header, &skips) == 5;
	if (clean) {
		was.size = size;
		was.sec = sec;
		was.nsec = nsec;
		clean = skips < CLEAN_SKIPS && !atomic_load(&doubted) && no_file(ud->path, "-wal") &&
				no_file(ud->path, "-journal") && file_id(ud->path, &now) && same_file(&was, &now);
	}
	if (!clean_write(mark, 0, "open")) {
		fprintf(stderr, "userdata: cannot strike out %s: %s\n", mark, strerror(errno));
		unlink(mark);
		clean = false;
	}
	free(mark);
	if (clean)
		ud->skips = skips + 1;
	return clean;
}

/* After user.db was closed: marks it clean when SQLite wrote its whole log back (it then removes it) and met no damage
 * this run. */
static void clean_put(const userdata_t *ud) {
	file_id_t id;
	if (atomic_load(&doubted) || !no_file(ud->path, "-wal") || !no_file(ud->path, "-journal") ||
		!file_id(ud->path, &id) || id.size < CLEAN_MIN)
		return;
	char *mark = beside(ud->path, "-clean");
	char text[CLEAN_LEN];
	snprintf(text, sizeof text, "clean %lld %lld %lld %08x %u", (long long)id.size, (long long)id.sec,
			 (long long)id.nsec, id.header, ud->skips);
	if (mark && !clean_write(mark, O_CREAT, text))
		fprintf(stderr, "userdata: cannot write %s: %s\n", mark, strerror(errno));
	free(mark);
}

/* Opens ud->path, checks it (unless clean: see above), makes the schema of a new one and prepares the
 * statements. UD_BAD when the file is damaged or not ours (logged); UD_NEWER
 * when its version is above ours, or its tables are not what ours expect
 * (state_of); UD_FAIL when it cannot be opened or read just now. */
static ud_state_t open_db(userdata_t *ud, bool clean) {
	int rc = sqlite3_open_v2(ud->path, &ud->db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, NULL);
	if (rc != SQLITE_OK) {
		fprintf(stderr, "userdata: cannot open %s: %s\n", ud->path,
				ud->db ? sqlite3_errmsg(ud->db) : sqlite3_errstr(rc));
		return UD_FAIL;
	}
	sqlite3_busy_timeout(ud->db, 200);
	int64_t version = 0, tables = 0;
	if ((rc = int_query(ud->db, "PRAGMA user_version", &version)) != SQLITE_OK) {
		log_db(ud->db, "user_version");
		return state_of(rc);
	}
	if (version > SCHEMA_VERSION) {
		fprintf(stderr, "userdata: %s is version %lld: left alone\n", ud->path, (long long)version);
		return UD_NEWER;
	}
	if (version == 0) {
		if ((rc = int_query(ud->db, "SELECT count(*) FROM sqlite_schema", &tables)) != SQLITE_OK) {
			log_db(ud->db, "schema");
			return state_of(rc);
		}
		/* Our schema sets user_version in the same transaction. */
		if (tables != 0) {
			fprintf(stderr, "userdata: %s is version 0 but holds tables\n", ud->path);
			return UD_BAD;
		}
	} else if (!clean) {
		ud_state_t st = quick_check(ud->db);
		if (st != UD_OK)
			return st;
	}
	set_pragmas(ud->db);
	const char *make = version == 0 ? SCHEMA_2 : version == 1 ? MIGRATE_1_TO_2 : NULL;
	if (make && (rc = sqlite3_exec(ud->db, make, NULL, NULL, NULL)) != SQLITE_OK) {
		log_db(ud->db, version == 0 ? "create the schema" : "migrate to version 2");
		sqlite3_exec(ud->db, "ROLLBACK", NULL, NULL, NULL);
		return UD_FAIL;
	}
	ud_state_t st = ensure_additions(ud->db);
	if (st != UD_OK)
		return st;
	/* A versioned file without our tables cannot be used: damaged. */
	for (int i = 0; i < Q_COUNT; i++) {
		if ((rc = sqlite3_prepare_v2(ud->db, query_sql[i], -1, &ud->q[i], NULL)) != SQLITE_OK) {
			log_db(ud->db, "prepare");
			return state_of(rc);
		}
	}
	return UD_OK;
}

/* Whether the connection really closed. */
static bool close_db(userdata_t *ud) {
	for (int i = 0; i < Q_COUNT; i++) {
		sqlite3_finalize(ud->q[i]);
		ud->q[i] = NULL;
	}
	bool ok = sqlite3_close(ud->db) == SQLITE_OK;
	ud->db = NULL;
	return ok;
}

static bool exists(const char *path) {
	struct stat st;
	return lstat(path, &st) == 0 || errno != ENOENT;
}

/* Renames the closed, damaged database at path to <path>.damaged-<n>, the
 * lowest n for which no such file (nor its -wal, -shm or -journal) exists.
 * Its -wal, -shm and -journal go first, beside it, so that the new database
 * never picks them up. */
static bool move_damaged(const char *path) {
	static const char *const suffixes[] = {"-wal", "-shm", "-journal"};
	enum { NSUF = sizeof suffixes / sizeof suffixes[0] };
	size_t len = strlen(path);
	size_t cap = len + sizeof ".damaged-" + 10 + sizeof "-journal";
	char *dst = malloc(cap), *src = malloc(len + sizeof "-journal");
	bool ok = false;
	if (!dst || !src)
		goto out;
	for (unsigned n = 1; n < 10000; n++) {
		int base = snprintf(dst, cap, "%s.damaged-%u", path, n);
		bool taken = exists(dst);
		for (size_t i = 0; i < NSUF && !taken; i++) {
			snprintf(dst + base, cap - (size_t)base, "%s", suffixes[i]);
			taken = exists(dst);
		}
		if (taken)
			continue;
		for (size_t i = 0; i < NSUF; i++) {
			sprintf(src, "%s%s", path, suffixes[i]);
			snprintf(dst + base, cap - (size_t)base, "%s", suffixes[i]);
			if (rename(src, dst) != 0 && errno != ENOENT) {
				fprintf(stderr, "userdata: cannot rename %s: %s\n", src, strerror(errno));
				goto out;
			}
		}
		dst[base] = '\0';
		if (rename(path, dst) != 0) {
			fprintf(stderr, "userdata: cannot rename %s: %s\n", path, strerror(errno));
			goto out;
		}
		fprintf(stderr, "userdata: %s was damaged; kept as %s\n", path, dst);
		ok = true;
		goto out;
	}
	fprintf(stderr, "userdata: no free name to keep the damaged %s\n", path);
out:
	free(dst);
	free(src);
	return ok;
}

userdata_t *userdata_open(const char *dir, bool *renamed) {
	ud_open_t how;
	userdata_t *ud = userdata_open_how(dir, &how);
	if (renamed)
		*renamed = how == UD_OPEN_RESET;
	return ud;
}

userdata_t *userdata_open_how(const char *dir, ud_open_t *how) {
	ud_open_t dummy;
	if (!how)
		how = &dummy;
	*how = UD_OPEN_FAILED;
	if (!dir || !dir[0])
		return NULL;
	if (!fs_make_dirs(dir)) {
		fprintf(stderr, "userdata: cannot create %s: %s\n", dir, strerror(errno));
		return NULL;
	}
	userdata_t *ud = calloc(1, sizeof *ud);
	char *abs = realpath(dir, NULL);
	if (!abs)
		fprintf(stderr, "userdata: cannot resolve %s: %s\n", dir, strerror(errno));
	if (!ud || !abs || !(ud->path = malloc(strlen(abs) + sizeof "/user.db"))) {
		free(abs);
		free(ud);
		return NULL;
	}
	sprintf(ud->path, "%s/user.db", strcmp(abs, "/") == 0 ? "" : abs);
	free(abs);
	bool reset = false;
	for (int attempt = 0;; attempt++) {
		ud_state_t st = open_db(ud, clean_take(ud));
		if (st == UD_OK) {
			*how = reset ? UD_OPEN_RESET : UD_OPEN_OK;
			return ud;
		}
		close_db(ud);
		/* A newer file is not ours to touch. */
		if (st == UD_NEWER) {
			fprintf(stderr, "userdata: %s is a later build's: left alone, no saved data this run\n", ud->path);
			*how = UD_OPEN_NEWER;
			break;
		}
		/* Damaged: kept under another name, and made again once. */
		if (st != UD_BAD || attempt > 0 || !move_damaged(ud->path))
			break;
		reset = true;
	}
	/* Renamed but no new one made: still reported, the person's data is under the other name. */
	if (reset)
		*how = UD_OPEN_RESET;
	free(ud->path);
	free(ud);
	return NULL;
}

void userdata_close(userdata_t *ud) {
	if (!ud)
		return;
	if (close_db(ud))
		clean_put(ud);
	free(ud->path);
	free(ud);
}

const char *userdata_path(userdata_t *ud) {
	return ud ? ud->path : "";
}

bool userdata_checkpoint(userdata_t *ud) {
	if (!ud || !ud->db)
		return false;
	if (sqlite3_wal_checkpoint_v2(ud->db, NULL, SQLITE_CHECKPOINT_TRUNCATE, NULL, NULL) == SQLITE_OK)
		return true;
	log_db(ud->db, "checkpoint");
	return false;
}

/* --- favourites ------------------------------------------------------------ */

/* Steps a statement that gives no rows. */
static bool run(userdata_t *ud, sqlite3_stmt *s) {
	int rc = sqlite3_step(s);
	done(s);
	if (rc == SQLITE_DONE)
		return true;
	log_db(ud->db, "write");
	return false;
}

/* Whether the statement finds a row for text. */
static bool has_row(userdata_t *ud, int which, const char *text) {
	if (!ud || !text)
		return false;
	sqlite3_stmt *s = ud->q[which];
	sqlite3_bind_text(s, 1, text, -1, SQLITE_STATIC);
	int rc = sqlite3_step(s);
	done(s);
	if (rc != SQLITE_ROW && rc != SQLITE_DONE)
		log_db(ud->db, "lookup");
	return rc == SQLITE_ROW;
}

static bool set_row(userdata_t *ud, int add, int del, const char *text, bool on, int64_t now) {
	if (!ud || !text)
		return false;
	sqlite3_stmt *s = ud->q[on ? add : del];
	sqlite3_bind_text(s, 1, text, -1, SQLITE_STATIC);
	if (on)
		sqlite3_bind_int64(s, 2, now);
	return run(ud, s);
}

bool userdata_is_favourite(userdata_t *ud, const char *rel) {
	return has_row(ud, Q_IS_FAV, rel);
}

bool userdata_set_favourite(userdata_t *ud, const char *rel, bool on, int64_t now) {
	return set_row(ud, Q_ADD_FAV, Q_DEL_FAV, rel, on, now);
}

bool userdata_is_favourite_album(userdata_t *ud, const char *identity) {
	return has_row(ud, Q_IS_ALBUM, identity);
}

bool userdata_set_favourite_album(userdata_t *ud, const char *identity, bool on, int64_t now) {
	return set_row(ud, Q_ADD_ALBUM, Q_DEL_ALBUM, identity, on, now);
}

void userdata_free_list(char **rels, size_t n) {
	if (!rels)
		return;
	for (size_t i = 0; i < n; i++)
		free(rels[i]);
	free(rels);
}

size_t userdata_favourites(userdata_t *ud, char ***rels) {
	if (!rels)
		return 0;
	*rels = NULL;
	if (!ud)
		return 0;
	sqlite3_stmt *s = ud->q[Q_LIST_FAV];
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
		log_db(ud->db, "favourites");
		ok = false;
	}
	done(s);
	if (!ok) {
		userdata_free_list(v, n);
		return 0;
	}
	*rels = v;
	return n;
}

/* lstat finds nothing at root/rel (an error that is not "not there" keeps the favourite). */
static bool file_gone(const char *root, const char *rel) {
	size_t rl = strlen(root), n = strlen(rel);
	char *full = malloc(rl + n + 2);
	if (!full)
		return false;
	memcpy(full, root, rl);
	full[rl] = '/';
	memcpy(full + rl + 1, rel, n + 1);
	struct stat st;
	bool gone = lstat(full, &st) != 0 && (errno == ENOENT || errno == ENOTDIR);
	free(full);
	return gone;
}

/* Deletes, with del, the paths sel gives whose files are gone. */
static bool forget_paths(userdata_t *ud, sqlite3_stmt *sel, const char *root, int del) {
	char **gone = NULL;
	size_t n = 0, cap = 0;
	bool ok = true;
	int rc;
	while (ok && (rc = sqlite3_step(sel)) == SQLITE_ROW) {
		const char *rel = (const char *)sqlite3_column_text(sel, 0);
		if (!rel || !file_gone(root, rel))
			continue;
		if (n == cap) {
			size_t ncap = cap ? cap * 2 : 16;
			char **ng = realloc(gone, ncap * sizeof *ng);
			if (!ng) {
				ok = false;
				break;
			}
			gone = ng;
			cap = ncap;
		}
		ok = (gone[n] = strdup(rel)) != NULL;
		n += ok;
	}
	if (ok && rc != SQLITE_DONE) {
		log_db(ud->db, "forget");
		ok = false;
	}
	sqlite3_reset(sel);
	for (size_t i = 0; ok && i < n; i++)
		ok = set_row(ud, 0, del, gone[i], false, 0);
	userdata_free_list(gone, n);
	return ok;
}

/* The body of userdata_forget_prefix, inside its transaction. */
static bool forget_rows(userdata_t *ud, sqlite3_stmt *sel_fav, sqlite3_stmt *sel_play, const char *root,
						const char *const *albums, size_t n_albums) {
	bool ok = forget_paths(ud, sel_fav, root, Q_DEL_FAV) && forget_paths(ud, sel_play, root, Q_DEL_PLAY);
	for (size_t i = 0; ok && i < n_albums; i++)
		ok = !albums[i] || set_row(ud, Q_ADD_ALBUM, Q_DEL_ALBUM, albums[i], false, 0);
	return ok;
}

bool userdata_forget_prefix(userdata_t *ud, const char *root, const char *rel_prefix, const char *const *albums,
							size_t n_albums) {
	size_t n = rel_prefix ? strlen(rel_prefix) : 0;
	while (n > 0 && rel_prefix[n - 1] == '/')
		n--;
	if (!ud || !root || n == 0 || (n_albums && !albums))
		return false;
	char *bounds = malloc(2 * (n + 2));
	if (!bounds)
		return false;
	char *lo = bounds, *hi = bounds + n + 2; /* the paths under it: from "<rel>/" up to "<rel>0" ('/' + 1) */
	memcpy(lo, rel_prefix, n);
	memcpy(hi, rel_prefix, n);
	lo[n] = '/';
	hi[n] = '/' + 1;
	lo[n + 1] = hi[n + 1] = '\0';
	sqlite3_stmt *sel = NULL, *sel_play = NULL;
	bool ok = sqlite3_prepare_v2(ud->db, "SELECT path FROM favourites WHERE path = ?1 OR (path >= ?2 AND path < ?3)",
								 -1, &sel, NULL) == SQLITE_OK &&
			  sqlite3_prepare_v2(ud->db, "SELECT path FROM plays WHERE path = ?1 OR (path >= ?2 AND path < ?3)", -1,
								 &sel_play, NULL) == SQLITE_OK &&
			  sqlite3_exec(ud->db, "BEGIN IMMEDIATE", NULL, NULL, NULL) == SQLITE_OK;
	if (!ok) {
		log_db(ud->db, "forget");
	} else {
		sqlite3_stmt *sels[2] = {sel, sel_play};
		for (int i = 0; i < 2; i++) {
			sqlite3_bind_text(sels[i], 1, rel_prefix, (int)n, SQLITE_STATIC);
			sqlite3_bind_text(sels[i], 2, lo, -1, SQLITE_STATIC);
			sqlite3_bind_text(sels[i], 3, hi, -1, SQLITE_STATIC);
		}
		ok = forget_rows(ud, sel, sel_play, root, albums, n_albums);
		if (ok && sqlite3_exec(ud->db, "COMMIT", NULL, NULL, NULL) != SQLITE_OK) {
			log_db(ud->db, "forget commit");
			ok = false;
		}
		if (!ok)
			sqlite3_exec(ud->db, "ROLLBACK", NULL, NULL, NULL);
	}
	sqlite3_finalize(sel);
	sqlite3_finalize(sel_play);
	free(bounds);
	return ok;
}

/* --- following a moved path (Files' Rename and Move) ------------------------ */

/* ?1 the old path, ?2 and ?3 the bounds of the paths under it ("<old>/" up to "<old>0"), ?4 the new path, ?5 the byte
 * after the old path in a path under it (1-based). A path moved is the new one and what followed the old one in it,
 * byte for byte. A key moved onto a row already there replaces it. */
#define UD_AT(col) "(" col " = ?1 OR (" col " >= ?2 AND " col " < ?3))"
#define UD_MOVE(how, table, col) how " " table " SET " col " = ?4 || CAST(substr(CAST(" col " AS BLOB), ?5) AS TEXT)" \
	" WHERE " UD_AT(col)
static const char *const ud_move_sql[] = {
	UD_MOVE("UPDATE OR REPLACE", "favourites", "path"),
	UD_MOVE("UPDATE OR REPLACE", "plays", "path"),
	UD_MOVE("UPDATE OR REPLACE", "books", "key"),
	UD_MOVE("UPDATE", "books", "file"),
	UD_MOVE("UPDATE", "bookmarks", "key") " AND substr(key, 1, 4) <> 'pod:'", /* an episode's: not a path */
	UD_MOVE("UPDATE", "bookmarks", "file"),
	UD_MOVE("UPDATE OR REPLACE", "playlist_plays", "path"),
	UD_MOVE("UPDATE", "episodes", "file"),
	UD_MOVE("UPDATE", "episodes", "partial"), /* a download's file, relative to the card as file is */
	UD_MOVE("UPDATE", "play_log", "path"),
	/* The album identities, by the pairs in temp.moved_ids (old -> new): one pass over each table, not one per pair
	 * (play_log's album_identity has no index). */
	"UPDATE OR REPLACE favourite_albums SET identity = m.new FROM temp.moved_ids m WHERE favourite_albums.identity = m.old",
	"UPDATE play_log SET album_identity = m.new FROM temp.moved_ids m WHERE play_log.album_identity = m.old",
	"UPDATE recap_covers SET album_identity = m.new FROM temp.moved_ids m WHERE recap_covers.album_identity = m.old",
	"UPDATE recap_summary SET"
	" album1 = coalesce((SELECT new FROM temp.moved_ids WHERE old = album1), album1),"
	" album2 = coalesce((SELECT new FROM temp.moved_ids WHERE old = album2), album2),"
	" album3 = coalesce((SELECT new FROM temp.moved_ids WHERE old = album3), album3),"
	" album4 = coalesce((SELECT new FROM temp.moved_ids WHERE old = album4), album4)"
	" WHERE album1 IN (SELECT old FROM temp.moved_ids) OR album2 IN (SELECT old FROM temp.moved_ids)"
	" OR album3 IN (SELECT old FROM temp.moved_ids) OR album4 IN (SELECT old FROM temp.moved_ids)",
};
#define UD_MOVE_PATHS 10 /* the path statements, ahead of the pairs' */
#define UD_MOVE_COUNT (sizeof ud_move_sql / sizeof ud_move_sql[0])
#define UD_MOVED_IDS "CREATE TEMP TABLE IF NOT EXISTS moved_ids(old TEXT PRIMARY KEY, new TEXT NOT NULL)"

/* The pairs into temp.moved_ids (made before the statements that name it were prepared), in place of any there; then
 * one pass each. */
static bool fill_pairs(userdata_t *ud, const char *const *olds, const char *const *news, size_t n) {
	sqlite3_stmt *add = NULL;
	bool ok = sqlite3_exec(ud->db, "DELETE FROM temp.moved_ids", NULL, NULL, NULL) == SQLITE_OK &&
			  sqlite3_prepare_v2(ud->db, "INSERT OR REPLACE INTO temp.moved_ids(old, new) VALUES(?1, ?2)", -1, &add,
								 NULL) == SQLITE_OK;
	if (!ok)
		log_db(ud->db, "move ids");
	for (size_t k = 0; ok && k < n; k++) {
		if (!olds[k] || !news[k])
			continue;
		sqlite3_bind_text(add, 1, olds[k], -1, SQLITE_STATIC);
		sqlite3_bind_text(add, 2, news[k], -1, SQLITE_STATIC);
		ok = run(ud, add);
	}
	sqlite3_finalize(add);
	return ok;
}

/* The body of userdata_paths_moved, inside its transaction. */
static bool move_rows(userdata_t *ud, sqlite3_stmt **s, const char *old_rel, size_t n_old, const char *lo,
					  const char *hi, const char *new_rel, size_t n_new, const char *const *old_ids,
					  const char *const *new_ids, size_t n_ids) {
	bool ok = true;
	for (size_t i = 0; ok && i < UD_MOVE_PATHS; i++) {
		sqlite3_bind_text(s[i], 1, old_rel, (int)n_old, SQLITE_STATIC);
		sqlite3_bind_text(s[i], 2, lo, -1, SQLITE_STATIC);
		sqlite3_bind_text(s[i], 3, hi, -1, SQLITE_STATIC);
		sqlite3_bind_text(s[i], 4, new_rel, (int)n_new, SQLITE_STATIC);
		sqlite3_bind_int64(s[i], 5, (int64_t)n_old + 1);
		ok = run(ud, s[i]);
	}
	if (!ok || n_ids == 0)
		return ok;
	ok = fill_pairs(ud, old_ids, new_ids, n_ids);
	for (size_t i = UD_MOVE_PATHS; ok && i < UD_MOVE_COUNT; i++)
		ok = run(ud, s[i]);
	return ok && sqlite3_exec(ud->db, "DELETE FROM temp.moved_ids", NULL, NULL, NULL) == SQLITE_OK;
}

bool userdata_paths_moved(userdata_t *ud, const char *old_rel, const char *new_rel, const char *const *old_ids,
						  const char *const *new_ids, size_t n_ids) {
	size_t n_old = old_rel ? strlen(old_rel) : 0, n_new = new_rel ? strlen(new_rel) : 0;
	while (n_old > 0 && old_rel[n_old - 1] == '/')
		n_old--;
	while (n_new > 0 && new_rel[n_new - 1] == '/')
		n_new--;
	if (!ud || n_old == 0 || n_new == 0 || (n_ids && (!old_ids || !new_ids)))
		return false;
	char *bounds = malloc(2 * (n_old + 2));
	if (!bounds)
		return false;
	char *lo = bounds, *hi = bounds + n_old + 2;
	memcpy(lo, old_rel, n_old);
	memcpy(hi, old_rel, n_old);
	lo[n_old] = '/';
	hi[n_old] = '/' + 1;
	lo[n_old + 1] = hi[n_old + 1] = '\0';
	sqlite3_stmt *s[UD_MOVE_COUNT] = {0};
	bool ok = sqlite3_exec(ud->db, UD_MOVED_IDS, NULL, NULL, NULL) == SQLITE_OK; /* the pairs' statements name it */
	for (size_t i = 0; ok && i < UD_MOVE_COUNT; i++)
		ok = sqlite3_prepare_v2(ud->db, ud_move_sql[i], -1, &s[i], NULL) == SQLITE_OK;
	ok = ok && sqlite3_exec(ud->db, "BEGIN IMMEDIATE", NULL, NULL, NULL) == SQLITE_OK;
	if (!ok) {
		log_db(ud->db, "move");
	} else {
		ok = move_rows(ud, s, old_rel, n_old, lo, hi, new_rel, n_new, old_ids, new_ids, n_ids);
		if (ok && sqlite3_exec(ud->db, "COMMIT", NULL, NULL, NULL) != SQLITE_OK) {
			log_db(ud->db, "move commit");
			ok = false;
		}
		if (!ok)
			sqlite3_exec(ud->db, "ROLLBACK", NULL, NULL, NULL);
	}
	for (size_t i = 0; i < UD_MOVE_COUNT; i++)
		sqlite3_finalize(s[i]);
	free(bounds);
	return ok;
}

/* --- following files a scan found moved ---------------------------------------- */

/* A batch's moves happened at once: one file's new path may be another's old one. So where a path is a key, the rows to
 * move are taken out together, then put in (a plain UPDATE FROM changes each row once). By temp.moved_ids (old -> new;
 * new '' for what is no more, whose rows go). */
#define UD_OUT(cols, table, key) /* the rows of table to move, out of it and into temp.moving */             \
	"CREATE TEMP TABLE moving AS SELECT m.new, " cols " FROM temp.moved_ids m JOIN " table " t ON t." key " = m.old;" \
	"DELETE FROM " table " WHERE " key " IN (SELECT old FROM temp.moved_ids);"
/* What the log says was played stays, under a name no file or album has. */
#define UD_NO_MORE "UPDATE temp.moved_ids SET new = old || '/' WHERE new = ''"
static const char ud_follow_sql[] =
	UD_OUT("t.added", "favourites", "path")
	"INSERT OR IGNORE INTO favourites(path, added) SELECT new, added FROM temp.moving WHERE new <> '';"
	"DROP TABLE temp.moving;"
	UD_OUT("t.count, t.last", "plays", "path")
	"INSERT INTO plays(path, count, last) SELECT new, sum(count), max(last) FROM temp.moving WHERE new <> '' GROUP BY new"
	" ON CONFLICT(path) DO UPDATE SET count = count + excluded.count, last = max(last, excluded.last);"
	"DROP TABLE temp.moving;"
	"UPDATE temp.placed SET k = coalesce((SELECT new FROM temp.moved_ids WHERE old = k), k),"
	" f = coalesce((SELECT new FROM temp.moved_ids WHERE old = f), f);"
	UD_NO_MORE ";"
	"UPDATE play_log SET path = m.new FROM temp.moved_ids m WHERE play_log.path = m.old";
/* The albums, with their identities in temp.moved_ids; ud_move_sql's statements after its first go with it. */
static const char ud_follow_albums_sql[] =
	UD_OUT("t.added", "favourite_albums", "identity")
	"INSERT OR IGNORE INTO favourite_albums(identity, added) SELECT new, added FROM temp.moving WHERE new <> '';"
	"DROP TABLE temp.moving;"
	UD_NO_MORE;

/* The places: each key and file the books and bookmarks have, and k and f, what they are now. A place goes with its
 * file, under the key of the book that is in now. One whose file is no more goes back to the start of its book (lost: its
 * bookmarks go); its book gone too (f ''), it goes. */
#define UD_PLACES                                                                                            \
	"DROP TABLE IF EXISTS temp.placed;"                                                                      \
	"CREATE TEMP TABLE placed AS SELECT key, file, key k, file f, 0 lost FROM books UNION"                   \
	" SELECT key, file, key, file, 0 FROM bookmarks WHERE substr(key, 1, 4) <> 'pod:'" /* an episode's: not a path */
static const char ud_places_sql[] =
	"UPDATE temp.placed SET lost = 1, f = k WHERE f = '' AND file <> '';"
	"UPDATE temp.placed SET k = coalesce(r1_book_of(f), nullif(k, ''), f) WHERE f <> '';"
	"DELETE FROM temp.placed WHERE k = key AND f = file AND NOT lost;"
	"CREATE TEMP TABLE moving AS SELECT b.*, p.k, p.f, p.lost FROM books b JOIN temp.placed p"
	" ON p.key = b.key AND p.file = b.file;"
	"DELETE FROM books WHERE key IN (SELECT key FROM temp.moving);"
	/* Two places of one book: the one listened to last, and the time of both. */
	"INSERT INTO books(key, file, pos_ms, paused_at, finished, played_at, listened_ms)"
	" SELECT k, f, CASE WHEN lost THEN 0 ELSE pos_ms END, paused_at, finished, played_at, listened_ms FROM temp.moving"
	" WHERE k <> '' AND (f <> '' OR file = '') ON CONFLICT(key) DO UPDATE SET listened_ms = listened_ms + excluded.listened_ms,"
	" file = CASE WHEN excluded.played_at > played_at THEN excluded.file ELSE file END,"
	" pos_ms = CASE WHEN excluded.played_at > played_at THEN excluded.pos_ms ELSE pos_ms END,"
	" paused_at = CASE WHEN excluded.played_at > played_at THEN excluded.paused_at ELSE paused_at END,"
	" finished = CASE WHEN excluded.played_at > played_at THEN excluded.finished ELSE finished END,"
	" played_at = max(played_at, excluded.played_at);"
	"DROP TABLE temp.moving;"
	"DELETE FROM bookmarks WHERE EXISTS (SELECT 1 FROM temp.placed p WHERE p.key = bookmarks.key"
	" AND p.file = bookmarks.file AND (p.lost OR (p.f = '' AND p.file <> '')));"
	"UPDATE bookmarks SET key = p.k, file = p.f FROM temp.placed p WHERE p.key = bookmarks.key AND p.file = bookmarks.file;"
	"DROP TABLE temp.placed; DELETE FROM temp.moved_ids";

typedef struct {
	ud_book_of_fn fn;
	void *ctx;
} book_of_t;

/* r1_book_of(file): its book's key, NULL when it is in none. */
static void r1_book_of(sqlite3_context *c, int argc, sqlite3_value **argv) {
	(void)argc;
	const book_of_t *b = sqlite3_user_data(c);
	const char *file = (const char *)sqlite3_value_text(argv[0]);
	char key[1024];
	if (b->fn && file && b->fn(b->ctx, file, key, sizeof key))
		sqlite3_result_text(c, key, -1, SQLITE_TRANSIENT);
}

static int64_t followed(userdata_t *ud, const char *name) {
	int64_t batch = 0;
	char sql[80];
	snprintf(sql, sizeof sql, "SELECT coalesce(max(batch), 0) FROM followed WHERE name = '%s'", name);
	if (int_query(ud->db, sql, &batch) != SQLITE_OK) {
		log_db(ud->db, "followed");
		return -1;
	}
	return batch;
}

static bool sql_ok(userdata_t *ud, const char *sql) {
	return sqlite3_exec(ud->db, sql, NULL, NULL, NULL) == SQLITE_OK;
}

static bool follow_batch(userdata_t *ud, const ud_moves_t *m) {
	bool ok = fill_pairs(ud, m->olds, m->news, m->n) && sql_ok(ud, ud_follow_sql);
	if (ok && m->n_ids) {
		ok = fill_pairs(ud, m->old_ids, m->new_ids, m->n_ids) && sql_ok(ud, ud_follow_albums_sql);
		for (size_t i = UD_MOVE_PATHS + 1; ok && i < UD_MOVE_COUNT; i++)
			ok = sql_ok(ud, ud_move_sql[i]);
	}
	return ok;
}

/* BEGIN IMMEDIATE to COMMIT, the commit on the card when it returns (WAL's NORMAL leaves the last ones to a power
 * cut): what is done next may forget what it was made from. *sync is for durable_end. */
static bool durable_begin(userdata_t *ud, int64_t *sync) {
	*sync = 2;
	int_query(ud->db, "PRAGMA synchronous", sync);
	return sql_ok(ud, "PRAGMA synchronous = FULL") && sql_ok(ud, "BEGIN IMMEDIATE");
}

static bool durable_end(userdata_t *ud, bool ok, int64_t sync, const char *what) {
	ok = ok && sql_ok(ud, "COMMIT");
	if (!ok) {
		log_db(ud->db, what);
		if (!sqlite3_get_autocommit(ud->db))
			sql_ok(ud, "ROLLBACK");
	}
	if (sync < 2)
		sql_ok(ud, "PRAGMA synchronous = NORMAL");
	return ok;
}

bool userdata_files_moved(userdata_t *ud, const ud_moves_t *m, size_t n, ud_book_of_fn book_of, void *ctx,
						  size_t *before) {
	if (before)
		*before = n;
	if (!ud || !m || !n)
		return false;
	int64_t last = followed(ud, "files"), sync;
	if (last < 0)
		return false;
	size_t from = n;
	while (from > 0 && m[from - 1].batch != last)
		from--;
	if (before)
		*before = from;
	if (from == n)
		return true;
	book_of_t b = {book_of, ctx};
	bool ok = sql_ok(ud, UD_MOVED_IDS) && sqlite3_create_function_v2(ud->db, "r1_book_of", 1, SQLITE_UTF8, &b, r1_book_of,
																	 NULL, NULL, NULL) == SQLITE_OK;
	if (!durable_begin(ud, &sync))
		ok = false;
	ok = ok && sql_ok(ud, UD_PLACES);
	for (size_t i = from; ok && i < n; i++)
		ok = follow_batch(ud, &m[i]);
	char sql[120];
	snprintf(sql, sizeof sql, "INSERT OR REPLACE INTO followed(name, batch) VALUES('files', %lld)",
			 (long long)m[n - 1].batch);
	ok = durable_end(ud, ok && sql_ok(ud, ud_places_sql) && sql_ok(ud, sql), sync, "files moved");
	sqlite3_create_function_v2(ud->db, "r1_book_of", 1, SQLITE_UTF8, NULL, NULL, NULL, NULL, NULL);
	return ok;
}

int64_t userdata_playlists_followed(userdata_t *ud, size_t *left) {
	int64_t n = 0;
	*left = 0;
	if (!ud || int_query(ud->db, "SELECT count(*) FROM followed_playlists", &n) != SQLITE_OK)
		return -1;
	*left = (size_t)n;
	return followed(ud, "playlists");
}

bool userdata_follow_pl(userdata_t *ud, const char *path, ud_follow_pl_t *out) {
	*out = (ud_follow_pl_t){.done = -1};
	sqlite3_stmt *s = NULL;
	int rc = !ud || !path ? SQLITE_MISUSE
						  : sqlite3_prepare_v2(ud->db, "SELECT done, plan, sum, tries FROM followed_playlists WHERE path = ?1",
											   -1, &s, NULL);
	if (rc == SQLITE_OK) {
		sqlite3_bind_text(s, 1, path, -1, SQLITE_STATIC);
		if ((rc = sqlite3_step(s)) == SQLITE_ROW)
			*out = (ud_follow_pl_t){.done = sqlite3_column_int64(s, 0), .plan = sqlite3_column_int64(s, 1),
									.sum = sqlite3_column_int64(s, 2), .tries = sqlite3_column_int(s, 3)};
	}
	sqlite3_finalize(s);
	return rc == SQLITE_ROW || rc == SQLITE_DONE;
}

static bool put_follow_pl(userdata_t *ud, const char *path, const ud_follow_pl_t *p) {
	sqlite3_stmt *s = NULL;
	bool ok = sqlite3_prepare_v2(ud->db, "INSERT OR REPLACE INTO followed_playlists(path, done, plan, sum, tries)"
										 " VALUES(?1, ?2, ?3, ?4, ?5)", -1, &s, NULL) == SQLITE_OK;
	if (ok) {
		sqlite3_bind_text(s, 1, path, -1, SQLITE_STATIC);
		sqlite3_bind_int64(s, 2, p->done);
		sqlite3_bind_int64(s, 3, p->plan);
		sqlite3_bind_int64(s, 4, p->sum);
		sqlite3_bind_int(s, 5, p->tries);
		ok = sqlite3_step(s) == SQLITE_DONE;
	}
	sqlite3_finalize(s);
	return ok;
}

bool userdata_follow_pl_set(userdata_t *ud, const char *path, const ud_follow_pl_t *p) {
	int64_t sync;
	if (!ud || !path || !p)
		return false;
	bool ok = durable_begin(ud, &sync);
	return durable_end(ud, ok && put_follow_pl(ud, path, p), sync, "playlist followed");
}

bool userdata_playlists_followed_set(userdata_t *ud, int64_t batch, char *const *paths, const ud_follow_pl_t *left,
									 size_t n) {
	int64_t sync;
	char sql[120];
	if (!ud)
		return false;
	snprintf(sql, sizeof sql, "INSERT OR REPLACE INTO followed(name, batch) VALUES('playlists', %lld);"
			 "DELETE FROM followed_playlists", (long long)batch);
	bool ok = durable_begin(ud, &sync) && sql_ok(ud, sql);
	for (size_t i = 0; ok && i < n; i++)
		if (left[i].tries)
			ok = put_follow_pl(ud, paths[i], &left[i]);
	return durable_end(ud, ok, sync, "playlists followed");
}

/* --- plays ----------------------------------------------------------------- */

static void bind_text(sqlite3_stmt *s, int i, const char *t, size_t cap);
static void bind_u64(sqlite3_stmt *s, int i, uint64_t v);
static bool finish(userdata_t *ud, bool ok, const char *what);

static bool run_played(userdata_t *ud, const char *rel, int64_t now) {
	sqlite3_stmt *s = ud->q[Q_PLAYED];
	sqlite3_bind_text(s, 1, rel, -1, SQLITE_STATIC);
	sqlite3_bind_int64(s, 2, now);
	return run(ud, s);
}

/* A play or listening time on day, inside its transaction: what is stored for a period holding that day is dropped, to
 * be worked out again. Only a clock that was wrong brings one to a finished period; else nothing is stored yet. */
static bool recap_day_changed(userdata_t *ud, const char *day, size_t cap) {
	bind_text(ud->q[Q_RECAP_SUMMARY_OFF], 1, day, cap);
	bind_text(ud->q[Q_RECAP_COVERS_OFF], 1, day, cap);
	bool ok = run(ud, ud->q[Q_RECAP_SUMMARY_OFF]);
	return run(ud, ud->q[Q_RECAP_COVERS_OFF]) && ok;
}

bool userdata_played(userdata_t *ud, const char *rel, int64_t now, const ud_play_t *log) {
	if (!ud || !rel)
		return false;
	if (!log)
		return run_played(ud, rel, now);
	if (sqlite3_exec(ud->db, "BEGIN IMMEDIATE", NULL, NULL, NULL) != SQLITE_OK) {
		log_db(ud->db, "played");
		return false;
	}
	bool ok = run_played(ud, rel, now);
	if (ok && now >= UD_PLAY_LOG_FROM) {
		sqlite3_stmt *s = ud->q[Q_PLAY_LOG_ADD];
		sqlite3_bind_int64(s, 1, now);
		bind_text(s, 2, log->day, sizeof log->day);
		bind_text(s, 3, rel, 4096);
		bind_text(s, 4, log->title, sizeof log->title);
		bind_text(s, 5, log->artist, sizeof log->artist);
		bind_text(s, 6, log->album, sizeof log->album);
		bind_text(s, 7, log->album_identity, sizeof log->album_identity);
		bind_u64(s, 8, log->duration_ms);
		ok = run(ud, s) && recap_day_changed(ud, log->day, sizeof log->day);
	}
	return finish(ud, ok, "played commit");
}

bool userdata_playlist_played(userdata_t *ud, const char *rel, int64_t now) {
	if (!ud || !rel || !*rel)
		return false;
	sqlite3_stmt *s = ud->q[Q_PLAYLIST_PLAYED];
	sqlite3_bind_text(s, 1, rel, -1, SQLITE_STATIC);
	sqlite3_bind_int64(s, 2, now);
	return run(ud, s);
}

bool userdata_playlist_moved(userdata_t *ud, const char *old_rel, const char *new_rel) {
	if (!ud || !old_rel || !new_rel || !*old_rel || !*new_rel)
		return false;
	sqlite3_stmt *s = ud->q[Q_PLAYLIST_MOVED];
	sqlite3_bind_text(s, 1, old_rel, -1, SQLITE_STATIC);
	sqlite3_bind_text(s, 2, new_rel, -1, SQLITE_STATIC);
	return run(ud, s);
}

bool userdata_clear_plays(userdata_t *ud) {
	if (!ud)
		return false;
	if (sqlite3_exec(ud->db, "BEGIN IMMEDIATE", NULL, NULL, NULL) != SQLITE_OK) {
		log_db(ud->db, "clear plays");
		return false;
	}
	bool ok = run(ud, ud->q[Q_CLEAR_PLAYS]) && run(ud, ud->q[Q_CLEAR_PLAY_LOG]) && run(ud, ud->q[Q_CLEAR_PLAYLIST_PLAYS]);
	if (ok && sqlite3_exec(ud->db, "DELETE FROM recap_summary;DELETE FROM recap_covers", NULL, NULL, NULL) != SQLITE_OK) {
		log_db(ud->db, "clear recap summary");
		ok = false;
	}
	return finish(ud, ok, "clear plays commit");
}

size_t userdata_play_count(userdata_t *ud, const char *rel) {
	if (!ud || !rel)
		return 0;
	sqlite3_stmt *s = ud->q[Q_PLAY_COUNT];
	sqlite3_bind_text(s, 1, rel, -1, SQLITE_STATIC);
	int rc = sqlite3_step(s);
	int64_t n = rc == SQLITE_ROW ? sqlite3_column_int64(s, 0) : 0;
	if (rc != SQLITE_ROW && rc != SQLITE_DONE)
		log_db(ud->db, "play count");
	done(s);
	return n > 0 ? (size_t)n : 0;
}

/* --- books ----------------------------------------------------------------- */

/* A text column into out, false when it does not fit. */
static bool col_copy(sqlite3_stmt *s, int i, char *out, size_t cap) {
	const char *t = (const char *)sqlite3_column_text(s, i);
	size_t n = t ? (size_t)sqlite3_column_bytes(s, i) : 0;
	if (n >= cap)
		return false;
	memcpy(out, t ? t : "", n);
	out[n] = '\0';
	return true;
}

/* Steps a BOOK_COLS query: true with its row in key (when not NULL) and
 * out. */
static bool read_book(userdata_t *ud, sqlite3_stmt *s, char *key, size_t cap, userdata_book_t *out) {
	int rc = sqlite3_step(s);
	bool ok = false;
	if (rc == SQLITE_ROW) {
		userdata_book_t b;
		memset(&b, 0, sizeof b);
		ok = (!key || col_copy(s, 0, key, cap)) && col_copy(s, 1, b.file, sizeof b.file);
		int64_t pos = sqlite3_column_int64(s, 2);
		b.pos_ms = pos > 0 ? (uint64_t)pos : 0;
		b.paused_at = sqlite3_column_int64(s, 3);
		b.played_at = sqlite3_column_int64(s, 4);
		b.finished = sqlite3_column_int(s, 5) != 0;
		if (ok && out)
			*out = b;
		if (!ok)
			fprintf(stderr, "userdata: a book's key or file is too long\n");
	} else if (rc != SQLITE_DONE) {
		log_db(ud->db, "book");
	}
	done(s);
	return ok;
}

bool userdata_book_get(userdata_t *ud, const char *key, userdata_book_t *out) {
	if (!ud || !key)
		return false;
	sqlite3_stmt *s = ud->q[Q_BOOK_GET];
	sqlite3_bind_text(s, 1, key, -1, SQLITE_STATIC);
	return read_book(ud, s, NULL, 0, out);
}

bool userdata_book_put(userdata_t *ud, const char *key, const userdata_book_t *b) {
	if (!ud || !key || !b)
		return false;
	sqlite3_stmt *s = ud->q[Q_BOOK_PUT];
	sqlite3_bind_text(s, 1, key, -1, SQLITE_STATIC);
	sqlite3_bind_text(s, 2, b->file, (int)strnlen(b->file, sizeof b->file), SQLITE_STATIC);
	sqlite3_bind_int64(s, 3, b->pos_ms > INT64_MAX ? INT64_MAX : (sqlite3_int64)b->pos_ms);
	sqlite3_bind_int64(s, 4, b->paused_at);
	sqlite3_bind_int64(s, 5, b->played_at);
	sqlite3_bind_int(s, 6, b->finished ? 1 : 0);
	return run(ud, s);
}

bool userdata_book_latest(userdata_t *ud, size_t skip, char *key, size_t cap, userdata_book_t *out) {
	if (!ud || !key || cap == 0)
		return false;
	sqlite3_stmt *s = ud->q[Q_BOOK_LATEST];
	sqlite3_bind_int64(s, 1, (sqlite3_int64)skip);
	return read_book(ud, s, key, cap, out);
}

/* --- scrobbles ------------------------------------------------------------- */

/* Ends the transaction begun by the caller: COMMIT when ok, else ROLLBACK. */
static bool finish(userdata_t *ud, bool ok, const char *what) {
	if (ok && sqlite3_exec(ud->db, "COMMIT", NULL, NULL, NULL) != SQLITE_OK) {
		log_db(ud->db, what);
		ok = false;
	}
	if (!ok)
		sqlite3_exec(ud->db, "ROLLBACK", NULL, NULL, NULL);
	return ok;
}

bool userdata_bookmark_add(userdata_t *ud, const char *key, const char *file, uint64_t pos_ms, int64_t added) {
	if (!ud || !key || !file)
		return false;
	sqlite3_stmt *s = ud->q[Q_BOOKMARK_ADD];
	sqlite3_bind_text(s, 1, key, -1, SQLITE_STATIC);
	sqlite3_bind_text(s, 2, file, -1, SQLITE_STATIC);
	sqlite3_bind_int64(s, 3, (sqlite3_int64)pos_ms);
	sqlite3_bind_int64(s, 4, added);
	return run(ud, s);
}

bool userdata_bookmark_delete(userdata_t *ud, int64_t id) {
	if (!ud)
		return false;
	sqlite3_stmt *s = ud->q[Q_BOOKMARK_DEL];
	sqlite3_bind_int64(s, 1, id);
	return run(ud, s);
}

bool userdata_bookmark_each(userdata_t *ud, const char *key, void (*cb)(void *ctx, const ud_bookmark_t *), void *ctx) {
	if (!ud || !key || !cb)
		return false;
	sqlite3_stmt *s = ud->q[Q_BOOKMARK_LIST];
	sqlite3_bind_text(s, 1, key, -1, SQLITE_STATIC);
	int rc;
	while ((rc = sqlite3_step(s)) == SQLITE_ROW) {
		ud_bookmark_t b;
		memset(&b, 0, sizeof b);
		if (!col_copy(s, 1, b.file, sizeof b.file)) {
			fprintf(stderr, "userdata: a bookmark's file is too long\n");
			continue;
		}
		b.id = sqlite3_column_int64(s, 0);
		int64_t pos = sqlite3_column_int64(s, 2);
		b.pos_ms = pos > 0 ? (uint64_t)pos : 0;
		b.added = sqlite3_column_int64(s, 3);
		cb(ctx, &b);
	}
	if (rc != SQLITE_DONE)
		log_db(ud->db, "bookmarks");
	done(s);
	return rc == SQLITE_DONE;
}

bool userdata_scrobble_add(userdata_t *ud, const ud_scrobble_t *r, int *dropped) {
	if (dropped)
		*dropped = 0;
	if (!ud || !r)
		return false;
	if (sqlite3_exec(ud->db, "BEGIN IMMEDIATE", NULL, NULL, NULL) != SQLITE_OK) {
		log_db(ud->db, "scrobble");
		return false;
	}
	sqlite3_stmt *s = ud->q[Q_SCROBBLE_ADD];
	sqlite3_bind_text(s, 1, r->artist, -1, SQLITE_STATIC);
	sqlite3_bind_text(s, 2, r->title, -1, SQLITE_STATIC);
	sqlite3_bind_text(s, 3, r->album, -1, SQLITE_STATIC);
	sqlite3_bind_int64(s, 4, r->started);
	sqlite3_bind_int(s, 5, r->duration_s);
	bool ok = run(ud, s);
	int gone = 0;
	if (ok) {
		s = ud->q[Q_SCROBBLE_TRIM];
		sqlite3_bind_int(s, 1, UD_SCROBBLES_MAX);
		ok = run(ud, s);
		gone = sqlite3_changes(ud->db);
	}
	ok = finish(ud, ok, "scrobble commit");
	if (ok && dropped)
		*dropped = gone;
	return ok;
}

size_t userdata_scrobbles_oldest(userdata_t *ud, ud_scrobble_t *out, size_t cap) {
	if (!ud || !out || cap == 0)
		return 0;
	sqlite3_stmt *s = ud->q[Q_SCROBBLE_OLDEST];
	sqlite3_bind_int64(s, 1, cap > INT32_MAX ? INT32_MAX : (sqlite3_int64)cap);
	size_t n = 0;
	int rc;
	while (n < cap && (rc = sqlite3_step(s)) == SQLITE_ROW) {
		ud_scrobble_t *r = &out[n++];
		r->id = sqlite3_column_int64(s, 0);
		const char *text[3] = {(const char *)sqlite3_column_text(s, 1), (const char *)sqlite3_column_text(s, 2),
							   (const char *)sqlite3_column_text(s, 3)};
		snprintf(r->artist, sizeof r->artist, "%s", text[0] ? text[0] : "");
		snprintf(r->title, sizeof r->title, "%s", text[1] ? text[1] : "");
		snprintf(r->album, sizeof r->album, "%s", text[2] ? text[2] : "");
		r->started = sqlite3_column_int64(s, 4);
		r->duration_s = sqlite3_column_int(s, 5);
	}
	done(s);
	return n;
}

size_t userdata_scrobbles_count(userdata_t *ud) {
	if (!ud)
		return 0;
	sqlite3_stmt *s = ud->q[Q_SCROBBLE_COUNT];
	int rc = sqlite3_step(s);
	int64_t n = rc == SQLITE_ROW ? sqlite3_column_int64(s, 0) : 0;
	if (rc != SQLITE_ROW)
		log_db(ud->db, "scrobble count");
	done(s);
	return n > 0 ? (size_t)n : 0;
}

bool userdata_scrobbles_remove(userdata_t *ud, const int64_t *ids, size_t n) {
	if (!ud || (n > 0 && !ids))
		return false;
	if (n == 0)
		return true;
	if (sqlite3_exec(ud->db, "BEGIN IMMEDIATE", NULL, NULL, NULL) != SQLITE_OK) {
		log_db(ud->db, "scrobble remove");
		return false;
	}
	bool ok = true;
	for (size_t i = 0; ok && i < n; i++) {
		sqlite3_stmt *s = ud->q[Q_SCROBBLE_DEL];
		sqlite3_bind_int64(s, 1, ids[i]);
		ok = run(ud, s);
	}
	return finish(ud, ok, "scrobble remove commit");
}

bool userdata_scrobbles_clear(userdata_t *ud) {
	return ud && run(ud, ud->q[Q_SCROBBLE_CLEAR]);
}

/* --- stations -------------------------------------------------------------- */

static void read_station(sqlite3_stmt *s, ud_station_t *r) {
	char *const dst[7] = {r->uuid, r->name, r->url, r->codec, r->country, r->favicon, r->homepage};
	const size_t cap[7] = {sizeof r->uuid, sizeof r->name, sizeof r->url, sizeof r->codec, sizeof r->country,
						   sizeof r->favicon, sizeof r->homepage};
	const int col[7] = {1, 2, 3, 4, 6, 7, 9};
	r->id = sqlite3_column_int64(s, 0);
	for (int i = 0; i < 7; i++) {
		const char *t = (const char *)sqlite3_column_text(s, col[i]);
		snprintf(dst[i], cap[i], "%s", t ? t : "");
	}
	r->bitrate = sqlite3_column_int(s, 5);
	r->position = sqlite3_column_int(s, 8);
}

static int64_t station_count(userdata_t *ud) {
	sqlite3_stmt *s = ud->q[Q_STATION_COUNT];
	int rc = sqlite3_step(s);
	int64_t n = rc == SQLITE_ROW ? sqlite3_column_int64(s, 0) : -1;
	if (rc != SQLITE_ROW)
		log_db(ud->db, "station count");
	done(s);
	return n;
}

bool userdata_station_get(userdata_t *ud, const char *uuid, ud_station_t *out) {
	if (!ud || !uuid)
		return false;
	sqlite3_stmt *s = ud->q[Q_STATION_GET];
	sqlite3_bind_text(s, 1, uuid, -1, SQLITE_STATIC);
	bool found = sqlite3_step(s) == SQLITE_ROW;
	if (found && out)
		read_station(s, out);
	done(s);
	return found;
}

bool userdata_station_add(userdata_t *ud, ud_station_t *st) {
	if (!ud || !st || !st->uuid[0])
		return false;
	if (sqlite3_exec(ud->db, "BEGIN IMMEDIATE", NULL, NULL, NULL) != SQLITE_OK) {
		log_db(ud->db, "station add");
		return false;
	}
	int64_t n = station_count(ud);
	bool ok = n >= 0 && n < UD_STATIONS_MAX && !userdata_station_get(ud, st->uuid, NULL);
	if (ok) {
		sqlite3_stmt *s = ud->q[Q_STATION_ADD];
		sqlite3_bind_text(s, 1, st->uuid, -1, SQLITE_STATIC);
		sqlite3_bind_text(s, 2, st->name, -1, SQLITE_STATIC);
		sqlite3_bind_text(s, 3, st->url, -1, SQLITE_STATIC);
		sqlite3_bind_text(s, 4, st->codec, -1, SQLITE_STATIC);
		sqlite3_bind_int(s, 5, st->bitrate);
		sqlite3_bind_text(s, 6, st->country, -1, SQLITE_STATIC);
		sqlite3_bind_text(s, 7, st->favicon, -1, SQLITE_STATIC);
		sqlite3_bind_int64(s, 8, n);
		sqlite3_bind_text(s, 9, st->homepage, -1, SQLITE_STATIC);
		ok = run(ud, s);
		if (ok) {
			st->id = sqlite3_last_insert_rowid(ud->db);
			st->position = (int)n;
		}
	}
	return finish(ud, ok, "station add commit");
}

bool userdata_station_remove(userdata_t *ud, const char *uuid) {
	ud_station_t st;
	if (!ud || !uuid)
		return false;
	if (sqlite3_exec(ud->db, "BEGIN IMMEDIATE", NULL, NULL, NULL) != SQLITE_OK) {
		log_db(ud->db, "station remove");
		return false;
	}
	bool ok = userdata_station_get(ud, uuid, &st);
	if (ok) {
		sqlite3_stmt *s = ud->q[Q_STATION_DEL];
		sqlite3_bind_text(s, 1, uuid, -1, SQLITE_STATIC);
		ok = run(ud, s);
	}
	if (ok) {
		sqlite3_stmt *s = ud->q[Q_STATION_CLOSE];
		sqlite3_bind_int(s, 1, st.position);
		ok = run(ud, s);
	}
	return finish(ud, ok, "station remove commit");
}

size_t userdata_stations(userdata_t *ud, ud_station_t *out, size_t cap) {
	if (!ud || !out || cap == 0)
		return 0;
	sqlite3_stmt *s = ud->q[Q_STATION_LIST];
	sqlite3_bind_int64(s, 1, cap > INT32_MAX ? INT32_MAX : (sqlite3_int64)cap);
	size_t n = 0;
	while (n < cap && sqlite3_step(s) == SQLITE_ROW)
		read_station(s, &out[n++]);
	done(s);
	return n;
}

bool userdata_stations_order(userdata_t *ud, const char *const *uuids, size_t n) {
	if (!ud || (n > 0 && !uuids) || n > UD_STATIONS_MAX)
		return false;
	for (size_t i = 0; i < n; i++) {
		if (!uuids[i])
			return false;
		for (size_t k = 0; k < i; k++)
			if (strcmp(uuids[i], uuids[k]) == 0)
				return false;
	}
	if (sqlite3_exec(ud->db, "BEGIN IMMEDIATE", NULL, NULL, NULL) != SQLITE_OK) {
		log_db(ud->db, "stations order");
		return false;
	}
	/* Distinct, as many as are saved, and each one changes a row: exactly the saved ones. */
	bool ok = station_count(ud) == (int64_t)n;
	for (size_t i = 0; ok && i < n; i++) {
		sqlite3_stmt *s = ud->q[Q_STATION_SETPOS];
		sqlite3_bind_text(s, 1, uuids[i], -1, SQLITE_STATIC);
		sqlite3_bind_int(s, 2, (int)i);
		ok = run(ud, s) && sqlite3_changes(ud->db) == 1;
	}
	return finish(ud, ok, "stations order commit");
}

/* --- listening ------------------------------------------------------------- */

bool userdata_listen_add(userdata_t *ud, const char *day, listen_kind_t kind, uint64_t ms, const char *book_key) {
	if (!ud || !day || (kind != LISTEN_MUSIC && kind != LISTEN_BOOK && kind != LISTEN_PODCAST))
		return false;
	sqlite3_int64 add = ms > INT64_MAX ? INT64_MAX : (sqlite3_int64)ms;
	if (sqlite3_exec(ud->db, "BEGIN IMMEDIATE", NULL, NULL, NULL) != SQLITE_OK) {
		log_db(ud->db, "listen");
		return false;
	}
	sqlite3_stmt *s = ud->q[Q_LISTEN_ADD];
	sqlite3_bind_text(s, 1, day, -1, SQLITE_STATIC);
	sqlite3_bind_int(s, 2, (int)kind);
	sqlite3_bind_int64(s, 3, add);
	bool ok = run(ud, s) && (kind != LISTEN_MUSIC || recap_day_changed(ud, day, 11));
	if (ok && book_key && book_key[0]) {
		s = ud->q[Q_BOOK_LISTEN_ADD];
		sqlite3_bind_text(s, 1, book_key, -1, SQLITE_STATIC);
		sqlite3_bind_int64(s, 2, add);
		ok = run(ud, s);
	}
	if (ok && sqlite3_exec(ud->db, "COMMIT", NULL, NULL, NULL) != SQLITE_OK) {
		log_db(ud->db, "listen commit");
		ok = false;
	}
	if (!ok)
		sqlite3_exec(ud->db, "ROLLBACK", NULL, NULL, NULL);
	return ok;
}

bool userdata_listen_totals(userdata_t *ud, const char *from_day, uint64_t out[3]) {
	out[LISTEN_MUSIC] = out[LISTEN_BOOK] = out[LISTEN_PODCAST] = 0;
	if (!ud || !from_day)
		return false;
	sqlite3_stmt *s = ud->q[Q_LISTEN_TOTALS];
	sqlite3_bind_text(s, 1, from_day, -1, SQLITE_STATIC);
	int rc;
	while ((rc = sqlite3_step(s)) == SQLITE_ROW) {
		int kind = sqlite3_column_int(s, 0);
		int64_t ms = sqlite3_column_int64(s, 1);
		if (kind >= LISTEN_MUSIC && kind <= LISTEN_PODCAST && ms > 0)
			out[kind] = (uint64_t)ms;
	}
	done(s);
	if (rc != SQLITE_DONE) {
		log_db(ud->db, "listen totals");
		out[LISTEN_MUSIC] = out[LISTEN_BOOK] = out[LISTEN_PODCAST] = 0;
		return false;
	}
	return true;
}

bool userdata_listen_week(userdata_t *ud, const char days[7][11], uint64_t out[7], uint64_t *week_total) {
	memset(out, 0, 7 * sizeof *out);
	if (week_total) *week_total = 0;
	if (!ud || !days)
		return false;
	sqlite3_stmt *s = ud->q[Q_LISTEN_WEEK];
	sqlite3_bind_text(s, 1, days[0], -1, SQLITE_STATIC);
	sqlite3_bind_text(s, 2, days[6], -1, SQLITE_STATIC);
	uint64_t total = 0;
	int rc;
	while ((rc = sqlite3_step(s)) == SQLITE_ROW) {
		const char *d = (const char *)sqlite3_column_text(s, 0);
		int64_t ms = sqlite3_column_int64(s, 1);
		if (!d || ms <= 0) continue;
		for (int i = 0; i < 7; i++) {
			if (strcmp(d, days[i]) == 0) {
				out[i] = (uint64_t)ms;
				total += (uint64_t)ms;
				break;
			}
		}
	}
	done(s);
	if (rc != SQLITE_DONE) {
		log_db(ud->db, "listen week");
		memset(out, 0, 7 * sizeof *out);
		return false;
	}
	if (week_total) *week_total = total;
	return true;
}

bool userdata_listen_reset(userdata_t *ud) {
	if (!ud)
		return false;
	if (sqlite3_exec(ud->db, "BEGIN IMMEDIATE;DELETE FROM listening;DELETE FROM plays;DELETE FROM play_log;"
					 "DELETE FROM recap_summary;DELETE FROM recap_covers;UPDATE books SET listened_ms = 0;COMMIT", NULL,
					 NULL, NULL) == SQLITE_OK)
		return true;
	log_db(ud->db, "listen reset");
	sqlite3_exec(ud->db, "ROLLBACK", NULL, NULL, NULL);
	return false;
}

uint64_t userdata_book_listened(userdata_t *ud, const char *key) {
	if (!ud || !key)
		return 0;
	sqlite3_stmt *s = ud->q[Q_BOOK_LISTENED];
	sqlite3_bind_text(s, 1, key, -1, SQLITE_STATIC);
	int rc = sqlite3_step(s);
	int64_t ms = rc == SQLITE_ROW ? sqlite3_column_int64(s, 0) : 0;
	if (rc != SQLITE_ROW && rc != SQLITE_DONE)
		log_db(ud->db, "book listened");
	done(s);
	return ms > 0 ? (uint64_t)ms : 0;
}

/* --- podcasts -------------------------------------------------------------- */

#define SHOW_COLS "id, feed, title, author, cover_url, cover_key, added, checked, speed, cover_failed, subscribed"
#define EPISODE_COLS                                                                                       \
	"id, show, guid, title, url, file, published, found, played_at, duration_ms, size, pos_ms, listened_ms," \
	" played, paused_at, partial"

/* A text column into out, cut to fit (never a failure: a feed's text is not ours to refuse). */
static void col_text(sqlite3_stmt *s, int i, char *out, size_t cap) {
	const char *t = (const char *)sqlite3_column_text(s, i);
	size_t n = t ? (size_t)sqlite3_column_bytes(s, i) : 0;
	if (n >= cap)
		n = cap - 1;
	memcpy(out, t ? t : "", n);
	out[n] = '\0';
}

static uint64_t col_u64(sqlite3_stmt *s, int i) {
	int64_t v = sqlite3_column_int64(s, i);
	return v > 0 ? (uint64_t)v : 0;
}

static void bind_text(sqlite3_stmt *s, int i, const char *t, size_t cap) {
	sqlite3_bind_text(s, i, t, (int)strnlen(t, cap), SQLITE_STATIC);
}

static void bind_u64(sqlite3_stmt *s, int i, uint64_t v) {
	sqlite3_bind_int64(s, i, v > INT64_MAX ? INT64_MAX : (sqlite3_int64)v);
}

static sqlite3_stmt *prep(userdata_t *ud, const char *sql) {
	sqlite3_stmt *s = NULL;
	if (!ud || sqlite3_prepare_v2(ud->db, sql, -1, &s, NULL) != SQLITE_OK) {
		if (ud)
			log_db(ud->db, "prepare");
		sqlite3_finalize(s);
		return NULL;
	}
	return s;
}

/* Runs sql as a write with id, a, b and text bound to ?1 to ?4; false when need_row and no row changed. */
static bool exec1(userdata_t *ud, const char *sql, int64_t id, int64_t a, int64_t b, const char *text, bool need_row) {
	sqlite3_stmt *s = prep(ud, sql);
	if (!s)
		return false;
	sqlite3_bind_int64(s, 1, id);
	sqlite3_bind_int64(s, 2, a);
	sqlite3_bind_int64(s, 3, b);
	if (text)
		bind_text(s, 4, text, 4096);
	int rc = sqlite3_step(s);
	sqlite3_finalize(s);
	if (rc != SQLITE_DONE) {
		log_db(ud->db, "write");
		return false;
	}
	return !need_row || sqlite3_changes(ud->db) > 0;
}

static void read_show(sqlite3_stmt *s, ud_show_t *o) {
	memset(o, 0, sizeof *o);
	o->id = sqlite3_column_int64(s, 0);
	col_text(s, 1, o->feed, sizeof o->feed);
	col_text(s, 2, o->title, sizeof o->title);
	col_text(s, 3, o->author, sizeof o->author);
	col_text(s, 4, o->cover_url, sizeof o->cover_url);
	col_text(s, 5, o->cover_key, sizeof o->cover_key);
	o->added = sqlite3_column_int64(s, 6);
	o->checked = sqlite3_column_int64(s, 7);
	o->speed = sqlite3_column_int(s, 8);
	col_text(s, 9, o->cover_failed, sizeof o->cover_failed);
	o->subscribed = sqlite3_column_int(s, 10) != 0;
}

static void read_episode(sqlite3_stmt *s, ud_episode_t *o) {
	memset(o, 0, sizeof *o);
	o->id = sqlite3_column_int64(s, 0);
	o->show = sqlite3_column_int64(s, 1);
	col_text(s, 2, o->guid, sizeof o->guid);
	col_text(s, 3, o->title, sizeof o->title);
	col_text(s, 4, o->url, sizeof o->url);
	col_text(s, 5, o->file, sizeof o->file);
	o->published = sqlite3_column_int64(s, 6);
	o->found = sqlite3_column_int64(s, 7);
	o->played_at = sqlite3_column_int64(s, 8);
	o->duration_ms = col_u64(s, 9);
	o->size = col_u64(s, 10);
	o->pos_ms = col_u64(s, 11);
	o->listened_ms = col_u64(s, 12);
	o->played = sqlite3_column_int(s, 13) != 0;
	o->paused_at = sqlite3_column_int64(s, 14);
	col_text(s, 15, o->partial, sizeof o->partial);
}

int64_t userdata_show_put(userdata_t *ud, const ud_show_t *sh) {
	if (!ud || !sh || !sh->feed[0])
		return -1;
	sqlite3_stmt *s = prep(ud, "INSERT INTO shows(feed, title, author, cover_url, cover_key, added, checked, speed,"
							   " cover_failed) VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9) ON CONFLICT(feed) DO UPDATE SET"
							   " title = excluded.title, author = excluded.author, cover_url = excluded.cover_url,"
							   " cover_key = excluded.cover_key, cover_failed = excluded.cover_failed");
	if (!s)
		return -1;
	bind_text(s, 1, sh->feed, sizeof sh->feed);
	bind_text(s, 2, sh->title, sizeof sh->title);
	bind_text(s, 3, sh->author, sizeof sh->author);
	bind_text(s, 4, sh->cover_url, sizeof sh->cover_url);
	bind_text(s, 5, sh->cover_key, sizeof sh->cover_key);
	sqlite3_bind_int64(s, 6, sh->added);
	sqlite3_bind_int64(s, 7, sh->checked);
	sqlite3_bind_int(s, 8, sh->speed);
	bind_text(s, 9, sh->cover_failed, sizeof sh->cover_failed);
	int rc = sqlite3_step(s);
	sqlite3_finalize(s);
	if (rc != SQLITE_DONE) {
		log_db(ud->db, "show put");
		return -1;
	}
	if (!(s = prep(ud, "SELECT id FROM shows WHERE feed = ?1")))
		return -1;
	bind_text(s, 1, sh->feed, sizeof sh->feed);
	int64_t id = sqlite3_step(s) == SQLITE_ROW ? sqlite3_column_int64(s, 0) : -1;
	sqlite3_finalize(s);
	return id;
}

bool userdata_show_get(userdata_t *ud, int64_t id, ud_show_t *out) {
	sqlite3_stmt *s = prep(ud, "SELECT " SHOW_COLS " FROM shows WHERE id = ?1");
	if (!s)
		return false;
	sqlite3_bind_int64(s, 1, id);
	bool ok = sqlite3_step(s) == SQLITE_ROW;
	if (ok && out)
		read_show(s, out);
	sqlite3_finalize(s);
	return ok;
}

size_t userdata_shows(userdata_t *ud, ud_show_t **out) {
	if (out)
		*out = NULL;
	sqlite3_stmt *s = prep(ud, "SELECT " SHOW_COLS " FROM shows ORDER BY"
							   " coalesce((SELECT max(published) FROM episodes WHERE show = shows.id), 0) DESC,"
							   " added DESC, id DESC");
	if (!s)
		return 0;
	if (!out) {
		sqlite3_finalize(s);
		return 0;
	}
	ud_show_t *v = NULL;
	size_t n = 0, cap = 0;
	int rc;
	while ((rc = sqlite3_step(s)) == SQLITE_ROW) {
		if (n == cap) {
			ud_show_t *nv = realloc(v, (cap = cap ? cap * 2 : 16) * sizeof *v);
			if (!nv)
				break;
			v = nv;
		}
		read_show(s, &v[n++]);
	}
	sqlite3_finalize(s);
	if (n == 0) {
		free(v);
		return 0;
	}
	*out = v;
	return n;
}

bool userdata_show_delete(userdata_t *ud, int64_t id) {
	if (!ud)
		return false;
	char sql[160];
	snprintf(sql, sizeof sql, "BEGIN IMMEDIATE;DELETE FROM episodes WHERE show = %lld;DELETE FROM shows WHERE id = %lld;COMMIT",
			 (long long)id, (long long)id);
	if (sqlite3_exec(ud->db, sql, NULL, NULL, NULL) == SQLITE_OK)
		return true;
	log_db(ud->db, "show delete");
	sqlite3_exec(ud->db, "ROLLBACK", NULL, NULL, NULL);
	return false;
}

/* Its episodes not downloaded go, then the show itself when none is left. */
bool userdata_show_unsubscribe(userdata_t *ud, int64_t id, bool *kept) {
	if (kept)
		*kept = false;
	if (!ud || !userdata_show_get(ud, id, NULL))
		return false;
	char sql[300];
	snprintf(sql, sizeof sql,
			 "BEGIN IMMEDIATE;UPDATE shows SET subscribed = 0 WHERE id = %lld;"
			 "DELETE FROM episodes WHERE show = %lld AND file = '';"
			 "DELETE FROM shows WHERE id = %lld AND NOT EXISTS(SELECT 1 FROM episodes WHERE show = %lld);COMMIT",
			 (long long)id, (long long)id, (long long)id, (long long)id);
	if (sqlite3_exec(ud->db, sql, NULL, NULL, NULL) != SQLITE_OK) {
		log_db(ud->db, "show unsubscribe");
		sqlite3_exec(ud->db, "ROLLBACK", NULL, NULL, NULL);
		return false;
	}
	if (kept)
		*kept = userdata_show_get(ud, id, NULL);
	return true;
}

bool userdata_show_subscribe(userdata_t *ud, int64_t id) {
	return exec1(ud, "UPDATE shows SET subscribed = 1 WHERE id = ?1", id, 0, 0, NULL, true);
}

bool userdata_show_set_speed(userdata_t *ud, int64_t id, int speed) {
	return exec1(ud, "UPDATE shows SET speed = ?2 WHERE id = ?1", id, speed, 0, NULL, true);
}

/* The upsert keeps an episode's state (file, place, played, found, listened). */
static bool merge_one(userdata_t *ud, sqlite3_stmt *up, sqlite3_stmt *seen, int64_t show, const ud_episode_t *e,
					  int64_t found) {
	bind_text(up, 1, e->guid, sizeof e->guid);
	sqlite3_bind_int64(up, 2, show);
	bind_text(up, 3, e->title, sizeof e->title);
	bind_text(up, 4, e->url, sizeof e->url);
	sqlite3_bind_int64(up, 5, e->published);
	sqlite3_bind_int64(up, 6, found);
	bind_u64(up, 7, e->duration_ms);
	bind_u64(up, 8, e->size);
	bool ok = run(ud, up);
	if (ok) {
		bind_text(seen, 1, e->guid, sizeof e->guid);
		ok = run(ud, seen);
	}
	return ok;
}

bool userdata_episodes_merge(userdata_t *ud, int64_t show, const ud_episode_t *eps, size_t n, int64_t now, bool initial) {
	if (!ud || (n && !eps) || !userdata_show_get(ud, show, NULL))
		return false;
	if (sqlite3_exec(ud->db, "BEGIN IMMEDIATE;CREATE TEMP TABLE IF NOT EXISTS merge_seen(guid TEXT PRIMARY KEY);"
							 "DELETE FROM merge_seen",
					 NULL, NULL, NULL) != SQLITE_OK) {
		log_db(ud->db, "merge");
		sqlite3_exec(ud->db, "ROLLBACK", NULL, NULL, NULL);
		return false;
	}
	sqlite3_stmt *up = prep(ud, "INSERT INTO episodes(guid, show, title, url, published, found, duration_ms, size)"
								" VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8) ON CONFLICT(show, guid) DO UPDATE SET"
								" title = excluded.title, url = excluded.url, published = excluded.published,"
								" duration_ms = excluded.duration_ms, size = excluded.size");
	sqlite3_stmt *seen = prep(ud, "INSERT OR IGNORE INTO merge_seen(guid) VALUES(?1)");
	bool ok = up && seen;
	for (size_t i = 0; ok && i < n; i++)
		ok = merge_one(ud, up, seen, show, &eps[i], initial ? 0 : now);
	sqlite3_finalize(up);
	sqlite3_finalize(seen);
	if (ok) {
		sqlite3_stmt *s = prep(ud, "DELETE FROM episodes WHERE show = ?1 AND file = '' AND partial = '' AND pos_ms = 0"
								   " AND guid NOT IN (SELECT guid FROM merge_seen)");
		ok = s != NULL;
		if (ok) {
			sqlite3_bind_int64(s, 1, show);
			ok = run(ud, s);
			sqlite3_finalize(s);
		}
	}
	ok = ok && exec1(ud, initial ? "UPDATE shows SET checked = checked WHERE id = ?1"
								 : "UPDATE shows SET checked = ?2 WHERE id = ?1",
					 show, now, 0, NULL, false);
	if (ok && sqlite3_exec(ud->db, "DROP TABLE merge_seen;COMMIT", NULL, NULL, NULL) != SQLITE_OK) {
		log_db(ud->db, "merge commit");
		ok = false;
	}
	if (!ok)
		sqlite3_exec(ud->db, "ROLLBACK", NULL, NULL, NULL);
	return ok;
}

size_t userdata_episodes(userdata_t *ud, int64_t show, ud_episode_t **out) {
	if (out)
		*out = NULL;
	sqlite3_stmt *s = prep(ud, "SELECT " EPISODE_COLS " FROM episodes WHERE show = ?1 ORDER BY published DESC, id DESC");
	if (!s)
		return 0;
	sqlite3_bind_int64(s, 1, show);
	ud_episode_t *v = NULL;
	size_t n = 0, cap = 0;
	while (out && sqlite3_step(s) == SQLITE_ROW) {
		if (n == cap) {
			ud_episode_t *nv = realloc(v, (cap = cap ? cap * 2 : 64) * sizeof *v);
			if (!nv)
				break;
			v = nv;
		}
		read_episode(s, &v[n++]);
	}
	sqlite3_finalize(s);
	if (n == 0) {
		free(v);
		return 0;
	}
	*out = v;
	return n;
}

bool userdata_episode_get(userdata_t *ud, int64_t id, ud_episode_t *out) {
	sqlite3_stmt *s = prep(ud, "SELECT " EPISODE_COLS " FROM episodes WHERE id = ?1");
	if (!s)
		return false;
	sqlite3_bind_int64(s, 1, id);
	bool ok = sqlite3_step(s) == SQLITE_ROW;
	if (ok && out)
		read_episode(s, out);
	sqlite3_finalize(s);
	return ok;
}

bool userdata_episode_by_file(userdata_t *ud, const char *rel, ud_episode_t *out) {
	if (!rel || !*rel)
		return false;
	sqlite3_stmt *s = prep(ud, "SELECT " EPISODE_COLS " FROM episodes WHERE file = ?1");
	if (!s)
		return false;
	sqlite3_bind_text(s, 1, rel, -1, SQLITE_STATIC);
	bool ok = sqlite3_step(s) == SQLITE_ROW;
	if (ok && out)
		read_episode(s, out);
	sqlite3_finalize(s);
	return ok;
}

bool userdata_episode_set_file(userdata_t *ud, int64_t id, const char *file) {
	return file && exec1(ud, "UPDATE episodes SET file = ?4, partial = CASE WHEN ?4 != '' THEN '' ELSE partial END"
							 " WHERE id = ?1",
						 id, 0, 0, file, true);
}

bool userdata_episode_set_partial(userdata_t *ud, int64_t id, const char *rel) {
	return rel && exec1(ud, "UPDATE episodes SET partial = ?4 WHERE id = ?1", id, 0, 0, rel, true);
}

/* lower() folds ASCII only, as exFAT's case folding does for the names that matter here. */
bool userdata_path_taken(userdata_t *ud, const char *rel, int64_t except) {
	sqlite3_stmt *s = rel && *rel ? prep(ud, "SELECT 1 FROM episodes WHERE id != ?1 AND"
											 " (lower(file) = lower(?2) OR lower(partial) = lower(?2)) LIMIT 1")
								  : NULL;
	if (!s)
		return false;
	sqlite3_bind_int64(s, 1, except);
	sqlite3_bind_text(s, 2, rel, -1, SQLITE_TRANSIENT);
	bool taken = sqlite3_step(s) == SQLITE_ROW;
	sqlite3_finalize(s);
	return taken;
}

/* The place set last is the newest by placed. */
bool userdata_episode_set_place(userdata_t *ud, int64_t id, uint64_t pos_ms) {
	return exec1(ud, "UPDATE episodes SET pos_ms = ?2,"
					 " placed = CASE WHEN ?2 > 0 THEN (SELECT coalesce(max(placed), 0) + 1 FROM episodes) ELSE 0 END"
					 " WHERE id = ?1",
				 id, pos_ms > INT64_MAX ? INT64_MAX : (int64_t)pos_ms, 0, NULL, true);
}

bool userdata_episode_set_paused(userdata_t *ud, int64_t id, int64_t paused_at) {
	return exec1(ud, "UPDATE episodes SET paused_at = ?2 WHERE id = ?1", id, paused_at, 0, NULL, true);
}

bool userdata_episode_set_played(userdata_t *ud, int64_t id, bool played, int64_t now) {
	return exec1(ud, "UPDATE episodes SET played = ?2, played_at = ?3, pos_ms = 0, placed = 0 WHERE id = ?1", id,
				 played ? 1 : 0, played ? now : 0, NULL, true);
}

/* show 0: of any show. */
static bool continue_of(userdata_t *ud, int64_t show, ud_episode_t *out) {
	sqlite3_stmt *s = prep(ud, "SELECT " EPISODE_COLS " FROM episodes WHERE played = 0 AND file != '' AND pos_ms >= ?2"
							   " AND (?1 = 0 OR show = ?1) ORDER BY placed DESC, id DESC LIMIT 1");
	if (!s)
		return false;
	sqlite3_bind_int64(s, 1, show);
	sqlite3_bind_int64(s, 2, UD_EPISODE_BEGUN_MS);
	bool ok = sqlite3_step(s) == SQLITE_ROW;
	if (ok && out)
		read_episode(s, out);
	sqlite3_finalize(s);
	return ok;
}

bool userdata_episode_continue(userdata_t *ud, ud_episode_t *out) {
	return continue_of(ud, 0, out);
}

bool userdata_show_continue(userdata_t *ud, int64_t show, ud_episode_t *out) {
	return show && continue_of(ud, show, out);
}

bool userdata_episode_newest(userdata_t *ud, ud_episode_t *out, size_t *n) {
	if (n)
		*n = 0;
	sqlite3_stmt *s = prep(ud, "SELECT count(*) FROM episodes WHERE played = 0 AND file != ''");
	if (!s)
		return false;
	if (sqlite3_step(s) == SQLITE_ROW && n)
		*n = (size_t)sqlite3_column_int64(s, 0);
	sqlite3_finalize(s);
	s = prep(ud, "SELECT " EPISODE_COLS " FROM episodes WHERE played = 0 AND file != ''"
				 " ORDER BY published DESC, id DESC LIMIT 1");
	if (!s)
		return false;
	bool ok = sqlite3_step(s) == SQLITE_ROW;
	if (ok && out)
		read_episode(s, out);
	sqlite3_finalize(s);
	return ok;
}

bool userdata_episode_listened_add(userdata_t *ud, int64_t id, uint64_t ms) {
	return exec1(ud, "UPDATE episodes SET listened_ms = listened_ms + ?2 WHERE id = ?1", id,
				 ms > INT64_MAX ? INT64_MAX : (int64_t)ms, 0, NULL, true);
}

bool userdata_show_counts(userdata_t *ud, int64_t id, size_t *new_n, size_t *downloaded_n) {
	if (new_n)
		*new_n = 0;
	if (downloaded_n)
		*downloaded_n = 0;
	sqlite3_stmt *s = prep(ud, "SELECT"
							   " coalesce(sum(s.subscribed AND e.found = s.checked AND e.found != 0 AND e.played = 0"
							   " AND e.file = ''), 0),"
							   " coalesce(sum(e.file != ''), 0) FROM shows s JOIN episodes e ON e.show = s.id WHERE s.id = ?1");
	if (!s)
		return false;
	sqlite3_bind_int64(s, 1, id);
	bool ok = sqlite3_step(s) == SQLITE_ROW;
	if (ok) {
		if (new_n)
			*new_n = (size_t)sqlite3_column_int64(s, 0);
		if (downloaded_n)
			*downloaded_n = (size_t)sqlite3_column_int64(s, 1);
	}
	sqlite3_finalize(s);
	return ok && userdata_show_get(ud, id, NULL);
}

int64_t userdata_show_latest(userdata_t *ud, int64_t id) {
	sqlite3_stmt *s = prep(ud, "SELECT coalesce(max(published), 0) FROM episodes WHERE show = ?1");
	if (!s)
		return 0;
	sqlite3_bind_int64(s, 1, id);
	int64_t at = sqlite3_step(s) == SQLITE_ROW ? sqlite3_column_int64(s, 0) : 0;
	sqlite3_finalize(s);
	return at;
}

size_t userdata_downloaded_count(userdata_t *ud) {
	sqlite3_stmt *s = prep(ud, "SELECT count(*) FROM episodes WHERE file != ''");
	if (!s)
		return 0;
	size_t n = sqlite3_step(s) == SQLITE_ROW ? (size_t)sqlite3_column_int64(s, 0) : 0;
	sqlite3_finalize(s);
	return n;
}

/* --- recap ----------------------------------------------------------------- */

bool userdata_has_play_log(userdata_t *ud) {
	if (!ud)
		return false;
	sqlite3_stmt *s = prep(ud, "SELECT EXISTS(SELECT 1 FROM play_log)");
	if (!s)
		return false;
	int rc = sqlite3_step(s);
	bool any = rc == SQLITE_ROW && sqlite3_column_int(s, 0) != 0;
	if (rc != SQLITE_ROW)
		log_db(ud->db, "has play log");
	sqlite3_finalize(s);
	return any;
}

/* Text cut on a character boundary to fit cap. */
static void col_utf8(sqlite3_stmt *s, int i, char *out, size_t cap) {
	const char *t = (const char *)sqlite3_column_text(s, i);
	utf8_sanitize(t ? t : "", t ? (size_t)sqlite3_column_bytes(s, i) : 0, out, cap);
}

/* A key (path, album identity) byte for byte: it is looked up as it is. One that does not fit is "" (a cut key is wrong). */
static void col_key(sqlite3_stmt *s, int i, char *out, size_t cap) {
	const char *t = (const char *)sqlite3_column_text(s, i);
	size_t n = t ? (size_t)sqlite3_column_bytes(s, i) : 0;
	if (n >= cap)
		n = 0;
	memcpy(out, t ? t : "", n);
	out[n] = '\0';
}

#define RECAP_RANGE " WHERE day >= ?1 AND day < ?2"
bool userdata_listen_reset_range(userdata_t *ud, const char *from, const char *to) {
	if (!ud || !from || !to || strlen(from) != 10 || strlen(to) != 10 || strcmp(from, to) >= 0) return false;
	static const char *const sql[] = {
		"DELETE FROM listening" RECAP_RANGE,
		/* A forgotten file loses its plays row but keeps its log. If it came back, only the
		 * newest count entries belong to the current row. Leave older, undated counts alone.
		 * Preserve the monotonic last value unless we removed the newest play. */
		"WITH recent AS ("
		" SELECT l.path, l.at, p.count AS n, l.day >= ?1 AND l.day < ?2 AS removed,"
		" row_number() OVER (PARTITION BY l.path ORDER BY l.id DESC) AS pos"
		" FROM play_log l JOIN plays p ON p.path = l.path"
		" WHERE l.path IN (SELECT path FROM play_log" RECAP_RANGE ")),"
		" changes AS (SELECT path, sum(removed) AS lost, max(CASE WHEN NOT removed THEN at END) AS kept,"
		" max(pos = 1 AND removed) AS lost_last FROM recent WHERE pos <= n GROUP BY path)"
		" UPDATE plays SET count = count - lost, last = CASE WHEN lost_last THEN coalesce(kept, 0) ELSE last END"
		" FROM changes WHERE plays.path = changes.path AND lost > 0",
		"DELETE FROM plays WHERE count = 0 AND path IN (SELECT path FROM play_log" RECAP_RANGE ")",
		"DELETE FROM play_log" RECAP_RANGE,
		"DELETE FROM recap_summary WHERE from_day < ?2 AND to_day > ?1",
		"DELETE FROM recap_covers WHERE from_day < ?2 AND to_day > ?1",
	};
	if (sqlite3_exec(ud->db, "BEGIN IMMEDIATE", NULL, NULL, NULL) != SQLITE_OK) return false;
	bool ok = true;
	for (size_t i = 0; ok && i < sizeof sql / sizeof sql[0]; i++) {
		sqlite3_stmt *s = prep(ud, sql[i]);
		ok = s && sqlite3_bind_text(s, 1, from, -1, SQLITE_STATIC) == SQLITE_OK &&
			 sqlite3_bind_text(s, 2, to, -1, SQLITE_STATIC) == SQLITE_OK && run(ud, s);
		sqlite3_finalize(s);
	}
	return finish(ud, ok, "listen reset range");
}

/* Single-pass aggregation helpers for userdata_listen_summary: avoids scanning play_log 5 times with 6 temp B-trees. */
typedef struct {
	char *key;
	char *title;
	char *artist;
	char *album_id;
	unsigned count;
	int64_t last;
	uint32_t hash;
} ls_ent_t;

typedef struct {
	ls_ent_t *slots;
	size_t cap, n;
	bool has_empty;
} ls_map_t;

static uint32_t ls_hash(const char *s) {
	uint32_t h = 2166136261u;
	for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
		h ^= *p;
		h *= 16777619u;
	}
	return h ? h : 1u;
}

static void ls_map_free(ls_map_t *m) {
	for (size_t i = 0; i < m->cap; i++) {
		free(m->slots[i].key);
		free(m->slots[i].title);
		free(m->slots[i].artist);
		free(m->slots[i].album_id);
	}
	free(m->slots);
	*m = (ls_map_t){0};
}

static bool ls_map_grow(ls_map_t *m) {
	size_t ncap = m->cap ? m->cap * 2 : 64;
	ls_ent_t *ns = calloc(ncap, sizeof *ns);
	if (!ns)
		return false;
	for (size_t i = 0; i < m->cap; i++) {
		if (!m->slots[i].key)
			continue;
		size_t mask = ncap - 1, pos = m->slots[i].hash & mask;
		while (ns[pos].key)
			pos = (pos + 1) & mask;
		ns[pos] = m->slots[i];
	}
	free(m->slots);
	m->slots = ns;
	m->cap = ncap;
	return true;
}

static bool ls_map_add(ls_map_t *m, const char *key, const char *title, const char *artist, const char *album_id,
					   int64_t at) {
	if (!key[0])
		m->has_empty = true;
	if (m->n * 2 >= m->cap && !ls_map_grow(m))
		return false;
	uint32_t h = ls_hash(key);
	size_t mask = m->cap - 1, pos = h & mask;
	while (m->slots[pos].key) {
		if (m->slots[pos].hash == h && strcmp(m->slots[pos].key, key) == 0) {
			ls_ent_t *e = &m->slots[pos];
			e->count++;
			if (at > e->last) {
				e->last = at;
				if (title && strcmp(e->title, title) != 0) {
					char *nt = strdup(title);
					if (!nt)
						return false;
					free(e->title);
					e->title = nt;
				}
				if (artist && strcmp(e->artist, artist) != 0) {
					char *na = strdup(artist);
					if (!na)
						return false;
					free(e->artist);
					e->artist = na;
				}
				if (album_id && strcmp(e->album_id, album_id) != 0) {
					char *ni = strdup(album_id);
					if (!ni)
						return false;
					free(e->album_id);
					e->album_id = ni;
				}
			}
			return true;
		}
		pos = (pos + 1) & mask;
	}
	char *k = strdup(key);
	char *t = title ? strdup(title) : NULL;
	char *a = artist ? strdup(artist) : NULL;
	char *i = album_id ? strdup(album_id) : NULL;
	if (!k || (title && !t) || (artist && !a) || (album_id && !i)) {
		free(k);
		free(t);
		free(a);
		free(i);
		return false;
	}
	m->slots[pos] = (ls_ent_t){.key = k, .title = t, .artist = a, .album_id = i, .count = 1, .last = at, .hash = h};
	m->n++;
	return true;
}

static bool ls_map_best(const ls_map_t *m, ud_top_t kind, ud_top_row_t *out) {
	const ls_ent_t *best = NULL;
	for (size_t i = 0; i < m->cap; i++) {
		const ls_ent_t *e = &m->slots[i];
		if (!e->key)
			continue;
		const char *et = e->title ? e->title : e->key;
		const char *bt = best ? (best->title ? best->title : best->key) : "";
		if (!best || e->count > best->count ||
			(e->count == best->count && (e->last > best->last || (e->last == best->last && strcmp(et, bt) < 0))))
			best = e;
	}
	if (!best)
		return false;
	memset(out, 0, sizeof *out);
	const char *t = best->title ? best->title : best->key;
	snprintf(out->title, sizeof out->title, "%s", t);
	if (kind != UD_TOP_ARTISTS && best->artist)
		snprintf(out->artist, sizeof out->artist, "%s", best->artist);
	if (kind == UD_TOP_SONGS) {
		snprintf(out->path, sizeof out->path, "%s", best->key);
		if (best->album_id)
			snprintf(out->album_identity, sizeof out->album_identity, "%s", best->album_id);
	} else if (kind == UD_TOP_ALBUMS) {
		snprintf(out->album_identity, sizeof out->album_identity, "%s", best->key);
	}
	out->plays = best->count;
	out->last = best->last;
	return true;
}

static bool listen_days_range(userdata_t *ud, const char *from, const char *to, ud_listen_stats_t *out) {
	sqlite3_stmt *s = ud->q[Q_LISTEN_RANGE];
	sqlite3_bind_text(s, 1, from, -1, SQLITE_STATIC);
	sqlite3_bind_text(s, 2, to, -1, SQLITE_STATIC);
	char day[11] = "";
	uint64_t total = 0;
	int rc;
	while ((rc = sqlite3_step(s)) == SQLITE_ROW) {
		int kind = sqlite3_column_int(s, 1);
		if (kind < LISTEN_MUSIC || kind > LISTEN_PODCAST) continue;
		if (strcmp(day, (const char *)sqlite3_column_text(s, 0))) {
			col_utf8(s, 0, day, sizeof day);
			out->days++;
			total = 0;
		}
		uint64_t ms = (uint64_t)sqlite3_column_int64(s, 2);
		out->ms[kind] += ms;
		total += ms;
		if (total > out->best_ms) {
			out->best_ms = total;
			memcpy(out->best_day, day, sizeof day);
		}
	}
	done(s);
	return rc == SQLITE_DONE;
}

bool userdata_listen_stats(userdata_t *ud, const char *from, const char *to, ud_listen_stats_t *out) {
	if (!out) return false;
	*out = (ud_listen_stats_t){0};
	if (!ud || !from || !to) return false;
	if (!listen_days_range(ud, from, to, out)) return false;
	sqlite3_stmt *s = prep(ud, "SELECT count(*), count(DISTINCT path), count(DISTINCT nullif(album_identity,'')),"
							   " count(DISTINCT nullif(artist,'')) FROM play_log" RECAP_RANGE);
	if (!s) return false;
	sqlite3_bind_text(s, 1, from, -1, SQLITE_STATIC);
	sqlite3_bind_text(s, 2, to, -1, SQLITE_STATIC);
	int rc = sqlite3_step(s);
	if (rc == SQLITE_ROW) {
		out->plays = (unsigned)sqlite3_column_int64(s, 0);
		out->tracks = (unsigned)sqlite3_column_int64(s, 1);
		out->albums = (unsigned)sqlite3_column_int64(s, 2);
		out->artists = (unsigned)sqlite3_column_int64(s, 3);
	}
	sqlite3_finalize(s);
	return rc == SQLITE_ROW;
}

bool userdata_listen_summary(userdata_t *ud, const char *from, const char *to, ud_listen_stats_t *out,
							 ud_top_row_t top[3], bool top_ok[3]) {
	if (top_ok)
		top_ok[0] = top_ok[1] = top_ok[2] = false;
	if (!out)
		return false;
	*out = (ud_listen_stats_t){0};
	if (!ud || !from || !to)
		return false;
	if (!listen_days_range(ud, from, to, out))
		return false;

	sqlite3_stmt *s = ud->q[Q_PLAY_LOG_RANGE];
	sqlite3_bind_text(s, 1, from, -1, SQLITE_STATIC);
	sqlite3_bind_text(s, 2, to, -1, SQLITE_STATIC);
	ls_map_t songs = {0}, albums = {0}, artists = {0};
	bool mem_ok = true;
	int rc;
	while ((rc = sqlite3_step(s)) == SQLITE_ROW) {
		out->plays++;
		if (!mem_ok)
			continue;
		const char *path = (const char *)sqlite3_column_text(s, 0);
		const char *title = (const char *)sqlite3_column_text(s, 1);
		const char *artist = (const char *)sqlite3_column_text(s, 2);
		const char *album = (const char *)sqlite3_column_text(s, 3);
		const char *album_id = (const char *)sqlite3_column_text(s, 4);
		int64_t at = sqlite3_column_int64(s, 5);
		path = path ? path : "";
		title = title ? title : "";
		artist = artist ? artist : "";
		album = album ? album : "";
		album_id = album_id ? album_id : "";
		if (!ls_map_add(&songs, path, title, artist, album_id, at) ||
			!ls_map_add(&albums, album_id, album, artist, NULL, at) ||
			!ls_map_add(&artists, artist, NULL, NULL, NULL, at))
			mem_ok = false;
	}
	done(s);
	if (rc != SQLITE_DONE) {
		ls_map_free(&songs);
		ls_map_free(&albums);
		ls_map_free(&artists);
		return false;
	}
	if (!mem_ok) {
		ls_map_free(&songs);
		ls_map_free(&albums);
		ls_map_free(&artists);
		if (!userdata_listen_stats(ud, from, to, out))
			return false;
		if (out->plays && top && top_ok) {
			for (int i = UD_TOP_SONGS; i <= UD_TOP_ARTISTS; i++)
				top_ok[i] = userdata_recap_top(ud, (ud_top_t)i, from, to, &top[i], 1) > 0;
		}
		return true;
	}
	out->tracks = (unsigned)songs.n;
	out->albums = (unsigned)(albums.n - (albums.has_empty ? 1 : 0));
	out->artists = (unsigned)(artists.n - (artists.has_empty ? 1 : 0));
	if (out->plays && top && top_ok) {
		top_ok[UD_TOP_SONGS] = ls_map_best(&songs, UD_TOP_SONGS, &top[UD_TOP_SONGS]);
		top_ok[UD_TOP_ALBUMS] = ls_map_best(&albums, UD_TOP_ALBUMS, &top[UD_TOP_ALBUMS]);
		top_ok[UD_TOP_ARTISTS] = ls_map_best(&artists, UD_TOP_ARTISTS, &top[UD_TOP_ARTISTS]);
	}
	ls_map_free(&songs);
	ls_map_free(&albums);
	ls_map_free(&artists);
	return true;
}

/* Columns: title, artist, album_identity, path, plays, last. The bare columns come from the row with max(at). */
static const char *const recap_top_sql[] = {
	[UD_TOP_SONGS] = "SELECT title, artist, album_identity, path, count(*) AS n, max(at) AS l FROM play_log" RECAP_RANGE
					 " GROUP BY path ORDER BY n DESC, l DESC, title LIMIT ?3",
	[UD_TOP_ALBUMS] = "SELECT album, artist, album_identity, '', count(*) AS n, max(at) AS l FROM play_log" RECAP_RANGE
					  " GROUP BY album_identity ORDER BY n DESC, l DESC, album LIMIT ?3",
	/* Top artists by play count then latest play; each winning artist's top album_identity is resolved below,
	 * avoiding three window-function temp B-tree sorts over every (artist, album) pair. */
	[UD_TOP_ARTISTS] = "SELECT artist, '', '', '', count(*) AS tn, max(at) AS tl FROM play_log" RECAP_RANGE
					   " GROUP BY artist ORDER BY tn DESC, tl DESC, artist LIMIT ?3",
};

size_t userdata_recap_top(userdata_t *ud, ud_top_t what, const char *from, const char *to, ud_top_row_t *out,
						  size_t cap) {
	if (!ud || !from || !to || !out || !cap || (unsigned)what > UD_TOP_ARTISTS)
		return 0;
	sqlite3_stmt *s = prep(ud, recap_top_sql[what]);
	if (!s)
		return 0;
	sqlite3_bind_text(s, 1, from, -1, SQLITE_STATIC);
	sqlite3_bind_text(s, 2, to, -1, SQLITE_STATIC);
	sqlite3_bind_int64(s, 3, cap > INT32_MAX ? INT32_MAX : (sqlite3_int64)cap);
	size_t n = 0;
	int rc;
	while (n < cap && (rc = sqlite3_step(s)) == SQLITE_ROW) {
		ud_top_row_t *r = &out[n++];
		col_utf8(s, 0, r->title, sizeof r->title);
		col_utf8(s, 1, r->artist, sizeof r->artist);
		col_key(s, 2, r->album_identity, sizeof r->album_identity);
		col_key(s, 3, r->path, sizeof r->path);
		r->plays = (unsigned)sqlite3_column_int64(s, 4);
		r->last = sqlite3_column_int64(s, 5);
	}
	if (n < cap && sqlite3_errcode(ud->db) != SQLITE_OK && sqlite3_errcode(ud->db) != SQLITE_DONE &&
		sqlite3_errcode(ud->db) != SQLITE_ROW)
		log_db(ud->db, "recap top");
	sqlite3_finalize(s);
	if (what == UD_TOP_ARTISTS && n > 0) {
		sqlite3_stmt *a = prep(ud, "SELECT album_identity FROM play_log" RECAP_RANGE
								   " AND artist = ?3 GROUP BY album_identity ORDER BY count(*) DESC, max(at) DESC LIMIT 1");
		if (a) {
			for (size_t i = 0; i < n; i++) {
				sqlite3_bind_text(a, 1, from, -1, SQLITE_STATIC);
				sqlite3_bind_text(a, 2, to, -1, SQLITE_STATIC);
				sqlite3_bind_text(a, 3, out[i].title, -1, SQLITE_STATIC);
				if (sqlite3_step(a) == SQLITE_ROW)
					col_key(a, 0, out[i].album_identity, sizeof out[i].album_identity);
				done(a);
			}
			sqlite3_finalize(a);
		}
	}
	return n;
}

size_t userdata_recap_songs_of(userdata_t *ud, const char *from, const char *to, const char *artist,
							   const char *album_identity, ud_top_row_t *out, size_t cap) {
	if (!ud || !from || !to || !out || !cap || (!artist == !album_identity))
		return 0;
	sqlite3_stmt *s = prep(ud, artist ? "SELECT title, artist, album_identity, path, count(*) AS n, max(at) AS l"
										" FROM play_log" RECAP_RANGE " AND artist = ?4"
										" GROUP BY path ORDER BY n DESC, l DESC, title LIMIT ?3"
									  : "SELECT title, artist, album_identity, path, count(*) AS n, max(at) AS l"
										" FROM play_log" RECAP_RANGE " AND album_identity = ?4"
										" GROUP BY path ORDER BY n DESC, l DESC, title LIMIT ?3");
	if (!s)
		return 0;
	sqlite3_bind_text(s, 1, from, -1, SQLITE_STATIC);
	sqlite3_bind_text(s, 2, to, -1, SQLITE_STATIC);
	sqlite3_bind_int64(s, 3, cap > INT32_MAX ? INT32_MAX : (sqlite3_int64)cap);
	sqlite3_bind_text(s, 4, artist ? artist : album_identity, -1, SQLITE_STATIC);
	size_t n = 0;
	int rc = SQLITE_DONE;
	while (n < cap && (rc = sqlite3_step(s)) == SQLITE_ROW) {
		ud_top_row_t *r = &out[n++];
		col_utf8(s, 0, r->title, sizeof r->title);
		col_utf8(s, 1, r->artist, sizeof r->artist);
		col_key(s, 2, r->album_identity, sizeof r->album_identity);
		col_key(s, 3, r->path, sizeof r->path);
		r->plays = (unsigned)sqlite3_column_int64(s, 4);
		r->last = sqlite3_column_int64(s, 5);
	}
	if (rc != SQLITE_ROW && rc != SQLITE_DONE)
		log_db(ud->db, "recap songs of");
	sqlite3_finalize(s);
	return n;
}

/* The first row of a query for from and to: ?1, ?2; 0 when there is none. */
static bool recap_row(userdata_t *ud, const char *sql, const char *from, const char *to, char *key, size_t kcap,
					  uint64_t *ms) {
	sqlite3_stmt *s = prep(ud, sql);
	if (!s)
		return false;
	sqlite3_bind_text(s, 1, from, -1, SQLITE_STATIC);
	sqlite3_bind_text(s, 2, to, -1, SQLITE_STATIC);
	int rc = sqlite3_step(s);
	if (rc == SQLITE_ROW) {
		col_utf8(s, 0, key, kcap);
		*ms = col_u64(s, 1);
	} else if (rc != SQLITE_DONE) {
		log_db(ud->db, "recap totals");
	}
	sqlite3_finalize(s);
	return rc == SQLITE_ROW || rc == SQLITE_DONE;
}

bool userdata_recap_totals(userdata_t *ud, const char *from, const char *to, ud_recap_totals_t *out) {
	if (!out)
		return false;
	memset(out, 0, sizeof *out);
	if (!ud || !from || !to)
		return false;
	sqlite3_stmt *s = prep(ud, "SELECT count(*) FROM play_log" RECAP_RANGE);
	if (!s)
		return false;
	sqlite3_bind_text(s, 1, from, -1, SQLITE_STATIC);
	sqlite3_bind_text(s, 2, to, -1, SQLITE_STATIC);
	int rc = sqlite3_step(s);
	if (rc == SQLITE_ROW)
		out->plays = (unsigned)sqlite3_column_int64(s, 0);
	else
		log_db(ud->db, "recap plays");
	sqlite3_finalize(s);
	if (rc != SQLITE_ROW)
		return false;
	char unused[1];
	if (!recap_row(ud, "SELECT '', coalesce(sum(ms), 0) FROM listening" RECAP_RANGE " AND kind = 0", from, to, unused,
				   sizeof unused, &out->music_ms))
		return false;
	if (!recap_row(ud, "SELECT day, ms FROM listening" RECAP_RANGE " AND kind = 0 AND ms > 0 ORDER BY ms DESC, day LIMIT 1",
				   from, to, out->best_day, sizeof out->best_day, &out->best_day_ms))
		return false;
	if (!recap_row(ud,
				   "SELECT substr(day, 1, 7) AS m, sum(ms) AS t FROM listening" RECAP_RANGE
				   " AND kind = 0 AND ms > 0 GROUP BY m ORDER BY t DESC, m LIMIT 1",
				   from, to, out->best_month, sizeof out->best_month, &out->best_month_ms))
		return false;
	return true;
}

size_t userdata_recap_months(userdata_t *ud, char (*out)[8], size_t cap) {
	if (!ud || !out || !cap)
		return 0;
	/* One index seek a month (the newest day before the month found last), not a pass over every logged play: a
	 * DISTINCT over a year of 10,000 plays was ~30 ms on the R1 at every show of the Recap page. */
	sqlite3_stmt *s = prep(ud, "SELECT max(day) FROM play_log WHERE day < ?1"); /* bare max(): SQLite's one-seek form */
	if (!s)
		return 0;
	char before[11] = "9999";
	size_t n = 0;
	while (n < cap) {
		sqlite3_bind_text(s, 1, before, -1, SQLITE_TRANSIENT);
		if (sqlite3_step(s) != SQLITE_ROW || sqlite3_column_type(s, 0) == SQLITE_NULL)
			break;
		char day[11];
		col_utf8(s, 0, day, sizeof day);
		if (strlen(day) != 10)
			break;
		memcpy(out[n], day, 7);
		out[n][7] = 0;
		snprintf(before, sizeof before, "%s-01", out[n]);
		n++;
		sqlite3_reset(s);
	}
	sqlite3_finalize(s);
	return n;
}

/* The stored row for from and to into out; false when there is none (or on an error, logged). */
static bool summary_read(userdata_t *ud, const char *from, const char *to, ud_recap_summary_t *out) {
	sqlite3_stmt *s = prep(ud, "SELECT plays, music_ms, artist, album1, album2, album3, album4 FROM recap_summary"
							   " WHERE from_day = ?1 AND to_day = ?2");
	if (!s)
		return false;
	sqlite3_bind_text(s, 1, from, -1, SQLITE_STATIC);
	sqlite3_bind_text(s, 2, to, -1, SQLITE_STATIC);
	int rc = sqlite3_step(s);
	if (rc == SQLITE_ROW) {
		out->plays = (unsigned)sqlite3_column_int64(s, 0);
		out->music_ms = col_u64(s, 1);
		col_utf8(s, 2, out->artist, sizeof out->artist);
		for (int i = 0; i < 4; i++) {
			col_key(s, 3 + i, out->albums[i], sizeof out->albums[i]);
			if (out->albums[i][0])
				out->nalbums = (size_t)i + 1;
		}
	} else if (rc != SQLITE_DONE) {
		log_db(ud->db, "recap summary read");
	}
	sqlite3_finalize(s);
	return rc == SQLITE_ROW;
}

static void summary_store(userdata_t *ud, const char *from, const char *to, const ud_recap_summary_t *r) {
	sqlite3_stmt *s = prep(ud, "INSERT OR REPLACE INTO recap_summary(from_day, to_day, plays, music_ms, artist, album1,"
							   " album2, album3, album4) VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9)");
	if (!s)
		return;
	sqlite3_bind_text(s, 1, from, -1, SQLITE_STATIC);
	sqlite3_bind_text(s, 2, to, -1, SQLITE_STATIC);
	sqlite3_bind_int64(s, 3, r->plays);
	bind_u64(s, 4, r->music_ms);
	sqlite3_bind_text(s, 5, r->artist, -1, SQLITE_STATIC);
	for (int i = 0; i < 4; i++)
		sqlite3_bind_text(s, 6 + i, r->albums[i], -1, SQLITE_STATIC);
	if (sqlite3_step(s) != SQLITE_DONE)
		log_db(ud->db, "recap summary store");
	sqlite3_finalize(s);
}

bool userdata_recap_summary(userdata_t *ud, const char *from, const char *to, ud_recap_summary_t *out) {
	if (!out)
		return false;
	memset(out, 0, sizeof *out);
	if (!ud || !from || !to)
		return false;
	if (summary_read(ud, from, to, out))
		return true;
	memset(out, 0, sizeof *out);
	ud_recap_totals_t t;
	if (!userdata_recap_totals(ud, from, to, &t))
		return false;
	out->plays = t.plays;
	out->music_ms = t.music_ms;
	static ud_top_row_t rows[4]; /* static: ~5 KB; the callers are one thread */
	if (userdata_recap_top(ud, UD_TOP_ARTISTS, from, to, rows, 1) > 0)
		snprintf(out->artist, sizeof out->artist, "%s", rows[0].title);
	size_t na = userdata_recap_top(ud, UD_TOP_ALBUMS, from, to, rows, 4);
	for (size_t i = 0; i < na; i++) {
		memcpy(out->albums[i], rows[i].album_identity, sizeof out->albums[i]);
		if (out->albums[i][0])
			out->nalbums = i + 1;
	}
	/* recap_top cannot tell an error from no rows: plays with no artist or no album is not kept, so a failed
	 * query is never stored for good (an untagged period is only worked out again) */
	if (!out->plays || (out->artist[0] && out->nalbums))
		summary_store(ud, from, to, out);
	return true;
}

/* A play_log row of the first column set of recap_top_sql[UD_TOP_SONGS] (title, artist, album_identity, path, n, at). */
static void top_row_read(sqlite3_stmt *s, ud_top_row_t *r) {
	col_utf8(s, 0, r->title, sizeof r->title);
	col_utf8(s, 1, r->artist, sizeof r->artist);
	col_key(s, 2, r->album_identity, sizeof r->album_identity);
	col_key(s, 3, r->path, sizeof r->path);
	r->plays = (unsigned)sqlite3_column_int64(s, 4);
	r->last = sqlite3_column_int64(s, 5);
}

/* The play at the top of play_log's range in the order (ORDER BY ... LIMIT 1) into r (plays 1); plays 0 when none. */
static bool year_edge(userdata_t *ud, const char *order, const char *from, const char *to, ud_top_row_t *r) {
	char sql[256];
	snprintf(sql, sizeof sql,
			 "SELECT title, artist, album_identity, path, 1, at FROM play_log" RECAP_RANGE " ORDER BY %s LIMIT 1", order);
	sqlite3_stmt *s = prep(ud, sql);
	if (!s)
		return false;
	sqlite3_bind_text(s, 1, from, -1, SQLITE_STATIC);
	sqlite3_bind_text(s, 2, to, -1, SQLITE_STATIC);
	int rc = sqlite3_step(s);
	if (rc == SQLITE_ROW)
		top_row_read(s, r);
	else if (rc != SQLITE_DONE)
		log_db(ud->db, "recap year edge");
	sqlite3_finalize(s);
	return rc == SQLITE_ROW || rc == SQLITE_DONE;
}

bool userdata_recap_year(userdata_t *ud, const char *from, const char *to, ud_recap_year_t *out) {
	if (!out)
		return false;
	memset(out, 0, sizeof *out);
	if (!ud || !from || !to)
		return false;
	sqlite3_stmt *s = prep(ud, "SELECT substr(day, 6, 2), sum(ms) FROM listening" RECAP_RANGE " AND kind = 0 GROUP BY 1");
	if (!s)
		return false;
	sqlite3_bind_text(s, 1, from, -1, SQLITE_STATIC);
	sqlite3_bind_text(s, 2, to, -1, SQLITE_STATIC);
	int rc;
	while ((rc = sqlite3_step(s)) == SQLITE_ROW) {
		int m = sqlite3_column_int(s, 0);
		if (m >= 1 && m <= 12)
			out->month_ms[m - 1] = col_u64(s, 1);
	}
	if (rc != SQLITE_DONE)
		log_db(ud->db, "recap year months");
	sqlite3_finalize(s);
	if (rc != SQLITE_DONE)
		return false;

	/* Columns as recap_top_sql[UD_TOP_SONGS], then the month. */
	s = prep(ud, "WITH g AS (SELECT substr(day, 6, 2) AS m, title, artist, album_identity, path, count(*) AS n,"
				 " max(at) AS l FROM play_log" RECAP_RANGE " GROUP BY m, path),"
				 " r AS (SELECT *, row_number() OVER (PARTITION BY m ORDER BY n DESC, l DESC, title) AS k FROM g)"
				 " SELECT title, artist, album_identity, path, n, l, m FROM r WHERE k = 1");
	if (!s)
		return false;
	sqlite3_bind_text(s, 1, from, -1, SQLITE_STATIC);
	sqlite3_bind_text(s, 2, to, -1, SQLITE_STATIC);
	while ((rc = sqlite3_step(s)) == SQLITE_ROW) {
		int m = sqlite3_column_int(s, 6);
		if (m >= 1 && m <= 12)
			top_row_read(s, &out->month_top[m - 1]);
	}
	if (rc != SQLITE_DONE)
		log_db(ud->db, "recap year tops");
	sqlite3_finalize(s);
	if (rc != SQLITE_DONE)
		return false;

	/* Each month's #1 album, in recap_top_sql[UD_TOP_ALBUMS]'s order (album: the bare column of the max(at) row). */
	s = prep(ud, "WITH g AS (SELECT substr(day, 6, 2) AS m, album, album_identity, count(*) AS n, max(at) AS l"
				 " FROM play_log" RECAP_RANGE " GROUP BY m, album_identity),"
				 " r AS (SELECT *, row_number() OVER (PARTITION BY m ORDER BY n DESC, l DESC, album) AS k FROM g)"
				 " SELECT m, album_identity FROM r WHERE k = 1");
	if (!s)
		return false;
	sqlite3_bind_text(s, 1, from, -1, SQLITE_STATIC);
	sqlite3_bind_text(s, 2, to, -1, SQLITE_STATIC);
	while ((rc = sqlite3_step(s)) == SQLITE_ROW) {
		int m = sqlite3_column_int(s, 0);
		if (m >= 1 && m <= 12)
			col_key(s, 1, out->month_album[m - 1], sizeof out->month_album[m - 1]);
	}
	if (rc != SQLITE_DONE)
		log_db(ud->db, "recap year albums");
	sqlite3_finalize(s);
	if (rc != SQLITE_DONE)
		return false;

	s = prep(ud, "SELECT count(DISTINCT artist), count(DISTINCT album_identity), count(DISTINCT path),"
				 " count(DISTINCT day) FROM play_log" RECAP_RANGE);
	if (!s)
		return false;
	sqlite3_bind_text(s, 1, from, -1, SQLITE_STATIC);
	sqlite3_bind_text(s, 2, to, -1, SQLITE_STATIC);
	rc = sqlite3_step(s);
	if (rc == SQLITE_ROW) {
		out->artists = (unsigned)sqlite3_column_int64(s, 0);
		out->albums = (unsigned)sqlite3_column_int64(s, 1);
		out->songs = (unsigned)sqlite3_column_int64(s, 2);
		out->days = (unsigned)sqlite3_column_int64(s, 3);
	} else {
		log_db(ud->db, "recap year counts");
	}
	sqlite3_finalize(s);
	return rc == SQLITE_ROW && year_edge(ud, "at, id", from, to, &out->first) &&
		   year_edge(ud, "at DESC, id DESC", from, to, &out->last);
}

size_t userdata_recap_days(userdata_t *ud, const char *from, const char *to, char (*out)[11], size_t cap) {
	if (!ud || !from || !to || !out || !cap)
		return 0;
	sqlite3_stmt *s = prep(ud, "SELECT DISTINCT day FROM play_log" RECAP_RANGE " ORDER BY day LIMIT ?3");
	if (!s)
		return 0;
	sqlite3_bind_text(s, 1, from, -1, SQLITE_STATIC);
	sqlite3_bind_text(s, 2, to, -1, SQLITE_STATIC);
	sqlite3_bind_int64(s, 3, cap > INT32_MAX ? INT32_MAX : (sqlite3_int64)cap);
	size_t n = 0;
	int rc;
	while (n < cap && (rc = sqlite3_step(s)) == SQLITE_ROW)
		col_utf8(s, 0, out[n++], 11);
	if (n < cap && sqlite3_errcode(ud->db) != SQLITE_OK && sqlite3_errcode(ud->db) != SQLITE_DONE &&
		sqlite3_errcode(ud->db) != SQLITE_ROW)
		log_db(ud->db, "recap days");
	sqlite3_finalize(s);
	return n;
}

#define RECAP_COVERS 12

size_t userdata_recap_covers(userdata_t *ud, const char *from, const char *to, char (*out)[512], size_t cap) {
	if (!ud || !from || !to || !out || !cap)
		return 0;
	if (cap > RECAP_COVERS)
		cap = RECAP_COVERS;
	sqlite3_stmt *s = prep(ud, "SELECT album_identity FROM recap_covers WHERE from_day = ?1 AND to_day = ?2"
							   " ORDER BY rank LIMIT ?3");
	if (!s)
		return 0;
	sqlite3_bind_text(s, 1, from, -1, SQLITE_STATIC);
	sqlite3_bind_text(s, 2, to, -1, SQLITE_STATIC);
	sqlite3_bind_int64(s, 3, (sqlite3_int64)cap);
	size_t n = 0;
	int rc;
	while (n < cap && (rc = sqlite3_step(s)) == SQLITE_ROW)
		col_key(s, 0, out[n++], 512);
	if (n < cap && sqlite3_errcode(ud->db) != SQLITE_OK && sqlite3_errcode(ud->db) != SQLITE_DONE &&
		sqlite3_errcode(ud->db) != SQLITE_ROW)
		log_db(ud->db, "recap covers read");
	sqlite3_finalize(s);
	if (n)
		return n;
	/* None stored (a summary from before this table, or not yet worked out): work them out and keep them. */
	static ud_top_row_t rows[RECAP_COVERS]; /* static: ~11 KB; the callers are one thread */
	size_t na = userdata_recap_top(ud, UD_TOP_ALBUMS, from, to, rows, RECAP_COVERS);
	if (!na)
		return 0;
	s = prep(ud, "INSERT OR REPLACE INTO recap_covers(from_day, to_day, rank, album_identity) VALUES(?1, ?2, ?3, ?4)");
	if (s && sqlite3_exec(ud->db, "BEGIN", NULL, NULL, NULL) == SQLITE_OK) {
		bool ok = true;
		for (size_t i = 0; i < na && ok; i++) {
			sqlite3_reset(s);
			sqlite3_bind_text(s, 1, from, -1, SQLITE_STATIC);
			sqlite3_bind_text(s, 2, to, -1, SQLITE_STATIC);
			sqlite3_bind_int64(s, 3, (sqlite3_int64)i + 1);
			sqlite3_bind_text(s, 4, rows[i].album_identity, -1, SQLITE_STATIC);
			ok = sqlite3_step(s) == SQLITE_DONE;
		}
		if (ok && sqlite3_exec(ud->db, "COMMIT", NULL, NULL, NULL) == SQLITE_OK) {
			/* stored */
		} else {
			log_db(ud->db, "recap covers store");
			sqlite3_exec(ud->db, "ROLLBACK", NULL, NULL, NULL);
		}
	}
	if (s)
		sqlite3_finalize(s);
	if (na > cap)
		na = cap;
	for (size_t i = 0; i < na; i++)
		memcpy(out[i], rows[i].album_identity, 512);
	return na;
}
