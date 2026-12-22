#include "src/library/library.h"
#include "src/ui/recents.h"
#include "src/ui/searchjob.h"
#include "test.h"

#include <limits.h>
#include <poll.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define FIXTURE_LIB "build/fixtures/lib"
#define FILLERS 60 /* titles holding an "a": more than the Tracks group's 50 */

/* The fixture tree scanned into a database under a fresh temporary directory,
 * then, through a writer, rows for files that are not on disk: the fillers,
 * an album holding a title with a literal "%", a title of 40 "é", a book and playlists. */
static struct {
	char dir[64], db[128], root[PATH_MAX];
	library_t *l;
} env;

static int64_t now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static bool scan_done(library_t *l) {
	if (!library_scan_start(l)) return false;
	struct pollfd p = {.fd = library_event_fd(l), .events = POLLIN};
	int64_t deadline = now_ms() + 60000;
	while (now_ms() < deadline) {
		poll(&p, 1, 1000);
		lib_event_t ev;
		while (library_poll_event(l, &ev)) {
			if (ev.type == LIB_SCAN_DONE) return true;
			if (ev.type == LIB_SCAN_FAILED) {
				fprintf(stderr, "scan failed: %s\n", ev.message);
				return false;
			}
		}
	}
	return false;
}

static media_tags_t tags(const char *title, const char *artist, const char *album) {
	media_tags_t t;
	memset(&t, 0, sizeof t);
	t.gain = media_gain_unknown();
	snprintf(t.title, sizeof t.title, "%s", title);
	snprintf(t.artist, sizeof t.artist, "%s", artist);
	snprintf(t.album, sizeof t.album, "%s", album);
	strcpy(t.codec, "FLAC");
	t.bits = 16;
	t.rate = 44100;
	t.channels = 2;
	t.duration_ms = 1000;
	return t;
}

static bool add_rows(library_t *l) {
	library_writer_t *w = library_writer_open(l);
	bool ok = w && library_writer_begin(w);
	media_tags_t t;
	for (int i = 0; ok && i < FILLERS; i++) {
		char title[32], rel[64];
		snprintf(title, sizeof title, "Track a %02d", i);
		snprintf(rel, sizeof rel, "Filler/Fill/%02d.flac", i);
		t = tags(title, "Filler", "Fill");
		ok = library_writer_put(w, rel, 1, 100, &t, 1);
	}
	t = tags("100% Pure", "Percent", "Pure");
	ok = ok && library_writer_put(w, "Percent/Pure/01.flac", 1, 100, &t, 1);
	t = tags("000", "Percent", "Pure");
	ok = ok && library_writer_put(w, "Percent/Pure/02.flac", 1, 100, &t, 1);
	char long_title[128] = "";
	for (int i = 0; i < 40; i++)
		strcat(long_title, "\xc3\xa9");
	t = tags(long_title, "Long", "Long");
	ok = ok && library_writer_put(w, "Long/Long/01.flac", 1, 100, &t, 1);
	t = tags("Zebra Tale", "Narrator Zed", "Zebra Tale"); /* a book by its path */
	ok = ok && library_writer_put(w, "Audiobooks/Zebra/01.mp3", 1, 100, &t, 1);
	/* Beside the fixtures' own "mix". */
	const char *lists[] = {"Playlists/Mixtape.m3u8", "Playlists/A remix.m3u8", "\xc3\x89t\xc3\xa9 mix.m3u", "The Quokkas.m3u",
						   "Quokka 1.m3u", "Quokka 2.m3u", "Quokka 3.m3u", "Quokka 4.m3u", "Quokka 5.m3u"};
	for (size_t i = 0; ok && i < sizeof lists / sizeof lists[0]; i++) ok = library_writer_put_playlist(w, lists[i], 1, 100, 1);
	ok = ok && library_writer_commit(w);
	library_writer_close(w);
	return ok;
}

static bool env_open(void) {
	strcpy(env.dir, "/tmp/r1searchXXXXXX");
	CHECK(mkdtemp(env.dir) != NULL);
	snprintf(env.db, sizeof env.db, "%s/state/library.db", env.dir);
	CHECK(realpath(FIXTURE_LIB, env.root) != NULL);
	char err[256] = "";
	env.l = library_open(env.root, env.db, err, sizeof err);
	if (!env.l) fprintf(stderr, "library_open: %s\n", err);
	CHECK(env.l != NULL);
	bool ok = env.l && scan_done(env.l) && add_rows(env.l);
	CHECK(ok);
	return ok;
}

static void env_close(void) {
	library_close(env.l);
	char cmd[128];
	snprintf(cmd, sizeof cmd, "rm -rf '%s'", env.dir);
	CHECK(system(cmd) == 0);
}

/* The search of q, which must succeed. */
static lib_search_t *search(const char *q) {
	static lib_search_t r;
	memset(&r, 0xa5, sizeof r); /* nothing left over from a previous search */
	bool ok = library_search(env.l, q, &r);
	if (!ok) {
		fprintf(stderr, "library_search(\"%s\") failed\n", q);
		memset(&r, 0, sizeof r);
	}
	CHECK(ok);
	return &r;
}

static bool none(const lib_search_t *r) {
	return r->n_artists == 0 && r->n_albums == 0 && r->n_playlists == 0 && r->n_tracks == 0;
}

static int artist_at(const lib_search_t *r, const char *name) {
	for (size_t i = 0; i < r->n_artists; i++)
		if (strcmp(r->artists[i].name, name) == 0) return (int)i;
	return -1;
}

static int album_at(const lib_search_t *r, const char *title) {
	for (size_t i = 0; i < r->n_albums; i++)
		if (strcmp(r->albums[i].title, title) == 0) return (int)i;
	return -1;
}

static int track_at(const lib_search_t *r, const char *title) {
	for (size_t i = 0; i < r->n_tracks; i++)
		if (strcmp(r->tracks[i].title, title) == 0) return (int)i;
	return -1;
}

static void test_library_search_groups(void) {
	lib_search_t *r = search("a");
	CHECK(r->n_artists > 0 && r->n_artists <= 5);
	CHECK(artist_at(r, "Artist A") == 0); /* prefix matches first, by key */
	CHECK(artist_at(r, "Artist B") == 1);
	CHECK(r->artists[0].albums == 1 && r->artists[0].tracks == 2);
	CHECK(album_at(r, "One") >= 0); /* by its artist */
	CHECK(r->n_albums <= 10);
	CHECK(r->n_tracks == 50);
	/* The ReplayGain fixture's title holds "a" and sorts before the fillers;
	 * the other 49 rows still exercise the Tracks group's 50-row cap. */
	CHECK(strcmp(r->tracks[0].title, "rg_tagged") == 0);
	for (size_t i = 1; i < r->n_tracks; i++)
		CHECK(strncmp(r->tracks[i].title, "Track a ", 8) == 0);
	CHECK(strstr(r->tracks[0].path, env.root) == r->tracks[0].path); /* absolute */
	CHECK(strcmp(r->tracks[1].artist, "Filler") == 0 && strcmp(r->tracks[1].album, "Fill") == 0);

	/* Abbey Road by its artist, Come Together by its artist and its album. */
	r = search("bea");
	CHECK(artist_at(r, "The Beatles") == 0 && r->n_artists == 1);
	CHECK(album_at(r, "Abbey Road") == 0 && r->n_albums == 1);
	CHECK(track_at(r, "Come Together") == 0 && r->n_tracks == 1);
	r = search("abbey");
	CHECK(r->n_artists == 0 && album_at(r, "Abbey Road") == 0 && track_at(r, "Come Together") == 0);

	CHECK(none(search("")));
	CHECK(none(search("   ")));
	CHECK(none(search("qqqq")));
	lib_search_t out;
	CHECK(!library_search(NULL, "a", &out));
	CHECK(!library_search(env.l, "a", NULL));
}

static void test_library_search_prefix_first(void) {
	lib_search_t *r = search("one");
	CHECK(r->n_tracks == 3);
	const char *want[] = {"One 1", "One 2", "Other One"};
	for (size_t i = 0; i < 3 && i < r->n_tracks; i++)
		CHECK(strcmp(r->tracks[i].title, want[i]) == 0);
	CHECK(r->n_albums == 2 && strcmp(r->albums[0].title, "One") == 0 && strcmp(r->albums[1].title, "One") == 0);
	CHECK(strcmp(r->albums[0].artist, "Artist A") == 0 && strcmp(r->albums[1].artist, "Artist B") == 0);
	/* A name holding the query comes after one starting with it, whatever the keys' order. */
	r = search("o");
	int one = track_at(r, "One 1"), love = track_at(r, "I'm Not in Love");
	CHECK(one >= 0 && love > one);
	/* A track's own title ranks before a match on its album, though "000" sorts first. */
	r = search("pure");
	CHECK(r->n_tracks == 2 && track_at(r, "100% Pure") == 0 && track_at(r, "000") == 1);
}

static void test_library_search_accents(void) {
	lib_search_t *r = search("ete");
	CHECK(album_at(r, "\xc3\x89t\xc3\xa9") == 0);
	CHECK(track_at(r, "Soleil") == 0); /* by its album */
	r = search("etienne");
	CHECK(artist_at(r, "\xc3\x89tienne") == 0);
	CHECK(album_at(r, "\xc3\x89t\xc3\xa9") == 0); /* by its artist */
	r = search("\xc3\x89T\xc3\x89"); /* "ÉTÉ" */
	CHECK(album_at(r, "\xc3\x89t\xc3\xa9") == 0);
	r = search("e"); /* one letter: Été starts with it */
	CHECK(album_at(r, "\xc3\x89t\xc3\xa9") == 0);
	CHECK(r->n_albums <= 10 && r->n_artists <= 5 && r->n_tracks <= 50);
}

static void test_library_search_articles(void) {
	const char *qs[] = {"beatles", "the beatles", "The Beatles", "the beat", "THE BEA"};
	for (size_t i = 0; i < sizeof qs / sizeof qs[0]; i++) {
		lib_search_t *r = search(qs[i]);
		CHECK(artist_at(r, "The Beatles") == 0);
		CHECK(album_at(r, "Abbey Road") == 0);
	}
	/* "the" alone is a word, not an article: it is found inside keys. */
	lib_search_t *r = search("the");
	CHECK(track_at(r, "Other One") >= 0);
	CHECK(track_at(r, "Come Together") >= 0);
}

static void test_library_search_wildcards(void) {
	/* A literal underscore now occurs in the ReplayGain fixture's title.
	 * It must match just that track rather than act as a LIKE wildcard. */
	lib_search_t *underscore = search("_");
	CHECK(underscore->n_artists == 0 && underscore->n_albums == 0 && underscore->n_tracks == 1);
	CHECK(track_at(underscore, "rg_tagged") == 0);
	CHECK(none(search("\\")));
	CHECK(none(search("a%")));
	CHECK(none(search("o_e"))); /* "_" would match "one" */
	CHECK(none(search("o%e")));
	CHECK(none(search("\\%")));
	lib_search_t *r = search("%");
	CHECK(r->n_artists == 0 && r->n_albums == 0 && r->n_tracks == 1 && track_at(r, "100% Pure") == 0);
	r = search("0% p");
	CHECK(track_at(r, "100% Pure") == 0);
	r = search("'");
	CHECK(track_at(r, "I'm Not in Love") >= 0 && r->n_tracks == 1);
	r = search("i'm");
	CHECK(track_at(r, "I'm Not in Love") == 0);
	CHECK(none(search("'; DROP TABLE tracks; --")));
	CHECK(track_at(search("love"), "I'm Not in Love") == 0); /* the tables are still there */
}

static void test_library_search_books_excluded(void) {
	CHECK(none(search("zebra")));
	CHECK(none(search("narrator")));
	lib_search_t *r = search("part");
	CHECK(r->n_tracks == 0 && r->n_albums == 0);
	r = search("book");
	CHECK(r->n_tracks == 0 && r->n_albums == 0);
}

/* As an artist's name: folded, one starting with the query before one holding it, each by key; at most 5. */
static void test_library_search_playlists(void) {
	lib_search_t *r = search("MIX");
	const char *want[] = {"mix", "Mixtape", "\xc3\x89t\xc3\xa9 mix", "A remix"};
	CHECK(r->n_playlists == 4);
	for (size_t i = 0; i < 4 && i < r->n_playlists; i++) CHECK(strcmp(r->playlists[i].name, want[i]) == 0);
	CHECK(r->n_playlists > 1 && strncmp(r->playlists[1].path, env.root, strlen(env.root)) == 0 &&
		  strcmp(r->playlists[1].path + strlen(env.root), "/Playlists/Mixtape.m3u8") == 0);
	lib_playlist_t p;
	CHECK(r->n_playlists > 1 && library_playlist(env.l, r->playlists[1].id, &p) && strcmp(p.name, "Mixtape") == 0);
	r = search("ete m");
	CHECK(r->n_playlists == 1 && r->n_tracks == 0);
	r = search("the quokkas"); /* the article goes, as an artist's does */
	CHECK(r->n_playlists == 1 && strcmp(r->playlists[0].name, "The Quokkas") == 0);
	r = search("quokka");
	CHECK(r->n_playlists == 5 && strcmp(r->playlists[0].name, "Quokka 1") == 0 && strcmp(r->playlists[4].name, "Quokka 5") == 0);
	CHECK(search("m3u")->n_playlists == 0); /* the name, not the file */
	CHECK(search("playlists")->n_playlists == 0);
	CHECK(search("%")->n_playlists == 0);
}

static void test_recents(void) {
	static recents_t r, back;
	char line[RECENTS_LINE_CAP];
	recents_parse(&r, "");
	CHECK(r.n == 0);
	recents_line(&r, line, sizeof line);
	CHECK(line[0] == '\0');
	CHECK(!recents_add(&r, "") && !recents_add(&r, "   ") && !recents_add(&r, "a\tb") && !recents_add(&r, "\xff") && r.n == 0);
	CHECK(recents_add(&r, "  abba ") && recents_add(&r, "\xc3\x89t\xc3\xa9") && recents_add(&r, "=a;b,c\\"));
	CHECK(r.n == 3 && strcmp(r.q[0], "=a;b,c\\") == 0 && strcmp(r.q[2], "abba") == 0);
	CHECK(!recents_add(&r, "=a;b,c\\ ")); /* first already */
	CHECK(recents_add(&r, "ABBA") && r.n == 3 && strcmp(r.q[0], "ABBA") == 0 && strcmp(r.q[2], "\xc3\x89t\xc3\xa9") == 0);
	recents_line(&r, line, sizeof line);
	CHECK(strcmp(line, "ABBA\t=a;b,c\\\t\xc3\x89t\xc3\xa9") == 0);
	recents_parse(&back, line);
	CHECK(back.n == 3 && strcmp(back.q[1], "=a;b,c\\") == 0);
	/* Full, of the longest: the oldest goes, and the line holds them all. */
	char q[LIB_SEARCH_MAX_BYTES + 2];
	memset(q, 'x', sizeof q);
	q[sizeof q - 1] = '\0';
	CHECK(!recents_add(&r, q)); /* a byte too long */
	q[LIB_SEARCH_MAX_BYTES] = '\0';
	for (int i = 0; i < RECENTS_MAX + 1; i++) {
		q[0] = (char)('a' + i);
		CHECK(recents_add(&r, q));
	}
	CHECK(r.n == RECENTS_MAX && r.q[0][0] == 'a' + RECENTS_MAX && r.q[RECENTS_MAX - 1][0] == 'b');
	recents_line(&r, line, sizeof line);
	CHECK(strlen(line) == sizeof line - 1);
	recents_parse(&back, line);
	CHECK(back.n == RECENTS_MAX && strcmp(back.q[RECENTS_MAX - 1], r.q[RECENTS_MAX - 1]) == 0);
	q[0] = 'E'; /* one in the middle, in another case */
	CHECK(recents_add(&r, q) && r.n == RECENTS_MAX && r.q[0][0] == 'E' && r.q[RECENTS_MAX - 1][0] == 'b');
	/* A line edited by hand: what is no query is left out, and what is past the eighth. */
	recents_parse(&back, "\t a \t\xc3\tA\tb\tc\td\te\tf\tg\th\ti");
	CHECK(back.n == RECENTS_MAX && strcmp(back.q[0], "a") == 0 && strcmp(back.q[1], "b") == 0 && strcmp(back.q[7], "h") == 0);
}

static void test_library_search_long_input(void) {
	char q[256] = "";
	for (int i = 0; i < 40; i++)
		strcat(q, "\xc3\xa9"); /* 80 bytes: the first 64 (32 "é") are used */
	lib_search_t *r = search(q);
	CHECK(r->n_tracks == 1 && strcmp(r->tracks[0].artist, "Long") == 0);
	/* 64 bytes would cut the 32nd "é" in half: 63 are used. */
	snprintf(q, sizeof q, "x");
	for (int i = 0; i < 40; i++)
		strcat(q, "\xc3\xa9");
	CHECK(none(search(q)));
	/* A multi-byte character that is not Latin, cut the same way. */
	q[0] = '\0';
	for (int i = 0; i < 30; i++)
		strcat(q, "\xe5\x91\xa8"); /* 周 */
	CHECK(none(search(q)));
	char big[1024];
	memset(big, 'a', sizeof big - 1);
	big[sizeof big - 1] = '\0';
	CHECK(none(search(big)));
}

/* The next result, waiting at most 10 s. */
static bool job_result(searchjob_t *j, lib_search_t *res, char *text, size_t cap, bool *ok) {
	for (int64_t end = now_ms() + 10000; now_ms() < end; usleep(2000))
		if (searchjob_take(j, res, text, cap, ok)) return true;
	return false;
}

static void test_library_reader_searches_alone(void) {
	library_t *r = library_reader(env.l);
	CHECK(r != NULL);
	if (!r) return;
	static lib_search_t a, b;
	CHECK(library_search(env.l, "a", &a) && library_search(r, "a", &b));
	CHECK(a.n_tracks > 0 && a.n_tracks == b.n_tracks && strcmp(a.tracks[0].path, b.tracks[0].path) == 0);
	library_close(r);
	CHECK(library_search(env.l, "a", &a) && a.n_tracks > 0); /* the first handle goes on */
}

/* Only the newest request's result comes, and it comes once. */
static void test_searchjob_newest_wins(void) {
	searchjob_t *j = searchjob_create(library_reader(env.l));
	CHECK(j != NULL);
	if (!j) return;
	static lib_search_t res;
	char text[64] = "";
	bool ok = false;
	searchjob_request(j, "zzzz nothing");
	searchjob_request(j, "a");
	CHECK(searchjob_busy(j));
	CHECK(job_result(j, &res, text, sizeof text, &ok));
	CHECK(ok && strcmp(text, "a") == 0 && res.n_tracks > 0);
	CHECK(!searchjob_busy(j));
	CHECK(!searchjob_take(j, &res, text, sizeof text, &ok));
	searchjob_request(j, "zzzz nothing");
	CHECK(job_result(j, &res, text, sizeof text, &ok));
	CHECK(ok && strcmp(text, "zzzz nothing") == 0 && res.n_tracks == 0);
	searchjob_destroy(j);
}

/* Requests faster than searches, then gone with one running: no hang, nothing left. */
static void test_searchjob_destroy_while_running(void) {
	searchjob_t *j = searchjob_create(library_reader(env.l));
	CHECK(j != NULL);
	if (!j) return;
	for (int i = 0; i < 200; i++) searchjob_request(j, i % 2 ? "a" : "e");
	searchjob_destroy(j);
	searchjob_destroy(NULL);
	CHECK(searchjob_create(NULL) == NULL);
}

void run_search_tests(void) {
	if (!env_open()) {
		env_close();
		return;
	}
	RUN(test_library_search_groups);
	RUN(test_library_search_prefix_first);
	RUN(test_library_search_accents);
	RUN(test_library_search_articles);
	RUN(test_library_search_wildcards);
	RUN(test_library_search_books_excluded);
	RUN(test_library_search_playlists);
	RUN(test_recents);
	RUN(test_library_search_long_input);
	RUN(test_library_reader_searches_alone);
	RUN(test_searchjob_newest_wins);
	RUN(test_searchjob_destroy_while_running);
	env_close();
}
