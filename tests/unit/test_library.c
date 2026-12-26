#include "src/core/fsutil.h"
#include "src/library/library.h"
#include "src/library/text.h"
#include "src/library/userdata.h"
#include "src/ui/bookload.h"
#include "test.h"
#include "third_party/sqlite/sqlite3.h"

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* A library under a fresh temporary directory: the root (never read here)
 * is <dir>/Music and the database <dir>/state/library.db. */
typedef struct {
	char dir[64], root[96], db[128];
} env_t;

static void env_init(env_t *e) {
	strcpy(e->dir, "/tmp/r1libXXXXXX");
	CHECK(mkdtemp(e->dir) != NULL);
	snprintf(e->root, sizeof e->root, "%s/Music", e->dir);
	snprintf(e->db, sizeof e->db, "%s/state/library.db", e->dir);
}

static void rm_rf(const char *path) {
	DIR *d = opendir(path);
	if (!d) {
		unlink(path);
		return;
	}
	struct dirent *de;
	while ((de = readdir(d))) {
		if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
		char child[512];
		snprintf(child, sizeof child, "%s/%s", path, de->d_name);
		struct stat st;
		if (lstat(child, &st) == 0 && S_ISDIR(st.st_mode)) rm_rf(child);
		else unlink(child);
	}
	closedir(d);
	rmdir(path);
}

static void env_free(env_t *e) {
	rm_rf(e->dir);
}

static library_t *env_open(env_t *e) {
	char err[256] = "";
	library_t *l = library_open(e->root, e->db, err, sizeof err);
	if (!l)
		fprintf(stderr, "library_open: %s\n", err);
	CHECK(l != NULL);
	return l;
}

static media_tags_t tags(const char *title, const char *artist, const char *album_artist, const char *album) {
	media_tags_t t;
	memset(&t, 0, sizeof t);
	t.gain = media_gain_unknown();
	snprintf(t.title, sizeof t.title, "%s", title);
	snprintf(t.artist, sizeof t.artist, "%s", artist);
	snprintf(t.album_artist, sizeof t.album_artist, "%s", album_artist);
	snprintf(t.album, sizeof t.album, "%s", album);
	strcpy(t.codec, "FLAC");
	t.bits = 16;
	t.rate = 44100;
	t.channels = 2;
	t.duration_ms = 1000;
	return t;
}

static bool put(library_writer_t *w, const char *rel, const media_tags_t *t, uint32_t scan) {
	bool ok = library_writer_put(w, rel, 1, 100, t, scan);
	CHECK(ok);
	return ok;
}

static bool has_path(library_t *l, const char *abs) {
	bool has;
	library_has_paths(l, &abs, 1, false, &has);
	return has;
}

/* The favourites the library has, books not. */
static size_t fav_count(library_t *l) {
	char **v;
	size_t n = library_favourite_paths(l, 0, &v), k = 0;
	for (size_t i = 0; i < n; i++) {
		bool has;
		library_has_paths(l, (const char *const *)&v[i], 1, true, &has);
		k += has;
	}
	library_free_paths(v, n);
	return k;
}

static void test_library_album_identity(void) {
	env_t e;
	env_init(&e);
	library_t *l = env_open(&e);
	library_writer_t *w = l ? library_writer_open(l) : NULL;
	CHECK(w != NULL);
	if (!w) {
		library_close(l);
		env_free(&e);
		return;
	}
	CHECK(library_writer_begin(w));
	/* The same title by two album artists: two albums. */
	media_tags_t t = tags("Song", "A", "A", "One");
	put(w, "A/One/01.flac", &t, 1);
	t = tags("Song", "B", "B", "One");
	put(w, "B/One/01.flac", &t, 1);
	/* A compilation without an album artist, in one folder: one album. */
	t = tags("x1", "X", "", "Hits");
	put(w, "Comp/Hits/01.flac", &t, 1);
	t = tags("y1", "Y", "", "Hits");
	put(w, "Comp/Hits/02.flac", &t, 1);
	/* One artist, no album artist: that artist. */
	t = tags("z1", "Z", "", "Rec");
	put(w, "Z/Rec/01.flac", &t, 1);
	t = tags("z2", "Z", "", "Rec");
	put(w, "Z/Rec/02.flac", &t, 1);
	/* No album tag: the folder, by its name; the root's own by the root's. */
	t = tags("a", "", "", "");
	put(w, "Untagged/a.flac", &t, 1);
	t = tags("b", "", "", "");
	put(w, "Untagged/b.flac", &t, 1);
	t = tags("loose", "", "", "");
	put(w, "loose.flac", &t, 1);
	CHECK(library_writer_commit(w));

	CHECK(library_album_count(l, NULL) == 6);
	lib_album_t al[8];
	memset(al, 0, sizeof al);
	CHECK(library_albums(l, NULL, 0, 8, al) == 6);
	/* By title key, then artist key. */
	CHECK(strcmp(al[0].title, "Hits") == 0 && strcmp(al[0].artist, "Various Artists") == 0 && al[0].tracks == 2);
	CHECK(strcmp(al[1].title, "Music") == 0 && strcmp(al[1].artist, "Unknown artist") == 0 && al[1].tracks == 1);
	CHECK(strcmp(al[2].title, "One") == 0 && strcmp(al[2].artist, "A") == 0 && al[2].tracks == 1);
	CHECK(strcmp(al[3].title, "One") == 0 && strcmp(al[3].artist, "B") == 0);
	CHECK(al[2].id != al[3].id);
	CHECK(strcmp(al[4].title, "Rec") == 0 && strcmp(al[4].artist, "Z") == 0 && al[4].tracks == 2);
	CHECK(strcmp(al[5].title, "Untagged") == 0 && strcmp(al[5].artist, "Unknown artist") == 0 && al[5].tracks == 2);
	CHECK(strcmp(al[0].format, "FLAC 16/44.1") == 0);

	lib_album_t one;
	CHECK(library_album(l, al[0].id, &one) && one.id == al[0].id && strcmp(one.title, "Hits") == 0);
	CHECK(!library_album(l, 999999, &one));

	/* Artists: album artist, else artist, else Unknown artist. */
	CHECK(library_artist_count(l, NULL) == 6);
	lib_artist_t ar[8];
	memset(ar, 0, sizeof ar);
	CHECK(library_artists(l, NULL, 0, 8, ar) == 6);
	const char *names[] = {"A", "B", "Unknown artist", "X", "Y", "Z"};
	for (int i = 0; i < 6; i++)
		CHECK(strcmp(ar[i].name, names[i]) == 0);
	CHECK(ar[2].albums == 2 && ar[2].tracks == 3);
	CHECK(ar[5].albums == 1 && ar[5].tracks == 2);
	/* X's albums: the compilation. */
	CHECK(library_album_count(l, &(lib_album_query_t){.artist_id = ar[3].id, .sort = LIB_SORT_TITLE, .genre_key = NULL}) == 1);
	CHECK(library_albums(l, &(lib_album_query_t){.artist_id = ar[3].id, .sort = LIB_SORT_TITLE, .genre_key = NULL}, 0, 8, al) == 1 && strcmp(al[0].title, "Hits") == 0);
	lib_track_query_t q = {.scope = LIB_TRACKS_ARTIST, .id = ar[3].id};
	CHECK(library_track_count(l, &q) == 1);
	lib_track_t tr;
	CHECK(library_tracks(l, &q, 0, 1, &tr) == 1 && strcmp(tr.title, "x1") == 0 && strcmp(tr.artist, "X") == 0 &&
		  strcmp(tr.album, "Hits") == 0);

	library_writer_close(w);
	library_close(l);
	env_free(&e);
}

/* Six albums for the sorts: titled, dated and genred so that every order
 * differs from the others; "Spoken" is a book. */
static library_t *sort_fixture(env_t *e, library_writer_t **wout) {
	library_t *l = env_open(e);
	library_writer_t *w = l ? library_writer_open(l) : NULL;
	CHECK(w != NULL);
	*wout = w;
	if (!w)
		return l;
	static const struct {
		const char *rel, *title, *artist, *album, *genre;
		int year;
		uint32_t ms;
	} rows[] = {
		{"b/01.flac", "Come Together", "The Beatles", "Abbey Road", "Rock", 1969, 100000},
		{"b/02.flac", "Something", "The Beatles", "Abbey Road", "Rock", 1969, 100000},
		{"a/01.flac", "Song", "Artist A", "One", "rock", 2001, 300000},
		{"c/01.flac", "h1", "Singer C", "Hits", "Pop", 1990, 100000},
		{"c/02.flac", "h2", "Singer D", "Hits", "Pop", 1990, 100000},
		{"d/01.flac", "g1", "Artist B", "Greatest", "Pop", 0, 50000},
		{"e/01.flac", "p1", "Artist E", "99 Problems", "", 1995, 50000},
		{"Audiobooks/s/01.m4a", "Chapter", "Narrator", "Spoken", "Pop", 2020, 10000},
	};
	CHECK(library_writer_begin(w));
	for (size_t i = 0; i < sizeof rows / sizeof *rows; i++) {
		media_tags_t t = tags(rows[i].title, rows[i].artist, "", rows[i].album);
		snprintf(t.genre, sizeof t.genre, "%s", rows[i].genre);
		t.year = rows[i].year;
		t.duration_ms = rows[i].ms;
		put(w, rows[i].rel, &t, 1);
	}
	CHECK(library_writer_commit(w));
	CHECK(library_writer_refresh_summary(w));
	return l;
}

static void test_library_album_sorts(void) {
	env_t e;
	env_init(&e);
	library_writer_t *w;
	library_t *l = sort_fixture(&e, &w);
	lib_album_t al[8];
	lib_album_query_t q = {.artist_id = 0, .sort = LIB_SORT_TITLE, .genre_key = NULL};
	CHECK(library_album_count(l, &q) == 5);
	CHECK(library_albums(l, &q, 0, 8, al) == 5);
	CHECK(strcmp(al[0].title, "99 Problems") == 0 && strcmp(al[1].title, "Abbey Road") == 0);
	CHECK(library_albums(l, NULL, 1, 1, al) == 1 && strcmp(al[0].title, "Abbey Road") == 0);

	q.sort = LIB_SORT_YEAR;
	CHECK(library_albums(l, &q, 0, 8, al) == 5);
	CHECK(strcmp(al[0].title, "One") == 0 && al[0].year == 2001);
	for (int i = 1; i < 4; i++)
		CHECK(al[i].year <= al[i - 1].year && al[i].year > 0);
	CHECK(al[4].year == 0 && strcmp(al[4].title, "Greatest") == 0);

	/* LENGTH: longest first; equal lengths (Abbey Road and Hits, 99 Problems and Greatest) by title key. */
	q.sort = LIB_SORT_LENGTH;
	CHECK(library_albums(l, &q, 0, 8, al) == 5);
	const char *by_length[] = {"One", "Abbey Road", "Hits", "99 Problems", "Greatest"};
	for (int i = 0; i < 5; i++)
		CHECK(strcmp(al[i].title, by_length[i]) == 0);

	q.sort = LIB_SORT_ARTIST; /* artist keys: artist a, artist b, artist e, beatles, various artists */
	CHECK(library_albums(l, &q, 0, 8, al) == 5);
	const char *by_artist[] = {"One", "Greatest", "99 Problems", "Abbey Road", "Hits"};
	for (int i = 0; i < 5; i++)
		CHECK(strcmp(al[i].title, by_artist[i]) == 0);

	q.sort = LIB_SORT_RECENT;
	CHECK(library_albums(l, &q, 0, 8, al) == 5);
	/* Every album was added in the same second or later: ties by title. */
	sqlite3 *db;
	CHECK(sqlite3_open_v2(e.db, &db, SQLITE_OPEN_READONLY, NULL) == SQLITE_OK);
	long prev = 1L << 40;
	for (int i = 0; i < 5; i++) {
		sqlite3_stmt *s;
		CHECK(sqlite3_prepare_v2(db, "SELECT added FROM albums WHERE id = ?1", -1, &s, NULL) == SQLITE_OK);
		sqlite3_bind_int64(s, 1, al[i].id);
		CHECK(sqlite3_step(s) == SQLITE_ROW);
		long added = (long)sqlite3_column_int64(s, 0);
		CHECK(added <= prev);
		prev = added;
		sqlite3_finalize(s);
	}
	sqlite3_close(db);

	/* An artist filter composes with a sort. */
	lib_album_query_t beatles = {.artist_id = 0, .sort = LIB_SORT_YEAR, .genre_key = NULL};
	CHECK(library_albums(l, &beatles, 0, 1, al) == 1);
	lib_artist_t ar[8];
	size_t na = library_artists(l, NULL, 0, 8, ar);
	for (size_t i = 0; i < na; i++)
		if (strcmp(ar[i].name, "The Beatles") == 0) {
			beatles.artist_id = ar[i].id;
			CHECK(library_album_count(l, &beatles) == 1);
			CHECK(library_albums(l, &beatles, 0, 8, al) == 1 && strcmp(al[0].title, "Abbey Road") == 0);
		}
	library_writer_close(w);
	library_close(l);
	env_free(&e);
}

static void test_library_genres(void) {
	env_t e;
	env_init(&e);
	library_writer_t *w;
	library_t *l = sort_fixture(&e, &w);
	lib_genre_t g[4];
	memset(g, 0, sizeof g);
	/* The book's "Pop" and the empty genre do not count. */
	CHECK(library_genre_count(l) == 2);
	CHECK(library_genres(l, 0, 4, g) == 2);
	CHECK(strcmp(g[0].name, "Pop") == 0 && strcmp(g[0].key, "pop") == 0 && g[0].albums == 2);
	CHECK(strcmp(g[1].name, "Rock") == 0 && strcmp(g[1].key, "rock") == 0 && g[1].albums == 2);
	CHECK(library_genres(l, 1, 4, g) == 1 && strcmp(g[0].key, "rock") == 0);
	CHECK(library_genres(l, 2, 4, g) == 0);
	library_writer_close(w);
	library_close(l);
	env_free(&e);
}

static int64_t db_int(const char *db_path, const char *sql);
static void exec_sql(const char *db_path, const char *sql);

/* Deep pages and jumps start from the stored marks, and give what walking from the top gives; a library changed since
 * the marks were made is walked. */
static void test_library_track_marks(void) {
	enum { N = 3000 };
	env_t e;
	env_init(&e);
	library_t *l = env_open(&e);
	library_writer_t *w = l ? library_writer_open(l) : NULL;
	CHECK(w != NULL);
	if (!w) {
		library_close(l);
		env_free(&e);
		return;
	}
	CHECK(library_writer_begin(w));
	for (int i = 0; i < N; i++) {
		/* Two tracks to a title, so that marks fall between tracks of one title; a spread of first letters. */
		char title[16], rel[32], alb[16];
		snprintf(title, sizeof title, "%c%05d", 'a' + i / 2 * 26 / (N / 2), i / 2);
		snprintf(rel, sizeof rel, "M/%05d.flac", N - i);
		snprintf(alb, sizeof alb, "Album %03d", i / 30);
		media_tags_t t = tags(title, "A", "", alb);
		put(w, rel, &t, 1);
	}
	CHECK(library_writer_commit(w));
	/* Walked: the truth. */
	CHECK(db_int(e.db, "SELECT value FROM meta WHERE name = 'summary_stale'") == 1);
	lib_track_t *truth = calloc(N, sizeof *truth);
	CHECK(library_tracks(l, NULL, 0, N, truth) == N);
	size_t jumps[27];
	for (int c = 0; c < 26; c++) jumps[c] = library_track_offset(l, NULL, (char)('a' + c));
	CHECK(jumps[25] > 0);

	CHECK(library_writer_refresh_summary(w));
	CHECK(db_int(e.db, "SELECT value FROM meta WHERE name = 'summary_stale'") == 0);
	CHECK(db_int(e.db, "SELECT count(*) FROM track_marks") == 3); /* at 0, 1024 and 2048 */
	CHECK(library_track_count(l, NULL) == N);
	CHECK(db_int(e.db, "SELECT value FROM meta WHERE name = 'music_artists'") == 1);
	lib_counts_t counts;
	library_counts(l, &counts);
	CHECK(counts.tracks == N && counts.artists == 1 && counts.albums == N / 30 && counts.books == 0);
	CHECK(library_artist_count(l, NULL) == 1);
	static const size_t at[] = {0, 1, 1023, 1024, 1025, 2047, 2048, 2049, N - 32, N - 1};
	lib_track_t page[32];
	for (size_t k = 0; k < sizeof at / sizeof at[0]; k++) {
		size_t want = N - at[k] < 32 ? N - at[k] : 32;
		CHECK(library_tracks(l, NULL, at[k], 32, page) == want);
		for (size_t i = 0; i < want; i++) CHECK(strcmp(page[i].path, truth[at[k] + i].path) == 0);
	}
	CHECK(library_tracks(l, NULL, N, 32, page) == 0);
	for (int c = 0; c < 26; c++) CHECK(library_track_offset(l, NULL, (char)('a' + c)) == jumps[c]);
	/* A play's window, deep in the list. */
	size_t start = 2500;
	char **p = NULL;
	size_t n = library_track_queue(l, NULL, 100, &start, NULL, &p);
	CHECK(n == 100 && start == 10);
	for (size_t i = 0; i < n; i++) CHECK(strcmp(p[i], truth[2490 + i].path) == 0);
	library_free_paths(p, n);

	/* Changed: walked again, not read off marks that are out of date. */
	media_tags_t t = tags("a00000", "A", "", "Album");
	CHECK(library_writer_begin(w));
	put(w, "M/00000.flac", &t, 1);
	CHECK(library_writer_commit(w));
	CHECK(library_track_count(l, NULL) == N + 1);
	library_counts(l, &counts);
	CHECK(counts.tracks == N + 1);
	CHECK(library_tracks(l, NULL, 2048, 1, page) == 1 && strcmp(page[0].path, truth[2047].path) == 0);
	CHECK(library_writer_refresh_summary(w));
	library_counts(l, &counts);
	CHECK(counts.tracks == N + 1);
	CHECK(library_tracks(l, NULL, 2048, 1, page) == 1 && strcmp(page[0].path, truth[2047].path) == 0);
	CHECK(library_track_count(l, NULL) == N + 1);

	/* Other lists have no marks: an artist's goes on as before. */
	lib_track_query_t fav = {.scope = LIB_TRACKS_ALL, .favourites = true};
	CHECK(library_tracks(l, &fav, 2048, 1, page) == 0);
	free(truth);
	library_writer_close(w);
	library_close(l);
	env_free(&e);
}

/* The ids sql gives, in its order, into out (up to cap); how many. */
static size_t db_ids(const char *path, const char *sql, int64_t *out, size_t cap) {
	sqlite3 *db = NULL;
	sqlite3_stmt *s = NULL;
	size_t n = 0;
	if (sqlite3_open_v2(path, &db, SQLITE_OPEN_READONLY, NULL) == SQLITE_OK &&
		sqlite3_prepare_v2(db, sql, -1, &s, NULL) == SQLITE_OK)
		while (n < cap && sqlite3_step(s) == SQLITE_ROW) out[n++] = sqlite3_column_int64(s, 0);
	sqlite3_finalize(s);
	sqlite3_close(db);
	return n;
}

/* Every track by album and by artist: deep pages start from a group mark and A-Z jumps read the stored counts, and
 * give what the plain query gives, also after a change (the marks are built again) and while the summary is stale. */
static void test_library_group_marks(void) {
	enum { ALBUMS = 240, CAP = 4000 };
	env_t e;
	env_init(&e);
	library_t *l = env_open(&e);
	library_writer_t *w = l ? library_writer_open(l) : NULL;
	CHECK(w != NULL);
	if (!w) {
		library_close(l);
		env_free(&e);
		return;
	}
	CHECK(library_writer_begin(w));
	char album[16], artist[16], title[16], rel[48];
	for (int i = 0; i < ALBUMS; i++) {
		/* Every 8th album has the title of the one before (another album artist): a group key shared by two ids. */
		int named = i % 8 == 7 ? i - 1 : i;
		snprintf(album, sizeof album, "%c%03d", 'a' + named * 26 / ALBUMS, named);
		for (int j = 0, n = 1 + i * 7 % 13; j < n; j++) {
			int k = (i * 3 + j) % 60;
			snprintf(artist, sizeof artist, "%c%02d", 'a' + k * 26 / 60, k);
			snprintf(title, sizeof title, "t%02d", j);
			snprintf(rel, sizeof rel, "G/%03d/%02d.flac", i, j);
			char aa[16];
			snprintf(aa, sizeof aa, "aa%03d", i);
			media_tags_t t = tags(title, artist, aa, album);
			put(w, rel, &t, 1);
		}
	}
	CHECK(library_writer_commit(w));
	CHECK(library_writer_refresh_summary(w));

#define GM_ALBUM_ORDER "a.title_key, a.id, t.disc, t.number, t.title_key, t.path"
	static const char *const truth_sql[2] = {
		"SELECT t.id FROM tracks t JOIN albums a ON a.id = t.album_id WHERE t.is_book = 0 ORDER BY " GM_ALBUM_ORDER,
		"SELECT t.id FROM tracks t JOIN albums a ON a.id = t.album_id JOIN artists ar ON ar.id = t.artist_id"
		" WHERE t.is_book = 0 ORDER BY ar.name_key, ar.id, " GM_ALBUM_ORDER,
	};
	static const char *const below_sql[2] = {
		"SELECT count(*) FROM tracks t JOIN albums a ON a.id = t.album_id WHERE t.is_book = 0 AND a.title_key < '%c'",
		"SELECT count(*) FROM tracks t JOIN artists ar ON ar.id = t.artist_id WHERE t.is_book = 0 AND ar.name_key < '%c'",
	};
	int64_t *truth = calloc(CAP, sizeof *truth);
	lib_track_t *page = calloc(32, sizeof *page);
	for (int round = 0; round < 3; round++) {
		/* 0: fresh; 1: an album added and the summary stale; 2: refreshed again. */
		if (round == 1) {
			CHECK(library_writer_begin(w));
			for (int j = 0; j < 20; j++) {
				snprintf(title, sizeof title, "t%02d", j);
				snprintf(rel, sizeof rel, "H/%02d.flac", j);
				media_tags_t t = tags(title, "b00", "zz", "c000");
				put(w, rel, &t, 1);
			}
			CHECK(library_writer_commit(w));
			CHECK(db_int(e.db, "SELECT value FROM meta WHERE name = 'summary_stale'") == 1);
		}
		if (round == 2)
			CHECK(library_writer_refresh_summary(w));
		for (int k = 0; k < 2; k++) {
			lib_track_query_t q = {.scope = LIB_TRACKS_ALL, .sort = k ? LIB_TRACK_SORT_ARTIST : LIB_TRACK_SORT_ALBUM};
			size_t n = db_ids(e.db, truth_sql[k], truth, CAP);
			CHECK(n > 1500 && n < CAP);
			static const size_t probe[] = {0, 1, 31, 32, 33, 255, 256, 257, 511, 512, 513, 1023, 1024, 1025};
			for (size_t p = 0; p < sizeof probe / sizeof *probe + 3; p++) {
				size_t at = p < sizeof probe / sizeof *probe ? probe[p]
					  : p == sizeof probe / sizeof *probe ? (n > 32 ? n - 32 : 0)
					  : p == sizeof probe / sizeof *probe + 1 ? n - 1 : n;
				if (at > n) continue;
				size_t want = at >= n ? 0 : n - at < 32 ? n - at : 32;
				size_t got = library_tracks(l, &q, at, 32, page);
				CHECK(got == want);
				for (size_t i = 0; i < got && i < want; i++) CHECK(page[i].id == truth[at + i]);
			}
			for (char c = 'a'; c <= 'z'; c += 5) {
				char sql[256];
				snprintf(sql, sizeof sql, below_sql[k], c);
				CHECK(library_track_offset(l, &q, c) == (size_t)db_int(e.db, sql));
			}
		}
	}
#undef GM_ALBUM_ORDER
	free(page);
	free(truth);
	library_writer_close(w);
	library_close(l);
	env_free(&e);
}

/* Every track by added and by year: a deep page starts from a group mark (an album), and gives what the plain query
 * gives, with albums tied on added or year, undated ones, twins tied on value and title key (the id decides), and after
 * a change. */
static void test_library_group_marks_added_year(void) {
	enum { ALBUMS = 240, CAP = 4000 };
	env_t e;
	env_init(&e);
	library_t *l = env_open(&e);
	library_writer_t *w = l ? library_writer_open(l) : NULL;
	CHECK(w != NULL);
	if (!w) {
		library_close(l);
		env_free(&e);
		return;
	}
	CHECK(library_writer_begin(w));
	char album[16], aa[16], title[16], rel[48];
	for (int i = 0; i < ALBUMS; i++) {
		/* Albums in twins: two of one title (another album artist), with one year and, below, one added, so that only
		 * the id orders them. A year in twelve, ties; a third of the twins undated. */
		int named = i - i % 2;
		snprintf(album, sizeof album, "%c%03d", 'a' + named * 26 / ALBUMS, named);
		snprintf(aa, sizeof aa, "aa%03d", i);
		for (int j = 0, n = 1 + i * 7 % 13; j < n; j++) {
			snprintf(title, sizeof title, "t%02d", j);
			snprintf(rel, sizeof rel, "G/%03d/%02d.flac", i, j);
			media_tags_t t = tags(title, "A", aa, album);
			t.year = named / 2 % 3 == 0 ? 0 : 1990 + named / 2 * 5 % 12;
			put(w, rel, &t, 1);
		}
	}
	CHECK(library_writer_commit(w));
	/* Added ties: a library from before added was kept has its tracks' mtimes, shared by many. */
	exec_sql(e.db, "UPDATE albums SET added = 1000 + CAST(substr(title, 2) AS INTEGER) / 2 * 7 % 9");
	CHECK(db_int(e.db, "SELECT count(DISTINCT added) FROM albums") == 9);
	CHECK(db_int(e.db, "SELECT count(*) FROM albums WHERE year = 0") == ALBUMS / 3);
	CHECK(db_int(e.db, "SELECT count(*) FROM albums a JOIN albums b ON b.title_key = a.title_key AND b.id <> a.id"
					   " AND b.added = a.added AND b.year = a.year") == ALBUMS);

#define GM_ALBUM_ORDER "a.title_key, a.id, t.disc, t.number, t.title_key, t.path"
	static const lib_track_sort_t sorts[2] = {LIB_TRACK_SORT_ADDED, LIB_TRACK_SORT_YEAR};
	static const char *const truth_sql[2][2] = {
		{"SELECT t.id FROM tracks t JOIN albums a ON a.id = t.album_id WHERE t.is_book = 0"
		 " ORDER BY a.added DESC, " GM_ALBUM_ORDER,
		 "SELECT a.id FROM tracks t JOIN albums a ON a.id = t.album_id WHERE t.is_book = 0"
		 " ORDER BY a.added DESC, " GM_ALBUM_ORDER},
		{"SELECT t.id FROM tracks t JOIN albums a ON a.id = t.album_id WHERE t.is_book = 0"
		 " ORDER BY a.year = 0, a.year DESC, " GM_ALBUM_ORDER,
		 "SELECT a.id FROM tracks t JOIN albums a ON a.id = t.album_id WHERE t.is_book = 0"
		 " ORDER BY a.year = 0, a.year DESC, " GM_ALBUM_ORDER},
	};
#undef GM_ALBUM_ORDER
	int64_t *truth = calloc(CAP, sizeof *truth), *albums = calloc(CAP, sizeof *albums);
	size_t *at = calloc(4 * CAP, sizeof *at);
	lib_track_t *page = calloc(32, sizeof *page);
	for (int round = 0; round < 2; round++) {
		if (round == 1) { /* an album added through the writer: the marks are built again */
			CHECK(library_writer_begin(w));
			for (int j = 0; j < 20; j++) {
				snprintf(title, sizeof title, "t%02d", j);
				snprintf(rel, sizeof rel, "H/%02d.flac", j);
				media_tags_t t = tags(title, "A", "zz", "c000");
				t.year = 1995;
				put(w, rel, &t, 1);
			}
			CHECK(library_writer_commit(w));
		}
		for (int k = 0; k < 2; k++) {
			lib_track_query_t q = {.scope = LIB_TRACKS_ALL, .sort = sorts[k]};
			size_t n = db_ids(e.db, truth_sql[k][0], truth, CAP);
			CHECK(n > 1500 && n < CAP);
			CHECK(db_ids(e.db, truth_sql[k][1], albums, CAP) == n);
			size_t m = 0, grp = 0;
			static const size_t fixed[] = {0, 1, 255, 256, 257, 511, 512, 513};
			for (size_t i = 0; i < sizeof fixed / sizeof *fixed; i++) at[m++] = fixed[i];
			for (size_t i = 1; i < n; i++)
				if (albums[i] != albums[i - 1] && (grp++ % 16 == 0)) {
					at[m++] = i - 1;
					at[m++] = i;
					if (i + 1 < n)
						at[m++] = i + 1;
				}
			at[m++] = n - 1;
			CHECK(m < 4 * CAP);
			for (size_t i = 0; i < m; i++) {
				size_t want = n - at[i] < 32 ? n - at[i] : 32;
				size_t got = library_tracks(l, &q, at[i], 32, page);
				CHECK(got == want);
				for (size_t r = 0; r < got && r < want; r++) CHECK(page[r].id == truth[at[i] + r]);
			}
			CHECK(library_tracks(l, &q, n, 32, page) == 0);
			/* A play's window, deep in the list: its paths from the same mark. */
			size_t start = n - 500;
			char **p = NULL;
			size_t np = library_track_queue(l, &q, 100, &start, NULL, &p);
			CHECK(np == 100 && start == 10);
			CHECK(library_tracks(l, &q, n - 510, 32, page) == 32);
			for (size_t r = 0; r < 32 && r < np; r++) CHECK(strcmp(p[r], page[r].path) == 0);
			library_free_paths(p, np);
		}
	}
	free(page);
	free(at);
	free(albums);
	free(truth);
	library_writer_close(w);
	library_close(l);
	env_free(&e);
}

/* A play of a huge list takes part of it: memory, the save and the tap's wait stay bounded. */
static void test_library_track_queue(void) {
	env_t e;
	env_init(&e);
	library_t *l = env_open(&e);
	library_writer_t *w = l ? library_writer_open(l) : NULL;
	CHECK(w != NULL);
	if (!w) {
		library_close(l);
		env_free(&e);
		return;
	}
	for (int i = 0; i < 100; i++) {
		char title[16], rel[32];
		snprintf(title, sizeof title, "T%03d", i);
		snprintf(rel, sizeof rel, "Q/%03d.flac", i);
		media_tags_t t = tags(title, "A", "Album", "Rock");
		put(w, rel, &t, 1);
	}
	library_writer_close(w);
	lib_track_query_t all = {.scope = LIB_TRACKS_ALL};
	lib_track_t *tr = calloc(100, sizeof *tr);
	CHECK(library_tracks(l, &all, 0, 100, tr) == 100);
	char **p = NULL;

	/* It fits: the whole list. */
	size_t start = 42;
	size_t n = library_track_queue(l, &all, 100, &start, NULL, &p);
	CHECK(n == 100 && start == 42 && strcmp(p[42], tr[42].path) == 0);
	library_free_paths(p, n);

	/* A window on the row asked for, in the list's order, with a tenth of it before that row. */
	start = 50;
	n = library_track_queue(l, &all, 20, &start, NULL, &p);
	CHECK(n == 20 && start == 2);
	for (size_t i = 0; i < n; i++) CHECK(strcmp(p[i], tr[48 + i].path) == 0);
	library_free_paths(p, n);

	/* At the list's ends the window stays whole. */
	start = 0;
	n = library_track_queue(l, &all, 20, &start, NULL, &p);
	CHECK(n == 20 && start == 0 && strcmp(p[0], tr[0].path) == 0);
	library_free_paths(p, n);
	start = 99;
	n = library_track_queue(l, &all, 20, &start, NULL, &p);
	CHECK(n == 20 && start == 19 && strcmp(p[19], tr[99].path) == 0);
	library_free_paths(p, n);

	/* A shuffle draws from the whole list, not one stretch of it. */
	uint32_t seed = 7;
	start = 99;
	n = library_track_queue(l, &all, 20, &start, &seed, &p);
	CHECK(n > 0 && n <= 20 && start < n);
	int first = 100, last = -1;
	for (size_t i = 0; i < n; i++) {
		int at = -1;
		for (int k = 0; k < 100; k++)
			if (strcmp(p[i], tr[k].path) == 0) at = k;
		CHECK(at >= 0);
		if (at < first) first = at;
		if (at > last) last = at;
	}
	CHECK(last - first >= 50);
	library_free_paths(p, n);

	free(tr);
	library_close(l);
	env_free(&e);
}

/* The list is stored, made at the end of a scan: a page does not count every track of every genre. */
static void test_library_genres_stored(void) {
	env_t e;
	env_init(&e);
	library_writer_t *w;
	library_t *l = sort_fixture(&e, &w);
	CHECK(library_genre_count(l) == 2);
	media_tags_t t;
	memset(&t, 0, sizeof t);
	snprintf(t.title, sizeof t.title, "New");
	snprintf(t.artist, sizeof t.artist, "New");
	snprintf(t.album, sizeof t.album, "New");
	snprintf(t.genre, sizeof t.genre, "Jazz");
	CHECK(library_writer_begin(w));
	CHECK(library_writer_put(w, "new/1.flac", 1, 1, &t, 1));
	CHECK(library_writer_commit(w));
	CHECK(library_genre_count(l) == 2); /* until the scan's end */
	CHECK(library_writer_refresh_summary(w));
	CHECK(library_genre_count(l) == 3);
	lib_genre_t g[4];
	CHECK(library_genres(l, 0, 4, g) == 3 && strcmp(g[0].name, "Jazz") == 0 && g[0].albums == 1);
	/* A genre that lost its last track goes at once, whatever deleted it; the totals follow at the next refresh. */
	char **gone = NULL;
	size_t n_gone = 0;
	CHECK(library_forget_prefix(l, "new", &gone, &n_gone, NULL));
	library_free_paths(gone, n_gone);
	CHECK(library_genre_count(l) == 2);
	CHECK(library_genres(l, 0, 4, g) == 2 && strcmp(g[0].key, "pop") == 0);
	CHECK(library_writer_refresh_summary(w));
	CHECK(library_genre_count(l) == 2);
	library_writer_close(w);
	library_close(l);
	env_free(&e);
}

static void test_library_genre_name(void) {
	env_t e;
	env_init(&e);
	library_writer_t *w;
	library_t *l = sort_fixture(&e, &w);
	char name[64];
	/* Each key's name is the one the genre list gives it. */
	lib_genre_t g[4];
	size_t n = library_genres(l, 0, 4, g);
	CHECK(n == 2);
	for (size_t i = 0; i < n; i++)
		CHECK(library_genre_name(l, g[i].key, name, sizeof name) && strcmp(name, g[i].name) == 0);
	CHECK(library_genre_name(l, "rock", name, sizeof name) && strcmp(name, "Rock") == 0); /* 2 "Rock", 1 "rock" */
	/* Not a music genre: unknown, empty, or only a book's. */
	strcpy(name, "x");
	CHECK(!library_genre_name(l, "nope", name, sizeof name) && name[0] == '\0');
	CHECK(!library_genre_name(l, "", name, sizeof name) && name[0] == '\0');
	CHECK(!library_genre_name(l, NULL, name, sizeof name) && name[0] == '\0');
	/* A tie: the least bytewise; a book's spelling does not count. */
	CHECK(library_writer_begin(w));
	media_tags_t t = tags("j1", "Artist J", "", "Jazz Album");
	strcpy(t.genre, "jazz");
	put(w, "j/01.flac", &t, 1);
	t = tags("j2", "Artist J", "", "Jazz Album");
	strcpy(t.genre, "Jazz");
	put(w, "j/02.flac", &t, 1);
	t = tags("Chapter 2", "Narrator", "", "Spoken");
	strcpy(t.genre, "jazz");
	put(w, "Audiobooks/s/02.m4a", &t, 1);
	t = tags("Chapter 3", "Narrator", "", "Spoken");
	strcpy(t.genre, "Folk");
	put(w, "Audiobooks/s/03.m4a", &t, 1);
	CHECK(library_writer_commit(w));
	CHECK(library_writer_refresh_summary(w));
	CHECK(library_genre_name(l, "jazz", name, sizeof name) && strcmp(name, "Jazz") == 0);
	CHECK(library_genres(l, 0, 1, g) == 1 && strcmp(g[0].key, "jazz") == 0 && strcmp(g[0].name, name) == 0);
	CHECK(!library_genre_name(l, "folk", name, sizeof name));
	/* A name cut to the room given, on a character boundary. */
	char small[3];
	CHECK(library_genre_name(l, "rock", small, sizeof small) && strcmp(small, "Ro") == 0);
	library_writer_close(w);
	library_close(l);
	env_free(&e);
}

static void test_library_music_counts(void) {
	env_t e;
	env_init(&e);
	library_t *l = env_open(&e);
	size_t albums = 9, tracks = 9;
	library_music_counts(l, &albums, &tracks);
	CHECK(albums == 0 && tracks == 0); /* empty */
	library_close(l);
	env_free(&e);

	env_init(&e);
	library_writer_t *w;
	l = sort_fixture(&e, &w);
	/* Five albums of seven music tracks; the book's album and track are not counted. */
	lib_counts_t c;
	library_counts(l, &c);
	library_music_counts(l, &albums, &tracks);
	CHECK(albums == 5 && tracks == 7);
	CHECK(albums == c.albums && tracks == c.tracks);
	library_music_counts(l, NULL, &tracks);
	library_music_counts(l, &albums, NULL);
	CHECK(albums == 5 && tracks == 7);
	/* A rescan that finds fewer files: the counts follow. */
	CHECK(library_writer_begin(w));
	media_tags_t t = tags("Come Together", "The Beatles", "", "Abbey Road");
	strcpy(t.genre, "Rock");
	put(w, "b/01.flac", &t, 2);
	t = tags("Song", "Artist A", "", "One");
	put(w, "a/01.flac", &t, 2);
	size_t removed = 0;
	CHECK(library_writer_remove_unseen(w, 2, &removed));
	CHECK(library_writer_commit(w));
	library_counts(l, &c);
	library_music_counts(l, &albums, &tracks);
	CHECK(albums == 2 && tracks == 2);
	CHECK(albums == c.albums && tracks == c.tracks);
	library_writer_close(w);
	library_close(l);
	env_free(&e);
}

static void test_library_album_genre_filter(void) {
	env_t e;
	env_init(&e);
	library_writer_t *w;
	library_t *l = sort_fixture(&e, &w);
	lib_album_t al[8];
	lib_album_query_t q = {.artist_id = 0, .sort = LIB_SORT_TITLE, .genre_key = "pop"};
	CHECK(library_album_count(l, &q) == 2);
	CHECK(library_albums(l, &q, 0, 8, al) == 2);
	CHECK(strcmp(al[0].title, "Greatest") == 0 && strcmp(al[1].title, "Hits") == 0);
	q.sort = LIB_SORT_YEAR;
	CHECK(library_albums(l, &q, 0, 8, al) == 2 && strcmp(al[0].title, "Hits") == 0);
	q.genre_key = "nope";
	CHECK(library_album_count(l, &q) == 0 && library_albums(l, &q, 0, 8, al) == 0);
	q.genre_key = "";
	CHECK(library_album_count(l, &q) == 5);
	library_writer_close(w);
	library_close(l);
	env_free(&e);
}

static void test_library_letter_offsets(void) {
	env_t e;
	env_init(&e);
	library_writer_t *w;
	library_t *l = sort_fixture(&e, &w);
	lib_album_t al;
	lib_artist_t ar;
	lib_track_t tr;
	lib_album_query_t by_title = {.artist_id = 0, .sort = LIB_SORT_TITLE, .genre_key = NULL}, by_artist = {.artist_id = 0, .sort = LIB_SORT_ARTIST, .genre_key = NULL};
	size_t na = library_album_count(l, &by_title), nr = library_artist_count(l, NULL), nt = library_track_count(l, NULL);
	CHECK(library_album_offset(l, &by_title, '#') == 0 && library_artist_offset(l, NULL, '#') == 0 &&
		  library_track_offset(l, NULL, '#') == 0);
	size_t pa = 0, pr = 0, pt = 0;
	for (char c = 'a'; c <= 'z'; c++) {
		size_t oa = library_album_offset(l, &by_title, c), ob = library_album_offset(l, &by_artist, c);
		size_t or_ = library_artist_offset(l, NULL, c), ot = library_track_offset(l, NULL, c);
		CHECK(oa >= pa && or_ >= pr && ot >= pt);
		CHECK(oa <= na && ob <= na && or_ <= nr && ot <= nt);
		pa = oa, pr = or_, pt = ot;
	}
	/* "99 Problems" is the only title below "a"; the first row at or past
	 * the letter starts with it or later. */
	CHECK(library_album_offset(l, &by_title, 'a') == 1);
	CHECK(library_albums(l, &by_title, 1, 1, &al) == 1 && strcmp(al.title, "Abbey Road") == 0);
	CHECK(library_album_offset(l, &by_title, 'h') == 3); /* 99, Abbey, Greatest */
	CHECK(library_album_offset(l, &by_artist, 'b') == 3); /* artist a, artist b, artist e */
	CHECK(library_artist_offset(l, NULL, 'b') == 3);
	CHECK(library_artists(l, NULL, 3, 1, &ar) == 1 && strcmp(ar.name, "The Beatles") == 0);
	CHECK(library_track_offset(l, NULL, 's') == 5); /* come together, g1, h1, h2, p1 */
	CHECK(library_tracks(l, NULL, library_track_offset(l, NULL, 's'), 1, &tr) == 1 && tolower((unsigned char)tr.title[0]) >= 's');
	/* Other sorts have no strip. */
	lib_album_query_t yr = {.artist_id = 0, .sort = LIB_SORT_YEAR, .genre_key = NULL};
	CHECK(library_album_offset(l, &yr, 'h') == 0);
	library_writer_close(w);
	library_close(l);
	env_free(&e);
}

static void test_library_query_plans(void) {
	env_t e;
	env_init(&e);
	library_writer_t *w;
	library_t *l = sort_fixture(&e, &w);
	char plan[4096]; /* explain stops where this ends, and a check for what is absent would then pass */
	/* Every sort reads its index in order, with no sorter. */
	for (int sort = LIB_SORT_TITLE; sort < LIB_SORT_COUNT; sort++) {
		lib_album_query_t q = {.artist_id = 0, .sort = (lib_album_sort_t)sort, .genre_key = NULL};
		CHECK(library_plan(l, &q, false, plan, sizeof plan) > 0);
		CHECK(strstr(plan, "USE TEMP B-TREE") == NULL);
	}
	lib_album_query_t by_length = {.sort = LIB_SORT_LENGTH};
	CHECK(library_album_offset(l, &by_length, 'a') == 0);
	/* Tracks pick a page's ids from the covering index, in order; the one sorter is the page's own
	 * rows (a page, not the table). */
	/* An artist's tracks, whatever the kind of query: that artist's rows, not a walk of every title. */
	lib_track_query_t artist_queries[] = {{.scope = LIB_TRACKS_ARTIST, .id = 1},
										  {.scope = LIB_TRACKS_ARTIST, .id = 1, .sort = LIB_TRACK_SORT_ALBUM}};
	for (size_t i = 0; i < 2; i++) {
		for (int paths = 0; paths < 2; paths++) {
			CHECK(library_track_plan(l, &artist_queries[i], paths, plan, sizeof plan) > 0);
			CHECK(strstr(plan, "tracks_artist_id") != NULL && strstr(plan, "tracks_book_title") == NULL);
		}
	}
	/* Every path of the library, for a play: the index alone, no row made and no sort. */
	CHECK(library_track_plan(l, NULL, true, plan, sizeof plan) > 0);
	CHECK(strstr(plan, "COVERING INDEX tracks_book_title") != NULL);
	CHECK(strstr(plan, "albums") == NULL && strstr(plan, "USE TEMP B-TREE") == NULL);
	CHECK(library_plan(l, NULL, true, plan, sizeof plan) > 0);
	CHECK(strstr(plan, "COVERING INDEX tracks_book_title") != NULL);
	const char *sorter = strstr(plan, "USE TEMP B-TREE");
	CHECK(sorter != NULL && strstr(sorter + 1, "USE TEMP B-TREE") == NULL);
	/* The track sorts walk the index that holds their order: the sorter of "LAST n TERMS" only orders the rows of one key
	 * as they pass, and a full "FOR ORDER BY" would sort the library. A page's one full sorter is of its own rows. */
	static const struct {
		lib_track_sort_t sort;
		const char *index;
	} walks[] = {{LIB_TRACK_SORT_ARTIST, "artists_name_key"},
				 {LIB_TRACK_SORT_ALBUM, "albums_title_key"},
				 {LIB_TRACK_SORT_ADDED, "albums_added"},
				 {LIB_TRACK_SORT_YEAR, "albums_year"}};
	for (size_t i = 0; i < sizeof walks / sizeof *walks; i++) {
		lib_track_query_t q = {.scope = LIB_TRACKS_ALL, .sort = walks[i].sort};
		CHECK(library_track_plan(l, &q, true, plan, sizeof plan) > 0);
		CHECK(strstr(plan, walks[i].index) != NULL);
		CHECK(strstr(plan, "USE TEMP B-TREE FOR ORDER BY") == NULL);
		CHECK(strstr(plan, "USE TEMP B-TREE FOR LAST") != NULL);
		CHECK(library_track_plan(l, &q, false, plan, sizeof plan) > 0);
		CHECK(strstr(plan, walks[i].index) != NULL);
		sorter = strstr(plan, "USE TEMP B-TREE FOR ORDER BY");
		CHECK(sorter != NULL && strstr(sorter + 1, "USE TEMP B-TREE FOR ORDER BY") == NULL);
	}
	lib_track_query_t by_len = {.scope = LIB_TRACKS_ALL, .sort = LIB_TRACK_SORT_LENGTH};
	CHECK(library_track_plan(l, &by_len, true, plan, sizeof plan) > 0);
	CHECK(strstr(plan, "tracks_length") != NULL && strstr(plan, "USE TEMP B-TREE") == NULL);
	CHECK(library_track_plan(l, &by_len, false, plan, sizeof plan) > 0);
	CHECK(strstr(plan, "tracks_length") != NULL);
	sorter = strstr(plan, "USE TEMP B-TREE");
	CHECK(sorter != NULL && strstr(sorter + 1, "USE TEMP B-TREE") == NULL);
	/* A genre starts from that genre's rows, in every sort. */
	for (int sort = 0; sort < LIB_TRACK_SORT_COUNT; sort++) {
		lib_track_query_t q = {.scope = LIB_TRACKS_ALL, .sort = (lib_track_sort_t)sort, .genre_key = "rock"};
		for (int paths = 0; paths < 2; paths++) {
			CHECK(library_track_plan(l, &q, paths, plan, sizeof plan) > 0);
			CHECK(strstr(plan, "tracks_genre_key") != NULL);
		}
	}
	library_writer_close(w);
	library_close(l);
	env_free(&e);
}

static void test_library_album_aggregates(void) {
	env_t e;
	env_init(&e);
	library_t *l = env_open(&e);
	library_writer_t *w = l ? library_writer_open(l) : NULL;
	CHECK(w != NULL);
	if (!w) {
		library_close(l);
		env_free(&e);
		return;
	}
	media_tags_t t = tags("1", "A", "", "Lossy");
	strcpy(t.codec, "AAC");
	t.bits = 0;
	t.kbps = 320;
	t.year = 0;
	t.duration_ms = 1500;
	put(w, "L/1.m4a", &t, 1);
	t.kbps = 255;
	t.year = 1999;
	put(w, "L/2.m4a", &t, 1);
	t.year = 1997;
	t.kbps = 257;
	put(w, "L/3.m4a", &t, 1);
	t = tags("1", "A", "", "Mixed");
	put(w, "M/1.flac", &t, 1);
	t.rate = 48000;
	put(w, "M/2.flac", &t, 1);
	t = tags("1", "A", "", "Hi");
	t.bits = 24;
	t.rate = 96000;
	put(w, "H/1.flac", &t, 1);

	lib_album_t al[4];
	CHECK(library_albums(l, NULL, 0, 4, al) == 3);
	CHECK(strcmp(al[0].title, "Hi") == 0 && strcmp(al[0].format, "FLAC 24/96") == 0);
	/* (320 + 255 + 257) / 3 = 277.33 */
	CHECK(strcmp(al[1].title, "Lossy") == 0 && strcmp(al[1].format, "AAC 277k") == 0);
	CHECK(al[1].year == 1997 && al[1].tracks == 3 && al[1].duration_ms == 4500);
	CHECK(strcmp(al[2].title, "Mixed") == 0 && strcmp(al[2].format, "Mixed") == 0 && al[2].year == 0);

	library_writer_close(w);
	library_close(l);
	env_free(&e);
}

static void test_library_paging_and_order(void) {
	env_t e;
	env_init(&e);
	library_t *l = env_open(&e);
	library_writer_t *w = l ? library_writer_open(l) : NULL;
	CHECK(w != NULL);
	if (!w) {
		library_close(l);
		env_free(&e);
		return;
	}
	CHECK(library_writer_begin(w));
	for (int k = 0; k < 100; k++) {
		char title[16], rel[32];
		snprintf(title, sizeof title, "T%03d", k * 37 % 100);
		snprintf(rel, sizeof rel, "P/%03d.flac", k);
		media_tags_t t = tags(title, "A", "", "P");
		t.disc = 1 + k % 2;
		t.track = 50 - k / 2;
		put(w, rel, &t, 1);
	}
	CHECK(library_writer_commit(w));

	lib_track_query_t all = {.scope = LIB_TRACKS_ALL, .id = 0};
	CHECK(library_track_count(l, &all) == 100);
	CHECK(library_track_count(l, NULL) == 100);
	lib_track_t *tr = calloc(100, sizeof *tr);
	CHECK(library_tracks(l, &all, 90, 32, tr) == 10);
	for (int i = 0; i < 10; i++) {
		char want[16];
		snprintf(want, sizeof want, "T%03d", 90 + i);
		CHECK(strcmp(tr[i].title, want) == 0);
	}
	CHECK(library_tracks(l, &all, 100, 32, tr) == 0);
	CHECK(library_tracks(l, &all, 0, 100, tr) == 100);
	/* Pages of 7 put together are the whole list, in its order, for each sort. */
	lib_artist_t artist_a;
	CHECK(library_artists(l, NULL, 0, 1, &artist_a) == 1);
	lib_track_query_t sorts[] = {all, {.scope = LIB_TRACKS_ARTIST, .id = artist_a.id},
								 {.scope = LIB_TRACKS_ARTIST, .id = artist_a.id, .sort = LIB_TRACK_SORT_ALBUM}};
	lib_track_t *page = calloc(7, sizeof *page), *whole = calloc(100, sizeof *whole);
	for (size_t k = 0; k < sizeof sorts / sizeof sorts[0] && page && whole; k++) {
		size_t total = library_tracks(l, &sorts[k], 0, 100, whole);
		CHECK(total == 100);
		for (size_t off = 0; off < total; off += 7) {
			size_t got = library_tracks(l, &sorts[k], off, 7, page);
			CHECK(got == (total - off < 7 ? total - off : 7));
			for (size_t i = 0; i < got; i++) CHECK(page[i].id == whole[off + i].id);
		}
		/* A play's paths are the list's, in its order. */
		char **list = NULL;
		size_t listed = library_track_paths(l, &sorts[k], &list);
		CHECK(listed == total);
		for (size_t i = 0; i < listed && i < total; i++) CHECK(strcmp(list[i], whole[i].path) == 0);
		library_free_paths(list, listed);
	}
	free(page);
	free(whole);
	char **paths = NULL;
	size_t n = library_track_paths(l, &all, &paths);
	CHECK(n == 100 && paths != NULL);
	for (size_t i = 0; i < n && i < 100; i++) {
		CHECK(strncmp(paths[i], e.root, strlen(e.root)) == 0 && paths[i][strlen(e.root)] == '/');
		CHECK(strcmp(paths[i], tr[i].path) == 0);
	}
	library_free_paths(paths, n);

	/* An album: by disc, then number. */
	lib_album_t al;
	CHECK(library_albums(l, NULL, 0, 1, &al) == 1);
	lib_track_query_t q = {.scope = LIB_TRACKS_ALBUM, .id = al.id};
	CHECK(library_tracks(l, &q, 0, 100, tr) == 100);
	bool sorted = true;
	for (int i = 1; i < 100; i++)
		if (tr[i].disc < tr[i - 1].disc || (tr[i].disc == tr[i - 1].disc && tr[i].number <= tr[i - 1].number))
			sorted = false;
	CHECK(sorted);
	CHECK(tr[0].disc == 1 && tr[99].disc == 2);
	n = library_track_paths(l, &q, &paths);
	CHECK(n == 100 && strcmp(paths[0], tr[0].path) == 0 && strcmp(paths[99], tr[99].path) == 0);
	library_free_paths(paths, n);

	lib_track_t one;
	CHECK(library_track_by_path(l, tr[5].path, &one) && one.id == tr[5].id && strcmp(one.title, tr[5].title) == 0 && strcmp(one.format, "FLAC 16/44.1") == 0);
	CHECK(!library_track_by_path(l, "/elsewhere/P/000.flac", &one));
	/* library_has_paths: the same lookup without the row */
	CHECK(has_path(l, tr[5].path));
	CHECK(!has_path(l, "/elsewhere/P/000.flac"));
	char gone[600];
	snprintf(gone, sizeof gone, "%s.missing", tr[5].path);
	CHECK(!has_path(l, gone));
	/* Batched brief & duration lookups match library_track_by_path and report misses cleanly. */
	{
		const char *batch[4] = {tr[0].path, gone, "/elsewhere/P/000.flac", tr[5].path};
		lib_track_brief_t briefs[4];
		uint64_t durs[4];
		bool found_b[4], found_d[4];
		library_tracks_brief(l, batch, 4, briefs, found_b);
		CHECK(found_b[0] && !found_b[1] && !found_b[2] && found_b[3]);
		CHECK(strcmp(briefs[0].title, tr[0].title) == 0 && strcmp(briefs[0].artist, tr[0].artist) == 0 &&
		      briefs[0].duration_ms == tr[0].duration_ms);
		CHECK(strcmp(briefs[3].title, tr[5].title) == 0 && strcmp(briefs[3].artist, tr[5].artist) == 0 &&
		      briefs[3].duration_ms == tr[5].duration_ms);
		/* An expired deadline still makes progress, leaving the suffix for the next frame. */
		durs[1] = 123;
		found_d[1] = true;
		CHECK(library_lookup_paths_until(l, batch, 4, false, durs, found_d, 1) == 1);
		CHECK(found_d[0] && durs[0] == tr[0].duration_ms && found_d[1] && durs[1] == 123);
		CHECK(library_lookup_paths_until(l, batch + 1, 3, false, NULL, found_d + 1, 1) == 1);
		CHECK(!found_d[1]);
		library_tracks_durations(l, batch, 4, durs, found_d);
		CHECK(found_d[0] && !found_d[1] && !found_d[2] && found_d[3]);
		CHECK(durs[0] == tr[0].duration_ms && durs[1] == 0 && durs[2] == 0 && durs[3] == tr[5].duration_ms);
	}
	CHECK(one.cover[0] == '\0' && one.color == 0);
	/* Playlist rows inherit the album's ready cover, including on paged reads.
	 * A pending replacement must not expose its key as usable art. */
	sqlite3 *db = NULL;
	CHECK(sqlite3_open(e.db, &db) == SQLITE_OK);
	CHECK(sqlite3_exec(db, "UPDATE albums SET cover_src = '0123456789abcdef', cover_state = 1, color = 4660",
					   NULL, NULL, NULL) == SQLITE_OK);
	CHECK(library_track_by_path(l, tr[5].path, &one) && strcmp(one.cover, "0123456789abcdef") == 0 && one.color == 4660);
	CHECK(library_tracks(l, &q, 0, 1, &one) == 1 && strcmp(one.cover, "0123456789abcdef") == 0 && one.color == 4660);
	lib_track_brief_t brief;
	bool found_one;
	library_tracks_brief(l, (const char *const[]){tr[5].path}, 1, &brief, &found_one);
	CHECK(found_one && strcmp(brief.cover, "0123456789abcdef") == 0 && brief.color == 4660);
	CHECK(sqlite3_exec(db, "UPDATE albums SET cover_state = 0", NULL, NULL, NULL) == SQLITE_OK);
	CHECK(library_track_by_path(l, tr[5].path, &one) && one.cover[0] == '\0');
	library_tracks_brief(l, (const char *const[]){tr[5].path}, 1, &brief, &found_one);
	CHECK(found_one && brief.cover[0] == '\0');
	sqlite3_close(db);
	free(tr);

	library_writer_close(w);
	library_close(l);
	env_free(&e);
}

static void test_library_books_excluded(void) {
	env_t e;
	env_init(&e);
	library_t *l = env_open(&e);
	library_writer_t *w = l ? library_writer_open(l) : NULL;
	CHECK(w != NULL);
	if (!w) {
		library_close(l);
		env_free(&e);
		return;
	}
	media_tags_t t = tags("Chapter 1", "Narrator", "", "Book");
	put(w, "Audiobooks/Book/01.m4a", &t, 1);
	t = tags("Chapter 1", "Narrator", "", "Other Book");
	strcpy(t.genre, "Audiobook");
	put(w, "Spoken/02.mp3", &t, 1);
	t = tags("Song", "Singer", "", "Record");
	put(w, "Music/01.flac", &t, 1);

	lib_counts_t c;
	library_counts(l, &c);
	CHECK(c.books == 2 && c.tracks == 1 && c.albums == 1 && c.artists == 1);
	CHECK(library_album_count(l, NULL) == 1 && library_artist_count(l, NULL) == 1);
	CHECK(library_track_count(l, NULL) == 1);
	lib_artist_t ar[2];
	CHECK(library_artists(l, NULL, 0, 2, ar) == 1 && strcmp(ar[0].name, "Singer") == 0);
	lib_track_t tr[3];
	CHECK(library_tracks(l, NULL, 0, 3, tr) == 1 && strcmp(tr[0].title, "Song") == 0);
	char path[256];
	snprintf(path, sizeof path, "%s/Audiobooks/Book/01.m4a", e.root);
	CHECK(library_track_by_path(l, path, tr) && strcmp(tr[0].title, "Chapter 1") == 0);

	/* Where a track belongs: not a book's, and its artist is the album artist, as the Artists list has it. */
	int64_t album = 0, artist = 0;
	char name[128];
	CHECK(!library_track_place(l, path, &album, &artist, name, sizeof name));
	CHECK(!library_track_place(l, "/elsewhere/Music/01.flac", &album, &artist, name, sizeof name));
	lib_album_t al;
	CHECK(library_albums(l, NULL, 0, 1, &al) == 1);
	snprintf(path, sizeof path, "%s/Music/01.flac", e.root);
	CHECK(library_track_place(l, path, &album, &artist, name, sizeof name) && album == al.id && artist == ar[0].id && strcmp(name, "Singer") == 0);
	t = tags("Duet", "Guest", "Singer", "Duets");
	put(w, "Duets/01.flac", &t, 1);
	snprintf(path, sizeof path, "%s/Duets/01.flac", e.root);
	CHECK(library_track_place(l, path, &album, &artist, name, sizeof name) && album != al.id && artist == ar[0].id && strcmp(name, "Singer") == 0);

	library_writer_close(w);
	library_close(l);
	env_free(&e);
}

/* Two books as the fixture has them, beside a record: Book is part1.m4a
 * (no number) and part2.mp3 (number 2), Book 2 is one .m4b. */
static void books_fixture(library_t *l, library_writer_t *w) {
	(void)l;
	media_tags_t t = tags("Part 2", "", "", "Book");
	t.track = 2;
	t.duration_ms = 700;
	put(w, "Audiobooks/Book/part2.mp3", &t, 1);
	t = tags("Part 1", "", "", "Book");
	t.duration_ms = 500;
	put(w, "Audiobooks/Book/part1.m4a", &t, 1);
	t = tags("Book 2", "Narrator", "", "Book 2");
	t.duration_ms = 4000;
	put(w, "Audiobooks/Book/book2.m4b", &t, 1);
	strcpy(t.genre, "Folk"); /* a book's genre is not a genre of the library */
	put(w, "Audiobooks/Book/book2.m4b", &t, 1);
	t = tags("Song", "Singer", "", "Record");
	strcpy(t.genre, "Rock");
	put(w, "Music/01.flac", &t, 1);
}

static void test_library_books(void) {
	env_t e;
	env_init(&e);
	library_t *l = env_open(&e);
	library_writer_t *w = l ? library_writer_open(l) : NULL;
	CHECK(w != NULL);
	if (!w) {
		library_close(l);
		env_free(&e);
		return;
	}
	books_fixture(l, w);

	CHECK(library_book_count(l) == 2);
	lib_book_t b[4];
	memset(b, 0, sizeof b);
	CHECK(library_books(l, 0, 4, b) == 2);
	CHECK(strcmp(b[0].title, "Book") == 0 && strcmp(b[0].key, "Audiobooks/Book/part1.m4a") == 0);
	CHECK(b[0].files == 2 && b[0].duration_ms == 1200 && b[0].author[0] == '\0' && b[0].cover[0] == '\0');
	CHECK(strcmp(b[1].title, "Book 2") == 0 && strcmp(b[1].key, "Audiobooks/Book/book2.m4b") == 0);
	CHECK(b[1].files == 1 && b[1].duration_ms == 4000 && strcmp(b[1].author, "Narrator") == 0);
	CHECK(b[0].album_id != b[1].album_id);
	/* Paging. */
	CHECK(library_books(l, 1, 4, b + 2) == 1 && strcmp(b[2].title, "Book 2") == 0);
	CHECK(library_books(l, 2, 4, b + 2) == 0 && library_books(l, 0, 0, b + 2) == 0);

	lib_book_t one;
	CHECK(library_book_by_key(l, "Audiobooks/Book/part1.m4a", &one) && one.album_id == b[0].album_id);
	CHECK(one.files == 2 && one.duration_ms == 1200);
	CHECK(!library_book_by_key(l, "Audiobooks/Book/part2.mp3", &one));
	CHECK(!library_book_by_key(l, "Music/01.flac", &one));

	/* Progress through bookload_progress: the saved file is in the second part. */
	userdata_book_t sv;
	memset(&sv, 0, sizeof sv);
	snprintf(sv.file, sizeof sv.file, "Audiobooks/Book/part2.mp3");
	sv.pos_ms = 300;
	uint64_t done, total;
	bookload_progress(l, &b[0], &sv, &done, &total);
	CHECK(done == 800 && total == 1200);
	bookload_progress(l, &b[1], &sv, &done, &total); /* a place in another book's file: none */
	CHECK(done == 0 && total == 4000);
	bookload_progress(l, &b[0], NULL, &done, &total);
	CHECK(done == 0 && total == 1200);
	sv.finished = true;
	bookload_progress(l, &b[0], &sv, &done, &total);
	CHECK(done == 1200 && total == 1200);

	/* The book's files in disc, number, path order, and only those. */
	lib_track_query_t q = {.scope = LIB_TRACKS_BOOK, .id = b[0].album_id};
	lib_track_t tr[4];
	CHECK(library_track_count(l, &q) == 2 && library_tracks(l, &q, 0, 4, tr) == 2);
	CHECK(strcmp(tr[0].title, "Part 1") == 0 && strcmp(tr[1].title, "Part 2") == 0);
	char path[256];
	snprintf(path, sizeof path, "%s/Audiobooks/Book/part2.mp3", e.root);
	CHECK(strcmp(tr[1].path, path) == 0);
	char **paths;
	CHECK(library_track_paths(l, &q, &paths) == 2 && strcmp(paths[1], path) == 0);
	library_free_paths(paths, 2);
	q.id = b[1].album_id;
	CHECK(library_track_count(l, &q) == 1);
	/* A record is not a book. */
	lib_album_t al;
	CHECK(library_albums(l, NULL, 0, 1, &al) == 1);
	q.id = al.id;
	CHECK(library_track_count(l, &q) == 0 && library_tracks(l, &q, 0, 4, tr) == 0);

	CHECK(strcmp(library_root(l), e.root) == 0);
	char rel[64];
	CHECK(library_rel(l, path, rel, sizeof rel) && strcmp(rel, "Audiobooks/Book/part2.mp3") == 0);
	CHECK(!library_rel(l, "/elsewhere/Audiobooks/x", rel, sizeof rel));
	CHECK(!library_rel(l, e.root, rel, sizeof rel));
	CHECK(!library_rel(l, path, rel, 10));

	library_writer_close(w);
	library_close(l);
	env_free(&e);
}

static void test_library_books_hidden_elsewhere(void) {
	env_t e;
	env_init(&e);
	library_t *l = env_open(&e);
	library_writer_t *w = l ? library_writer_open(l) : NULL;
	CHECK(w != NULL);
	if (!w) {
		library_close(l);
		env_free(&e);
		return;
	}
	books_fixture(l, w);
	lib_counts_t c;
	library_counts(l, &c);
	CHECK(c.books == 3 && c.tracks == 1 && c.albums == 1 && c.artists == 1);
	CHECK(library_album_count(l, NULL) == 1 && library_artist_count(l, NULL) == 1);
	CHECK(library_track_count(l, NULL) == 1);
	CHECK(library_writer_refresh_summary(w));
	CHECK(library_genre_count(l) == 1);
	lib_genre_t g[4];
	CHECK(library_genres(l, 0, 4, g) == 1 && strcmp(g[0].name, "Rock") == 0 && g[0].albums == 1);
	lib_album_t al[4];
	CHECK(library_albums(l, NULL, 0, 4, al) == 1 && strcmp(al[0].title, "Record") == 0);
	lib_artist_t ar[4];
	CHECK(library_artists(l, NULL, 0, 4, ar) == 1 && strcmp(ar[0].name, "Singer") == 0);
	lib_track_t tr[4];
	CHECK(library_tracks(l, NULL, 0, 4, tr) == 1 && strcmp(tr[0].title, "Song") == 0);
	library_writer_close(w);
	library_close(l);
	env_free(&e);
}

/* Only a file without a title tag is untagged: one whose title tag spells
 * its file name stays in its own album. */
static void test_library_untagged_needs_no_title_tag(void) {
	env_t e;
	env_init(&e);
	library_t *l = env_open(&e);
	library_writer_t *w = l ? library_writer_open(l) : NULL;
	CHECK(w != NULL);
	if (!w) {
		library_close(l);
		env_free(&e);
		return;
	}
	media_tags_t t = tags("One", "Artist", "", "Album");
	put(w, "F/01.flac", &t, 1);
	t = tags("05 - zz", "", "", "");
	put(w, "F/05 - zz.flac", &t, 1); /* a title tag that spells the name */
	t = tags("06 - yy", "", "", "");
	t.title_from_name = true;
	put(w, "F/06 - yy.flac", &t, 1);
	lib_album_t al[4];
	CHECK(library_albums(l, NULL, 0, 4, al) == 2);
	CHECK(strcmp(al[0].title, "Album") == 0 && al[0].tracks == 2);
	CHECK(strcmp(al[1].title, "F") == 0 && al[1].tracks == 1);
	lib_track_t tr[4];
	lib_track_query_t q = {.scope = LIB_TRACKS_ALBUM, .id = al[0].id};
	CHECK(library_tracks(l, &q, 0, 4, tr) == 2);
	CHECK(strcmp(tr[0].title, "One") == 0 && strcmp(tr[1].title, "06 - yy") == 0 && tr[1].number == 6);
	CHECK(strcmp(tr[1].artist, "Artist") == 0);
	library_writer_close(w);
	library_close(l);
	env_free(&e);
}

static void test_library_ids_stable_across_put(void) {
	env_t e;
	env_init(&e);
	library_t *l = env_open(&e);
	library_writer_t *w = l ? library_writer_open(l) : NULL;
	CHECK(w != NULL);
	if (!w) {
		library_close(l);
		env_free(&e);
		return;
	}
	media_tags_t t1 = tags("One", "A", "", "Album");
	put(w, "X/1.flac", &t1, 1);
	media_tags_t t2 = tags("Two", "A", "", "Album");
	put(w, "X/2.flac", &t2, 1);
	lib_album_t before, after;
	CHECK(library_albums(l, NULL, 0, 1, &before) == 1);
	lib_artist_t ar_before, ar_after;
	CHECK(library_artists(l, NULL, 0, 1, &ar_before) == 1);
	lib_track_t tr_before, tr_after;
	lib_track_query_t q = {.scope = LIB_TRACKS_ALBUM, .id = before.id};
	CHECK(library_tracks(l, &q, 0, 1, &tr_before) == 1);

	/* An album sorting first appears; the track is put again, changed. */
	media_tags_t t3 = tags("Zero", "B", "", "Aardvark");
	put(w, "Y/1.flac", &t3, 2);
	t1.duration_ms = 5000;
	strcpy(t1.title, "One (remastered)");
	CHECK(library_writer_put(w, "X/1.flac", 2, 200, &t1, 2));
	CHECK(library_album(l, before.id, &after));
	CHECK(after.duration_ms == 6000 && after.tracks == 2);
	CHECK(library_artists(l, NULL, 0, 1, &ar_after) == 1 && ar_after.id == ar_before.id);
	CHECK(library_tracks(l, &q, 0, 1, &tr_after) == 1 && tr_after.id == tr_before.id);
	CHECK(strcmp(tr_after.title, "One (remastered)") == 0);

	/* Moved to another album: the old one's aggregates follow. */
	strcpy(t2.album, "Aardvark");
	strcpy(t2.artist, "B");
	put(w, "X/2.flac", &t2, 2);
	CHECK(library_album(l, before.id, &after) && after.tracks == 1 && after.duration_ms == 5000);
	/* No album artist: X's "Aardvark" is not Y's. */
	CHECK(library_album_count(l, NULL) == 3);

	library_writer_close(w);
	library_close(l);
	env_free(&e);
}

static void test_library_remove_unseen(void) {
	env_t e;
	env_init(&e);
	library_t *l = env_open(&e);
	library_writer_t *w = l ? library_writer_open(l) : NULL;
	CHECK(w != NULL);
	if (!w) {
		library_close(l);
		env_free(&e);
		return;
	}
	media_tags_t t = tags("1", "A", "", "X");
	put(w, "X/1.flac", &t, 1);
	t = tags("2", "A", "", "X");
	put(w, "X/2.flac", &t, 1);
	t = tags("1", "B", "", "Y");
	put(w, "Y/1.flac", &t, 1);
	t = tags("1", "C", "", "Xa");
	put(w, "Xa/1.flac", &t, 1);

	/* Scan 2: X/1 unchanged, X/2 changed on disk, Y and Xa gone. */
	CHECK(library_writer_check(w, "X/1.flac", 1, 100, 2) == 1);
	CHECK(library_writer_check(w, "X/2.flac", 2, 100, 2) == 0);
	CHECK(library_writer_check(w, "X/2.flac", 1, 101, 2) == 0);
	CHECK(library_writer_check(w, "Z/new.flac", 1, 100, 2) == 0);
	size_t removed = 0;
	CHECK(library_writer_remove_unseen(w, 2, &removed));
	CHECK(removed == 3);
	lib_counts_t c;
	library_counts(l, &c);
	CHECK(c.tracks == 1 && c.albums == 1 && c.artists == 1);
	lib_album_t al;
	CHECK(library_albums(l, NULL, 0, 1, &al) == 1 && strcmp(al.title, "X") == 0 && al.tracks == 1);

	/* A directory that could not be read keeps its tracks; X/ is not Xa/. */
	t = tags("1", "C", "", "Xa");
	put(w, "Xa/1.flac", &t, 3);
	CHECK(library_writer_mark_seen_under(w, "X", 4));
	CHECK(library_writer_remove_unseen(w, 4, &removed));
	CHECK(removed == 1);
	CHECK(library_track_count(l, NULL) == 1);
	CHECK(library_writer_mark_seen_under(w, "", 5));
	CHECK(library_writer_remove_unseen(w, 5, NULL));
	CHECK(library_track_count(l, NULL) == 1);
	CHECK(library_writer_mark_seen_under(w, "X/", 6));
	CHECK(library_writer_remove_unseen(w, 6, &removed) && removed == 0);

	library_writer_close(w);
	library_close(l);
	env_free(&e);
}

/* This process's write calls so far (/proc/self/io's syscw). False where
 * there is no such file. */
static bool proc_writes(uint64_t *syscw) {
	char buf[512];
	FILE *f = fopen("/proc/self/io", "r");
	if (!f)
		return false;
	size_t n = fread(buf, 1, sizeof buf - 1, f);
	fclose(f);
	buf[n] = '\0';
	const char *w = strstr(buf, "syscw: ");
	if (!w)
		return false;
	*syscw = strtoull(w + 7, NULL, 10);
	return true;
}

/* Puts inside a transaction write nothing to disk until it commits: a put's
 * savepoint journal, and any other temporary data, is kept in memory (it
 * went to a temporary file, some 60 KB a put). */
static void test_library_puts_write_nothing_before_commit(void) {
	env_t e;
	env_init(&e);
	library_t *l = env_open(&e);
	library_writer_t *w = l ? library_writer_open(l) : NULL;
	CHECK(w != NULL);
	uint64_t before, after;
	if (!w || !proc_writes(&before)) {
		library_writer_close(w);
		library_close(l);
		env_free(&e);
		return;
	}
	CHECK(library_writer_begin(w));
	CHECK(proc_writes(&before));
	for (int i = 0; i < 200; i++) {
		char rel[64], title[64], album[32];
		snprintf(rel, sizeof rel, "Artist %d/Album %d/%02d.flac", i / 40, i / 10, i % 10);
		snprintf(title, sizeof title, "A rather long title for track number %d", i);
		snprintf(album, sizeof album, "Album %d", i / 10);
		media_tags_t t = tags(title, "Someone", "", album);
		t.track = i % 10 + 1;
		put(w, rel, &t, 1);
	}
	CHECK(proc_writes(&after));
	CHECK(after == before);
	if (after != before)
		fprintf(stderr, "puts: %llu writes before the commit\n", (unsigned long long)(after - before));
	CHECK(library_writer_commit(w));

	lib_counts_t c;
	library_counts(l, &c);
	CHECK(c.tracks == 200 && c.albums == 20 && c.artists == 1);
	lib_album_t al;
	CHECK(library_albums(l, NULL, 0, 1, &al) == 1 && strcmp(al.title, "Album 0") == 0 && al.tracks == 10);
	CHECK(al.duration_ms == 10000 && strcmp(al.artist, "Someone") == 0);

	library_writer_close(w);
	library_close(l);
	env_free(&e);
}

/* A scan that finds its tracks unchanged writes nothing: check counts them
 * seen without rewriting their rows (it rewrote every one, which grew the
 * WAL and made the checkpoint copy it all back). What it did not see is
 * still removed. */
static void test_library_check_writes_nothing(void) {
	env_t e;
	env_init(&e);
	library_t *l = env_open(&e);
	library_writer_t *w = l ? library_writer_open(l) : NULL;
	CHECK(w != NULL);
	uint64_t before, after;
	if (!w || !proc_writes(&before)) {
		library_writer_close(w);
		library_close(l);
		env_free(&e);
		return;
	}
	char rel[200][64];
	CHECK(library_writer_begin(w));
	for (int i = 0; i < 200; i++) {
		char album[32];
		snprintf(rel[i], sizeof rel[i], "Artist/Album %d/%02d.flac", i / 10, i % 10);
		snprintf(album, sizeof album, "Album %d", i / 10);
		media_tags_t t = tags(rel[i], "Someone", "", album);
		put(w, rel[i], &t, 1);
	}
	CHECK(library_writer_commit(w));
	library_writer_close(w);
	CHECK(library_writer_checkpoint(w = library_writer_open(l)));

	uint32_t scan = library_writer_new_scan_id(w);
	CHECK(scan == 2);
	CHECK(proc_writes(&before));
	CHECK(library_writer_begin(w));
	for (int i = 0; i < 200; i++)
		CHECK(library_writer_check(w, rel[i], 1, 100, scan) == 1);
	CHECK(library_writer_commit(w));
	CHECK(proc_writes(&after));
	CHECK(after == before);
	if (after != before)
		fprintf(stderr, "check: %llu writes\n", (unsigned long long)(after - before));
	size_t removed = 99;
	CHECK(library_writer_remove_unseen(w, scan, &removed) && removed == 0);

	/* The next scan sees 150 of them: the other 50 go. */
	scan = library_writer_new_scan_id(w);
	CHECK(scan == 3);
	CHECK(library_writer_begin(w));
	for (int i = 0; i < 150; i++)
		CHECK(library_writer_check(w, rel[i], 1, 100, scan) == 1);
	CHECK(library_writer_commit(w));
	CHECK(library_writer_remove_unseen(w, scan, &removed) && removed == 50);
	CHECK(library_track_count(l, NULL) == 150 && library_album_count(l, NULL) == 15);

	library_writer_close(w);
	library_close(l);
	env_free(&e);
}

/* A library holding one track, closed again. */
static void make_one_track(env_t *e) {
	library_t *l = env_open(e);
	library_writer_t *w = l ? library_writer_open(l) : NULL;
	CHECK(w != NULL);
	if (w) {
		media_tags_t t = tags("Song", "A", "", "Album");
		put(w, "A/1.flac", &t, 1);
		library_writer_close(w);
	}
	library_close(l);
}

static size_t tracks_after_open(env_t *e) {
	library_t *l = env_open(e);
	if (!l)
		return (size_t)-1;
	lib_counts_t c;
	library_counts(l, &c);
	CHECK(strcmp(library_journal_mode(l), "wal") == 0);
	library_close(l);
	return c.tracks + c.books;
}

static void test_library_reopen_keeps_index(void) {
	env_t e;
	env_init(&e);
	make_one_track(&e);
	CHECK(tracks_after_open(&e) == 1);
	CHECK(tracks_after_open(&e) == 1);
	env_free(&e);
}

static void test_library_open_recreates_garbage_db(void) {
	env_t e;
	env_init(&e);
	char dir[128];
	snprintf(dir, sizeof dir, "%s/state", e.dir);
	CHECK(mkdir(dir, 0755) == 0);
	unsigned char junk[4096];
	uint32_t x = 12345;
	for (size_t i = 0; i < sizeof junk; i++) {
		x = x * 1103515245u + 12345u;
		junk[i] = (unsigned char)(x >> 16);
	}
	FILE *f = fopen(e.db, "wb");
	CHECK(f != NULL);
	if (f) {
		CHECK(fwrite(junk, 1, sizeof junk, f) == sizeof junk);
		fclose(f);
	}
	CHECK(tracks_after_open(&e) == 0);
	make_one_track(&e);
	CHECK(tracks_after_open(&e) == 1);
	env_free(&e);
}

static void test_library_open_recreates_old_version(void) {
	env_t e;
	env_init(&e);
	make_one_track(&e);
	sqlite3 *db = NULL;
	CHECK(sqlite3_open(e.db, &db) == SQLITE_OK);
	CHECK(sqlite3_exec(db, "PRAGMA user_version = 0", NULL, NULL, NULL) == SQLITE_OK);
	sqlite3_close(db);
	CHECK(tracks_after_open(&e) == 0);

	/* Version 1 (before text was composed to NFC) is rebuilt too. */
	make_one_track(&e);
	CHECK(sqlite3_open(e.db, &db) == SQLITE_OK);
	CHECK(sqlite3_exec(db, "PRAGMA user_version = 1", NULL, NULL, NULL) == SQLITE_OK);
	sqlite3_close(db);
	CHECK(tracks_after_open(&e) == 0);

	/* The current version without a tracks table. */
	make_one_track(&e);
	CHECK(sqlite3_open(e.db, &db) == SQLITE_OK);
	CHECK(sqlite3_exec(db, "DROP TABLE tracks", NULL, NULL, NULL) == SQLITE_OK);
	sqlite3_close(db);
	CHECK(tracks_after_open(&e) == 0);
	make_one_track(&e);
	CHECK(tracks_after_open(&e) == 1);
	env_free(&e);
}

/* The single integer sql gives on the database at path, or -1. */
static int64_t db_int(const char *path, const char *sql) {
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

/* What takes a version-12 database back to 11, a version-11 one back to 10 (its trigger aside), and a version-9 one
 * back to 8: the tests below make older ones from today's, UNDO_12 first. */
#define UNDO_12                                                                                              \
	"DROP INDEX tracks_book_series; DROP INDEX tracks_book_author; ALTER TABLE tracks DROP COLUMN series;"   \
	" ALTER TABLE tracks DROP COLUMN series_part; ALTER TABLE tracks DROP COLUMN series_key;"                \
	" ALTER TABLE tracks DROP COLUMN author_key; ALTER TABLE tracks DROP COLUMN series_num;"
#define UNDO_11 "DROP INDEX artists_tracks; DROP INDEX artists_albums; DROP INDEX tracks_length; DROP INDEX albums_length;" \
	" ALTER TABLE artists DROP COLUMN tracks; ALTER TABLE artists DROP COLUMN albums;"
/* Version 10's tracks_summary_update, before artist_id was in it. */
#define SUMMARY_UPDATE_10                                                                                    \
	"CREATE TRIGGER tracks_summary_update AFTER UPDATE OF genre, genre_key, album_id, is_book, title_key, path"  \
	" ON tracks BEGIN UPDATE meta SET value = 1 WHERE name = 'summary_stale' AND value = 0; END;"
#define UNDO_9                                                                                               \
	"DROP TRIGGER tracks_summary_insert; DROP TRIGGER tracks_summary_delete; DROP TRIGGER tracks_summary_update;" \
	" DROP TABLE genres; DROP TABLE track_marks; DELETE FROM meta WHERE name IN ('summary_stale', 'music_tracks', 'music_artists');"

/* Step 3a's schema, as its databases hold it (user_version 2). */
static const char schema2_sql[] =
	"CREATE TABLE artists(id INTEGER PRIMARY KEY, name TEXT NOT NULL UNIQUE, name_key TEXT NOT NULL);"
	"CREATE TABLE albums("
	" id INTEGER PRIMARY KEY, identity TEXT NOT NULL UNIQUE, title TEXT NOT NULL, title_key TEXT NOT NULL,"
	" artist TEXT NOT NULL DEFAULT '', artist_key TEXT NOT NULL DEFAULT '', artist_id INTEGER,"
	" year INTEGER NOT NULL DEFAULT 0, tracks INTEGER NOT NULL DEFAULT 0, duration_ms INTEGER NOT NULL DEFAULT 0,"
	" format TEXT NOT NULL DEFAULT '');"
	"CREATE TABLE tracks("
	" id INTEGER PRIMARY KEY, path TEXT NOT NULL UNIQUE, folder TEXT NOT NULL, mtime INTEGER NOT NULL,"
	" size INTEGER NOT NULL, title TEXT NOT NULL, artist TEXT NOT NULL, album_artist TEXT NOT NULL,"
	" album TEXT NOT NULL, genre TEXT NOT NULL, disc INTEGER NOT NULL, number INTEGER NOT NULL,"
	" year INTEGER NOT NULL, duration_ms INTEGER NOT NULL, rate INTEGER NOT NULL, bits INTEGER NOT NULL,"
	" channels INTEGER NOT NULL, codec TEXT NOT NULL, kbps INTEGER NOT NULL, is_book INTEGER NOT NULL,"
	" cover_offset INTEGER NOT NULL, cover_length INTEGER NOT NULL, cover_mime TEXT NOT NULL,"
	" title_key TEXT NOT NULL, album_id INTEGER NOT NULL, artist_id INTEGER NOT NULL, seen INTEGER NOT NULL);"
	"CREATE INDEX tracks_title_key ON tracks(title_key, path);"
	"CREATE INDEX tracks_album_id ON tracks(album_id);"
	"CREATE INDEX tracks_artist_id ON tracks(artist_id);"
	"CREATE INDEX tracks_seen ON tracks(seen);"
	"CREATE INDEX albums_title_key ON albums(title_key, artist_key);"
	"CREATE INDEX artists_name_key ON artists(name_key);"
	"PRAGMA user_version = 2;";

/* A step 3a database (in WAL, as 3a left them) holding two tracks of one
 * album: mtimes 1000 and 2000, genres "Rock" and "Pop". */
static void make_v2_db(const env_t *e) {
	char dir[128];
	snprintf(dir, sizeof dir, "%s/state", e->dir);
	CHECK(mkdir(dir, 0755) == 0);
	sqlite3 *db = NULL;
	CHECK(sqlite3_open(e->db, &db) == SQLITE_OK);
	CHECK(sqlite3_exec(db, "PRAGMA journal_mode = WAL", NULL, NULL, NULL) == SQLITE_OK);
	CHECK(sqlite3_exec(db, schema2_sql, NULL, NULL, NULL) == SQLITE_OK);
	CHECK(sqlite3_exec(db,
					   "INSERT INTO artists VALUES(1, 'A', 'a');"
					   "INSERT INTO albums(id, identity, title, title_key, artist, artist_key, artist_id, tracks)"
					   " VALUES(1, 'f' || char(31) || 'Album' || char(31) || 'A', 'Album', 'album', 'A', 'a', 1, 2);"
					   "INSERT INTO tracks VALUES(1, 'A/1.flac', 'A', 1000, 100, 'One', 'A', '', 'Album', 'Rock', 0, 1,"
					   " 0, 1000, 44100, 16, 2, 'FLAC', 0, 0, 0, 0, '', 'one', 1, 1, 1);"
					   "INSERT INTO tracks VALUES(2, 'A/2.flac', 'A', 2000, 100, 'Two', 'A', '', 'Album', 'Pop', 0, 2,"
					   " 0, 1000, 44100, 16, 2, 'FLAC', 0, 0, 0, 0, '', 'two', 1, 1, 1);",
					   NULL, NULL, NULL) == SQLITE_OK);
	sqlite3_close(db);
}

static void test_library_migrates_v2_keeps_rows(void) {
	env_t e;
	env_init(&e);
	make_v2_db(&e);
	char dir[128];
	snprintf(dir, sizeof dir, "%s/state", e.dir);

	library_t *l = env_open(&e);
	if (l) {
		CHECK(library_track_count(l, NULL) == 2);
		lib_track_t tr[2];
		CHECK(library_tracks(l, NULL, 0, 2, tr) == 2 && strcmp(tr[0].title, "One") == 0);
		lib_album_t al;
		memset(&al, 0xff, sizeof al);
		CHECK(library_album(l, 1, &al) && strcmp(al.title, "Album") == 0 && al.cover[0] == '\0' && al.color == 0);
		char covers[160];
		snprintf(covers, sizeof covers, "%s/covers", dir);
		CHECK(strcmp(library_covers_dir(l), covers) == 0);
		/* The writer's statements know the new columns; a put keeps the album's added. */
		library_writer_t *w = library_writer_open(l);
		CHECK(w != NULL);
		if (w) {
			media_tags_t t = tags("Three", "A", "", "Album");
			strcpy(t.genre, "The Blues");
			put(w, "A/3.flac", &t, 2);
			library_writer_close(w);
		}
		library_close(l);
	}
	CHECK(db_int(e.db, "PRAGMA user_version") == 12);
	CHECK(db_int(e.db, "SELECT count(*) FROM tracks") == 3);
	CHECK(db_int(e.db, "SELECT count(*) FROM playlists") == 0);
	CHECK(db_int(e.db, "SELECT added FROM tracks WHERE id = 1") == 1000);
	CHECK(db_int(e.db, "SELECT added FROM tracks WHERE id = 2") == 2000);
	CHECK(db_int(e.db, "SELECT genre_key = 'rock' FROM tracks WHERE id = 1") == 1);
	CHECK(db_int(e.db, "SELECT genre_key = 'pop' FROM tracks WHERE id = 2") == 1);
	/* A track put after the migration: added is when it was first put. */
	CHECK(db_int(e.db, "SELECT added >= 1700000000 FROM tracks WHERE path = 'A/3.flac'") == 1);
	CHECK(db_int(e.db, "SELECT genre_key = 'the blues' FROM tracks WHERE path = 'A/3.flac'") == 1);
	CHECK(db_int(e.db, "SELECT added = (SELECT max(added) FROM tracks) FROM albums WHERE id = 1") == 1);
	CHECK(db_int(e.db, "SELECT cover_state + length(cover_src) + color FROM albums WHERE id = 1") == 0);
	CHECK(db_int(e.db, "SELECT count(*) FROM sqlite_schema WHERE type = 'index' AND sql LIKE '%(genre_key)'") == 1);
	CHECK(db_int(e.db, "SELECT count(*) FROM sqlite_schema WHERE type = 'index' AND"
					   " sql LIKE '%(is_book, title_key, path)'") == 1);
	CHECK(db_int(e.db, "SELECT count(*) FROM sqlite_schema WHERE type = 'index' AND sql LIKE '%albums(added DESC, title_key) WHERE tracks > 0'") == 1);
	CHECK(db_int(e.db, "SELECT count(*) FROM sqlite_schema WHERE type = 'index' AND"
					   " sql LIKE '%albums((year = 0), year DESC, title_key) WHERE tracks > 0'") == 1);
	CHECK(db_int(e.db, "SELECT count(*) FROM sqlite_schema WHERE type = 'index' AND"
					   " sql LIKE '%albums(artist_key, year, title_key) WHERE tracks > 0'") == 1);
	env_free(&e);
}

/* Version 2 migrates through 3 and 4 to 5: every track gets mtime -1
 * for ReplayGain re-reading, while its original added time is preserved. */
static void test_library_migration_rereads_untagged(void) {
	env_t e;
	env_init(&e);
	make_v2_db(&e);
	sqlite3 *db = NULL;
	CHECK(sqlite3_open(e.db, &db) == SQLITE_OK);
	CHECK(sqlite3_exec(db,
					   "INSERT INTO albums(id, identity, title, title_key, tracks) VALUES(2, 'A', 'A', 'a', 1);"
					   "INSERT INTO artists VALUES(2, 'Unknown artist', 'unknown artist');"
					   "INSERT INTO tracks VALUES(3, 'A/05 - zz', 'A', 3000, 100, '05 - zz', '', '', '', '', 0, 0,"
					   " 0, 1000, 44100, 16, 2, 'MP3', 0, 0, 0, 0, '', '05 zz', 2, 2, 1);",
					   NULL, NULL, NULL) == SQLITE_OK);
	sqlite3_close(db);
	library_t *l = env_open(&e);
	if (l) {
		CHECK(library_track_count(l, NULL) == 3);
		library_close(l);
	}
	CHECK(db_int(e.db, "PRAGMA user_version") == 12);
	CHECK(db_int(e.db, "SELECT mtime FROM tracks WHERE id = 3") == -1);
	CHECK(db_int(e.db, "SELECT added FROM tracks WHERE id = 3") == 3000);
	CHECK(db_int(e.db, "SELECT mtime FROM tracks WHERE id = 1") == -1);
	CHECK(db_int(e.db, "SELECT mtime FROM tracks WHERE id = 2") == -1);
	env_free(&e);
}

/* A migration that cannot run now (another connection holds the write lock)
 * fails the open and touches nothing; it runs at the next open. */
static void test_library_migration_busy_keeps_v2(void) {
	env_t e;
	env_init(&e);
	make_v2_db(&e);
	sqlite3 *lock = NULL;
	CHECK(sqlite3_open(e.db, &lock) == SQLITE_OK);
	CHECK(sqlite3_exec(lock, "BEGIN IMMEDIATE", NULL, NULL, NULL) == SQLITE_OK);
	char err[256] = "";
	library_t *l = library_open(e.root, e.db, err, sizeof err);
	CHECK(l == NULL && err[0] != '\0');
	library_close(l);
	CHECK(sqlite3_exec(lock, "ROLLBACK", NULL, NULL, NULL) == SQLITE_OK);
	sqlite3_close(lock);
	CHECK(db_int(e.db, "PRAGMA user_version") == 2);
	CHECK(db_int(e.db, "SELECT count(*) FROM tracks") == 2);
	CHECK(db_int(e.db, "SELECT count(*) FROM pragma_table_info('tracks') WHERE name = 'added'") == 0);
	CHECK(tracks_after_open(&e) == 2);
	CHECK(db_int(e.db, "PRAGMA user_version") == 12);
	env_free(&e);
}

/* Version 6 migrates to 7: an MP4 track of 0 ms (a fragmented file read
 * before fragments were) is re-read on the next scan; one with a duration,
 * or of another codec, is not. */
static void test_library_migration_rereads_empty_mp4(void) {
	const char *rows[] = {"codec = 'AAC', duration_ms = 0", "codec = 'ALAC', duration_ms = 0",
						  "codec = 'AAC', duration_ms = 1000", "codec = 'FLAC', duration_ms = 0"};
	const int64_t want[] = {-1, -1, 0, 0};
	for (int k = 0; k < 4; k++) {
		env_t e;
		env_init(&e);
		make_one_track(&e);
		char sql[2048];
		snprintf(sql, sizeof sql, UNDO_12 UNDO_11 UNDO_9 "UPDATE tracks SET %s, mtime = 0; ALTER TABLE playlists DROP COLUMN covers; PRAGMA user_version = 6", rows[k]);
		sqlite3 *db = NULL;
		CHECK(sqlite3_open(e.db, &db) == SQLITE_OK);
		CHECK(sqlite3_exec(db, sql, NULL, NULL, NULL) == SQLITE_OK);
		sqlite3_close(db);
		CHECK(tracks_after_open(&e) == 1);
		CHECK(db_int(e.db, "PRAGMA user_version") == 12);
		CHECK(db_int(e.db, "SELECT mtime FROM tracks") == want[k]);
		env_free(&e);
	}
}

/* Version 9 migrates to 10: a refused cover is pending, to be tried again under
 * the limits of today; a cover in another state, and every source, stay. */
static void test_library_migration_retries_refused_covers(void) {
	const int before[] = {LIB_COVER_FAILED, LIB_COVER_READY, LIB_COVER_NONE, LIB_COVER_PENDING};
	const int want[] = {LIB_COVER_PENDING, LIB_COVER_READY, LIB_COVER_NONE, LIB_COVER_PENDING};
	for (int k = 0; k < 4; k++) {
		env_t e;
		env_init(&e);
		make_one_track(&e);
		char sql[1024];
		snprintf(sql, sizeof sql, UNDO_12 UNDO_11 "UPDATE albums SET cover_state = %d, cover_src = 'abc'; PRAGMA user_version = 9",
				 before[k]);
		sqlite3 *db = NULL;
		CHECK(sqlite3_open(e.db, &db) == SQLITE_OK);
		CHECK(sqlite3_exec(db, sql, NULL, NULL, NULL) == SQLITE_OK);
		sqlite3_close(db);
		CHECK(tracks_after_open(&e) == 1);
		CHECK(db_int(e.db, "PRAGMA user_version") == 12);
		CHECK(db_int(e.db, "SELECT cover_state FROM albums") == want[k]);
		CHECK(db_int(e.db, "SELECT cover_src = 'abc' FROM albums") == 1);
		env_free(&e);
	}
}

/* The cover pass retries the covers refused before once per cover_gen: the
 * same generation again leaves a refused cover alone, a higher one marks it
 * pending; covers in other states and every source stay. */
static void exec_sql(const char *db_path, const char *sql) {
	sqlite3 *db = NULL;
	CHECK(sqlite3_open(db_path, &db) == SQLITE_OK);
	CHECK(sqlite3_exec(db, sql, NULL, NULL, NULL) == SQLITE_OK);
	sqlite3_close(db);
}

static void test_library_retry_refused_covers_once(void) {
	env_t e;
	env_init(&e);
	library_t *l = env_open(&e);
	library_writer_t *w = l ? library_writer_open(l) : NULL;
	CHECK(w != NULL);
	if (!w) {
		library_close(l);
		env_free(&e);
		return;
	}
	const char *names[4] = {"Album 0", "Album 1", "Album 2", "Album 3"};
	for (int i = 0; i < 4; i++) {
		media_tags_t t = tags("Song", "A", "", names[i]);
		char path[32];
		snprintf(path, sizeof path, "A/%d.flac", i);
		put(w, path, &t, 1);
	}
	exec_sql(e.db, "UPDATE albums SET cover_src = 'abc', cover_state = CASE title WHEN 'Album 0' THEN 3 WHEN 'Album 1' THEN 1"
				   " WHEN 'Album 2' THEN 2 ELSE 0 END");
	const char *state = "SELECT cover_state FROM albums WHERE title = 'Album %d'";
	const int want[] = {LIB_COVER_PENDING, LIB_COVER_READY, LIB_COVER_NONE, LIB_COVER_PENDING};
	CHECK(library_writer_begin(w));
	CHECK(library_writer_retry_refused_covers(w, 1));
	CHECK(library_writer_commit(w));
	for (int i = 0; i < 4; i++) {
		char sql[96];
		snprintf(sql, sizeof sql, state, i);
		CHECK(db_int(e.db, sql) == want[i]);
	}
	CHECK(db_int(e.db, "SELECT count(*) FROM albums WHERE cover_src = 'abc'") == 4);
	CHECK(db_int(e.db, "SELECT value FROM meta WHERE name = 'cover_gen'") == 1);

	/* The same generation again: a refused cover stays refused. */
	exec_sql(e.db, "UPDATE albums SET cover_state = 3 WHERE title = 'Album 0'");
	CHECK(library_writer_begin(w));
	CHECK(library_writer_retry_refused_covers(w, 1));
	CHECK(library_writer_commit(w));
	CHECK(db_int(e.db, "SELECT cover_state FROM albums WHERE title = 'Album 0'") == LIB_COVER_FAILED);

	/* A higher one retries it. */
	CHECK(library_writer_begin(w));
	CHECK(library_writer_retry_refused_covers(w, 2));
	CHECK(library_writer_commit(w));
	CHECK(db_int(e.db, "SELECT cover_state FROM albums WHERE title = 'Album 0'") == LIB_COVER_PENDING);
	CHECK(db_int(e.db, "SELECT value FROM meta WHERE name = 'cover_gen'") == 2);
	library_writer_close(w);
	library_close(l);
	env_free(&e);
}

static void test_library_open_rebuilds_newer_version(void) {
	env_t e;
	env_init(&e);
	make_one_track(&e);
	CHECK(db_int(e.db, "PRAGMA user_version") == 12);
	sqlite3 *db = NULL;
	CHECK(sqlite3_open(e.db, &db) == SQLITE_OK);
	CHECK(sqlite3_exec(db, "PRAGMA user_version = 13", NULL, NULL, NULL) == SQLITE_OK);
	sqlite3_close(db);
	CHECK(tracks_after_open(&e) == 0);
	CHECK(db_int(e.db, "PRAGMA user_version") == 12);
	/* A fresh database has the migrated one's columns. */
	CHECK(db_int(e.db, "SELECT count(*) FROM pragma_table_info('albums') WHERE name IN"
					   " ('added', 'cover_src', 'cover_state', 'color')") == 4);
	CHECK(db_int(e.db, "SELECT count(*) FROM pragma_table_info('tracks') WHERE name IN ('added', 'genre_key')") == 2);

	/* Version 2 that the migration cannot apply (its columns are there
	 * already): rebuilt. */
	make_one_track(&e);
	CHECK(sqlite3_open(e.db, &db) == SQLITE_OK);
	CHECK(sqlite3_exec(db, "PRAGMA user_version = 2", NULL, NULL, NULL) == SQLITE_OK);
	sqlite3_close(db);
	CHECK(tracks_after_open(&e) == 0);
	CHECK(db_int(e.db, "PRAGMA user_version") == 12);
	make_one_track(&e);
	CHECK(tracks_after_open(&e) == 1);

	/* Version 3 that the migration cannot apply (its playlists table is there already): rebuilt. */
	CHECK(sqlite3_open(e.db, &db) == SQLITE_OK);
	CHECK(sqlite3_exec(db, "PRAGMA user_version = 3", NULL, NULL, NULL) == SQLITE_OK);
	sqlite3_close(db);
	CHECK(tracks_after_open(&e) == 0);
	CHECK(db_int(e.db, "PRAGMA user_version") == 12);
	env_free(&e);
}

static void test_library_rebuild_marker(void) {
	env_t e;
	env_init(&e);
	make_one_track(&e);
	char marker[160];
	snprintf(marker, sizeof marker, "%s.rebuild", e.db);
	FILE *f = fopen(marker, "w");
	CHECK(f != NULL);
	if (f)
		fclose(f);
	CHECK(tracks_after_open(&e) == 0);
	CHECK(access(marker, F_OK) != 0);
	make_one_track(&e);
	CHECK(tracks_after_open(&e) == 1);
	env_free(&e);
}

static void test_library_open_fails_cleanly(void) {
	char err[256] = "";
	CHECK(library_open("/music", "/proc/koto-nonexistent/library.db", err, sizeof err) == NULL);
	CHECK(err[0] != '\0');
}

/* Recent stays monotonic: a track indexed after the clock went backwards still
 * sorts first. */
static void test_library_added_monotonic_against_clock(void) {
	env_t e;
	env_init(&e);
	library_t *l = env_open(&e);
	library_writer_t *w = l ? library_writer_open(l) : NULL;
	CHECK(w != NULL);
	if (w) {
		media_tags_t t = tags("Old", "A", "", "Future");
		put(w, "F/1.flac", &t, 1);
		library_writer_close(w);
		w = NULL;
		sqlite3 *db = NULL;
		CHECK(sqlite3_open(e.db, &db) == SQLITE_OK);
		char sql[128];
		snprintf(sql, sizeof sql, "UPDATE tracks SET added = %lld; UPDATE albums SET added = %lld",
				 (long long)time(NULL) + 315360000LL, (long long)time(NULL) + 315360000LL);
		CHECK(sqlite3_exec(db, sql, NULL, NULL, NULL) == SQLITE_OK);
		sqlite3_close(db);
		w = library_writer_open(l);
		CHECK(w != NULL);
		if (w) {
			media_tags_t n = tags("New", "A", "", "Fresh");
			put(w, "G/1.flac", &n, 2);
			library_writer_close(w);
		}
		CHECK(db_int(e.db, "SELECT (SELECT added FROM tracks WHERE path = 'G/1.flac') >"
						   " (SELECT added FROM tracks WHERE path = 'F/1.flac')") == 1);
		lib_album_t al[2];
		lib_album_query_t q = {.artist_id = 0, .sort = LIB_SORT_RECENT, .genre_key = NULL};
		CHECK(library_albums(l, &q, 0, 2, al) == 2 && strcmp(al[0].title, "Fresh") == 0);
	}
	library_close(l);
	env_free(&e);
}

/* A genre key longer than 63 bytes comes back whole and filters its album. */
static void test_library_long_genre_key(void) {
	env_t e;
	env_init(&e);
	library_t *l = env_open(&e);
	library_writer_t *w = l ? library_writer_open(l) : NULL;
	CHECK(w != NULL);
	if (w) {
		media_tags_t t = tags("One", "A", "", "Long");
		strcpy(t.genre, "Electronic");
		put(w, "L/1.flac", &t, 1);
		char key[121];
		memset(key, 'k', 120);
		key[120] = '\0';
		sqlite3 *db = NULL;
		CHECK(sqlite3_open(e.db, &db) == SQLITE_OK);
		char sql[256];
		snprintf(sql, sizeof sql, "UPDATE tracks SET genre_key = '%s'", key);
		CHECK(sqlite3_exec(db, sql, NULL, NULL, NULL) == SQLITE_OK);
		sqlite3_close(db);
		CHECK(library_writer_refresh_summary(w));
		library_writer_close(w);
		lib_genre_t g[2];
		CHECK(library_genres(l, 0, 2, g) == 1 && strcmp(g[0].key, key) == 0);
		lib_album_t al[2];
		lib_album_query_t q = {.artist_id = 0, .sort = LIB_SORT_TITLE, .genre_key = g[0].key};
		CHECK(library_album_count(l, &q) == 1 && library_albums(l, &q, 0, 2, al) == 1);
	}
	library_close(l);
	env_free(&e);
}

/* The ids of the sort fixture's albums by title. */
static int64_t album_id_of(library_t *l, const char *title) {
	lib_album_t al[8];
	size_t n = library_albums(l, NULL, 0, 8, al);
	for (size_t i = 0; i < n; i++)
		if (strcmp(al[i].title, title) == 0)
			return al[i].id;
	CHECK(false);
	return 0;
}

static userdata_t *open_user(env_t *e, library_t *l) {
	char dir[160];
	snprintf(dir, sizeof dir, "%s/state", e->dir);
	userdata_t *ud = userdata_open(dir, NULL);
	CHECK(ud != NULL);
	CHECK(library_attach_userdata(l, ud));
	return ud;
}

static void fav_album(library_t *l, userdata_t *ud, const char *title, int64_t now) {
	char id[512];
	CHECK(library_album_identity(l, album_id_of(l, title), id, sizeof id));
	CHECK(userdata_set_favourite_album(ud, id, true, now));
}

static void test_library_albums_favourites(void) {
	env_t e;
	env_init(&e);
	library_writer_t *w;
	library_t *l = sort_fixture(&e, &w);
	lib_album_t al[8];
	lib_album_query_t q = {.sort = LIB_SORT_TITLE, .favourites = true};
	/* Not attached: nothing, and no error. */
	CHECK(library_album_count(l, &q) == 0 && library_albums(l, &q, 0, 8, al) == 0);
	userdata_t *ud = open_user(&e, l);
	CHECK(library_album_count(l, &q) == 0);
	/* Hits, then Abbey Road, favourited; Greatest is not. */
	fav_album(l, ud, "Hits", 100);
	fav_album(l, ud, "Abbey Road", 200);
	CHECK(library_album_count(l, &q) == 2 && library_albums(l, &q, 0, 8, al) == 2);
	CHECK(strcmp(al[0].title, "Abbey Road") == 0 && strcmp(al[1].title, "Hits") == 0);
	q.sort = LIB_SORT_RECENT;
	lib_album_query_t rq = {.sort = LIB_SORT_RECENT};
	lib_album_t all[8];
	size_t nall = library_albums(l, &rq, 0, 8, all);
	CHECK(library_albums(l, &q, 0, 8, al) == 2);
	size_t k = 0;
	for (size_t i = 0; i < nall && k < 2; i++)
		if (strcmp(all[i].title, "Abbey Road") == 0 || strcmp(all[i].title, "Hits") == 0)
			CHECK(al[k++].id == all[i].id);
	CHECK(k == 2);
	/* With a genre only Hits (pop) matches. */
	q.sort = LIB_SORT_TITLE;
	q.genre_key = "pop";
	CHECK(library_album_count(l, &q) == 1 && library_albums(l, &q, 0, 8, al) == 1 && strcmp(al[0].title, "Hits") == 0);
	q.genre_key = NULL;
	/* The letter offsets count within the favourites. */
	CHECK(library_album_offset(l, &q, 'b') == 1 && library_album_offset(l, &q, 'a') == 0);
	q.sort = LIB_SORT_ARTIST; /* beatles, various artists */
	CHECK(library_album_offset(l, &q, 'c') == 1);
	/* The same list after a rebuild and a rescan: identity is stable. */
	library_writer_close(w);
	library_close(l);
	char marker[160];
	snprintf(marker, sizeof marker, "%s.rebuild", e.db);
	FILE *f = fopen(marker, "w");
	CHECK(f != NULL);
	if (f)
		fclose(f);
	l = env_open(&e);
	w = library_writer_open(l);
	CHECK(w != NULL);
	CHECK(library_attach_userdata(l, ud));
	CHECK(library_album_count(l, &q) == 0);
	CHECK(library_writer_begin(w));
	media_tags_t t1 = tags("Come Together", "The Beatles", "", "Abbey Road");
	media_tags_t t2 = tags("h1", "Singer C", "", "Hits");
	media_tags_t t3 = tags("h2", "Singer D", "", "Hits");
	put(w, "b/01.flac", &t1, 1);
	put(w, "c/01.flac", &t2, 1);
	put(w, "c/02.flac", &t3, 1);
	CHECK(library_writer_commit(w));
	q.sort = LIB_SORT_TITLE;
	CHECK(library_album_count(l, &q) == 2 && library_albums(l, &q, 0, 8, al) == 2);
	CHECK(strcmp(al[0].title, "Abbey Road") == 0 && strcmp(al[1].title, "Hits") == 0);
	library_writer_close(w);
	userdata_close(ud);
	library_close(l);
	env_free(&e);
}

/* "Art" has two albums whose title order and album order differ; "Solo" has 2 tracks on a 10-track compilation. */
static library_t *artist_fixture(env_t *e, library_writer_t **wout) {
	library_t *l = env_open(e);
	library_writer_t *w = l ? library_writer_open(l) : NULL;
	CHECK(w != NULL);
	*wout = w;
	if (!w)
		return l;
	static const struct {
		const char *rel, *title, *artist, *album;
		int number;
	} rows[] = {
		{"art/one/01.flac", "Zulu", "Art", "One", 1},
		{"art/one/02.flac", "Mike", "Art", "One", 2},
		{"art/other/01.flac", "Alpha", "Art", "Other", 1},
		{"art/other/02.flac", "Oscar", "Art", "Other", 2},
		{"comp/01.flac", "c1", "V1", "Comp", 1},
		{"comp/02.flac", "c2", "Solo", "Comp", 2},
		{"comp/03.flac", "c3", "V3", "Comp", 3},
		{"comp/04.flac", "c4", "V4", "Comp", 4},
		{"comp/05.flac", "c5", "V5", "Comp", 5},
		{"comp/06.flac", "c6", "Solo", "Comp", 6},
		{"comp/07.flac", "c7", "V7", "Comp", 7},
		{"comp/08.flac", "c8", "V8", "Comp", 8},
		{"comp/09.flac", "c9", "V9", "Comp", 9},
		{"comp/10.flac", "c10", "V10", "Comp", 10},
	};
	CHECK(library_writer_begin(w));
	for (size_t i = 0; i < sizeof rows / sizeof *rows; i++) {
		media_tags_t t = tags(rows[i].title, rows[i].artist, "", rows[i].album);
		t.track = rows[i].number;
		put(w, rows[i].rel, &t, 1);
	}
	CHECK(library_writer_commit(w));
	return l;
}

static int64_t artist_id_of(library_t *l, const char *name) {
	lib_artist_t ar[32];
	size_t n = library_artists(l, NULL, 0, 32, ar);
	for (size_t i = 0; i < n; i++)
		if (strcmp(ar[i].name, name) == 0)
			return ar[i].id;
	CHECK(false);
	return 0;
}

static void test_library_artist_tracks_sorts(void) {
	env_t e;
	env_init(&e);
	library_writer_t *w;
	library_t *l = artist_fixture(&e, &w);
	int64_t art = artist_id_of(l, "Art");
	lib_track_t tr[8];
	lib_track_query_t q = {.scope = LIB_TRACKS_ARTIST, .id = art, .sort = LIB_TRACK_SORT_TITLE};
	const char *by_title[] = {"Alpha", "Mike", "Oscar", "Zulu"};
	CHECK(library_track_count(l, &q) == 4 && library_tracks(l, &q, 0, 8, tr) == 4);
	for (int i = 0; i < 4; i++)
		CHECK(strcmp(tr[i].title, by_title[i]) == 0);
	q.sort = LIB_TRACK_SORT_ALBUM;
	const char *by_album[] = {"Zulu", "Mike", "Alpha", "Oscar"};
	CHECK(library_tracks(l, &q, 0, 8, tr) == 4);
	for (int i = 0; i < 4; i++)
		CHECK(strcmp(tr[i].title, by_album[i]) == 0);
	/* paths agree with the rows */
	char **paths;
	CHECK(library_track_paths(l, &q, &paths) == 4);
	for (int i = 0; i < 4; i++)
		CHECK(strcmp(paths[i], tr[i].path) == 0);
	library_free_paths(paths, 4);
	library_writer_close(w);
	library_close(l);
	env_free(&e);
}

static void test_library_artist_album_groups_compilation(void) {
	env_t e;
	env_init(&e);
	library_writer_t *w;
	library_t *l = artist_fixture(&e, &w);
	lib_album_t g[8];
	CHECK(library_artist_album_groups(l, artist_id_of(l, "Solo"), false, g, 8) == 1);
	CHECK(strcmp(g[0].title, "Comp") == 0 && g[0].tracks == 2 && g[0].duration_ms == 2000);
	/* the album itself still has its 10 */
	lib_album_t whole;
	CHECK(library_album(l, g[0].id, &whole) && whole.tracks == 10);
	/* two albums, in album title order, with their own counts */
	CHECK(library_artist_album_groups(l, artist_id_of(l, "Art"), false, g, 8) == 2);
	CHECK(strcmp(g[0].title, "One") == 0 && g[0].tracks == 2 && strcmp(g[1].title, "Other") == 0 && g[1].tracks == 2);
	CHECK(library_artist_album_groups(l, artist_id_of(l, "Art"), false, g, 1) == 1);
	library_writer_close(w);
	library_close(l);
	env_free(&e);
}

static void test_library_track_offset_artist(void) {
	env_t e;
	env_init(&e);
	library_writer_t *w;
	library_t *l = artist_fixture(&e, &w);
	lib_track_query_t q = {.scope = LIB_TRACKS_ARTIST, .id = artist_id_of(l, "Art"), .sort = LIB_TRACK_SORT_TITLE};
	CHECK(library_track_offset(l, &q, 'o') == 2); /* Alpha, Mike */
	CHECK(library_track_offset(l, &q, 'a') == 0 && library_track_offset(l, &q, '#') == 0);
	CHECK(library_track_offset(l, &q, 'z') == 3);
	/* the ALBUM sort has no title offsets; NULL is all tracks */
	q.sort = LIB_TRACK_SORT_ALBUM;
	CHECK(library_track_offset(l, &q, 'o') == 0);
	CHECK(library_track_offset(l, NULL, 'd') == 11); /* Alpha, c1..c10 */
	library_writer_close(w);
	library_close(l);
	env_free(&e);
}

static void test_library_tracks_favourites(void) {
	env_t e;
	env_init(&e);
	library_writer_t *w;
	library_t *l = artist_fixture(&e, &w);
	int64_t art = artist_id_of(l, "Art");
	lib_track_query_t all = {.scope = LIB_TRACKS_ALL, .favourites = true};
	lib_track_query_t ar = {.scope = LIB_TRACKS_ARTIST, .id = art, .sort = LIB_TRACK_SORT_TITLE, .favourites = true};
	lib_track_t tr[8];
	/* Not attached: nothing, and no error. */
	CHECK(library_track_count(l, &all) == 0 && library_tracks(l, &all, 0, 8, tr) == 0 && library_track_offset(l, &all, 'z') == 0);
	userdata_t *ud = open_user(&e, l);
	CHECK(library_track_count(l, &all) == 0);
	CHECK(userdata_set_favourite(ud, "art/one/02.flac", true, 10)); /* Mike */
	CHECK(userdata_set_favourite(ud, "art/other/01.flac", true, 20)); /* Alpha */
	CHECK(userdata_set_favourite(ud, "comp/02.flac", true, 30)); /* c2, not Art's */
	CHECK(userdata_set_favourite(ud, "gone/x.flac", true, 40));
	CHECK(library_track_count(l, &all) == 3 && library_tracks(l, &all, 0, 8, tr) == 3);
	CHECK(strcmp(tr[0].title, "Alpha") == 0 && strcmp(tr[1].title, "c2") == 0 && strcmp(tr[2].title, "Mike") == 0);
	CHECK(library_track_offset(l, &all, 'b') == 1 && library_track_offset(l, &all, 'n') == 3);
	CHECK(library_track_count(l, &ar) == 2 && library_tracks(l, &ar, 0, 8, tr) == 2);
	CHECK(strcmp(tr[0].title, "Alpha") == 0 && strcmp(tr[1].title, "Mike") == 0);
	CHECK(library_track_offset(l, &ar, 'n') == 2 && library_track_offset(l, &ar, 'b') == 1);
	ar.sort = LIB_TRACK_SORT_ALBUM; /* One: Mike; Other: Alpha */
	CHECK(library_tracks(l, &ar, 0, 8, tr) == 2 && strcmp(tr[0].title, "Mike") == 0 && strcmp(tr[1].title, "Alpha") == 0);
	char **paths;
	CHECK(library_track_paths(l, &ar, &paths) == 2 && strcmp(paths[0], tr[0].path) == 0);
	library_free_paths(paths, 2);
	/* the groups hold only the favourites */
	lib_album_t g[4];
	CHECK(library_artist_album_groups(l, art, true, g, 4) == 2 && g[0].tracks == 1 && g[1].tracks == 1);
	CHECK(userdata_set_favourite(ud, "art/one/02.flac", false, 50));
	CHECK(library_artist_album_groups(l, art, true, g, 4) == 1 && strcmp(g[0].title, "Other") == 0);
	CHECK(library_track_count(l, &ar) == 1 && library_track_count(l, &all) == 2);
	/* off: every track again */
	ar.favourites = false;
	CHECK(library_track_count(l, &ar) == 4);
	userdata_close(ud);
	library_writer_close(w);
	library_close(l);
	env_free(&e);
}

/* For the track sorts: two artists, four albums whose orders all differ (two share a title, so only the album's id keeps
 * their tracks apart), Zenith's tracks put out of disc and number order, a book that would lead Length and Recently added,
 * and two genres. An album's added follows the order of its puts. */
static const struct {
	const char *rel, *title, *artist, *album, *genre;
	int year, disc, number;
	uint32_t ms;
} track_sort_rows[] = {
	{"a/m1.flac", "Mamma", "Abba", "Middle", "Pop", 1999, 0, 1, 200000},
	{"a/m2.flac", "Fernando", "Abba", "Middle", "Pop", 1999, 0, 2, 120000},
	{"b/a1.flac", "Yesterday", "The Beatles", "Alpha", "Rock", 0, 0, 1, 400000},
	{"b/a2.flac", "Help", "The Beatles", "Alpha", "Pop", 0, 0, 2, 150000},
	{"a/a1.flac", "Dancing", "Abba", "Alpha", "Rock", 0, 0, 1, 80000},
	{"a/a2.flac", "Kisses", "Abba", "Alpha", "Rock", 0, 0, 2, 70000},
	{"b/z3.flac", "Cdisc2", "The Beatles", "Zenith", "Rock", 2001, 2, 1, 500000},
	{"b/z2.flac", "Bside", "The Beatles", "Zenith", "Pop", 2001, 1, 2, 120000},
	{"b/z1.flac", "Aopen", "The Beatles", "Zenith", "Rock", 2001, 1, 1, 300000},
	{"Audiobooks/s/01.m4a", "Chapter", "Abba", "Spoken", "Pop", 2005, 0, 1, 9000000},
};
enum { TRACK_SORT_MUSIC = 9 };

static void put_track_sort_row(library_writer_t *w, const char *rel, const char *title, const char *artist, const char *album,
							   const char *genre, int year, int disc, int number, uint32_t ms) {
	media_tags_t t = tags(title, artist, artist, album);
	snprintf(t.genre, sizeof t.genre, "%s", genre);
	t.year = year;
	t.disc = disc;
	t.track = number;
	t.duration_ms = ms;
	put(w, rel, &t, 1);
}

static library_t *track_sort_fixture(env_t *e, library_writer_t **wout) {
	library_t *l = env_open(e);
	library_writer_t *w = l ? library_writer_open(l) : NULL;
	CHECK(w != NULL);
	*wout = w;
	if (!w)
		return l;
	CHECK(library_writer_begin(w));
	for (size_t i = 0; i < sizeof track_sort_rows / sizeof *track_sort_rows; i++)
		put_track_sort_row(w, track_sort_rows[i].rel, track_sort_rows[i].title, track_sort_rows[i].artist,
						   track_sort_rows[i].album, track_sort_rows[i].genre, track_sort_rows[i].year, track_sort_rows[i].disc,
						   track_sort_rows[i].number, track_sort_rows[i].ms);
	CHECK(library_writer_commit(w));
	return l;
}

/* The query's rows are these titles, in this order. */
static void check_track_titles(library_t *l, const lib_track_query_t *q, const char *const *want, size_t n, int line) {
	lib_track_t tr[16];
	memset(tr, 0, sizeof tr);
	size_t got = library_tracks(l, q, 0, 16, tr);
	bool ok = got == n;
	for (size_t i = 0; ok && i < n; i++)
		ok = strcmp(tr[i].title, want[i]) == 0;
	if (!ok) {
		fprintf(stderr, "line %d: sort %d, got %zu rows:", line, (int)q->sort, got);
		for (size_t i = 0; i < got; i++)
			fprintf(stderr, " %s", tr[i].title);
		fprintf(stderr, "\n");
	}
	CHECK(ok);
}
#define CHECK_TITLES(l, q, ...)                                                                                   \
	do {                                                                                                          \
		const char *const want_[] = {__VA_ARGS__};                                                                \
		check_track_titles((l), (q), want_, sizeof want_ / sizeof *want_, __LINE__);                              \
	} while (0)

/* An album's discs: each disc's tracks and length, in disc order; a single-disc album has one; the cap holds. */
static void test_library_album_discs(void) {
	env_t e;
	env_init(&e);
	library_writer_t *w;
	library_t *l = track_sort_fixture(&e, &w);
	lib_disc_t d[4];
	CHECK(library_album_discs(l, album_id_of(l, "Zenith"), d, 4) == 2);
	CHECK(d[0].disc == 1 && d[0].tracks == 2 && d[0].duration_ms == 420000);
	CHECK(d[1].disc == 2 && d[1].tracks == 1 && d[1].duration_ms == 500000);
	CHECK(library_album_discs(l, album_id_of(l, "Middle"), d, 4) == 1 && d[0].disc == 0 && d[0].tracks == 2);
	CHECK(library_album_discs(l, album_id_of(l, "Zenith"), d, 1) == 1);
	CHECK(library_album_discs(l, 9999, d, 4) == 0); /* no such album */
	CHECK(library_album_discs(NULL, 1, d, 4) == 0 && library_album_discs(l, 1, NULL, 4) == 0);
	library_writer_close(w);
	library_close(l);
	env_free(&e);
}

/* A track row carries its album's year and added, an album row its added: what the fast-scroll bubble shows. */
static void test_library_row_year_added(void) {
	env_t e;
	env_init(&e);
	library_writer_t *w;
	library_t *l = track_sort_fixture(&e, &w);
	lib_track_query_t q = {.scope = LIB_TRACKS_ALL, .sort = LIB_TRACK_SORT_YEAR};
	lib_track_t tr[16];
	size_t n = library_tracks(l, &q, 0, 16, tr);
	CHECK(n == TRACK_SORT_MUSIC);
	bool dated = false, undated = false;
	for (size_t i = 0; i < n; i++) {
		char sql[256];
		snprintf(sql, sizeof sql, "SELECT a.year FROM tracks t JOIN albums a ON a.id = t.album_id WHERE t.title = '%s'",
				 tr[i].title);
		CHECK(tr[i].year == db_int(e.db, sql));
		snprintf(sql, sizeof sql, "SELECT a.added FROM tracks t JOIN albums a ON a.id = t.album_id WHERE t.title = '%s'",
				 tr[i].title);
		CHECK(tr[i].added == db_int(e.db, sql) && tr[i].added > 0);
		dated |= tr[i].year == 1999 || tr[i].year == 2001;
		undated |= tr[i].year == 0;
	}
	CHECK(dated && undated);
	lib_album_query_t aq = {.sort = LIB_SORT_RECENT};
	lib_album_t al[8];
	size_t na = library_albums(l, &aq, 0, 8, al);
	CHECK(na == 4);
	for (size_t i = 0; i < na; i++) {
		char sql[128];
		snprintf(sql, sizeof sql, "SELECT added FROM albums WHERE id = %lld", (long long)al[i].id);
		CHECK(al[i].added == db_int(e.db, sql) && al[i].added > 0);
		if (i > 0)
			CHECK(al[i - 1].added >= al[i].added);
	}
	library_writer_close(w);
	library_close(l);
	env_free(&e);
}

static void test_library_track_sorts(void) {
	env_t e;
	env_init(&e);
	library_writer_t *w;
	library_t *l = track_sort_fixture(&e, &w);
	lib_track_query_t q = {.scope = LIB_TRACKS_ALL};
	CHECK_TITLES(l, &q, "Aopen", "Bside", "Cdisc2", "Dancing", "Fernando", "Help", "Kisses", "Mamma", "Yesterday");
	/* Abba first, the Beatles after (the articles rule); an artist's albums by title key; within one, disc and number. */
	q.sort = LIB_TRACK_SORT_ARTIST;
	CHECK_TITLES(l, &q, "Dancing", "Kisses", "Mamma", "Fernando", "Yesterday", "Help", "Aopen", "Bside", "Cdisc2");
	/* The album's title key; the two Alphas stay apart, the Beatles' having the lower id. */
	q.sort = LIB_TRACK_SORT_ALBUM;
	CHECK_TITLES(l, &q, "Yesterday", "Help", "Dancing", "Kisses", "Mamma", "Fernando", "Aopen", "Bside", "Cdisc2");
	/* The newest album first, each one's tracks in disc and number order, not reversed. */
	q.sort = LIB_TRACK_SORT_ADDED;
	CHECK_TITLES(l, &q, "Aopen", "Bside", "Cdisc2", "Dancing", "Kisses", "Yesterday", "Help", "Mamma", "Fernando");
	/* 2001, 1999, undated last. */
	q.sort = LIB_TRACK_SORT_YEAR;
	CHECK_TITLES(l, &q, "Aopen", "Bside", "Cdisc2", "Mamma", "Fernando", "Yesterday", "Help", "Dancing", "Kisses");
	/* Longest first; Fernando and Bside tie, by id. */
	q.sort = LIB_TRACK_SORT_LENGTH;
	CHECK_TITLES(l, &q, "Cdisc2", "Yesterday", "Aopen", "Mamma", "Help", "Fernando", "Bside", "Dancing", "Kisses");
	/* An artist's own page has only Title and Album, and no genre. */
	lib_track_query_t abba = {.scope = LIB_TRACKS_ARTIST, .id = artist_id_of(l, "Abba")};
	CHECK_TITLES(l, &abba, "Dancing", "Fernando", "Kisses", "Mamma");
	abba.sort = LIB_TRACK_SORT_ALBUM;
	CHECK_TITLES(l, &abba, "Dancing", "Kisses", "Mamma", "Fernando");
	abba.sort = LIB_TRACK_SORT_LENGTH;
	CHECK_TITLES(l, &abba, "Dancing", "Fernando", "Kisses", "Mamma");
	abba.sort = LIB_TRACK_SORT_TITLE;
	abba.genre_key = "rock";
	CHECK(library_track_count(l, &abba) == 4);
	CHECK_TITLES(l, &abba, "Dancing", "Fernando", "Kisses", "Mamma");
	library_writer_close(w);
	library_close(l);
	env_free(&e);
}

static int cmp_paths(const void *a, const void *b) {
	return strcmp(*(char *const *)a, *(char *const *)b);
}

/* Every sort, under every filter, holds the same rows as Title; the count, the paths and a queue agree with them. */
static void check_track_sorts_same_rows(library_t *l, size_t music) {
	static const char *const genres[] = {NULL, "rock"};
	for (int f = 0; f < 2; f++) {
		for (int g = 0; g < 2; g++) {
			lib_track_query_t q = {.scope = LIB_TRACKS_ALL, .genre_key = genres[g], .favourites = f != 0};
			lib_track_t title[16], rows[16];
			size_t want = library_tracks(l, &q, 0, 16, title);
			CHECK(want > 0);
			if (!f && !g)
				CHECK(want == music);
			const char *title_set[16], *row_set[16];
			for (size_t i = 0; i < want; i++)
				title_set[i] = title[i].path;
			qsort(title_set, want, sizeof *title_set, cmp_paths);
			for (int sort = 0; sort < LIB_TRACK_SORT_COUNT; sort++) {
				q.sort = (lib_track_sort_t)sort;
				size_t n = library_tracks(l, &q, 0, 16, rows);
				CHECK(n == want);
				CHECK(library_track_count(l, &q) == n);
				if (n != want)
					continue;
				for (size_t i = 0; i < n; i++) {
					CHECK(strcmp(rows[i].title, "Chapter") != 0);
					row_set[i] = rows[i].path;
				}
				qsort(row_set, n, sizeof *row_set, cmp_paths);
				for (size_t i = 0; i < n; i++)
					CHECK(strcmp(row_set[i], title_set[i]) == 0);
				char **p = NULL;
				CHECK(library_track_paths(l, &q, &p) == n);
				for (size_t i = 0; p && i < n; i++)
					CHECK(strcmp(p[i], rows[i].path) == 0);
				library_free_paths(p, n);
				/* A play queues in this order: the whole list, a window on a row, or a spread of it. */
				size_t start = n - 1, got = library_track_queue(l, &q, n, &start, NULL, &p);
				CHECK(got == n && start == n - 1);
				for (size_t i = 0; i < got; i++)
					CHECK(strcmp(p[i], rows[i].path) == 0);
				library_free_paths(p, got);
				if (n < 2)
					continue;
				start = n - 1;
				got = library_track_queue(l, &q, n - 1, &start, NULL, &p);
				CHECK(got == n - 1 && start == n - 2);
				for (size_t i = 0; i < got; i++)
					CHECK(strcmp(p[i], rows[i + 1].path) == 0);
				library_free_paths(p, got);
				for (uint32_t seed = 0; seed < 4; seed++) {
					start = 0;
					got = library_track_queue(l, &q, n - 1, &start, &seed, &p);
					CHECK(got > 0 && got <= n - 1);
					size_t at = 0;
					for (size_t i = 0; i < got; i++) {
						while (at < n && strcmp(rows[at].path, p[i]) != 0)
							at++;
						CHECK(at < n); /* in the rows, in their order */
						at++;
					}
					library_free_paths(p, got);
				}
			}
		}
	}
}

static void test_library_track_sorts_same_rows(void) {
	env_t e;
	env_init(&e);
	library_writer_t *w;
	library_t *l = track_sort_fixture(&e, &w);
	userdata_t *ud = open_user(&e, l);
	static const char *const favs[] = {"a/m1.flac", "b/a1.flac", "b/a2.flac", "b/z1.flac", "Audiobooks/s/01.m4a"};
	for (size_t i = 0; i < sizeof favs / sizeof *favs; i++)
		CHECK(userdata_set_favourite(ud, favs[i], true, (int64_t)i + 1));
	/* As a scan leaves it before the refresh: the summary is stale, so every count is walked. */
	CHECK(db_int(e.db, "SELECT value FROM meta WHERE name = 'summary_stale'") == 1);
	check_track_sorts_same_rows(l, TRACK_SORT_MUSIC);
	/* A scan's transaction open: this connection still reads what was committed. */
	CHECK(library_writer_begin(w));
	put_track_sort_row(w, "a/m3.flac", "Late", "Abba", "Middle", "Rock", 1999, 0, 3, 90000);
	check_track_sorts_same_rows(l, TRACK_SORT_MUSIC);
	CHECK(library_writer_commit(w));
	check_track_sorts_same_rows(l, TRACK_SORT_MUSIC + 1);
	/* The stored summary. */
	CHECK(library_writer_refresh_summary(w));
	CHECK(db_int(e.db, "SELECT value FROM meta WHERE name = 'summary_stale'") == 0);
	check_track_sorts_same_rows(l, TRACK_SORT_MUSIC + 1);
	/* And a new album in a scan that follows it: open, then committed and not refreshed. */
	CHECK(library_writer_begin(w));
	put_track_sort_row(w, "n/1.flac", "Newest", "Abba", "New", "Rock", 2010, 0, 1, 90000);
	check_track_sorts_same_rows(l, TRACK_SORT_MUSIC + 1);
	CHECK(library_writer_commit(w));
	check_track_sorts_same_rows(l, TRACK_SORT_MUSIC + 2);
	userdata_close(ud);
	library_writer_close(w);
	library_close(l);
	env_free(&e);
}

/* Under a filter, a sort's rows are its unfiltered rows less those the filter drops, in the same order: favourites with a
 * genre, and favourites alone, checked by hand against the lists without the favourites. */
static void test_library_track_favourites_by_hand(void) {
	env_t e;
	env_init(&e);
	library_writer_t *w;
	library_t *l = track_sort_fixture(&e, &w);
	userdata_t *ud = open_user(&e, l);
	static const char *const favs[] = {"a/m1.flac", "b/a1.flac", "b/z1.flac", "Audiobooks/s/01.m4a", "gone/x.flac"};
	char fav_paths[sizeof favs / sizeof *favs][160];
	for (size_t i = 0; i < sizeof favs / sizeof *favs; i++) {
		CHECK(userdata_set_favourite(ud, favs[i], true, (int64_t)i + 1));
		snprintf(fav_paths[i], sizeof fav_paths[i], "%s/%s", e.root, favs[i]);
	}
	static const struct {
		const char *genre;
		size_t rows;
	} filters[] = {{NULL, 3}, {"rock", 2}, {"pop", 1}, {"jazz", 0}};
	for (size_t f = 0; f < sizeof filters / sizeof *filters; f++) {
		for (int sort = 0; sort < LIB_TRACK_SORT_COUNT; sort++) {
			lib_track_query_t all = {.scope = LIB_TRACKS_ALL, .sort = (lib_track_sort_t)sort, .genre_key = filters[f].genre};
			lib_track_query_t q = all;
			q.favourites = true;
			lib_track_t from[16], rows[16];
			const char *want[16];
			size_t nfrom = library_tracks(l, &all, 0, 16, from), nwant = 0;
			for (size_t i = 0; i < nfrom; i++)
				for (size_t k = 0; k < sizeof favs / sizeof *favs; k++)
					if (strcmp(from[i].path, fav_paths[k]) == 0)
						want[nwant++] = from[i].path;
			CHECK(nwant == filters[f].rows);
			size_t n = library_tracks(l, &q, 0, 16, rows);
			CHECK(n == nwant);
			CHECK(library_track_count(l, &q) == nwant);
			for (size_t i = 0; i < n && i < nwant; i++)
				CHECK(strcmp(rows[i].path, want[i]) == 0);
			char **p = NULL;
			size_t np = library_track_paths(l, &q, &p);
			CHECK(np == nwant);
			for (size_t i = 0; p && i < np && i < nwant; i++)
				CHECK(strcmp(p[i], want[i]) == 0);
			library_free_paths(p, np);
		}
	}
	userdata_close(ud);
	library_writer_close(w);
	library_close(l);
	env_free(&e);
}

/* A filtered list starts from the filter's rows, on an un-ANALYZEd database like the device's. Left to itself SQLite can
 * satisfy is_book = 0 from an index that holds every music track, and with a sort's index walks the library: 93 ms a page
 * on the R1 for 5 favourites. */
static void test_library_filtered_plans(void) {
	env_t e;
	env_init(&e);
	library_writer_t *w;
	library_t *l = track_sort_fixture(&e, &w);
	char plan[4096]; /* explain stops where this ends, and a check for what is absent would then pass */
	static const char *const genres[] = {NULL, "rock"};
	static const char *const walks[] = {"tracks_book_title", "tracks_length",	 "tracks_title_key", "tracks_genre_key",
										"albums_title_key",	 "albums_added",	 "albums_year",		 "artists_name_key"};
	/* Before the attach, nothing reads user.db: a statement that did could not be prepared. */
	lib_track_query_t before = {.scope = LIB_TRACKS_ALL, .favourites = true};
	CHECK(library_track_plan(l, &before, false, plan, sizeof plan) > 0 && strstr(plan, "favourites") == NULL);
	lib_artist_query_t artists_before = {.favourites = true};
	CHECK(library_artist_plan(l, &artists_before, plan, sizeof plan) > 0 && strstr(plan, "favourite") == NULL);
	userdata_t *ud = open_user(&e, l);
	/* Tracks: from the favourites, with or without a genre, in every sort; none of a sort's indexes. */
	for (size_t g = 0; g < 2; g++) {
		for (int sort = 0; sort < LIB_TRACK_SORT_COUNT; sort++) {
			lib_track_query_t q = {.scope = LIB_TRACKS_ALL, .sort = (lib_track_sort_t)sort, .favourites = true, .genre_key = genres[g]};
			for (int paths = 0; paths < 2; paths++) {
				CHECK(library_track_plan(l, &q, paths, plan, sizeof plan) > 0);
				CHECK(strstr(plan, "favourites") != NULL && strstr(plan, "SCAN f ") != NULL);
				CHECK(strstr(plan, "SCAN t") == NULL);
				for (size_t i = 0; i < sizeof walks / sizeof *walks; i++)
					CHECK(strstr(plan, walks[i]) == NULL);
			}
		}
	}
	/* An artist's favourites stay on that artist's rows. */
	lib_track_query_t artist = {.scope = LIB_TRACKS_ARTIST, .id = 1, .favourites = true};
	CHECK(library_track_plan(l, &artist, false, plan, sizeof plan) > 0 && strstr(plan, "tracks_artist_id") != NULL);
	/* Artists: the outer query reads each artist the filter found by its id, and the filter reads its own rows. */
	for (int sort = 0; sort < LIB_ARTIST_SORT_COUNT; sort++) {
		lib_artist_query_t by_genre = {.sort = (lib_artist_sort_t)sort, .genre_key = "rock"};
		CHECK(library_artist_plan(l, &by_genre, plan, sizeof plan) > 0);
		CHECK(strstr(plan, "SEARCH ar USING INTEGER PRIMARY KEY") != NULL);
		CHECK(strstr(plan, "tracks_genre_key") != NULL);
		CHECK(strstr(plan, "tracks_book_title") == NULL && strstr(plan, "tracks_length") == NULL);
		lib_artist_query_t by_fav = {.sort = (lib_artist_sort_t)sort, .favourites = true};
		CHECK(library_artist_plan(l, &by_fav, plan, sizeof plan) > 0);
		CHECK(strstr(plan, "SEARCH ar USING INTEGER PRIMARY KEY") != NULL);
		CHECK(strstr(plan, "SCAN f ") != NULL && strstr(plan, "SCAN fa ") != NULL);
		CHECK(strstr(plan, "SCAN t") == NULL);
		CHECK(strstr(plan, "tracks_book_title") == NULL && strstr(plan, "tracks_length") == NULL);
		lib_artist_query_t both = {.sort = (lib_artist_sort_t)sort, .genre_key = "rock", .favourites = true};
		CHECK(library_artist_plan(l, &both, plan, sizeof plan) > 0);
		CHECK(strstr(plan, "SEARCH ar USING INTEGER PRIMARY KEY") != NULL);
		CHECK(strstr(plan, "tracks_genre_key") != NULL && strstr(plan, "SCAN f ") != NULL && strstr(plan, "SCAN fa ") != NULL);
		CHECK(strstr(plan, "tracks_book_title") == NULL && strstr(plan, "tracks_length") == NULL);
	}
	/* Albums: a genre reads its own tracks; favourites read their identities. */
	for (int sort = 0; sort < LIB_SORT_COUNT; sort++) {
		lib_album_query_t by_genre = {.sort = (lib_album_sort_t)sort, .genre_key = "rock"};
		CHECK(library_plan(l, &by_genre, false, plan, sizeof plan) > 0);
		CHECK(strstr(plan, "tracks_genre_key") != NULL);
		CHECK(strstr(plan, "tracks_book_title") == NULL && strstr(plan, "tracks_length") == NULL);
		lib_album_query_t by_fav = {.sort = (lib_album_sort_t)sort, .favourites = true};
		CHECK(library_plan(l, &by_fav, false, plan, sizeof plan) > 0);
		CHECK(strstr(plan, "favourite_albums") != NULL);
		CHECK(strstr(plan, "SCAN albums") == NULL);
	}
	userdata_close(ud);
	library_writer_close(w);
	library_close(l);
	env_free(&e);
}

static void test_library_track_genre_filter(void) {
	env_t e;
	env_init(&e);
	library_writer_t *w;
	library_t *l = track_sort_fixture(&e, &w);
	char key[8] = "rock"; /* the page's buffer: each call binds what it holds now */
	lib_track_query_t q = {.scope = LIB_TRACKS_ALL, .genre_key = key};
	CHECK_TITLES(l, &q, "Aopen", "Cdisc2", "Dancing", "Kisses", "Yesterday");
	CHECK(library_track_count(l, &q) == 5);
	CHECK(library_track_offset(l, &q, 'd') == 2 && library_track_offset(l, &q, 'z') == 5);
	strcpy(key, "pop"); /* the book is Pop too */
	CHECK_TITLES(l, &q, "Bside", "Fernando", "Help", "Mamma");
	CHECK(library_track_count(l, &q) == 4);
	strcpy(key, "jazz");
	CHECK(library_track_count(l, &q) == 0 && library_tracks(l, &q, 0, 1, (lib_track_t[1]){0}) == 0);
	/* "" and NULL are all. */
	key[0] = '\0';
	CHECK(library_track_count(l, &q) == TRACK_SORT_MUSIC);
	CHECK_TITLES(l, &q, "Aopen", "Bside", "Cdisc2", "Dancing", "Fernando", "Help", "Kisses", "Mamma", "Yesterday");
	q.genre_key = NULL;
	CHECK(library_track_count(l, &q) == TRACK_SORT_MUSIC);
	/* In a sort's order. */
	q.genre_key = "rock";
	q.sort = LIB_TRACK_SORT_ALBUM;
	CHECK_TITLES(l, &q, "Yesterday", "Dancing", "Kisses", "Aopen", "Cdisc2");
	q.sort = LIB_TRACK_SORT_ARTIST;
	CHECK_TITLES(l, &q, "Dancing", "Kisses", "Yesterday", "Aopen", "Cdisc2");
	q.sort = LIB_TRACK_SORT_LENGTH;
	CHECK_TITLES(l, &q, "Cdisc2", "Yesterday", "Aopen", "Dancing", "Kisses");
	/* With favourites. */
	q.favourites = true;
	q.sort = LIB_TRACK_SORT_TITLE;
	CHECK(library_track_count(l, &q) == 0); /* not attached */
	userdata_t *ud = open_user(&e, l);
	CHECK(userdata_set_favourite(ud, "a/m1.flac", true, 1));
	CHECK(userdata_set_favourite(ud, "b/a1.flac", true, 2));
	CHECK(userdata_set_favourite(ud, "b/z1.flac", true, 3));
	CHECK_TITLES(l, &q, "Aopen", "Yesterday");
	CHECK(library_track_count(l, &q) == 2 && library_track_offset(l, &q, 'b') == 1);
	q.sort = LIB_TRACK_SORT_ADDED;
	CHECK_TITLES(l, &q, "Aopen", "Yesterday");
	q.sort = LIB_TRACK_SORT_ALBUM;
	CHECK_TITLES(l, &q, "Yesterday", "Aopen");
	userdata_close(ud);
	library_writer_close(w);
	library_close(l);
	env_free(&e);

	/* Past the first mark: a filtered or other-sorted list has no marks, and is walked. */
	enum { N = 3000, DEEP = 1100, PAGE = 8 };
	env_init(&e);
	l = env_open(&e);
	w = l ? library_writer_open(l) : NULL;
	CHECK(w != NULL);
	if (!w) {
		library_close(l);
		env_free(&e);
		return;
	}
	CHECK(library_writer_begin(w));
	for (int i = 0; i < N; i++) {
		char title[16], rel[32], alb[16];
		snprintf(title, sizeof title, "%c%05d", 'a' + i * 26 / N, i);
		snprintf(rel, sizeof rel, "M/%05d.flac", i);
		snprintf(alb, sizeof alb, "Album %03d", i / 30);
		put_track_sort_row(w, rel, title, "A", alb, i % 2 ? "Pop" : "Rock", 2000, 0, 0, (uint32_t)(1000 + i));
	}
	CHECK(library_writer_commit(w));
	CHECK(library_writer_refresh_summary(w));
	CHECK(db_int(e.db, "SELECT count(*) FROM track_marks") == 3);
	lib_track_t page[PAGE];
	/* i: the fixture's i at place j of the page, in each list below. */
	lib_track_query_t rock = {.scope = LIB_TRACKS_ALL, .genre_key = "rock"};
	lib_track_query_t length = {.scope = LIB_TRACKS_ALL, .sort = LIB_TRACK_SORT_LENGTH};
	lib_track_query_t rock_length = {.scope = LIB_TRACKS_ALL, .sort = LIB_TRACK_SORT_LENGTH, .genre_key = "rock"};
	lib_track_query_t title = {.scope = LIB_TRACKS_ALL};
	CHECK(library_track_count(l, &rock) == N / 2 && library_track_count(l, &rock_length) == N / 2);
	CHECK(library_track_count(l, &length) == N && library_track_count(l, &title) == N);
	const struct {
		const lib_track_query_t *q;
		int first, step;
	} deep[] = {
		{&rock, 2 * DEEP, 2},
		{&length, N - 1 - DEEP, -1},
		{&rock_length, N - 2 - 2 * DEEP, -2},
		{&title, DEEP, 1},
	};
	for (size_t k = 0; k < sizeof deep / sizeof *deep; k++) {
		CHECK(library_tracks(l, deep[k].q, DEEP, PAGE, page) == PAGE);
		size_t start = DEEP;
		char **p = NULL;
		size_t got = library_track_queue(l, deep[k].q, PAGE, &start, NULL, &p);
		CHECK(got == PAGE && start == 0);
		for (int j = 0; j < PAGE; j++) {
			int i = deep[k].first + j * deep[k].step;
			char want[16];
			snprintf(want, sizeof want, "%c%05d", 'a' + i * 26 / N, i);
			CHECK(strcmp(page[j].title, want) == 0);
			snprintf(want, sizeof want, "M/%05d.flac", i);
			CHECK(j >= (int)got || strstr(p[j], want) != NULL);
		}
		library_free_paths(p, got);
	}
	/* A jump under the genre counts that genre's rows. */
	for (char c = 'a'; c <= 'z'; c++) {
		size_t below = 0;
		for (int i = 0; i < N; i += 2)
			below += 'a' + i * 26 / N < c;
		CHECK(library_track_offset(l, &rock, c) == below);
	}
	library_writer_close(w);
	library_close(l);
	env_free(&e);
}

/* The key the rows of q sort under, for the fixture's artists and albums: The Beatles' has no article. */
static const char *track_sort_key(const lib_track_t *t, lib_track_sort_t sort) {
	if (sort == LIB_TRACK_SORT_ARTIST)
		return strcmp(t->artist, "The Beatles") == 0 ? "beatles" : "abba";
	return strcmp(t->album, "Alpha") == 0 ? "alpha" : strcmp(t->album, "Middle") == 0 ? "middle" : "zenith";
}

static void test_library_track_sort_offsets(void) {
	env_t e;
	env_init(&e);
	library_writer_t *w;
	library_t *l = track_sort_fixture(&e, &w);
	static const lib_track_sort_t by_name[] = {LIB_TRACK_SORT_ARTIST, LIB_TRACK_SORT_ALBUM};
	static const char *const genres[] = {NULL, "rock"};
	lib_track_t rows[16];
	for (size_t s = 0; s < 2; s++) {
		for (size_t g = 0; g < 2; g++) {
			lib_track_query_t q = {.scope = LIB_TRACKS_ALL, .sort = by_name[s], .genre_key = genres[g]};
			size_t n = library_tracks(l, &q, 0, 16, rows);
			CHECK(n > 0);
			CHECK(library_track_offset(l, &q, '#') == 0);
			for (char c = 'a'; c <= 'z'; c++) {
				char letter[2] = {c, '\0'};
				size_t at = library_track_offset(l, &q, c);
				CHECK(at <= n);
				if (at < n)
					CHECK(strcmp(track_sort_key(&rows[at], q.sort), letter) >= 0);
				if (at > 0 && at <= n)
					CHECK(strcmp(track_sort_key(&rows[at - 1], q.sort), letter) < 0);
			}
		}
	}
	/* Abba's four tracks are below "b", and the book by Abba is not counted; "The Beatles" sorts as "beatles". */
	lib_track_query_t q = {.scope = LIB_TRACKS_ALL, .sort = LIB_TRACK_SORT_ARTIST};
	CHECK(library_track_offset(l, &q, 'b') == 4 && library_track_offset(l, &q, 'c') == TRACK_SORT_MUSIC);
	q.sort = LIB_TRACK_SORT_ALBUM;
	CHECK(library_track_offset(l, &q, 'b') == 4 && library_track_offset(l, &q, 'n') == 6);
	/* The rest have no strip. */
	static const lib_track_sort_t no_strip[] = {LIB_TRACK_SORT_ADDED, LIB_TRACK_SORT_YEAR, LIB_TRACK_SORT_LENGTH};
	for (size_t s = 0; s < 3; s++) {
		q.sort = no_strip[s];
		CHECK(library_track_offset(l, &q, 'z') == 0);
	}
	/* Only All tracks has the name sorts' strip. */
	q = (lib_track_query_t){.scope = LIB_TRACKS_ARTIST, .id = artist_id_of(l, "Abba"), .sort = LIB_TRACK_SORT_ARTIST};
	CHECK(library_track_offset(l, &q, 'z') == 0);
	library_writer_close(w);
	library_close(l);
	env_free(&e);
}

/* Without a usable user.db the filters are empty and nothing errors. */
static void test_library_attach_userdata_failures(void) {
	env_t e;
	env_init(&e);
	library_writer_t *w;
	library_t *l = sort_fixture(&e, &w);
	lib_album_t al[8];
	lib_album_query_t q = {.sort = LIB_SORT_TITLE, .favourites = true};
	CHECK(!library_attach_userdata(l, NULL));
	CHECK(library_album_count(l, &q) == 0 && library_albums(l, &q, 0, 8, al) == 0);
	CHECK(!library_has_favourites(l) && fav_count(l) == 0);
	/* A user.db that is gone by the time of the attach. */
	char dir[160], path[200];
	snprintf(dir, sizeof dir, "%s/state", e.dir);
	userdata_t *ud = userdata_open(dir, NULL);
	CHECK(ud != NULL);
	snprintf(path, sizeof path, "%s/user.db", dir);
	CHECK(unlink(path) == 0);
	char wal[210];
	snprintf(wal, sizeof wal, "%s-wal", path);
	unlink(wal);
	snprintf(wal, sizeof wal, "%s-shm", path);
	unlink(wal);
	CHECK(!library_attach_userdata(l, ud));
	CHECK(library_album_count(l, &q) == 0 && library_albums(l, &q, 0, 8, al) == 0);
	CHECK(!library_has_favourites(l) && fav_count(l) == 0);
	CHECK(library_album_count(l, NULL) == 5); /* the library itself still works */
	userdata_close(ud);
	library_writer_close(w);
	library_close(l);
	env_free(&e);
}

static void test_library_favourite_paths(void) {
	env_t e;
	env_init(&e);
	library_writer_t *w;
	library_t *l = sort_fixture(&e, &w);
	CHECK(!library_has_favourites(l) && fav_count(l) == 0);
	userdata_t *ud = open_user(&e, l);
	char **v = NULL;
	CHECK(!library_has_favourites(l) && library_favourite_paths(l, 0, &v) == 0 && v == NULL);
	/* Neither a file that is gone nor a book is one to show. */
	CHECK(userdata_set_favourite(ud, "gone/x.flac", true, 5));
	CHECK(userdata_set_favourite(ud, "Audiobooks/s/01.m4a", true, 6));
	CHECK(!library_has_favourites(l) && fav_count(l) == 0);
	/* a, missing, then c, then a book; set through userdata, seen through the library. */
	CHECK(userdata_set_favourite(ud, "a/01.flac", true, 10));
	CHECK(userdata_set_favourite(ud, "gone/x.flac", true, 20));
	CHECK(userdata_set_favourite(ud, "c/01.flac", true, 30));
	CHECK(userdata_set_favourite(ud, "Audiobooks/s/01.m4a", true, 40));
	CHECK(library_has_favourites(l) && fav_count(l) == 2);
	size_t n = library_favourite_paths(l, 0, &v);
	static const char *const want[] = {"Audiobooks/s/01.m4a", "c/01.flac", "gone/x.flac", "a/01.flac"};
	CHECK(n == 4);
	for (size_t i = 0; i < n && i < 4; i++) {
		CHECK(strncmp(v[i], e.root, strlen(e.root)) == 0 && strcmp(v[i] + strlen(e.root) + 1, want[i]) == 0);
	}
	bool music[4], any[4];
	library_has_paths(l, (const char *const *)v, n, true, music);
	library_has_paths(l, (const char *const *)v, n, false, any);
	CHECK(!music[0] && music[1] && !music[2] && music[3]);
	CHECK(any[0] && any[1] && !any[2] && any[3]);
	library_free_paths(v, n);
	/* The newest only. */
	n = library_favourite_paths(l, 2, &v);
	CHECK(n == 2 && strcmp(v[1] + strlen(e.root) + 1, "c/01.flac") == 0);
	library_free_paths(v, n);
	/* Off again. */
	CHECK(userdata_set_favourite(ud, "c/01.flac", false, 50));
	CHECK(fav_count(l) == 1);
	userdata_close(ud);
	library_writer_close(w);
	library_close(l);
	env_free(&e);
}

static void put_book(userdata_t *ud, const char *key, bool finished, int64_t at) {
	userdata_book_t b = {.played_at = at, .finished = finished};
	snprintf(b.file, sizeof b.file, "%s", key);
	CHECK(userdata_book_put(ud, key, &b));
}

/* Three books: A finished at 200, B finished at 300, C begun; a finished key the library lacks. */
static void test_shelves(void) {
	env_t e;
	env_init(&e);
	library_t *l = env_open(&e);
	library_writer_t *w = l ? library_writer_open(l) : NULL;
	CHECK(w != NULL);
	if (!w) {
		library_close(l);
		env_free(&e);
		return;
	}
	media_tags_t t = tags("A", "", "", "A");
	put(w, "Audiobooks/A/a.m4b", &t, 1);
	t = tags("B", "", "", "B");
	put(w, "Audiobooks/B/b.m4b", &t, 1);
	t = tags("C", "", "", "C");
	put(w, "Audiobooks/C/c.m4b", &t, 1);
	lib_book_t b[4];
	/* Not attached: every book is unfinished, none finished. */
	CHECK(library_shelf_count(l, LIB_SHELF_UNFINISHED) == 3 && library_shelf_count(l, LIB_SHELF_FINISHED) == 0);
	CHECK(library_shelf_books(l, LIB_SHELF_UNFINISHED, 0, 4, b) == 3);
	CHECK(strcmp(b[0].title, "A") == 0 && strcmp(b[1].title, "B") == 0 && strcmp(b[2].title, "C") == 0);
	CHECK(library_shelf_books(l, LIB_SHELF_FINISHED, 0, 4, b) == 0 && library_finished_since(l, 0) == 0);

	userdata_t *ud = open_user(&e, l);
	put_book(ud, "Audiobooks/A/a.m4b", true, 200);
	put_book(ud, "Audiobooks/B/b.m4b", true, 300);
	put_book(ud, "Audiobooks/C/c.m4b", false, 400);
	put_book(ud, "Audiobooks/Gone/g.m4b", true, 500);
	CHECK(library_shelf_count(l, LIB_SHELF_UNFINISHED) == 1 && library_shelf_count(l, LIB_SHELF_FINISHED) == 2);
	CHECK(library_shelf_books(l, LIB_SHELF_UNFINISHED, 0, 4, b) == 1 && strcmp(b[0].key, "Audiobooks/C/c.m4b") == 0);
	CHECK(library_shelf_books(l, LIB_SHELF_FINISHED, 0, 4, b) == 2);
	CHECK(strcmp(b[0].title, "B") == 0 && strcmp(b[1].title, "A") == 0 && b[0].files == 1);
	CHECK(library_shelf_books(l, LIB_SHELF_FINISHED, 1, 4, b) == 1 && strcmp(b[0].title, "A") == 0);
	CHECK(library_shelf_books(l, LIB_SHELF_FINISHED, 2, 4, b) == 0 && library_shelf_books(l, LIB_SHELF_FINISHED, 0, 0, b) == 0);
	CHECK(library_finished_since(l, 250) == 1 && library_finished_since(l, 0) == 2 && library_finished_since(l, 301) == 0);
	/* A book begun again leaves the shelf. */
	put_book(ud, "Audiobooks/A/a.m4b", false, 600);
	CHECK(library_shelf_count(l, LIB_SHELF_UNFINISHED) == 2 && library_shelf_count(l, LIB_SHELF_FINISHED) == 1);
	CHECK(library_shelf_books(l, LIB_SHELF_UNFINISHED, 0, 4, b) == 2 && strcmp(b[0].title, "A") == 0 && strcmp(b[1].title, "C") == 0);
	userdata_close(ud);
	library_writer_close(w);
	library_close(l);
	env_free(&e);
}

/* A book of one file under Audiobooks/<title>/ (its own album), with its author's and its series' tags. */
static void series_book(library_writer_t *w, const char *title, const char *artist, const char *album_artist,
						const char *series, const char *part) {
	media_tags_t t = tags(title, artist, album_artist, title);
	snprintf(t.series, sizeof t.series, "%s", series);
	snprintf(t.series_part, sizeof t.series_part, "%s", part);
	char path[192];
	snprintf(path, sizeof path, "Audiobooks/%s/1.flac", title);
	put(w, path, &t, 1);
}

/* A library and its writer for the series tests; NULL (and nothing left open) on failure. */
static library_t *series_env(env_t *e, library_writer_t **w) {
	env_init(e);
	library_t *l = env_open(e);
	*w = l ? library_writer_open(l) : NULL;
	CHECK(*w != NULL);
	if (!*w) {
		library_close(l);
		env_free(e);
		return NULL;
	}
	return l;
}

static void series_env_free(env_t *e, library_t *l, library_writer_t *w) {
	library_writer_close(w);
	library_close(l);
	env_free(e);
}

/* The titles of a page of books, joined by ",". */
static void book_titles(const lib_book_t *b, size_t n, char *out, size_t cap) {
	size_t len = 0;
	out[0] = '\0';
	for (size_t i = 0; i < n && len < cap; i++)
		len += (size_t)snprintf(out + len, cap - len, "%s%s", i ? "," : "", b[i].title);
}

/* What a scan stores of a book's series and author, and what the book rows read back. */
static void test_library_series_columns(void) {
	env_t e;
	library_writer_t *w;
	library_t *l = series_env(&e, &w);
	if (!l)
		return;
	series_book(w, "One", "Narrator", "Joe Abercrombie", "The First Law", "2/5");
	series_book(w, "Two", "Joe Abercrombie", "", "The First Law", "Book Two");
	series_book(w, "Three", "", "", "", "");
	media_tags_t t = tags("Song", "A", "", "Album");
	snprintf(t.series, sizeof t.series, "Music Series");
	put(w, "A/1.flac", &t, 1);

	CHECK(db_int(e.db, "SELECT series = 'The First Law' AND series_part = '2/5' AND series_key = 'first law'"
					   " AND series_num = 2 FROM tracks WHERE path = 'Audiobooks/One/1.flac'") == 1);
	CHECK(db_int(e.db, "SELECT series_part = 'Book Two' AND series_key = 'first law' AND series_num IS NULL"
					   " FROM tracks WHERE path = 'Audiobooks/Two/1.flac'") == 1);
	/* The author: the album artist, else the artist. */
	CHECK(db_int(e.db, "SELECT count(*) FROM tracks WHERE author_key = 'joe abercrombie'") == 2);
	/* No series, no author: empty keys and no number. */
	CHECK(db_int(e.db, "SELECT series = '' AND series_key = '' AND series_num IS NULL AND author_key = ''"
					   " FROM tracks WHERE path = 'Audiobooks/Three/1.flac'") == 1);

	lib_book_t b;
	CHECK(library_book_by_key(l, "Audiobooks/One/1.flac", &b));
	CHECK(strcmp(b.series, "The First Law") == 0 && strcmp(b.series_part, "2/5") == 0);
	CHECK(strcmp(b.series_key, "first law") == 0 && strcmp(b.author_key, "joe abercrombie") == 0);
	CHECK(strcmp(b.author, "Joe Abercrombie") == 0);
	lib_book_t all[4];
	CHECK(library_books(l, 0, 4, all) == 3);
	CHECK(strcmp(all[0].title, "One") == 0 && strcmp(all[0].series_key, "first law") == 0);
	CHECK(strcmp(all[1].title, "Three") == 0 && all[1].series[0] == '\0' && all[1].series_key[0] == '\0' &&
		  all[1].author_key[0] == '\0');
	series_env_free(&e, l, w);
}

/* A version-11 database opens at 12: its books are re-read by the next scan, its music is not. */
static void test_library_migrate_11_to_12(void) {
	env_t e;
	library_writer_t *w;
	library_t *l = series_env(&e, &w);
	if (!l)
		return;
	series_book(w, "Book", "Author", "", "", "");
	media_tags_t t = tags("Song", "A", "", "Album");
	put(w, "A/1.flac", &t, 1);
	library_writer_close(w);
	library_close(l);
	exec_sql(e.db, UNDO_12 "UPDATE tracks SET mtime = 5; PRAGMA user_version = 11");
	CHECK(db_int(e.db, "SELECT count(*) FROM pragma_table_info('tracks') WHERE name = 'series'") == 0);

	l = env_open(&e);
	if (l) {
		CHECK(library_book_count(l) == 1 && library_track_count(l, NULL) == 1);
		library_close(l);
	}
	CHECK(db_int(e.db, "PRAGMA user_version") == 12);
	CHECK(db_int(e.db, "SELECT mtime FROM tracks WHERE path = 'Audiobooks/Book/1.flac'") == -1);
	CHECK(db_int(e.db, "SELECT mtime FROM tracks WHERE path = 'A/1.flac'") == 5);
	CHECK(db_int(e.db, "SELECT count(*) FROM pragma_table_info('tracks') WHERE name IN"
					   " ('series', 'series_part', 'series_key', 'author_key', 'series_num')") == 5);
	CHECK(db_int(e.db, "SELECT count(*) FROM sqlite_schema WHERE type = 'index' AND"
					   " (sql LIKE '%tracks(series_key) WHERE is_book = 1' OR sql LIKE '%tracks(author_key) WHERE is_book = 1')") == 2);
	env_free(&e);
}

/* Authors: one per author key (case and accents folded), named by the most common spelling (the least by bytes on a
 * tie), A-Z by key; a book with no author is in none, and music is in none. */
/* A key longer than its field and cut just after a space (byte 63 here): the key a list gives still finds the books. */
static void test_library_book_key_cut_at_space(void) {
	env_t e;
	library_writer_t *w;
	library_t *l = series_env(&e, &w);
	if (!l)
		return;
	char name[80];
	memset(name, 'x', sizeof name);
	name[sizeof(((lib_book_t *)0)->series_key) - 2] = ' ';
	name[sizeof name - 1] = '\0';
	series_book(w, "Long", name, "", name, "1");
	lib_book_series_t s;
	lib_book_author_t a;
	lib_book_t b;
	CHECK(library_book_series(l, 0, 1, &s) == 1 && library_series_book_count(l, s.key) == 1);
	CHECK(library_book_authors(l, 0, 1, &a) == 1 && library_author_book_count(l, a.key) == 1);
	CHECK(library_books(l, 0, 1, &b) == 1 && library_series_books(l, b.series_key, 0, 1, &b) == 1 &&
		  library_author_books(l, b.author_key, 0, 1, &b) == 1);
	series_env_free(&e, l, w);
}

static void test_library_book_authors(void) {
	env_t e;
	library_writer_t *w;
	library_t *l = series_env(&e, &w);
	if (!l)
		return;
	series_book(w, "A1", "Narrator", "Joe Abercrombie", "", "");
	series_book(w, "A2", "Joe Abercrombie", "", "", "");
	series_book(w, "A3", "joe abercrombie", "", "", "");
	series_book(w, "B1", "Brontë", "", "", "");
	series_book(w, "B2", "Bronte", "", "", "");
	series_book(w, "S1", "Brandon Sanderson", "", "", "");
	series_book(w, "N1", "", "", "", "");
	media_tags_t t = tags("Song", "Aardvark", "", "Album");
	put(w, "A/1.flac", &t, 1);

	CHECK(library_book_author_count(l) == 3);
	lib_book_author_t a[4];
	memset(a, 0, sizeof a);
	CHECK(library_book_authors(l, 0, 4, a) == 3);
	CHECK(strcmp(a[0].key, "brandon sanderson") == 0 && strcmp(a[0].name, "Brandon Sanderson") == 0 && a[0].books == 1);
	CHECK(strcmp(a[1].key, "bronte") == 0 && strcmp(a[1].name, "Bronte") == 0 && a[1].books == 2);
	CHECK(strcmp(a[2].key, "joe abercrombie") == 0 && strcmp(a[2].name, "Joe Abercrombie") == 0 && a[2].books == 3);
	/* Paging. */
	CHECK(library_book_authors(l, 2, 4, a) == 1 && strcmp(a[0].name, "Joe Abercrombie") == 0);
	CHECK(library_book_authors(l, 3, 4, a) == 0 && library_book_authors(l, 0, 0, a) == 0);
	CHECK(library_author_book_count(l, "joe abercrombie") == 3 && library_author_book_count(l, "nobody") == 0);
	series_env_free(&e, l, w);
}

/* A series' books: by number (1, 1.5, 2, 10), then the unnumbered by title key; finished ones too. */
static void test_library_book_series_order(void) {
	env_t e;
	library_writer_t *w;
	library_t *l = series_env(&e, &w);
	if (!l)
		return;
	series_book(w, "Ten", "Ann", "", "Saga", "10");
	series_book(w, "Two", "Ann", "", "Saga", "2");
	series_book(w, "One and a half", "Ann", "", "Saga", "1.5");
	series_book(w, "Zeta", "Ann", "", "Saga", "");
	series_book(w, "Beta", "Ann", "", "Saga", "Book Two");
	series_book(w, "One", "Ann", "", "Saga", "1");
	series_book(w, "Elsewhere", "Ann", "", "Other", "1");
	userdata_t *ud = open_user(&e, l);
	put_book(ud, "Audiobooks/Two/1.flac", true, 100);
	CHECK(library_shelf_count(l, LIB_SHELF_FINISHED) == 1);

	CHECK(library_series_book_count(l, "saga") == 6);
	lib_book_t b[8];
	char titles[160];
	size_t n = library_series_books(l, "saga", 0, 8, b);
	book_titles(b, n, titles, sizeof titles);
	CHECK(strcmp(titles, "One,One and a half,Two,Ten,Beta,Zeta") == 0);
	CHECK(strcmp(b[1].series_part, "1.5") == 0 && strcmp(b[4].series_part, "Book Two") == 0 &&
		  strcmp(b[0].series, "Saga") == 0);
	n = library_series_books(l, "saga", 4, 8, b);
	book_titles(b, n, titles, sizeof titles);
	CHECK(strcmp(titles, "Beta,Zeta") == 0);
	CHECK(library_series_books(l, "nothing", 0, 8, b) == 0 && library_series_book_count(l, "nothing") == 0);
	/* Finished books count in the lists too. */
	CHECK(library_author_book_count(l, "ann") == 7 && library_book_series_count(l) == 2);
	userdata_close(ud);
	series_env_free(&e, l, w);
}

/* An author's books: series A-Z, each in number order, then the books with no series by title. */
static void test_library_author_books_order(void) {
	env_t e;
	library_writer_t *w;
	library_t *l = series_env(&e, &w);
	if (!l)
		return;
	series_book(w, "Zed", "Ann", "", "", "");
	series_book(w, "B2", "Ann", "", "Beta Saga", "2");
	series_book(w, "Mid", "Ann", "", "", "");
	series_book(w, "A1", "Ann", "", "Alpha Saga", "1");
	series_book(w, "B1", "Ann", "", "Beta Saga", "1");
	series_book(w, "Bob's", "Bob", "", "Alpha Saga", "2");

	CHECK(library_author_book_count(l, "ann") == 5);
	lib_book_t b[8];
	char titles[160];
	size_t n = library_author_books(l, "ann", 0, 8, b);
	book_titles(b, n, titles, sizeof titles);
	CHECK(strcmp(titles, "A1,B1,B2,Mid,Zed") == 0);
	CHECK(strcmp(b[0].series_key, "alpha saga") == 0 && strcmp(b[2].series_key, "beta saga") == 0 &&
		  b[3].series_key[0] == '\0' && strcmp(b[4].author_key, "ann") == 0);
	n = library_author_books(l, "ann", 3, 1, b);
	book_titles(b, n, titles, sizeof titles);
	CHECK(strcmp(titles, "Mid") == 0);
	CHECK(library_author_books(l, "nobody", 0, 8, b) == 0);
	series_env_free(&e, l, w);
}

/* The Series list: A-Z by key, the most common spelling, "Various authors" when its books' authors differ, its first
 * book's cover; a book whose second file names another series counts once, under its first file's. */
static void test_library_series_list(void) {
	env_t e;
	library_writer_t *w;
	library_t *l = series_env(&e, &w);
	if (!l)
		return;
	series_book(w, "Aa second", "Yan", "", "Shared", "2");
	series_book(w, "Zz first", "Xu", "", "Shared", "1");
	series_book(w, "Solo 1", "Zoe", "", "Solo", "1");
	series_book(w, "Solo 2", "zoe", "", "SOLO", "2");
	media_tags_t t = tags("Part 1", "Zoe", "", "Solo 3");
	snprintf(t.series, sizeof t.series, "Solo");
	snprintf(t.series_part, sizeof t.series_part, "3");
	t.track = 1;
	put(w, "Audiobooks/Solo 3/1.flac", &t, 1);
	t = tags("Part 2", "Zoe", "", "Solo 3");
	snprintf(t.series, sizeof t.series, "Other");
	snprintf(t.series_part, sizeof t.series_part, "1");
	t.track = 2;
	put(w, "Audiobooks/Solo 3/2.flac", &t, 1);
	t = tags("Song", "A", "", "Album");
	snprintf(t.series, sizeof t.series, "Music Series");
	put(w, "A/1.flac", &t, 1);
	exec_sql(e.db, "UPDATE albums SET cover_state = 1, cover_src = '00000000000000a1' WHERE title = 'Zz first';"
				   " UPDATE albums SET cover_state = 1, cover_src = '00000000000000a2' WHERE title = 'Aa second';"
				   " UPDATE albums SET cover_state = 1, cover_src = '00000000000000b1' WHERE title = 'Solo 1';");

	CHECK(library_book_series_count(l) == 2);
	lib_book_series_t s[4];
	memset(s, 0, sizeof s);
	CHECK(library_book_series(l, 0, 4, s) == 2);
	CHECK(strcmp(s[0].key, "shared") == 0 && strcmp(s[0].name, "Shared") == 0 && s[0].books == 2);
	CHECK(strcmp(s[0].author, "Various authors") == 0 && strcmp(s[0].cover, "00000000000000a1") == 0);
	CHECK(strcmp(s[1].key, "solo") == 0 && strcmp(s[1].name, "Solo") == 0 && s[1].books == 3);
	CHECK(strcmp(s[1].author, "Zoe") == 0 && strcmp(s[1].cover, "00000000000000b1") == 0);
	CHECK(library_book_series(l, 1, 4, s) == 1 && strcmp(s[0].key, "solo") == 0);
	CHECK(library_book_series(l, 2, 4, s) == 0 && library_book_series(l, 0, 0, s) == 0);
	CHECK(library_series_book_count(l, "solo") == 3 && library_series_book_count(l, "other") == 0);
	lib_book_t b[4];
	char titles[96];
	size_t n = library_series_books(l, "solo", 0, 4, b);
	book_titles(b, n, titles, sizeof titles);
	CHECK(strcmp(titles, "Solo 1,Solo 2,Solo 3") == 0 && b[2].files == 2 && strcmp(b[2].series_part, "3") == 0);
	series_env_free(&e, l, w);
}

/* A series' author: a book with no author neither makes it "Various authors" nor, first in the series, blanks it (the
 * next book's with one is shown); a series with no author has none. The A-Z jump's count of the series before a
 * key. */
static void test_library_series_author_gaps(void) {
	env_t e;
	library_writer_t *w;
	library_t *l = series_env(&e, &w);
	if (!l)
		return;
	series_book(w, "Gap 1", "", "", "Gappy", "1");
	series_book(w, "Gap 2", "Ann", "", "Gappy", "2");
	series_book(w, "Gap 3", "ann", "", "Gappy", "3");
	series_book(w, "Mixed 1", "Bea", "", "Mixed", "1");
	series_book(w, "Mixed 2", "", "", "Mixed", "2");
	series_book(w, "Nobody 1", "", "", "Nobody", "1");
	series_book(w, "Two 1", "Cy", "", "Twofold", "1");
	series_book(w, "Two 2", "", "", "Twofold", "2");
	series_book(w, "Two 3", "Di", "", "Twofold", "3");
	lib_book_series_t s[4];
	memset(s, 0, sizeof s);
	CHECK(library_book_series(l, 0, 4, s) == 4);
	CHECK(strcmp(s[0].key, "gappy") == 0 && strcmp(s[0].author, "Ann") == 0 && s[0].books == 3);
	CHECK(strcmp(s[1].key, "mixed") == 0 && strcmp(s[1].author, "Bea") == 0);
	CHECK(strcmp(s[2].key, "nobody") == 0 && strcmp(s[2].author, "") == 0);
	CHECK(strcmp(s[3].key, "twofold") == 0 && strcmp(s[3].author, "Various authors") == 0);
	CHECK(library_book_series_below(l, "a") == 0 && library_book_series_below(l, "g") == 0);
	CHECK(library_book_series_below(l, "h") == 1 && library_book_series_below(l, "n") == 2);
	CHECK(library_book_series_below(l, "o") == 3 && library_book_series_below(l, "z") == 4);
	CHECK(library_book_series_below(l, "") == 0 && library_book_series_below(l, NULL) == 0);
	series_env_free(&e, l, w);
}

/* The articles rule re-keys the series and author keys with the others. */
static void test_library_series_rekey(void) {
	env_t e;
	library_writer_t *w;
	library_t *l = series_env(&e, &w);
	if (!l)
		return;
	series_book(w, "Book", "The Narrators", "", "The First Law", "1");
	series_book(w, "Plain", "", "", "", "");
	library_writer_close(w);
	lib_book_series_t s;
	CHECK(library_book_series(l, 0, 1, &s) == 1 && s.key[0] == 'f');
	lib_book_author_t a;
	CHECK(library_book_authors(l, 0, 1, &a) == 1 && strcmp(a.key, "narrators") == 0);

	lib_set_strip_articles(false);
	w = library_writer_open(l);
	CHECK(w != NULL);
	if (w) {
		bool changed = false;
		CHECK(library_writer_rekey(w, &changed) && changed);
		library_writer_close(w);
	}
	lib_set_strip_articles(true);
	CHECK(library_book_series(l, 0, 1, &s) == 1 && strcmp(s.key, "the first law") == 0 &&
		  strcmp(s.name, "The First Law") == 0);
	CHECK(library_book_authors(l, 0, 1, &a) == 1 && strcmp(a.key, "the narrators") == 0);
	CHECK(library_series_book_count(l, "the first law") == 1 && library_author_book_count(l, "the narrators") == 1);
	CHECK(db_int(e.db, "SELECT series_key = '' AND author_key = '' FROM tracks WHERE title = 'Plain'") == 1);
	library_close(l);
	env_free(&e);
}

/* A play's last only grows, so the plays below go in time order. Plays on the sort fixture: One a/01 x2 (last 51),
 * Abbey Road b/02 x1 (100) and b/01 x3 (302), Hits c/01 x2 (201); a book's file and a file the library lacks. */
static void play_n(userdata_t *ud, const char *rel, int n, int64_t at) {
	for (int i = 0; i < n; i++)
		CHECK(userdata_played(ud, rel, at, NULL));
}

static void test_library_history(void) {
	env_t e;
	env_init(&e);
	library_writer_t *w;
	library_t *l = sort_fixture(&e, &w);
	lib_track_t tr[8];
	lib_album_t al[8];
	int counts[8];
	CHECK(library_history_tracks(l, LIB_HIST_RECENT, 0, 8, tr, counts) == 0); /* not attached */
	userdata_t *ud = open_user(&e, l);
	CHECK(library_history_tracks(l, LIB_HIST_RECENT, 0, 8, tr, counts) == 0);
	CHECK(library_history_count(l, 0, 1000) == 0 && library_history_count(l, 1, 1000) == 0);
	play_n(ud, "a/01.flac", 2, 50);
	play_n(ud, "b/02.flac", 1, 100);
	play_n(ud, "c/01.flac", 2, 200);
	play_n(ud, "b/01.flac", 3, 300);
	play_n(ud, "Audiobooks/s/01.m4a", 5, 400);
	play_n(ud, "gone/x.flac", 5, 500);

	CHECK(library_history_count(l, 0, 1000) == 4 && library_history_count(l, 1, 1000) == 3);
	CHECK(library_history_tracks(l, LIB_HIST_RECENT, 0, 8, tr, counts) == 4);
	CHECK(strcmp(tr[0].title, "Come Together") == 0 && counts[0] == 3);
	CHECK(strcmp(tr[1].title, "h1") == 0 && counts[1] == 2);
	CHECK(strcmp(tr[2].title, "Something") == 0 && counts[2] == 1);
	CHECK(strcmp(tr[3].title, "Song") == 0 && counts[3] == 2);
	CHECK(tr[0].path[0] == '/' && strncmp(tr[0].path, e.root, strlen(e.root)) == 0);
	CHECK(library_history_tracks(l, LIB_HIST_RECENT, 1, 2, tr, NULL) == 2 && strcmp(tr[0].title, "h1") == 0);
	/* count desc, then last desc: Come Together (3), h1 (2, 201), Song (2, 51), Something (1) */
	CHECK(library_history_tracks(l, LIB_HIST_MOST, 0, 8, tr, counts) == 4);
	CHECK(strcmp(tr[0].title, "Come Together") == 0 && strcmp(tr[1].title, "h1") == 0 &&
		  strcmp(tr[2].title, "Song") == 0 && strcmp(tr[3].title, "Something") == 0);
	CHECK(counts[1] == 2 && counts[2] == 2 && counts[3] == 1);

	/* Albums: Abbey Road 4 plays last 302, Hits 2 / 201, One 2 / 51. */
	CHECK(library_history_albums(l, LIB_HIST_RECENT, 0, 8, al) == 3);
	CHECK(strcmp(al[0].title, "Abbey Road") == 0 && strcmp(al[1].title, "Hits") == 0 && strcmp(al[2].title, "One") == 0);
	CHECK(library_history_albums(l, LIB_HIST_MOST, 0, 8, al) == 3);
	CHECK(strcmp(al[0].title, "Abbey Road") == 0 && strcmp(al[1].title, "Hits") == 0 && strcmp(al[2].title, "One") == 0);

	/* Lately: last < now - 2 592 000, oldest first. */
	int64_t now = 302 + LIB_HIST_LATELY_S; /* Abbey Road's last is exactly 30 days old: not yet */
	CHECK(library_lately_albums(l, now, 0, 8, al) == 2);
	CHECK(strcmp(al[0].title, "One") == 0 && strcmp(al[1].title, "Hits") == 0);
	CHECK(library_history_count(l, 2, now) == 2);
	CHECK(library_lately_albums(l, now + 1, 0, 8, al) == 3 && strcmp(al[2].title, "Abbey Road") == 0);
	CHECK(library_lately_albums(l, now, 1, 8, al) == 1 && strcmp(al[0].title, "Hits") == 0);
	CHECK(library_history_count(l, 2, 100) == 0 && library_history_count(l, 3, 1) == 0);

	/* One played more than the others now: first by count. */
	play_n(ud, "a/01.flac", 4, 600); /* 6 plays */
	CHECK(library_history_albums(l, LIB_HIST_MOST, 0, 8, al) == 3 && strcmp(al[0].title, "One") == 0);
	CHECK(library_history_albums(l, LIB_HIST_MOST, 2, 8, al) == 1 && strcmp(al[0].title, "Hits") == 0);

	/* A track gone from the library is not listed. */
	CHECK(library_writer_begin(w));
	uint32_t scan = library_writer_new_scan_id(w);
	CHECK(library_writer_check(w, "b/01.flac", 1, 100, scan) == 1);
	CHECK(library_writer_remove_unseen(w, scan, NULL));
	CHECK(library_writer_commit(w));
	CHECK(library_history_count(l, 0, 1000) == 1);
	CHECK(library_history_tracks(l, LIB_HIST_MOST, 0, 8, tr, NULL) == 1 && strcmp(tr[0].title, "Come Together") == 0);
	CHECK(library_history_albums(l, LIB_HIST_RECENT, 0, 8, al) == 1 && strcmp(al[0].title, "Abbey Road") == 0);
	userdata_close(ud);
	library_writer_close(w);
	library_close(l);
	env_free(&e);
}

/* The ids (and the last column, a count) a History list must have: the plain query over every play, as it is defined.
 * -1 rows when it fails. */
static int hist_want(const env_t *e, const char *sql, int64_t before, int64_t *ids, int64_t *counts) {
	sqlite3 *db = NULL;
	sqlite3_stmt *s = NULL;
	char attach[256];
	int n = -1;
	snprintf(attach, sizeof attach, "ATTACH '%s/state/user.db' AS user", e->dir);
	if (sqlite3_open(e->db, &db) == SQLITE_OK && sqlite3_exec(db, attach, NULL, NULL, NULL) == SQLITE_OK &&
		sqlite3_prepare_v2(db, sql, -1, &s, NULL) == SQLITE_OK) {
		sqlite3_bind_int64(s, 1, before);
		for (n = 0; n < LIB_HIST_MAX && sqlite3_step(s) == SQLITE_ROW; n++) {
			ids[n] = sqlite3_column_int64(s, 0);
			counts[n] = sqlite3_column_int64(s, 1);
		}
	} else {
		fprintf(stderr, "%s\n", sqlite3_errmsg(db));
	}
	sqlite3_finalize(s);
	sqlite3_close(db);
	return n;
}

#define WANT_TRACKS "SELECT t.id, p.count FROM tracks t JOIN user.plays p ON p.path = t.path WHERE t.is_book = 0 ORDER BY "
#define WANT_ALBUMS                                                                                                 \
	"SELECT * FROM (SELECT t.album_id a, sum(p.count) c, max(p.last) l FROM tracks t JOIN user.plays p"             \
	" ON p.path = t.path WHERE t.is_book = 0 GROUP BY t.album_id) "

/* Every History list, page and count against the plain queries, over random plays: many at one time and with one
 * count (the ties' order), books and files the library lacks among them, the newest all of a few albums (the newest
 * plays alone do not fill a page), and few of them or thousands. */
static void test_library_history_same(void) {
	static lib_track_t tr[300];
	static lib_album_t al[300];
	static int64_t ids[LIB_HIST_MAX], want_counts[LIB_HIST_MAX];
	static int counts[300];
	for (int round = 0; round < 4; round++) {
		env_t e;
		env_init(&e);
		library_t *l = env_open(&e);
		library_writer_t *w = library_writer_open(l);
		CHECK(w != NULL);
		enum { ALBUMS = 260, PER = 10 };
		CHECK(library_writer_begin(w));
		for (int i = 0; i < ALBUMS * PER; i++) {
			char rel[48], title[32], album[32];
			bool book = i / PER % 13 == 5;
			snprintf(rel, sizeof rel, "%sd%03d/%02d.%s", book ? "Audiobooks/" : "", i / PER, i % PER, book ? "m4b" : "flac");
			snprintf(title, sizeof title, "T%04d", i);
			snprintf(album, sizeof album, "A%03d", i / PER);
			media_tags_t t = tags(title, "Artist", "", album);
			put(w, rel, &t, 1);
		}
		CHECK(library_writer_commit(w));
		userdata_t *ud = open_user(&e, l);
		sqlite3 *db = NULL;
		sqlite3_stmt *s = NULL;
		char path[256];
		snprintf(path, sizeof path, "%s/state/user.db", e.dir);
		CHECK(sqlite3_open(path, &db) == SQLITE_OK && sqlite3_exec(db, "BEGIN", NULL, NULL, NULL) == SQLITE_OK);
		CHECK(sqlite3_prepare_v2(db, "INSERT OR REPLACE INTO plays VALUES(?1, ?2, ?3)", -1, &s, NULL) == SQLITE_OK);
		uint32_t seed = 99 + (uint32_t)round;
		int plays = round == 0 ? 60 : round == 1 ? 600 : 9000;
		for (int i = 0; i < plays; i++) {
			seed = seed * 1103515245u + 12345u;
			uint32_t v = seed >> 8;
			int track = round == 3 && i > 500 ? (int)(v % 300) : (int)(v % (ALBUMS * PER));
			char rel[48];
			bool book = track / PER % 13 == 5;
			if (v % 7 == 0) snprintf(rel, sizeof rel, "gone/%u.flac", (unsigned)(v % 5000));
			else snprintf(rel, sizeof rel, "%sd%03d/%02d.%s", book ? "Audiobooks/" : "", track / PER, track % PER, book ? "m4b" : "flac");
			sqlite3_bind_text(s, 1, rel, -1, SQLITE_TRANSIENT);
			sqlite3_bind_int64(s, 2, v % 7 == 0 ? 900 : 1 + (int64_t)(v / 64 % 5));
			sqlite3_bind_int64(s, 3, 1000 + i / 9);
			CHECK(sqlite3_step(s) == SQLITE_DONE);
			sqlite3_reset(s);
		}
		sqlite3_finalize(s);
		CHECK(sqlite3_exec(db, "COMMIT", NULL, NULL, NULL) == SQLITE_OK);
		sqlite3_close(db);

		static const size_t pages[][2] = {{0, 300}, {0, 8}, {37, 60}, {190, 30}};
		int64_t before = 1000 + (round == 2 ? plays / 9 - 5 : plays / 9 / 2); /* some albums older, some not */
		for (int list = 0; list < 5; list++) {
			const char *sql = list == 0   ? WANT_TRACKS "p.last DESC, p.rowid DESC"
							  : list == 1 ? WANT_TRACKS "p.count DESC, p.last DESC, p.rowid DESC"
							  : list == 2 ? WANT_ALBUMS "ORDER BY l DESC, a"
							  : list == 3 ? WANT_ALBUMS "ORDER BY c DESC, l DESC, a"
										  : WANT_ALBUMS "WHERE l < ?1 ORDER BY l, a";
			int n = hist_want(&e, sql, before, ids, want_counts);
			CHECK(n > 0);
			for (int p = 0; p < 4; p++) {
				size_t off = pages[p][0], cap = pages[p][1];
				size_t want = (size_t)n > off ? (size_t)n - off : 0;
				if (want > cap) want = cap;
				size_t got = list == 0   ? library_history_tracks(l, LIB_HIST_RECENT, off, cap, tr, counts)
							 : list == 1 ? library_history_tracks(l, LIB_HIST_MOST, off, cap, tr, counts)
							 : list == 2 ? library_history_albums(l, LIB_HIST_RECENT, off, cap, al)
							 : list == 3 ? library_history_albums(l, LIB_HIST_MOST, off, cap, al)
										 : library_lately_albums(l, before + LIB_HIST_LATELY_S, off, cap, al);
				CHECK(got == want);
				for (size_t i = 0; i < got && i < want; i++) {
					CHECK((list < 2 ? tr[i].id : al[i].id) == ids[off + i]);
					if (list < 2) CHECK(counts[i] == want_counts[off + i]);
				}
			}
			int kind = list < 2 ? 0 : list < 4 ? 1 : 2;
			CHECK(library_history_count(l, kind, before + LIB_HIST_LATELY_S) == (size_t)n);
		}
		userdata_close(ud);
		library_writer_close(w);
		library_close(l);
		env_free(&e);
	}
}

/* Files put in one transaction (their albums worked out once, at its end) against the same files each put on its own:
 * more albums than are kept for the end, put in turns, then some retagged into other albums. Every album the same. */
static void test_library_put_batch_same(void) {
	char *dump[2] = {NULL, NULL};
	for (int batch = 0; batch < 2; batch++) {
		env_t e;
		env_init(&e);
		library_t *l = env_open(&e);
		library_writer_t *w = library_writer_open(l);
		CHECK(w != NULL);
		for (int pass = 0; pass < 2; pass++) {
			CHECK(!batch || library_writer_begin(w));
			for (int i = 0; i < 600; i++) {
				int at = pass ? i * 7 % 600 : i;
				if (pass && at % 5) continue;
				char rel[48], title[32], album[32], artist[32];
				snprintf(rel, sizeof rel, "d%03d/%02d.flac", at % 100, at / 100);
				snprintf(title, sizeof title, "T%04d", at);
				snprintf(album, sizeof album, "A%03d", (at + (pass ? at / 100 : 0)) % 100);
				snprintf(artist, sizeof artist, "Artist %d", at % 100 < 50 ? at % 10 : at % 3 + at / 300);
				media_tags_t t = tags(title, artist, at % 100 < 50 ? "" : "Band", album);
				t.year = at % 4 ? 1990 + at % 30 : 0;
				t.duration_ms = 1000u + (unsigned)at;
				t.bits = at % 100 < 20 ? 24 : at % 2 ? 16 : 24;
				put(w, rel, &t, 1);
			}
			CHECK(!batch || library_writer_commit(w));
		}
		library_writer_close(w);
		library_close(l);
		sqlite3 *db = NULL;
		sqlite3_stmt *s = NULL;
		CHECK(sqlite3_open(e.db, &db) == SQLITE_OK);
		CHECK(sqlite3_prepare_v2(db,
								 "SELECT group_concat(x, char(10)) FROM (SELECT identity || '|' || title || '|' || artist || '|'"
								 " || artist_key || '|' || coalesce(artist_id, 'null') || '|' || year || '|' || tracks || '|'"
								 " || duration_ms || '|' || format || '|' || (added = (SELECT max(added) FROM tracks"
								 " WHERE album_id = a.id)) x FROM albums a WHERE tracks > 0 ORDER BY identity)",
								 -1, &s, NULL) == SQLITE_OK &&
			  sqlite3_step(s) == SQLITE_ROW);
		const char *text = (const char *)sqlite3_column_text(s, 0);
		dump[batch] = strdup(text ? text : "");
		sqlite3_finalize(s);
		sqlite3_close(db);
		env_free(&e);
	}
	CHECK(strlen(dump[0]) > 5000 && strcmp(dump[0], dump[1]) == 0);
	free(dump[0]);
	free(dump[1]);
}

static void test_library_history_cap(void) {
	env_t e;
	env_init(&e);
	library_t *l = env_open(&e);
	library_writer_t *w = library_writer_open(l);
	CHECK(w != NULL);
	enum { N = 250 };
	CHECK(library_writer_begin(w));
	for (int i = 0; i < N; i++) {
		char rel[32], title[32], album[32];
		snprintf(rel, sizeof rel, "d%03d/01.flac", i);
		snprintf(title, sizeof title, "T%03d", i);
		snprintf(album, sizeof album, "A%03d", i);
		media_tags_t t = tags(title, "Artist", "", album);
		put(w, rel, &t, 1);
	}
	CHECK(library_writer_commit(w));
	userdata_t *ud = open_user(&e, l);
	for (int i = 0; i < N; i++) {
		char rel[32];
		snprintf(rel, sizeof rel, "d%03d/01.flac", i);
		CHECK(userdata_played(ud, rel, 100 + i, NULL));
	}
	static lib_track_t tr[300];
	static lib_album_t al[300];
	CHECK(library_history_count(l, 0, 1000) == LIB_HIST_MAX && library_history_count(l, 1, 1000) == LIB_HIST_MAX);
	CHECK(library_history_tracks(l, LIB_HIST_RECENT, 0, 300, tr, NULL) == LIB_HIST_MAX);
	CHECK(strcmp(tr[0].title, "T249") == 0 && strcmp(tr[199].title, "T050") == 0);
	CHECK(library_history_tracks(l, LIB_HIST_RECENT, 190, 300, tr, NULL) == 10);
	CHECK(library_history_tracks(l, LIB_HIST_MOST, 200, 10, tr, NULL) == 0);
	CHECK(library_history_albums(l, LIB_HIST_RECENT, 0, 300, al) == LIB_HIST_MAX);
	CHECK(library_history_albums(l, LIB_HIST_MOST, 150, 300, al) == 50);
	CHECK(library_lately_albums(l, 1000 + LIB_HIST_LATELY_S, 0, 300, al) == LIB_HIST_MAX);
	CHECK(strcmp(al[0].title, "A000") == 0);
	CHECK(library_history_count(l, 2, 1000 + LIB_HIST_LATELY_S) == LIB_HIST_MAX);
	userdata_close(ud);
	library_writer_close(w);
	library_close(l);
	env_free(&e);
}

static void test_userdata_favourite_hidden_then_back(void) {
	env_t e;
	env_init(&e);
	library_writer_t *w;
	library_t *l = sort_fixture(&e, &w);
	userdata_t *ud = open_user(&e, l);
	CHECK(userdata_set_favourite(ud, "a/01.flac", true, 10));
	CHECK(fav_count(l) == 1);
	/* The file goes: a scan that sees only the others removes its row. */
	CHECK(library_writer_begin(w));
	uint32_t scan = library_writer_new_scan_id(w);
	CHECK(library_writer_check(w, "b/01.flac", 1, 100, scan) == 1);
	CHECK(library_writer_remove_unseen(w, scan, NULL));
	CHECK(library_writer_commit(w));
	CHECK(fav_count(l) == 0);
	char **rels = NULL;
	size_t n = userdata_favourites(ud, &rels);
	CHECK(n == 1 && strcmp(rels[0], "a/01.flac") == 0);
	userdata_free_list(rels, n);
	/* And back: listed again. */
	media_tags_t t = tags("Song", "Artist A", "", "One");
	CHECK(library_writer_begin(w));
	put(w, "a/01.flac", &t, library_writer_new_scan_id(w));
	CHECK(library_writer_commit(w));
	CHECK(fav_count(l) == 1);
	userdata_close(ud);
	library_writer_close(w);
	library_close(l);
	env_free(&e);
}

/* A version-3 database (step 3b-i's: today's schema without the playlists
 * table, gain columns and meta) is migrated to 7 keeping every row. */
static void test_library_migrates_v3_to_v5(void) {
	env_t e;
	env_init(&e);
	make_one_track(&e);
	library_t *l = env_open(&e);
	library_writer_t *w = l ? library_writer_open(l) : NULL;
	CHECK(w != NULL);
	if (w) {
		media_tags_t t = tags("Two", "B", "", "Other");
		put(w, "B/2.flac", &t, 1);
		library_writer_close(w);
	}
	library_close(l);
	int64_t added = db_int(e.db, "SELECT added FROM tracks WHERE path = 'A/1.flac'");
	sqlite3 *db = NULL;
	CHECK(sqlite3_open(e.db, &db) == SQLITE_OK);
	CHECK(sqlite3_exec(
			  db,
			  UNDO_12 UNDO_11 UNDO_9 "DROP TABLE meta; DROP INDEX playlists_name_key; DROP TABLE playlists;"
			  " ALTER TABLE tracks DROP COLUMN rg_track_gain; ALTER TABLE tracks DROP COLUMN rg_track_peak;"
			  " ALTER TABLE tracks DROP COLUMN rg_album_gain; ALTER TABLE tracks DROP COLUMN rg_album_peak;"
			  " UPDATE albums SET cover_src = '0123456789abcdef', cover_state = 1, color = 4660"
			  " WHERE title = 'Album';"
			  " PRAGMA user_version = 3",
			  NULL, NULL, NULL) == SQLITE_OK);
	sqlite3_close(db);
	CHECK(db_int(e.db, "SELECT count(*) FROM sqlite_schema WHERE name = 'playlists'") == 0);

	l = env_open(&e);
	if (l) {
		CHECK(library_track_count(l, NULL) == 2);
		CHECK(library_album_count(l, NULL) == 2);
		CHECK(library_artist_count(l, NULL) == 2);
		CHECK(library_playlist_count(l) == 0);
		lib_album_t al[2];
		CHECK(library_albums(l, NULL, 0, 2, al) == 2 && strcmp(al[0].title, "Album") == 0 &&
			  strcmp(al[0].cover, "0123456789abcdef") == 0 && al[0].color == 4660);
		library_close(l);
	}
	CHECK(db_int(e.db, "PRAGMA user_version") == 12);
	CHECK(db_int(e.db, "SELECT added FROM tracks WHERE path = 'A/1.flac'") == added);
	CHECK(db_int(e.db, "SELECT count(*) FROM playlists") == 0);
	CHECK(db_int(e.db, "SELECT count(*) FROM pragma_table_info('playlists') WHERE name IN"
					   " ('id', 'path', 'name', 'name_key', 'mtime', 'size', 'seen', 'covers')") == 8);
	CHECK(db_int(e.db, "SELECT count(*) FROM sqlite_schema WHERE type = 'index' AND name = 'playlists_name_key' AND"
					   " sql LIKE '%playlists(name_key, path)'") == 1);
	env_free(&e);
}

/* The artists in key order, their names joined by ",". */
static void artist_order(library_t *l, char *out, size_t cap) {
	lib_artist_t a[8];
	size_t n = library_artists(l, NULL, 0, 8, a), len = 0;
	out[0] = '\0';
	for (size_t i = 0; i < n && len < cap; i++)
		len += (size_t)snprintf(out + len, cap - len, "%s%s", i ? "," : "", a[i].name);
}

/* Every artist's, album's and playlist's id, by name, joined by ",". */
static void ids_of(const env_t *e, char *out, size_t cap) {
	sqlite3 *db = NULL;
	sqlite3_stmt *s = NULL;
	out[0] = '\0';
	if (sqlite3_open_v2(e->db, &db, SQLITE_OPEN_READONLY, NULL) == SQLITE_OK &&
		sqlite3_prepare_v2(db,
						   "SELECT group_concat(n, ',') FROM (SELECT name || '=' || id n FROM artists UNION ALL"
						   " SELECT title || '=' || id FROM albums UNION ALL SELECT name || '=' || id FROM playlists"
						   " ORDER BY 1)",
						   -1, &s, NULL) == SQLITE_OK &&
		sqlite3_step(s) == SQLITE_ROW && sqlite3_column_text(s, 0))
		snprintf(out, cap, "%s", (const char *)sqlite3_column_text(s, 0));
	sqlite3_finalize(s);
	sqlite3_close(db);
}

/* Turning the articles rule off re-keys what the writer wrote with it on:
 * the order changes, the ids do not. */
static void test_library_rekey_articles(void) {
	env_t e;
	env_init(&e);
	library_t *l = env_open(&e);
	library_writer_t *w = l ? library_writer_open(l) : NULL;
	CHECK(w != NULL);
	if (!w) {
		library_close(l);
		env_free(&e);
		return;
	}
	media_tags_t t = tags("Come Together", "The Beatles", "", "Abbey Road");
	put(w, "B/1.flac", &t, 1);
	t = tags("Air", "Bach", "", "Suites");
	put(w, "C/1.flac", &t, 1);
	t = tags("The Thin Ice", "Pink Floyd", "", "The Wall");
	put(w, "P/1.flac", &t, 1);
	CHECK(library_writer_put_playlist(w, "The Best.m3u", 1, 10, 1));
	bool changed = true;
	CHECK(library_writer_rekey(w, &changed) && !changed); /* the rule is the one the keys have */
	library_writer_close(w);
	char order[128], ids[256], ids_after[256];
	artist_order(l, order, sizeof order);
	CHECK(strcmp(order, "Bach,The Beatles,Pink Floyd") == 0);
	ids_of(&e, ids, sizeof ids);
	CHECK(strstr(ids, "The Wall=") != NULL && strstr(ids, "The Best=") != NULL);

	lib_set_strip_articles(false);
	w = library_writer_open(l);
	CHECK(w != NULL);
	if (w) {
		changed = false;
		CHECK(library_writer_rekey(w, &changed) && changed);
		artist_order(l, order, sizeof order);
		CHECK(strcmp(order, "Bach,Pink Floyd,The Beatles") == 0);
		CHECK(db_int(e.db, "SELECT title_key LIKE 'the%' FROM albums WHERE title = 'The Wall'") == 1);
		CHECK(db_int(e.db, "SELECT artist_key LIKE 'the%' FROM albums WHERE title = 'Abbey Road'") == 1);
		CHECK(db_int(e.db, "SELECT title_key LIKE 'the%' FROM tracks WHERE title = 'The Thin Ice'") == 1);
		CHECK(db_int(e.db, "SELECT name_key LIKE 'the%' FROM playlists WHERE name = 'The Best'") == 1);
		CHECK(db_int(e.db, "SELECT value FROM meta WHERE name = 'strip_articles'") == 0);
		ids_of(&e, ids_after, sizeof ids_after);
		CHECK(strcmp(ids, ids_after) == 0);
		changed = true;
		CHECK(library_writer_rekey(w, &changed) && !changed);
		library_writer_close(w);
	}
	lib_set_strip_articles(true);
	library_close(l);
	env_free(&e);
}

/* The re-key goes by what the database says its keys are, not by what the
 * pref was when it last ran: a database that says "kept" with the rule on
 * is re-keyed back. */
static void test_library_rekey_meta_driven(void) {
	env_t e;
	env_init(&e);
	library_t *l = env_open(&e);
	library_writer_t *w = l ? library_writer_open(l) : NULL;
	CHECK(w != NULL);
	if (w) {
		media_tags_t t = tags("Come Together", "The Beatles", "", "Abbey Road");
		put(w, "B/1.flac", &t, 1);
		library_writer_close(w);
	}
	sqlite3 *db = NULL;
	CHECK(sqlite3_open(e.db, &db) == SQLITE_OK);
	CHECK(sqlite3_exec(db,
					   "UPDATE meta SET value = 0 WHERE name = 'strip_articles';"
					   " UPDATE artists SET name_key = 'the beatles'",
					   NULL, NULL, NULL) == SQLITE_OK);
	sqlite3_close(db);
	w = l ? library_writer_open(l) : NULL;
	CHECK(w != NULL);
	if (w) {
		bool changed = false;
		CHECK(library_writer_rekey(w, &changed) && changed);
		library_writer_close(w);
	}
	CHECK(db_int(e.db, "SELECT value FROM meta WHERE name = 'strip_articles'") == 1);
	CHECK(db_int(e.db, "SELECT name_key = 'beatles' FROM artists WHERE name = 'The Beatles'") == 1);
	library_close(l);
	env_free(&e);
}

/* A version-8 database (no stored genres) is migrated, its rows kept; the next refresh fills the list. */
static void test_library_migrate_9(void) {
	env_t e;
	env_init(&e);
	library_writer_t *w;
	library_t *l = sort_fixture(&e, &w);
	library_writer_close(w);
	library_close(l);
	sqlite3 *db = NULL;
	CHECK(sqlite3_open(e.db, &db) == SQLITE_OK);
	CHECK(sqlite3_exec(db, UNDO_12 UNDO_11 UNDO_9 " PRAGMA user_version = 8", NULL, NULL, NULL) == SQLITE_OK);
	sqlite3_close(db);
	int64_t tracks = db_int(e.db, "SELECT count(*) FROM tracks");
	l = env_open(&e);
	CHECK(db_int(e.db, "PRAGMA user_version") == 12);
	CHECK(db_int(e.db, "SELECT count(*) FROM tracks") == tracks);
	CHECK(library_genre_count(l) == 0);
	w = library_writer_open(l);
	CHECK(w && library_writer_refresh_summary(w));
	CHECK(library_genre_count(l) == 2);
	/* Nothing changed since: no second pass over the tracks. */
	CHECK(db_int(e.db, "SELECT value FROM meta WHERE name = 'summary_stale'") == 0);
	library_writer_close(w);
	library_close(l);
	env_free(&e);
}

/* A version-10 database (no stored artist counts) is migrated, its rows kept and the summary marked stale; the next
 * refresh fills the counts, and a change of only a track's artist marks it stale. */
static void test_library_migrates_v10(void) {
	env_t e;
	env_init(&e);
	library_writer_t *w;
	library_t *l = sort_fixture(&e, &w);
	library_writer_close(w);
	library_close(l);
	sqlite3 *db = NULL;
	CHECK(sqlite3_open(e.db, &db) == SQLITE_OK);
	CHECK(sqlite3_exec(db,
					   UNDO_12 UNDO_11 "DROP TRIGGER tracks_summary_update;" SUMMARY_UPDATE_10
					   " UPDATE meta SET value = 0 WHERE name = 'summary_stale'; PRAGMA user_version = 10",
					   NULL, NULL, NULL) == SQLITE_OK);
	sqlite3_close(db);
	int64_t tracks = db_int(e.db, "SELECT count(*) FROM tracks");
	int64_t id = db_int(e.db, "SELECT id FROM tracks WHERE path = 'b/01.flac'");
	l = env_open(&e);
	CHECK(db_int(e.db, "PRAGMA user_version") == 12);
	CHECK(db_int(e.db, "SELECT value FROM meta WHERE name = 'summary_stale'") == 1);
	CHECK(db_int(e.db, "SELECT count(*) FROM sqlite_schema WHERE name IN"
					   " ('artists_tracks', 'artists_albums', 'tracks_length', 'albums_length')") == 4);
	CHECK(db_int(e.db, "SELECT sql LIKE '%artist_id%' FROM sqlite_schema WHERE name = 'tracks_summary_update'") == 1);
	/* The row is kept. */
	CHECK(db_int(e.db, "SELECT count(*) FROM tracks") == tracks);
	CHECK(db_int(e.db, "SELECT id FROM tracks WHERE path = 'b/01.flac'") == id);
	CHECK(db_int(e.db, "SELECT tracks + albums FROM artists WHERE name = 'The Beatles'") == 0);
	w = l ? library_writer_open(l) : NULL;
	CHECK(w && library_writer_refresh_summary(w));
	CHECK(db_int(e.db, "SELECT tracks FROM artists WHERE name = 'The Beatles'") == 2);
	CHECK(db_int(e.db, "SELECT albums FROM artists WHERE name = 'The Beatles'") == 1);
	library_writer_close(w);
	library_close(l);
	env_free(&e);
}

/* Each artist's stored tracks and albums: its tracks that are not books, made again by a refresh when a track changed. */
static void test_library_artist_counts_stored(void) {
	env_t e;
	env_init(&e);
	library_t *l = env_open(&e);
	library_writer_t *w = l ? library_writer_open(l) : NULL;
	CHECK(w != NULL);
	if (!w) {
		library_close(l);
		env_free(&e);
		return;
	}
	static const char *const rows[][2] = {
		{"Art/One/01.flac", "One"}, {"Art/One/02.flac", "One"}, {"Art/One/03.flac", "One"}, {"Art/Two/01.flac", "Two"}};
	CHECK(library_writer_begin(w));
	for (size_t i = 0; i < 4; i++) {
		media_tags_t t = tags(rows[i][0], "Art", "", rows[i][1]);
		put(w, rows[i][0], &t, 1);
	}
	CHECK(library_writer_commit(w));
	CHECK(library_writer_refresh_summary(w));
	CHECK(db_int(e.db, "SELECT tracks FROM artists WHERE name = 'Art'") == 4);
	CHECK(db_int(e.db, "SELECT albums FROM artists WHERE name = 'Art'") == 2);

	/* A book track by Art adds neither; refresh again and the values hold. */
	media_tags_t t = tags("Chapter", "Art", "", "Told");
	put(w, "Audiobooks/Told/01.m4a", &t, 1);
	lib_counts_t c;
	library_counts(l, &c);
	CHECK(c.books == 1);
	CHECK(library_writer_refresh_summary(w));
	CHECK(library_writer_refresh_summary(w));
	CHECK(db_int(e.db, "SELECT tracks FROM artists WHERE name = 'Art'") == 4);
	CHECK(db_int(e.db, "SELECT albums FROM artists WHERE name = 'Art'") == 2);

	/* One of Art's tracks retagged to another artist. */
	t = tags(rows[2][0], "Other", "", "One");
	put(w, rows[2][0], &t, 1);
	CHECK(library_writer_refresh_summary(w));
	CHECK(db_int(e.db, "SELECT tracks FROM artists WHERE name = 'Art'") == 3);
	CHECK(db_int(e.db, "SELECT albums FROM artists WHERE name = 'Art'") == 2);
	CHECK(db_int(e.db, "SELECT tracks FROM artists WHERE name = 'Other'") == 1);
	CHECK(db_int(e.db, "SELECT albums FROM artists WHERE name = 'Other'") == 1);

	/* A track removed: the counts fall. */
	for (size_t i = 0; i < 3; i++) CHECK(library_writer_check(w, rows[i][0], 1, 100, 2) == 1);
	CHECK(library_writer_check(w, "Audiobooks/Told/01.m4a", 1, 100, 2) == 1);
	size_t removed = 0;
	CHECK(library_writer_remove_unseen(w, 2, &removed) && removed == 1);
	CHECK(library_writer_refresh_summary(w));
	CHECK(db_int(e.db, "SELECT tracks FROM artists WHERE name = 'Art'") == 2);
	CHECK(db_int(e.db, "SELECT albums FROM artists WHERE name = 'Art'") == 1);

	/* A change of only a track's artist marks the summary stale. */
	sqlite3 *db = NULL;
	CHECK(sqlite3_open(e.db, &db) == SQLITE_OK);
	CHECK(sqlite3_exec(db, "UPDATE tracks SET artist_id = (SELECT id FROM artists WHERE name = 'Other')"
						   " WHERE path = 'Art/One/01.flac'",
					   NULL, NULL, NULL) == SQLITE_OK);
	sqlite3_close(db);
	CHECK(db_int(e.db, "SELECT value FROM meta WHERE name = 'summary_stale'") == 1);
	CHECK(library_writer_refresh_summary(w));
	CHECK(db_int(e.db, "SELECT tracks FROM artists WHERE name = 'Art'") == 1);
	CHECK(db_int(e.db, "SELECT tracks FROM artists WHERE name = 'Other'") == 2);

	library_writer_close(w);
	library_close(l);
	env_free(&e);
}

/* The artist query: counts and A-Z under the sorts and the filters. */
static void test_library_artist_query(void) {
	env_t e;
	env_init(&e);
	library_t *l = env_open(&e);
	library_writer_t *w = l ? library_writer_open(l) : NULL;
	CHECK(w != NULL);
	if (!w) {
		library_close(l);
		env_free(&e);
		return;
	}
	static const struct {
		const char *rel, *artist, *album, *genre;
	} rows[] = {
		{"b/01.flac", "The Beatles", "Abbey Road", "Rock"}, {"b/02.flac", "The Beatles", "Abbey Road", "Rock"},
		{"b/03.flac", "The Beatles", "Let It Be", "Rock"},	{"a/01.flac", "Artist A", "One", "Rock"},
		{"c/01.flac", "Singer C", "Hits", "Pop"},			{"c/02.flac", "Singer D", "Hits", "Pop"},
		{"z/01.flac", "Zed", "Zed", "Pop"},					{"z/02.flac", "Zed", "Zed", "Pop"},
		{"Audiobooks/s/01.m4a", "Narrator", "Spoken", "Rock"},
	};
	CHECK(library_writer_begin(w));
	for (size_t i = 0; i < sizeof rows / sizeof *rows; i++) {
		media_tags_t t = tags("T", rows[i].artist, "", rows[i].album);
		snprintf(t.title, sizeof t.title, "T%zu", i);
		snprintf(t.genre, sizeof t.genre, "%s", rows[i].genre);
		put(w, rows[i].rel, &t, 1);
	}
	CHECK(library_writer_commit(w));
	CHECK(library_writer_refresh_summary(w));

	lib_artist_t ar[8];
	lib_artist_query_t q = {.sort = LIB_ARTIST_SORT_TRACKS};
	CHECK(library_artist_count(l, &q) == 5 && library_artist_count(l, NULL) == 5);
	CHECK(library_artists(l, &q, 0, 8, ar) == 5);
	CHECK(strcmp(ar[0].name, "The Beatles") == 0 && strcmp(ar[1].name, "Zed") == 0 && strcmp(ar[2].name, "Artist A") == 0 &&
		  strcmp(ar[3].name, "Singer C") == 0 && strcmp(ar[4].name, "Singer D") == 0);
	CHECK(ar[0].tracks == 3 && ar[0].albums == 2); /* whole-library counts */
	q.sort = LIB_ARTIST_SORT_ALBUMS;
	CHECK(library_artists(l, &q, 0, 8, ar) == 5);
	CHECK(strcmp(ar[0].name, "The Beatles") == 0 && strcmp(ar[1].name, "Artist A") == 0 && strcmp(ar[2].name, "Singer C") == 0 &&
		  strcmp(ar[3].name, "Singer D") == 0 && strcmp(ar[4].name, "Zed") == 0);
	q.sort = LIB_ARTIST_SORT_NAME;
	CHECK(library_artists(l, &q, 0, 8, ar) == 5 && strcmp(ar[0].name, "Artist A") == 0 && strcmp(ar[1].name, "The Beatles") == 0);
	CHECK(library_artists(l, &q, 4, 8, ar) == 1 && strcmp(ar[0].name, "Zed") == 0);

	/* A genre: only artists with a music track of it. */
	q.genre_key = "pop";
	CHECK(library_artist_count(l, &q) == 3);
	CHECK(library_artists(l, &q, 0, 8, ar) == 3 && strcmp(ar[0].name, "Singer C") == 0 && strcmp(ar[2].name, "Zed") == 0);
	q.sort = LIB_ARTIST_SORT_TRACKS;
	CHECK(library_artists(l, &q, 0, 8, ar) == 3 && strcmp(ar[0].name, "Zed") == 0);
	CHECK(ar[0].tracks == 2);
	q.genre_key = "rock"; /* the book's Rock is not Narrator's */
	CHECK(library_artist_count(l, &q) == 2 && library_artists(l, &q, 0, 8, ar) == 2);
	q.genre_key = NULL;

	/* Favourites with no user.db: no rows. Run once before the attach. */
	q.favourites = true;
	q.sort = LIB_ARTIST_SORT_NAME;
	CHECK(library_artist_count(l, &q) == 0 && library_artists(l, &q, 0, 8, ar) == 0);
	q.sort = LIB_ARTIST_SORT_TRACKS;
	CHECK(library_artist_count(l, &q) == 0 && library_artists(l, &q, 0, 8, ar) == 0);
	q.sort = LIB_ARTIST_SORT_NAME;
	userdata_t *ud = open_user(&e, l);
	CHECK(library_artist_count(l, &q) == 0 && library_artists(l, &q, 0, 8, ar) == 0);
	/* A favourite track lists its artist; a favourite album, its tracks' artists; both, once. */
	CHECK(userdata_set_favourite(ud, "a/01.flac", true, 1));
	CHECK(userdata_set_favourite(ud, "gone/x.flac", true, 2));
	CHECK(library_artist_count(l, &q) == 1 && library_artists(l, &q, 0, 8, ar) == 1 && strcmp(ar[0].name, "Artist A") == 0);
	fav_album(l, ud, "Hits", 3);
	CHECK(library_artist_count(l, &q) == 3 && library_artists(l, &q, 0, 8, ar) == 3);
	CHECK(strcmp(ar[0].name, "Artist A") == 0 && strcmp(ar[1].name, "Singer C") == 0 && strcmp(ar[2].name, "Singer D") == 0);
	CHECK(userdata_set_favourite(ud, "c/01.flac", true, 4));
	CHECK(library_artist_count(l, &q) == 3);
	CHECK(userdata_set_favourite(ud, "Audiobooks/s/01.m4a", true, 5));
	CHECK(library_artist_count(l, &q) == 3);
	q.sort = LIB_ARTIST_SORT_TRACKS;
	CHECK(library_artists(l, &q, 0, 8, ar) == 3);
	CHECK(strcmp(ar[0].name, "Artist A") == 0 && strcmp(ar[1].name, "Singer C") == 0 && strcmp(ar[2].name, "Singer D") == 0);
	CHECK(ar[0].tracks == 1 && ar[1].tracks == 1 && ar[2].tracks == 1);
	q.sort = LIB_ARTIST_SORT_ALBUMS;
	CHECK(library_artists(l, &q, 0, 8, ar) == 3 && strcmp(ar[0].name, "Artist A") == 0 && strcmp(ar[2].name, "Singer D") == 0);
	q.sort = LIB_ARTIST_SORT_NAME;
	q.genre_key = "pop";
	CHECK(library_artist_count(l, &q) == 2);
	q.genre_key = NULL;

	/* The A-Z strip: NAME only, within the filter. */
	CHECK(library_artist_offset(l, &q, 's') == 1 && library_artist_offset(l, &q, '#') == 0);
	q.favourites = false;
	CHECK(library_artist_offset(l, NULL, 'b') == 1); /* "The Beatles" is under b */
	CHECK(library_artist_offset(l, &q, 'b') == 1 && library_artist_offset(l, &q, 'z') == 4);
	q.sort = LIB_ARTIST_SORT_TRACKS;
	CHECK(library_artist_offset(l, &q, 'b') == 0);
	q.sort = LIB_ARTIST_SORT_ALBUMS;
	CHECK(library_artist_offset(l, &q, 'b') == 0);

	/* An artist put after the refresh is listed, with live counts. */
	media_tags_t t = tags("New", "Newbie", "", "Fresh");
	put(w, "n/01.flac", &t, 1);
	q.sort = LIB_ARTIST_SORT_TRACKS;
	size_t n = library_artists(l, &q, 0, 8, ar), seen = 0;
	CHECK(n == 6);
	for (size_t i = 0; i < n; i++)
		if (strcmp(ar[i].name, "Newbie") == 0)
			seen += ar[i].tracks == 1 && ar[i].albums == 1;
	CHECK(seen == 1);
	CHECK(library_artist_count(l, &q) == 6);

	/* The plan: the order reads its index and sorts nothing (the row's count(DISTINCT) subquery has its own temp b-tree). */
	char plan[1024];
	CHECK(library_artist_plan(l, &q, plan, sizeof plan) > 0);
	CHECK(strstr(plan, "artists_tracks") != NULL && strstr(plan, "TEMP B-TREE FOR ORDER BY") == NULL);
	q.sort = LIB_ARTIST_SORT_ALBUMS;
	CHECK(library_artist_plan(l, &q, plan, sizeof plan) > 0);
	CHECK(strstr(plan, "artists_albums") != NULL && strstr(plan, "TEMP B-TREE FOR ORDER BY") == NULL);

	userdata_close(ud);
	library_writer_close(w);
	library_close(l);
	env_free(&e);
}

/* A version-7 database (no playlists.covers) is migrated to 8, its rows kept. */
static void test_library_migrate_8(void) {
	env_t e;
	env_init(&e);
	make_one_track(&e);
	int64_t id = db_int(e.db, "SELECT id FROM tracks WHERE path = 'A/1.flac'");
	sqlite3 *db = NULL;
	CHECK(sqlite3_open(e.db, &db) == SQLITE_OK);
	CHECK(sqlite3_exec(db, UNDO_12 UNDO_11 UNDO_9 "ALTER TABLE playlists DROP COLUMN covers; PRAGMA user_version = 7", NULL, NULL, NULL) ==
		  SQLITE_OK);
	sqlite3_close(db);
	CHECK(tracks_after_open(&e) == 1);
	CHECK(db_int(e.db, "PRAGMA user_version") == 12);
	CHECK(db_int(e.db, "SELECT count(*) FROM pragma_table_info('playlists') WHERE name = 'covers'") == 1);
	CHECK(db_int(e.db, "SELECT id FROM tracks WHERE path = 'A/1.flac'") == id);
	env_free(&e);
}

/* A version-5 database (step 6a's: today's schema without meta) is migrated
 * to 7, its keys taken as made with articles stripped (the only rule there was). */
static void test_library_migrate_6(void) {
	env_t e;
	env_init(&e);
	make_one_track(&e);
	int64_t id = db_int(e.db, "SELECT id FROM tracks WHERE path = 'A/1.flac'");
	sqlite3 *db = NULL;
	CHECK(sqlite3_open(e.db, &db) == SQLITE_OK);
	CHECK(sqlite3_exec(db, UNDO_12 UNDO_11 UNDO_9 "DROP TABLE meta; ALTER TABLE playlists DROP COLUMN covers; PRAGMA user_version = 5", NULL, NULL, NULL) == SQLITE_OK);
	sqlite3_close(db);
	CHECK(tracks_after_open(&e) == 1);
	CHECK(db_int(e.db, "PRAGMA user_version") == 12);
	CHECK(db_int(e.db, "SELECT value FROM meta WHERE name = 'strip_articles'") == 1);
	CHECK(db_int(e.db, "SELECT id FROM tracks WHERE path = 'A/1.flac'") == id);
	env_free(&e);
}

/* Playlists' sorts: Name; Recently played from user.playlist_plays (never played after, by name; a rename keeps the
 * place; Clear history empties it; as Name before user.db is attached); Recently changed by mtime. */
static void test_library_playlists_sorted(void) {
	env_t e;
	env_init(&e);
	library_t *l = env_open(&e);
	library_writer_t *w = l ? library_writer_open(l) : NULL;
	CHECK(w != NULL);
	if (!w) {
		library_close(l);
		env_free(&e);
		return;
	}
	uint32_t scan = library_writer_new_scan_id(w);
	CHECK(library_writer_put_playlist(w, "b.m3u", 30, 1, scan));
	CHECK(library_writer_put_playlist(w, "a.m3u", 10, 1, scan));
	CHECK(library_writer_put_playlist(w, "lists/c.m3u8", 20, 1, scan));
	CHECK(library_writer_put_playlist(w, "d.m3u", 5, 1, scan));
	lib_playlist_t p[5];
#define ORDER(sort, n0, n1, n2, n3)                                                                                    \
	CHECK(library_playlists_sorted(l, sort, 0, 5, p) == 4 && strcmp(p[0].name, n0) == 0 && strcmp(p[1].name, n1) == 0 && \
		  strcmp(p[2].name, n2) == 0 && strcmp(p[3].name, n3) == 0)
	ORDER(LIB_PL_SORT_NAME, "a", "b", "c", "d");
	ORDER(LIB_PL_SORT_CHANGED, "b", "c", "a", "d");
	ORDER(LIB_PL_SORT_PLAYED, "a", "b", "c", "d"); /* no user.db yet: by name */
	userdata_t *ud = open_user(&e, l);
	ORDER(LIB_PL_SORT_PLAYED, "a", "b", "c", "d"); /* nothing played */
	CHECK(userdata_playlist_played(ud, "lists/c.m3u8", 100));
	CHECK(userdata_playlist_played(ud, "d.m3u", 200));
	ORDER(LIB_PL_SORT_PLAYED, "d", "c", "a", "b");
	CHECK(userdata_playlist_played(ud, "lists/c.m3u8", 50)); /* the clock went back: still the newest */
	ORDER(LIB_PL_SORT_PLAYED, "c", "d", "a", "b");
	CHECK(library_playlists_sorted(l, LIB_PL_SORT_PLAYED, 1, 2, p) == 2 && strcmp(p[0].name, "d") == 0 &&
		  strcmp(p[1].name, "a") == 0);
	/* Renamed: lists/c.m3u8 is now e.m3u8, and keeps its place. */
	CHECK(userdata_playlist_moved(ud, "lists/c.m3u8", "lists/e.m3u8"));
	scan = library_writer_new_scan_id(w);
	CHECK(library_writer_put_playlist(w, "b.m3u", 30, 1, scan));
	CHECK(library_writer_put_playlist(w, "a.m3u", 10, 1, scan));
	CHECK(library_writer_put_playlist(w, "lists/e.m3u8", 20, 1, scan));
	CHECK(library_writer_put_playlist(w, "d.m3u", 5, 1, scan));
	CHECK(library_writer_remove_unseen(w, scan, NULL));
	ORDER(LIB_PL_SORT_PLAYED, "e", "d", "a", "b");
	CHECK(userdata_clear_plays(ud));
	ORDER(LIB_PL_SORT_PLAYED, "a", "b", "d", "e");
#undef ORDER
	library_writer_close(w);
	userdata_close(ud);
	library_close(l);
	env_free(&e);
}

static void test_library_playlists(void) {
	env_t e;
	env_init(&e);
	library_t *l = env_open(&e);
	library_writer_t *w = l ? library_writer_open(l) : NULL;
	CHECK(w != NULL);
	if (!w) {
		library_close(l);
		env_free(&e);
		return;
	}
	/* Playlists alone: the scan ids still move on. */
	uint32_t scan = library_writer_new_scan_id(w);
	CHECK(scan == 1);
	CHECK(library_writer_put_playlist(w, "Zed.m3u", 1, 10, scan));
	CHECK(library_writer_put_playlist(w, "lists/The Mix.M3U8", 1, 20, scan));
	CHECK(library_writer_put_playlist(w, "lists/abc.m3u8", 1, 30, scan));
	CHECK(library_writer_put_playlist(w, "lists/abc.m3u8", 2, 31, scan)); /* again: one row */
	CHECK(library_playlist_count(l) == 3);
	lib_playlist_t p[4];
	CHECK(library_playlists(l, 0, 4, p) == 3);
	/* By name key: articles dropped, case folded. */
	CHECK(strcmp(p[0].name, "abc") == 0 && strcmp(p[1].name, "The Mix") == 0 && strcmp(p[2].name, "Zed") == 0);
	char want[256];
	snprintf(want, sizeof want, "%s/lists/The Mix.M3U8", e.root);
	CHECK(strcmp(p[1].path, want) == 0);
	CHECK(library_playlists(l, 2, 4, p) == 1 && strcmp(p[0].name, "Zed") == 0);
	lib_playlist_t one;
	CHECK(library_playlist(l, p[0].id, &one) && strcmp(one.name, "Zed") == 0);
	CHECK(!library_playlist(l, 999, &one));
	CHECK(db_int(e.db, "SELECT mtime * 100 + size FROM playlists WHERE path = 'lists/abc.m3u8'") == 231);

	/* Scan 2 sees only Zed: the others go. */
	scan = library_writer_new_scan_id(w);
	CHECK(scan == 2);
	CHECK(library_writer_put_playlist(w, "Zed.m3u", 1, 10, scan));
	size_t removed = 9;
	CHECK(library_writer_remove_unseen(w, scan, &removed));
	CHECK(removed == 0); /* tracks */
	CHECK(library_playlist_count(l) == 1);

	/* A directory that could not be read keeps its playlists. */
	CHECK(library_writer_put_playlist(w, "lists/abc.m3u8", 1, 30, scan));
	scan = library_writer_new_scan_id(w);
	CHECK(library_writer_mark_seen_under(w, "lists", scan));
	CHECK(library_writer_remove_unseen(w, scan, NULL));
	CHECK(library_playlist_count(l) == 1 && library_playlists(l, 0, 4, p) == 1 && strcmp(p[0].name, "abc") == 0);
	scan = library_writer_new_scan_id(w);
	CHECK(library_writer_mark_seen_under(w, "", scan));
	CHECK(library_writer_remove_unseen(w, scan, NULL));
	CHECK(library_playlist_count(l) == 1);

	library_writer_close(w);
	library_close(l);
	env_free(&e);
}

/* Folders' Delete: what is gone at or under a path is forgotten, as a scan's removal would (an emptied album and
 * artist go, an album losing tracks is refreshed); a file still there stays, and so does a sibling whose name starts
 * the same. user.db drops the favourites of the forgotten tracks and albums. */
static void test_library_track_paths_under(void) {
	env_t e;
	env_init(&e);
	library_t *l = env_open(&e);
	library_writer_t *w = l ? library_writer_open(l) : NULL;
	CHECK(w != NULL);
	if (!w) {
		library_close(l);
		env_free(&e);
		return;
	}
	media_tags_t t = tags("t", "P", "", "X");
	const char *rels[] = {"A/b.flac", "A/a.flac", "A/z/2.flac", "A/z/1.flac", "A/c/9.flac", "AB/1.flac", "B/4.flac"};
	for (size_t i = 0; i < 7; i++) put(w, rels[i], &t, 1);
	library_writer_close(w);

	CHECK(library_track_count_under(l, "A") == 5 && library_track_count_under(l, "A/") == 5);
	CHECK(library_track_count_under(l, "A/z") == 2 && library_track_count_under(l, "") == 7);
	CHECK(library_track_count_under(l, "Q") == 0);
	char **p = NULL;
	size_t n = library_track_paths_under(l, "A", &p);
	const char *want[] = {"A/c/9.flac", "A/z/1.flac", "A/z/2.flac", "A/a.flac", "A/b.flac"}; /* folders first */
	CHECK(n == 5);
	for (size_t i = 0; i < n && i < 5; i++) {
		char abs[256];
		snprintf(abs, sizeof abs, "%s/%s", e.root, want[i]);
		CHECK(strcmp(p[i], abs) == 0);
	}
	library_free_paths(p, n);
	n = library_track_paths_under(l, "A/a.flac", &p); /* a file: just it */
	CHECK(n == 1 && strstr(p[0], "/A/a.flac") != NULL);
	library_free_paths(p, n);
	CHECK(library_track_paths_under(l, "Q", &p) == 0 && p == NULL);
	library_close(l);
	env_free(&e);
}

static void test_library_forget_prefix(void) {
	env_t e;
	env_init(&e);
	library_t *l = env_open(&e);
	library_writer_t *w = l ? library_writer_open(l) : NULL;
	CHECK(w != NULL);
	if (!w) {
		library_close(l);
		env_free(&e);
		return;
	}
	media_tags_t t = tags("1", "P", "", "X");
	put(w, "A/1.flac", &t, 1);
	t = tags("2", "P", "", "X");
	put(w, "A/2.flac", &t, 1); /* still on the card (its delete failed) */
	t = tags("3", "Q", "", "Y");
	put(w, "A/sub/3.flac", &t, 1);
	t = tags("1", "R", "", "Z");
	put(w, "AB/1.flac", &t, 1);
	t = tags("4", "P", "", "W");
	put(w, "B/4.flac", &t, 1);
	CHECK(library_writer_put_playlist(w, "A/list.m3u", 1, 10, 1));
	CHECK(library_writer_put_playlist(w, "AB/l.m3u", 1, 10, 1));
	char dir[160];
	snprintf(dir, sizeof dir, "%s/A", e.root);
	CHECK(fs_make_dirs(dir));
	snprintf(dir, sizeof dir, "%s/A/2.flac", e.root);
	FILE *f = fopen(dir, "w");
	CHECK(f != NULL);
	if (f) fclose(f);

	userdata_t *ud = open_user(&e, l);
	char y_id[512], x_id[512];
	CHECK(library_album_identity(l, album_id_of(l, "Y"), y_id, sizeof y_id));
	CHECK(library_album_identity(l, album_id_of(l, "X"), x_id, sizeof x_id));
	CHECK(userdata_set_favourite_album(ud, y_id, true, 1) && userdata_set_favourite_album(ud, x_id, true, 2));
	const char *favs[] = {"A/1.flac", "A/2.flac", "A/sub/3.flac", "AB/1.flac", "B/4.flac"};
	for (size_t i = 0; i < 5; i++) CHECK(userdata_set_favourite(ud, favs[i], true, (int64_t)i + 1));

	CHECK(!library_forget_prefix(l, "", NULL, NULL, NULL)); /* never the whole card */
	CHECK(!library_forget_prefix(l, "/", NULL, NULL, NULL));
	lib_counts_t c;
	library_counts(l, &c);
	CHECK(c.tracks == 5 && c.albums == 4 && c.artists == 3);

	/* A scan's batch holds the database: busy within some 100 ms (the UI thread's wait), nothing changed. */
	char **gone = NULL;
	size_t n_gone = 9;
	bool busy = false;
	CHECK(library_writer_begin(w));
	struct timespec t0, t1;
	clock_gettime(CLOCK_MONOTONIC, &t0);
	CHECK(!library_forget_prefix(l, "A/", &gone, &n_gone, &busy));
	clock_gettime(CLOCK_MONOTONIC, &t1);
	CHECK(busy && !gone && n_gone == 0);
	CHECK((t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000 < 1000);
	CHECK(library_writer_commit(w));
	library_counts(l, &c);
	CHECK(c.tracks == 5);
	CHECK(library_forget_prefix(l, "A/", &gone, &n_gone, &busy) && !busy);
	library_counts(l, &c);
	CHECK(c.tracks == 3 && c.albums == 3 && c.artists == 2); /* Y and Q went */
	CHECK(n_gone == 1 && gone && strcmp(gone[0], y_id) == 0);
	lib_album_t al;
	CHECK(library_album(l, album_id_of(l, "X"), &al) && al.tracks == 1);
	lib_track_t tr;
	char abs[256];
	snprintf(abs, sizeof abs, "%s/A/2.flac", e.root);
	CHECK(library_track_by_path(l, abs, &tr));
	snprintf(abs, sizeof abs, "%s/AB/1.flac", e.root);
	CHECK(library_track_by_path(l, abs, &tr));
	lib_playlist_t pl[4];
	CHECK(library_playlist_count(l) == 1 && library_playlists(l, 0, 4, pl) == 1 && strcmp(pl[0].name, "l") == 0);

	CHECK(userdata_forget_prefix(ud, e.root, "A", (const char *const *)gone, n_gone));
	library_free_paths(gone, n_gone);
	CHECK(!userdata_is_favourite(ud, "A/1.flac") && !userdata_is_favourite(ud, "A/sub/3.flac"));
	CHECK(userdata_is_favourite(ud, "A/2.flac") && userdata_is_favourite(ud, "AB/1.flac") &&
		  userdata_is_favourite(ud, "B/4.flac"));
	CHECK(!userdata_is_favourite_album(ud, y_id) && userdata_is_favourite_album(ud, x_id));

	/* A file: that path alone. Its album and artist empty and go. */
	CHECK(library_forget_prefix(l, "AB/1.flac", &gone, &n_gone, NULL));
	CHECK(n_gone == 1);
	library_free_paths(gone, n_gone);
	library_counts(l, &c);
	CHECK(c.tracks == 2 && c.albums == 2 && c.artists == 1 && library_playlist_count(l) == 1);
	CHECK(userdata_forget_prefix(ud, e.root, "AB/1.flac", NULL, 0));
	CHECK(!userdata_is_favourite(ud, "AB/1.flac") && userdata_is_favourite(ud, "B/4.flac"));
	/* Nothing under it: nothing changes. */
	CHECK(library_forget_prefix(l, "C", NULL, NULL, NULL));
	library_counts(l, &c);
	CHECK(c.tracks == 2);

	userdata_close(ud);
	library_writer_close(w);
	library_close(l);
	env_free(&e);
}

/* The count sql (formatted with one string) gives on the library's database. */
static int64_t db_count(const env_t *e, const char *fmt, const char *arg) {
	char sql[512];
	snprintf(sql, sizeof sql, fmt, arg);
	return db_int(e->db, sql);
}

/* A library with the tracks at rels (tags t each), its writer closed again; NULL when it cannot be made. */
static library_t *moved_fixture(env_t *e, const char *const *rels, size_t n, const media_tags_t *t) {
	env_init(e);
	library_t *l = env_open(e);
	library_writer_t *w = l ? library_writer_open(l) : NULL;
	CHECK(w != NULL);
	if (!w) {
		library_close(l);
		env_free(e);
		return NULL;
	}
	for (size_t i = 0; i < n; i++)
		put(w, rels[i], &t[i], 1);
	library_writer_close(w);
	return l;
}

static bool has_rel(library_t *l, const env_t *e, const char *rel) {
	char abs[300];
	snprintf(abs, sizeof abs, "%s/%s", e->root, rel);
	return has_path(l, abs);
}

/* A folder's tracks, at it and below, follow it; a sibling sharing its name's start does not. A scan holding the
 * database: busy, nothing changed. */
static void test_library_paths_moved_folder(void) {
	env_t e;
	const char *rels[] = {"A/1.flac", "A/sub/2.flac", "AB/3.flac"};
	media_tags_t t[] = {tags("1", "P", "P", "X"), tags("2", "P", "P", "X"), tags("3", "Q", "Q", "Y")};
	library_t *l = moved_fixture(&e, rels, 3, t);
	if (!l)
		return;
	char **old_ids = NULL, **new_ids = NULL;
	size_t n_ids = 9;
	bool busy = false;

	library_writer_t *w = library_writer_open(l);
	CHECK(w && library_writer_refresh_summary(w));
	CHECK(db_count(&e, "SELECT value FROM meta WHERE name = '%s'", "summary_stale") == 0);
	CHECK(w && library_writer_begin(w));
	CHECK(!library_paths_moved(l, "A", "B/A", &old_ids, &new_ids, &n_ids, &busy));
	CHECK(busy && !old_ids && !new_ids && n_ids == 0);
	CHECK(library_writer_commit(w));
	library_writer_close(w);
	CHECK(has_rel(l, &e, "A/1.flac"));

	CHECK(library_paths_moved(l, "A", "B/A", &old_ids, &new_ids, &n_ids, &busy) && !busy);
	CHECK(n_ids == 0); /* an album artist's album: its identity has no folder */
	library_free_paths(old_ids, n_ids);
	library_free_paths(new_ids, n_ids);
	CHECK(db_count(&e, "SELECT count(*) FROM tracks WHERE path = '%s' AND folder = 'B/A'", "B/A/1.flac") == 1);
	CHECK(db_count(&e, "SELECT count(*) FROM tracks WHERE path = '%s' AND folder = 'B/A/sub'", "B/A/sub/2.flac") == 1);
	CHECK(db_count(&e, "SELECT count(*) FROM tracks WHERE path = '%s' AND folder = 'AB'", "AB/3.flac") == 1);
	CHECK(db_count(&e, "SELECT count(*) FROM tracks WHERE path LIKE '%s'", "A/%") == 0);
	CHECK(has_rel(l, &e, "B/A/1.flac") && !has_rel(l, &e, "A/1.flac"));
	CHECK(has_rel(l, &e, "B/A/sub/2.flac") && !has_rel(l, &e, "A/sub/2.flac"));
	CHECK(db_count(&e, "SELECT value FROM meta WHERE name = '%s'", "summary_stale") == 1);
	/* Nothing there: nothing changes, and it is no error. */
	CHECK(library_paths_moved(l, "Q", "R", NULL, NULL, NULL, NULL));
	CHECK(!library_paths_moved(l, "", "R", NULL, NULL, NULL, NULL));
	CHECK(!library_paths_moved(l, "B", "", NULL, NULL, NULL, NULL));
	library_close(l);
	env_free(&e);
}

/* "AB" and "A b" sort either side of "A/": neither moves with "A", nor do their playlists or marks. */
static void test_library_paths_moved_sibling_prefix(void) {
	env_t e;
	const char *rels[] = {"A/1.flac", "AB/2.flac", "A b/3.flac", "A0/4.flac"};
	media_tags_t t[] = {tags("1", "P", "P", "X"), tags("2", "Q", "Q", "Y"), tags("3", "R", "R", "Z"),
						tags("4", "S", "S", "W")};
	library_t *l = moved_fixture(&e, rels, 4, t);
	if (!l)
		return;
	library_writer_t *w = library_writer_open(l);
	CHECK(w && library_writer_put_playlist(w, "A/p.m3u", 1, 10, 1) && library_writer_put_playlist(w, "AB/q.m3u", 1, 10, 1));
	CHECK(library_writer_refresh_summary(w));
	library_writer_close(w);
	CHECK(library_paths_moved(l, "A", "C", NULL, NULL, NULL, NULL));
	CHECK(db_count(&e, "SELECT count(*) FROM tracks WHERE path = '%s' AND folder = 'C'", "C/1.flac") == 1);
	CHECK(db_count(&e, "SELECT count(*) FROM tracks WHERE path = '%s' AND folder = 'AB'", "AB/2.flac") == 1);
	CHECK(db_count(&e, "SELECT count(*) FROM tracks WHERE path = '%s' AND folder = 'A b'", "A b/3.flac") == 1);
	CHECK(db_count(&e, "SELECT count(*) FROM tracks WHERE path = '%s' AND folder = 'A0'", "A0/4.flac") == 1);
	CHECK(db_count(&e, "SELECT count(*) FROM tracks WHERE path LIKE '%s'", "C/%") == 1);
	CHECK(db_count(&e, "SELECT count(*) FROM playlists WHERE path = '%s'", "C/p.m3u") == 1);
	CHECK(db_count(&e, "SELECT count(*) FROM playlists WHERE path = '%s'", "AB/q.m3u") == 1);
	CHECK(db_count(&e, "SELECT count(*) FROM track_marks WHERE path LIKE '%s'", "C/%") == 1); /* "1" is the first */
	CHECK(db_count(&e, "SELECT count(*) FROM track_marks WHERE path LIKE '%s'", "A/%") == 0);
	library_close(l);
	env_free(&e);
}

/* An untagged folder's album is keyed by its folder: it follows it, by the same id, titled with the new name, and
 * the identities are given (for user.db). Another album with the new identity is a leftover: it goes, its tracks
 * into this one. */
static void test_library_paths_moved_folder_album(void) {
	env_t e;
	const char *rels[] = {"A/1.flac", "A/2.flac", "D/x/3.flac", "E/4.flac"};
	media_tags_t t[] = {tags("1", "", "", ""), tags("2", "", "", ""), tags("3", "", "", ""), tags("4", "", "", "")};
	library_t *l = moved_fixture(&e, rels, 4, t);
	if (!l)
		return;
	int64_t id = album_id_of(l, "A");
	char ident[512];
	CHECK(library_album_identity(l, id, ident, sizeof ident) && strcmp(ident, "f\x1f\x1f" "A") == 0);
	char **old_ids = NULL, **new_ids = NULL;
	size_t n_ids = 0;
	CHECK(library_paths_moved(l, "A", "C", &old_ids, &new_ids, &n_ids, NULL));
	CHECK(n_ids == 1 && old_ids && new_ids);
	if (n_ids == 1) {
		CHECK(strcmp(old_ids[0], "f\x1f\x1f" "A") == 0);
		CHECK(strcmp(new_ids[0], "f\x1f\x1f" "C") == 0);
	}
	library_free_paths(old_ids, n_ids);
	library_free_paths(new_ids, n_ids);
	CHECK(library_album_identity(l, id, ident, sizeof ident) && strcmp(ident, "f\x1f\x1f" "C") == 0);
	CHECK(album_id_of(l, "C") == id);
	lib_album_t al;
	CHECK(library_album(l, id, &al) && al.tracks == 2);

	/* A folder holding another: each album follows, by the folder under the new name. */
	CHECK(library_paths_moved(l, "D", "F", &old_ids, &new_ids, &n_ids, NULL));
	CHECK(n_ids == 1 && strcmp(old_ids[0], "f\x1f\x1f" "D/x") == 0 &&
		  strcmp(new_ids[0], "f\x1f\x1f" "F/x") == 0);
	library_free_paths(old_ids, n_ids);
	library_free_paths(new_ids, n_ids);

	/* A file moved alone into another folder album's folder, that album's tracks still there: the file joins it,
	 * which keeps its id, title and identity; the file's own album goes, and no pair is given. The file is re-read
	 * at the next scan. */
	int64_t e_id = album_id_of(l, "E");
	CHECK(library_paths_moved(l, "E/4.flac", "C/4.flac", &old_ids, &new_ids, &n_ids, NULL));
	CHECK(n_ids == 0 && !old_ids && !new_ids);
	CHECK(library_album_identity(l, id, ident, sizeof ident) && strcmp(ident, "f\x1f\x1f" "C") == 0);
	CHECK(!library_album(l, e_id, &al));
	CHECK(library_album(l, id, &al) && al.tracks == 3 && strcmp(al.title, "C") == 0);
	lib_counts_t c;
	library_counts(l, &c);
	CHECK(c.albums == 2 && c.tracks == 4);
	CHECK(db_count(&e, "SELECT mtime FROM tracks WHERE path = '%s'", "C/4.flac") == -1);
	CHECK(db_count(&e, "SELECT mtime FROM tracks WHERE path = '%s'", "C/2.flac") == 1);

	/* An album with the new identity and no tracks is a leftover: it goes, and the moved album takes the identity,
	 * keeping its id, with the pair given. */
	int64_t x_id = album_id_of(l, "x");
	sqlite3 *db = NULL;
	CHECK(sqlite3_open(e.db, &db) == SQLITE_OK &&
		  sqlite3_exec(db, "INSERT INTO albums(identity, title, title_key) VALUES('f\x1f\x1f" "K', 'K', 'k')", NULL,
					   NULL, NULL) == SQLITE_OK);
	sqlite3_close(db);
	CHECK(library_paths_moved(l, "F/x", "K", &old_ids, &new_ids, &n_ids, NULL));
	CHECK(n_ids == 1 && strcmp(old_ids[0], "f\x1f\x1f" "F/x") == 0 && strcmp(new_ids[0], "f\x1f\x1f" "K") == 0);
	library_free_paths(old_ids, n_ids);
	library_free_paths(new_ids, n_ids);
	CHECK(library_album_identity(l, x_id, ident, sizeof ident) && strcmp(ident, "f\x1f\x1f" "K") == 0);
	CHECK(db_count(&e, "SELECT count(*) FROM albums WHERE substr(identity, 3) = '%s'", "\x1f" "K") == 1);
	CHECK(library_album(l, x_id, &al) && al.tracks == 1 && strcmp(al.title, "K") == 0);

	/* One file of a folder album, alone, while others stay: the album stays the folder's; the file is re-read at the
	 * next scan, which puts it in its own. */
	CHECK(library_paths_moved(l, "C/1.flac", "H/1.flac", &old_ids, &new_ids, &n_ids, NULL));
	CHECK(n_ids == 0);
	CHECK(library_album_identity(l, id, ident, sizeof ident) && strcmp(ident, "f\x1f\x1f" "C") == 0);
	CHECK(db_count(&e, "SELECT mtime FROM tracks WHERE path = '%s'", "H/1.flac") == -1);
	CHECK(db_count(&e, "SELECT folder = 'H' FROM tracks WHERE path = '%s'", "H/1.flac") == 1);
	library_close(l);
	env_free(&e);
}

/* A playlist renamed: its row by the new path, named and keyed by the new name. */
static void test_library_paths_moved_playlist(void) {
	env_t e;
	library_t *l = moved_fixture(&e, NULL, 0, NULL);
	if (!l)
		return;
	library_writer_t *w = library_writer_open(l);
	CHECK(w && library_writer_put_playlist(w, "Playlists/x.m3u8", 1, 10, 1));
	library_writer_close(w);
	CHECK(library_paths_moved(l, "Playlists/x.m3u8", "Playlists/Road.m3u8", NULL, NULL, NULL, NULL));
	lib_playlist_t pl[2];
	CHECK(library_playlists(l, 0, 2, pl) == 1 && strcmp(pl[0].name, "Road") == 0);
	char key[64];
	lib_sortkey("Road", lib_strip_articles(), key, sizeof key);
	CHECK(db_count(&e, "SELECT count(*) FROM playlists WHERE path = 'Playlists/Road.m3u8' AND name = 'Road'"
					   " AND name_key = '%s'", key) == 1);
	CHECK(db_count(&e, "SELECT count(*) FROM playlists WHERE path = '%s'", "Playlists/x.m3u8") == 0);
	library_close(l);
	env_free(&e);
}

/* A row already at the new path (its file gone) is a leftover: it goes, the moved row keeps its id. */
static void test_library_paths_moved_stale_row(void) {
	env_t e;
	const char *rels[] = {"A/1.flac", "B/1.flac"};
	media_tags_t t[] = {tags("1", "P", "P", "X"), tags("old", "Q", "Q", "Y")};
	library_t *l = moved_fixture(&e, rels, 2, t);
	if (!l)
		return;
	lib_track_t tr;
	char abs[300];
	snprintf(abs, sizeof abs, "%s/A/1.flac", e.root);
	CHECK(library_track_by_path(l, abs, &tr));
	int64_t a_id = tr.id;
	CHECK(library_paths_moved(l, "A/1.flac", "B/1.flac", NULL, NULL, NULL, NULL));
	CHECK(db_count(&e, "SELECT count(*) FROM tracks WHERE path = '%s'", "B/1.flac") == 1);
	snprintf(abs, sizeof abs, "%s/B/1.flac", e.root);
	CHECK(library_track_by_path(l, abs, &tr) && tr.id == a_id && strcmp(tr.title, "1") == 0);
	CHECK(db_count(&e, "SELECT count(*) FROM tracks WHERE folder = '%s'", "B") == 1);
	lib_counts_t c;
	library_counts(l, &c);
	CHECK(c.tracks == 1 && c.albums == 1 && c.artists == 1); /* Y and Q went with the leftover */
	library_close(l);
	env_free(&e);
}

/* is_book comes partly from the path ("Audiobooks/" first): a folder moved into or out of it, or the Audiobooks folder
 * itself renamed, has its tracks re-read by the next scan; a move between two other folders, or within Audiobooks,
 * leaves them. */
static void test_library_paths_moved_book_path(void) {
	env_t e;
	const char *rels[] = {"Music/A/1.flac", "Music/A/sub/2.flac", "Music/B/3.flac", "audiobooks/C/4.flac",
						  "Other/5.flac"};
	media_tags_t t[] = {tags("1", "P", "P", "X"), tags("2", "P", "P", "X"), tags("3", "Q", "Q", "Y"),
						tags("4", "R", "R", "Z"), tags("5", "S", "S", "W")};
	library_t *l = moved_fixture(&e, rels, 5, t);
	if (!l)
		return;
	CHECK(library_paths_moved(l, "Music/B", "Other/B", NULL, NULL, NULL, NULL));
	CHECK(db_count(&e, "SELECT mtime FROM tracks WHERE path = '%s'", "Other/B/3.flac") == 1);
	CHECK(library_paths_moved(l, "audiobooks/C", "Audiobooks/D", NULL, NULL, NULL, NULL));
	CHECK(db_count(&e, "SELECT mtime FROM tracks WHERE path = '%s'", "Audiobooks/D/4.flac") == 1);
	CHECK(library_paths_moved(l, "Music/A", "Audiobooks/A", NULL, NULL, NULL, NULL));
	CHECK(db_count(&e, "SELECT count(*) FROM tracks WHERE path GLOB '%s' AND mtime = -1", "Audiobooks/A/*") == 2);
	CHECK(db_count(&e, "SELECT mtime FROM tracks WHERE path = '%s'", "Audiobooks/D/4.flac") == 1);
	CHECK(db_count(&e, "SELECT mtime FROM tracks WHERE path = '%s'", "Other/5.flac") == 1);
	/* The Audiobooks folder renamed: out of it. */
	CHECK(library_paths_moved(l, "Audiobooks", "Spoken", NULL, NULL, NULL, NULL));
	CHECK(db_count(&e, "SELECT mtime FROM tracks WHERE path = '%s'", "Spoken/D/4.flac") == -1);
	CHECK(db_count(&e, "SELECT mtime FROM tracks WHERE path = '%s'", "Other/5.flac") == 1);
	library_close(l);
	env_free(&e);
}

/* A change of case alone (one name to exFAT; two to SQLite): the rows are rewritten. */
static void test_library_paths_moved_case_only(void) {
	env_t e;
	const char *rels[] = {"abba/1.flac", "abba/2.flac"};
	media_tags_t t[] = {tags("1", "P", "P", "X"), tags("2", "P", "P", "X")};
	library_t *l = moved_fixture(&e, rels, 2, t);
	if (!l)
		return;
	CHECK(library_paths_moved(l, "abba", "ABBA", NULL, NULL, NULL, NULL));
	CHECK(db_count(&e, "SELECT count(*) FROM tracks WHERE path GLOB '%s' AND folder = 'ABBA'", "ABBA/*") == 2);
	CHECK(db_count(&e, "SELECT count(*) FROM tracks WHERE path GLOB '%s'", "abba/*") == 0);
	CHECK(has_rel(l, &e, "ABBA/1.flac") && !has_rel(l, &e, "abba/1.flac"));
	library_close(l);
	env_free(&e);
}

static void write_file(const char *path, const char *text) {
	FILE *f = fopen(path, "w");
	CHECK(f != NULL);
	if (f) {
		fputs(text, f);
		fclose(f);
	}
}

/* An album is found again by the identity it was given; an unknown one is not there. */
static void test_album_by_identity(void) {
	env_t e;
	env_init(&e);
	library_t *l = env_open(&e);
	library_writer_t *w = l ? library_writer_open(l) : NULL;
	CHECK(w != NULL);
	if (!w) {
		library_close(l);
		env_free(&e);
		return;
	}
	CHECK(library_writer_begin(w));
	media_tags_t t = tags("Air", "Bach", "", "Suites");
	put(w, "C/1.flac", &t, 1);
	CHECK(library_writer_commit(w));
	CHECK(library_writer_set_cover(w, db_int(e.db, "SELECT id FROM albums WHERE title = 'Suites'"), "0123456789abcdef", 1,
								   0x123456));
	int64_t id = album_id_of(l, "Suites");
	char identity[512];
	CHECK(library_album_identity(l, id, identity, sizeof identity));
	lib_album_t a;
	CHECK(library_album_by_identity(l, identity, &a));
	CHECK(a.id == id && strcmp(a.title, "Suites") == 0 && strcmp(a.artist, "Bach") == 0);
	CHECK(strcmp(a.cover, "0123456789abcdef") == 0 && a.color == 0x123456);
	CHECK(!library_album_by_identity(l, "no such album", &a));
	lib_artist_t ar;
	CHECK(library_artist_by_name(l, "Bach", &ar) && strcmp(ar.name, "Bach") == 0 && ar.tracks == 1 && ar.albums == 1);
	CHECK(!library_artist_by_name(l, "bach", &ar) && !library_artist_by_name(l, "", &ar));
	lib_playlist_t pl;
	CHECK(library_writer_begin(w) && library_writer_put_playlist(w, "Playlists/Gym.m3u8", 1, 1, 1) && library_writer_commit(w));
	CHECK(library_playlist_by_path(l, "Playlists/Gym.m3u8", &pl) && strcmp(pl.name, "Gym") == 0);
	CHECK(!library_playlist_by_path(l, "Gym.m3u8", &pl));
	library_writer_close(w);
	library_close(l);
	env_free(&e);
}

/* A playlist is found by its name, whatever the case; another name is not there. */
static void test_playlist_find(void) {
	env_t e;
	env_init(&e);
	char dir[160], file[200];
	snprintf(dir, sizeof dir, "%s/Playlists", e.root);
	snprintf(file, sizeof file, "%s/Mix.m3u8", dir);
	CHECK(fs_make_dirs(dir));
	write_file(file, "#EXTM3U\n");
	library_t *l = env_open(&e);
	CHECK(l != NULL);
	if (!l) {
		env_free(&e);
		return;
	}
	int64_t id = library_playlist_saved(l, file);
	CHECK(id > 0);
	CHECK(library_playlist_find(l, "mix") == id && library_playlist_find(l, "Mix") == id);
	CHECK(library_playlist_find(l, "Other") == 0);
	library_close(l);
	env_free(&e);
}

/* A playlist's covers: its first distinct albums (by cover, else by title) among the entries the library has, worked
 * out by the scan's pass and again when the UI saves the file. */
static void test_playlist_covers(void) {
	env_t e;
	env_init(&e);
	char dir[160], file[200];
	snprintf(dir, sizeof dir, "%s/lists", e.root);
	snprintf(file, sizeof file, "%s/Mix.m3u8", dir);
	CHECK(fs_make_dirs(dir));
	write_file(file, "#EXTM3U\n../C/1.flac\n../Gone.flac\n../C/2.flac\n");
	library_t *l = env_open(&e);
	library_writer_t *w = l ? library_writer_open(l) : NULL;
	CHECK(w != NULL);
	if (!w) {
		library_close(l);
		env_free(&e);
		return;
	}
	uint32_t scan = library_writer_new_scan_id(w);
	CHECK(library_writer_begin(w));
	media_tags_t t = tags("Air", "Bach", "", "Suites");
	put(w, "C/1.flac", &t, scan);
	put(w, "C/2.flac", &t, scan);
	t = tags("Run", "Pärt", "", "Tabula");
	put(w, "D/1.flac", &t, scan);
	CHECK(library_writer_put_playlist(w, "lists/Mix.m3u8", 1, 10, scan));
	CHECK(library_writer_commit(w));
	lib_playlist_t p[1];
	CHECK(library_playlists(l, 0, 1, p) == 1 && p[0].n_covers == 0); /* none worked out yet */
	CHECK(library_writer_set_cover(w, db_int(e.db, "SELECT id FROM albums WHERE title = 'Suites'"), "0123456789abcdef", 1,
								   0x123456));
	atomic_bool cancel = false;
	library_writer_playlist_covers(w, &cancel);
	CHECK(library_playlists(l, 0, 1, p) == 1 && p[0].n_covers == 1 && strcmp(p[0].covers[0].cover, "0123456789abcdef") == 0 &&
		  p[0].covers[0].color == 0x123456);
	/* Saved with another album (without a cover): two. */
	write_file(file, "#EXTM3U\n../C/1.flac\n../D/1.flac\n");
	CHECK(library_playlist_saved(l, file) == p[0].id);
	CHECK(library_playlist(l, p[0].id, &p[0]) && p[0].n_covers == 2 && p[0].covers[1].cover[0] == '\0' &&
		  p[0].covers[1].color == 0);
	library_writer_close(w);
	library_close(l);
	env_free(&e);
}

/* A playlist whose name is not NFC UTF-8 (an accent of its own code point, a stray Latin-1 byte): the pass opens the
 * file by the name it has. */
static void test_playlist_covers_odd_names(void) {
	env_t e;
	env_init(&e);
	static const char *const names[2] = {"Cafe\xcc\x81.m3u8", "Caf\xe9.m3u8"};
	char file[200];
	CHECK(fs_make_dirs(e.root));
	for (int i = 0; i < 2; i++) {
		snprintf(file, sizeof file, "%s/%s", e.root, names[i]);
		write_file(file, "#EXTM3U\nC/1.flac\n");
	}
	library_t *l = env_open(&e);
	library_writer_t *w = l ? library_writer_open(l) : NULL;
	CHECK(w != NULL);
	if (w) {
		uint32_t scan = library_writer_new_scan_id(w);
		CHECK(library_writer_begin(w));
		media_tags_t t = tags("Air", "Bach", "", "Suites");
		put(w, "C/1.flac", &t, scan);
		for (int i = 0; i < 2; i++)
			CHECK(library_writer_put_playlist(w, names[i], 1, 10, scan));
		CHECK(library_writer_commit(w));
		atomic_bool cancel = false;
		library_writer_playlist_covers(w, &cancel);
		lib_playlist_t p[2];
		CHECK(library_playlists(l, 0, 2, p) == 2 && p[0].n_covers == 1 && p[1].n_covers == 1);
	}
	library_writer_close(w);
	library_close(l);
	env_free(&e);
}

/* The UI saves, renames and removes playlists while the library is open and a scan may be running. */
static void test_playlist_saved_survives_scan(void) {
	env_t e;
	env_init(&e);
	char dir[160], a[200], b[200];
	snprintf(dir, sizeof dir, "%s/lists", e.root);
	snprintf(a, sizeof a, "%s/New.m3u8", dir);
	snprintf(b, sizeof b, "%s/Other.m3u", dir);
	CHECK(fs_make_dirs(dir));
	write_file(a, "#EXTM3U\n");
	write_file(b, "#EXTM3U\n");
	library_t *l = env_open(&e);
	library_writer_t *w = l ? library_writer_open(l) : NULL;
	CHECK(w != NULL);
	if (!w) {
		library_close(l);
		env_free(&e);
		return;
	}
	/* A scan that has passed the folder lists/ when the playlist is saved. */
	uint32_t scan = library_writer_new_scan_id(w);
	CHECK(library_writer_begin(w));
	media_tags_t t = tags("Air", "Bach", "", "Suites");
	put(w, "C/1.flac", &t, scan);
	CHECK(library_writer_commit(w));
	int64_t id = library_playlist_saved(l, a);
	CHECK(id > 0);
	CHECK(library_playlist_count(l) == 1);
	lib_playlist_t p;
	CHECK(library_playlist(l, id, &p) && strcmp(p.name, "New") == 0);
	CHECK(library_writer_remove_unseen(w, scan, NULL));
	CHECK(library_playlist_count(l) == 1 && library_playlist(l, id, &p));
	/* Saved again: the same row. */
	CHECK(library_playlist_saved(l, a) == id);
	CHECK(library_playlist_count(l) == 1);
	/* Not a file under the root, or not there. */
	CHECK(library_playlist_saved(l, "/tmp/elsewhere.m3u8") == 0);
	snprintf(b, sizeof b, "%s/Gone.m3u8", dir);
	CHECK(library_playlist_saved(l, b) == 0);

	/* The next scan decides by its walk: this one finds the file and keeps the row, ... */
	scan = library_writer_new_scan_id(w);
	CHECK(library_writer_put_playlist(w, "lists/New.m3u8", 1, 8, scan));
	CHECK(library_writer_remove_unseen(w, scan, NULL));
	CHECK(library_playlist_count(l) == 1);

	/* rename */
	char renamed[200];
	snprintf(renamed, sizeof renamed, "%s/The Run.m3u8", dir);
	CHECK(rename(a, renamed) == 0);
	/* A scan that ran in between had already made the row of the new path: one row stays. */
	CHECK(library_writer_put_playlist(w, "lists/The Run.m3u8", 1, 8, scan));
	CHECK(library_playlist_count(l) == 2);
	CHECK(!library_playlist_renamed(l, id + 99, renamed));
	CHECK(library_playlist_count(l) == 2);
	CHECK(library_playlist_renamed(l, id, renamed));
	CHECK(library_playlist_count(l) == 1 && library_playlist(l, id, &p) && strcmp(p.name, "The Run") == 0 &&
		  strcmp(p.path, renamed) == 0);

	/* ... and a file gone by the next scan loses its row. */
	scan = library_writer_new_scan_id(w);
	CHECK(library_writer_remove_unseen(w, scan, NULL));
	CHECK(library_playlist_count(l) == 0);

	/* remove */
	id = library_playlist_saved(l, renamed);
	CHECK(id > 0 && library_playlist_count(l) == 1);
	CHECK(library_playlist_removed(l, id));
	CHECK(library_playlist_count(l) == 0);
	CHECK(library_playlist_removed(l, id)); /* nothing to delete is not an error */

	library_writer_close(w);
	library_close(l);
	env_free(&e);
}

/* A scan holds the database across batches: the UI's change waits in the queue and lands when the scan is done. */
static void test_playlist_pending_while_scan_writes(void) {
	env_t e;
	env_init(&e);
	char dir[160], a[200];
	snprintf(dir, sizeof dir, "%s/lists", e.root);
	snprintf(a, sizeof a, "%s/Late.m3u8", dir);
	CHECK(fs_make_dirs(dir));
	write_file(a, "#EXTM3U\n");
	library_t *l = env_open(&e);
	library_writer_t *w = l ? library_writer_open(l) : NULL;
	CHECK(w != NULL);
	if (!w) {
		library_close(l);
		env_free(&e);
		return;
	}
	uint32_t scan = library_writer_new_scan_id(w);
	CHECK(library_writer_begin(w));
	struct timespec t0, t1;
	clock_gettime(CLOCK_MONOTONIC, &t0);
	CHECK(library_playlist_saved(l, a) == -1);
	CHECK(library_playlist_saved(l, a) == -1); /* once in the queue */
	clock_gettime(CLOCK_MONOTONIC, &t1);
	CHECK((t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000 < 1000);
	CHECK(library_playlist_count(l) == 0);
	CHECK(!library_playlist_retry_pending(l)); /* still busy: kept */
	CHECK(library_writer_commit(w));
	CHECK(library_writer_remove_unseen(w, scan, NULL));
	CHECK(library_playlist_retry_pending(l));
	CHECK(library_playlist_count(l) == 1);
	lib_playlist_t p;
	CHECK(library_playlists(l, 0, 1, &p) == 1 && strcmp(p.name, "Late") == 0);
	CHECK(library_playlist_retry_pending(l)); /* nothing left */
	CHECK(library_playlist_count(l) == 1);

	/* Removed and renamed queue too, and apply in order. */
	char b[200];
	snprintf(b, sizeof b, "%s/Later.m3u8", dir);
	CHECK(rename(a, b) == 0);
	CHECK(library_writer_begin(w));
	CHECK(library_playlist_renamed(l, p.id, b));
	CHECK(library_playlist_removed(l, p.id));
	CHECK(library_playlist_count(l) == 1);
	CHECK(library_writer_commit(w));
	CHECK(library_playlist_retry_pending(l));
	CHECK(library_playlist_count(l) == 0);

	library_writer_close(w);
	library_close(l);
	env_free(&e);
}

/* Saved, removed, saved again while a scan writes: the second save is not folded into the first, so the playlist
 * keeps a row. */
static void test_playlist_pending_save_after_remove(void) {
	env_t e;
	env_init(&e);
	char dir[160], a[200];
	snprintf(dir, sizeof dir, "%s/lists", e.root);
	snprintf(a, sizeof a, "%s/Back.m3u8", dir);
	CHECK(fs_make_dirs(dir));
	write_file(a, "#EXTM3U\n");
	library_t *l = env_open(&e);
	library_writer_t *w = l ? library_writer_open(l) : NULL;
	CHECK(w != NULL);
	if (!w) {
		library_close(l);
		env_free(&e);
		return;
	}
	int64_t id = library_playlist_saved(l, a);
	CHECK(id > 0);
	CHECK(library_writer_begin(w));
	CHECK(library_playlist_saved(l, a) == -1);
	CHECK(library_playlist_removed(l, id));
	CHECK(library_playlist_saved(l, a) == -1);
	CHECK(library_writer_commit(w));
	CHECK(library_playlist_retry_pending(l));
	CHECK(library_playlist_count(l) == 1);
	lib_playlist_t p;
	CHECK(library_playlists(l, 0, 1, &p) == 1 && strcmp(p.path, a) == 0);
	library_writer_close(w);
	library_close(l);
	env_free(&e);
}

static void test_library_extinf(void) {
	env_t e;
	env_init(&e);
	library_t *l = env_open(&e);
	library_writer_t *w = l ? library_writer_open(l) : NULL;
	CHECK(w != NULL);
	if (!w) {
		library_close(l);
		env_free(&e);
		return;
	}
	media_tags_t t = tags("Evil\nTitle\r#EXTINF:1,x", "The\tBand", "", "Alb");
	t.duration_ms = 61500;
	put(w, "A/1.flac", &t, 1);
	t = tags("Solo", "", "", "Alb");
	t.duration_ms = 1000;
	put(w, "A/2.flac", &t, 1);
	char abs[160], out[300];
	snprintf(abs, sizeof abs, "%s/A/1.flac", e.root);
	CHECK(library_extinf(l, abs, out, sizeof out));
	CHECK(strcmp(out, "62,The Band - Evil Title #EXTINF:1,x") == 0);
	CHECK(strpbrk(out, "\r\n") == NULL);
	CHECK(!library_extinf(l, abs, out, 8)); /* too small */
	snprintf(abs, sizeof abs, "%s/A/2.flac", e.root);
	CHECK(library_extinf(l, abs, out, sizeof out) && strcmp(out, "1,Solo") == 0);
	snprintf(abs, sizeof abs, "%s/A/none.flac", e.root);
	CHECK(!library_extinf(l, abs, out, sizeof out));
	library_writer_close(w);
	library_close(l);
	env_free(&e);
}

void run_library_tests(void) {
	RUN(test_playlist_covers);
	RUN(test_playlist_covers_odd_names);
	RUN(test_album_by_identity);
	RUN(test_playlist_find);
	RUN(test_playlist_saved_survives_scan);
	RUN(test_playlist_pending_while_scan_writes);
	RUN(test_playlist_pending_save_after_remove);
	RUN(test_library_extinf);
	RUN(test_library_migrates_v3_to_v5);
	RUN(test_library_playlists);
	RUN(test_library_playlists_sorted);
	RUN(test_library_rekey_articles);
	RUN(test_library_rekey_meta_driven);
	RUN(test_library_migrate_6);
	RUN(test_library_migrate_8);
	RUN(test_library_migrate_9);
	RUN(test_library_migrates_v10);
	RUN(test_library_artist_counts_stored);
	RUN(test_library_artist_query);
	RUN(test_library_album_identity);
	RUN(test_library_album_sorts);
	RUN(test_library_genres);
	RUN(test_library_genres_stored);
	RUN(test_library_track_queue);
	RUN(test_library_track_marks);
	RUN(test_library_group_marks);
	RUN(test_library_group_marks_added_year);
	RUN(test_library_genre_name);
	RUN(test_library_music_counts);
	RUN(test_library_album_genre_filter);
	RUN(test_library_letter_offsets);
	RUN(test_library_query_plans);
	RUN(test_library_album_aggregates);
	RUN(test_library_paging_and_order);
	RUN(test_library_books_excluded);
	RUN(test_library_books);
	RUN(test_library_books_hidden_elsewhere);
	RUN(test_library_untagged_needs_no_title_tag);
	RUN(test_library_ids_stable_across_put);
	RUN(test_library_remove_unseen);
	RUN(test_library_puts_write_nothing_before_commit);
	RUN(test_library_check_writes_nothing);
	RUN(test_library_reopen_keeps_index);
	RUN(test_library_open_recreates_garbage_db);
	RUN(test_library_open_recreates_old_version);
	RUN(test_library_rebuild_marker);
	RUN(test_library_open_fails_cleanly);
	RUN(test_library_added_monotonic_against_clock);
	RUN(test_library_long_genre_key);
	RUN(test_library_migrates_v2_keeps_rows);
	RUN(test_library_migration_busy_keeps_v2);
	RUN(test_library_migration_rereads_untagged);
	RUN(test_library_migration_rereads_empty_mp4);
	RUN(test_library_migration_retries_refused_covers);
	RUN(test_library_retry_refused_covers_once);
	RUN(test_library_open_rebuilds_newer_version);
	RUN(test_library_albums_favourites);
	RUN(test_library_attach_userdata_failures);
	RUN(test_library_favourite_paths);
	RUN(test_library_artist_tracks_sorts);
	RUN(test_library_artist_album_groups_compilation);
	RUN(test_library_album_discs);
	RUN(test_library_track_offset_artist);
	RUN(test_library_tracks_favourites);
	RUN(test_library_row_year_added);
	RUN(test_library_track_sorts);
	RUN(test_library_track_sorts_same_rows);
	RUN(test_library_track_favourites_by_hand);
	RUN(test_library_filtered_plans);
	RUN(test_library_track_genre_filter);
	RUN(test_library_track_sort_offsets);
	RUN(test_library_history);
	RUN(test_shelves);
	RUN(test_library_series_columns);
	RUN(test_library_migrate_11_to_12);
	RUN(test_library_book_key_cut_at_space);
	RUN(test_library_book_authors);
	RUN(test_library_book_series_order);
	RUN(test_library_author_books_order);
	RUN(test_library_series_list);
	RUN(test_library_series_author_gaps);
	RUN(test_library_series_rekey);
	RUN(test_library_put_batch_same);
	RUN(test_library_history_cap);
	RUN(test_library_history_same);
	RUN(test_userdata_favourite_hidden_then_back);
	RUN(test_library_forget_prefix);
	RUN(test_library_paths_moved_folder);
	RUN(test_library_paths_moved_sibling_prefix);
	RUN(test_library_paths_moved_folder_album);
	RUN(test_library_paths_moved_playlist);
	RUN(test_library_paths_moved_stale_row);
	RUN(test_library_paths_moved_case_only);
	RUN(test_library_paths_moved_book_path);
	RUN(test_library_track_paths_under);
}
