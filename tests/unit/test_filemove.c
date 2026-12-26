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
	copy_from(&e, "build/fixtures/album_1.flac", "A/1.flac");
	copy_from(&e, "build/fixtures/album_2.flac", "A/2.flac");
	copy_from(&e, "build/fixtures/album_3.flac", "A/3.flac");
	copy_from(&e, "build/fixtures/tone.mp3", "Audiobooks/b.mp3");
	if (!env_open(&e)) {
		env_free(&e);
		return;
	}
	CHECK(!filemove_follow_scan(e.lib, e.ud, NULL, NULL));
	CHECK(userdata_set_favourite(e.ud, "A/1.flac", true, 1000) && userdata_set_favourite(e.ud, "A/3.flac", true, 1001));
	for (int i = 0; i < 3; i++) CHECK(userdata_played(e.ud, "A/1.flac", 1000 + i, NULL));
	CHECK(userdata_played(e.ud, "A/2.flac", 1000, NULL));
	userdata_book_t b = {.file = "Audiobooks/b.mp3", .pos_ms = 123, .played_at = 5};
	CHECK(userdata_book_put(e.ud, "Audiobooks/b.mp3", &b));
	CHECK(userdata_bookmark_add(e.ud, "Audiobooks/b.mp3", "Audiobooks/b.mp3", 10, 1));

	make_dir(&e, "B");
	move_outside(&e, "A/1.flac", "B/01 new name.flac");
	move_outside(&e, "A/2.flac", "B/2.flac");
	move_outside(&e, "Audiobooks/b.mp3", "Audiobooks/c.mp3");
	char gone[256];
	path_in(&e, "A/3.flac", gone, sizeof gone);
	CHECK(unlink(gone) == 0);
	CHECK(scan(e.lib));
	/* Played at its new path before user.db followed: the plays add up. */
	CHECK(userdata_played(e.ud, "B/2.flac", 2000, NULL));
	CHECK(filemove_follow_scan(e.lib, e.ud, NULL, NULL));
	CHECK(userdata_is_favourite(e.ud, "B/01 new name.flac") && !userdata_is_favourite(e.ud, "A/1.flac"));
	CHECK(userdata_play_count(e.ud, "B/01 new name.flac") == 3 && userdata_play_count(e.ud, "A/1.flac") == 0);
	CHECK(userdata_play_count(e.ud, "B/2.flac") == 2);
	CHECK(userdata_is_favourite(e.ud, "A/3.flac"));
	userdata_book_t got;
	CHECK(userdata_book_get(e.ud, "Audiobooks/c.mp3", &got) && got.pos_ms == 123 &&
		  strcmp(got.file, "Audiobooks/c.mp3") == 0);
	CHECK(!userdata_book_get(e.ud, "Audiobooks/b.mp3", &got));
	CHECK(!filemove_follow_scan(e.lib, e.ud, NULL, NULL)); /* taken */
	CHECK(scan(e.lib) && !filemove_follow_scan(e.lib, e.ud, NULL, NULL));
	CHECK(userdata_play_count(e.ud, "B/2.flac") == 2);
	env_free(&e);
}

/* Two scans before user.db hears (a power cut after the first): it goes where the file is in the end. */
static void test_filemove_follow_two_scans(void) {
	env_t e;
	env_init(&e);
	copy_fixture(&e, "a.flac");
	copy_from(&e, "build/fixtures/album_2.flac", "x.flac");
	if (!env_open(&e)) {
		env_free(&e);
		return;
	}
	CHECK(userdata_set_favourite(e.ud, "a.flac", true, 1000) && userdata_set_favourite(e.ud, "x.flac", true, 1001));
	move_outside(&e, "a.flac", "b.flac");
	move_outside(&e, "x.flac", "y.flac");
	CHECK(scan(e.lib));
	move_outside(&e, "b.flac", "c.flac");
	move_outside(&e, "y.flac", "x.flac"); /* and back */
	CHECK(scan(e.lib));
	CHECK(filemove_follow_scan(e.lib, e.ud, NULL, NULL));
	CHECK(userdata_is_favourite(e.ud, "c.flac") && !userdata_is_favourite(e.ud, "b.flac") &&
		  !userdata_is_favourite(e.ud, "a.flac"));
	CHECK(userdata_is_favourite(e.ud, "x.flac") && !userdata_is_favourite(e.ud, "y.flac"));
	env_free(&e);
}

/* Copies of one file: followed by its name when only one new place has it, else not at all. */
static void test_filemove_follow_copies(void) {
	env_t e;
	env_init(&e);
	make_dir(&e, "A");
	make_dir(&e, "B");
	copy_fixture(&e, "A/one.flac");
	copy_fixture(&e, "A/copy.flac");
	if (!env_open(&e)) {
		env_free(&e);
		return;
	}
	CHECK(userdata_set_favourite(e.ud, "A/one.flac", true, 1000));
	move_outside(&e, "A/one.flac", "B/one.flac");
	CHECK(scan(e.lib) && filemove_follow_scan(e.lib, e.ud, NULL, NULL));
	CHECK(userdata_is_favourite(e.ud, "B/one.flac") && !userdata_is_favourite(e.ud, "A/copy.flac"));
	move_outside(&e, "B/one.flac", "B/p.flac");
	move_outside(&e, "A/copy.flac", "B/q.flac");
	CHECK(scan(e.lib) && !filemove_follow_scan(e.lib, e.ud, NULL, NULL));
	CHECK(userdata_is_favourite(e.ud, "B/one.flac"));
	env_free(&e);
}

/* Untagged files: a renamed one has another title, and its mtime tells. The folder's album, a favourite, follows it. */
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
	move_outside(&e, "Reel/x.wav", "Reel/y.wav");
	followed_ids = 0;
	CHECK(scan(e.lib) && filemove_follow_scan(e.lib, e.ud, count_followed, NULL));
	CHECK(followed_ids == 1 && userdata_is_favourite(e.ud, "Reel/y.wav"));
	CHECK(library_albums(e.lib, NULL, 0, 1, &al) == 1 && library_album_identity(e.lib, al.id, now, sizeof now));
	CHECK(strcmp(id, now) != 0 && userdata_is_favourite_album(e.ud, now) && !userdata_is_favourite_album(e.ud, id));
	env_free(&e);
}

/* Playlists follow a scan's moves, whatever has come to the old path since. */
static void test_filemove_follow_playlists(void) {
	env_t e;
	env_init(&e);
	make_dir(&e, "A");
	make_dir(&e, "B");
	make_dir(&e, "Playlists");
	copy_fixture(&e, "A/1.flac");
	copy_from(&e, "build/fixtures/album_2.flac", "A/2.flac");
	write_text(&e, "Playlists/one.m3u8", "#EXTM3U\n#EXTINF:1,x\n../A/1.flac\n");
	write_text(&e, "Playlists/two.m3u8", "../A/2.flac\n");
	if (!env_open(&e)) {
		env_free(&e);
		return;
	}
	move_outside(&e, "A/1.flac", "B/new.flac");
	move_outside(&e, "A/2.flac", "B/2.flac");
	CHECK(scan(e.lib));
	copy_from(&e, "build/fixtures/album_2.flac", "A/2.flac");
	CHECK(filemove_follow_scan(e.lib, e.ud, NULL, NULL));
	CHECK(lists_only(&e, "Playlists/one.m3u8", "B/new.flac"));
	CHECK(lists_only(&e, "Playlists/two.m3u8", "B/2.flac"));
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

/* Songs renumbered: each takes the path of the next, and all is followed at once, in playlists too. */
static void test_filemove_follow_renumbered(void) {
	env_t e;
	env_init(&e);
	make_dir(&e, "Playlists");
	copy_fixture(&e, "01.flac");
	copy_from(&e, "build/fixtures/album_2.flac", "02.flac");
	copy_from(&e, "build/fixtures/album_3.flac", "03.flac");
	write_text(&e, "Playlists/p.m3u8", "../01.flac\n../02.flac\n../03.flac\n");
	if (env_open(&e)) {
		give_history(&e, "01.flac", true, 1);
		give_history(&e, "02.flac", false, 5);
		give_history(&e, "03.flac", true, 7);
		move_outside(&e, "03.flac", "04.flac");
		move_outside(&e, "02.flac", "03.flac");
		move_outside(&e, "01.flac", "02.flac");
		CHECK(scan(e.lib) && follow(&e));
		CHECK(has_history(&e, "01.flac", false, 0) && has_history(&e, "02.flac", true, 1));
		CHECK(has_history(&e, "03.flac", false, 5) && has_history(&e, "04.flac", true, 7));
		CHECK(reads(&e, "Playlists/p.m3u8", "../02.flac\n../03.flac\n../04.flac\n"));
		/* Two swapped: no path is new or gone. */
		move_outside(&e, "02.flac", "x");
		move_outside(&e, "03.flac", "02.flac");
		move_outside(&e, "x", "03.flac");
		CHECK(scan(e.lib) && follow(&e));
		CHECK(has_history(&e, "02.flac", false, 5) && has_history(&e, "03.flac", true, 1));
		CHECK(reads(&e, "Playlists/p.m3u8", "../03.flac\n../02.flac\n../04.flac\n"));
		CHECK(!follow(&e) && scan(e.lib) && !follow(&e));
	}
	env_free(&e);
}

/* The moves come again (a power cut, or a busy library.db, before they were taken): nothing is followed twice. */
static void test_filemove_follow_again(void) {
	env_t e;
	env_init(&e);
	make_dir(&e, "Playlists");
	copy_fixture(&e, "01.flac");
	copy_from(&e, "build/fixtures/album_2.flac", "02.flac");
	write_text(&e, "Playlists/p.m3u8", "../01.flac\n../02.flac\n");
	write_text(&e, "Playlists/q.m3u8", "../02.flac\n");
	if (env_open(&e)) {
		char udb[160];
		snprintf(udb, sizeof udb, "%s/user.db", e.state);
		give_history(&e, "01.flac", true, 1);
		give_history(&e, "02.flac", false, 5);
		move_outside(&e, "02.flac", "03.flac");
		move_outside(&e, "01.flac", "02.flac");
		CHECK(scan(e.lib));
		sql(e.db, "CREATE TABLE kept AS SELECT * FROM moves");
		CHECK(follow(&e));
		for (int k = 0; k < 3; k++) {
			sql(e.db, "INSERT INTO moves SELECT * FROM kept");
			if (k == 1) /* the cut came before every playlist was done: each file tells */
				sql(udb, "DELETE FROM followed WHERE name = 'playlists'; INSERT INTO followed_playlists"
						 " SELECT 'x', batch, 0, 0, 0 FROM followed");
			if (k == 1) {
				/* As entry_write leaves it, with the sum of what is in the file now (FNV-1a). */
				const char *text = "../02.flac\n../03.flac\n", *two = "../03.flac\n", *t[] = {text, two};
				const char *name[] = {"p", "q"};
				for (int i = 0; i < 2; i++) {
					uint64_t h = 14695981039346656037u;
					for (const char *c = t[i]; *c; c++) h = (h ^ (unsigned char)*c) * 1099511628211u;
					char q[500];
					snprintf(q, sizeof q, "INSERT INTO followed_playlists SELECT '%s/Playlists/%s.m3u8', 0, batch, %lld, 0"
										  " FROM followed WHERE name = 'files'", e.root, name[i], (long long)h);
					sql(udb, q);
				}
			}
			CHECK(!follow(&e));
			CHECK(has_history(&e, "02.flac", true, 1) && has_history(&e, "03.flac", false, 5));
			CHECK(reads(&e, "Playlists/p.m3u8", "../02.flac\n../03.flac\n"));
			CHECK(reads(&e, "Playlists/q.m3u8", "../03.flac\n"));
			lib_moves_t m;
			CHECK(!library_moves(e.lib, &m));
		}
	}
	env_free(&e);
}

/* Scans whose moves wait: a path used again by another file, in each order. */
static void test_filemove_follow_path_reused(void) {
	env_t e;
	env_init(&e);
	copy_fixture(&e, "a.flac");
	copy_from(&e, "build/fixtures/album_2.flac", "d.flac");
	make_dir(&e, "Playlists");
	write_text(&e, "Playlists/p.m3u8", "../a.flac\n../d.flac\n");
	if (env_open(&e)) {
		give_history(&e, "a.flac", true, 3);
		give_history(&e, "d.flac", true, 10);
		move_outside(&e, "a.flac", "b.flac");
		CHECK(scan(e.lib));
		move_outside(&e, "d.flac", "a.flac");
		CHECK(scan(e.lib) && follow(&e));
		CHECK(has_history(&e, "a.flac", true, 10) && has_history(&e, "b.flac", true, 3) && has_history(&e, "d.flac", false, 0));
		CHECK(reads(&e, "Playlists/p.m3u8", "../b.flac\n../a.flac\n"));
	}
	env_free(&e);

	env_init(&e);
	copy_fixture(&e, "a.flac");
	if (env_open(&e)) {
		give_history(&e, "a.flac", true, 3);
		move_outside(&e, "a.flac", "b.flac");
		CHECK(scan(e.lib));
		copy_from(&e, "build/fixtures/album_2.flac", "a.flac");
		CHECK(scan(e.lib));
		move_outside(&e, "b.flac", "c.flac");
		move_outside(&e, "a.flac", "d.flac");
		CHECK(scan(e.lib) && follow(&e));
		CHECK(has_history(&e, "c.flac", true, 3) && has_history(&e, "d.flac", false, 0));
	}
	env_free(&e);
}

/* A scan cut short after it stored the new files: the next one still knows them for new, and what they replaced. */
static void test_filemove_follow_scan_cut_short(void) {
	env_t e;
	env_init(&e);
	copy_fixture(&e, "01.flac");
	copy_from(&e, "build/fixtures/album_2.flac", "02.flac");
	if (env_open(&e)) {
		give_history(&e, "01.flac", true, 1);
		give_history(&e, "02.flac", false, 5);
		move_outside(&e, "02.flac", "03.flac");
		move_outside(&e, "01.flac", "02.flac");
		library_writer_t *w = library_writer_open(e.lib);
		uint32_t id = w ? library_writer_new_scan_id(w) : 0;
		CHECK(id != 0);
		static const char *const now[] = {"02.flac", "03.flac"};
		for (int i = 0; w && i < 2; i++) {
			char p[256], err[128];
			struct stat st;
			media_tags_t t;
			path_in(&e, now[i], p, sizeof p);
			CHECK(stat(p, &st) == 0 && tags_read(p, &t, err, sizeof err));
			CHECK(library_writer_put(w, now[i], st.st_mtime, st.st_size, &t, id));
		}
		library_writer_close(w);
		CHECK(scan(e.lib) && follow(&e));
		CHECK(has_history(&e, "02.flac", true, 1) && has_history(&e, "03.flac", false, 5));
	}
	env_free(&e);
}

/* A copy that was there all along does not take a renamed file's place; it does take a deleted one's. */
static void test_filemove_follow_old_copy(void) {
	env_t e;
	env_init(&e);
	make_dir(&e, "A");
	make_dir(&e, "Best");
	make_dir(&e, "New");
	copy_fixture(&e, "A/01.flac");
	copy_fixture(&e, "Best/01.flac");
	if (env_open(&e)) {
		give_history(&e, "A/01.flac", true, 7);
		move_outside(&e, "A/01.flac", "A/01 - Intro.flac");
		CHECK(scan(e.lib) && follow(&e));
		CHECK(has_history(&e, "A/01 - Intro.flac", true, 7) && has_history(&e, "Best/01.flac", false, 0));
		move_outside(&e, "A/01 - Intro.flac", "New/01.flac");
		CHECK(scan(e.lib) && follow(&e) && has_history(&e, "New/01.flac", true, 7));
		remove_file(&e, "New/01.flac");
		CHECK(scan(e.lib) && follow(&e) && has_history(&e, "Best/01.flac", true, 7));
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
	copy_fixture(&e, "a.flac");
	write_text(&e, "Playlists/p.m3u8", "../a.flac\n");
	if (env_open(&e)) {
		char from[256], to[256], dir[256];
		path_in(&e, "Playlists", dir, sizeof dir);
		give_history(&e, "a.flac", true, 2);
		move_outside(&e, "a.flac", "b.flac");
		CHECK(scan(e.lib));
		path_in(&e, "b.flac", from, sizeof from);
		path_in(&e, "c.flac", to, sizeof to);
		CHECK(filemove_run(e.lib, e.ud, from, to, NULL, NULL, NULL) == FM_OK);
		CHECK(!follow(&e) && has_history(&e, "c.flac", true, 2) && has_history(&e, "b.flac", false, 0));
		CHECK(reads(&e, "Playlists/p.m3u8", "../c.flac\n") || lists_only(&e, "Playlists/p.m3u8", "c.flac"));

		CHECK(scan(e.lib)); /* as after every rename there */
		move_outside(&e, "c.flac", "d.flac");
		CHECK(scan(e.lib));
		if (geteuid() != 0) {
			CHECK(chmod(dir, 0555) == 0);
			CHECK(follow(&e) && has_history(&e, "d.flac", true, 2)); /* user.db does not wait for it */
			CHECK(chmod(dir, 0755) == 0);
		}
		follow(&e);
		CHECK(lists_only(&e, "Playlists/p.m3u8", "d.flac") && has_history(&e, "d.flac", true, 2));
		lib_moves_t m;
		CHECK(!library_moves(e.lib, &m));

		if (geteuid() != 0) { /* not for ever */
			move_outside(&e, "d.flac", "e.flac");
			CHECK(scan(e.lib) && chmod(dir, 0555) == 0);
			for (int i = 0; i < 5; i++) follow(&e);
			CHECK(chmod(dir, 0755) == 0 && !library_moves(e.lib, &m));
		}
	}
	env_free(&e);
}

/* While something holds library.db, user.db and the playlists follow without it; what is left is done later. */
static void test_filemove_follow_busy(void) {
	env_t e;
	env_init(&e);
	copy_fixture(&e, "a.flac");
	if (env_open(&e)) {
		give_history(&e, "a.flac", true, 2);
		move_outside(&e, "a.flac", "b.flac");
		CHECK(scan(e.lib));
		library_writer_t *w = library_writer_open(e.lib);
		CHECK(w && library_writer_begin(w));
		CHECK(follow(&e) && has_history(&e, "b.flac", true, 2));
		lib_moves_t m;
		CHECK(library_moves(e.lib, &m));
		library_moves_free(&m);
		CHECK(library_writer_commit(w));
		library_writer_close(w);
		CHECK(!follow(&e) && has_history(&e, "b.flac", true, 2) && !library_moves(e.lib, &m));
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

static bool album_id_in(const env_t *e, const char *folder, char *out, size_t cap) {
	lib_album_t al[8];
	size_t n = library_albums(e->lib, NULL, 0, 8, al);
	for (size_t i = 0; i < n; i++)
		if (library_album_identity(e->lib, al[i].id, out, cap) && strstr(out, folder)) return true;
	return false;
}

/* An untagged folder's album is favourite: files moved into another folder's album leave that one as it was; the
 * folders' names exchanged, the favourite goes with the files. */
static void test_filemove_follow_albums(void) {
	env_t e;
	env_init(&e);
	make_dir(&e, "Tape");
	make_dir(&e, "Reel");
	copy_from(&e, "build/fixtures/mono_s16_44k.wav", "Tape/x.wav");
	copy_from(&e, "build/fixtures/book_whole.wav", "Reel/own.wav");
	if (env_open(&e)) {
		char tape[512], reel[512];
		CHECK(album_id_in(&e, "Tape", tape, sizeof tape) && album_id_in(&e, "Reel", reel, sizeof reel));
		CHECK(userdata_set_favourite_album(e.ud, tape, true, 1));
		move_outside(&e, "Tape", "T");
		move_outside(&e, "Reel", "Tape");
		move_outside(&e, "T", "Reel");
		CHECK(scan(e.lib) && follow(&e));
		CHECK(userdata_is_favourite_album(e.ud, reel) && !userdata_is_favourite_album(e.ud, tape));
		move_outside(&e, "Reel/x.wav", "Tape/x.wav");
		CHECK(scan(e.lib) && follow(&e));
		CHECK(!userdata_is_favourite_album(e.ud, tape));
	}
	env_free(&e);
}

/* A book's place is under its first file: another first since a rename, and one the new path has already. */
static void test_filemove_follow_books(void) {
	env_t e;
	env_init(&e);
	make_dir(&e, "Audiobooks");
	make_dir(&e, "Audiobooks/X");
	copy_from(&e, "build/fixtures/mono_s16_44k.wav", "Audiobooks/X/1.wav");
	copy_from(&e, "build/fixtures/book_whole.wav", "Audiobooks/X/2.wav");
	copy_from(&e, "build/fixtures/tone.mp3", "Audiobooks/a.mp3");
	if (env_open(&e)) {
		userdata_book_t b = {.file = "Audiobooks/X/1.wav", .pos_ms = 300, .played_at = 5}, g;
		CHECK(userdata_book_put(e.ud, "Audiobooks/X/1.wav", &b));
		CHECK(userdata_bookmark_add(e.ud, "Audiobooks/X/1.wav", "Audiobooks/X/1.wav", 10, 1));
		move_outside(&e, "Audiobooks/X/1.wav", "Audiobooks/X/9.wav");
		CHECK(scan(e.lib) && follow(&e));
		CHECK(userdata_book_get(e.ud, "Audiobooks/X/2.wav", &g) && strcmp(g.file, "Audiobooks/X/9.wav") == 0 && g.pos_ms == 300);
		CHECK(!userdata_book_get(e.ud, "Audiobooks/X/1.wav", &g) && !userdata_book_get(e.ud, "Audiobooks/X/9.wav", &g));
		/* The first two exchanged: the key's path stays, the file's does not. */
		move_outside(&e, "Audiobooks/X/2.wav", "Audiobooks/X/t");
		move_outside(&e, "Audiobooks/X/9.wav", "Audiobooks/X/2.wav");
		move_outside(&e, "Audiobooks/X/t", "Audiobooks/X/9.wav");
		CHECK(scan(e.lib) && follow(&e));
		CHECK(userdata_book_get(e.ud, "Audiobooks/X/2.wav", &g) && strcmp(g.file, "Audiobooks/X/2.wav") == 0 && g.pos_ms == 300);

		userdata_book_t old = {.file = "Audiobooks/a.mp3", .pos_ms = 50, .played_at = 5},
						now = {.file = "Audiobooks/b.mp3", .pos_ms = 7, .played_at = 6};
		CHECK(userdata_book_put(e.ud, "Audiobooks/a.mp3", &old));
		move_outside(&e, "Audiobooks/a.mp3", "Audiobooks/b.mp3");
		CHECK(scan(e.lib) && userdata_book_put(e.ud, "Audiobooks/b.mp3", &now) && follow(&e));
		CHECK(!userdata_book_get(e.ud, "Audiobooks/a.mp3", &g));
		CHECK(userdata_book_get(e.ud, "Audiobooks/b.mp3", &g) && g.pos_ms == 7 && strcmp(g.file, "Audiobooks/b.mp3") == 0);
	}
	env_free(&e);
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

/* A song deleted and the next ones renumbered over it: its history and its line go, not to the song that took its place. */
static void test_filemove_follow_deleted_renumbered(void) {
	env_t e;
	env_init(&e);
	make_dir(&e, "Playlists");
	copy_from(&e, ALBUM(1), "01.flac");
	copy_from(&e, ALBUM(2), "02.flac");
	copy_from(&e, ALBUM(3), "03.flac");
	write_text(&e, LIST, "#EXTM3U\n#EXTINF:1,one\n../01.flac\n#EXTINF:1,two\n../02.flac\n../03.flac\n");
	if (env_open(&e)) {
		give_history(&e, "01.flac", true, 9);
		give_history(&e, "02.flac", false, 2);
		give_history(&e, "03.flac", true, 4);
		remove_file(&e, "01.flac");
		move_outside(&e, "02.flac", "01.flac");
		move_outside(&e, "03.flac", "02.flac");
		CHECK(scan(e.lib) && follow(&e));
		CHECK(has_history(&e, "01.flac", false, 2) && has_history(&e, "02.flac", true, 4) && has_history(&e, "03.flac", false, 0));
		CHECK(reads(&e, LIST, "#EXTM3U\n#EXTINF:1,two\n../01.flac\n../02.flac\n"));
		/* Another version put in a song's place, nothing moved: it is that song still. */
		copy_from(&e, ALBUM(1), "02.flac");
		CHECK(scan(e.lib) && !follow(&e) && has_history(&e, "02.flac", true, 4));
	}
	env_free(&e);
}

/* Songs with a title and no other tag are told apart by it; files with none by their mtime. */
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
	copy_from(&e, "build/fixtures/mono_s16_44k.wav", "01.wav");
	copy_from(&e, "build/fixtures/mono_s16_44k.wav", "02.wav");
	char cmd[400];
	snprintf(cmd, sizeof cmd, "touch -d @1700000000 '%s/01.wav' && touch -d @1700009000 '%s/02.wav'", e.root, e.root);
	CHECK(system(cmd) == 0);
	if (env_open(&e)) {
		give_history(&e, "01.wav", true, 1);
		give_history(&e, "02.wav", false, 5);
		move_outside(&e, "02.wav", "03.wav");
		move_outside(&e, "01.wav", "02.wav");
		CHECK(scan(e.lib) && follow(&e));
		CHECK(has_history(&e, "01.wav", false, 0) && has_history(&e, "02.wav", true, 1) && has_history(&e, "03.wav", false, 5));
	}
	env_free(&e);
}

/* A song renamed, and another of its length put at its old name. */
static void test_filemove_follow_replaced(void) {
	env_t e;
	env_init(&e);
	put_tagged(&e, "x.flac", "", 1700000000);
	if (env_open(&e)) {
		give_history(&e, "x.flac", true, 3);
		move_outside(&e, "x.flac", "y.flac");
		put_tagged(&e, "x.flac", OTHER_SONG, 1700005000);
		CHECK(scan(e.lib) && follow(&e));
		CHECK(has_history(&e, "x.flac", false, 0) && has_history(&e, "y.flac", true, 3));
	}
	env_free(&e);
}

/* Files that move again after a scan cut short: what was there before it is what is followed. */
static void test_filemove_follow_cut_short_again(void) {
	for (int k = 0; k < 4; k++) {
		env_t e;
		env_init(&e);
		copy_from(&e, ALBUM(1), "a.flac");
		if (env_open(&e)) {
			give_history(&e, "a.flac", true, 3);
			move_outside(&e, "a.flac", "b.flac");
			if (k == 0) { /* what replaced it moves on */
				copy_from(&e, ALBUM(2), "a.flac");
				put_only(&e, "a.flac");
				move_outside(&e, "a.flac", "c.flac");
				CHECK(scan(e.lib) && follow(&e));
				CHECK(has_history(&e, "b.flac", true, 3) && has_history(&e, "c.flac", false, 0) && has_history(&e, "a.flac", false, 0));
			} else if (k == 1) { /* it moves on */
				put_only(&e, "b.flac");
				move_outside(&e, "b.flac", "c.flac");
				CHECK(scan(e.lib) && follow(&e) && has_history(&e, "c.flac", true, 3) && has_history(&e, "b.flac", false, 0));
			} else if (k == 2) { /* it goes back, and moves after a whole scan */
				copy_from(&e, ALBUM(2), "a.flac");
				put_only(&e, "a.flac");
				put_only(&e, "b.flac");
				move_outside(&e, "b.flac", "a.flac");
				CHECK(scan(e.lib) && !follow(&e) && has_history(&e, "a.flac", true, 3) && has_history(&e, "b.flac", false, 0));
				move_outside(&e, "a.flac", "d.flac");
				CHECK(scan(e.lib) && follow(&e) && has_history(&e, "d.flac", true, 3));
			} else { /* cut short twice */
				put_only(&e, "b.flac");
				move_outside(&e, "b.flac", "c.flac");
				copy_from(&e, ALBUM(2), "b.flac");
				put_only(&e, "b.flac");
				put_only(&e, "c.flac");
				CHECK(scan(e.lib) && follow(&e) && has_history(&e, "c.flac", true, 3) && has_history(&e, "b.flac", false, 0));
			}
			CHECK(nothing_waits(&e));
		}
		env_free(&e);
	}
}

/* What is known at start-up is a scan old: user.db follows it, the playlists wait for the next whole scan. */
static void test_filemove_follow_start_up(void) {
	for (int k = 0; k < 3; k++) {
		env_t e;
		env_init(&e);
		make_dir(&e, "Playlists");
		copy_from(&e, ALBUM(1), "a.flac");
		write_text(&e, LIST, "../a.flac\n");
		if (env_open(&e)) {
			char err[256];
			const char *now = k == 0 ? "a.flac" : k == 1 ? "c.flac" : "b.flac", *want = k == 0 ? "../a.flac\n" : k == 1 ? "../c.flac\n" : "../b.flac\n";
			give_history(&e, "a.flac", true, 3);
			move_outside(&e, "a.flac", "b.flac");
			CHECK(scan(e.lib));
			library_close(e.lib); /* and the power goes; the card is changed again */
			CHECK((e.lib = library_open(e.root, e.db, err, sizeof err)) != NULL);
			if (k < 2) move_outside(&e, "b.flac", now);
			else copy_from(&e, ALBUM(2), "a.flac");
			CHECK(follow(&e) && has_history(&e, "b.flac", true, 3) && reads(&e, LIST, "../a.flac\n"));
			char from[256], to[256];
			path_in(&e, now, from, sizeof from);
			path_in(&e, "z.flac", to, sizeof to);
			CHECK(filemove_run(e.lib, e.ud, from, to, NULL, NULL, NULL) == FM_WAITS && exists(&e, now) && !exists(&e, "z.flac"));
			CHECK(scan(e.lib));
			follow(&e);
			CHECK(has_history(&e, now, true, 3) && reads(&e, LIST, want) && nothing_waits(&e));
			CHECK(filemove_run(e.lib, e.ud, from, to, NULL, NULL, NULL) == FM_OK && has_history(&e, "z.flac", true, 3));
			CHECK(lists_only(&e, LIST, "z.flac"));
		}
		env_free(&e);
	}
}

/* A playlist that cannot be written holds up no other, nor is another, edited since, gone over again; Files waits. */
static void test_filemove_follow_one_unwritable(void) {
	if (geteuid() == 0) return;
	env_t e;
	env_init(&e);
	make_dir(&e, "Playlists");
	make_dir(&e, "A");
	copy_from(&e, ALBUM(1), "01.flac");
	copy_from(&e, ALBUM(2), "02.flac");
	copy_from(&e, ALBUM(3), "04.flac");
	write_text(&e, "A/a.m3u8", "../01.flac\n");
	write_text(&e, "Playlists/q.m3u8", "../02.flac\n");
	write_text(&e, LIST, "../04.flac\n");
	if (env_open(&e)) {
		char dir[256], from[256], to[256];
		path_in(&e, "A", dir, sizeof dir);
		path_in(&e, "02.flac", from, sizeof from);
		path_in(&e, "09.flac", to, sizeof to);
		move_outside(&e, "02.flac", "03.flac");
		move_outside(&e, "01.flac", "02.flac");
		CHECK(scan(e.lib) && chmod(dir, 0555) == 0);
		follow(&e);
		CHECK(reads(&e, "Playlists/q.m3u8", "../03.flac\n") && reads(&e, "A/a.m3u8", "../01.flac\n"));
		write_text(&e, LIST, "../04.flac\n../02.flac\n");
		write_text(&e, "Playlists/new.m3u8", "../02.flac\n");
		char made[256];
		path_in(&e, "Playlists/new.m3u8", made, sizeof made);
		CHECK(library_playlist_saved(e.lib, made) > 0);
		CHECK(filemove_run(e.lib, e.ud, from, to, NULL, NULL, NULL) == FM_WAITS && exists(&e, "02.flac"));
		/* More moves: it is behind by two scans, the others by one. */
		move_outside(&e, "04.flac", "05.flac");
		CHECK(scan(e.lib));
		follow(&e);
		CHECK(chmod(dir, 0755) == 0);
		follow(&e);
		CHECK(reads(&e, LIST, "../05.flac\n../02.flac\n") && reads(&e, "Playlists/new.m3u8", "../02.flac\n"));
		CHECK(reads(&e, "A/a.m3u8", "../02.flac\n") && reads(&e, "Playlists/q.m3u8", "../03.flac\n") && nothing_waits(&e));
		CHECK(filemove_run(e.lib, e.ud, from, to, NULL, NULL, NULL) == FM_OK && lists_only(&e, "A/a.m3u8", "09.flac"));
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

		/* The file of a place deleted and another in its path: back to the start of its book. */
		move_outside(&e, "Audiobooks/Y/1.wav", "Audiobooks/X/1.wav");
		copy_from(&e, "build/fixtures/aac_mono_ref.wav", "Audiobooks/X/3.wav");
		CHECK(scan(e.lib));
		follow(&e);
		CHECK(userdata_book_get(e.ud, "Audiobooks/X/1.wav", &g) && g.pos_ms == 300);
		remove_file(&e, "Audiobooks/X/2.wav");
		move_outside(&e, "Audiobooks/X/3.wav", "Audiobooks/X/2.wav");
		CHECK(scan(e.lib) && follow(&e));
		CHECK(userdata_book_get(e.ud, "Audiobooks/X/1.wav", &g) && strcmp(g.file, "Audiobooks/X/1.wav") == 0 && g.pos_ms == 0);
		CHECK(bookmarks_are(&e, "Audiobooks/X/1.wav", 1, 20));
	}
	env_free(&e);
}

/* What the recap counts goes with a song; a deleted one's plays are not the song's in its place. */
static void test_filemove_follow_play_log(void) {
	env_t e;
	env_init(&e);
	copy_from(&e, ALBUM(1), "01.flac");
	copy_from(&e, ALBUM(2), "02.flac");
	if (env_open(&e)) {
		char udb[160];
		snprintf(udb, sizeof udb, "%s/user.db", e.state);
		sql(udb, "INSERT INTO play_log(at, day, path, title, artist, album, album_identity, duration_ms) VALUES"
				 " (1, '2026-01-01', '01.flac', 'one', '', '', '', 1), (2, '2026-01-01', '02.flac', 'two', '', '', '', 1)");
		remove_file(&e, "01.flac");
		move_outside(&e, "02.flac", "01.flac");
		CHECK(scan(e.lib) && follow(&e));
		/* (a CHECK of its own: fails the statement when it does not hold) */
		sql(udb, "CREATE TEMP TABLE t(ok CHECK(ok)); INSERT INTO t SELECT count(*) = 1 FROM play_log WHERE path = '01.flac' AND title = 'two';"
				 "INSERT INTO t SELECT count(*) = 2 AND count(DISTINCT path) = 2 FROM play_log");
	}
	env_free(&e);
}

/* While a scan runs: what the playlists show is written once it is over. */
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
		CHECK(library_scan_start(e.lib));
		int64_t end = now_ms() + 60000;
		while (!library_scan_whole(e.lib) && now_ms() < end) usleep(200);
		follow(&e); /* (the scan may be over by now: either way) */
		CHECK(has_history(&e, "A/2.flac", true, 2) && reads(&e, LIST, "../A/2.flac\n"));
		while (library_scan_running(e.lib) && now_ms() < end) usleep(1000);
		lib_event_t ev;
		while (library_poll_event(e.lib, &ev)) {}
		follow(&e);
		lib_playlist_t pl = {0};
		CHECK(library_playlist_by_path(e.lib, LIST, &pl) && pl.n_covers == 1 && nothing_waits(&e));
	}
	env_free(&e);
}

/* Folders whose untagged albums are favourites: one deleted, another given its name. */
static void test_filemove_follow_album_deleted(void) {
	env_t e;
	env_init(&e);
	make_dir(&e, "Tape");
	make_dir(&e, "Reel");
	copy_from(&e, "build/fixtures/mono_s16_44k.wav", "Tape/x.wav");
	copy_from(&e, "build/fixtures/book_whole.wav", "Reel/own.wav");
	if (env_open(&e)) {
		char tape[512];
		CHECK(album_id_in(&e, "Tape", tape, sizeof tape) && userdata_set_favourite_album(e.ud, tape, true, 1));
		remove_file(&e, "Tape/x.wav");
		move_outside(&e, "Reel/own.wav", "Tape/own.wav");
		CHECK(scan(e.lib));
		followed_ids = 0;
		CHECK(filemove_follow_scan(e.lib, e.ud, count_followed, NULL));
		CHECK(followed_ids == 1 && !userdata_is_favourite_album(e.ud, tape));
	}
	env_free(&e);
}

void run_filemove_tests(void) {
	RUN(test_filemove_follow_deleted_renumbered);
	RUN(test_filemove_follow_few_tags);
	RUN(test_filemove_follow_replaced);
	RUN(test_filemove_follow_cut_short_again);
	RUN(test_filemove_follow_start_up);
	RUN(test_filemove_follow_one_unwritable);
	RUN(test_filemove_follow_book_split);
	RUN(test_filemove_follow_play_log);
	RUN(test_filemove_follow_during_scan);
	RUN(test_filemove_follow_album_deleted);
	RUN(test_filemove_follow_renumbered);
	RUN(test_filemove_follow_again);
	RUN(test_filemove_follow_path_reused);
	RUN(test_filemove_follow_scan_cut_short);
	RUN(test_filemove_follow_old_copy);
	RUN(test_filemove_follow_retagged);
	RUN(test_filemove_follow_waiting);
	RUN(test_filemove_follow_busy);
	RUN(test_filemove_follow_playlist_covers);
	RUN(test_filemove_follow_albums);
	RUN(test_filemove_follow_books);
	RUN(test_filemove_follow_scan);
	RUN(test_filemove_follow_two_scans);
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
