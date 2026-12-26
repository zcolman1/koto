#include "src/library/library.h"
#include "src/library/userdata.h"
#include "test.h"
#include "third_party/sqlite/sqlite3.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* user.db under a fresh temporary directory: dir is what userdata_open
 * gets, db the file it makes there. */
typedef struct {
	char tmp[64], dir[96], db[128];
} ud_env_t;

static void ud_env_init(ud_env_t *e) {
	strcpy(e->tmp, "/tmp/r1udXXXXXX");
	CHECK(mkdtemp(e->tmp) != NULL);
	snprintf(e->dir, sizeof e->dir, "%s/.r1player", e->tmp);
	snprintf(e->db, sizeof e->db, "%s/user.db", e->dir);
}

static void ud_env_free(ud_env_t *e) {
	char cmd[128];
	snprintf(cmd, sizeof cmd, "rm -rf '%s'", e->tmp);
	CHECK(system(cmd) == 0);
}

static userdata_t *ud_open(const ud_env_t *e, bool *renamed) {
	bool r = true;
	userdata_t *ud = userdata_open(e->dir, &r);
	CHECK(ud != NULL);
	if (renamed)
		*renamed = r;
	return ud;
}

/* "<db><suffix>". */
static void sibling(const ud_env_t *e, const char *suffix, char *out, size_t cap) {
	snprintf(out, cap, "%s%s", e->db, suffix);
}

static bool exists(const char *path) {
	struct stat st;
	return lstat(path, &st) == 0;
}

/* The whole file, malloc'd (NULL when it cannot be read). */
static unsigned char *slurp(const char *path, size_t *len) {
	*len = 0;
	FILE *f = fopen(path, "rb");
	if (!f)
		return NULL;
	unsigned char *buf = NULL;
	size_t cap = 0;
	for (;;) {
		if (*len == cap) {
			unsigned char *nb = realloc(buf, cap ? cap * 2 : 4096);
			if (!nb)
				break;
			buf = nb;
			cap = cap ? cap * 2 : 4096;
		}
		size_t got = fread(buf + *len, 1, cap - *len, f);
		*len += got;
		if (got == 0)
			break;
	}
	fclose(f);
	return buf;
}

static void write_file(const char *path, const unsigned char *data, size_t len) {
	FILE *f = fopen(path, "wb");
	CHECK(f != NULL);
	if (f) {
		CHECK(fwrite(data, 1, len, f) == len);
		fclose(f);
	}
}

static bool file_is(const char *path, const unsigned char *data, size_t len) {
	size_t n;
	unsigned char *got = slurp(path, &n);
	bool same = got && n == len && memcmp(got, data, len) == 0;
	free(got);
	return same;
}

/* The single integer sql gives on the database at path, or -1. */
static int64_t ud_db_int(const char *path, const char *sql) {
	sqlite3 *db = NULL;
	sqlite3_stmt *s = NULL;
	int64_t v = -1;
	if (sqlite3_open_v2(path, &db, SQLITE_OPEN_READONLY, NULL) == SQLITE_OK &&
		sqlite3_prepare_v2(db, sql, -1, &s, NULL) == SQLITE_OK && sqlite3_step(s) == SQLITE_ROW)
		v = sqlite3_column_int64(s, 0);
	else
		fprintf(stderr, "%s: %s\n", sql, sqlite3_errmsg(db));
	sqlite3_finalize(s);
	sqlite3_close(db);
	return v;
}

/* True when the favourites list is exactly want[0..n). */
static bool favourites_are(userdata_t *ud, const char *const *want, size_t n) {
	char **rels = NULL;
	size_t got = userdata_favourites(ud, &rels);
	bool same = got == n;
	for (size_t i = 0; same && i < n; i++)
		same = strcmp(rels[i], want[i]) == 0;
	if (!same)
		for (size_t i = 0; i < got; i++)
			fprintf(stderr, "favourite %zu: %s\n", i, rels[i]);
	CHECK(n > 0 || rels == NULL);
	userdata_free_list(rels, got);
	return same;
}

static void test_userdata_favourites(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	if (ud) {
		CHECK(favourites_are(ud, NULL, 0));
		CHECK(!userdata_is_favourite(ud, "A/a.flac"));
		CHECK(userdata_set_favourite(ud, "A/a.flac", true, 1000));
		CHECK(userdata_set_favourite(ud, "B/b.flac", true, 2000));
		CHECK(userdata_set_favourite(ud, "C/c.flac", true, 3000));
		CHECK(userdata_is_favourite(ud, "A/a.flac") && userdata_is_favourite(ud, "B/b.flac"));
		CHECK(favourites_are(ud, (const char *const[]){"C/c.flac", "B/b.flac", "A/a.flac"}, 3));

		CHECK(userdata_set_favourite(ud, "B/b.flac", false, 4000));
		CHECK(!userdata_is_favourite(ud, "B/b.flac"));
		CHECK(favourites_are(ud, (const char *const[]){"C/c.flac", "A/a.flac"}, 2));
		/* Unsetting one that is not set is no error. */
		CHECK(userdata_set_favourite(ud, "B/b.flac", false, 4000));

		/* Set again: one row, moved to the front. */
		CHECK(userdata_set_favourite(ud, "A/a.flac", true, 5000));
		CHECK(favourites_are(ud, (const char *const[]){"A/a.flac", "C/c.flac"}, 2));
		CHECK(ud_db_int(e.db, "SELECT count(*) FROM favourites WHERE path = 'A/a.flac'") == 1);
		CHECK(ud_db_int(e.db, "SELECT added FROM favourites WHERE path = 'A/a.flac'") == 5000);

		/* The clock went backwards: a new favourite still comes first. */
		CHECK(userdata_set_favourite(ud, "D/d.flac", true, 10));
		CHECK(favourites_are(ud, (const char *const[]){"D/d.flac", "A/a.flac", "C/c.flac"}, 3));
		/* Bytes are kept as they are: no folding of case. */
		CHECK(!userdata_is_favourite(ud, "a/a.flac"));
		userdata_close(ud);
	}
	ud_env_free(&e);
}

/* True when the favourite albums by added, newest first, are want
 * (comma-separated). */
static bool albums_are(const ud_env_t *e, const char *want) {
	sqlite3 *db = NULL;
	sqlite3_stmt *s = NULL;
	bool same = false;
	if (sqlite3_open_v2(e->db, &db, SQLITE_OPEN_READONLY, NULL) == SQLITE_OK &&
		sqlite3_prepare_v2(db,
						   "SELECT coalesce(group_concat(identity, ','), '') FROM"
						   " (SELECT identity FROM favourite_albums ORDER BY added DESC)",
						   -1, &s, NULL) == SQLITE_OK &&
		sqlite3_step(s) == SQLITE_ROW) {
		const char *got = (const char *)sqlite3_column_text(s, 0);
		same = got && strcmp(got, want) == 0;
		if (!same)
			fprintf(stderr, "favourite albums: %s\n", got ? got : "?");
	}
	sqlite3_finalize(s);
	sqlite3_close(db);
	return same;
}

static void test_userdata_favourite_albums(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	if (ud) {
		CHECK(!userdata_is_favourite_album(ud, "a"));
		CHECK(userdata_set_favourite_album(ud, "a", true, 1000));
		CHECK(userdata_set_favourite_album(ud, "b", true, 2000));
		CHECK(userdata_set_favourite_album(ud, "c", true, 3000));
		CHECK(userdata_is_favourite_album(ud, "a") && userdata_is_favourite_album(ud, "b") &&
			  userdata_is_favourite_album(ud, "c"));
		CHECK(albums_are(&e, "c,b,a"));

		CHECK(userdata_set_favourite_album(ud, "b", false, 4000));
		CHECK(!userdata_is_favourite_album(ud, "b"));
		CHECK(albums_are(&e, "c,a"));
		/* Set again: one row, moved to the front. */
		CHECK(userdata_set_favourite_album(ud, "a", true, 5000));
		CHECK(albums_are(&e, "a,c"));
		CHECK(ud_db_int(e.db, "SELECT added FROM favourite_albums WHERE identity = 'a'") == 5000);
		CHECK(userdata_set_favourite_album(ud, "d", true, 10));
		CHECK(albums_are(&e, "d,a,c"));

		/* An album identity is not a track path: the same text does not
		 * collide. */
		CHECK(!userdata_is_favourite(ud, "a"));
		CHECK(userdata_set_favourite(ud, "c", true, 6000));
		CHECK(userdata_set_favourite(ud, "c", false, 6000));
		CHECK(userdata_is_favourite_album(ud, "c"));
		CHECK(userdata_set_favourite(ud, "a", true, 7000));
		CHECK(userdata_set_favourite_album(ud, "a", false, 7000));
		CHECK(userdata_is_favourite(ud, "a") && !userdata_is_favourite_album(ud, "a"));
		CHECK(favourites_are(ud, (const char *const[]){"a"}, 1));
		CHECK(albums_are(&e, "d,c"));
		userdata_close(ud);
	}
	ud_env_free(&e);
}

static void test_userdata_books_roundtrip(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	if (ud) {
		userdata_book_t b, got;
		char key[64];
		CHECK(!userdata_book_get(ud, "Audiobooks/A/01.mp3", &got));
		CHECK(!userdata_book_latest(ud, 0, key, sizeof key, &got));

		memset(&b, 0, sizeof b);
		strcpy(b.file, "Audiobooks/A/02.mp3");
		b.pos_ms = 4000000123ULL; /* above 32 bits */
		b.paused_at = 1700000100;
		b.played_at = 1700000000;
		CHECK(userdata_book_put(ud, "Audiobooks/A/01.mp3", &b));
		memset(&got, 0xff, sizeof got);
		CHECK(userdata_book_get(ud, "Audiobooks/A/01.mp3", &got));
		CHECK(strcmp(got.file, b.file) == 0 && got.pos_ms == b.pos_ms && got.paused_at == b.paused_at &&
			  got.played_at == b.played_at && !got.finished);

		/* A second book played later, then a third later still but finished. */
		userdata_book_t c = b;
		strcpy(c.file, "B.m4b");
		c.pos_ms = 5;
		c.played_at = 1700000500;
		CHECK(userdata_book_put(ud, "B.m4b", &c));
		userdata_book_t d = b;
		strcpy(d.file, "Audiobooks/C/09.mp3");
		d.played_at = 1700000900;
		d.finished = true;
		CHECK(userdata_book_put(ud, "Audiobooks/C/01.mp3", &d));
		CHECK(userdata_book_get(ud, "Audiobooks/C/01.mp3", &got) && got.finished &&
			  strcmp(got.file, "Audiobooks/C/09.mp3") == 0);

		memset(&got, 0, sizeof got);
		CHECK(userdata_book_latest(ud, 0, key, sizeof key, &got));
		CHECK(strcmp(key, "B.m4b") == 0 && strcmp(got.file, "B.m4b") == 0 && got.pos_ms == 5 &&
			  got.played_at == 1700000500);
		/* A key that does not fit is no answer. */
		char small[4];
		CHECK(!userdata_book_latest(ud, 0, small, sizeof small, &got));

		/* A put replaces: the first book played again comes first. */
		b.pos_ms = 77;
		b.played_at = 1700000600;
		CHECK(userdata_book_put(ud, "Audiobooks/A/01.mp3", &b));
		CHECK(userdata_book_latest(ud, 0, key, sizeof key, &got));
		CHECK(strcmp(key, "Audiobooks/A/01.mp3") == 0 && got.pos_ms == 77);
		/* Past it, the one before; the finished one is never given. */
		CHECK(userdata_book_latest(ud, 1, key, sizeof key, &got) && strcmp(key, "B.m4b") == 0);
		CHECK(!userdata_book_latest(ud, 2, key, sizeof key, &got));
		CHECK(ud_db_int(e.db, "SELECT count(*) FROM books") == 3);

		/* Every book finished: none. */
		b.finished = true;
		c.finished = true;
		CHECK(userdata_book_put(ud, "Audiobooks/A/01.mp3", &b) && userdata_book_put(ud, "B.m4b", &c));
		CHECK(!userdata_book_latest(ud, 0, key, sizeof key, &got));
		userdata_close(ud);
	}
	ud_env_free(&e);
}

/* played_at only grows, like a favourite's added: a put whose now is behind
 * the newest played_at (the R1's clock was reset) still makes its book the
 * latest. paused_at is stored as given. */
static void test_userdata_book_played_at_only_grows(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	if (ud) {
		userdata_book_t b, got;
		char key[64];
		memset(&b, 0, sizeof b);
		strcpy(b.file, "A.m4b");
		b.played_at = 1700001000;
		CHECK(userdata_book_put(ud, "A.m4b", &b));
		/* The clock went back to 2020. */
		userdata_book_t c = b;
		strcpy(c.file, "B.m4b");
		c.paused_at = 1600000000;
		c.played_at = 1600000000;
		CHECK(userdata_book_put(ud, "B.m4b", &c));
		CHECK(userdata_book_latest(ud, 0, key, sizeof key, &got));
		CHECK(strcmp(key, "B.m4b") == 0 && got.played_at == 1700001001 && got.paused_at == 1600000000);
		/* And back to A, still behind. */
		b.played_at = 1600000100;
		CHECK(userdata_book_put(ud, "A.m4b", &b));
		CHECK(userdata_book_latest(ud, 0, key, sizeof key, &got));
		CHECK(strcmp(key, "A.m4b") == 0 && got.played_at == 1700001002);
		/* A clock ahead of them all is taken as it is. */
		c.played_at = 1800000000;
		CHECK(userdata_book_put(ud, "B.m4b", &c));
		CHECK(userdata_book_latest(ud, 0, key, sizeof key, &got));
		CHECK(strcmp(key, "B.m4b") == 0 && got.played_at == 1800000000);
		userdata_close(ud);
	}
	ud_env_free(&e);
}

/* 4 KB that is not a database. */
static void garbage(unsigned char *buf, size_t n, uint32_t seed) {
	for (size_t i = 0; i < n; i++) {
		seed = seed * 1103515245u + 12345u;
		buf[i] = (unsigned char)(seed >> 16);
	}
}

/* A new user.db that works: empty, and it takes a favourite. */
static void check_fresh(const ud_env_t *e, userdata_t *ud) {
	CHECK(favourites_are(ud, NULL, 0));
	CHECK(userdata_set_favourite(ud, "x.flac", true, 1));
	CHECK(userdata_is_favourite(ud, "x.flac"));
	CHECK(ud_db_int(e->db, "PRAGMA user_version") == 2);
}

static void test_userdata_damaged_renamed(void) {
	ud_env_t e;
	ud_env_init(&e);
	CHECK(mkdir(e.dir, 0755) == 0);
	unsigned char junk[4096], junk2[4096];
	garbage(junk, sizeof junk, 12345);
	garbage(junk2, sizeof junk2, 777);
	char d1[160], d2[160], d3[160];
	sibling(&e, ".damaged-1", d1, sizeof d1);
	sibling(&e, ".damaged-2", d2, sizeof d2);
	sibling(&e, ".damaged-3", d3, sizeof d3);

	write_file(e.db, junk, sizeof junk);
	bool renamed = false;
	userdata_t *ud = ud_open(&e, &renamed);
	CHECK(renamed);
	CHECK(file_is(d1, junk, sizeof junk));
	if (ud) {
		check_fresh(&e, ud);
		userdata_close(ud);
	}
	/* A healthy one is opened, not renamed. */
	ud = ud_open(&e, &renamed);
	CHECK(!renamed && !exists(d2));
	if (ud) {
		CHECK(userdata_is_favourite(ud, "x.flac"));
		userdata_close(ud);
	}

	/* A second time: the lowest free n. */
	write_file(e.db, junk2, sizeof junk2);
	ud = ud_open(&e, &renamed);
	CHECK(renamed);
	CHECK(file_is(d1, junk, sizeof junk) && file_is(d2, junk2, sizeof junk2) && !exists(d3));
	if (ud) {
		check_fresh(&e, ud);
		userdata_close(ud);
	}

	/* A gap below the highest is taken first. */
	CHECK(unlink(d1) == 0);
	write_file(e.db, junk, sizeof junk);
	ud = ud_open(&e, &renamed);
	CHECK(renamed && file_is(d1, junk, sizeof junk) && !exists(d3));
	userdata_close(ud);
	ud_env_free(&e);
}

/* A newer file is left alone: no open, no rename, not a byte changed. */
static void test_newer_left_alone(void) {
	ud_env_t e;
	ud_env_init(&e);
	CHECK(mkdir(e.dir, 0755) == 0);
	sqlite3 *db = NULL;
	CHECK(sqlite3_open(e.db, &db) == SQLITE_OK);
	CHECK(sqlite3_exec(db, "PRAGMA journal_mode = DELETE; CREATE TABLE t(x); INSERT INTO t VALUES(7);"
						   "PRAGMA user_version = 3", NULL, NULL, NULL) == SQLITE_OK);
	sqlite3_close(db);
	size_t len;
	unsigned char *before = slurp(e.db, &len);
	CHECK(before && len > 0);

	bool renamed = true;
	userdata_t *ud = userdata_open(e.dir, &renamed);
	CHECK(ud == NULL);
	CHECK(!renamed);
	ud_open_t how = UD_OPEN_OK;
	CHECK(userdata_open_how(e.dir, &how) == NULL && how == UD_OPEN_NEWER);
	char d1[160];
	sibling(&e, ".damaged-1", d1, sizeof d1);
	CHECK(!exists(d1));
	CHECK(before && file_is(e.db, before, len));
	free(before);
	ud_env_free(&e);
}

/* A later build changed a table under version 2 (what an older build's statements need is gone): after a downgrade
 * the file is sound, so it is left alone, not set aside as damaged, and the person's rows are all still in it. */
static void test_changed_schema_left_alone(void) {
	const char *changes[] = {
		"ALTER TABLE favourites RENAME COLUMN added TO added_at",               /* a prepare fails */
		"ALTER TABLE stations RENAME TO stations_old;"                           /* an ALTER fails: a view */
		"CREATE VIEW stations AS SELECT id, uuid, name, url, codec, bitrate, country, favicon, position"
		" FROM stations_old",
	};
	for (size_t c = 0; c < sizeof changes / sizeof *changes; c++) {
		ud_env_t e;
		ud_env_init(&e);
		userdata_t *ud = ud_open(&e, NULL);
		if (ud) {
			CHECK(userdata_set_favourite(ud, "x.flac", true, 1));
			CHECK(userdata_played(ud, "x.flac", 2, NULL));
			userdata_close(ud);
		}
		sqlite3 *db = NULL;
		CHECK(sqlite3_open(e.db, &db) == SQLITE_OK);
		/* the homepage column out again, so that the open's ALTER meets the view */
		CHECK(sqlite3_exec(db, c == 1 ? "ALTER TABLE stations DROP COLUMN homepage" : "SELECT 1", NULL, NULL, NULL) ==
			  SQLITE_OK);
		CHECK(sqlite3_exec(db, changes[c], NULL, NULL, NULL) == SQLITE_OK);
		sqlite3_close(db);

		ud_open_t how = UD_OPEN_OK;
		CHECK(userdata_open_how(e.dir, &how) == NULL);
		CHECK(how == UD_OPEN_NEWER);
		bool renamed = true;
		CHECK(userdata_open(e.dir, &renamed) == NULL && !renamed);
		char d1[160];
		sibling(&e, ".damaged-1", d1, sizeof d1);
		CHECK(!exists(d1));
		CHECK(ud_db_int(e.db, "SELECT count(*) FROM favourites WHERE path = 'x.flac'") == 1);
		CHECK(ud_db_int(e.db, "SELECT count FROM plays WHERE path = 'x.flac'") == 1);
		CHECK(ud_db_int(e.db, "PRAGMA user_version") == 2);
		ud_env_free(&e);
	}
}

/* user.db's log does not stay at SQLite's 4 MB high-water mark: checkpointed every 256 pages and cut back to 1 MiB
 * when it starts over. */
static void test_wal_stays_small(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	char wal[160];
	sibling(&e, "-wal", wal, sizeof wal);
	off_t most = 0;
	for (int i = 0; ud && i < 1500; i++) {
		char rel[64];
		snprintf(rel, sizeof rel, "Artist %d/Album/%04d Song with a longer name.flac", i % 37, i);
		CHECK(userdata_set_favourite(ud, rel, true, 1000 + i));
		CHECK(userdata_played(ud, rel, 1000 + i, NULL));
		struct stat st;
		if (stat(wal, &st) == 0 && st.st_size > most)
			most = st.st_size;
	}
	fprintf(stderr, "user.db-wal at most %lld bytes\n", (long long)most);
	CHECK(most > 0 && most < 3 * 1048576 / 2);
	userdata_close(ud);
	ud_env_free(&e);
}

/* Damage is still set aside, and says so: random bytes, and a sound header over a wrecked page. */
static void test_damaged_how(void) {
	ud_env_t e;
	ud_env_init(&e);
	CHECK(mkdir(e.dir, 0755) == 0);
	unsigned char junk[4096];
	garbage(junk, sizeof junk, 4242);
	write_file(e.db, junk, sizeof junk);
	ud_open_t how = UD_OPEN_FAILED;
	userdata_t *ud = userdata_open_how(e.dir, &how);
	CHECK(ud != NULL && how == UD_OPEN_RESET);
	userdata_close(ud);
	ud = userdata_open_how(e.dir, &how);
	CHECK(ud != NULL && how == UD_OPEN_OK);
	userdata_close(ud);
	CHECK(userdata_open_how(NULL, &how) == NULL && how == UD_OPEN_FAILED);
	ud_env_free(&e);
}

/* A database whose first page reads but whose favourites table is wrecked:
 * quick_check fails. */
static void test_userdata_quick_check_renamed(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	if (ud) {
		CHECK(userdata_set_favourite(ud, "x.flac", true, 1));
		userdata_close(ud);
	}
	char wal[160];
	sibling(&e, "-wal", wal, sizeof wal);
	CHECK(!exists(wal)); /* checkpointed at close */
	int64_t page = ud_db_int(e.db, "PRAGMA page_size");
	CHECK(ud_db_int(e.db, "SELECT rootpage FROM sqlite_schema WHERE name = 'favourites'") == 2);
	size_t len;
	unsigned char *buf = slurp(e.db, &len);
	CHECK(buf && page > 0 && len >= (size_t)page * 2);
	if (buf && page > 0 && len >= (size_t)page * 2) {
		memset(buf + page, 0xa5, 64);
		write_file(e.db, buf, len);
	}
	bool renamed = false;
	ud = ud_open(&e, &renamed);
	CHECK(renamed);
	char d1[160];
	sibling(&e, ".damaged-1", d1, sizeof d1);
	CHECK(buf && file_is(d1, buf, len));
	free(buf);
	if (ud) {
		check_fresh(&e, ud);
		userdata_close(ud);
	}
	ud_env_free(&e);
}

/* A damaged user.db's -wal and -shm move with it: the new database does not
 * pick them up, and the damaged copy keeps what its log held. Another
 * connection stays open so that the log is not checkpointed away first. */
static void test_userdata_damaged_moves_wal(void) {
	ud_env_t e;
	ud_env_init(&e);
	CHECK(mkdir(e.dir, 0755) == 0);
	sqlite3 *other = NULL;
	CHECK(sqlite3_open(e.db, &other) == SQLITE_OK);
	CHECK(sqlite3_exec(other,
					   "PRAGMA journal_mode = WAL; PRAGMA wal_autocheckpoint = 0;"
					   "CREATE TABLE t(x); INSERT INTO t VALUES(42); PRAGMA user_version = 2",
					   NULL, NULL, NULL) == SQLITE_OK);
	char wal[160], shm[160], d1[160], d1wal[160], d1shm[160];
	sibling(&e, "-wal", wal, sizeof wal);
	sibling(&e, "-shm", shm, sizeof shm);
	sibling(&e, ".damaged-1", d1, sizeof d1);
	sibling(&e, ".damaged-1-wal", d1wal, sizeof d1wal);
	sibling(&e, ".damaged-1-shm", d1shm, sizeof d1shm);
	CHECK(exists(wal) && exists(shm));
	size_t wal_len;
	unsigned char *wal_bytes = slurp(wal, &wal_len);
	CHECK(wal_bytes && wal_len > 0);

	bool renamed = false;
	userdata_t *ud = ud_open(&e, &renamed);
	CHECK(renamed && exists(d1) && exists(d1shm));
	CHECK(wal_bytes && file_is(d1wal, wal_bytes, wal_len));
	free(wal_bytes);
	if (ud) {
		check_fresh(&e, ud);
		userdata_close(ud);
	}
	/* Last, after the new user.db is closed: other still works on the
	 * renamed files through its open descriptors, but at close SQLite
	 * deletes its log by the old names (user.db-wal, user.db-shm). Closing it
	 * while the new database's log is live would delete that one. Its close
	 * also checkpoints t into damaged-1. */
	sqlite3_close(other);
	CHECK(ud_db_int(d1, "SELECT x FROM t") == 42);
	CHECK(ud_db_int(d1, "PRAGMA user_version") == 2);
	ud = ud_open(&e, &renamed);
	CHECK(!renamed);
	if (ud) {
		CHECK(userdata_is_favourite(ud, "x.flac"));
		userdata_close(ud);
	}
	ud_env_free(&e);
}

/* --- the clean mark: when the check at open may be left out ---------------- */

/* A user.db over the size that gets a mark, holding a table of no interest to koto, closed clean. Only quick_check
 * can find damage in that table: an open that resets the file has checked it, one that does not has not. */
static void clean_env(ud_env_t *e, char *mark, size_t cap) {
	ud_env_init(e);
	userdata_close(ud_open(e, NULL));
	sqlite3 *db = NULL;
	CHECK(sqlite3_open(e->db, &db) == SQLITE_OK);
	CHECK(sqlite3_exec(db,
					   "CREATE TABLE other(x BLOB); WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n"
					   " WHERE i < 1000) INSERT INTO other SELECT zeroblob(2000) FROM n",
					   NULL, NULL, NULL) == SQLITE_OK);
	sqlite3_close(db);
	userdata_t *ud = ud_open(e, NULL);
	CHECK(userdata_set_favourite(ud, "x.flac", true, 1));
	userdata_close(ud);
	sibling(e, "-clean", mark, cap);
}

static bool mark_says(const char *mark, const char *word) {
	size_t len;
	unsigned char *text = slurp(mark, &len);
	bool ok = text && len > strlen(word) && memcmp(text, word, strlen(word)) == 0;
	free(text);
	return ok;
}

/* Wrecks the last page (table other's), keeping the file's time when asked. */
static void wreck(const char *path, bool keep_time) {
	struct stat st;
	CHECK(stat(path, &st) == 0);
	int fd = open(path, O_WRONLY);
	unsigned char bad[64];
	memset(bad, 0xa5, sizeof bad);
	CHECK(pwrite(fd, bad, sizeof bad, st.st_size - 4096) == (ssize_t)sizeof bad);
	struct timespec old[2] = {st.st_atim, st.st_mtim};
	struct timespec later[2] = {st.st_atim, {st.st_mtim.tv_sec + 60, 0}};
	CHECK(futimens(fd, keep_time ? old : later) == 0);
	close(fd);
}

static bool reset_at_open(const ud_env_t *e) {
	bool renamed = false;
	userdata_t *ud = ud_open(e, &renamed);
	CHECK(renamed || userdata_is_favourite(ud, "x.flac"));
	userdata_close(ud);
	return renamed;
}

/* A clean close leaves the check out, but only so many times in a row. */
static void test_userdata_clean_skips_check(void) {
	ud_env_t e;
	char mark[160];
	clean_env(&e, mark, sizeof mark);
	CHECK(mark_says(mark, "clean "));
	userdata_t *ud = ud_open(&e, NULL);
	CHECK(mark_says(mark, "open ")); /* struck out for as long as it runs */
	userdata_close(ud);
	wreck(e.db, true);
	int opens = 1;
	while (opens < 20 && !reset_at_open(&e))
		opens++;
	CHECK(opens == 7); /* six more after the one above went unchecked; the next one was not */
	ud_env_free(&e);
}

/* The card may give the time back cut to 10 ms or 2 s: still the same file. */
static void test_userdata_clean_coarse_time(void) {
	for (int i = 0; i < 2; i++) {
		ud_env_t e;
		char mark[160];
		clean_env(&e, mark, sizeof mark);
		struct stat st;
		CHECK(stat(e.db, &st) == 0);
		struct timespec t[2] = {st.st_atim, st.st_mtim};
		if (i) t[1] = (struct timespec){st.st_mtim.tv_sec / 2 * 2, 0};
		else t[1].tv_nsec = t[1].tv_nsec / 10000000 * 10000000;
		CHECK(utimensat(AT_FDCWD, e.db, t, 0) == 0);
		wreck(e.db, true);
		CHECK(!reset_at_open(&e));
		ud_env_free(&e);
	}
}

/* A run that never closed it, at once or after its writes went to the log: checked. */
static void test_userdata_clean_not_after_crash(void) {
	for (int i = 0; i < 2; i++) {
		ud_env_t e;
		char mark[160];
		clean_env(&e, mark, sizeof mark);
		pid_t pid = fork();
		if (pid == 0) {
			userdata_t *ud = userdata_open(e.dir, NULL);
			if (i && ud) userdata_set_favourite(ud, "y.flac", true, 2);
			_exit(ud ? 0 : 1);
		}
		int status = 1;
		CHECK(waitpid(pid, &status, 0) == pid && status == 0);
		CHECK(!mark_says(mark, "clean "));
		wreck(e.db, true);
		CHECK(reset_at_open(&e));
		ud_env_free(&e);
	}
}

/* A clean mark does not stand for a file changed since, one with a log beside it, or a mark torn itself. */
static void test_userdata_clean_mismatch(void) {
	for (int i = 0; i < 4; i++) {
		ud_env_t e;
		char mark[160], wal[160];
		clean_env(&e, mark, sizeof mark);
		sibling(&e, "-wal", wal, sizeof wal);
		if (i == 0) {
			wreck(e.db, false); /* another time */
		} else {
			if (i == 1) { /* an older build, which knows no mark, had it open */
				sqlite3 *db = NULL;
				CHECK(sqlite3_open(e.db, &db) == SQLITE_OK);
				CHECK(sqlite3_exec(db, "CREATE TABLE more(x)", NULL, NULL, NULL) == SQLITE_OK);
				sqlite3_close(db);
			} else if (i == 2) {
				write_file(wal, (const unsigned char *)"junk", 4);
			} else {
				size_t len;
				unsigned char *text = slurp(mark, &len);
				CHECK(text && len == 96);
				if (text) {
					text[len - 12] ^= 1;
					write_file(mark, text, len);
				}
				free(text);
			}
			wreck(e.db, true);
		}
		CHECK(reset_at_open(&e));
		ud_env_free(&e);
	}
}

/* Damage met while it runs: closed without a mark, and checked at the next open. */
static void test_userdata_clean_not_after_damage(void) {
	ud_env_t e;
	char mark[160];
	clean_env(&e, mark, sizeof mark);
	int64_t root = ud_db_int(e.db, "SELECT rootpage FROM sqlite_schema WHERE name = 'plays'");
	struct stat st;
	CHECK(stat(e.db, &st) == 0 && root > 1);
	int fd = open(e.db, O_WRONLY);
	unsigned char bad[64];
	memset(bad, 0xa5, sizeof bad);
	CHECK(pwrite(fd, bad, sizeof bad, (root - 1) * 4096) == (ssize_t)sizeof bad);
	struct timespec t[2] = {st.st_atim, st.st_mtim};
	CHECK(futimens(fd, t) == 0);
	close(fd);
	bool renamed = true;
	userdata_t *ud = ud_open(&e, &renamed);
	CHECK(!renamed);
	CHECK(!userdata_played(ud, "x.flac", 5, NULL));
	userdata_close(ud);
	CHECK(!mark_says(mark, "clean "));
	ud = ud_open(&e, &renamed);
	CHECK(renamed);
	userdata_close(ud);
	ud_env_free(&e);
}

static void test_userdata_open_fails_cleanly(void) {
	bool renamed = true;
	CHECK(userdata_open("/proc/koto-nonexistent", &renamed) == NULL);
	CHECK(!renamed);
	CHECK(userdata_open(NULL, NULL) == NULL);
	userdata_close(NULL);

	/* dir is a regular file: no database, and the file is left alone. */
	ud_env_t e;
	ud_env_init(&e);
	write_file(e.dir, (const unsigned char *)"x", 1);
	CHECK(userdata_open(e.dir, &renamed) == NULL && !renamed);
	CHECK(file_is(e.dir, (const unsigned char *)"x", 1));
	ud_env_free(&e);
}

static void test_userdata_path(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	if (ud) {
		char *abs = realpath(e.dir, NULL), want[160];
		CHECK(abs != NULL);
		snprintf(want, sizeof want, "%s/user.db", abs ? abs : "?");
		CHECK(userdata_path(ud)[0] == '/' && strcmp(userdata_path(ud), want) == 0);
		free(abs);
		userdata_close(ud);
	}
	/* A trailing slash and a dot in dir do not show in it. */
	char dotted[128];
	snprintf(dotted, sizeof dotted, "%s/./.r1player/", e.tmp);
	ud = userdata_open(dotted, NULL);
	CHECK(ud != NULL);
	if (ud) {
		char *abs = realpath(e.db, NULL);
		CHECK(abs && strcmp(userdata_path(ud), abs) == 0);
		free(abs);
		userdata_close(ud);
	}
	ud_env_free(&e);
}

/* A library rebuild (the .rebuild marker) beside user.db leaves it alone. */
static void test_userdata_survives_library_rebuild(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	userdata_book_t b;
	memset(&b, 0, sizeof b);
	strcpy(b.file, "Audiobooks/A/02.mp3");
	b.pos_ms = 1234;
	b.paused_at = 20;
	b.played_at = 10;
	if (ud) {
		CHECK(userdata_set_favourite(ud, "A/a.flac", true, 100));
		CHECK(userdata_set_favourite_album(ud, "Album\x1f" "Artist", true, 100));
		CHECK(userdata_book_put(ud, "Audiobooks/A/01.mp3", &b));
		userdata_close(ud);
	}
	size_t len;
	unsigned char *before = slurp(e.db, &len);
	CHECK(before != NULL);

	char root[128], lib_db[160], marker[176];
	snprintf(root, sizeof root, "%s/Music", e.tmp);
	snprintf(lib_db, sizeof lib_db, "%s/library.db", e.dir);
	snprintf(marker, sizeof marker, "%s.rebuild", lib_db);
	char err[256] = "";
	library_t *l = library_open(root, lib_db, err, sizeof err);
	CHECK(l != NULL);
	library_close(l);
	write_file(marker, (const unsigned char *)"", 0);
	l = library_open(root, lib_db, err, sizeof err);
	CHECK(l != NULL);
	library_close(l);
	CHECK(!exists(marker));

	CHECK(before && file_is(e.db, before, len));
	free(before);
	bool renamed = true;
	ud = ud_open(&e, &renamed);
	CHECK(!renamed);
	if (ud) {
		userdata_book_t got;
		CHECK(userdata_is_favourite(ud, "A/a.flac"));
		CHECK(userdata_is_favourite_album(ud, "Album\x1f" "Artist"));
		CHECK(userdata_book_get(ud, "Audiobooks/A/01.mp3", &got) && strcmp(got.file, b.file) == 0 &&
			  got.pos_ms == 1234 && got.paused_at == 20 && got.played_at == 10);
		userdata_close(ud);
	}
	ud_env_free(&e);
}

static long file_size(const char *path) {
	struct stat st;
	return stat(path, &st) == 0 ? (long)st.st_size : -1;
}

/* Before a suspend: both WALs go into their databases and are truncated, with
 * user.db attached to the library's read-only connection as in the app. */
static void test_checkpoints(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	char root[128], lib_db[160], wal[176], ud_wal[176];
	snprintf(root, sizeof root, "%s/Music", e.tmp);
	snprintf(lib_db, sizeof lib_db, "%s/library.db", e.dir);
	snprintf(wal, sizeof wal, "%s-wal", lib_db);
	sibling(&e, "-wal", ud_wal, sizeof ud_wal);
	char err[256] = "";
	library_t *l = library_open(root, lib_db, err, sizeof err);
	CHECK(l != NULL);
	CHECK(!library_checkpoint(NULL) && !userdata_checkpoint(NULL));
	if (l && ud) {
		CHECK(library_attach_userdata(l, ud));
		CHECK(userdata_set_favourite(ud, "A/a.flac", true, 100));
		CHECK(file_size(ud_wal) > 0);
		CHECK(!library_has_favourites(l)); /* a read through the attached user.db (no track) */
		CHECK(userdata_checkpoint(ud));
		CHECK(file_size(ud_wal) == 0);
		CHECK(library_checkpoint(l));
		CHECK(file_size(wal) <= 0); /* truncated, or gone */
		CHECK(userdata_is_favourite(ud, "A/a.flac"));
	}
	library_close(l);
	userdata_close(ud);
	ud_env_free(&e);
}

/* A version-1 file (favourites and books, no plays) opens as version 2 with both kept. */
static void test_userdata_migrates_v1(void) {
	ud_env_t e;
	ud_env_init(&e);
	CHECK(mkdir(e.dir, 0755) == 0);
	sqlite3 *db = NULL;
	CHECK(sqlite3_open(e.db, &db) == SQLITE_OK);
	CHECK(sqlite3_exec(db,
					   "CREATE TABLE favourites(path TEXT PRIMARY KEY, added INTEGER NOT NULL);"
					   "CREATE TABLE favourite_albums(identity TEXT PRIMARY KEY, added INTEGER NOT NULL);"
					   "CREATE TABLE books(key TEXT PRIMARY KEY, file TEXT NOT NULL, pos_ms INTEGER NOT NULL,"
					   " paused_at INTEGER NOT NULL, finished INTEGER NOT NULL DEFAULT 0, played_at INTEGER NOT NULL);"
					   "INSERT INTO favourites VALUES('fav.flac', 5);"
					   "INSERT INTO books VALUES('b/1.m4a', 'b/2.m4a', 1234, 7, 0, 9);"
					   "PRAGMA user_version = 1;",
					   NULL, NULL, NULL) == SQLITE_OK);
	sqlite3_close(db);
	bool renamed = true;
	userdata_t *ud = ud_open(&e, &renamed);
	CHECK(!renamed);
	CHECK(ud_db_int(e.db, "PRAGMA user_version") == 2);
	if (ud) {
		CHECK(userdata_is_favourite(ud, "fav.flac"));
		userdata_book_t b;
		CHECK(userdata_book_get(ud, "b/1.m4a", &b) && b.pos_ms == 1234 && strcmp(b.file, "b/2.m4a") == 0);
		CHECK(userdata_play_count(ud, "fav.flac") == 0);
		CHECK(userdata_played(ud, "fav.flac", 100, NULL) && userdata_play_count(ud, "fav.flac") == 1);
		userdata_close(ud);
	}
	/* And again, as version 2: the plays are still there. */
	ud = ud_open(&e, &renamed);
	CHECK(!renamed);
	if (ud) {
		CHECK(userdata_play_count(ud, "fav.flac") == 1);
		userdata_close(ud);
	}
	ud_env_free(&e);
}

static void test_userdata_plays(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	CHECK(ud_db_int(e.db, "PRAGMA user_version") == 2);
	CHECK(userdata_play_count(ud, "a.flac") == 0);
	CHECK(userdata_played(ud, "a.flac", 1000, NULL));
	CHECK(userdata_play_count(ud, "a.flac") == 1);
	CHECK(ud_db_int(e.db, "SELECT last FROM plays WHERE path = 'a.flac'") == 1000);
	/* The clock goes back: count grows, last still does. */
	CHECK(userdata_played(ud, "a.flac", 500, NULL));
	CHECK(userdata_play_count(ud, "a.flac") == 2);
	CHECK(ud_db_int(e.db, "SELECT last FROM plays WHERE path = 'a.flac'") == 1001);
	CHECK(userdata_played(ud, "b.flac", 10, NULL));
	CHECK(ud_db_int(e.db, "SELECT last FROM plays WHERE path = 'b.flac'") == 1002);
	CHECK(userdata_played(ud, "b.flac", 5000, NULL));
	CHECK(ud_db_int(e.db, "SELECT last FROM plays WHERE path = 'b.flac'") == 5000);
	CHECK(!userdata_played(ud, NULL, 1, NULL) && !userdata_played(NULL, "a", 1, NULL));
	CHECK(userdata_clear_plays(ud));
	CHECK(userdata_play_count(ud, "a.flac") == 0 && ud_db_int(e.db, "SELECT count(*) FROM plays") == 0);
	userdata_close(ud);
	ud_env_free(&e);
}

static void test_userdata_forget_prefix_plays(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	char root[160], file[200];
	snprintf(root, sizeof root, "%s/root", e.tmp);
	snprintf(file, sizeof file, "%s/d", root);
	CHECK(mkdir(root, 0755) == 0 && mkdir(file, 0755) == 0);
	snprintf(file, sizeof file, "%s/d/here.flac", root);
	FILE *f = fopen(file, "w");
	CHECK(f != NULL);
	if (f)
		fclose(f);
	CHECK(userdata_played(ud, "d/gone.flac", 1, NULL) && userdata_played(ud, "d/here.flac", 2, NULL) &&
		  userdata_played(ud, "d2/other.flac", 3, NULL));
	CHECK(userdata_forget_prefix(ud, root, "d", NULL, 0));
	CHECK(userdata_play_count(ud, "d/gone.flac") == 0); /* gone: forgotten */
	CHECK(userdata_play_count(ud, "d/here.flac") == 1); /* still there: kept */
	CHECK(userdata_play_count(ud, "d2/other.flac") == 1); /* not under "d/" */
	CHECK(userdata_forget_prefix(ud, root, "d2/other.flac", NULL, 0));
	CHECK(userdata_play_count(ud, "d2/other.flac") == 0);
	userdata_close(ud);
	ud_env_free(&e);
}

static void ud_exec(const ud_env_t *e, const char *sql);

/* How many rows of sql's form (one string) there are. */
static int64_t ud_count(const ud_env_t *e, const char *fmt, const char *arg) {
	char sql[512];
	snprintf(sql, sizeof sql, fmt, arg);
	return ud_db_int(e->db, sql);
}

/* Every row at "A" or under "A/" follows it to "B"; "AB/x" and "A b/x" do not, nor an episode's "pod:" bookmarks.
 * Album identities follow by the pairs given. A row already at a new key is replaced. */
static void test_userdata_paths_moved(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	const char *paths[] = {"A/1.flac", "A/sub/2.flac", "AB/x", "A b/x", "A"};
	for (int i = 0; i < 5; i++) {
		CHECK(userdata_set_favourite(ud, paths[i], true, i + 1));
		CHECK(userdata_played(ud, paths[i], i + 1, NULL));
		CHECK(userdata_playlist_played(ud, paths[i], i + 1));
	}
	CHECK(userdata_set_favourite(ud, "B/1.flac", true, 50)); /* a leftover where A/1.flac goes */
	userdata_book_t b;
	memset(&b, 0, sizeof b);
	snprintf(b.file, sizeof b.file, "A/sub/2.flac");
	CHECK(userdata_book_put(ud, "A/1.flac", &b));
	snprintf(b.file, sizeof b.file, "AB/x");
	CHECK(userdata_book_put(ud, "AB/x", &b));
	CHECK(userdata_bookmark_add(ud, "A/1.flac", "A/sub/2.flac", 10, 1));
	CHECK(userdata_bookmark_add(ud, "AB/x", "AB/x", 10, 1));
	ud_exec(&e, "INSERT INTO bookmarks(key, file, pos_ms, added) VALUES('pod:7', '', 5, 1);"
						"INSERT INTO episodes(show, guid, title, url, file, published, found, duration_ms, size)"
						" VALUES(1, 'g1', 't', 'u', 'A/ep.mp3', 1, 1, 1, 1), (1, 'g2', 't', 'u', 'AB/ep.mp3', 1, 1, 1, 1);"
						"INSERT INTO episodes(show, guid, title, url, partial, published, found, duration_ms, size)"
						" VALUES(1, 'g3', 't', 'u', 'A/sub/dl.mp3', 1, 1, 1, 1), (1, 'g4', 't', 'u', 'AB/dl.mp3', 1, 1, 1, 1);"
						"INSERT INTO recap_covers(from_day, to_day, rank, album_identity) VALUES('2026-01-01', '2026-02-01',"
						" 0, 'f\x1f\x1f" "AB'), ('2026-01-01', '2026-02-01', 1, 'f\x1f\x1f" "A');"
						"INSERT INTO recap_summary(from_day, to_day, plays, music_ms, artist, album1, album2, album3, album4)"
						" VALUES('2026-01-01', '2026-02-01', 2, 2, 'a', 'f\x1f\x1f" "AB', '', 'f\x1f\x1f" "A', 'x');"
						"INSERT INTO play_log(at, day, path, title, artist, album, album_identity, duration_ms)"
						" VALUES(1, '2026-01-01', 'A/1.flac', 't', 'a', 'al', 'f\x1f\x1f" "A', 1),"
						" (2, '2026-01-01', 'AB/x', 't', 'a', 'al', 'f\x1f\x1f" "AB', 1);");
	CHECK(userdata_set_favourite_album(ud, "f\x1f\x1f" "A", true, 1));
	CHECK(userdata_set_favourite_album(ud, "f\x1f\x1f" "AB", true, 2));
	CHECK(userdata_set_favourite_album(ud, "f\x1f\x1f" "B", true, 3)); /* a leftover */

	const char *old_ids[] = {"f\x1f\x1f" "A"}, *new_ids[] = {"f\x1f\x1f" "B"};
	CHECK(userdata_paths_moved(ud, "A", "B", old_ids, new_ids, 1));

	const char *tables[] = {"favourites", "plays", "playlist_plays"};
	for (int i = 0; i < 3; i++) {
		char sql[200];
		snprintf(sql, sizeof sql, "SELECT group_concat(path, '|') = 'A b/x|AB/x|B|B/1.flac|B/sub/2.flac' FROM"
								  " (SELECT path FROM %s ORDER BY path)", tables[i]);
		CHECK(ud_db_int(e.db, sql) == 1);
	}
	CHECK(userdata_is_favourite(ud, "B/1.flac") && !userdata_is_favourite(ud, "A/1.flac"));
	CHECK(userdata_play_count(ud, "B/1.flac") == 1);
	CHECK(ud_count(&e, "SELECT count(*) FROM favourites WHERE path = '%s' AND added = 1", "B/1.flac") == 1);
	userdata_book_t got;
	CHECK(userdata_book_get(ud, "B/1.flac", &got) && strcmp(got.file, "B/sub/2.flac") == 0);
	CHECK(!userdata_book_get(ud, "A/1.flac", &got));
	CHECK(userdata_book_get(ud, "AB/x", &got) && strcmp(got.file, "AB/x") == 0);
	CHECK(ud_count(&e, "SELECT count(*) FROM bookmarks WHERE key = 'B/1.flac' AND file = '%s'", "B/sub/2.flac") == 1);
	CHECK(ud_count(&e, "SELECT count(*) FROM bookmarks WHERE key = 'AB/x' AND file = '%s'", "AB/x") == 1);
	CHECK(ud_count(&e, "SELECT count(*) FROM bookmarks WHERE key = '%s' AND file = ''", "pod:7") == 1);
	CHECK(ud_count(&e, "SELECT group_concat(file, '|') = '%s' FROM (SELECT file FROM episodes ORDER BY guid)",
				   "B/ep.mp3|AB/ep.mp3||") == 1);
	CHECK(ud_count(&e, "SELECT group_concat(partial, '|') = '%s' FROM (SELECT partial FROM episodes ORDER BY guid)",
				   "||B/sub/dl.mp3|AB/dl.mp3") == 1);
	CHECK(ud_count(&e, "SELECT group_concat(path, '|') = '%s' FROM (SELECT path FROM play_log ORDER BY id)",
				   "B/1.flac|AB/x") == 1);
	CHECK(ud_db_int(e.db, "SELECT group_concat(album_identity, '|') = 'f\x1f\x1f" "AB|f\x1f\x1f" "B'"
						  " FROM (SELECT album_identity FROM recap_covers ORDER BY rank)") == 1);
	CHECK(ud_db_int(e.db, "SELECT album1 = 'f\x1f\x1f" "AB' AND album2 = '' AND album3 = 'f\x1f\x1f" "B'"
						  " AND album4 = 'x' FROM recap_summary") == 1);
	CHECK(userdata_is_favourite_album(ud, "f\x1f\x1f" "B") && !userdata_is_favourite_album(ud, "f\x1f\x1f" "A") &&
		  userdata_is_favourite_album(ud, "f\x1f\x1f" "AB"));
	CHECK(ud_db_int(e.db, "SELECT count(*) FROM favourite_albums") == 2);
	CHECK(ud_db_int(e.db, "SELECT added FROM favourite_albums WHERE identity = 'f\x1f\x1f" "B'") == 1);
	CHECK(ud_db_int(e.db, "SELECT count(*) FROM play_log WHERE path = 'B/1.flac' AND album_identity = 'f\x1f\x1f" "B'") == 1);
	CHECK(ud_db_int(e.db, "SELECT count(*) FROM play_log WHERE album_identity = 'f\x1f\x1f" "AB'") == 1);

	/* A change of case alone is rewritten; an empty path or a broken pair list is refused. */
	CHECK(userdata_paths_moved(ud, "B", "b", NULL, NULL, 0));
	CHECK(userdata_is_favourite(ud, "b/1.flac") && !userdata_is_favourite(ud, "B/1.flac"));
	CHECK(!userdata_paths_moved(ud, "", "x", NULL, NULL, 0));
	CHECK(!userdata_paths_moved(ud, "b", "", NULL, NULL, 0));
	CHECK(!userdata_paths_moved(ud, "b", "c", NULL, NULL, 1));
	CHECK(userdata_is_favourite(ud, "b/1.flac"));
	userdata_close(ud);
	ud_env_free(&e);
}

/* Several album identity pairs at once: each table's rows follow their own pair, others stay; a pair whose new
 * identity is another's old one is not chained. A second move with fresh pairs starts from none of the first's. */
static void test_userdata_paths_moved_pairs(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	ud_exec(&e, "INSERT INTO play_log(at, day, path, title, artist, album, album_identity, duration_ms) VALUES"
				" (1, '2026-01-01', 'x', 't', 'a', 'al', 'idA', 1), (2, '2026-01-01', 'x', 't', 'a', 'al', 'idC', 1),"
				" (3, '2026-01-01', 'x', 't', 'a', 'al', 'idE', 1), (4, '2026-01-01', 'x', 't', 'a', 'al', 'idX', 1),"
				" (5, '2026-01-01', 'x', 't', 'a', 'al', 'idB', 1);"
				"INSERT INTO recap_covers(from_day, to_day, rank, album_identity) VALUES"
				" ('2026-01-01', '2026-02-01', 0, 'idC'), ('2026-01-01', '2026-02-01', 1, 'idX'),"
				" ('2026-01-01', '2026-02-01', 2, 'idA');"
				"INSERT INTO recap_summary(from_day, to_day, plays, music_ms, artist, album1, album2, album3, album4)"
				" VALUES('2026-01-01', '2026-02-01', 2, 2, 'a', 'idA', 'idC', 'idX', 'idE'),"
				" ('2026-02-01', '2026-03-01', 2, 2, 'a', 'idX', '', 'idX', 'idX');");
	CHECK(userdata_set_favourite_album(ud, "idA", true, 1));
	CHECK(userdata_set_favourite_album(ud, "idC", true, 2));
	CHECK(userdata_set_favourite_album(ud, "idX", true, 3));
	/* idA -> idB while idB -> idZ: an idA row ends at idB, an idB row at idZ. */
	const char *old_ids[] = {"idA", "idC", "idE", "idB"}, *new_ids[] = {"idB", "idD", "idF", "idZ"};
	CHECK(userdata_paths_moved(ud, "M", "N", old_ids, new_ids, 4));
	CHECK(ud_db_int(e.db, "SELECT group_concat(album_identity, '|') = 'idB|idD|idF|idX|idZ'"
						  " FROM (SELECT album_identity FROM play_log ORDER BY id)") == 1);
	CHECK(ud_db_int(e.db, "SELECT group_concat(album_identity, '|') = 'idD|idX|idB'"
						  " FROM (SELECT album_identity FROM recap_covers ORDER BY rank)") == 1);
	CHECK(ud_db_int(e.db, "SELECT album1 = 'idB' AND album2 = 'idD' AND album3 = 'idX' AND album4 = 'idF'"
						  " FROM recap_summary WHERE from_day = '2026-01-01'") == 1);
	CHECK(ud_db_int(e.db, "SELECT album1 = 'idX' AND album2 = '' AND album3 = 'idX' AND album4 = 'idX'"
						  " FROM recap_summary WHERE from_day = '2026-02-01'") == 1);
	CHECK(ud_db_int(e.db, "SELECT group_concat(identity, '|') = 'idB|idD|idX'"
						  " FROM (SELECT identity FROM favourite_albums ORDER BY identity)") == 1);
	/* A second move: only its own pair. */
	const char *old2[] = {"idX"}, *new2[] = {"idY"};
	CHECK(userdata_paths_moved(ud, "N", "O", old2, new2, 1));
	CHECK(ud_db_int(e.db, "SELECT group_concat(album_identity, '|') = 'idB|idD|idF|idY|idZ'"
						  " FROM (SELECT album_identity FROM play_log ORDER BY id)") == 1);
	CHECK(ud_db_int(e.db, "SELECT count(*) FROM favourite_albums WHERE identity = 'idY'") == 1);
	userdata_close(ud);
	ud_env_free(&e);
}

/* A version-2 file from before Part 4a gains the listening table and
 * books.listened_ms at open, and stays version 2. */
static void test_additive_upgrade(void) {
	ud_env_t e;
	ud_env_init(&e);
	CHECK(mkdir(e.dir, 0755) == 0);
	sqlite3 *db = NULL;
	CHECK(sqlite3_open(e.db, &db) == SQLITE_OK);
	CHECK(sqlite3_exec(db,
					   "CREATE TABLE favourites(path TEXT PRIMARY KEY, added INTEGER NOT NULL);"
					   "CREATE TABLE favourite_albums(identity TEXT PRIMARY KEY, added INTEGER NOT NULL);"
					   "CREATE TABLE books(key TEXT PRIMARY KEY, file TEXT NOT NULL, pos_ms INTEGER NOT NULL,"
					   " paused_at INTEGER NOT NULL, finished INTEGER NOT NULL DEFAULT 0, played_at INTEGER NOT NULL);"
					   "CREATE TABLE plays(path TEXT PRIMARY KEY, count INTEGER NOT NULL, last INTEGER NOT NULL);"
					   "CREATE INDEX plays_last ON plays(last);"
					   "INSERT INTO books VALUES('b/1.m4a', 'b/2.m4a', 1234, 7, 0, 9);"
					   "PRAGMA user_version = 2;",
					   NULL, NULL, NULL) == SQLITE_OK);
	sqlite3_close(db);
	for (int pass = 0; pass < 2; pass++) {
		bool renamed = true;
		userdata_t *ud = ud_open(&e, &renamed);
		CHECK(!renamed);
		if (ud) {
			userdata_book_t b;
			CHECK(userdata_book_get(ud, "b/1.m4a", &b) && b.pos_ms == 1234);
			CHECK(userdata_book_listened(ud, "b/1.m4a") == 0);
			userdata_close(ud);
		}
		CHECK(ud_db_int(e.db, "PRAGMA user_version") == 2);
		CHECK(ud_db_int(e.db, "SELECT count(*) FROM sqlite_schema WHERE name = 'listening'") == 1);
		CHECK(ud_db_int(e.db, "SELECT count(*) FROM pragma_table_info('books') WHERE name = 'listened_ms'") == 1);
		CHECK(ud_db_int(e.db, "SELECT listened_ms FROM books") == 0);
		CHECK(ud_db_int(e.db, "SELECT count(*) FROM sqlite_schema WHERE name IN ('shows', 'episodes')") == 2);
	}
	ud_env_free(&e);
}

/* Shows and episodes made before cover_failed and partial get them at open. */
static void test_podcast_columns_upgrade(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	if (ud) userdata_close(ud);
	sqlite3 *db = NULL;
	CHECK(sqlite3_open(e.db, &db) == SQLITE_OK);
	CHECK(sqlite3_exec(db,
					   "DROP TABLE shows;DROP TABLE episodes;"
					   "CREATE TABLE shows(id INTEGER PRIMARY KEY, feed TEXT NOT NULL UNIQUE, title TEXT NOT NULL,"
					   " author TEXT NOT NULL, cover_url TEXT NOT NULL, cover_key TEXT NOT NULL, added INTEGER NOT NULL,"
					   " checked INTEGER NOT NULL, speed INTEGER NOT NULL DEFAULT 0);"
					   "CREATE TABLE episodes(id INTEGER PRIMARY KEY, show INTEGER NOT NULL, guid TEXT NOT NULL,"
					   " title TEXT NOT NULL, url TEXT NOT NULL, file TEXT NOT NULL DEFAULT '', published INTEGER NOT NULL,"
					   " found INTEGER NOT NULL, played_at INTEGER NOT NULL DEFAULT 0, duration_ms INTEGER NOT NULL,"
					   " size INTEGER NOT NULL, pos_ms INTEGER NOT NULL DEFAULT 0, listened_ms INTEGER NOT NULL DEFAULT 0,"
					   " played INTEGER NOT NULL DEFAULT 0, placed INTEGER NOT NULL DEFAULT 0, UNIQUE(show, guid));"
					   "INSERT INTO shows VALUES(1, 'http://a/feed', 'A', '', '', '', 1, 0, 0);"
					   "INSERT INTO episodes(id, show, guid, title, url, published, found, duration_ms, size)"
					   " VALUES(1, 1, 'g', 'G', 'http://x/g.mp3', 1, 0, 0, 0);",
					   NULL, NULL, NULL) == SQLITE_OK);
	sqlite3_close(db);
	for (int pass = 0; pass < 2; pass++) {
		bool renamed = true;
		ud = ud_open(&e, &renamed);
		CHECK(ud && !renamed);
		if (ud) {
			ud_episode_t x;
			CHECK(userdata_episode_get(ud, 1, &x) && strcmp(x.partial, pass ? "Podcasts/A/G.mp3" : "") == 0);
			CHECK(userdata_episode_set_partial(ud, 1, "Podcasts/A/G.mp3"));
			ud_show_t s;
			CHECK(userdata_show_get(ud, 1, &s) && s.cover_failed[0] == '\0' && s.subscribed);
			userdata_close(ud);
		}
		CHECK(ud_db_int(e.db, "SELECT count(*) FROM pragma_table_info('shows') WHERE name = 'cover_failed'") == 1);
		CHECK(ud_db_int(e.db, "SELECT count(*) FROM pragma_table_info('episodes') WHERE name = 'partial'") == 1);
		CHECK(ud_db_int(e.db, "SELECT count(*) FROM pragma_table_info('shows') WHERE name = 'subscribed'") == 1);
		CHECK(ud_db_int(e.db, "PRAGMA user_version") == 2);
	}
	ud_env_free(&e);
}

static void test_listen_add_totals(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	if (ud) {
		userdata_book_t b = {.file = "a.m4b", .pos_ms = 5};
		CHECK(userdata_book_put(ud, "a.m4b", &b));
		CHECK(userdata_listen_add(ud, "2026-10-26", LISTEN_BOOK, 60000, "a.m4b"));
		CHECK(userdata_listen_add(ud, "2026-10-27", LISTEN_MUSIC, 30000, NULL));
		CHECK(userdata_listen_add(ud, "2026-10-27", LISTEN_MUSIC, 15000, NULL));
		uint64_t t[3];
		CHECK(userdata_listen_totals(ud, "2026-10-27", t) && t[LISTEN_MUSIC] == 45000 && t[LISTEN_BOOK] == 0);
		CHECK(userdata_listen_totals(ud, "", t) && t[LISTEN_MUSIC] == 45000 && t[LISTEN_BOOK] == 60000);
		CHECK(userdata_book_listened(ud, "a.m4b") == 60000);
		/* A key with no row counts for the day only. */
		CHECK(userdata_listen_add(ud, "2026-10-28", LISTEN_BOOK, 1000, "none.m4b"));
		CHECK(userdata_book_listened(ud, "none.m4b") == 0);
		CHECK(userdata_listen_add(ud, "2026-10-27", LISTEN_PODCAST, 20000, NULL));
		ud_listen_stats_t stats;
		CHECK(userdata_listen_stats(ud, "2026-10-26", "2026-10-28", &stats));
		CHECK(stats.days == 2 && stats.best_ms == 65000 && !strcmp(stats.best_day, "2026-10-27"));
		CHECK(stats.ms[LISTEN_BOOK] == 60000 && stats.ms[LISTEN_MUSIC] == 45000 && stats.ms[LISTEN_PODCAST] == 20000);
		CHECK(userdata_listen_stats(ud, "2026-10-29", "2026-11-01", &stats) && !stats.days && !stats.best_ms);
		CHECK(userdata_listen_totals(ud, "", t) && t[LISTEN_BOOK] == 61000);
		userdata_close(ud);
	}
	ud_env_free(&e);
}

static void test_book_put_keeps_listened(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	if (ud) {
		userdata_book_t b = {.file = "a.m4b", .pos_ms = 5};
		CHECK(userdata_book_put(ud, "a.m4b", &b));
		CHECK(userdata_listen_add(ud, "2026-10-26", LISTEN_BOOK, 60000, "a.m4b"));
		b.pos_ms = 99;
		b.finished = true;
		CHECK(userdata_book_put(ud, "a.m4b", &b));
		CHECK(userdata_book_listened(ud, "a.m4b") == 60000);
		userdata_book_t got;
		CHECK(userdata_book_get(ud, "a.m4b", &got) && got.pos_ms == 99 && got.finished);
		userdata_close(ud);
	}
	ud_env_free(&e);
}

static void test_listen_reset(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	if (ud) {
		userdata_book_t b = {.file = "a.m4b"};
		CHECK(userdata_book_put(ud, "a.m4b", &b));
		CHECK(userdata_listen_add(ud, "2026-10-26", LISTEN_BOOK, 60000, "a.m4b"));
		CHECK(userdata_listen_add(ud, "2026-10-26", LISTEN_MUSIC, 1000, NULL));
		CHECK(userdata_listen_reset(ud));
		uint64_t t[3];
		CHECK(userdata_listen_totals(ud, "", t) && t[0] == 0 && t[1] == 0);
		CHECK(userdata_book_listened(ud, "a.m4b") == 0);
		userdata_close(ud);
	}
	ud_env_free(&e);
}

static ud_show_t show_of(const char *feed, const char *title) {
	ud_show_t s;
	memset(&s, 0, sizeof s);
	snprintf(s.feed, sizeof s.feed, "%s", feed);
	snprintf(s.title, sizeof s.title, "%s", title);
	s.added = 100;
	return s;
}

static ud_episode_t ep_of(const char *guid, const char *title, int64_t published) {
	ud_episode_t e;
	memset(&e, 0, sizeof e);
	snprintf(e.guid, sizeof e.guid, "%s", guid);
	snprintf(e.title, sizeof e.title, "%s", title);
	snprintf(e.url, sizeof e.url, "http://x/%s.mp3", guid);
	e.published = published;
	e.duration_ms = 1000;
	return e;
}

/* Finds the episode with guid in the show; false if none. */
static bool ep_find(userdata_t *ud, int64_t show, const char *guid, ud_episode_t *out) {
	ud_episode_t *v = NULL;
	size_t n = userdata_episodes(ud, show, &v);
	bool found = false;
	for (size_t i = 0; i < n; i++)
		if (strcmp(v[i].guid, guid) == 0) {
			*out = v[i];
			found = true;
		}
	free(v);
	return found;
}

static void test_shows_upsert_by_feed(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	if (ud) {
		ud_show_t s = show_of("http://a/feed", "A"), g;
		int64_t a = userdata_show_put(ud, &s);
		CHECK(a > 0);
		CHECK(userdata_show_set_speed(ud, a, 150));
		snprintf(s.title, sizeof s.title, "A renamed");
		s.added = 999;
		CHECK(userdata_show_put(ud, &s) == a);
		CHECK(userdata_show_get(ud, a, &g) && strcmp(g.title, "A renamed") == 0 && g.added == 100 && g.speed == 150);
		ud_show_t b = show_of("http://b/feed", "B");
		int64_t bid = userdata_show_put(ud, &b);
		CHECK(bid > 0 && bid != a);
		CHECK(!userdata_show_get(ud, 12345, &g));
		CHECK(!userdata_show_set_speed(ud, 12345, 100));
		/* Newest episode first; a show without one last, newest added first. */
		ud_show_t c = show_of("http://c/feed", "C");
		c.added = 500;
		int64_t cid = userdata_show_put(ud, &c);
		ud_episode_t one = ep_of("g", "t", 50), two = ep_of("g", "t", 70);
		CHECK(userdata_episodes_merge(ud, a, &one, 1, 1000, true));
		CHECK(userdata_episodes_merge(ud, bid, &two, 1, 1000, true));
		ud_show_t *v = NULL;
		CHECK(userdata_shows(ud, &v) == 3 && v[0].id == bid && v[1].id == a && v[2].id == cid);
		free(v);
		userdata_close(ud);
	}
	ud_env_free(&e);
}

/* The lookups of downloaded episodes read the index of those alone, not every episode of every feed. */
static void test_episodes_file_index(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_close(ud_open(&e, NULL));
	static const char *const where[] = {"file = ?1 AND file != ''", "file != ''",
										"played = 0 AND file != '' ORDER BY published DESC, id DESC LIMIT 1"};
	sqlite3 *db = NULL;
	CHECK(sqlite3_open(e.db, &db) == SQLITE_OK);
	for (size_t i = 0; i < sizeof where / sizeof *where; i++) {
		char sql[200];
		snprintf(sql, sizeof sql, "EXPLAIN QUERY PLAN SELECT * FROM episodes WHERE %s", where[i]);
		sqlite3_stmt *s = NULL;
		CHECK(sqlite3_prepare_v2(db, sql, -1, &s, NULL) == SQLITE_OK && sqlite3_step(s) == SQLITE_ROW &&
			  strstr((const char *)sqlite3_column_text(s, 3), "episodes_file"));
		sqlite3_finalize(s);
	}
	sqlite3_close(db);
	ud_env_free(&e);
}

static void test_merge_initial_then_new(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	if (ud) {
		ud_show_t s = show_of("http://a/feed", "A");
		int64_t id = userdata_show_put(ud, &s);
		ud_episode_t eps[2] = {ep_of("g1", "One", 10), ep_of("g2", "Two", 20)};
		size_t nw = 9, dl = 9;
		CHECK(userdata_episodes_merge(ud, id, eps, 2, 5000, true));
		ud_episode_t got;
		CHECK(ep_find(ud, id, "g1", &got) && got.found == 0 && got.show == id && got.duration_ms == 1000);
		CHECK(userdata_show_get(ud, id, &s) && s.checked == 0);
		CHECK(userdata_show_counts(ud, id, &nw, &dl) && nw == 0 && dl == 0);
		ud_episode_t more[3] = {ep_of("g3", "Three", 30), eps[1], eps[0]};
		CHECK(userdata_episodes_merge(ud, id, more, 3, 6000, false));
		CHECK(ep_find(ud, id, "g3", &got) && got.found == 6000);
		CHECK(ep_find(ud, id, "g1", &got) && got.found == 0);
		CHECK(userdata_show_get(ud, id, &s) && s.checked == 6000);
		CHECK(userdata_show_counts(ud, id, &nw, &dl) && nw == 1 && dl == 0);
		CHECK(userdata_show_latest(ud, id) == 30 && userdata_show_latest(ud, 4242) == 0);
		CHECK(userdata_downloaded_count(ud) == 0);
		/* Downloaded or played: no longer new. */
		CHECK(ep_find(ud, id, "g3", &got));
		CHECK(userdata_episode_set_file(ud, got.id, "Podcasts/A/x.mp3"));
		CHECK(userdata_show_counts(ud, id, &nw, &dl) && nw == 0 && dl == 1);
		CHECK(userdata_downloaded_count(ud) == 1);
		CHECK(userdata_episode_set_file(ud, got.id, ""));
		CHECK(userdata_episode_set_played(ud, got.id, true, 7000));
		CHECK(userdata_show_counts(ud, id, &nw, &dl) && nw == 0 && dl == 0);
		ud_episode_t *v = NULL;
		CHECK(userdata_episodes(ud, id, &v) == 3 && strcmp(v[0].guid, "g3") == 0 && strcmp(v[2].guid, "g1") == 0);
		free(v);
		CHECK(!userdata_episodes_merge(ud, 4242, more, 3, 6000, false));
		CHECK(!userdata_show_counts(ud, 4242, &nw, &dl));
		userdata_close(ud);
	}
	ud_env_free(&e);
}

static void test_episode_by_file(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	if (ud) {
		ud_show_t s = show_of("http://a/feed", "S");
		int64_t id = userdata_show_put(ud, &s);
		ud_episode_t eps[2] = {ep_of("g1", "One", 10), ep_of("g2", "Two", 20)};
		CHECK(userdata_episodes_merge(ud, id, eps, 2, 5000, false));
		ud_episode_t a, got;
		CHECK(ep_find(ud, id, "g1", &a));
		CHECK(userdata_episode_set_file(ud, a.id, "Podcasts/S/a.mp3"));
		CHECK(userdata_episode_by_file(ud, "Podcasts/S/a.mp3", &got) && got.id == a.id);
		CHECK(!userdata_episode_by_file(ud, "Podcasts/S/A.mp3", &got));
		CHECK(!userdata_episode_by_file(ud, "", &got));
		CHECK(!userdata_episode_by_file(ud, "Podcasts/S/b.mp3", &got));
		userdata_close(ud);
	}
	ud_env_free(&e);
}

static void test_merge_keeps_state(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	if (ud) {
		ud_show_t s = show_of("http://a/feed", "A");
		int64_t id = userdata_show_put(ud, &s);
		ud_episode_t eps[2] = {ep_of("g1", "One", 10), ep_of("g2", "Two", 20)};
		CHECK(userdata_episodes_merge(ud, id, eps, 2, 5000, false));
		ud_episode_t a, b;
		CHECK(ep_find(ud, id, "g1", &a) && ep_find(ud, id, "g2", &b));
		CHECK(userdata_episode_set_file(ud, a.id, "Podcasts/A/one.mp3"));
		CHECK(userdata_episode_set_place(ud, a.id, 4321));
		CHECK(userdata_episode_listened_add(ud, a.id, 1500));
		CHECK(userdata_episode_set_played(ud, b.id, true, 5500));
		snprintf(eps[0].title, sizeof eps[0].title, "One, retitled");
		snprintf(eps[1].title, sizeof eps[1].title, "Two, retitled");
		eps[0].duration_ms = 2000;
		CHECK(userdata_episodes_merge(ud, id, eps, 2, 9000, false));
		CHECK(ep_find(ud, id, "g1", &a) && strcmp(a.title, "One, retitled") == 0 && a.duration_ms == 2000);
		CHECK(strcmp(a.file, "Podcasts/A/one.mp3") == 0 && a.pos_ms == 4321 && a.listened_ms == 1500 && !a.played);
		CHECK(a.found == 5000);
		CHECK(ep_find(ud, id, "g2", &b) && b.played && b.played_at == 5500 && strcmp(b.title, "Two, retitled") == 0);
		userdata_close(ud);
	}
	ud_env_free(&e);
}

static void test_merge_drops_gone_unless_kept(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	if (ud) {
		ud_show_t s = show_of("http://a/feed", "A");
		int64_t id = userdata_show_put(ud, &s);
		ud_episode_t eps[5] = {ep_of("plain", "p", 10), ep_of("file", "f", 20), ep_of("place", "q", 30),
							   ep_of("played", "d", 40), ep_of("stays", "s", 50)};
		CHECK(userdata_episodes_merge(ud, id, eps, 5, 5000, false));
		ud_episode_t x;
		CHECK(ep_find(ud, id, "file", &x) && userdata_episode_set_file(ud, x.id, "Podcasts/A/f.mp3"));
		CHECK(ep_find(ud, id, "place", &x) && userdata_episode_set_place(ud, x.id, 99));
		CHECK(ep_find(ud, id, "played", &x) && userdata_episode_set_played(ud, x.id, true, 1));
		CHECK(userdata_episodes_merge(ud, id, &eps[4], 1, 6000, false));
		CHECK(!ep_find(ud, id, "plain", &x) && !ep_find(ud, id, "played", &x));
		CHECK(ep_find(ud, id, "file", &x) && ep_find(ud, id, "place", &x) && ep_find(ud, id, "stays", &x));
		/* An empty feed drops what it can. */
		CHECK(userdata_episodes_merge(ud, id, NULL, 0, 7000, false));
		ud_episode_t *v = NULL;
		CHECK(userdata_episodes(ud, id, &v) == 2);
		free(v);
		userdata_close(ud);
	}
	ud_env_free(&e);
}

/* A download's path in progress (partial): kept until the file is set, it keeps a gone episode, and a path recorded
 * by one episode is taken for the others, case-insensitively. */
static void test_episode_partial(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	if (ud) {
		ud_show_t s = show_of("http://a/feed", "A");
		int64_t id = userdata_show_put(ud, &s);
		ud_episode_t eps[2] = {ep_of("g1", "One", 10), ep_of("g2", "Two", 20)};
		CHECK(userdata_episodes_merge(ud, id, eps, 2, 5000, false));
		ud_episode_t x, y;
		CHECK(ep_find(ud, id, "g1", &x) && x.partial[0] == '\0');
		CHECK(userdata_episode_set_partial(ud, x.id, "Podcasts/A/One.mp3"));
		CHECK(ep_find(ud, id, "g1", &x) && strcmp(x.partial, "Podcasts/A/One.mp3") == 0 && x.file[0] == '\0');
		CHECK(ep_find(ud, id, "g2", &y));
		CHECK(userdata_path_taken(ud, "podcasts/a/ONE.mp3", y.id));  /* another episode's, in another case */
		CHECK(!userdata_path_taken(ud, "Podcasts/A/One.mp3", x.id)); /* its own */
		CHECK(!userdata_path_taken(ud, "Podcasts/A/Two.mp3", y.id));
		/* a gone episode with a partial stays (its .part is to be found) */
		CHECK(userdata_episodes_merge(ud, id, &eps[1], 1, 6000, false));
		CHECK(ep_find(ud, id, "g1", &x));
		/* the file set clears the partial; the file is taken too */
		CHECK(userdata_episode_set_file(ud, x.id, "Podcasts/A/One.mp3"));
		CHECK(ep_find(ud, id, "g1", &x) && x.partial[0] == '\0' && strcmp(x.file, "Podcasts/A/One.mp3") == 0);
		CHECK(userdata_path_taken(ud, "PODCASTS/A/one.mp3", y.id));
		CHECK(userdata_episode_set_partial(ud, y.id, "Podcasts/A/Two.mp3") && userdata_episode_set_partial(ud, y.id, ""));
		CHECK(ep_find(ud, id, "g2", &y) && y.partial[0] == '\0');
		userdata_close(ud);
	}
	ud_env_free(&e);
}

/* A show's cover that could not be made is kept with the show, and put again with it. */
static void test_show_cover_failed(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	if (ud) {
		ud_show_t s = show_of("http://a/feed", "A"), got;
		snprintf(s.cover_failed, sizeof s.cover_failed, "http://a/huge.png");
		int64_t id = userdata_show_put(ud, &s);
		CHECK(userdata_show_get(ud, id, &got) && strcmp(got.cover_failed, "http://a/huge.png") == 0);
		got.cover_failed[0] = '\0';
		CHECK(userdata_show_put(ud, &got) == id);
		CHECK(userdata_show_get(ud, id, &got) && got.cover_failed[0] == '\0');
		userdata_close(ud);
	}
	ud_env_free(&e);
}

static void test_show_delete_cascades(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	if (ud) {
		ud_show_t s = show_of("http://a/feed", "A"), t = show_of("http://b/feed", "B");
		int64_t a = userdata_show_put(ud, &s), b = userdata_show_put(ud, &t);
		ud_episode_t eps[2] = {ep_of("g1", "One", 10), ep_of("g2", "Two", 20)};
		CHECK(userdata_episodes_merge(ud, a, eps, 2, 5000, false));
		CHECK(userdata_episodes_merge(ud, b, eps, 1, 5000, false));
		CHECK(userdata_show_delete(ud, a));
		CHECK(!userdata_show_get(ud, a, NULL));
		ud_episode_t *v = NULL;
		CHECK(userdata_episodes(ud, a, &v) == 0 && v == NULL);
		CHECK(userdata_episodes(ud, b, &v) == 1);
		free(v);
		userdata_close(ud);
	}
	CHECK(ud_db_int(e.db, "SELECT count(*) FROM episodes") == 1);
	ud_env_free(&e);
}

/* Unsubscribe keeps a show for its downloads: those not downloaded (a partial, a place, nothing) go, the downloaded
 * ones keep their ids and state; a put (a cover) leaves it unsubscribed; subscribed again, a merge brings the rest
 * back; with no download left (or none to begin with) the show goes too. */
static void test_show_unsubscribe_keeps_downloads(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	if (ud) {
		ud_show_t s = show_of("http://a/feed", "A"), t = show_of("http://b/feed", "B"), got;
		int64_t a = userdata_show_put(ud, &s), b = userdata_show_put(ud, &t);
		CHECK(userdata_show_get(ud, a, &got) && got.subscribed);
		ud_episode_t eps[4] = {ep_of("file", "f", 10), ep_of("part", "p", 20), ep_of("place", "q", 30),
							   ep_of("plain", "n", 40)};
		CHECK(userdata_episodes_merge(ud, a, eps, 4, 5000, false));
		CHECK(userdata_episodes_merge(ud, b, eps, 1, 5000, false));
		ud_episode_t f, x;
		CHECK(ep_find(ud, a, "file", &f) && userdata_episode_set_file(ud, f.id, "Podcasts/A/f.mp3"));
		CHECK(userdata_episode_set_place(ud, f.id, 43210) && userdata_episode_listened_add(ud, f.id, 1500));
		CHECK(userdata_episode_set_paused(ud, f.id, 77));
		CHECK(ep_find(ud, a, "part", &x) && userdata_episode_set_partial(ud, x.id, "Podcasts/A/p.mp3"));
		CHECK(ep_find(ud, a, "place", &x) && userdata_episode_set_place(ud, x.id, 99));
		bool kept = false;
		CHECK(userdata_show_unsubscribe(ud, a, &kept) && kept);
		CHECK(userdata_show_get(ud, a, &got) && !got.subscribed);
		ud_episode_t *v = NULL;
		CHECK(userdata_episodes(ud, a, &v) == 1 && v[0].id == f.id && v[0].pos_ms == 43210 && v[0].listened_ms == 1500);
		CHECK(v && v[0].paused_at == 77 && strcmp(v[0].file, "Podcasts/A/f.mp3") == 0);
		free(v);
		CHECK(userdata_episode_continue(ud, &x) && x.id == f.id); /* the Continue card still has it */
		size_t nw = 9, dl = 9;
		CHECK(userdata_show_counts(ud, a, &nw, &dl) && nw == 0 && dl == 1);
		CHECK(userdata_show_put(ud, &got) == a && userdata_show_get(ud, a, &got) && !got.subscribed);
		/* subscribed again: the feed's episodes merged back, the downloaded one as it was */
		CHECK(userdata_show_subscribe(ud, a) && userdata_show_get(ud, a, &got) && got.subscribed);
		CHECK(userdata_episodes_merge(ud, a, eps, 4, 6000, true));
		CHECK(userdata_episodes(ud, a, &v) == 4);
		free(v);
		CHECK(ep_find(ud, a, "file", &x) && x.id == f.id && x.pos_ms == 43210 && x.listened_ms == 1500);
		CHECK(userdata_show_counts(ud, a, &nw, &dl) && nw == 0 && dl == 1);
		/* unsubscribed again, then its last download deleted: the show goes with it */
		CHECK(userdata_show_unsubscribe(ud, a, &kept) && kept);
		CHECK(userdata_episode_set_file(ud, f.id, ""));
		CHECK(userdata_show_unsubscribe(ud, a, &kept) && !kept);
		CHECK(!userdata_show_get(ud, a, NULL) && !userdata_episode_get(ud, f.id, NULL));
		/* no download: gone at once */
		kept = true;
		CHECK(userdata_show_unsubscribe(ud, b, &kept) && !kept && !userdata_show_get(ud, b, NULL));
		CHECK(!userdata_show_unsubscribe(ud, 4242, &kept) && !userdata_show_subscribe(ud, 4242));
		userdata_close(ud);
	}
	CHECK(ud_db_int(e.db, "SELECT count(*) FROM episodes") == 0);
	ud_env_free(&e);
}

/* A show's and its episodes' ids are never used again once they are gone (the player's "pod:<id>" outlives its row:
 * a show deleted, with its files kept, by a build before unsubscribing kept a show for its downloads). */
static void test_ids_not_reused(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	if (ud) {
		ud_show_t s = show_of("http://a/feed", "A"), t = show_of("http://b/feed", "B");
		int64_t a = userdata_show_put(ud, &s);
		ud_episode_t eps[2] = {ep_of("g1", "One", 10), ep_of("g2", "Two", 20)}, x;
		CHECK(userdata_episodes_merge(ud, a, eps, 2, 5000, false));
		CHECK(ep_find(ud, a, "g2", &x));
		int64_t last = x.id;
		CHECK(userdata_show_delete(ud, a));
		int64_t b = userdata_show_put(ud, &t);
		CHECK(b > a);
		CHECK(userdata_episodes_merge(ud, b, eps, 2, 5000, false));
		CHECK(ep_find(ud, b, "g1", &x) && x.id > last);
		CHECK(ep_find(ud, b, "g2", &x) && x.id > last);
		userdata_close(ud);
	}
	ud_env_free(&e);
}

static void test_episode_continue(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	if (ud) {
		ud_show_t s = show_of("http://a/feed", "A");
		int64_t id = userdata_show_put(ud, &s);
		ud_episode_t eps[3] = {ep_of("g1", "One", 10), ep_of("g2", "Two", 20), ep_of("g3", "Three", 30)};
		CHECK(userdata_episodes_merge(ud, id, eps, 3, 5000, false));
		ud_episode_t a, b, c, got;
		CHECK(ep_find(ud, id, "g1", &a) && ep_find(ud, id, "g2", &b) && ep_find(ud, id, "g3", &c));
		CHECK(!userdata_episode_continue(ud, &got));
		CHECK(userdata_episode_set_place(ud, a.id, 31000)); /* not downloaded */
		CHECK(!userdata_episode_continue(ud, &got));
		CHECK(userdata_episode_set_file(ud, a.id, "a.mp3") && userdata_episode_set_file(ud, b.id, "b.mp3"));
		CHECK(userdata_episode_continue(ud, &got) && got.id == a.id && got.pos_ms == 31000);
		CHECK(userdata_episode_set_place(ud, b.id, UD_EPISODE_BEGUN_MS - 1)); /* set last, but hardly begun */
		CHECK(userdata_episode_continue(ud, &got) && got.id == a.id);
		CHECK(userdata_show_continue(ud, id, &got) && got.id == a.id);
		CHECK(userdata_episode_set_place(ud, b.id, UD_EPISODE_BEGUN_MS)); /* set last */
		CHECK(userdata_episode_continue(ud, &got) && got.id == b.id);
		/* One show's: another show's place, set later, is not its. */
		ud_show_t s2 = show_of("http://b/feed", "B");
		int64_t id2 = userdata_show_put(ud, &s2);
		ud_episode_t other = ep_of("h1", "Other", 40), o;
		CHECK(userdata_episodes_merge(ud, id2, &other, 1, 5000, false) && ep_find(ud, id2, "h1", &o));
		CHECK(!userdata_show_continue(ud, id2, &got) && !userdata_show_continue(ud, 0, &got));
		CHECK(userdata_episode_set_file(ud, o.id, "o.mp3") && userdata_episode_set_place(ud, o.id, 33000));
		CHECK(userdata_episode_continue(ud, &got) && got.id == o.id);
		CHECK(userdata_show_continue(ud, id2, &got) && got.id == o.id);
		CHECK(userdata_show_continue(ud, id, &got) && got.id == b.id && got.pos_ms == UD_EPISODE_BEGUN_MS);
		CHECK(userdata_episode_set_place(ud, o.id, 0));
		CHECK(userdata_episode_set_played(ud, b.id, true, 8000));
		CHECK(userdata_episode_get(ud, b.id, &got) && got.played && got.pos_ms == 0 && got.played_at == 8000);
		CHECK(userdata_episode_continue(ud, &got) && got.id == a.id);
		CHECK(userdata_episode_set_played(ud, b.id, false, 9000));
		CHECK(userdata_episode_get(ud, b.id, &got) && !got.played && got.played_at == 0);
		CHECK(userdata_episode_set_place(ud, a.id, 0));
		CHECK(!userdata_episode_continue(ud, &got));
		CHECK(!userdata_episode_set_place(ud, 4242, 5) && !userdata_episode_set_file(ud, 4242, "x"));
		userdata_close(ud);
	}
	ud_env_free(&e);
}

/* The Control Panel's New episodes: the newest downloaded, unplayed episode of any show, and how many such. */
static void test_episode_newest(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	if (ud) {
		ud_show_t s = show_of("http://a/feed", "A"), t = show_of("http://b/feed", "B");
		int64_t id = userdata_show_put(ud, &s), id2 = userdata_show_put(ud, &t);
		ud_episode_t eps[3] = {ep_of("g1", "One", 10), ep_of("g2", "Two", 20), ep_of("g3", "Three", 30)};
		ud_episode_t eps2[1] = {ep_of("h1", "Other", 15)};
		CHECK(userdata_episodes_merge(ud, id, eps, 3, 5000, false));
		CHECK(userdata_episodes_merge(ud, id2, eps2, 1, 5000, false));
		ud_episode_t a, b, c, h, got;
		size_t n = 99;
		CHECK(ep_find(ud, id, "g1", &a) && ep_find(ud, id, "g2", &b) && ep_find(ud, id, "g3", &c));
		CHECK(ep_find(ud, id2, "h1", &h));
		CHECK(!userdata_episode_newest(ud, &got, &n) && n == 0); /* none downloaded */
		CHECK(userdata_episode_set_file(ud, a.id, "a.mp3") && userdata_episode_set_file(ud, b.id, "b.mp3"));
		CHECK(userdata_episode_set_file(ud, h.id, "h.mp3"));
		CHECK(userdata_episode_newest(ud, &got, &n) && got.id == b.id && n == 3);
		CHECK(userdata_episode_set_played(ud, b.id, true, 8000));
		CHECK(userdata_episode_newest(ud, &got, &n) && got.id == h.id && got.show == id2 && n == 2);
		CHECK(userdata_episode_newest(ud, NULL, NULL));
		userdata_close(ud);
	}
	ud_env_free(&e);
}

static void test_listen_podcast_kind(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	if (ud) {
		uint64_t t[3];
		CHECK(userdata_listen_add(ud, "2026-10-26", LISTEN_PODCAST, 5000, NULL));
		CHECK(userdata_listen_add(ud, "2026-10-27", LISTEN_PODCAST, 7000, NULL));
		CHECK(userdata_listen_add(ud, "2026-10-27", LISTEN_MUSIC, 100, NULL));
		CHECK(userdata_listen_totals(ud, "2026-10-27", t) && t[LISTEN_PODCAST] == 7000 && t[LISTEN_MUSIC] == 100 &&
			  t[LISTEN_BOOK] == 0);
		CHECK(userdata_listen_totals(ud, "", t) && t[LISTEN_PODCAST] == 12000);
		CHECK(!userdata_listen_add(ud, "2026-10-27", (listen_kind_t)3, 1, NULL));
		userdata_close(ud);
	}
	ud_env_free(&e);
}

/* An episodes table from before episodes.paused_at gains it at open (0 for the rows there); the setter stores it. */
static void test_episode_paused_at(void) {
	ud_env_t e;
	ud_env_init(&e);
	CHECK(mkdir(e.dir, 0755) == 0);
	sqlite3 *db = NULL;
	CHECK(sqlite3_open(e.db, &db) == SQLITE_OK);
	CHECK(sqlite3_exec(db,
					   "CREATE TABLE favourites(path TEXT PRIMARY KEY, added INTEGER NOT NULL);"
					   "CREATE TABLE favourite_albums(identity TEXT PRIMARY KEY, added INTEGER NOT NULL);"
					   "CREATE TABLE books(key TEXT PRIMARY KEY, file TEXT NOT NULL, pos_ms INTEGER NOT NULL,"
					   " paused_at INTEGER NOT NULL, finished INTEGER NOT NULL DEFAULT 0, played_at INTEGER NOT NULL,"
					   " listened_ms INTEGER NOT NULL DEFAULT 0);"
					   "CREATE TABLE plays(path TEXT PRIMARY KEY, count INTEGER NOT NULL, last INTEGER NOT NULL);"
					   "CREATE INDEX plays_last ON plays(last);"
					   "CREATE TABLE episodes(id INTEGER PRIMARY KEY, show INTEGER NOT NULL, guid TEXT NOT NULL,"
					   " title TEXT NOT NULL, url TEXT NOT NULL, file TEXT NOT NULL DEFAULT '', published INTEGER NOT NULL,"
					   " found INTEGER NOT NULL, played_at INTEGER NOT NULL DEFAULT 0, duration_ms INTEGER NOT NULL,"
					   " size INTEGER NOT NULL, pos_ms INTEGER NOT NULL DEFAULT 0, listened_ms INTEGER NOT NULL DEFAULT 0,"
					   " played INTEGER NOT NULL DEFAULT 0, placed INTEGER NOT NULL DEFAULT 0, UNIQUE(show, guid));"
					   "INSERT INTO episodes(id, show, guid, title, url, published, found, duration_ms, size, pos_ms)"
					   " VALUES(7, 1, 'g', 'T', 'u', 1, 1, 1000, 1, 500);"
					   "PRAGMA user_version = 2;",
					   NULL, NULL, NULL) == SQLITE_OK);
	sqlite3_close(db);
	bool renamed = true;
	userdata_t *ud = ud_open(&e, &renamed);
	CHECK(ud && !renamed);
	if (ud) {
		ud_episode_t got;
		CHECK(userdata_episode_get(ud, 7, &got) && got.pos_ms == 500 && got.paused_at == 0);
		CHECK(userdata_episode_set_paused(ud, 7, 1700000000));
		CHECK(userdata_episode_get(ud, 7, &got) && got.paused_at == 1700000000);
		CHECK(!userdata_episode_set_paused(ud, 4242, 1));
		userdata_close(ud);
	}
	CHECK(ud_db_int(e.db, "PRAGMA user_version") == 2);
	ud_env_free(&e);
}

/* Bookmarks: per key, in the table ensure_additions makes; an episode's go with it. */
typedef struct {
	size_t n;
	ud_bookmark_t got[8];
} bm_list_t;

static void bm_collect(void *ctx, const ud_bookmark_t *b) {
	bm_list_t *l = ctx;
	if (l->n < 8)
		l->got[l->n++] = *b;
}

static size_t bm_count(userdata_t *ud, const char *key, bm_list_t *l) {
	memset(l, 0, sizeof *l);
	CHECK(userdata_bookmark_each(ud, key, bm_collect, l));
	return l->n;
}

static void test_bookmarks_roundtrip(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	if (ud) {
		CHECK(userdata_bookmark_add(ud, "a.m4b", "A/01.m4b", 1000, 100));
		CHECK(userdata_bookmark_add(ud, "a.m4b", "A/02.m4b", 2000, 200));
		CHECK(userdata_bookmark_add(ud, "a.m4b", "A/02.m4b", 3000, 300));
		CHECK(userdata_bookmark_add(ud, "b.m4b", "B/01.m4b", 4000, 400));
		bm_list_t l;
		CHECK(bm_count(ud, "a.m4b", &l) == 3);
		int64_t victim = 0;
		for (size_t i = 0; i < l.n; i++) {
			const ud_bookmark_t *b = &l.got[i];
			bool ok = (strcmp(b->file, "A/01.m4b") == 0 && b->pos_ms == 1000 && b->added == 100) ||
					  (strcmp(b->file, "A/02.m4b") == 0 && b->pos_ms == 2000 && b->added == 200) ||
					  (strcmp(b->file, "A/02.m4b") == 0 && b->pos_ms == 3000 && b->added == 300);
			CHECK(ok && b->id > 0);
			if (b->pos_ms == 2000)
				victim = b->id;
		}
		CHECK(victim > 0 && userdata_bookmark_delete(ud, victim));
		CHECK(bm_count(ud, "a.m4b", &l) == 2);
		for (size_t i = 0; i < l.n; i++)
			CHECK(l.got[i].id != victim);
		CHECK(bm_count(ud, "b.m4b", &l) == 1 && l.got[0].pos_ms == 4000);
		CHECK(userdata_bookmark_delete(ud, 9999));
		CHECK(bm_count(ud, "a.m4b", &l) == 2);
		userdata_close(ud);
	}
	ud_env_free(&e);
}

static void test_bookmarks_added_to_old_db(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	CHECK(ud != NULL);
	if (ud)
		userdata_close(ud);
	sqlite3 *db = NULL;
	CHECK(sqlite3_open(e.db, &db) == SQLITE_OK);
	CHECK(sqlite3_exec(db, "DROP TABLE bookmarks; DROP TRIGGER episode_bookmarks;", NULL, NULL, NULL) == SQLITE_OK);
	sqlite3_close(db);
	ud = ud_open(&e, NULL);
	if (ud) {
		bm_list_t l;
		CHECK(userdata_bookmark_add(ud, "a.m4b", "A/01.m4b", 1000, 100));
		CHECK(bm_count(ud, "a.m4b", &l) == 1 && l.got[0].pos_ms == 1000);
		userdata_close(ud);
	}
	CHECK(ud_db_int(e.db, "PRAGMA user_version") == 2);
	ud_env_free(&e);
}

static void test_bookmarks_episode_trigger(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	if (ud) {
		ud_show_t s = show_of("http://a/feed", "A");
		int64_t id = userdata_show_put(ud, &s);
		ud_episode_t eps[2] = {ep_of("g1", "One", 10), ep_of("g2", "Two", 20)};
		CHECK(userdata_episodes_merge(ud, id, eps, 2, 5000, false));
		ud_episode_t a, b;
		CHECK(ep_find(ud, id, "g1", &a) && ep_find(ud, id, "g2", &b));
		char k1[32], k2[32];
		snprintf(k1, sizeof k1, "pod:%lld", (long long)a.id);
		snprintf(k2, sizeof k2, "pod:%lld", (long long)b.id);
		CHECK(userdata_bookmark_add(ud, k1, "", 1000, 1));
		CHECK(userdata_bookmark_add(ud, k2, "", 2000, 2));
		CHECK(userdata_bookmark_add(ud, "x.m4b", "X/01.m4b", 3000, 3));
		bm_list_t l;
		CHECK(bm_count(ud, k1, &l) == 1 && bm_count(ud, k2, &l) == 1);
		CHECK(userdata_show_delete(ud, id));
		CHECK(bm_count(ud, k1, &l) == 0);
		CHECK(bm_count(ud, k2, &l) == 0);
		CHECK(bm_count(ud, "x.m4b", &l) == 1);
		userdata_close(ud);
	}
	ud_env_free(&e);
}

/* Plays waiting for Last.fm: oldest first, removed by id, cleared. */
static ud_scrobble_t scrobble(const char *title, int64_t started) {
	ud_scrobble_t r;
	memset(&r, 0, sizeof r);
	snprintf(r.artist, sizeof r.artist, "Artist");
	snprintf(r.title, sizeof r.title, "%s", title);
	snprintf(r.album, sizeof r.album, "Album");
	r.started = started;
	r.duration_s = 200;
	return r;
}

static void test_scrobbles_add_oldest_remove_clear(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	if (ud) {
		const char *titles[3] = {"one", "two", "three"};
		for (int i = 0; i < 3; i++) {
			ud_scrobble_t s = scrobble(titles[i], 1000 + i);
			s.id = 99; /* ignored */
			int dropped = -1;
			CHECK(userdata_scrobble_add(ud, &s, &dropped));
			CHECK(dropped == 0);
		}
		CHECK(userdata_scrobbles_count(ud) == 3);
		ud_scrobble_t got[5];
		CHECK(userdata_scrobbles_oldest(ud, got, 5) == 3);
		CHECK(got[0].id < got[1].id && got[1].id < got[2].id);
		CHECK(strcmp(got[0].title, "one") == 0 && strcmp(got[2].title, "three") == 0);
		CHECK(strcmp(got[1].artist, "Artist") == 0 && strcmp(got[1].album, "Album") == 0);
		CHECK(got[1].started == 1001 && got[1].duration_s == 200);
		CHECK(userdata_scrobbles_oldest(ud, got, 2) == 2); /* cap */
		int64_t ids[2] = {got[0].id, got[1].id};
		CHECK(userdata_scrobbles_remove(ud, ids, 2));
		CHECK(userdata_scrobbles_count(ud) == 1);
		CHECK(userdata_scrobbles_oldest(ud, got, 5) == 1 && strcmp(got[0].title, "three") == 0);
		CHECK(userdata_scrobbles_remove(ud, NULL, 0));
		CHECK(userdata_scrobbles_count(ud) == 1);
		CHECK(userdata_scrobbles_clear(ud));
		CHECK(userdata_scrobbles_count(ud) == 0);
		CHECK(userdata_scrobbles_oldest(ud, got, 5) == 0);
		userdata_close(ud);
	}
	ud_env_free(&e);
}

/* The oldest go over UD_SCROBBLES_MAX. */
static void test_scrobbles_cap(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	if (ud) {
		char title[16];
		for (int i = 0; i <= UD_SCROBBLES_MAX; i++) {
			snprintf(title, sizeof title, "t%d", i);
			ud_scrobble_t s = scrobble(title, i);
			int dropped = -1;
			CHECK(userdata_scrobble_add(ud, &s, &dropped));
			CHECK(dropped == (i == UD_SCROBBLES_MAX ? 1 : 0));
		}
		CHECK(userdata_scrobbles_count(ud) == UD_SCROBBLES_MAX);
		ud_scrobble_t got[1];
		CHECK(userdata_scrobbles_oldest(ud, got, 1) == 1 && strcmp(got[0].title, "t1") == 0);
		userdata_close(ud);
	}
	ud_env_free(&e);
}

/* A file made without the table gets it at open, and stays version 2. */
static void test_scrobbles_upgrade(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	if (ud) userdata_close(ud);
	sqlite3 *db = NULL;
	CHECK(sqlite3_open(e.db, &db) == SQLITE_OK);
	CHECK(sqlite3_exec(db, "DROP TABLE scrobbles", NULL, NULL, NULL) == SQLITE_OK);
	sqlite3_close(db);
	CHECK(ud_db_int(e.db, "SELECT count(*) FROM sqlite_schema WHERE name = 'scrobbles'") == 0);
	for (int pass = 0; pass < 2; pass++) {
		bool renamed = true;
		ud = ud_open(&e, &renamed);
		CHECK(!renamed);
		if (ud) {
			ud_scrobble_t s = scrobble("x", 5);
			CHECK(userdata_scrobble_add(ud, &s, NULL));
			CHECK(userdata_scrobbles_count(ud) == (size_t)pass + 1); /* the first pass's play is kept */
			userdata_close(ud);
		}
		CHECK(ud_db_int(e.db, "PRAGMA user_version") == 2);
		CHECK(ud_db_int(e.db, "SELECT count(*) FROM sqlite_schema WHERE name = 'scrobbles'") == 1);
	}
	ud_env_free(&e);
}

/* Saved radio stations. */
static ud_station_t station(int i) {
	ud_station_t r;
	memset(&r, 0, sizeof r);
	r.id = 99; /* ignored */
	snprintf(r.uuid, sizeof r.uuid, "uuid-%d", i);
	snprintf(r.name, sizeof r.name, "Station %d", i);
	snprintf(r.url, sizeof r.url, "http://example.com/%d", i);
	snprintf(r.codec, sizeof r.codec, "MP3");
	snprintf(r.country, sizeof r.country, "Netherlands");
	snprintf(r.favicon, sizeof r.favicon, "http://example.com/%d.png", i);
	r.bitrate = 128 + i;
	return r;
}

static void test_stations_add_get_remove(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	if (ud) {
		ud_station_t got[4];
		CHECK(userdata_stations(ud, got, 4) == 0);
		for (int i = 0; i < 3; i++) {
			ud_station_t s = station(i);
			CHECK(userdata_station_add(ud, &s));
			CHECK(s.position == i && s.id != 99);
		}
		ud_station_t again = station(1);
		CHECK(!userdata_station_add(ud, &again)); /* the same uuid */
		ud_station_t none = station(7);
		none.uuid[0] = '\0';
		CHECK(!userdata_station_add(ud, &none));
		CHECK(userdata_stations(ud, got, 4) == 3);
		CHECK(strcmp(got[0].uuid, "uuid-0") == 0 && strcmp(got[2].uuid, "uuid-2") == 0);
		CHECK(strcmp(got[1].name, "Station 1") == 0 && strcmp(got[1].url, "http://example.com/1") == 0);
		CHECK(strcmp(got[1].codec, "MP3") == 0 && strcmp(got[1].country, "Netherlands") == 0);
		CHECK(strcmp(got[1].favicon, "http://example.com/1.png") == 0 && got[1].bitrate == 129);
		CHECK(got[0].position == 0 && got[1].position == 1 && got[2].position == 2);
		CHECK(userdata_stations(ud, got, 2) == 2); /* cap */
		ud_station_t one;
		CHECK(userdata_station_get(ud, "uuid-2", &one) && strcmp(one.name, "Station 2") == 0 && one.position == 2);
		CHECK(!userdata_station_get(ud, "nope", &one));
		CHECK(userdata_station_get(ud, "uuid-2", NULL));
		/* removing closes the gap */
		CHECK(!userdata_station_remove(ud, "nope"));
		CHECK(userdata_station_remove(ud, "uuid-0"));
		CHECK(userdata_stations(ud, got, 4) == 2);
		CHECK(strcmp(got[0].uuid, "uuid-1") == 0 && got[0].position == 0);
		CHECK(strcmp(got[1].uuid, "uuid-2") == 0 && got[1].position == 1);
		ud_station_t s = station(3);
		CHECK(userdata_station_add(ud, &s) && s.position == 2); /* at the end */
		CHECK(userdata_station_add(ud, &(ud_station_t){.id = 0}) == false);
		userdata_close(ud);
	}
	ud_env_free(&e);
}

static void test_stations_cap(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	if (ud) {
		for (int i = 0; i < UD_STATIONS_MAX; i++) {
			ud_station_t s = station(i);
			CHECK(userdata_station_add(ud, &s));
		}
		ud_station_t extra = station(UD_STATIONS_MAX);
		CHECK(!userdata_station_add(ud, &extra)); /* the 201st */
		static ud_station_t all[UD_STATIONS_MAX + 1];
		CHECK(userdata_stations(ud, all, UD_STATIONS_MAX + 1) == UD_STATIONS_MAX);
		CHECK(userdata_station_remove(ud, "uuid-5"));
		CHECK(userdata_station_add(ud, &extra)); /* room again */
		userdata_close(ud);
	}
	ud_env_free(&e);
}

static void test_stations_order(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	if (ud) {
		for (int i = 0; i < 3; i++) {
			ud_station_t s = station(i);
			CHECK(userdata_station_add(ud, &s));
		}
		ud_station_t got[3];
		const char *good[3] = {"uuid-2", "uuid-0", "uuid-1"};
		CHECK(userdata_stations_order(ud, good, 3));
		CHECK(userdata_stations(ud, got, 3) == 3);
		CHECK(strcmp(got[0].uuid, "uuid-2") == 0 && strcmp(got[1].uuid, "uuid-0") == 0 && strcmp(got[2].uuid, "uuid-1") == 0);
		CHECK(got[0].position == 0 && got[2].position == 2);
		/* anything but exactly the saved ones changes nothing */
		const char *missing[2] = {"uuid-1", "uuid-2"};
		const char *extra[4] = {"uuid-1", "uuid-2", "uuid-0", "uuid-9"};
		const char *unknown[3] = {"uuid-1", "uuid-2", "uuid-9"};
		const char *twice[3] = {"uuid-1", "uuid-1", "uuid-2"};
		CHECK(!userdata_stations_order(ud, missing, 2));
		CHECK(!userdata_stations_order(ud, extra, 4));
		CHECK(!userdata_stations_order(ud, unknown, 3));
		CHECK(!userdata_stations_order(ud, twice, 3));
		CHECK(!userdata_stations_order(ud, NULL, 0));
		CHECK(userdata_stations(ud, got, 3) == 3);
		CHECK(strcmp(got[0].uuid, "uuid-2") == 0 && strcmp(got[1].uuid, "uuid-0") == 0 && strcmp(got[2].uuid, "uuid-1") == 0);
		userdata_close(ud);
	}
	ud_env_free(&e);
}

/* A file made without the table gets it at open, with its stations kept, and stays version 2. */
static void test_stations_upgrade(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	if (ud) userdata_close(ud);
	sqlite3 *db = NULL;
	CHECK(sqlite3_open(e.db, &db) == SQLITE_OK);
	CHECK(sqlite3_exec(db, "DROP TABLE stations", NULL, NULL, NULL) == SQLITE_OK);
	sqlite3_close(db);
	CHECK(ud_db_int(e.db, "SELECT count(*) FROM sqlite_schema WHERE name = 'stations'") == 0);
	for (int pass = 0; pass < 2; pass++) {
		bool renamed = true;
		ud = ud_open(&e, &renamed);
		CHECK(!renamed);
		if (ud) {
			ud_station_t s = station(pass);
			CHECK(userdata_station_add(ud, &s));
			ud_station_t got[3];
			CHECK(userdata_stations(ud, got, 3) == (size_t)pass + 1);
			userdata_close(ud);
		}
		CHECK(ud_db_int(e.db, "PRAGMA user_version") == 2);
		CHECK(ud_db_int(e.db, "SELECT count(*) FROM sqlite_schema WHERE name = 'stations'") == 1);
	}
	ud_env_free(&e);
}

/* A stations table from before the website column: it gains homepage (its rows read ""), and a new station keeps its
 * website. */
static void test_stations_homepage(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	if (ud) userdata_close(ud);
	sqlite3 *db = NULL;
	CHECK(sqlite3_open(e.db, &db) == SQLITE_OK);
	CHECK(sqlite3_exec(db,
						"DROP TABLE stations;"
						"CREATE TABLE stations(id INTEGER PRIMARY KEY, uuid TEXT NOT NULL UNIQUE, name TEXT NOT NULL,"
						" url TEXT NOT NULL, codec TEXT NOT NULL, bitrate INTEGER NOT NULL, country TEXT NOT NULL,"
						" favicon TEXT NOT NULL, position INTEGER NOT NULL);"
						"INSERT INTO stations(uuid, name, url, codec, bitrate, country, favicon, position)"
						" VALUES('old', 'Old FM', 'http://old', 'MP3', 128, 'NL', '', 0);",
						NULL, NULL, NULL) == SQLITE_OK);
	sqlite3_close(db);
	ud = ud_open(&e, NULL);
	CHECK(ud != NULL);
	if (ud) {
		ud_station_t got;
		memset(&got, 0x55, sizeof got);
		CHECK(userdata_station_get(ud, "old", &got) && strcmp(got.name, "Old FM") == 0 && got.homepage[0] == '\0');
		ud_station_t s = station(1);
		snprintf(s.homepage, sizeof s.homepage, "https://one.example/listen");
		CHECK(userdata_station_add(ud, &s));
		CHECK(userdata_station_get(ud, s.uuid, &got) && strcmp(got.homepage, "https://one.example/listen") == 0);
		ud_station_t all[3];
		CHECK(userdata_stations(ud, all, 3) == 2 && strcmp(all[1].homepage, "https://one.example/listen") == 0);
		userdata_close(ud);
	}
	CHECK(ud_db_int(e.db, "PRAGMA user_version") == 2);
	ud_env_free(&e);
}

/* --- play_log and the recap queries --------------------------------------------- */

static void ud_exec(const ud_env_t *e, const char *sql) {
	sqlite3 *db = NULL;
	CHECK(sqlite3_open(e->db, &db) == SQLITE_OK && sqlite3_exec(db, sql, NULL, NULL, NULL) == SQLITE_OK);
	sqlite3_close(db);
}

static ud_play_t make_play(const char *day, const char *title, const char *artist, const char *album) {
	ud_play_t p;
	memset(&p, 0, sizeof p);
	snprintf(p.day, sizeof p.day, "%s", day);
	snprintf(p.title, sizeof p.title, "%s", title);
	snprintf(p.artist, sizeof p.artist, "%s", artist);
	snprintf(p.album, sizeof p.album, "%s", album);
	snprintf(p.album_identity, sizeof p.album_identity, "%s|%s", artist, album);
	p.duration_ms = 180000;
	return p;
}

/* A logged play of rel on day (at = noon UTC of it, plus n seconds). */
static void log_play(userdata_t *ud, const char *rel, const char *day, int n, const char *artist, const char *album) {
	struct tm tm = {0};
	CHECK(sscanf(day, "%d-%d-%d", &tm.tm_year, &tm.tm_mon, &tm.tm_mday) == 3);
	tm.tm_year -= 1900;
	tm.tm_mon -= 1;
	tm.tm_hour = 12;
	ud_play_t p = make_play(day, rel, artist, album);
	CHECK(userdata_played(ud, rel, (int64_t)timegm(&tm) + n, &p));
}

static void test_play_log_table_added(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	userdata_close(ud);
	ud_exec(&e, "DROP TABLE play_log");
	CHECK(ud_db_int(e.db, "SELECT count(*) FROM sqlite_schema WHERE name = 'play_log'") == 0);
	ud = ud_open(&e, NULL);
	userdata_close(ud);
	CHECK(ud_db_int(e.db, "SELECT count(*) FROM sqlite_schema WHERE name IN ('play_log', 'play_log_day')") == 2);
	CHECK(ud_db_int(e.db, "PRAGMA user_version") == 2);
	ud_env_free(&e);
}

static void test_play_log_with_plays(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	ud_play_t p = make_play("2025-10-09", "Song", "Artist", "Album");
	CHECK(userdata_played(ud, "A/a.flac", 1760000000, &p));
	CHECK(userdata_play_count(ud, "A/a.flac") == 1);
	CHECK(ud_db_int(e.db, "SELECT count(*) FROM play_log WHERE at = 1760000000 AND day = '2025-10-09' AND"
						  " path = 'A/a.flac' AND title = 'Song' AND artist = 'Artist' AND album = 'Album' AND"
						  " album_identity = 'Artist|Album' AND duration_ms = 180000") == 1);
	CHECK(ud_db_int(e.db, "SELECT count(*) FROM play_log") == 1);
	userdata_close(ud);
	ud_env_free(&e);
}

static void test_play_log_clock_unset(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	ud_play_t p = make_play("1970-01-01", "Song", "Artist", "Album");
	CHECK(userdata_played(ud, "a.flac", 1000, &p));
	CHECK(userdata_play_count(ud, "a.flac") == 1);
	CHECK(ud_db_int(e.db, "SELECT count(*) FROM play_log") == 0);
	userdata_close(ud);
	ud_env_free(&e);
}

static void test_play_log_with_plays_atomic(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	ud_exec(&e, "CREATE TRIGGER nolog BEFORE INSERT ON play_log BEGIN SELECT RAISE(ABORT, 'no'); END");
	ud_play_t p = make_play("2025-10-09", "Song", "Artist", "Album");
	CHECK(!userdata_played(ud, "a.flac", 1760000000, &p));
	CHECK(userdata_play_count(ud, "a.flac") == 0);
	userdata_close(ud);
	ud_env_free(&e);
}

static void test_play_log_clear(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	log_play(ud, "a.flac", "2025-10-09", 0, "Artist", "Album");
	CHECK(ud_db_int(e.db, "SELECT count(*) FROM play_log") == 1);
	CHECK(userdata_has_play_log(ud));
	CHECK(userdata_clear_plays(ud));
	CHECK(!userdata_has_play_log(ud));
	CHECK(ud_db_int(e.db, "SELECT count(*) FROM play_log") == 0 && ud_db_int(e.db, "SELECT count(*) FROM plays") == 0);
	userdata_close(ud);
	ud_env_free(&e);
}

static void test_play_log_kept_on_forget(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	char root[160], dir[200];
	snprintf(root, sizeof root, "%s/root", e.tmp);
	snprintf(dir, sizeof dir, "%s/d", root);
	CHECK(mkdir(root, 0755) == 0 && mkdir(dir, 0755) == 0);
	log_play(ud, "d/gone.flac", "2025-10-09", 0, "Artist", "Album");
	CHECK(userdata_forget_prefix(ud, root, "d", NULL, 0));
	CHECK(userdata_play_count(ud, "d/gone.flac") == 0);
	CHECK(ud_db_int(e.db, "SELECT count(*) FROM play_log WHERE path = 'd/gone.flac'") == 1);
	/* A new track at the same path has its own count. Resetting the old day must not subtract from it. */
	log_play(ud, "d/gone.flac", "2025-10-11", 0, "New artist", "New album");
	CHECK(userdata_listen_reset_range(ud, "2025-10-09", "2025-10-10"));
	CHECK(userdata_play_count(ud, "d/gone.flac") == 1);
	CHECK(ud_db_int(e.db, "SELECT count(*) FROM play_log WHERE path='d/gone.flac'") == 1);
	userdata_close(ud);
	ud_env_free(&e);
}

/* --- the year's data and recap_covers --------------------------------------------- */

static void test_recap_year_months(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	const uint64_t h = 3600000;
	CHECK(userdata_listen_add(ud, "2026-03-04", LISTEN_MUSIC, 2 * h, NULL));
	CHECK(userdata_listen_add(ud, "2026-08-10", LISTEN_MUSIC, 5 * h, NULL));
	CHECK(userdata_listen_add(ud, "2026-08-10", LISTEN_BOOK, 9 * h, "bk"));
	for (int i = 0; i < 3; i++)
		log_play(ud, "x.flac", "2026-03-04", i, "A", "AA");
	log_play(ud, "y.flac", "2026-03-20", 0, "A", "AA");
	log_play(ud, "y.flac", "2026-08-10", 0, "A", "AA");
	log_play(ud, "y.flac", "2026-08-11", 0, "A", "AA");
	static ud_recap_year_t y;
	CHECK(userdata_recap_year(ud, "2026-01-01", "2027-01-01", &y));
	CHECK(y.month_ms[2] == 2 * h && y.month_ms[7] == 5 * h && y.month_ms[0] == 0);
	CHECK(strcmp(y.month_top[2].path, "x.flac") == 0 && y.month_top[2].plays == 3);
	CHECK(strcmp(y.month_top[2].title, "x.flac") == 0 && strcmp(y.month_top[2].artist, "A") == 0 &&
		  strcmp(y.month_top[2].album_identity, "A|AA") == 0 && y.month_top[2].last > 0);
	CHECK(strcmp(y.month_top[7].path, "y.flac") == 0 && y.month_top[7].plays == 2);
	CHECK(y.month_top[0].plays == 0);
	userdata_close(ud);
	ud_env_free(&e);
}

static void test_recap_year_month_tie(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	log_play(ud, "a.flac", "2026-05-02", 0, "A", "AA");
	log_play(ud, "a.flac", "2026-05-02", 1, "A", "AA");
	log_play(ud, "b.flac", "2026-05-03", 0, "A", "AA");
	log_play(ud, "b.flac", "2026-05-03", 1, "A", "AA");
	static ud_recap_year_t y;
	CHECK(userdata_recap_year(ud, "2026-01-01", "2027-01-01", &y));
	CHECK(strcmp(y.month_top[4].path, "b.flac") == 0 && y.month_top[4].plays == 2);
	userdata_close(ud);
	ud_env_free(&e);
}

/* A month's top album is ranked as albums are, not the #1 song's album. */
static void test_recap_year_month_album(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	for (int i = 0; i < 2; i++) {
		log_play(ud, "a.flac", "2026-03-02", i, "A", "X");
		log_play(ud, "b.flac", "2026-03-03", i, "A", "X");
	}
	for (int i = 0; i < 3; i++)
		log_play(ud, "c.flac", "2026-03-04", i, "B", "Y");
	static ud_recap_year_t y;
	CHECK(userdata_recap_year(ud, "2026-01-01", "2027-01-01", &y));
	CHECK(strcmp(y.month_top[2].path, "c.flac") == 0 && strcmp(y.month_top[2].album_identity, "B|Y") == 0);
	CHECK(strcmp(y.month_album[2], "A|X") == 0);
	CHECK(y.month_album[0][0] == 0 && y.month_album[3][0] == 0);
	userdata_close(ud);
	ud_env_free(&e);
}

static void test_recap_year_counts(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	log_play(ud, "a1.flac", "2026-02-01", 0, "A", "One");
	log_play(ud, "a2.flac", "2026-02-01", 1, "A", "Two");
	log_play(ud, "b1.flac", "2026-02-03", 0, "B", "Three");
	log_play(ud, "b1.flac", "2027-02-03", 0, "C", "Four");
	static ud_recap_year_t y;
	CHECK(userdata_recap_year(ud, "2026-01-01", "2027-01-01", &y));
	CHECK(y.artists == 2 && y.albums == 3 && y.songs == 3 && y.days == 2);
	userdata_close(ud);
	ud_env_free(&e);
}

static void test_recap_year_first_last(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	static ud_recap_year_t y;
	CHECK(userdata_recap_year(ud, "2026-01-01", "2027-01-01", &y));
	CHECK(y.first.plays == 0 && y.last.plays == 0 && y.days == 0);
	log_play(ud, "first.flac", "2026-01-05", 0, "A", "AA");
	log_play(ud, "mid.flac", "2026-12-30", 0, "A", "AA");
	log_play(ud, "end.flac", "2026-12-30", 0, "A", "AA");
	CHECK(userdata_recap_year(ud, "2026-01-01", "2027-01-01", &y));
	CHECK(strcmp(y.first.title, "first.flac") == 0 && y.first.plays == 1);
	CHECK(strcmp(y.last.title, "end.flac") == 0 && y.last.plays == 1 && y.last.last == y.first.last + 359 * 86400); /* 01-05 to 12-30 */
	userdata_close(ud);
	ud_env_free(&e);
}

static void test_recap_year_one_play(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	log_play(ud, "only.flac", "2026-06-06", 7, "A", "AA");
	static ud_recap_year_t y;
	CHECK(userdata_recap_year(ud, "2026-01-01", "2027-01-01", &y));
	CHECK(strcmp(y.first.title, "only.flac") == 0 && strcmp(y.last.title, "only.flac") == 0);
	CHECK(y.first.last > 0 && y.first.last == y.last.last && y.first.plays == 1 && y.last.plays == 1);
	userdata_close(ud);
	ud_env_free(&e);
}

static void test_recap_year_days_bounds(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	const char *days[] = {"2025-12-31", "2026-01-01", "2026-01-01", "2026-12-31", "2027-01-01"};
	for (int i = 0; i < 5; i++)
		log_play(ud, "a.flac", days[i], i, "A", "AA");
	char d[400][11];
	CHECK(userdata_recap_days(ud, "2026-01-01", "2027-01-01", d, 400) == 2);
	CHECK(strcmp(d[0], "2026-01-01") == 0 && strcmp(d[1], "2026-12-31") == 0);
	CHECK(userdata_recap_days(ud, "2026-01-01", "2027-01-01", d, 1) == 1 && strcmp(d[0], "2026-01-01") == 0);
	userdata_close(ud);
	ud_env_free(&e);
}

/* 14 albums in October 2026, album i played i + 1 times. */
static void log_albums(userdata_t *ud) {
	for (int i = 0; i < 14; i++) {
		char rel[16], album[16];
		snprintf(rel, sizeof rel, "s%d.flac", i);
		snprintf(album, sizeof album, "Al%02d", i);
		for (int k = 0; k <= i; k++)
			log_play(ud, rel, "2026-10-05", k, "A", album);
	}
}

static void test_recap_covers(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	log_albums(ud);
	static char out[12][512];
	static ud_top_row_t top[12];
	CHECK(userdata_recap_covers(ud, "2026-10-01", "2026-11-01", out, 12) == 12);
	CHECK(userdata_recap_top(ud, UD_TOP_ALBUMS, "2026-10-01", "2026-11-01", top, 12) == 12);
	for (int i = 0; i < 12; i++)
		CHECK(strcmp(out[i], top[i].album_identity) == 0);
	CHECK(strcmp(out[0], "A|Al13") == 0);
	CHECK(ud_db_int(e.db, "SELECT count(*) FROM recap_covers") == 12);
	CHECK(userdata_recap_covers(ud, "2026-10-01", "2026-11-01", out, 5) == 5 && strcmp(out[4], top[4].album_identity) == 0);
	CHECK(userdata_clear_plays(ud));
	CHECK(ud_db_int(e.db, "SELECT count(*) FROM recap_covers") == 0);
	log_albums(ud);
	CHECK(userdata_recap_covers(ud, "2026-10-01", "2026-11-01", out, 12) == 12);
	CHECK(ud_db_int(e.db, "SELECT count(*) FROM recap_covers") == 12);
	CHECK(userdata_listen_reset(ud));
	CHECK(ud_db_int(e.db, "SELECT count(*) FROM recap_covers") == 0);
	CHECK(userdata_recap_covers(ud, "2026-11-01", "2026-12-01", out, 12) == 0);
	CHECK(ud_db_int(e.db, "SELECT count(*) FROM recap_covers") == 0);
	userdata_close(ud);
	ud_env_free(&e);
}

static void test_recap_covers_backfill(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	log_albums(ud);
	ud_recap_summary_t r;
	CHECK(userdata_recap_summary(ud, "2026-10-01", "2026-11-01", &r));
	userdata_close(ud);
	ud_exec(&e, "DELETE FROM recap_covers");
	ud = ud_open(&e, NULL);
	static char out[12][512];
	CHECK(userdata_recap_covers(ud, "2026-10-01", "2026-11-01", out, 12) == 12);
	CHECK(strcmp(out[0], "A|Al13") == 0);
	CHECK(ud_db_int(e.db, "SELECT count(*) FROM recap_covers") == 12);
	userdata_close(ud);
	ud_env_free(&e);
}

static void test_recap_covers_table_added(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	userdata_close(ud);
	ud_exec(&e, "DROP TABLE recap_covers");
	CHECK(ud_db_int(e.db, "SELECT count(*) FROM sqlite_schema WHERE name = 'recap_covers'") == 0);
	ud = ud_open(&e, NULL);
	userdata_close(ud);
	CHECK(ud_db_int(e.db, "SELECT count(*) FROM sqlite_schema WHERE name = 'recap_covers'") == 1);
	CHECK(ud_db_int(e.db, "PRAGMA user_version") == 2);
	ud_env_free(&e);
}

static void test_recap_top_order(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	for (int i = 0; i < 3; i++)
		log_play(ud, "x.flac", "2026-10-02", i, "A", "AA");
	log_play(ud, "z.flac", "2026-10-03", 0, "A", "AA");
	log_play(ud, "z.flac", "2026-10-03", 1, "A", "AA");
	log_play(ud, "y.flac", "2026-10-04", 0, "A", "AA");
	log_play(ud, "y.flac", "2026-10-04", 1, "A", "AA");
	log_play(ud, "z.flac", "2026-11-01", 0, "A", "AA");
	ud_listen_stats_t stats;
	CHECK(userdata_listen_stats(ud, "2026-10-01", "2026-11-01", &stats));
	CHECK(stats.plays == 7 && stats.tracks == 3 && stats.albums == 1 && stats.artists == 1 && !stats.days);
	ud_top_row_t rows[8];
	size_t n = userdata_recap_top(ud, UD_TOP_SONGS, "2026-10-01", "2026-11-01", rows, 8);
	CHECK(n == 3);
	if (n == 3) {
		CHECK(strcmp(rows[0].path, "x.flac") == 0 && rows[0].plays == 3);
		CHECK(strcmp(rows[1].path, "y.flac") == 0 && rows[1].plays == 2);
		CHECK(strcmp(rows[2].path, "z.flac") == 0 && rows[2].plays == 2);
		CHECK(strcmp(rows[0].title, "x.flac") == 0 && strcmp(rows[0].artist, "A") == 0 &&
			  strcmp(rows[0].album_identity, "A|AA") == 0 && rows[0].last > 0);
	}
	CHECK(userdata_recap_top(ud, UD_TOP_SONGS, "2026-11-01", "2026-12-01", rows, 8) == 1 && rows[0].plays == 1);
	userdata_close(ud);
	ud_env_free(&e);
}

static void test_recap_top_albums_artists(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	log_play(ud, "1.flac", "2026-10-02", 0, "A", "One");
	log_play(ud, "2.flac", "2026-10-02", 1, "A", "Two");
	log_play(ud, "3.flac", "2026-10-02", 2, "A", "Two");
	log_play(ud, "4.flac", "2026-10-03", 0, "B", "Three");
	ud_top_row_t rows[8];
	size_t n = userdata_recap_top(ud, UD_TOP_ALBUMS, "2026-10-01", "2026-11-01", rows, 8);
	CHECK(n == 3);
	if (n == 3) {
		CHECK(strcmp(rows[0].title, "Two") == 0 && rows[0].plays == 2 && strcmp(rows[0].artist, "A") == 0 &&
			  strcmp(rows[0].album_identity, "A|Two") == 0);
		CHECK(strcmp(rows[1].title, "Three") == 0); /* the later of the two single plays */
	}
	n = userdata_recap_top(ud, UD_TOP_ARTISTS, "2026-10-01", "2026-11-01", rows, 8);
	CHECK(n == 2);
	if (n == 2) {
		CHECK(strcmp(rows[0].title, "A") == 0 && rows[0].plays == 3 && rows[0].artist[0] == '\0' &&
			  strcmp(rows[0].album_identity, "A|Two") == 0);
		CHECK(strcmp(rows[1].title, "B") == 0 && strcmp(rows[1].album_identity, "B|Three") == 0);
	}
	CHECK(userdata_recap_top(ud, UD_TOP_ARTISTS, "2026-10-01", "2026-11-01", rows, 1) == 1);
	CHECK(userdata_recap_top(ud, UD_TOP_ALBUMS, "2026-10-01", "2026-11-01", rows, 1) == 1);
	userdata_close(ud);
	ud_env_free(&e);
}

/* One artist's or one album's songs from all the range's plays, ranked as the top songs. */
static void test_recap_songs_of(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	log_play(ud, "1.flac", "2026-10-02", 0, "A", "One");
	log_play(ud, "2.flac", "2026-10-02", 1, "A", "Two");
	log_play(ud, "2.flac", "2026-10-03", 0, "A", "Two");
	log_play(ud, "3.flac", "2026-10-03", 1, "B", "Two");
	log_play(ud, "1.flac", "2026-11-01", 0, "A", "One"); /* outside the range */
	ud_top_row_t rows[8];
	size_t n = userdata_recap_songs_of(ud, "2026-10-01", "2026-11-01", "A", NULL, rows, 8);
	CHECK(n == 2);
	if (n == 2) CHECK(strcmp(rows[0].path, "2.flac") == 0 && rows[0].plays == 2 && strcmp(rows[1].path, "1.flac") == 0);
	n = userdata_recap_songs_of(ud, "2026-10-01", "2026-11-01", NULL, "A|Two", rows, 8);
	CHECK(n == 1 && strcmp(rows[0].path, "2.flac") == 0);
	CHECK(userdata_recap_songs_of(ud, "2026-10-01", "2026-11-01", "Q", NULL, rows, 8) == 0);
	CHECK(userdata_recap_songs_of(ud, "2026-10-01", "2026-11-01", "A", NULL, rows, 1) == 1);
	CHECK(userdata_recap_songs_of(ud, "2026-10-01", "2026-11-01", NULL, NULL, rows, 8) == 0); /* one of the two */
	CHECK(userdata_recap_songs_of(ud, "2026-10-01", "2026-11-01", "A", "A|Two", rows, 8) == 0);
	userdata_close(ud);
	ud_env_free(&e);
}

/* An artist's album is its most played one, ties to the latest play; artists rank by their plays over all albums. */
static void test_recap_top_artist_album_ties(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	log_play(ud, "a1.flac", "2026-10-02", 0, "A", "One");
	log_play(ud, "a1.flac", "2026-10-02", 1, "A", "One");
	log_play(ud, "a2.flac", "2026-10-03", 0, "A", "Two");
	log_play(ud, "a2.flac", "2026-10-03", 1, "A", "Two");
	const char *spread[] = {"V", "W", "X", "Y", "Z"};
	for (int i = 0; i < 5; i++) {
		char rel[16];
		snprintf(rel, sizeof rel, "b%d.flac", i);
		log_play(ud, rel, "2026-10-04", i, "B", spread[i]);
	}
	for (int i = 0; i < 3; i++)
		log_play(ud, "c.flac", "2026-10-05", i, "C", "Only");
	ud_top_row_t rows[8];
	size_t n = userdata_recap_top(ud, UD_TOP_ARTISTS, "2026-10-01", "2026-11-01", rows, 8);
	CHECK(n == 3);
	if (n == 3) {
		CHECK(strcmp(rows[0].title, "B") == 0 && rows[0].plays == 5 && strcmp(rows[0].album_identity, "B|Z") == 0);
		CHECK(strcmp(rows[1].title, "A") == 0 && rows[1].plays == 4 && strcmp(rows[1].album_identity, "A|Two") == 0);
		CHECK(strcmp(rows[2].title, "C") == 0 && rows[2].plays == 3 && strcmp(rows[2].album_identity, "C|Only") == 0);
		CHECK(rows[1].last > 0 && rows[0].last > rows[1].last);
	}
	userdata_close(ud);
	ud_env_free(&e);
}

static void test_recap_top_long_tags(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	/* 100 x U+00E9 (2 bytes each): 200 bytes. */
	char big[256] = "";
	for (int i = 0; i < 100; i++)
		strcat(big, "\xc3\xa9");
	sqlite3 *db = NULL;
	CHECK(sqlite3_open(e.db, &db) == SQLITE_OK);
	sqlite3_stmt *s = NULL;
	CHECK(sqlite3_prepare_v2(db, "INSERT INTO play_log(at, day, path, title, artist, album, album_identity, duration_ms)"
								 " VALUES(1760000000, '2026-10-02', 'p', ?1, 'A', 'B', 'A|B', 1)", -1, &s, NULL) == SQLITE_OK);
	sqlite3_bind_text(s, 1, big, -1, SQLITE_STATIC);
	CHECK(sqlite3_step(s) == SQLITE_DONE);
	sqlite3_finalize(s);
	sqlite3_close(db);
	ud_top_row_t rows[2];
	CHECK(userdata_recap_top(ud, UD_TOP_SONGS, "2026-10-01", "2026-11-01", rows, 2) == 1);
	size_t len = strlen(rows[0].title);
	CHECK(len == 126 && len < 128);
	CHECK(strncmp(rows[0].title, big, len) == 0);
	userdata_close(ud);
	ud_env_free(&e);
}

static void test_recap_top_exact_keys(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	const char *path = "A/b \xff .flac ", *ident = "Art|Alb ";
	sqlite3 *db = NULL;
	CHECK(sqlite3_open(e.db, &db) == SQLITE_OK);
	sqlite3_stmt *s = NULL;
	CHECK(sqlite3_prepare_v2(db, "INSERT INTO play_log(at, day, path, title, artist, album, album_identity, duration_ms)"
								 " VALUES(1760000000, '2026-10-02', ?1, 'T', 'A', 'B', ?2, 1)", -1, &s, NULL) == SQLITE_OK);
	sqlite3_bind_text(s, 1, path, -1, SQLITE_STATIC);
	sqlite3_bind_text(s, 2, ident, -1, SQLITE_STATIC);
	CHECK(sqlite3_step(s) == SQLITE_DONE);
	sqlite3_finalize(s);
	sqlite3_close(db);
	ud_top_row_t rows[2];
	CHECK(userdata_recap_top(ud, UD_TOP_SONGS, "2026-10-01", "2026-11-01", rows, 2) == 1);
	CHECK(strcmp(rows[0].path, path) == 0 && strcmp(rows[0].album_identity, ident) == 0);
	userdata_close(ud);
	ud_env_free(&e);
}

static void test_recap_totals(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	const uint64_t h = 3600000;
	CHECK(userdata_listen_add(ud, "2026-10-03", LISTEN_MUSIC, 2 * h, NULL));
	CHECK(userdata_listen_add(ud, "2026-10-07", LISTEN_MUSIC, 9 * h, NULL));
	CHECK(userdata_listen_add(ud, "2026-10-07", LISTEN_BOOK, 20 * h, NULL));
	CHECK(userdata_listen_add(ud, "2026-11-01", LISTEN_MUSIC, 5 * h, NULL));
	log_play(ud, "a.flac", "2026-10-03", 0, "A", "AA");
	log_play(ud, "a.flac", "2026-10-07", 0, "A", "AA");
	log_play(ud, "a.flac", "2026-11-01", 0, "A", "AA");
	ud_recap_totals_t t;
	CHECK(userdata_recap_totals(ud, "2026-10-01", "2026-11-01", &t));
	CHECK(t.plays == 2 && t.music_ms == 11 * h);
	CHECK(strcmp(t.best_day, "2026-10-07") == 0 && t.best_day_ms == 9 * h);
	CHECK(userdata_recap_totals(ud, "2026-01-01", "2027-01-01", &t));
	CHECK(t.plays == 3 && t.music_ms == 16 * h);
	CHECK(strcmp(t.best_month, "2026-10") == 0 && t.best_month_ms == 11 * h);
	CHECK(userdata_recap_totals(ud, "2025-01-01", "2026-01-01", &t));
	CHECK(t.plays == 0 && t.music_ms == 0 && t.best_day[0] == '\0' && t.best_month[0] == '\0');
	userdata_close(ud);
	ud_env_free(&e);
}

static void test_recap_months(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	log_play(ud, "a.flac", "2026-09-30", 0, "A", "AA");
	log_play(ud, "a.flac", "2026-10-01", 0, "A", "AA");
	log_play(ud, "a.flac", "2026-10-02", 0, "A", "AA");
	char months[4][8];
	CHECK(userdata_recap_months(ud, months, 4) == 2);
	CHECK(strcmp(months[0], "2026-10") == 0 && strcmp(months[1], "2026-09") == 0);
	CHECK(userdata_recap_months(ud, months, 1) == 1);
	userdata_close(ud);
	ud_env_free(&e);
}

static void test_recap_summary_matches(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	const uint64_t h = 3600000;
	CHECK(userdata_listen_add(ud, "2026-10-03", LISTEN_MUSIC, 2 * h, NULL));
	CHECK(userdata_listen_add(ud, "2026-10-07", LISTEN_MUSIC, 3 * h, NULL));
	CHECK(userdata_listen_add(ud, "2026-10-07", LISTEN_BOOK, 9 * h, NULL));
	log_play(ud, "a.flac", "2026-10-03", 0, "A", "One");
	log_play(ud, "a.flac", "2026-10-04", 0, "A", "One");
	log_play(ud, "b.flac", "2026-10-05", 0, "B", "Two");
	log_play(ud, "c.flac", "2026-10-06", 0, "C", "Three");
	log_play(ud, "d.flac", "2026-10-07", 0, "C", "Four");
	log_play(ud, "e.flac", "2026-10-08", 0, "D", "Five");
	log_play(ud, "f.flac", "2026-11-02", 0, "Z", "Out");
	ud_recap_summary_t r;
	ud_recap_totals_t t;
	static ud_top_row_t top[4];
	CHECK(userdata_recap_summary(ud, "2026-10-01", "2026-11-01", &r));
	CHECK(userdata_recap_totals(ud, "2026-10-01", "2026-11-01", &t));
	CHECK(r.plays == t.plays && r.plays == 6 && r.music_ms == t.music_ms && r.music_ms == 5 * h);
	CHECK(userdata_recap_top(ud, UD_TOP_ARTISTS, "2026-10-01", "2026-11-01", top, 1) == 1);
	CHECK(strcmp(r.artist, top[0].title) == 0);
	size_t n = userdata_recap_top(ud, UD_TOP_ALBUMS, "2026-10-01", "2026-11-01", top, 4);
	CHECK(n == 4 && r.nalbums == n);
	for (size_t i = 0; i < n; i++)
		CHECK(strcmp(r.albums[i], top[i].album_identity) == 0);
	/* Read back from the table the second time: the same. */
	ud_recap_summary_t again;
	CHECK(userdata_recap_summary(ud, "2026-10-01", "2026-11-01", &again));
	CHECK(again.plays == r.plays && again.music_ms == r.music_ms && strcmp(again.artist, r.artist) == 0 &&
		  again.nalbums == r.nalbums && memcmp(again.albums, r.albums, sizeof r.albums) == 0);
	/* Fewer than 4 albums. */
	CHECK(userdata_recap_summary(ud, "2026-11-01", "2026-12-01", &r));
	CHECK(r.plays == 1 && r.nalbums == 1 && strcmp(r.artist, "Z") == 0);
	userdata_close(ud);
	ud_env_free(&e);
}

static void test_recap_summary_cached(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	log_play(ud, "a.flac", "2026-10-03", 0, "A", "One");
	ud_recap_summary_t r, r2;
	CHECK(userdata_recap_summary(ud, "2026-10-01", "2026-11-01", &r));
	CHECK(r.plays == 1);
	static char ids[12][512];
	CHECK(userdata_recap_covers(ud, "2026-10-01", "2026-11-01", ids, 12) == 1);
	/* Read from the table: a row changed there is what comes back, and a play outside the period leaves it. */
	ud_exec(&e, "UPDATE recap_summary SET plays = 77");
	log_play(ud, "b.flac", "2026-11-01", 0, "B", "Two");
	CHECK(userdata_listen_add(ud, "2026-09-30", LISTEN_MUSIC, 1000, NULL));
	CHECK(userdata_listen_add(ud, "2026-10-04", LISTEN_BOOK, 1000, NULL));
	CHECK(userdata_recap_summary(ud, "2026-10-01", "2026-11-01", &r2));
	CHECK(r2.plays == 77 && strcmp(r2.artist, "A") == 0 && r2.nalbums == 1);
	/* A play inside it (the clock was behind) drops what is stored, and so does music time. */
	log_play(ud, "b.flac", "2026-10-04", 0, "B", "Two");
	log_play(ud, "b.flac", "2026-10-31", 0, "B", "Two");
	CHECK(userdata_recap_summary(ud, "2026-10-01", "2026-11-01", &r2));
	CHECK(r2.plays == 3 && strcmp(r2.artist, "B") == 0 && r2.nalbums == 2 && r2.music_ms == 0);
	CHECK(userdata_recap_covers(ud, "2026-10-01", "2026-11-01", ids, 12) == 2);
	CHECK(userdata_listen_add(ud, "2026-10-01", LISTEN_MUSIC, 5000, NULL));
	CHECK(userdata_recap_summary(ud, "2026-10-01", "2026-11-01", &r2));
	CHECK(r2.plays == 3 && r2.music_ms == 5000);
	userdata_close(ud);
	ud_env_free(&e);
}

static void test_listen_reset_range(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	userdata_book_t book = {.file = "a.m4b"};
	CHECK(userdata_book_put(ud, book.file, &book));
	CHECK(userdata_listen_add(ud, "2026-10-01", LISTEN_MUSIC, 1000, NULL));
	CHECK(userdata_listen_add(ud, "2026-10-02", LISTEN_MUSIC, 2000, NULL));
	CHECK(userdata_listen_add(ud, "2026-10-02", LISTEN_BOOK, 3000, book.file));
	CHECK(userdata_listen_add(ud, "2026-10-03", LISTEN_PODCAST, 4000, NULL));
	CHECK(userdata_listen_add(ud, "2026-10-04", LISTEN_MUSIC, 5000, NULL));
	log_play(ud, "a.flac", "2026-10-01", 0, "A", "One");
	int64_t first = ud_db_int(e.db, "SELECT last FROM plays WHERE path='a.flac'");
	log_play(ud, "a.flac", "2026-10-02", 0, "A", "One");
	log_play(ud, "b.flac", "2026-10-03", 0, "B", "Two");
	log_play(ud, "b.flac", "2026-10-03", 1, "B", "Two");
	log_play(ud, "c.flac", "2026-10-03", 2, "C", "Three");
	log_play(ud, "c.flac", "2026-10-04", 0, "C", "Three");
	int64_t last = ud_db_int(e.db, "SELECT last FROM plays WHERE path='c.flac'");
	ud_recap_summary_t summary;
	CHECK(userdata_recap_summary(ud, "2026-10-01", "2026-11-01", &summary) && summary.music_ms == 8000);
	CHECK(!userdata_listen_reset_range(ud, "", "2026-10-04"));
	CHECK(!userdata_listen_reset_range(ud, "2026-10-04", "2026-10-02"));
	/* Failure after the days have been deleted must roll back the entire reset. */
	ud_exec(&e, "CREATE TRIGGER keep_summary BEFORE DELETE ON recap_summary BEGIN SELECT RAISE(ABORT, 'busy'); END");
	CHECK(!userdata_listen_reset_range(ud, "2026-10-02", "2026-10-04"));
	uint64_t totals[3];
	CHECK(userdata_listen_totals(ud, "", totals) && totals[LISTEN_MUSIC] == 8000 && totals[LISTEN_PODCAST] == 4000);
	CHECK(userdata_play_count(ud, "b.flac") == 2 && ud_db_int(e.db, "SELECT count(*) FROM play_log") == 6);
	ud_exec(&e, "DROP TRIGGER keep_summary");
	CHECK(userdata_listen_reset_range(ud, "2026-10-02", "2026-10-04"));
	ud_listen_stats_t stats;
	CHECK(userdata_listen_stats(ud, "2026-10-02", "2026-10-04", &stats) && stats.days == 0 && !stats.plays);
	CHECK(!stats.tracks && !stats.albums && !stats.artists);
	ud_top_row_t top;
	for (int i = UD_TOP_SONGS; i <= UD_TOP_ARTISTS; i++)
		CHECK(!userdata_recap_top(ud, i, "2026-10-02", "2026-10-04", &top, 1));
	CHECK(userdata_play_count(ud, "a.flac") == 1 && userdata_play_count(ud, "c.flac") == 1);
	CHECK(ud_db_int(e.db, "SELECT last FROM plays WHERE path='a.flac'") == first);
	CHECK(ud_db_int(e.db, "SELECT last FROM plays WHERE path='c.flac'") == last);
	CHECK(ud_db_int(e.db, "SELECT count(*) FROM plays WHERE path='b.flac'") == 0);
	CHECK(userdata_book_listened(ud, book.file) == 3000);
	CHECK(userdata_recap_summary(ud, "2026-10-01", "2026-11-01", &summary));
	CHECK(summary.music_ms == 6000 && summary.plays == 2);
	/* A new play after reset counts, even on the same date and without a time flush. */
	log_play(ud, "b.flac", "2026-10-03", 3, "B", "Two");
	CHECK(userdata_listen_stats(ud, "2026-10-02", "2026-10-04", &stats) && stats.plays == 1 && !stats.days);
	CHECK(userdata_listen_reset_range(ud, "2026-10-02", "2026-10-04"));
	CHECK(!userdata_play_count(ud, "b.flac"));
	userdata_close(ud);
	ud_env_free(&e);
}

static void test_recap_summary_cleared(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	const uint64_t h = 3600000;
	CHECK(userdata_listen_add(ud, "2026-10-03", LISTEN_MUSIC, 2 * h, NULL));
	log_play(ud, "a.flac", "2026-10-03", 0, "A", "One");
	ud_recap_summary_t r;
	CHECK(userdata_recap_summary(ud, "2026-10-01", "2026-11-01", &r));
	CHECK(r.plays == 1 && r.music_ms == 2 * h && r.nalbums == 1);
	CHECK(userdata_clear_plays(ud));
	CHECK(userdata_recap_summary(ud, "2026-10-01", "2026-11-01", &r));
	CHECK(r.plays == 0 && r.artist[0] == '\0' && r.nalbums == 0 && r.albums[0][0] == '\0');
	/* A fresh summary, then the listening reset: the music time is worked out again. */
	log_play(ud, "a.flac", "2026-10-03", 0, "A", "One");
	CHECK(userdata_listen_reset(ud));
	CHECK(userdata_recap_summary(ud, "2026-10-01", "2026-11-01", &r));
	CHECK(!r.plays && !r.music_ms && !r.nalbums);
	CHECK(!userdata_has_play_log(ud) && !userdata_play_count(ud, "a.flac"));
	userdata_close(ud);
	ud_env_free(&e);
}

static void test_recap_summary_table_added(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	userdata_close(ud);
	ud_exec(&e, "DROP TABLE recap_summary");
	CHECK(ud_db_int(e.db, "SELECT count(*) FROM sqlite_schema WHERE name = 'recap_summary'") == 0);
	ud = ud_open(&e, NULL);
	ud_recap_summary_t r;
	CHECK(userdata_recap_summary(ud, "2026-10-01", "2026-11-01", &r) && r.plays == 0);
	userdata_close(ud);
	CHECK(ud_db_int(e.db, "SELECT count(*) FROM sqlite_schema WHERE name = 'recap_summary'") == 1);
	CHECK(ud_db_int(e.db, "PRAGMA user_version") == 2);
	ud_env_free(&e);
}

static void test_listen_week_and_summary(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	CHECK(ud != NULL);
	CHECK(userdata_listen_add(ud, "2026-10-01", LISTEN_MUSIC, 1000, NULL));
	CHECK(userdata_listen_add(ud, "2026-10-01", LISTEN_BOOK, 500, NULL));
	CHECK(userdata_listen_add(ud, "2026-10-03", LISTEN_PODCAST, 2000, NULL));
	CHECK(userdata_listen_add(ud, "2026-10-07", LISTEN_MUSIC, 300, NULL));
	static const char days[7][11] = {
		"2026-10-01", "2026-10-02", "2026-10-03", "2026-10-04", "2026-10-05", "2026-10-06", "2026-10-07",
	};
	uint64_t per[7] = {0}, total = 0;
	CHECK(userdata_listen_week(ud, days, per, &total));
	CHECK(per[0] == 1500 && per[1] == 0 && per[2] == 2000 && per[6] == 300 && total == 3800);

	/* Log plays with ties (count, then last, then title) and an untagged play. */
	log_play(ud, "a.flac", "2026-10-01", 100, "Artist A", "Album 1");
	log_play(ud, "a.flac", "2026-10-02", 200, "Artist A", "Album 1");
	log_play(ud, "b.flac", "2026-10-03", 300, "Artist B", "Album 2");
	log_play(ud, "b.flac", "2026-10-03", 300, "Artist B", "Album 2");
	log_play(ud, "u.flac", "2026-10-04", 400, "", "");

	ud_listen_stats_t ref_s, got_s;
	ud_top_row_t ref_t[3], got_t[3];
	bool got_ok[3] = {0};
	CHECK(userdata_listen_stats(ud, "2026-10-01", "2026-10-08", &ref_s));
	CHECK(userdata_listen_summary(ud, "2026-10-01", "2026-10-08", &got_s, got_t, got_ok));
	CHECK(got_s.days == ref_s.days && got_s.best_ms == ref_s.best_ms && strcmp(got_s.best_day, ref_s.best_day) == 0);
	CHECK(got_s.ms[0] == ref_s.ms[0] && got_s.ms[1] == ref_s.ms[1] && got_s.ms[2] == ref_s.ms[2]);
	CHECK(got_s.plays == ref_s.plays && got_s.tracks == ref_s.tracks && got_s.albums == ref_s.albums && got_s.artists == ref_s.artists);
	for (int i = UD_TOP_SONGS; i <= UD_TOP_ARTISTS; i++) {
		size_t n = userdata_recap_top(ud, (ud_top_t)i, "2026-10-01", "2026-10-08", &ref_t[i], 1);
		CHECK(got_ok[i] == (n > 0));
		if (n > 0) {
			CHECK(got_t[i].plays == ref_t[i].plays && got_t[i].last == ref_t[i].last);
			CHECK(strcmp(got_t[i].title, ref_t[i].title) == 0);
			CHECK(strcmp(got_t[i].artist, ref_t[i].artist) == 0);
			if (i != UD_TOP_ARTISTS)
				CHECK(strcmp(got_t[i].album_identity, ref_t[i].album_identity) == 0);
		}
	}
	userdata_close(ud);
	ud_env_free(&e);
}

/* Files a scan found moved: everything follows, nothing already at a new path is replaced, and a failure changes
 * nothing. */
static void test_userdata_files_moved(void) {
	ud_env_t e;
	ud_env_init(&e);
	userdata_t *ud = ud_open(&e, NULL);
	if (ud) {
		static const char *const olds[] = {"a", "b", "book/1", "c"}, *const news[] = {"x/a", "x/b", "y/1", "x/c"};
		static const char *const ids[] = {"f\x1fO\x1f" "1", "f\x1fP\x1f" "1"}, *const nids[] = {"f\x1fO\x1f" "2", "f\x1fP\x1f" "2"};
		ud_play_t log = {.day = "2026-01-02", .title = "T", .artist = "R", .album = "O"};
		snprintf(log.album_identity, sizeof log.album_identity, "%s", ids[0]);
		CHECK(userdata_set_favourite(ud, "a", true, 10));
		CHECK(userdata_played(ud, "a", UD_PLAY_LOG_FROM + 5, &log));
		CHECK(userdata_set_favourite(ud, "a/under", true, 11)); /* not that file: it stays */
		/* b has plays, and its new path a favourite already: neither changes. */
		CHECK(userdata_played(ud, "b", 20, NULL) && userdata_played(ud, "b", 21, NULL));
		CHECK(userdata_set_favourite(ud, "x/b", true, 12));
		/* c's new path was played already. */
		CHECK(userdata_played(ud, "c", 22, NULL) && userdata_played(ud, "c", 23, NULL) && userdata_played(ud, "x/c", 24, NULL));
		userdata_book_t b = {.file = "book/1", .pos_ms = 777, .played_at = 30}, got;
		CHECK(userdata_book_put(ud, "book/1", &b));
		CHECK(userdata_bookmark_add(ud, "book/1", "book/1", 5, 6));
		CHECK(userdata_set_favourite_album(ud, ids[0], true, 40) && userdata_set_favourite_album(ud, ids[1], true, 41) &&
			  userdata_set_favourite_album(ud, nids[1], true, 42));

		/* Two to one path is refused whole. */
		static const char *const same[] = {"z", "z", "z", "z"};
		CHECK(!userdata_files_moved(ud, olds, same, 4, NULL, NULL, 0));
		CHECK(userdata_is_favourite(ud, "a") && !userdata_is_favourite(ud, "z"));

		CHECK(userdata_files_moved(ud, NULL, NULL, 0, NULL, NULL, 0));
		for (int again = 0; again < 2; again++) { /* a second time changes nothing */
			CHECK(userdata_files_moved(ud, olds, news, 4, ids, nids, 2));
			CHECK(userdata_is_favourite(ud, "x/a") && !userdata_is_favourite(ud, "a"));
			CHECK(userdata_is_favourite(ud, "a/under"));
			CHECK(userdata_play_count(ud, "x/a") == 1 && userdata_play_count(ud, "a") == 0);
			CHECK(userdata_play_count(ud, "b") == 2 && userdata_play_count(ud, "x/b") == 0);
			CHECK(userdata_is_favourite(ud, "x/b"));
			CHECK(userdata_play_count(ud, "c") == 2 && userdata_play_count(ud, "x/c") == 1);
			CHECK(!userdata_book_get(ud, "book/1", &got));
			CHECK(userdata_book_get(ud, "y/1", &got) && got.pos_ms == 777 && strcmp(got.file, "y/1") == 0);
			CHECK(userdata_is_favourite_album(ud, nids[0]) && !userdata_is_favourite_album(ud, ids[0]));
			CHECK(userdata_is_favourite_album(ud, nids[1]) && userdata_is_favourite_album(ud, ids[1]));
		}
		userdata_close(ud);
		CHECK(ud_db_int(e.db, "SELECT count(*) FROM bookmarks WHERE key = 'y/1' AND file = 'y/1'") == 1);
		CHECK(ud_db_int(e.db, "SELECT count(*) FROM play_log WHERE path = 'x/a' AND album_identity = 'f\x1fO\x1f' || '2'") == 1);
		CHECK(ud_db_int(e.db, "SELECT count(*) FROM favourites") == 3);
	}
	ud_env_free(&e);
}

void run_userdata_tests(void) {
	RUN(test_play_log_table_added);
	RUN(test_play_log_with_plays);
	RUN(test_play_log_clock_unset);
	RUN(test_play_log_with_plays_atomic);
	RUN(test_play_log_clear);
	RUN(test_play_log_kept_on_forget);
	RUN(test_recap_top_order);
	RUN(test_recap_songs_of);
	RUN(test_recap_top_albums_artists);
	RUN(test_recap_top_artist_album_ties);
	RUN(test_recap_top_long_tags);
	RUN(test_recap_top_exact_keys);
	RUN(test_recap_totals);
	RUN(test_recap_months);
	RUN(test_recap_summary_matches);
	RUN(test_recap_summary_cached);
	RUN(test_recap_summary_cleared);
	RUN(test_recap_summary_table_added);
	RUN(test_recap_year_months);
	RUN(test_recap_year_month_tie);
	RUN(test_recap_year_month_album);
	RUN(test_recap_year_counts);
	RUN(test_recap_year_first_last);
	RUN(test_recap_year_one_play);
	RUN(test_recap_year_days_bounds);
	RUN(test_recap_covers);
	RUN(test_recap_covers_backfill);
	RUN(test_recap_covers_table_added);
	RUN(test_userdata_migrates_v1);
	RUN(test_userdata_plays);
	RUN(test_userdata_forget_prefix_plays);
	RUN(test_userdata_paths_moved);
	RUN(test_userdata_paths_moved_pairs);
	RUN(test_checkpoints);
	RUN(test_userdata_favourites);
	RUN(test_userdata_favourite_albums);
	RUN(test_userdata_books_roundtrip);
	RUN(test_userdata_book_played_at_only_grows);
	RUN(test_userdata_damaged_renamed);
	RUN(test_newer_left_alone);
	RUN(test_changed_schema_left_alone);
	RUN(test_damaged_how);
	RUN(test_wal_stays_small);
	RUN(test_additive_upgrade);
	RUN(test_listen_add_totals);
	RUN(test_book_put_keeps_listened);
	RUN(test_listen_reset_range);
	RUN(test_listen_reset);
	RUN(test_shows_upsert_by_feed);
	RUN(test_episodes_file_index);
	RUN(test_merge_initial_then_new);
	RUN(test_merge_keeps_state);
	RUN(test_merge_drops_gone_unless_kept);
	RUN(test_show_delete_cascades);
	RUN(test_show_unsubscribe_keeps_downloads);
	RUN(test_episode_partial);
	RUN(test_episode_by_file);
	RUN(test_show_cover_failed);
	RUN(test_podcast_columns_upgrade);
	RUN(test_ids_not_reused);
	RUN(test_episode_continue);
	RUN(test_episode_newest);
	RUN(test_listen_podcast_kind);
	RUN(test_episode_paused_at);
	RUN(test_bookmarks_roundtrip);
	RUN(test_bookmarks_added_to_old_db);
	RUN(test_bookmarks_episode_trigger);
	RUN(test_userdata_quick_check_renamed);
	RUN(test_userdata_clean_skips_check);
	RUN(test_userdata_clean_coarse_time);
	RUN(test_userdata_clean_not_after_crash);
	RUN(test_userdata_clean_mismatch);
	RUN(test_userdata_clean_not_after_damage);
	RUN(test_userdata_damaged_moves_wal);
	RUN(test_userdata_open_fails_cleanly);
	RUN(test_userdata_path);
	RUN(test_userdata_survives_library_rebuild);
	RUN(test_scrobbles_add_oldest_remove_clear);
	RUN(test_scrobbles_cap);
	RUN(test_scrobbles_upgrade);
	RUN(test_stations_add_get_remove);
	RUN(test_stations_cap);
	RUN(test_stations_order);
	RUN(test_stations_upgrade);
	RUN(test_stations_homepage);
	RUN(test_listen_week_and_summary);
	RUN(test_userdata_files_moved);
}
