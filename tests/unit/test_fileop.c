#include "src/app/fileop.h"
#include "test.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <unistd.h>

/* Every test works under its own fresh temporary directory, and only there. */
typedef struct {
	char dir[64];
} tmp_t;

static bool tmp_init(tmp_t *t) {
	strcpy(t->dir, "/tmp/r1fopXXXXXX");
	bool ok = mkdtemp(t->dir) != NULL;
	CHECK(ok);
	return ok;
}

static void tmp_free(tmp_t *t) {
	if (strncmp(t->dir, "/tmp/r1fop", 10) != 0 || strchr(t->dir, '\'')) return; /* never anything else */
	char cmd[256];
	snprintf(cmd, sizeof cmd, "chmod -R u+rwx '%s'; rm -rf '%s'", t->dir, t->dir);
	CHECK(system(cmd) == 0);
}

static void path_of(const tmp_t *t, const char *rel, char *out, size_t cap) {
	snprintf(out, cap, "%s/%s", t->dir, rel);
}

static void make_dir(const tmp_t *t, const char *rel) {
	char p[256];
	path_of(t, rel, p, sizeof p);
	CHECK(mkdir(p, 0755) == 0);
}

static void make_file(const tmp_t *t, const char *rel, size_t size) {
	char p[256];
	path_of(t, rel, p, sizeof p);
	FILE *f = fopen(p, "wb");
	CHECK(f != NULL);
	if (!f) return;
	for (size_t i = 0; i < size; i++) fputc('x', f);
	fclose(f);
}

static bool exists(const tmp_t *t, const char *rel) {
	char p[256];
	struct stat st;
	path_of(t, rel, p, sizeof p);
	return lstat(p, &st) == 0;
}

/* a/ holds 5 files in nested folders (657 bytes) and an empty folder. */
static void make_tree(const tmp_t *t) {
	make_dir(t, "a");
	make_dir(t, "a/b");
	make_dir(t, "a/b/c");
	make_dir(t, "a/empty");
	make_file(t, "a/1.flac", 100);
	make_file(t, "a/2.flac", 200);
	make_file(t, "a/x.cue", 7);
	make_file(t, "a/b/3.flac", 300);
	make_file(t, "a/b/c/cover.jpg", 50);
}

static void test_fileop_count_tree(void) {
	tmp_t t;
	if (!tmp_init(&t)) return;
	make_tree(&t);
	char p[256];
	size_t files = 9;
	uint64_t bytes = 9;
	path_of(&t, "a", p, sizeof p);
	CHECK(fileop_count_tree(p, &files, &bytes));
	CHECK(files == 5 && bytes == 657);
	path_of(&t, "a/b/3.flac", p, sizeof p); /* a file alone */
	CHECK(fileop_count_tree(p, &files, &bytes));
	CHECK(files == 1 && bytes == 300);
	path_of(&t, "a/empty", p, sizeof p);
	CHECK(fileop_count_tree(p, &files, &bytes));
	CHECK(files == 0 && bytes == 0);
	path_of(&t, "gone", p, sizeof p);
	CHECK(!fileop_count_tree(p, &files, &bytes));
	CHECK(files == 0 && bytes == 0);
	CHECK(exists(&t, "a/b/c/cover.jpg")); /* counting deletes nothing */
	tmp_free(&t);
}

static void test_fileop_delete_tree(void) {
	tmp_t t;
	if (!tmp_init(&t)) return;
	make_tree(&t);
	make_file(&t, "keep.flac", 10);
	make_dir(&t, "ab"); /* a sibling whose name starts like it */
	make_file(&t, "ab/1.flac", 10);
	char p[256];
	size_t deleted = 9, failed = 9;
	path_of(&t, "a/2.flac", p, sizeof p); /* a file alone */
	fileop_delete_tree(p, &deleted, &failed);
	CHECK(deleted == 1 && failed == 0 && !exists(&t, "a/2.flac") && exists(&t, "a/1.flac"));
	path_of(&t, "a", p, sizeof p);
	fileop_delete_tree(p, &deleted, &failed);
	CHECK(deleted == 4 && failed == 0);
	CHECK(!exists(&t, "a"));
	CHECK(exists(&t, "keep.flac") && exists(&t, "ab/1.flac"));
	path_of(&t, "a", p, sizeof p); /* gone already: nothing to delete, nothing failed */
	fileop_delete_tree(p, &deleted, &failed);
	CHECK(deleted == 0 && failed == 0);
	tmp_free(&t);
}

/* A file in a read-only folder cannot be unlinked: the rest goes, it is counted as failed, and the folders that hold
 * it stay (not counted again). */
static void test_fileop_delete_partial(void) {
	if (geteuid() == 0) return; /* root ignores the mode */
	tmp_t t;
	if (!tmp_init(&t)) return;
	make_dir(&t, "p");
	make_dir(&t, "p/ro");
	make_dir(&t, "p/rw");
	make_file(&t, "p/ro/stuck.flac", 10);
	make_file(&t, "p/rw/1.flac", 10);
	make_file(&t, "p/2.flac", 10);
	char p[256];
	path_of(&t, "p/ro", p, sizeof p);
	CHECK(chmod(p, 0555) == 0);
	size_t files = 0;
	uint64_t bytes = 0;
	path_of(&t, "p", p, sizeof p);
	CHECK(fileop_count_tree(p, &files, &bytes) && files == 3 && bytes == 30);
	size_t deleted = 0, failed = 0;
	fileop_delete_tree(p, &deleted, &failed);
	CHECK(deleted == 2 && failed == 1);
	CHECK(exists(&t, "p/ro/stuck.flac") && !exists(&t, "p/rw") && !exists(&t, "p/2.flac"));
	tmp_free(&t);
}

/* A symlink is a file of its own: counted (no bytes) and unlinked, what it points at untouched. */
static void test_fileop_symlinks_not_followed(void) {
	tmp_t t;
	if (!tmp_init(&t)) return;
	make_dir(&t, "outside");
	make_file(&t, "outside/precious.flac", 500);
	make_dir(&t, "d");
	make_file(&t, "d/1.flac", 10);
	char target[256], link[256], p[256];
	path_of(&t, "outside", target, sizeof target);
	path_of(&t, "d/link", link, sizeof link);
	CHECK(symlink(target, link) == 0);
	size_t files = 0, deleted = 0, failed = 0;
	uint64_t bytes = 0;
	path_of(&t, "d", p, sizeof p);
	CHECK(fileop_count_tree(p, &files, &bytes) && files == 2 && bytes == 10);
	fileop_delete_tree(p, &deleted, &failed);
	CHECK(deleted == 2 && failed == 0 && !exists(&t, "d"));
	CHECK(exists(&t, "outside/precious.flac"));
	tmp_free(&t);
}

static bool wait_result(fileop_result_t *r) {
	struct pollfd pfd = {.fd = fileop_event_fd(), .events = POLLIN};
	for (int i = 0; i < 50; i++) {
		if (fileop_poll(r)) return true;
		poll(&pfd, 1, 100);
	}
	return false;
}

/* The worker: a count, then a delete, each result on the fd, in the order asked. */
static void test_fileop_worker(void) {
	tmp_t t;
	if (!tmp_init(&t)) return;
	make_tree(&t);
	CHECK(!fileop_count("/nowhere")); /* not started */
	CHECK(fileop_event_fd() < 0);
	CHECK(fileop_start());
	CHECK(fileop_event_fd() >= 0);
	CHECK(!fileop_count(""));
	char p[256];
	path_of(&t, "a", p, sizeof p);
	CHECK(fileop_count(p));
	CHECK(fileop_delete(p));
	static fileop_result_t r;
	CHECK(wait_result(&r));
	CHECK(r.kind == FILEOP_COUNT && strcmp(r.path, p) == 0 && r.files == 5 && r.bytes == 657 && r.ok);
	CHECK(wait_result(&r));
	CHECK(r.kind == FILEOP_DELETE && strcmp(r.path, p) == 0 && r.files == 5 && r.failed == 0 && r.ok);
	CHECK(!exists(&t, "a"));
	CHECK(!fileop_poll(&r));
	fileop_shutdown();
	CHECK(fileop_event_fd() < 0);
	CHECK(!fileop_delete(p));
	tmp_free(&t);
}

/* The spellings that would reach past what was meant (the card's root among them) are refused, and the walks on
 * them delete nothing. */
static void test_fileop_bad_spellings_refused(void) {
	tmp_t t;
	if (!tmp_init(&t)) return;
	make_dir(&t, "Music");
	make_dir(&t, "Music/Album");
	make_file(&t, "Music/Album/1.flac", 10);
	make_file(&t, "top.flac", 10);
	char root[128], abs[256], out[256];
	snprintf(root, sizeof root, "%s", t.dir);

	/* fileop_target: what the app deletes is root + "/" + a clean rel, or nothing. */
	const char *bad[] = {"", "/", "//", "/.", "/./", "/..", "/Music/..", "/Music/../", "/Music/.", "/Music//Album",
						 "/./Music", "/Music/../Music", "x", "x/Music"};
	for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
		snprintf(abs, sizeof abs, "%s%s", root, bad[i]);
		CHECK(!fileop_target(root, abs, out, sizeof out));
	}
	CHECK(!fileop_target(root, "/elsewhere/Music", out, sizeof out));
	snprintf(abs, sizeof abs, "%s/Music/Album/", root);
	char want[256];
	snprintf(want, sizeof want, "%s/Music/Album", root);
	CHECK(fileop_target(root, abs, out, sizeof out) && strcmp(out, want) == 0);
	snprintf(abs, sizeof abs, "%s/.hidden..x/..a", root); /* dots inside a name are a name */
	CHECK(fileop_target(root, abs, out, sizeof out));
	CHECK(!fileop_target(root, abs, out, 10)); /* does not fit */

	CHECK(!fileop_path_ok("/") && !fileop_path_ok("//") && !fileop_path_ok("rel/a") && !fileop_path_ok("") &&
		  !fileop_path_ok("/a/../b") && !fileop_path_ok("/a/./b") && !fileop_path_ok("/a//b") && !fileop_path_ok(NULL));
	CHECK(fileop_path_ok("/a") && fileop_path_ok("/a/b/") && fileop_path_ok("/a/..b"));

	/* The walks refuse them too, deleting nothing (one failure told). */
	const char *walk_bad[] = {"/Music/..", "/.", "/Music//Album", "/Music/Album/../..", "/./Music"};
	for (size_t i = 0; i < sizeof walk_bad / sizeof *walk_bad; i++) {
		snprintf(abs, sizeof abs, "%s%s", root, walk_bad[i]);
		size_t files = 9, deleted = 9, failed = 9;
		uint64_t bytes = 9;
		CHECK(!fileop_count_tree(abs, &files, &bytes) && files == 0 && bytes == 0);
		fileop_delete_tree(abs, &deleted, &failed);
		CHECK(deleted == 0 && failed == 1);
	}
	/* ("/" and a relative path are left to fileop_path_ok above: a walk is never tried on them here.) */
	size_t deleted = 9, failed = 9;
	CHECK(exists(&t, "Music/Album/1.flac") && exists(&t, "top.flac"));

	/* A trailing slash is the folder itself, for count as for delete. */
	snprintf(abs, sizeof abs, "%s/Music/", root);
	size_t files = 0;
	uint64_t bytes = 0;
	CHECK(fileop_count_tree(abs, &files, &bytes) && files == 1 && bytes == 10);
	fileop_delete_tree(abs, &deleted, &failed);
	CHECK(deleted == 1 && failed == 0 && !exists(&t, "Music") && exists(&t, "top.flac"));
	tmp_free(&t);
}

static void test_fileop_clean_path_and_under(void) {
	char out[64];
	struct {
		const char *in, *want;
	} cases[] = {{"/", "/"}, {"//", "/"}, {"/a//b/", "/a/b"}, {"/a/./b", "/a/b"}, {"/a/b/..", "/a"},
				 {"/a/../..", "/"}, {"/..", "/"}, {"/a/..b/.c", "/a/..b/.c"}, {"/r/Music/../x", "/r/x"}};
	for (size_t i = 0; i < sizeof cases / sizeof *cases; i++)
		CHECK(fileop_clean_path(cases[i].in, out, sizeof out) && strcmp(out, cases[i].want) == 0);
	CHECK(!fileop_clean_path("rel", out, sizeof out) && !fileop_clean_path(NULL, out, sizeof out));
	CHECK(!fileop_clean_path("/abcdef", out, 4));

	CHECK(fileop_at_or_under("/r/Music/Album/1.flac", "/r/Music/Album"));
	CHECK(fileop_at_or_under("/r/Music//Album/1.flac", "/r/Music/Album"));    /* a playing path spelled oddly */
	CHECK(fileop_at_or_under("/r/Music/./Album/../Album/1.flac", "/r/Music"));
	CHECK(fileop_at_or_under("/r/Music/Album", "/r/Music/Album/"));
	CHECK(!fileop_at_or_under("/r/Music/Albums/1.flac", "/r/Music/Album"));  /* a sibling whose name starts so */
	CHECK(!fileop_at_or_under("/r/Other/1.flac", "/r/Music"));
	CHECK(!fileop_at_or_under("/r/Music/../Other/1.flac", "/r/Music"));
	CHECK(!fileop_at_or_under("rel/1.flac", "/r"));
}

/* ---- Copy ------------------------------------------------------------------------ */

/* rel's bytes, malloc'd (*n its size); NULL when it cannot be read. */
static unsigned char *slurp(const tmp_t *t, const char *rel, size_t *n) {
	char p[256];
	path_of(t, rel, p, sizeof p);
	FILE *f = fopen(p, "rb");
	if (!f) return NULL;
	size_t cap = 1 << 20;
	unsigned char *b = malloc(cap);
	*n = b ? fread(b, 1, cap, f) : 0;
	fclose(f);
	return b;
}

/* A 600 KB file of varied bytes, with an old mtime: identical bytes and the same mtime come out, and no temporary
 * name is left. */
static void test_fileop_copy_file(void) {
	tmp_t t;
	if (!tmp_init(&t)) return;
	make_dir(&t, "src");
	make_dir(&t, "dst");
	char p[256], d[256];
	path_of(&t, "src/song.flac", p, sizeof p);
	FILE *f = fopen(p, "wb");
	CHECK(f != NULL);
	if (!f) return;
	for (size_t i = 0; i < 600 * 1024; i++) fputc((int)((i * 7 + i / 1000) & 0xff), f);
	fclose(f);
	struct timespec ts[2] = {{.tv_sec = 1500000000, .tv_nsec = 0}, {.tv_sec = 1400000000, .tv_nsec = 123456000}};
	CHECK(utimensat(AT_FDCWD, p, ts, 0) == 0);
	path_of(&t, "dst", d, sizeof d);
	size_t files = 9;
	uint64_t bytes = 9;
	bool cancelled = true;
	CHECK(fileop_copy_tree(p, d, NULL, NULL, &files, &bytes, &cancelled));
	CHECK(files == 1 && bytes == 600 * 1024 && !cancelled);
	size_t na = 0, nb = 0;
	unsigned char *a = slurp(&t, "src/song.flac", &na), *b = slurp(&t, "dst/song.flac", &nb);
	CHECK(a && b && na == 600 * 1024 && nb == na && memcmp(a, b, na) == 0);
	free(a);
	free(b);
	struct stat st;
	path_of(&t, "dst/song.flac", p, sizeof p);
	CHECK(lstat(p, &st) == 0 && st.st_mtim.tv_sec == 1400000000 && st.st_mtim.tv_nsec == 123456000);
	CHECK(!exists(&t, "dst/.song.flac.koto-copying"));
	CHECK(exists(&t, "src/song.flac"));
	tmp_free(&t);
}

typedef struct {
	int calls, stop_at;
	size_t files;
	uint64_t bytes;
} prog_t;

static bool on_progress(void *ud, size_t files_done, uint64_t bytes_done) {
	prog_t *p = ud;
	p->calls++;
	p->files = files_done;
	p->bytes = bytes_done;
	return p->stop_at == 0 || p->calls < p->stop_at;
}

/* Two levels, 3 files and an empty folder copied whole; a symlink is skipped. */
static void test_fileop_copy_tree(void) {
	tmp_t t;
	if (!tmp_init(&t)) return;
	make_dir(&t, "Album");
	make_dir(&t, "Album/CD2");
	make_dir(&t, "Album/empty");
	make_file(&t, "Album/1.flac", 1000);
	make_file(&t, "Album/cover.jpg", 300000);
	make_file(&t, "Album/CD2/2.flac", 2000);
	make_dir(&t, "out");
	char p[256], d[256], link[256];
	path_of(&t, "out", d, sizeof d);
	path_of(&t, "Album/link", link, sizeof link);
	CHECK(symlink(d, link) == 0);
	path_of(&t, "Album", p, sizeof p);
	prog_t pr = {0};
	size_t files = 0;
	uint64_t bytes = 0;
	bool cancelled = true;
	CHECK(fileop_copy_tree(p, d, on_progress, &pr, &files, &bytes, &cancelled));
	CHECK(files == 3 && bytes == 303000 && !cancelled);
	CHECK(pr.calls >= 3 && pr.files == 3 && pr.bytes == 303000);
	CHECK(exists(&t, "out/Album/1.flac") && exists(&t, "out/Album/cover.jpg") && exists(&t, "out/Album/CD2/2.flac"));
	CHECK(exists(&t, "out/Album/empty") && !exists(&t, "out/Album/link"));
	CHECK(!exists(&t, "out/.Album.koto-copying"));
	size_t n = 0;
	uint64_t nb = 0;
	path_of(&t, "out/Album", p, sizeof p);
	CHECK(fileop_count_tree(p, &n, &nb) && n == 3 && nb == 303000);
	struct stat st;
	CHECK(lstat(p, &st) == 0 && (st.st_mode & 0777) == 0755);
	tmp_free(&t);
}

/* fn says stop on its second call: nothing is left at either name, the source is whole. */
static void test_fileop_copy_cancel(void) {
	tmp_t t;
	if (!tmp_init(&t)) return;
	make_dir(&t, "Album");
	make_file(&t, "Album/1.flac", 600 * 1024);
	make_file(&t, "Album/2.flac", 600 * 1024);
	make_dir(&t, "out");
	make_file(&t, "out/.Album.koto-copying", 5); /* a leftover by the temporary name goes first */
	char p[256], d[256];
	path_of(&t, "Album", p, sizeof p);
	path_of(&t, "out", d, sizeof d);
	prog_t pr = {.stop_at = 2};
	size_t files = 9;
	uint64_t bytes = 0;
	bool cancelled = false;
	CHECK(!fileop_copy_tree(p, d, on_progress, &pr, &files, &bytes, &cancelled));
	CHECK(cancelled && pr.calls == 2);
	CHECK(!exists(&t, "out/Album") && !exists(&t, "out/.Album.koto-copying"));
	size_t n = 0;
	uint64_t nb = 0;
	CHECK(fileop_count_tree(p, &n, &nb) && n == 2 && nb == 2 * 600 * 1024);
	tmp_free(&t);
}

/* A file that cannot be read fails the copy (not a cancel): the temporary tree goes. */
static void test_fileop_copy_fail_cleans(void) {
	if (geteuid() == 0) return; /* root ignores the mode */
	tmp_t t;
	if (!tmp_init(&t)) return;
	make_dir(&t, "Album");
	make_file(&t, "Album/1.flac", 1000);
	make_file(&t, "Album/locked.flac", 1000);
	make_dir(&t, "out");
	char p[256], d[256];
	path_of(&t, "Album/locked.flac", p, sizeof p);
	CHECK(chmod(p, 0) == 0);
	path_of(&t, "Album", p, sizeof p);
	path_of(&t, "out", d, sizeof d);
	prog_t pr = {0};
	size_t files = 0;
	uint64_t bytes = 0;
	bool cancelled = true;
	CHECK(!fileop_copy_tree(p, d, on_progress, &pr, &files, &bytes, &cancelled));
	CHECK(!cancelled);
	CHECK(!exists(&t, "out/Album") && !exists(&t, "out/.Album.koto-copying"));
	CHECK(exists(&t, "Album/1.flac") && exists(&t, "Album/locked.flac"));
	tmp_free(&t);
}

/* dst_dir/<name> there already: refused, and what is there stays as it was. Copying a folder into itself is refused
 * too. */
static void test_fileop_copy_exists(void) {
	tmp_t t;
	if (!tmp_init(&t)) return;
	make_dir(&t, "src");
	make_file(&t, "src/1.flac", 100);
	make_dir(&t, "out");
	make_file(&t, "out/1.flac", 7);
	char p[256], d[256];
	path_of(&t, "src/1.flac", p, sizeof p);
	path_of(&t, "out", d, sizeof d);
	size_t files = 0;
	uint64_t bytes = 0;
	bool cancelled = true;
	CHECK(!fileop_copy_tree(p, d, NULL, NULL, &files, &bytes, &cancelled));
	CHECK(!cancelled);
	size_t n = 0;
	unsigned char *b = slurp(&t, "out/1.flac", &n);
	CHECK(b && n == 7);
	free(b);
	CHECK(!exists(&t, "out/.1.flac.koto-copying"));
	path_of(&t, "src", p, sizeof p);
	path_of(&t, "src", d, sizeof d);
	CHECK(!fileop_copy_tree(p, d, NULL, NULL, &files, &bytes, &cancelled));
	CHECK(!exists(&t, "src/src") && !exists(&t, "src/.src.koto-copying"));
	tmp_free(&t);
}

/* The worker: a COPY job's progress (if any) and then its end, with totals, files and the final path. A cancel with
 * no copy running leaves a queued Delete alone. */
static void test_fileop_copy_worker(void) {
	tmp_t t;
	if (!tmp_init(&t)) return;
	make_tree(&t);
	make_dir(&t, "out");
	make_file(&t, "gone.flac", 10);
	char p[256], d[256], want[256], g[256];
	path_of(&t, "a", p, sizeof p);
	path_of(&t, "out", d, sizeof d);
	path_of(&t, "out/a", want, sizeof want);
	path_of(&t, "gone.flac", g, sizeof g);
	CHECK(!fileop_copy(p, d)); /* not started */
	CHECK(fileop_start());
	CHECK(!fileop_copy("rel", d) && !fileop_copy(p, "/a/../b") && !fileop_copy(p, "/"));
	CHECK(fileop_copy(p, d));
	static fileop_result_t r;
	bool end = false;
	for (int i = 0; i < 100 && !end; i++) {
		if (!wait_result(&r)) break;
		CHECK(r.kind == FILEOP_COPY && strcmp(r.path, p) == 0 && strcmp(r.dest, want) == 0);
		CHECK(r.files_total == 5 && r.bytes_total == 657);
		end = !r.progress;
	}
	CHECK(end && r.ok && !r.cancelled && r.files == 5 && r.bytes_done == 657);
	CHECK(exists(&t, "out/a/b/c/cover.jpg") && exists(&t, "a/b/c/cover.jpg"));
	fileop_cancel_copy(p);
	CHECK(fileop_delete(g));
	CHECK(wait_result(&r));
	CHECK(r.kind == FILEOP_DELETE && r.ok && r.files == 1 && !exists(&t, "gone.flac"));
	CHECK(!fileop_poll(&r));
	fileop_shutdown();
	tmp_free(&t);
}

/* A copy's end, its progress reports skipped; false when none came. */
/* The next result that is not a copy's progress. Once a held worker's counts are done the copy queued behind them
 * runs, and its progress is handed out ahead of results already queued (fileop_poll: the progress slot first): read
 * slowly (a loaded machine), a count's result can come after one. */
static bool wait_settled(fileop_result_t *r) {
	bool got;
	while ((got = wait_result(r)) && r->kind == FILEOP_COPY && r->progress) {}
	return got;
}

static bool wait_copy_end(fileop_result_t *r) {
	for (int i = 0; i < 100; i++) {
		if (!wait_result(r)) return false;
		if (r->kind != FILEOP_COPY || !r->progress) return true;
	}
	return false;
}

/* A cancel is aimed at a copy: one asked for with none running or queued is not kept for a later copy, which then
 * completes. */
static void test_fileop_cancel_before_copy(void) {
	tmp_t t;
	if (!tmp_init(&t)) return;
	make_tree(&t);
	make_dir(&t, "out");
	char p[256], d[256];
	path_of(&t, "a", p, sizeof p);
	path_of(&t, "out", d, sizeof d);
	CHECK(fileop_start());
	fileop_cancel_copy(p);
	CHECK(fileop_copy(p, d));
	static fileop_result_t r;
	CHECK(wait_copy_end(&r));
	CHECK(r.kind == FILEOP_COPY && r.ok && !r.cancelled && r.files == 5);
	CHECK(exists(&t, "out/a/b/c/cover.jpg"));
	fileop_shutdown();
	tmp_free(&t);
}

/* A copy still queued behind another job is the one a cancel stops: it ends cancelled when its turn comes, having
 * made nothing (no temporary tree, no copy). The worker is held behind the results it cannot hand in: nine counts
 * fill the eight result slots, so the copy cannot start until those are taken. */
static void test_fileop_cancel_queued_copy(void) {
	tmp_t t;
	if (!tmp_init(&t)) return;
	make_tree(&t);
	make_dir(&t, "out");
	char p[256], d[256];
	path_of(&t, "a", p, sizeof p);
	path_of(&t, "out", d, sizeof d);
	CHECK(fileop_start());
	for (int i = 0; i < 9; i++) {
		int tries = 0;
		while (!fileop_count(p) && tries++ < 500) usleep(2000); /* the job queue holds 4 */
		CHECK(tries < 500);
	}
	int tries = 0;
	while (!fileop_copy(p, d) && tries++ < 500) usleep(2000);
	CHECK(tries < 500);
	fileop_cancel_copy(p);
	static fileop_result_t r;
	for (int i = 0; i < 9; i++) {
		CHECK(wait_settled(&r));
		CHECK(r.kind == FILEOP_COUNT && r.ok);
	}
	CHECK(wait_copy_end(&r));
	CHECK(r.kind == FILEOP_COPY && !r.ok && r.cancelled && r.files == 0);
	CHECK(!exists(&t, "out/a") && !exists(&t, "out/.a.koto-copying"));
	CHECK(!fileop_poll(&r));
	/* The next copy is not touched by it. */
	CHECK(fileop_copy(p, d));
	CHECK(wait_copy_end(&r));
	CHECK(r.kind == FILEOP_COPY && r.ok && !r.cancelled && exists(&t, "out/a/b/c/cover.jpg"));
	fileop_shutdown();
	tmp_free(&t);
}

/* A cancel names its copy: with two copies queued, a cancel of the second's source stops the second only; the first
 * (queued first, so the one an unnamed cancel would have hit) completes. The worker is held as above. */
static void test_fileop_cancel_names_its_copy(void) {
	tmp_t t;
	if (!tmp_init(&t)) return;
	make_tree(&t);
	make_dir(&t, "x");
	make_file(&t, "x/y.flac", 10);
	make_dir(&t, "out");
	char p[256], q[256], d[256];
	path_of(&t, "a", p, sizeof p);
	path_of(&t, "x", q, sizeof q);
	path_of(&t, "out", d, sizeof d);
	CHECK(fileop_start());
	for (int i = 0; i < 9; i++) {
		int tries = 0;
		while (!fileop_count(p) && tries++ < 500) usleep(2000); /* the job queue holds 4 */
		CHECK(tries < 500);
	}
	for (int k = 0; k < 2; k++) {
		int tries = 0;
		while (!fileop_copy(k ? q : p, d) && tries++ < 500) usleep(2000);
		CHECK(tries < 500);
	}
	fileop_cancel_copy(q);
	static fileop_result_t r;
	for (int i = 0; i < 9; i++) {
		CHECK(wait_settled(&r));
		CHECK(r.kind == FILEOP_COUNT && r.ok);
	}
	CHECK(wait_copy_end(&r));
	CHECK(r.kind == FILEOP_COPY && strcmp(r.path, p) == 0 && r.ok && !r.cancelled);
	CHECK(wait_copy_end(&r));
	CHECK(r.kind == FILEOP_COPY && strcmp(r.path, q) == 0 && !r.ok && r.cancelled && r.files == 0);
	CHECK(exists(&t, "out/a/b/c/cover.jpg") && !exists(&t, "out/x") && !exists(&t, "out/.x.koto-copying"));
	CHECK(!fileop_poll(&r));
	fileop_shutdown();
	tmp_free(&t);
}

/* What a job queued or running works on is busy until its result is handed in: its path, under it and above it, and
 * a copy's final and temporary paths; a sibling is not. The worker is held as above. */
static void test_fileop_busy_with(void) {
	tmp_t t;
	if (!tmp_init(&t)) return;
	make_tree(&t);
	make_dir(&t, "out");
	make_dir(&t, "x");
	make_file(&t, "gone.flac", 10);
	char p[256], d[256], g[256], q[256];
	path_of(&t, "a", p, sizeof p);
	path_of(&t, "out", d, sizeof d);
	path_of(&t, "gone.flac", g, sizeof g);
	CHECK(!fileop_busy_with(p)); /* not started */
	CHECK(fileop_start());
	CHECK(!fileop_busy_with(p));
	for (int i = 0; i < 9; i++) {
		int tries = 0;
		while (!fileop_count(g) && tries++ < 500) usleep(2000); /* the job queue holds 4 */
		CHECK(tries < 500);
	}
	int tries = 0;
	while (!fileop_copy(p, d) && tries++ < 500) usleep(2000);
	CHECK(tries < 500);
	const char *busy[] = {"a", "a/b/c", "out", "out/a", "out/a/b", "out/.a.koto-copying", "gone.flac", ""};
	for (size_t i = 0; i < sizeof busy / sizeof *busy; i++) {
		path_of(&t, busy[i], q, sizeof q);
		if (!fileop_busy_with(q)) fprintf(stderr, "not busy: %s\n", q);
		CHECK(fileop_busy_with(q));
	}
	const char *free_[] = {"x", "ab", "out2", "out/b", "gone.flac2"};
	for (size_t i = 0; i < sizeof free_ / sizeof *free_; i++) {
		path_of(&t, free_[i], q, sizeof q);
		if (fileop_busy_with(q)) fprintf(stderr, "busy: %s\n", q);
		CHECK(!fileop_busy_with(q));
	}
	static fileop_result_t r;
	for (int i = 0; i < 9; i++) CHECK(wait_settled(&r) && r.kind == FILEOP_COUNT);
	CHECK(wait_copy_end(&r) && r.kind == FILEOP_COPY && r.ok);
	CHECK(!fileop_busy_with(p) && !fileop_busy_with(g) && !fileop_busy_with(d));
	fileop_shutdown();
	CHECK(!fileop_busy_with(p));
	tmp_free(&t);
}

/* The pages of fd's first n bytes in the page cache; -1 when it cannot tell. */
static long resident(int fd, size_t n) {
	long page = sysconf(_SC_PAGESIZE);
	size_t pages = (n + (size_t)page - 1) / (size_t)page;
	void *m = mmap(NULL, n, PROT_READ, MAP_SHARED, fd, 0);
	unsigned char *v = malloc(pages);
	long got = -1;
	if (m != MAP_FAILED && v && mincore(m, n, v) == 0) {
		got = 0;
		for (size_t i = 0; i < pages; i++) got += v[i] & 1;
	}
	free(v);
	if (m != MAP_FAILED) munmap(m, n);
	return got;
}

/* A file past the 1 MB flush (3 MB and a bit) copies whole, and neither the source nor the copy is left in the page
 * cache (on a file system that has one apart from its storage: not tmpfs, so this runs under build/). */
static void test_fileop_copy_drops_cache(void) {
	char rel[] = "build/r1fopcXXXXXX", dir[4096];
	if (!mkdtemp(rel) || !realpath(rel, dir)) {
		CHECK(false);
		return;
	}
	const size_t n = 3 * 1024 * 1024 + 12345;
	char src[4200], out[4200], dst[4300];
	snprintf(src, sizeof src, "%s/song.flac", dir);
	snprintf(out, sizeof out, "%s/out", dir);
	snprintf(dst, sizeof dst, "%s/song.flac", out);
	CHECK(mkdir(out, 0755) == 0);
	unsigned char *b = malloc(n);
	CHECK(b != NULL);
	if (!b) return;
	for (size_t i = 0; i < n; i++) b[i] = (unsigned char)((i * 13 + i / 4093) & 0xff);
	int fd = open(src, O_WRONLY | O_CREAT | O_EXCL, 0644);
	CHECK(fd >= 0 && write(fd, b, n) == (ssize_t)n && fsync(fd) == 0); /* clean pages: they can go */
	if (fd >= 0) close(fd);
	size_t files = 0;
	uint64_t bytes = 0;
	bool cancelled = true;
	CHECK(fileop_copy_tree(src, out, NULL, NULL, &files, &bytes, &cancelled));
	CHECK(files == 1 && bytes == n && !cancelled);
	struct statfs sf;
	bool cache = statfs(dir, &sf) == 0 && sf.f_type != 0x01021994; /* TMPFS_MAGIC */
	int in = open(src, O_RDONLY), cp = open(dst, O_RDONLY);
	CHECK(in >= 0 && cp >= 0);
	if (cache && in >= 0 && cp >= 0) {
		long a = resident(in, n), c = resident(cp, n);
		if (a != 0 || c != 0) fprintf(stderr, "resident pages: source %ld, copy %ld\n", a, c);
		CHECK(a == 0 && c == 0);
	}
	unsigned char *got = malloc(n);
	CHECK(got && cp >= 0 && read(cp, got, n) == (ssize_t)n && memcmp(got, b, n) == 0);
	free(got);
	free(b);
	if (in >= 0) close(in);
	if (cp >= 0) close(cp);
	unlink(dst);
	unlink(src);
	rmdir(out);
	rmdir(dir);
}

void run_fileop_tests(void) {
	RUN(test_fileop_count_tree);
	RUN(test_fileop_delete_tree);
	RUN(test_fileop_delete_partial);
	RUN(test_fileop_symlinks_not_followed);
	RUN(test_fileop_worker);
	RUN(test_fileop_bad_spellings_refused);
	RUN(test_fileop_clean_path_and_under);
	RUN(test_fileop_copy_file);
	RUN(test_fileop_copy_tree);
	RUN(test_fileop_copy_cancel);
	RUN(test_fileop_copy_fail_cleans);
	RUN(test_fileop_copy_exists);
	RUN(test_fileop_copy_worker);
	RUN(test_fileop_cancel_before_copy);
	RUN(test_fileop_cancel_queued_copy);
	RUN(test_fileop_cancel_names_its_copy);
	RUN(test_fileop_busy_with);
	RUN(test_fileop_copy_drops_cache);
}
