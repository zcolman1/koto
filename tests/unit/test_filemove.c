#include "src/app/filemove.h"
#include "src/library/plfile.h"
#include "src/decoders/tags.h"
#include "test.h"
#include "third_party/sqlite/sqlite3.h"

#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define FIXTURE "build/fixtures/album_1.flac"
#define SONG1 "build/fixtures/lib/Artist A/One/01.m4a"
#define SONG2 "build/fixtures/lib/Artist B/One/01.m4a"
#define SONG3 "build/fixtures/lib/Compilations/Hits/01.m4a"
#define BOOK1 "build/fixtures/lib/Audiobooks/Book/part1.m4a"
#define BOOK2 "build/fixtures/lib/Audiobooks/Book/part2.mp3"
#define BOOK3 "build/fixtures/lib/Audiobooks/Book/book2.m4b"

/* A card under a fresh temporary directory: the root <dir>/card, library.db and user.db in <dir>/state. */
typedef struct {
	char dir[64], root[96], state[96], db[128];
	library_t *lib;
	userdata_t *ud;
} env_t;

static void path_in(const env_t *e, const char *rel, char *out, size_t cap) {
	snprintf(out, cap, "%s/%s", e->root, rel);
}

static void make_dir(const env_t *e, const char *rel) {
	char p[256];
	path_in(e, rel, p, sizeof p);
	CHECK(mkdir(p, 0755) == 0);
}

static void write_text(const env_t *e, const char *rel, const char *text) {
	char p[256];
	path_in(e, rel, p, sizeof p);
	FILE *f = fopen(p, "wb");
	CHECK(f != NULL);
	if (!f) return;
	fputs(text, f);
	CHECK(fclose(f) == 0);
}

static void copy_from(const env_t *e, const char *src, const char *rel) {
	char p[256];
	path_in(e, rel, p, sizeof p);
	FILE *in = fopen(src, "rb"), *out = fopen(p, "wb");
	bool ok = in && out;
	char buf[8192];
	size_t n;
	while (ok && (n = fread(buf, 1, sizeof buf, in)) > 0) ok = fwrite(buf, 1, n, out) == n;
	if (in) fclose(in);
	if (out && fclose(out) != 0) ok = false;
	CHECK(ok);
}

static void copy_fixture(const env_t *e, const char *rel) {
	copy_from(e, FIXTURE, rel);
}

static bool exists(const env_t *e, const char *rel) {
	char p[256];
	struct stat st;
	path_in(e, rel, p, sizeof p);
	return lstat(p, &st) == 0;
}

static int64_t now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* A whole scan, its covers pass too: true when it ended in LIB_SCAN_DONE and nothing runs any more. */
static bool scan(library_t *l) {
	if (!library_scan_start(l)) return false;
	bool done = false;
	int64_t deadline = now_ms() + 60000;
	struct pollfd p = {.fd = library_event_fd(l), .events = POLLIN};
	while ((library_scan_running(l) || !done) && now_ms() < deadline) {
		poll(&p, 1, 100);
		lib_event_t ev;
		while (library_poll_event(l, &ev))
			if (ev.type == LIB_SCAN_DONE) done = true;
	}
	return done && !library_scan_running(l);
}

/* The card set up by the caller is scanned into library.db, and user.db is opened. */
static bool env_open(env_t *e) {
	char err[256] = "";
	e->lib = library_open(e->root, e->db, err, sizeof err);
	if (!e->lib) fprintf(stderr, "library_open: %s\n", err);
	CHECK(e->lib != NULL);
	e->ud = userdata_open(e->state, NULL);
	CHECK(e->ud != NULL);
	bool ok = e->lib && e->ud && scan(e->lib);
	CHECK(ok);
	return ok;
}

static void env_init(env_t *e) {
	memset(e, 0, sizeof *e);
	strcpy(e->dir, "/tmp/r1fmvXXXXXX");
	CHECK(mkdtemp(e->dir) != NULL);
	snprintf(e->root, sizeof e->root, "%s/card", e->dir);
	snprintf(e->state, sizeof e->state, "%s/state", e->dir);
	snprintf(e->db, sizeof e->db, "%s/library.db", e->state);
	CHECK(mkdir(e->root, 0755) == 0 && mkdir(e->state, 0755) == 0);
}

static void env_free(env_t *e) {
	if (e->ud) userdata_close(e->ud);
	if (e->lib) library_close(e->lib);
	if (strncmp(e->dir, "/tmp/r1fmv", 10) != 0 || strchr(e->dir, '\'')) return; /* never anything else */
	char cmd[256];
	snprintf(cmd, sizeof cmd, "chmod -R u+rwx '%s'; rm -rf '%s'", e->dir, e->dir);
	CHECK(system(cmd) == 0);
}

static bool has_rel(const env_t *e, const char *rel) {
	char p[256];
	path_in(e, rel, p, sizeof p);
	bool has;
	library_has_paths(e->lib, (const char *const[]){p}, 1, false, &has);
	return has;
}

/* The playlist at rel parsed again: exactly the one entry want (relative to the root). */
static bool lists_only(const env_t *e, const char *rel, const char *want) {
	char p[256], w[256];
	path_in(e, rel, p, sizeof p);
	path_in(e, want, w, sizeof w);
	plfile_t pl;
	bool ok = plfile_load(p, e->root, &pl) == PL_OK && pl.n == 1 && strcmp(pl.entries[0], w) == 0;
	if (!ok && pl.n) fprintf(stderr, "%s lists %s\n", rel, pl.entries[0]);
	plfile_free(&pl);
	return ok;
}

/* A folder renamed: its file in the library under the new path, the favourite and plays with it, and playlists
 * elsewhere (one with a relative entry, one with an absolute one) list it there. */
static void test_filemove_folder(void) {
	env_t e;
	env_init(&e);
	make_dir(&e, "A");
	copy_fixture(&e, "A/1.flac");
	make_dir(&e, "Playlists");
	write_text(&e, "Playlists/p.m3u8", "#EXTM3U\n../A/1.flac\n");
	char abs_entry[300];
	snprintf(abs_entry, sizeof abs_entry, "#EXTM3U\n%s/A/1.flac\n", e.root);
	write_text(&e, "Playlists/q.m3u8", abs_entry);
	if (!env_open(&e)) {
		env_free(&e);
		return;
	}
	CHECK(has_rel(&e, "A/1.flac") && library_playlist_count(e.lib) == 2);
	CHECK(userdata_set_favourite(e.ud, "A/1.flac", true, 1000));
	CHECK(userdata_played(e.ud, "A/1.flac", 1000, NULL) && userdata_played(e.ud, "A/1.flac", 1001, NULL));
	char from[256], to[256];
	path_in(&e, "A", from, sizeof from);
	path_in(&e, "B", to, sizeof to);
	CHECK(filemove_run(e.lib, e.ud, from, to, NULL, NULL, NULL) == FM_OK);
	CHECK(exists(&e, "B/1.flac") && !exists(&e, "A"));
	CHECK(has_rel(&e, "B/1.flac") && !has_rel(&e, "A/1.flac"));
	CHECK(userdata_is_favourite(e.ud, "B/1.flac") && !userdata_is_favourite(e.ud, "A/1.flac"));
	CHECK(userdata_play_count(e.ud, "B/1.flac") == 2 && userdata_play_count(e.ud, "A/1.flac") == 0);
	CHECK(lists_only(&e, "Playlists/p.m3u8", "B/1.flac"));
	CHECK(lists_only(&e, "Playlists/q.m3u8", "B/1.flac"));
	env_free(&e);
}

/* A playlist inside the folder moved: its entries outside it still resolve, written again relative to its new
 * place; one listing its own folder's track follows that too. */
static void test_filemove_playlist_inside_moved_folder(void) {
	env_t e;
	env_init(&e);
	make_dir(&e, "A");
	copy_fixture(&e, "A/1.flac");
	make_dir(&e, "Lists");
	copy_fixture(&e, "Lists/2.flac");
	write_text(&e, "Lists/p.m3u8", "#EXTM3U\n../A/1.flac\n");
	write_text(&e, "Lists/own.m3u8", "#EXTM3U\n2.flac\n");
	make_dir(&e, "X");
	make_dir(&e, "X/Y");
	if (!env_open(&e)) {
		env_free(&e);
		return;
	}
	char from[256], to[256];
	path_in(&e, "Lists", from, sizeof from);
	path_in(&e, "X/Y/Lists", to, sizeof to);
	CHECK(filemove_run(e.lib, e.ud, from, to, NULL, NULL, NULL) == FM_OK);
	CHECK(exists(&e, "X/Y/Lists/p.m3u8") && !exists(&e, "Lists"));
	CHECK(lists_only(&e, "X/Y/Lists/p.m3u8", "A/1.flac"));
	CHECK(lists_only(&e, "X/Y/Lists/own.m3u8", "X/Y/Lists/2.flac"));
	char want[256];
	path_in(&e, "X/Y/Lists/p.m3u8", want, sizeof want);
	lib_playlist_t pl[4];
	size_t n = library_playlists(e.lib, 0, 4, pl);
	bool found = false;
	for (size_t i = 0; i < n; i++) found |= strcmp(pl[i].path, want) == 0;
	CHECK(n == 2 && found);
	env_free(&e);
}

typedef struct {
	int calls;
	bool paths;
} followed_t;

static void on_followed(void *ctx, const char *old_rel, const char *new_rel, const char *const *old_ids,
						const char *const *new_ids, size_t n) {
	followed_t *f = ctx;
	(void)old_ids;
	(void)new_ids;
	(void)n;
	f->calls++;
	f->paths = strcmp(old_rel, "A/1.flac") == 0 && strcmp(new_rel, "A/one.flac") == 0;
}

/* A file renamed in its folder: a playlist beside it lists the new name. */
static void test_filemove_file(void) {
	env_t e;
	env_init(&e);
	make_dir(&e, "A");
	copy_fixture(&e, "A/1.flac");
	write_text(&e, "A/p.m3u8", "#EXTM3U\n1.flac\n");
	if (!env_open(&e)) {
		env_free(&e);
		return;
	}
	CHECK(userdata_set_favourite(e.ud, "A/1.flac", true, 1000));
	char from[256], to[256];
	path_in(&e, "A/1.flac", from, sizeof from);
	path_in(&e, "A/one.flac", to, sizeof to);
	followed_t f = {0};
	CHECK(filemove_run(e.lib, e.ud, from, to, NULL, on_followed, &f) == FM_OK);
	CHECK(f.calls == 1 && f.paths);
	CHECK(has_rel(&e, "A/one.flac") && userdata_is_favourite(e.ud, "A/one.flac"));
	CHECK(lists_only(&e, "A/p.m3u8", "A/one.flac"));
	env_free(&e);
}

/* What renamed saw when it was called. */
typedef struct {
	const env_t *e;
	int calls;
	bool args, moved_on_card, library_not_yet, playlist_not_yet;
} seen_t;

static void on_renamed(void *ctx, const char *old_abs, const char *new_abs) {
	seen_t *s = ctx;
	char from[256], to[256];
	path_in(s->e, "A", from, sizeof from);
	path_in(s->e, "B", to, sizeof to);
	s->calls++;
	s->args = strcmp(old_abs, from) == 0 && strcmp(new_abs, to) == 0;
	s->moved_on_card = exists(s->e, "B/1.flac") && !exists(s->e, "A");
	s->library_not_yet = has_rel(s->e, "A/1.flac") && !has_rel(s->e, "B/1.flac") &&
						 userdata_is_favourite(s->e->ud, "A/1.flac");
	s->playlist_not_yet = lists_only(s->e, "Playlists/p.m3u8", "A/1.flac");
}

/* renamed is called once, right after the rename and before anything follows it (what plays follows first); not at
 * all when the rename fails. */
static void test_filemove_renamed_first(void) {
	env_t e;
	env_init(&e);
	make_dir(&e, "A");
	copy_fixture(&e, "A/1.flac");
	make_dir(&e, "Playlists");
	write_text(&e, "Playlists/p.m3u8", "#EXTM3U\n../A/1.flac\n");
	if (!env_open(&e)) {
		env_free(&e);
		return;
	}
	CHECK(userdata_set_favourite(e.ud, "A/1.flac", true, 1000));
	char from[256], to[256], nowhere[256];
	path_in(&e, "A", from, sizeof from);
	path_in(&e, "B", to, sizeof to);
	path_in(&e, "missing/B", nowhere, sizeof nowhere);
	seen_t s = {.e = &e};
	CHECK(filemove_run(e.lib, e.ud, from, nowhere, on_renamed, NULL, &s) == FM_RENAME_FAILED && s.calls == 0);
	CHECK(filemove_run(e.lib, e.ud, from, to, on_renamed, NULL, &s) == FM_OK);
	CHECK(s.calls == 1 && s.args && s.moved_on_card && s.library_not_yet && s.playlist_not_yet);
	CHECK(has_rel(&e, "B/1.flac") && lists_only(&e, "Playlists/p.m3u8", "B/1.flac"));
	env_free(&e);
}

/* The rename fails (the new path's folder is missing): nothing changes. */
static void test_filemove_rename_failed(void) {
	env_t e;
	env_init(&e);
	make_dir(&e, "A");
	copy_fixture(&e, "A/1.flac");
	make_dir(&e, "Playlists");
	write_text(&e, "Playlists/p.m3u8", "#EXTM3U\n../A/1.flac\n");
	if (!env_open(&e)) {
		env_free(&e);
		return;
	}
	CHECK(userdata_set_favourite(e.ud, "A/1.flac", true, 1000));
	CHECK(userdata_played(e.ud, "A/1.flac", 1000, NULL));
	char from[256], to[256];
	path_in(&e, "A", from, sizeof from);
	path_in(&e, "missing/B", to, sizeof to);
	CHECK(filemove_run(e.lib, e.ud, from, to, NULL, NULL, NULL) == FM_RENAME_FAILED);
	CHECK(exists(&e, "A/1.flac") && has_rel(&e, "A/1.flac"));
	CHECK(userdata_is_favourite(e.ud, "A/1.flac") && userdata_play_count(e.ud, "A/1.flac") == 1);
	CHECK(lists_only(&e, "Playlists/p.m3u8", "A/1.flac"));
	env_free(&e);
}

/* The two-step rename: through ".<name>.koto-renaming" to the new spelling, leaving no temporary name; refused when
 * that name is taken; the second step failing puts the first back. */
static void test_filemove_two_step(void) {
	env_t e;
	env_init(&e);
	make_dir(&e, "A");
	write_text(&e, "A/Song.flac", "x");
	make_dir(&e, "A/D");
	write_text(&e, "A/D/in", "y");
	write_text(&e, "A/x", "z");
	char from[256], to[256], dir[256], x[256];
	path_in(&e, "A/Song.flac", from, sizeof from);
	path_in(&e, "A/song.flac", to, sizeof to);
	path_in(&e, "A/D", dir, sizeof dir);
	path_in(&e, "A/x", x, sizeof x);
	CHECK(filemove_listed(from) && !filemove_listed(to));
	write_text(&e, "A/.song.flac.koto-renaming", "in the way");
	CHECK(!filemove_rename_two_step(from, to));
	CHECK(exists(&e, "A/Song.flac") && !exists(&e, "A/song.flac"));
	char temp[256];
	path_in(&e, "A/.song.flac.koto-renaming", temp, sizeof temp);
	CHECK(unlink(temp) == 0);
	CHECK(filemove_rename_two_step(from, to));
	CHECK(filemove_listed(to) && !filemove_listed(from) && !exists(&e, "A/.song.flac.koto-renaming"));
	/* A file onto a folder: the second step fails, and the file is back under its own name. */
	CHECK(!filemove_rename_two_step(x, dir));
	CHECK(exists(&e, "A/x") && exists(&e, "A/D/in") && !exists(&e, "A/.D.koto-renaming"));
	env_free(&e);
}

/* The card's rename(2): a lookup ignores case, so a change of case alone finds the file it renames, and the rename
 * says yes having changed nothing. */
static int card_rename(const char *from, const char *to) {
	return strcasecmp(from, to) == 0 ? 0 : rename(from, to);
}

static int calls_renamed;

static void count_renamed(void *ctx, const char *old_abs, const char *new_abs) {
	(void)ctx, (void)old_abs, (void)new_abs;
	calls_renamed++;
}

/* A rename the card said yes to without making it (the new spelling is not in the folder's listing) is a failed one:
 * nothing follows. Two names of one file (a hard link here) go through the temporary name: when the second step
 * leaves it there (the names stay one file), the first is put back and nothing follows either. */
static void test_filemove_unmade_rename_fails(void) {
	env_t e;
	env_init(&e);
	make_dir(&e, "A");
	copy_fixture(&e, "A/Song.flac");
	if (!env_open(&e)) {
		env_free(&e);
		return;
	}
	CHECK(userdata_set_favourite(e.ud, "A/Song.flac", true, 1000));
	char from[256], to[256], link_to[256];
	path_in(&e, "A/Song.flac", from, sizeof from);
	path_in(&e, "A/song.flac", to, sizeof to);
	path_in(&e, "A/one.flac", link_to, sizeof link_to);
	calls_renamed = 0;
	filemove_rename_fn_for_test(card_rename);
	CHECK(filemove_run(e.lib, e.ud, from, to, count_renamed, NULL, NULL) == FM_RENAME_FAILED);
	filemove_rename_fn_for_test(NULL);
	CHECK(calls_renamed == 0 && filemove_listed(from) && !exists(&e, "A/song.flac"));
	CHECK(has_rel(&e, "A/Song.flac") && !has_rel(&e, "A/song.flac"));
	CHECK(userdata_is_favourite(e.ud, "A/Song.flac") && !userdata_is_favourite(e.ud, "A/song.flac"));

	CHECK(link(from, link_to) == 0);
	CHECK(filemove_run(e.lib, e.ud, from, link_to, count_renamed, NULL, NULL) == FM_RENAME_FAILED);
	CHECK(calls_renamed == 0 && exists(&e, "A/Song.flac") && exists(&e, "A/one.flac"));
	CHECK(!exists(&e, "A/.one.flac.koto-renaming"));
	CHECK(has_rel(&e, "A/Song.flac") && userdata_is_favourite(e.ud, "A/Song.flac"));

	/* A change of case the file system makes: it follows. */
	CHECK(filemove_run(e.lib, e.ud, from, to, count_renamed, NULL, NULL) == FM_OK);
	CHECK(calls_renamed == 1 && filemove_listed(to) && has_rel(&e, "A/song.flac"));
	CHECK(userdata_is_favourite(e.ud, "A/song.flac"));
	env_free(&e);
}

/* As a computer moves it: koto is not told. */
static void move_outside(const env_t *e, const char *from, const char *to) {
	char a[256], b[256];
	path_in(e, from, a, sizeof a);
	path_in(e, to, b, sizeof b);
	CHECK(rename(a, b) == 0);
}

static size_t followed_ids;
static void count_followed(void *ctx, const char *old_rel, const char *new_rel, const char *const *old_ids,
						   const char *const *new_ids, size_t n) {
	(void)ctx;
	(void)old_ids;
	(void)new_ids;
	CHECK(strcmp(old_rel, "/") == 0 && strcmp(new_rel, "/") == 0);
	followed_ids += n;
}

/* Files moved and renamed on a computer: the next scan finds them, and user.db follows once. A file deleted, with
 * nothing like it on the card, keeps its rows where they are. */
static void test_filemove_follow_scan(void) {
	env_t e;
	env_init(&e);
	make_dir(&e, "A");
	make_dir(&e, "Audiobooks");
	copy_from(&e, SONG1, "A/1.m4a");
	copy_from(&e, SONG2, "A/2.m4a");
	copy_from(&e, SONG3, "A/3.m4a");
	copy_from(&e, BOOK3, "Audiobooks/b.m4b");
	if (!env_open(&e)) {
		env_free(&e);
		return;
	}
	CHECK(!filemove_follow_scan(e.lib, e.ud, NULL, NULL));
	CHECK(userdata_set_favourite(e.ud, "A/1.m4a", true, 1000) && userdata_set_favourite(e.ud, "A/3.m4a", true, 1001));
	for (int i = 0; i < 3; i++) CHECK(userdata_played(e.ud, "A/1.m4a", 1000 + i, NULL));
	CHECK(userdata_played(e.ud, "A/2.m4a", 1000, NULL));
	userdata_book_t b = {.file = "Audiobooks/b.m4b", .pos_ms = 123, .played_at = 5};
	CHECK(userdata_book_put(e.ud, "Audiobooks/b.m4b", &b));
	CHECK(userdata_bookmark_add(e.ud, "Audiobooks/b.m4b", "Audiobooks/b.m4b", 10, 1));

	make_dir(&e, "B");
	move_outside(&e, "A/1.m4a", "B/01 new name.m4a");
	move_outside(&e, "A/2.m4a", "B/2.m4a");
	move_outside(&e, "Audiobooks/b.m4b", "Audiobooks/c.m4b");
	char gone[256];
	path_in(&e, "A/3.m4a", gone, sizeof gone);
	CHECK(unlink(gone) == 0);
	CHECK(scan(e.lib));
	/* Played at its new path before user.db followed: the plays add up. */
	CHECK(userdata_played(e.ud, "B/2.m4a", time(NULL), NULL));
	CHECK(filemove_follow_scan(e.lib, e.ud, NULL, NULL));
	CHECK(userdata_is_favourite(e.ud, "B/01 new name.m4a") && !userdata_is_favourite(e.ud, "A/1.m4a"));
	CHECK(userdata_play_count(e.ud, "B/01 new name.m4a") == 3 && userdata_play_count(e.ud, "A/1.m4a") == 0);
	CHECK(userdata_play_count(e.ud, "B/2.m4a") == 2);
	CHECK(userdata_is_favourite(e.ud, "A/3.m4a"));
	userdata_book_t got;
	CHECK(userdata_book_get(e.ud, "Audiobooks/c.m4b", &got) && got.pos_ms == 123 &&
		  strcmp(got.file, "Audiobooks/c.m4b") == 0);
	CHECK(!userdata_book_get(e.ud, "Audiobooks/b.m4b", &got));
	CHECK(!filemove_follow_scan(e.lib, e.ud, NULL, NULL)); /* taken */
	CHECK(scan(e.lib) && !filemove_follow_scan(e.lib, e.ud, NULL, NULL));
	CHECK(userdata_play_count(e.ud, "B/2.m4a") == 2);
	env_free(&e);
}

/* Copies of one file: followed when only one is gone and only one new, else not at all. */
static void test_filemove_follow_copies(void) {
	env_t e;
	env_init(&e);
	make_dir(&e, "A");
	make_dir(&e, "B");
	copy_from(&e, SONG1, "A/one.m4a");
	copy_from(&e, SONG1, "A/copy.m4a");
	if (!env_open(&e)) {
		env_free(&e);
		return;
	}
	CHECK(userdata_set_favourite(e.ud, "A/one.m4a", true, 1000));
	move_outside(&e, "A/one.m4a", "B/one.m4a");
	CHECK(scan(e.lib) && filemove_follow_scan(e.lib, e.ud, NULL, NULL));
	CHECK(userdata_is_favourite(e.ud, "B/one.m4a") && !userdata_is_favourite(e.ud, "A/copy.m4a"));
	move_outside(&e, "B/one.m4a", "B/p.m4a");
	move_outside(&e, "A/copy.m4a", "B/q.m4a");
	CHECK(scan(e.lib) && !filemove_follow_scan(e.lib, e.ud, NULL, NULL));
	CHECK(userdata_is_favourite(e.ud, "B/one.m4a"));
	env_free(&e);
}

/* Untagged files (title from the file name): folder moves keep the same file name and follow (their folder album too),
 * renames do not. Two different untagged files with equal size, length and mtime do not pass a favourite on. */
static void test_filemove_follow_untagged(void) {
	env_t e;
	env_init(&e);
	make_dir(&e, "Tape");
	copy_from(&e, "build/fixtures/mono_s16_44k.wav", "Tape/x.wav");
	if (!env_open(&e)) {
		env_free(&e);
		return;
	}
	lib_album_t al;
	char id[512], now[512];
	CHECK(library_albums(e.lib, NULL, 0, 1, &al) == 1 && library_album_identity(e.lib, al.id, id, sizeof id));
	CHECK(userdata_set_favourite_album(e.ud, id, true, 1) && userdata_set_favourite(e.ud, "Tape/x.wav", true, 1));
	move_outside(&e, "Tape", "Reel");
	followed_ids = 0;
	CHECK(scan(e.lib) && filemove_follow_scan(e.lib, e.ud, count_followed, NULL));
	CHECK(followed_ids == 1 && userdata_is_favourite(e.ud, "Reel/x.wav") && !userdata_is_favourite(e.ud, "Tape/x.wav"));
	CHECK(library_albums(e.lib, NULL, 0, 1, &al) == 1 && library_album_identity(e.lib, al.id, now, sizeof now));
	CHECK(strcmp(id, now) != 0 && userdata_is_favourite_album(e.ud, now) && !userdata_is_favourite_album(e.ud, id));

	/* Renamed untagged file: not followed. */
	move_outside(&e, "Reel/x.wav", "Reel/y.wav");
	CHECK(scan(e.lib) && !filemove_follow_scan(e.lib, e.ud, NULL, NULL));
	CHECK(userdata_is_favourite(e.ud, "Reel/x.wav") && !userdata_is_favourite(e.ud, "Reel/y.wav"));

	/* A different untagged file with equal size, length and mtime under another name: not followed. */
	char p[256], cmd[600];
	path_in(&e, "Reel/y.wav", p, sizeof p);
	snprintf(cmd, sizeof cmd, "touch -d @1700000000 '%s'", p);
	CHECK(system(cmd) == 0 && scan(e.lib));
	CHECK(userdata_set_favourite(e.ud, "Reel/y.wav", true, 10));
	CHECK(unlink(p) == 0);
	copy_from(&e, "build/fixtures/mono_s16_44k.wav", "Reel/z.wav");
	path_in(&e, "Reel/z.wav", p, sizeof p);
	snprintf(cmd, sizeof cmd, "touch -d @1700000000 '%s'", p);
	CHECK(system(cmd) == 0 && scan(e.lib) && !filemove_follow_scan(e.lib, e.ud, NULL, NULL));
	CHECK(userdata_is_favourite(e.ud, "Reel/y.wav") && !userdata_is_favourite(e.ud, "Reel/z.wav"));
	env_free(&e);
}

/* Playlists follow a scan's moves, but for an entry whose file is there (another's, come since): it means that. */
static void test_filemove_follow_playlists(void) {
	env_t e;
	env_init(&e);
	make_dir(&e, "A");
	make_dir(&e, "B");
	make_dir(&e, "Playlists");
	copy_from(&e, SONG1, "A/1.m4a");
	copy_from(&e, SONG2, "A/2.m4a");
	write_text(&e, "Playlists/one.m3u8", "#EXTM3U\n#EXTINF:1,x\n../A/1.m4a\n");
	write_text(&e, "Playlists/two.m3u8", "../A/2.m4a\n");
	if (!env_open(&e)) {
		env_free(&e);
		return;
	}
	move_outside(&e, "A/1.m4a", "B/new.m4a");
	move_outside(&e, "A/2.m4a", "B/2.m4a");
	CHECK(scan(e.lib));
	copy_from(&e, SONG2, "A/2.m4a");
	CHECK(filemove_follow_scan(e.lib, e.ud, NULL, NULL));
	CHECK(lists_only(&e, "Playlists/one.m3u8", "B/new.m4a"));
	CHECK(lists_only(&e, "Playlists/two.m3u8", "A/2.m4a"));
	CHECK(!exists(&e, "Playlists/one.m3u8.koto-old") && !exists(&e, "Playlists/one.m3u8.tmp"));
	env_free(&e);
}

/* user.db's favourite and plays of rel. */
static bool has_history(const env_t *e, const char *rel, bool fav, int plays) {
	bool f = userdata_is_favourite(e->ud, rel);
	int n = (int)userdata_play_count(e->ud, rel);
	if (f != fav || n != plays) fprintf(stderr, "%s: favourite %d, %d plays\n", rel, f, n);
	return f == fav && n == plays;
}

static void give_history(const env_t *e, const char *rel, bool fav, int plays) {
	if (fav) CHECK(userdata_set_favourite(e->ud, rel, true, 1000));
	for (int i = 0; i < plays; i++) CHECK(userdata_played(e->ud, rel, 1000 + i, NULL));
}

static bool reads(const env_t *e, const char *rel, const char *want) {
	char p[256], text[1024] = "";
	path_in(e, rel, p, sizeof p);
	FILE *f = fopen(p, "rb");
	size_t n = f ? fread(text, 1, sizeof text - 1, f) : 0;
	if (f) fclose(f);
	text[n] = '\0';
	if (strcmp(text, want) != 0) fprintf(stderr, "%s: %s\n", rel, text);
	return strcmp(text, want) == 0;
}

static bool follow(const env_t *e) {
	return filemove_follow_scan(e->lib, e->ud, NULL, NULL);
}

static void remove_file(const env_t *e, const char *rel) {
	char p[256];
	path_in(e, rel, p, sizeof p);
	CHECK(unlink(p) == 0);
}

static void sql(const char *db, const char *text) {
	sqlite3 *c = NULL;
	char *err = NULL;
	CHECK(sqlite3_open_v2(db, &c, SQLITE_OPEN_READWRITE, NULL) == SQLITE_OK);
	sqlite3_busy_timeout(c, 1000);
	if (sqlite3_exec(c, text, NULL, NULL, &err) != SQLITE_OK) {
		fprintf(stderr, "%s: %s\n", text, err);
		CHECK(!"sql");
	}
	sqlite3_free(err);
	sqlite3_close(c);
}

#define ALBUM(n) "build/fixtures/album_" #n ".flac"
#define LIST "Playlists/p.m3u8"

/* tagged.flac at rel with its tags changed by perl's edit, none changing its size, and its mtime. */
static void put_tagged(const env_t *e, const char *rel, const char *edit, long mtime) {
	char p[256], cmd[700];
	copy_from(e, "build/fixtures/tagged.flac", rel);
	path_in(e, rel, p, sizeof p);
	snprintf(cmd, sizeof cmd, "perl -pi -e '%s' '%s' && touch -d @%ld '%s'", edit, p, mtime, p);
	CHECK(system(cmd) == 0);
}
#define TITLE_ONLY "s/ARTIST=/ARTISX=/g; s/ALBUM=/ALBUX=/g;"
#define OTHER_SONG "s/((?:TITLE|ARTIST|ALBUM)=)./${1}X/g;"

/* A scan cut short once it has stored rel. */
static void put_only(const env_t *e, const char *rel) {
	library_writer_t *w = library_writer_open(e->lib);
	uint32_t id = w ? library_writer_new_scan_id(w) : 0;
	char p[256], err[128];
	struct stat st;
	media_tags_t t;
	path_in(e, rel, p, sizeof p);
	CHECK(id && stat(p, &st) == 0 && tags_read(p, &t, err, sizeof err));
	CHECK(library_writer_put(w, rel, st.st_mtime, st.st_size, &t, id));
	library_writer_close(w);
}

static bool nothing_waits(const env_t *e) {
	lib_moves_t m;
	bool any = library_moves(e->lib, &m);
	if (any) library_moves_free(&m);
	return !any;
}

static bool album_id_in(const env_t *e, const char *folder, char *out, size_t cap) {
	lib_album_t al[8];
	size_t n = library_albums(e->lib, NULL, 0, 8, al);
	for (size_t i = 0; i < n; i++)
		if (library_album_identity(e->lib, al[i].id, out, cap) && strstr(out, folder)) return true;
	return false;
}

static int rename_in_files(const env_t *e, const char *from, const char *to) {
	char a[256], b[256];
	path_in(e, from, a, sizeof a);
	path_in(e, to, b, sizeof b);
	return (int)filemove_run(e->lib, e->ud, a, b, NULL, NULL, NULL);
}

/* Paths that change hands, songs renumbered or swapped, are not followed: what koto has stays with the path, nothing is
 * taken away, and playlists (which the computer may have put right already) stay byte for byte. */
static void test_filemove_follow_renumbered(void) {
	for (int k = 0; k < 6; k++) {
		static const char list[] = "#EXTM3U\n#EXTINF:1,one\n#keep me\n../01.flac\n#EXTINF:1,two\n../02.m4a\n../03.m4a\n";
		env_t e;
		env_init(&e);
		make_dir(&e, "Playlists");
		make_dir(&e, "Best");
		put_tagged(&e, "01.flac", "", 1700000000);
		copy_from(&e, SONG2, "02.m4a");
		copy_from(&e, SONG3, "03.m4a");
		if (k == 4) copy_from(&e, "build/fixtures/tagged.flac", "Best/01.flac");
		write_text(&e, LIST, list);
		if (env_open(&e)) {
			give_history(&e, "01.flac", true, 9);
			give_history(&e, "02.m4a", false, 2);
			give_history(&e, "03.m4a", true, 4);
			if (k == 0) { /* 01 deleted, the others moved up */
				remove_file(&e, "01.flac");
				move_outside(&e, "02.m4a", "01.flac");
				move_outside(&e, "03.m4a", "02.m4a");
			} else if (k == 1) { /* all moved down */
				move_outside(&e, "03.m4a", "04.m4a");
				move_outside(&e, "02.m4a", "03.m4a");
				move_outside(&e, "01.flac", "02.m4a");
			} else if (k == 2) { /* two swapped, one with another title */
				remove_file(&e, "01.flac");
				move_outside(&e, "02.m4a", "01.flac");
				put_tagged(&e, "02.m4a", "s/(TITLE=)./${1}X/", 1700009000);
			} else if (k == 3) { /* 01 moved and copied, 02 in its place */
				copy_from(&e, "build/fixtures/tagged.flac", "D.flac");
				move_outside(&e, "01.flac", "C.flac");
				move_outside(&e, "02.m4a", "01.flac");
			} else if (k == 4) { /* 01 deleted, with an old copy elsewhere */
				remove_file(&e, "01.flac");
				move_outside(&e, "02.m4a", "01.flac");
			} else { /* two swapped */
				move_outside(&e, "01.flac", "x");
				move_outside(&e, "02.m4a", "01.flac");
				move_outside(&e, "x", "02.m4a");
			}
			CHECK(scan(e.lib) && !follow(&e) && nothing_waits(&e));
			CHECK(has_history(&e, "01.flac", true, 9) && has_history(&e, "02.m4a", false, 2) && has_history(&e, "03.m4a", true, 4));
			CHECK(reads(&e, LIST, list));
		}
		env_free(&e);
	}
}

static bool bookmarks_are(const env_t *e, const char *key, int n, int pos);

/* Moving onto a path that already has history combines both: favourites kept with the newer time, play counts added
 * with the newer last time, play_log kept, book places keeping the newer one with listening time added, and bookmarks
 * kept. Never discards history. */
static void test_filemove_follow_combined(void) {
	for (int k = 0; k < 2; k++) {
		env_t e;
		env_init(&e);
		make_dir(&e, "Playlists");
		make_dir(&e, "Audiobooks");
		make_dir(&e, "Tape");
		make_dir(&e, "Reel");
		copy_from(&e, SONG1, "01.m4a");
		copy_from(&e, SONG2, "02.m4a");
		copy_from(&e, BOOK1, "Audiobooks/a.m4a");
		copy_from(&e, BOOK3, "Audiobooks/b.m4b");
		copy_from(&e, "build/fixtures/mono_s16_44k.wav", "Tape/x.wav");
		copy_from(&e, "build/fixtures/book_whole.wav", "Reel/own.wav");
		write_text(&e, LIST, "#EXTINF:1,one\n#keep me\n../01.m4a\n#EXTINF:1,two\n../02.m4a\n");
		if (env_open(&e)) {
			char udb[160], tape[512], reel[512];
			snprintf(udb, sizeof udb, "%s/user.db", e.state);
			CHECK(album_id_in(&e, "Tape", tape, sizeof tape) && album_id_in(&e, "Reel", reel, sizeof reel));
			/* k == 0: occupied path (01, b, Tape) has newer times; k == 1: moved song (02, a, Reel) has newer times. */
			int64_t t_old = 2000, t_new = 5000;
			if (k == 0) {
				CHECK(userdata_set_favourite(e.ud, "02.m4a", false, 0));
				CHECK(userdata_set_favourite(e.ud, "01.m4a", true, t_new));
				CHECK(userdata_set_favourite_album(e.ud, reel, true, t_old));
				CHECK(userdata_set_favourite_album(e.ud, tape, true, t_new));
			} else {
				CHECK(userdata_set_favourite(e.ud, "01.m4a", true, t_old));
				CHECK(userdata_set_favourite(e.ud, "02.m4a", true, t_new));
				CHECK(userdata_set_favourite_album(e.ud, tape, true, t_old));
				CHECK(userdata_set_favourite_album(e.ud, reel, true, t_new));
			}
			for (int i = 0; i < 3; i++) CHECK(userdata_played(e.ud, "01.m4a", k == 0 ? t_new + i : t_old + i, NULL));
			for (int i = 0; i < 2; i++) CHECK(userdata_played(e.ud, "02.m4a", k == 0 ? t_old + i : t_new + i, NULL));
			sql(udb, "INSERT INTO play_log(at, day, path, title, artist, album, album_identity, duration_ms) VALUES"
					 " (1, '2026-01-01', '01.m4a', 'one', '', '', '', 1), (2, '2026-01-01', '02.m4a', 'two', '', '', '', 1)");
			userdata_book_t ba = {.file = "Audiobooks/a.m4a", .pos_ms = 500, .paused_at = 50, .played_at = k == 0 ? t_old : t_new},
							bb = {.file = "Audiobooks/b.m4b", .pos_ms = 100, .paused_at = 10, .played_at = k == 0 ? t_new : t_old};
			if (k == 0) {
				CHECK(userdata_book_put(e.ud, "Audiobooks/a.m4a", &ba));
				CHECK(userdata_book_put(e.ud, "Audiobooks/b.m4b", &bb));
			} else {
				CHECK(userdata_book_put(e.ud, "Audiobooks/b.m4b", &bb));
				CHECK(userdata_book_put(e.ud, "Audiobooks/a.m4a", &ba));
			}
			CHECK(userdata_listen_add(e.ud, "2026-01-01", LISTEN_BOOK, 300, "Audiobooks/a.m4a"));
			CHECK(userdata_listen_add(e.ud, "2026-01-01", LISTEN_BOOK, 200, "Audiobooks/b.m4b"));
			CHECK(userdata_bookmark_add(e.ud, "Audiobooks/a.m4a", "Audiobooks/a.m4a", 40, 1));
			CHECK(userdata_bookmark_add(e.ud, "Audiobooks/b.m4b", "Audiobooks/b.m4b", 80, 2));

			remove_file(&e, "01.m4a");
			remove_file(&e, "Audiobooks/b.m4b");
			remove_file(&e, "Tape/x.wav");
			CHECK(scan(e.lib) && !follow(&e));

			move_outside(&e, "02.m4a", "01.m4a");
			move_outside(&e, "Audiobooks/a.m4a", "Audiobooks/b.m4b");
			move_outside(&e, "Reel/own.wav", "Tape/own.wav");
			CHECK(scan(e.lib) && follow(&e));

			CHECK(has_history(&e, "01.m4a", true, 5) && has_history(&e, "02.m4a", false, 0));
			CHECK(userdata_is_favourite_album(e.ud, tape) && !userdata_is_favourite_album(e.ud, reel));
			CHECK(reads(&e, LIST, "#keep me\n#EXTINF:1,two\n../01.m4a\n"));
			sql(udb, "CREATE TEMP TABLE t(ok CHECK(ok));"
					 "INSERT INTO t SELECT added >= 5000 FROM favourites WHERE path = '01.m4a';"
					 "INSERT INTO t SELECT last >= 5001 FROM plays WHERE path = '01.m4a';"
					 "INSERT INTO t SELECT count(*) = 2 FROM play_log WHERE path = '01.m4a';"
					 "INSERT INTO t SELECT added >= 5000 FROM favourite_albums");
			userdata_book_t got;
			CHECK(!userdata_book_get(e.ud, "Audiobooks/a.m4a", &got));
			CHECK(userdata_book_get(e.ud, "Audiobooks/b.m4b", &got) && strcmp(got.file, "Audiobooks/b.m4b") == 0);
			CHECK(got.pos_ms == (k == 0 ? 100u : 500u) && got.played_at >= 5000);
			CHECK(userdata_book_listened(e.ud, "Audiobooks/b.m4b") == 500);
			CHECK(bookmarks_are(&e, "Audiobooks/b.m4b", 2, 80));
		}
		env_free(&e);
	}
}

/* The moves come again (a power cut, or a busy library.db, before they were taken): nothing is followed twice. */
static void test_filemove_follow_again(void) {
	env_t e;
	env_init(&e);
	make_dir(&e, "Playlists");
	copy_from(&e, SONG1, "01.m4a");
	copy_from(&e, SONG2, "02.m4a");
	write_text(&e, LIST, "../01.m4a\n../02.m4a\n");
	if (env_open(&e)) {
		char dir[256];
		path_in(&e, "Playlists", dir, sizeof dir);
		give_history(&e, "01.m4a", true, 1);
		give_history(&e, "02.m4a", false, 5);
		move_outside(&e, "02.m4a", "03.m4a");
		move_outside(&e, "01.m4a", "04.m4a");
		CHECK(scan(e.lib));
		sql(e.db, "CREATE TABLE kept AS SELECT * FROM moves");
		CHECK(follow(&e));
		for (int k = 0; k < 2; k++) {
			sql(e.db, "INSERT INTO moves SELECT * FROM kept");
			CHECK(!follow(&e) && nothing_waits(&e));
			CHECK(has_history(&e, "04.m4a", true, 1) && has_history(&e, "03.m4a", false, 5));
			CHECK(reads(&e, LIST, "../04.m4a\n../03.m4a\n"));
		}
		if (geteuid() != 0) {
			/* Another move afterwards, the first playlist try failing: user.db follows once, playlist on retry. */
			move_outside(&e, "04.m4a", "05.m4a");
			CHECK(scan(e.lib) && chmod(dir, 0555) == 0);
			CHECK(follow(&e) && chmod(dir, 0755) == 0);
			CHECK(!follow(&e) && nothing_waits(&e) && has_history(&e, "05.m4a", true, 1));
			CHECK(reads(&e, LIST, "../05.m4a\n../03.m4a\n"));
		}
	}
	env_free(&e);
}

/* Only the latest scan's moves wait: an unchanged scan keeps a waiting batch, while a scan that finds new moves
 * replaces it (an unwritable playlist misses the replaced batch, and catches up with the new one). */
static void test_filemove_follow_replace_waiting(void) {
	if (geteuid() == 0) return;
	env_t e;
	env_init(&e);
	make_dir(&e, "Playlists");
	copy_from(&e, SONG1, "a.m4a");
	copy_from(&e, SONG2, "x.m4a");
	write_text(&e, LIST, "../a.m4a\n../x.m4a\n");
	if (env_open(&e)) {
		char dir[256];
		path_in(&e, "Playlists", dir, sizeof dir);
		give_history(&e, "a.m4a", true, 2);
		give_history(&e, "x.m4a", true, 4);
		move_outside(&e, "a.m4a", "b.m4a");
		CHECK(scan(e.lib) && chmod(dir, 0555) == 0);
		CHECK(follow(&e) && !nothing_waits(&e));
		CHECK(has_history(&e, "b.m4a", true, 2) && reads(&e, LIST, "../a.m4a\n../x.m4a\n"));

		/* An unchanged scan leaves the waiting batch intact. */
		CHECK(scan(e.lib) && !follow(&e) && !nothing_waits(&e));

		/* A scan that finds new moves replaces the waiting batch. */
		move_outside(&e, "x.m4a", "y.m4a");
		CHECK(scan(e.lib) && follow(&e) && !nothing_waits(&e));
		CHECK(has_history(&e, "y.m4a", true, 4) && has_history(&e, "b.m4a", true, 2));
		CHECK(chmod(dir, 0755) == 0 && !follow(&e) && nothing_waits(&e));
		CHECK(reads(&e, LIST, "../a.m4a\n../y.m4a\n"));
	}
	env_free(&e);
}

/* An unchanged scan (and a repeat follow of an already-applied batch) does not write user.db. */
static void test_filemove_follow_unchanged_no_write(void) {
	env_t e;
	env_init(&e);
	make_dir(&e, "Playlists");
	copy_from(&e, SONG1, "a.m4a");
	write_text(&e, LIST, "../a.m4a\n");
	if (env_open(&e)) {
		char udb[160], wal[180], cmd[600];
		snprintf(udb, sizeof udb, "%s/user.db", e.state);
		snprintf(wal, sizeof wal, "%s/user.db-wal", e.state);
		give_history(&e, "a.m4a", true, 2);
		/* Close and reopen so the WAL is checkpointed and file mtimes can be pinned cleanly. */
		userdata_close(e.ud);
		e.ud = userdata_open(e.state, NULL);
		CHECK(e.ud != NULL);
		snprintf(cmd, sizeof cmd, "touch -d @1700000000 '%s'", udb);
		CHECK(system(cmd) == 0);
		struct stat before_db = {0}, after_db = {0}, before_wal = {0}, after_wal = {0};
		CHECK(stat(udb, &before_db) == 0);
		bool had_wal = stat(wal, &before_wal) == 0;
		if (had_wal) {
			snprintf(cmd, sizeof cmd, "touch -d @1700000000 '%s'", wal);
			CHECK(system(cmd) == 0 && stat(wal, &before_wal) == 0);
		}
		CHECK(scan(e.lib) && !follow(&e));
		CHECK(stat(udb, &after_db) == 0 && after_db.st_mtime == before_db.st_mtime && after_db.st_size == before_db.st_size);
		bool has_wal = stat(wal, &after_wal) == 0;
		CHECK(has_wal == had_wal && (!has_wal || (after_wal.st_mtime == before_wal.st_mtime && after_wal.st_size == before_wal.st_size)));

		/* Repeat follow of a batch waiting only on an unwritable playlist also leaves user.db unwritten. */
		if (geteuid() != 0) {
			char pdir[256];
			path_in(&e, "Playlists", pdir, sizeof pdir);
			move_outside(&e, "a.m4a", "b.m4a");
			CHECK(scan(e.lib) && chmod(pdir, 0555) == 0 && follow(&e) && !nothing_waits(&e));
			userdata_close(e.ud);
			e.ud = userdata_open(e.state, NULL);
			CHECK(e.ud != NULL);
			snprintf(cmd, sizeof cmd, "touch -d @1700000000 '%s'", udb);
			CHECK(system(cmd) == 0 && stat(udb, &before_db) == 0);
			had_wal = stat(wal, &before_wal) == 0;
			if (had_wal) {
				snprintf(cmd, sizeof cmd, "touch -d @1700000000 '%s'", wal);
				CHECK(system(cmd) == 0 && stat(wal, &before_wal) == 0);
			}
			CHECK(chmod(pdir, 0755) == 0 && !follow(&e) && nothing_waits(&e));
			CHECK(stat(udb, &after_db) == 0 && after_db.st_mtime == before_db.st_mtime && after_db.st_size == before_db.st_size);
			has_wal = stat(wal, &after_wal) == 0;
			CHECK(has_wal == had_wal && (!has_wal || (after_wal.st_mtime == before_wal.st_mtime && after_wal.st_size == before_wal.st_size)));
			CHECK(lists_only(&e, LIST, "b.m4a"));
		}
	}
	env_free(&e);
}

/* A path used again by another file across scans (followed between scans). */
static void test_filemove_follow_path_reused(void) {
	env_t e;
	env_init(&e);
	copy_from(&e, SONG1, "a.m4a");
	copy_from(&e, SONG2, "d.m4a");
	if (env_open(&e)) {
		give_history(&e, "a.m4a", true, 3);
		give_history(&e, "d.m4a", true, 10);
		move_outside(&e, "a.m4a", "b.m4a");
		CHECK(scan(e.lib) && follow(&e));
		move_outside(&e, "d.m4a", "a.m4a");
		CHECK(scan(e.lib) && follow(&e));
		CHECK(has_history(&e, "a.m4a", true, 10) && has_history(&e, "b.m4a", true, 3) && has_history(&e, "d.m4a", false, 0));
	}
	env_free(&e);

	env_init(&e);
	copy_from(&e, SONG1, "a.m4a");
	if (env_open(&e)) {
		give_history(&e, "a.m4a", true, 3);
		move_outside(&e, "a.m4a", "b.m4a");
		CHECK(scan(e.lib) && follow(&e));
		copy_from(&e, SONG2, "a.m4a");
		CHECK(scan(e.lib) && !follow(&e));
		move_outside(&e, "b.m4a", "c.m4a");
		move_outside(&e, "a.m4a", "d.m4a");
		CHECK(scan(e.lib) && follow(&e));
		CHECK(has_history(&e, "c.m4a", true, 3) && has_history(&e, "d.m4a", false, 0));
	}
	env_free(&e);
}

/* A scan cut short after it stored the new files: the next one still knows them for new. */
static void test_filemove_follow_scan_cut_short(void) {
	env_t e;
	env_init(&e);
	copy_from(&e, SONG1, "01.m4a");
	copy_from(&e, SONG2, "02.m4a");
	if (env_open(&e)) {
		give_history(&e, "01.m4a", true, 1);
		give_history(&e, "02.m4a", false, 5);
		move_outside(&e, "02.m4a", "03.m4a");
		move_outside(&e, "01.m4a", "04.m4a");
		put_only(&e, "03.m4a");
		put_only(&e, "04.m4a");
		CHECK(scan(e.lib) && follow(&e));
		CHECK(has_history(&e, "04.m4a", true, 1) && has_history(&e, "03.m4a", false, 5));
	}
	env_free(&e);
}

/* A copy that was there all along does not take a renamed file's place, nor a deleted one's. */
static void test_filemove_follow_old_copy(void) {
	env_t e;
	env_init(&e);
	make_dir(&e, "A");
	make_dir(&e, "Best");
	make_dir(&e, "New");
	copy_from(&e, SONG1, "A/01.m4a");
	copy_from(&e, SONG1, "Best/01.m4a");
	if (env_open(&e)) {
		give_history(&e, "A/01.m4a", true, 7);
		move_outside(&e, "A/01.m4a", "A/01 - Intro.m4a");
		CHECK(scan(e.lib) && follow(&e));
		CHECK(has_history(&e, "A/01 - Intro.m4a", true, 7) && has_history(&e, "Best/01.m4a", false, 0));
		move_outside(&e, "A/01 - Intro.m4a", "New/01.m4a");
		CHECK(scan(e.lib) && follow(&e) && has_history(&e, "New/01.m4a", true, 7));
		remove_file(&e, "New/01.m4a");
		CHECK(scan(e.lib) && !follow(&e) && has_history(&e, "Best/01.m4a", false, 0) && has_history(&e, "New/01.m4a", true, 7));
	}
	env_free(&e);
}

/* A length is an estimate for some files, which a newer koto may make otherwise: it does not tell files apart. */
static void test_filemove_follow_other_length(void) {
	env_t e;
	env_init(&e);
	copy_from(&e, SONG1, "1.m4a");
	if (env_open(&e)) {
		give_history(&e, "1.m4a", true, 4);
		sql(e.db, "UPDATE tracks SET duration_ms = duration_ms + 5000");
		move_outside(&e, "1.m4a", "2.m4a");
		CHECK(scan(e.lib) && follow(&e) && has_history(&e, "2.m4a", true, 4));
	}
	env_free(&e);
}

/* Tagged anew where it is, with a copy as it was made elsewhere: it has not moved. */
static void test_filemove_follow_retagged(void) {
	env_t e;
	env_init(&e);
	copy_from(&e, "build/fixtures/tagged.flac", "1.flac");
	if (env_open(&e)) {
		give_history(&e, "1.flac", true, 9);
		copy_from(&e, "build/fixtures/tagged.flac", "copy.flac");
		char cmd[600];
		snprintf(cmd, sizeof cmd, "perl -pi -e 's/(TITLE=)./${1}X/' '%s/1.flac'; touch -d @1700000000 '%s/1.flac'", e.root, e.root);
		CHECK(system(cmd) == 0);
		CHECK(scan(e.lib) && !follow(&e) && has_history(&e, "1.flac", true, 9));
		/* Two songs alike in size, length and time, but not in their tags, are two songs. */
		snprintf(cmd, sizeof cmd, "touch -d @1700000000 '%s/copy.flac'", e.root);
		CHECK(system(cmd) == 0 && scan(e.lib));
		remove_file(&e, "1.flac");
		CHECK(scan(e.lib) && !follow(&e) && has_history(&e, "copy.flac", false, 0));
	}
	env_free(&e);
}

/* Files' Rename of a file whose move from outside waits; and a playlist that could not be written is tried again. */
static void test_filemove_follow_waiting(void) {
	env_t e;
	env_init(&e);
	make_dir(&e, "Playlists");
	copy_from(&e, SONG1, "a.m4a");
	write_text(&e, "Playlists/p.m3u8", "../a.m4a\n");
	if (env_open(&e)) {
		char from[256], to[256], dir[256];
		path_in(&e, "Playlists", dir, sizeof dir);
		give_history(&e, "a.m4a", true, 2);
		move_outside(&e, "a.m4a", "b.m4a");
		CHECK(scan(e.lib));
		path_in(&e, "b.m4a", from, sizeof from);
		path_in(&e, "c.m4a", to, sizeof to);
		CHECK(filemove_run(e.lib, e.ud, from, to, NULL, NULL, NULL) == FM_OK);
		CHECK(!follow(&e) && has_history(&e, "c.m4a", true, 2) && has_history(&e, "b.m4a", false, 0));
		CHECK(reads(&e, "Playlists/p.m3u8", "../c.m4a\n") || lists_only(&e, "Playlists/p.m3u8", "c.m4a"));

		CHECK(scan(e.lib)); /* as after every rename there */
		move_outside(&e, "c.m4a", "d.m4a");
		CHECK(scan(e.lib));
		if (geteuid() != 0) {
			CHECK(chmod(dir, 0555) == 0);
			CHECK(follow(&e) && has_history(&e, "d.m4a", true, 2)); /* user.db does not wait for it */
			CHECK(chmod(dir, 0755) == 0);
		}
		follow(&e);
		CHECK(lists_only(&e, "Playlists/p.m3u8", "d.m4a") && has_history(&e, "d.m4a", true, 2));
		lib_moves_t m;
		CHECK(!library_moves(e.lib, &m));
	}
	env_free(&e);
}

/* While something holds library.db, user.db and the playlists follow without it; what is left is done later. */
static void test_filemove_follow_busy(void) {
	env_t e;
	env_init(&e);
	copy_from(&e, SONG1, "a.m4a");
	if (env_open(&e)) {
		give_history(&e, "a.m4a", true, 2);
		move_outside(&e, "a.m4a", "b.m4a");
		CHECK(scan(e.lib));
		library_writer_t *w = library_writer_open(e.lib);
		CHECK(w && library_writer_begin(w));
		CHECK(follow(&e) && has_history(&e, "b.m4a", true, 2));
		lib_moves_t m;
		CHECK(library_moves(e.lib, &m));
		library_moves_free(&m);
		CHECK(library_writer_commit(w));
		library_writer_close(w);
		CHECK(!follow(&e) && has_history(&e, "b.m4a", true, 2) && !library_moves(e.lib, &m));
	}
	env_free(&e);
}

/* A playlist keeps the covers its row shows when its entries follow. */
static void test_filemove_follow_playlist_covers(void) {
	env_t e;
	env_init(&e);
	make_dir(&e, "A");
	make_dir(&e, "Playlists");
	copy_from(&e, "build/fixtures/tagged.flac", "A/1.flac");
	copy_from(&e, "build/fixtures/covers/c600.jpg", "A/cover.jpg");
	write_text(&e, "Playlists/p.m3u8", "../A/1.flac\n");
	if (env_open(&e)) {
		lib_playlist_t pl = {0};
		CHECK(library_playlist_by_path(e.lib, "Playlists/p.m3u8", &pl) && pl.n_covers == 1);
		move_outside(&e, "A/1.flac", "A/2.flac");
		CHECK(scan(e.lib) && follow(&e));
		memset(&pl, 0, sizeof pl);
		CHECK(library_playlist_by_path(e.lib, "Playlists/p.m3u8", &pl) && pl.n_covers == 1);
	}
	env_free(&e);
}

/* An untagged folder's album is a favourite. Two folders' names exchanged: it stays with the name, as neither album is
 * new. Files moved into another folder's album leave that one as it was. A folder deleted and later reused: the
 * favourite is kept (history is combined, never discarded). */
static void test_filemove_follow_albums(void) {
	for (int k = 0; k < 4; k++) {
		env_t e;
		env_init(&e);
		make_dir(&e, "Tape");
		make_dir(&e, "Reel");
		copy_from(&e, "build/fixtures/mono_s16_44k.wav", "Tape/x.wav");
		copy_from(&e, "build/fixtures/book_whole.wav", "Reel/own.wav");
		if (env_open(&e)) {
			char tape[512];
			CHECK(album_id_in(&e, "Tape", tape, sizeof tape) && userdata_set_favourite_album(e.ud, tape, true, 1));
			if (k == 0) {
				move_outside(&e, "Tape", "T");
				move_outside(&e, "Reel", "Tape");
				move_outside(&e, "T", "Reel");
			} else if (k == 1) {
				move_outside(&e, "Reel/own.wav", "Tape/own.wav");
			} else {
				remove_file(&e, "Tape/x.wav");
				if (k == 3) CHECK(scan(e.lib) && !follow(&e) && userdata_is_favourite_album(e.ud, tape));
				move_outside(&e, "Reel/own.wav", "Tape/own.wav");
			}
			followed_ids = 0;
			CHECK(scan(e.lib) && filemove_follow_scan(e.lib, e.ud, count_followed, NULL));
			CHECK(followed_ids == (k == 3) && userdata_is_favourite_album(e.ud, tape));
		}
		env_free(&e);
	}
}

/* A book's place is under its first file: another first since a rename, and one the new path got while the scan ran. */
static void test_filemove_follow_books(void) {
	env_t e;
	env_init(&e);
	make_dir(&e, "Audiobooks");
	make_dir(&e, "Audiobooks/X");
	put_tagged(&e, "Audiobooks/X/1.flac", "", 1700000000);
	put_tagged(&e, "Audiobooks/X/2.flac", "s/(TITLE=)./${1}2/;", 1700000000);
	copy_from(&e, BOOK3, "Audiobooks/a.m4b");
	if (env_open(&e)) {
		userdata_book_t b = {.file = "Audiobooks/X/1.flac", .pos_ms = 300, .played_at = 5}, g;
		CHECK(userdata_book_put(e.ud, "Audiobooks/X/1.flac", &b));
		CHECK(userdata_bookmark_add(e.ud, "Audiobooks/X/1.flac", "Audiobooks/X/1.flac", 10, 1));
		move_outside(&e, "Audiobooks/X/1.flac", "Audiobooks/X/9.flac");
		CHECK(scan(e.lib) && follow(&e));
		CHECK(userdata_book_get(e.ud, "Audiobooks/X/2.flac", &g) && strcmp(g.file, "Audiobooks/X/9.flac") == 0 && g.pos_ms == 300);
		CHECK(!userdata_book_get(e.ud, "Audiobooks/X/1.flac", &g) && !userdata_book_get(e.ud, "Audiobooks/X/9.flac", &g));
		userdata_book_t old = {.file = "Audiobooks/a.m4b", .pos_ms = 50, .played_at = 5},
						now = {.file = "Audiobooks/b.m4b", .pos_ms = 7, .played_at = time(NULL)};
		CHECK(userdata_book_put(e.ud, "Audiobooks/a.m4b", &old));
		move_outside(&e, "Audiobooks/a.m4b", "Audiobooks/b.m4b");
		CHECK(scan(e.lib) && userdata_book_put(e.ud, "Audiobooks/b.m4b", &now) && follow(&e));
		CHECK(!userdata_book_get(e.ud, "Audiobooks/a.m4b", &g));
		CHECK(userdata_book_get(e.ud, "Audiobooks/b.m4b", &g) && g.pos_ms == 7 && strcmp(g.file, "Audiobooks/b.m4b") == 0);
	}
	env_free(&e);
}

static int book_unknown(void *ctx, const char *file, char *key, size_t cap) {
	(void)ctx;
	(void)file;
	(void)key;
	(void)cap;
	return -1;
}
static int book_x(void *ctx, const char *file, char *key, size_t cap) {
	(void)ctx;
	(void)file;
	snprintf(key, cap, "2.wav");
	return 1;
}

/* library.db cannot say which book a file is in: nothing is followed, and all of it the next time. */
static void test_filemove_follow_book_unknown(void) {
	env_t e;
	env_init(&e);
	copy_from(&e, SONG1, "a.m4a");
	if (env_open(&e)) {
		userdata_book_t b = {.file = "1.wav", .pos_ms = 300, .played_at = 5}, g;
		const char *olds[] = {"1.wav"}, *news[] = {"9.wav"};
		ud_moves_t m = {.batch = 7, .olds = olds, .news = news, .n = 1};
		bool applied;
		CHECK(userdata_book_put(e.ud, "1.wav", &b));
		CHECK(!userdata_files_moved(e.ud, &m, book_unknown, NULL, &applied) && !applied);
		CHECK(userdata_book_get(e.ud, "1.wav", &g) && strcmp(g.file, "1.wav") == 0);
		CHECK(userdata_files_moved(e.ud, &m, book_x, NULL, &applied) && applied);
		CHECK(userdata_book_get(e.ud, "2.wav", &g) && strcmp(g.file, "9.wav") == 0 && g.pos_ms == 300);
	}
	env_free(&e);
}

/* An album that moves to where a deleted one was: finished periods' pages keep the two apart. */
static void test_filemove_follow_recap_pages(void) {
	env_t e;
	env_init(&e);
	make_dir(&e, "Tape");
	make_dir(&e, "Reel");
	copy_from(&e, "build/fixtures/mono_s16_44k.wav", "Tape/x.wav");
	copy_from(&e, "build/fixtures/book_whole.wav", "Reel/own.wav");
	if (env_open(&e)) {
		char udb[160], tape[512], reel[512], q[4000];
		snprintf(udb, sizeof udb, "%s/user.db", e.state);
		CHECK(album_id_in(&e, "Tape", tape, sizeof tape) && album_id_in(&e, "Reel", reel, sizeof reel));
		snprintf(q, sizeof q, "INSERT INTO recap_covers VALUES('a', 'b', 0, '%s'), ('a', 'b', 1, '%s');"
				 "INSERT INTO recap_summary(from_day, to_day, plays, music_ms, artist, album1, album2, album3, album4)"
				 " VALUES('a', 'b', 1, 1, '', '%s', '%s', '', '')", tape, reel, tape, reel);
		sql(udb, q);
		remove_file(&e, "Tape/x.wav");
		CHECK(scan(e.lib) && !follow(&e));
		move_outside(&e, "Reel/own.wav", "Tape/own.wav");
		CHECK(scan(e.lib) && follow(&e));
		snprintf(q, sizeof q, "CREATE TEMP TABLE t(ok CHECK(ok));"
				 "INSERT INTO t SELECT album_identity = '%s' FROM recap_covers WHERE rank = 1;"
				 "INSERT INTO t SELECT album_identity <> '%s' FROM recap_covers WHERE rank = 0;"
				 "INSERT INTO t SELECT album2 = '%s' AND album1 <> album2 AND album3 = '' FROM recap_summary", tape, tape, tape);
		sql(udb, q);
	}
	env_free(&e);
}

/* Another version put in a song's place, nothing moved: it is that song still. */
static void test_filemove_follow_other_version(void) {
	env_t e;
	env_init(&e);
	copy_from(&e, ALBUM(3), "02.flac");
	if (env_open(&e)) {
		give_history(&e, "02.flac", true, 4);
		copy_from(&e, ALBUM(1), "02.flac");
		CHECK(scan(e.lib) && !follow(&e) && has_history(&e, "02.flac", true, 4));
	}
	env_free(&e);
}

/* Songs with a title and no other tag are told apart by it; files with none by their name and mtime. */
static void test_filemove_follow_few_tags(void) {
	env_t e;
	env_init(&e);
	put_tagged(&e, "1.flac", TITLE_ONLY, 1700000000);
	put_tagged(&e, "2.flac", TITLE_ONLY "s/(TITLE=)./${1}X/", 1700000000);
	if (env_open(&e)) {
		give_history(&e, "1.flac", true, 3);
		remove_file(&e, "1.flac");
		CHECK(scan(e.lib) && !follow(&e) && has_history(&e, "2.flac", false, 0));
		give_history(&e, "2.flac", true, 5);
		move_outside(&e, "2.flac", "3.flac");
		CHECK(scan(e.lib) && follow(&e) && has_history(&e, "3.flac", true, 5));
	}
	env_free(&e);

	env_init(&e);
	make_dir(&e, "A");
	make_dir(&e, "B");
	copy_from(&e, "build/fixtures/mono_s16_44k.wav", "A/01.wav");
	copy_from(&e, "build/fixtures/mono_s16_44k.wav", "A/02.wav");
	char cmd[400];
	snprintf(cmd, sizeof cmd, "touch -d @1700000000 '%s/A/01.wav' && touch -d @1700009000 '%s/A/02.wav'", e.root, e.root);
	CHECK(system(cmd) == 0);
	if (env_open(&e)) {
		give_history(&e, "A/01.wav", true, 1);
		give_history(&e, "A/02.wav", false, 5);
		move_outside(&e, "A/02.wav", "B/02.wav");
		move_outside(&e, "A/01.wav", "B/01.wav");
		CHECK(scan(e.lib) && follow(&e));
		CHECK(has_history(&e, "A/01.wav", false, 0) && has_history(&e, "B/01.wav", true, 1) && has_history(&e, "B/02.wav", false, 5));
	}
	env_free(&e);
}

/* A song renamed, and another put at its old name: the path changed hands, whatever the other is like. */
static void test_filemove_follow_replaced(void) {
	static const char *const other[] = {OTHER_SONG, "s/(TITLE=)./${1}X/"};
	for (int k = 0; k < 3; k++) {
		env_t e;
		env_init(&e);
		if (k < 2) put_tagged(&e, "x.flac", "", 1700000000);
		else copy_from(&e, "build/fixtures/mono_s16_44k.wav", "x.flac");
		if (env_open(&e)) {
			give_history(&e, "x.flac", true, 3);
			move_outside(&e, "x.flac", "y.flac");
			if (k < 2) put_tagged(&e, "x.flac", other[k], 1700005000);
			else copy_from(&e, "build/fixtures/aac_mono_ref.wav", "x.flac");
			CHECK(scan(e.lib) && !follow(&e));
			CHECK(has_history(&e, "x.flac", true, 3) && has_history(&e, "y.flac", false, 0));
		}
		env_free(&e);
	}
}

/* What Files renames keeps what its path had, whatever a computer did before the next whole scan. */
static void test_filemove_follow_in_files(void) {
	env_t e;
	env_init(&e);
	copy_from(&e, SONG1, "A.m4a");
	copy_from(&e, SONG2, "B.m4a");
	if (env_open(&e)) {
		give_history(&e, "A.m4a", true, 9);
		give_history(&e, "B.m4a", false, 2);
		move_outside(&e, "A.m4a", "D.m4a");
		move_outside(&e, "B.m4a", "A.m4a");
		put_only(&e, "A.m4a"); /* and the scan is cut short */
		CHECK(rename_in_files(&e, "A.m4a", "C.m4a") == FM_OK && scan(e.lib) && !follow(&e));
		CHECK(has_history(&e, "C.m4a", true, 9) && has_history(&e, "B.m4a", false, 2) && has_history(&e, "D.m4a", false, 0));
	}
	env_free(&e);

	env_init(&e);
	make_dir(&e, "Playlists");
	copy_from(&e, "build/fixtures/mono_s16_44k.wav", "01.wav");
	copy_from(&e, "build/fixtures/mono_s16_44k.wav", "backup.wav");
	char cmd[400];
	snprintf(cmd, sizeof cmd, "touch -d @1700000000 '%s/01.wav' '%s/backup.wav'", e.root, e.root);
	CHECK(system(cmd) == 0);
	write_text(&e, LIST, "../01.wav\n");
	if (env_open(&e)) {
		give_history(&e, "01.wav", true, 9);
		CHECK(rename_in_files(&e, "01.wav", "one.wav") == FM_OK);
		remove_file(&e, "backup.wav");
		CHECK(scan(e.lib) && !follow(&e) && has_history(&e, "one.wav", true, 9) && lists_only(&e, LIST, "one.wav"));
	}
	env_free(&e);
	if (geteuid() == 0) return;

	/* A playlist waits: the moves it waits for go along with Files' renames, a folder's too. */
	env_init(&e);
	make_dir(&e, "Playlists");
	make_dir(&e, "N");
	copy_from(&e, SONG1, "a.m4a");
	copy_from(&e, SONG2, "c.m4a");
	write_text(&e, LIST, "../a.m4a\n../c.m4a\n");
	if (env_open(&e)) {
		char dir[256];
		path_in(&e, "Playlists", dir, sizeof dir);
		give_history(&e, "a.m4a", true, 1);
		give_history(&e, "c.m4a", false, 2);
		move_outside(&e, "a.m4a", "N/a.m4a");
		move_outside(&e, "c.m4a", "d.m4a");
		CHECK(scan(e.lib) && chmod(dir, 0555) == 0);
		CHECK(rename_in_files(&e, "N", "M") == FM_OK);
		CHECK(rename_in_files(&e, "d.m4a", "a.m4a") == FM_OK); /* onto a path left in the same scan */
		CHECK(chmod(dir, 0755) == 0 && !follow(&e) && nothing_waits(&e));
		CHECK(has_history(&e, "M/a.m4a", true, 1) && has_history(&e, "a.m4a", false, 2));
		CHECK(reads(&e, LIST, "../a.m4a\n../c.m4a\n")); /* (its first line's file is there, the other's is not known) */
	}
	env_free(&e);
}

/* A song with a title tag, named by its title: renamed to something else it has that title still. */
static void test_filemove_follow_title_is_name(void) {
	env_t e;
	env_init(&e);
	put_tagged(&e, "t.flac", TITLE_ONLY, 1700000000);
	if (env_open(&e)) {
		char p[256], name[300], now[320];
		lib_track_t t;
		path_in(&e, "t.flac", p, sizeof p);
		CHECK(library_track_by_path(e.lib, p, &t));
		snprintf(name, sizeof name, "%s.flac", t.title);
		snprintf(now, sizeof now, "01 %s", name);
		give_history(&e, "t.flac", true, 9);
		move_outside(&e, "t.flac", name);
		CHECK(scan(e.lib) && follow(&e) && has_history(&e, name, true, 9));
		move_outside(&e, name, now);
		CHECK(scan(e.lib) && follow(&e) && has_history(&e, now, true, 9));
	}
	env_free(&e);
}

/* A folder that cannot be read keeps scans from ever being whole: Files works all the same. */
static void test_filemove_follow_unreadable_folder(void) {
	if (geteuid() == 0) return;
	env_t e;
	env_init(&e);
	make_dir(&e, "Bad");
	make_dir(&e, "Playlists");
	copy_from(&e, SONG1, "a.m4a");
	copy_from(&e, SONG2, "z.m4a");
	write_text(&e, LIST, "../a.m4a\n");
	if (env_open(&e)) {
		char bad[256], err[256];
		path_in(&e, "Bad", bad, sizeof bad);
		move_outside(&e, "a.m4a", "b.m4a");
		CHECK(scan(e.lib));
		library_close(e.lib);
		CHECK((e.lib = library_open(e.root, e.db, err, sizeof err)) != NULL);
		CHECK(chmod(bad, 0) == 0 && scan(e.lib));
		CHECK(rename_in_files(&e, "z.m4a", "y.m4a") == FM_OK && rename_in_files(&e, "b.m4a", "c.m4a") == FM_OK);
		CHECK(lists_only(&e, LIST, "c.m4a") && nothing_waits(&e));
		CHECK(chmod(bad, 0755) == 0);
	}
	env_free(&e);
}

/* Files that move again after a scan cut short. */
static void test_filemove_follow_cut_short_again(void) {
	for (int k = 0; k < 4; k++) {
		env_t e;
		env_init(&e);
		copy_from(&e, SONG1, "a.m4a");
		if (env_open(&e)) {
			give_history(&e, "a.m4a", true, 3);
			move_outside(&e, "a.m4a", "b.m4a");
			if (k == 0) { /* another took its place, and moves on: not followed */
				copy_from(&e, SONG2, "a.m4a");
				put_only(&e, "a.m4a");
				move_outside(&e, "a.m4a", "c.m4a");
				CHECK(scan(e.lib) && !follow(&e));
				CHECK(has_history(&e, "b.m4a", false, 0) && has_history(&e, "c.m4a", false, 0) && has_history(&e, "a.m4a", true, 3));
			} else if (k == 1) { /* it moves on */
				put_only(&e, "b.m4a");
				move_outside(&e, "b.m4a", "c.m4a");
				CHECK(scan(e.lib) && follow(&e) && has_history(&e, "c.m4a", true, 3) && has_history(&e, "b.m4a", false, 0));
			} else if (k == 2) { /* it goes back, and moves after a whole scan */
				copy_from(&e, SONG2, "a.m4a");
				put_only(&e, "a.m4a");
				put_only(&e, "b.m4a");
				move_outside(&e, "b.m4a", "a.m4a");
				CHECK(scan(e.lib) && !follow(&e) && has_history(&e, "a.m4a", true, 3) && has_history(&e, "b.m4a", false, 0));
				move_outside(&e, "a.m4a", "d.m4a");
				CHECK(scan(e.lib) && follow(&e) && has_history(&e, "d.m4a", true, 3));
			} else { /* cut short twice */
				put_only(&e, "b.m4a");
				move_outside(&e, "b.m4a", "c.m4a");
				copy_from(&e, SONG2, "b.m4a");
				put_only(&e, "b.m4a");
				put_only(&e, "c.m4a");
				CHECK(scan(e.lib) && follow(&e) && has_history(&e, "c.m4a", true, 3) && has_history(&e, "b.m4a", false, 0));
			}
			CHECK(nothing_waits(&e));
		}
		env_free(&e);
	}
}

/* What is known at start-up is a scan old, and the card may have changed since: all is right after the next one. */
static void test_filemove_follow_start_up(void) {
	for (int k = 0; k < 6; k++) {
		env_t e;
		env_init(&e);
		make_dir(&e, "Playlists");
		copy_from(&e, SONG1, "a.m4a");
		write_text(&e, LIST, "../a.m4a\n");
		if (env_open(&e)) {
			char err[256];
			const char *now = k % 3 == 0 ? "a.m4a" : k % 3 == 1 ? "c.m4a" : "b.m4a";
			give_history(&e, "a.m4a", true, 3);
			move_outside(&e, "a.m4a", "b.m4a");
			CHECK(scan(e.lib));
			library_close(e.lib); /* and the power goes; the card is changed again */
			CHECK((e.lib = library_open(e.root, e.db, err, sizeof err)) != NULL);
			if (k % 3 < 2) move_outside(&e, "b.m4a", now);
			else copy_from(&e, SONG2, "a.m4a");
			CHECK(follow(&e) && has_history(&e, "b.m4a", true, 3));
			if (k >= 3) { /* renamed in Files before that scan */
				CHECK(rename_in_files(&e, now, "z.m4a") == FM_OK);
				now = "z.m4a";
			}
			CHECK(scan(e.lib));
			follow(&e);
			CHECK(has_history(&e, now, true, 3) && nothing_waits(&e));
			CHECK(lists_only(&e, LIST, k % 3 == 2 ? "a.m4a" : now)); /* (another's file is at a.m4a: it stays) */
		}
		env_free(&e);
	}
}

/* A playlist that cannot be written holds up no other, nor Files; one edited since is not spoilt by the next try. */
static void test_filemove_follow_one_unwritable(void) {
	if (geteuid() == 0) return;
	env_t e;
	env_init(&e);
	make_dir(&e, "Playlists");
	make_dir(&e, "A");
	copy_from(&e, SONG1, "01.m4a");
	copy_from(&e, SONG2, "02.m4a");
	copy_from(&e, SONG3, "04.m4a");
	write_text(&e, "A/a.m3u8", "../01.m4a\n");
	write_text(&e, "Playlists/q.m3u8", "../02.m4a\n");
	write_text(&e, LIST, "../04.m4a\n");
	if (env_open(&e)) {
		char dir[256];
		path_in(&e, "A", dir, sizeof dir);
		move_outside(&e, "02.m4a", "07.m4a");
		move_outside(&e, "01.m4a", "06.m4a");
		CHECK(scan(e.lib) && chmod(dir, 0555) == 0);
		CHECK(follow(&e) && !nothing_waits(&e));
		CHECK(reads(&e, "Playlists/q.m3u8", "../07.m4a\n") && reads(&e, "A/a.m3u8", "../01.m4a\n"));
		write_text(&e, LIST, "../04.m4a\n../06.m4a\n../06.m4a\n");
		CHECK(rename_in_files(&e, "06.m4a", "09.m4a") == FM_OK);
		CHECK(chmod(dir, 0755) == 0 && !follow(&e) && nothing_waits(&e));
		CHECK(reads(&e, "A/a.m3u8", "../09.m4a\n") && reads(&e, "Playlists/q.m3u8", "../07.m4a\n"));
		move_outside(&e, "04.m4a", "05.m4a");
		CHECK(scan(e.lib) && follow(&e) && nothing_waits(&e));
		char p[256];
		plfile_t pl;
		path_in(&e, LIST, p, sizeof p);
		CHECK(plfile_load(p, e.root, &pl) == PL_OK && pl.n == 3 && strstr(pl.entries[0], "/05.m4a") &&
			  strstr(pl.entries[1], "/09.m4a") && strstr(pl.entries[2], "/09.m4a"));
		plfile_free(&pl);
	}
	env_free(&e);
}

static void count_bookmark(void *ctx, const ud_bookmark_t *b) {
	((int *)ctx)[0]++;
	((int *)ctx)[1] = (int)b->pos_ms;
}

/* The key's bookmarks are n, the last at pos. */
static bool bookmarks_are(const env_t *e, const char *key, int n, int pos) {
	int got[2] = {0, 0};
	return userdata_bookmark_each(e->ud, key, count_bookmark, got) && got[0] == n && got[1] == pos;
}

/* A place goes with its file: to the book that is in now, under its first file. */
static void test_filemove_follow_book_split(void) {
	env_t e;
	env_init(&e);
	make_dir(&e, "Audiobooks");
	make_dir(&e, "Audiobooks/X");
	make_dir(&e, "Audiobooks/Y");
	copy_from(&e, "build/fixtures/mono_s16_44k.wav", "Audiobooks/X/1.wav");
	copy_from(&e, "build/fixtures/book_whole.wav", "Audiobooks/X/2.wav");
	if (env_open(&e)) {
		userdata_book_t b = {.file = "Audiobooks/X/2.wav", .pos_ms = 300, .played_at = 5}, g;
		CHECK(userdata_book_put(e.ud, "Audiobooks/X/1.wav", &b));
		CHECK(userdata_bookmark_add(e.ud, "Audiobooks/X/1.wav", "Audiobooks/X/2.wav", 10, 1));
		CHECK(userdata_bookmark_add(e.ud, "Audiobooks/X/1.wav", "Audiobooks/X/1.wav", 20, 1));
		CHECK(userdata_bookmark_add(e.ud, "pod:1", "", 30, 1));
		move_outside(&e, "Audiobooks/X/1.wav", "Audiobooks/Y/1.wav");
		CHECK(scan(e.lib) && follow(&e));
		CHECK(userdata_book_get(e.ud, "Audiobooks/X/2.wav", &g) && strcmp(g.file, "Audiobooks/X/2.wav") == 0 && g.pos_ms == 300);
		CHECK(!userdata_book_get(e.ud, "Audiobooks/X/1.wav", &g) && !userdata_book_get(e.ud, "Audiobooks/Y/1.wav", &g));
		CHECK(bookmarks_are(&e, "Audiobooks/X/2.wav", 1, 10));
		CHECK(bookmarks_are(&e, "Audiobooks/Y/1.wav", 1, 20));
		CHECK(bookmarks_are(&e, "Audiobooks/X/1.wav", 0, 0) && bookmarks_are(&e, "pod:1", 1, 30));
	}
	env_free(&e);
}

/* While a scan runs (held up here by a lock on library.db) only user.db follows; the playlists do once it is over. */
static void test_filemove_follow_during_scan(void) {
	env_t e;
	env_init(&e);
	make_dir(&e, "A");
	make_dir(&e, "Playlists");
	copy_from(&e, "build/fixtures/tagged.flac", "A/1.flac");
	copy_from(&e, "build/fixtures/covers/c600.jpg", "A/cover.jpg");
	write_text(&e, LIST, "../A/1.flac\n");
	if (env_open(&e)) {
		give_history(&e, "A/1.flac", true, 2);
		move_outside(&e, "A/1.flac", "A/2.flac");
		CHECK(scan(e.lib));
		library_writer_t *w = library_writer_open(e.lib);
		CHECK(w && library_writer_begin(w) && library_scan_start(e.lib));
		CHECK(follow(&e) && library_scan_running(e.lib));
		CHECK(has_history(&e, "A/2.flac", true, 2) && reads(&e, LIST, "../A/1.flac\n") && !nothing_waits(&e));
		CHECK(library_writer_commit(w));
		library_writer_close(w);
		int64_t end = now_ms() + 60000;
		while (library_scan_running(e.lib) && now_ms() < end) usleep(1000);
		lib_event_t ev;
		while (library_poll_event(e.lib, &ev)) {}
		CHECK(!follow(&e) && reads(&e, LIST, "../A/2.flac\n"));
		lib_playlist_t pl = {0};
		CHECK(library_playlist_by_path(e.lib, LIST, &pl) && pl.n_covers == 1 && nothing_waits(&e));
	}
	env_free(&e);
}

void run_filemove_tests(void) {
	RUN(test_filemove_follow_book_unknown);
	RUN(test_filemove_follow_recap_pages);
	RUN(test_filemove_follow_other_version);
	RUN(test_filemove_follow_combined);
	RUN(test_filemove_follow_replace_waiting);
	RUN(test_filemove_follow_unchanged_no_write);
	RUN(test_filemove_follow_in_files);
	RUN(test_filemove_follow_title_is_name);
	RUN(test_filemove_follow_unreadable_folder);
	RUN(test_filemove_follow_few_tags);
	RUN(test_filemove_follow_replaced);
	RUN(test_filemove_follow_cut_short_again);
	RUN(test_filemove_follow_start_up);
	RUN(test_filemove_follow_one_unwritable);
	RUN(test_filemove_follow_book_split);
	RUN(test_filemove_follow_during_scan);
	RUN(test_filemove_follow_renumbered);
	RUN(test_filemove_follow_again);
	RUN(test_filemove_follow_path_reused);
	RUN(test_filemove_follow_scan_cut_short);
	RUN(test_filemove_follow_old_copy);
	RUN(test_filemove_follow_other_length);
	RUN(test_filemove_follow_retagged);
	RUN(test_filemove_follow_waiting);
	RUN(test_filemove_follow_busy);
	RUN(test_filemove_follow_playlist_covers);
	RUN(test_filemove_follow_albums);
	RUN(test_filemove_follow_books);
	RUN(test_filemove_follow_scan);
	RUN(test_filemove_follow_copies);
	RUN(test_filemove_follow_untagged);
	RUN(test_filemove_follow_playlists);
	RUN(test_filemove_folder);
	RUN(test_filemove_playlist_inside_moved_folder);
	RUN(test_filemove_file);
	RUN(test_filemove_rename_failed);
	RUN(test_filemove_renamed_first);
	RUN(test_filemove_two_step);
	RUN(test_filemove_unmade_rename_fails);
}
