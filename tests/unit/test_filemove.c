#include "src/app/filemove.h"
#include "src/library/plfile.h"
#include "test.h"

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

/* Playlists follow a scan's moves; not an entry whose old file is back by then. */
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
	CHECK(lists_only(&e, "Playlists/two.m3u8", "A/2.flac"));
	CHECK(!exists(&e, "Playlists/one.m3u8.koto-old") && !exists(&e, "Playlists/one.m3u8.tmp"));
	env_free(&e);
}

void run_filemove_tests(void) {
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
