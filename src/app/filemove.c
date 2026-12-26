#include "src/app/filemove.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "src/core/fsutil.h"
#include "src/library/plfile.h"

#define PATH_CAP 4096
#define RENAMING_SUFFIX ".koto-renaming"
#define NAME_MAX_BYTES 255 /* a name's bytes, at most (exFAT's and ext4's) */

static int64_t now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* path is dir or under it ("<dir>/..."), compared as spelled (the library's paths and the caller's are canonical). */
static bool at_or_under(const char *path, const char *dir) {
	size_t n = strlen(dir);
	return strncmp(path, dir, n) == 0 && (path[n] == '\0' || path[n] == '/');
}

/* *s (malloc'd) rewritten from old to new when at or under old: true when it was. *oom set when memory ran out. */
static bool repath_str(char **s, const char *old, const char *new, bool *oom) {
	if (!at_or_under(*s, old)) return false;
	size_t cap = strlen(*s) - strlen(old) + strlen(new) + 1;
	char *p = malloc(cap);
	if (!p || !fs_repath(*s, old, new, p, cap)) {
		free(p);
		*oom = true;
		return false;
	}
	free(*s);
	*s = p;
	return true;
}

/* A playlist not to be saved over (plfile_save would refuse it): skipped, logged. */
static bool skipped(const plfile_t *p, const char *path) {
	if (!p->truncated && !p->unreadable) return false;
	fprintf(stderr, "filemove: playlist %s not rewritten: %s\n", path, p->truncated ? "too long" : "unreadable");
	return true;
}

/* Its entries at or under old_abs rewritten to new_abs: how many. */
static size_t repath_entries(plfile_t *p, const char *old_abs, const char *new_abs, bool *oom) {
	size_t changed = 0;
	for (size_t i = 0; i < p->n; i++) changed += repath_str(&p->entries[i], old_abs, new_abs, oom);
	return changed;
}

static bool save(const plfile_t *p, library_t *lib) {
	pl_err_t rc = plfile_save(p, library_root(lib), library_extinf, lib);
	if (rc != PL_OK) fprintf(stderr, "filemove: cannot save playlist %s (%d)\n", p->path, (int)rc);
	return rc == PL_OK;
}

/* A playlist loaded before the move, now at its new place (it was at or under old_abs): its entries, path and folder
 * follow, and it is saved there when what it writes changed (a new folder, or an entry moved). */
static bool resave_moved(plfile_t *p, library_t *lib, const char *old_abs, const char *new_abs) {
	bool oom = false;
	size_t changed = repath_entries(p, old_abs, new_abs, &oom);
	char *old_dir = p->dir;
	if (!repath_str(&p->path, old_abs, new_abs, &oom)) {
		fprintf(stderr, "filemove: out of memory for playlist %s\n", p->path);
		return false;
	}
	const char *slash = strrchr(p->path, '/');
	p->dir = slash ? strndup(p->path, (size_t)(slash - p->path)) : NULL;
	if (!p->dir) {
		p->dir = old_dir;
		fprintf(stderr, "filemove: out of memory for playlist %s\n", p->path);
		return false;
	}
	bool moved_dir = strcmp(p->dir, old_dir) != 0;
	free(old_dir);
	if (oom) fprintf(stderr, "filemove: out of memory for playlist %s: some entries not moved\n", p->path);
	bool ok = (!changed && !moved_dir) || save(p, lib);
	return ok && !oom;
}

/* A playlist elsewhere: loaded, and saved when an entry was at or under old_abs. */
static bool resave_other(const char *path, library_t *lib, const char *old_abs, const char *new_abs) {
	plfile_t p;
	pl_err_t rc = plfile_load(path, library_root(lib), &p);
	bool ok = true;
	if (rc != PL_OK) {
		fprintf(stderr, "filemove: cannot read playlist %s (%d)\n", path, (int)rc);
		ok = false;
	} else if (!skipped(&p, path)) {
		bool oom = false;
		if (repath_entries(&p, old_abs, new_abs, &oom)) ok = save(&p, lib);
		if (oom) {
			fprintf(stderr, "filemove: out of memory for playlist %s: some entries not moved\n", path);
			ok = false;
		}
	}
	plfile_free(&p);
	return ok;
}

/* library.db, then user.db (even when the library could not: the next scan then finds the files where user.db has
 * them, and its rows match). False when either failed (logged). */
static bool follow_databases(library_t *lib, userdata_t *ud, const char *old_abs, const char *new_abs,
							 fm_followed_fn followed, void *ctx) {
	char old_rel[1024], new_rel[1024];
	if (!library_rel(lib, old_abs, old_rel, sizeof old_rel) || !library_rel(lib, new_abs, new_rel, sizeof new_rel)) {
		fprintf(stderr, "filemove: %s or %s is not under the library root\n", old_abs, new_abs);
		return false;
	}
	char **old_ids = NULL, **new_ids = NULL;
	size_t n_ids = 0;
	bool busy = false;
	bool ok = library_paths_moved(lib, old_rel, new_rel, &old_ids, &new_ids, &n_ids, &busy);
	if (!ok)
		fprintf(stderr, "filemove: library.db did not follow %s -> %s%s (the next scan repairs it)\n", old_rel,
				new_rel, busy ? ": a scan holds it" : "");
	if (ud && !userdata_paths_moved(ud, old_rel, new_rel, (const char *const *)old_ids, (const char *const *)new_ids,
									n_ids)) {
		fprintf(stderr, "filemove: user.db did not follow %s -> %s\n", old_rel, new_rel);
		ok = false;
	}
	if (followed) followed(ctx, old_rel, new_rel, (const char *const *)old_ids, (const char *const *)new_ids, n_ids);
	library_free_paths(old_ids, n_ids);
	library_free_paths(new_ids, n_ids);
	return ok;
}

static int (*rename_fn)(const char *, const char *) = rename;

void filemove_rename_fn_for_test(int (*fn)(const char *, const char *)) {
	rename_fn = fn ? fn : rename;
}

/* The folder abs is in ("/" for a path right under it), and abs's last part. False when it does not fit. */
static bool split(const char *abs, char *dir, size_t cap, const char **base) {
	const char *slash = strrchr(abs, '/');
	if (!slash || !slash[1]) return false;
	*base = slash + 1;
	size_t n = slash == abs ? 1 : (size_t)(slash - abs);
	if (n >= cap) return false;
	memcpy(dir, abs, n);
	dir[n] = '\0';
	return true;
}

bool filemove_listed(const char *abs) {
	char dir[PATH_CAP];
	const char *base;
	if (!abs || !split(abs, dir, sizeof dir, &base)) return false;
	DIR *d = opendir(dir);
	if (!d) return false;
	bool found = false;
	struct dirent *e;
	while (!found && (e = readdir(d))) found = strcmp(e->d_name, base) == 0;
	closedir(d);
	return found;
}

bool filemove_rename_two_step(const char *old_abs, const char *new_abs) {
	char temp[PATH_CAP];
	const char *base;
	if (!split(new_abs, temp, sizeof temp, &base)) return false;
	size_t dn = strlen(temp), bn = strlen(base), sn = strlen(RENAMING_SUFFIX);
	int w = 1 + bn + sn <= NAME_MAX_BYTES
				? snprintf(temp + dn, sizeof temp - dn, "%s.%s%s", dn == 1 ? "" : "/", base, RENAMING_SUFFIX)
				: snprintf(temp + dn, sizeof temp - dn, "%s%s", dn == 1 ? "" : "/", RENAMING_SUFFIX);
	if (w < 0 || (size_t)w >= sizeof temp - dn) return false;
	struct stat st;
	if (lstat(temp, &st) == 0 || errno != ENOENT) { /* rename(2) would replace it */
		fprintf(stderr, "filemove: %s is in the way of renaming %s\n", temp, old_abs);
		return false;
	}
	if (rename_fn(old_abs, temp) != 0) {
		fprintf(stderr, "filemove: cannot rename %s to %s: %s\n", old_abs, temp, strerror(errno));
		return false;
	}
	/* The temporary name still there after a rename that said yes: the second name was the same file too (a hard
	 * link), and nothing moved. */
	bool moved = rename_fn(temp, new_abs) == 0;
	if (!moved || lstat(temp, &st) == 0) {
		if (!moved) fprintf(stderr, "filemove: cannot rename %s to %s: %s\n", temp, new_abs, strerror(errno));
		else fprintf(stderr, "filemove: %s stays: %s is the same file\n", temp, new_abs);
		if (rename_fn(temp, old_abs) != 0)
			fprintf(stderr, "filemove: cannot put %s back at %s: %s\n", temp, old_abs, strerror(errno));
		return false;
	}
	return true;
}

/* old_abs and new_abs, spelled apart, are one file: the card ignores case, so a change of case alone looks up the
 * file it renames, and rename(2) then says yes having changed nothing. */
static bool same_file(const char *old_abs, const char *new_abs) {
	struct stat a, b;
	return strcmp(old_abs, new_abs) != 0 && lstat(old_abs, &a) == 0 && lstat(new_abs, &b) == 0 &&
		   a.st_dev == b.st_dev && a.st_ino == b.st_ino;
}

static bool rename_any(const char *old_abs, const char *new_abs) {
	if (same_file(old_abs, new_abs)) return filemove_rename_two_step(old_abs, new_abs);
	if (rename_fn(old_abs, new_abs) == 0) return true;
	fprintf(stderr, "filemove: cannot rename %s to %s: %s\n", old_abs, new_abs, strerror(errno));
	return false;
}

/* The rename, made to hold: through a temporary name when the two names are one file (a change of case), then
 * confirmed by new_abs's own spelling in its folder (else put back, as far as it can be), and the folders synced so
 * it survives a power cut. False when it was not made (logged). */
static bool rename_checked(const char *old_abs, const char *new_abs) {
	if (!rename_any(old_abs, new_abs)) return false;
	if (!filemove_listed(new_abs)) {
		fprintf(stderr, "filemove: %s is not in its folder under that name after the rename\n", new_abs);
		if (!filemove_listed(old_abs) && !rename_any(new_abs, old_abs))
			fprintf(stderr, "filemove: cannot put %s back at %s\n", new_abs, old_abs);
		return false;
	}
	char a[PATH_CAP] = "", b[PATH_CAP];
	const char *base;
	if (split(old_abs, a, sizeof a, &base)) fs_sync_dir(a);
	if (split(new_abs, b, sizeof b, &base) && strcmp(a, b) != 0) fs_sync_dir(b);
	return true;
}

fm_result_t filemove_run(library_t *lib, userdata_t *ud, const char *old_abs, const char *new_abs,
						 fm_renamed_fn renamed, fm_followed_fn followed, void *ctx) {
	filemove_follow_scan(lib, ud, followed, ctx); /* what cannot follow yet goes along with this rename */
	int64_t t0 = now_ms();
	bool ok = true;
	char **paths = NULL;
	size_t n_paths = 0;
	plfile_t *moved = NULL; /* the playlists at or under old_abs, loaded before the rename */
	size_t n_moved = 0;
	if (lib) {
		if (!library_playlist_paths(lib, &paths, &n_paths)) {
			fprintf(stderr, "filemove: cannot list the playlists\n");
			ok = false;
		}
		moved = calloc(n_paths ? n_paths : 1, sizeof *moved);
		if (!moved) {
			fprintf(stderr, "filemove: out of memory for the playlists\n");
			ok = false;
		}
		for (size_t i = 0; moved && i < n_paths; i++) {
			if (!at_or_under(paths[i], old_abs)) continue;
			plfile_t *p = &moved[n_moved];
			pl_err_t rc = plfile_load(paths[i], library_root(lib), p);
			if (rc != PL_OK) {
				fprintf(stderr, "filemove: cannot read playlist %s (%d)\n", paths[i], (int)rc);
				ok = false;
				plfile_free(p);
			} else if (skipped(p, paths[i])) {
				plfile_free(p);
			} else {
				n_moved++;
			}
		}
	}

	fm_result_t res;
	if (!rename_checked(old_abs, new_abs)) {
		res = FM_RENAME_FAILED;
	} else {
		if (renamed) renamed(ctx, old_abs, new_abs);
		if (lib && !follow_databases(lib, ud, old_abs, new_abs, followed, ctx)) ok = false;
		for (size_t i = 0; i < n_moved; i++)
			if (!resave_moved(&moved[i], lib, old_abs, new_abs)) ok = false;
		for (size_t i = 0; i < n_paths; i++)
			if (!at_or_under(paths[i], old_abs) && !resave_other(paths[i], lib, old_abs, new_abs)) ok = false;
		res = ok ? FM_OK : FM_FOLLOW_PARTIAL;
		printf("filemove: %s -> %s in %lld ms%s\n", old_abs, new_abs, (long long)(now_ms() - t0),
			   ok ? "" : " (partly followed)");
	}
	for (size_t i = 0; i < n_moved; i++) plfile_free(&moved[i]);
	free(moved);
	library_free_paths(paths, n_paths);
	return res;
}

/* --- what a scan found moved on a computer -------------------------------------- */

/* The files scans found moved, by old path within each batch. */
typedef struct {
	const char *old, *new;
} move_t;
typedef struct {
	const char *root;
	struct {
		move_t *v, *taken; /* taken: old paths of earlier scans' where another file is */
		size_t n, n_taken;
	} *m;
	size_t n;
} follow_t;

static int cmp_moves(const void *a, const void *b) {
	return strcmp(((const move_t *)a)->old, ((const move_t *)b)->old);
}

static const move_t *find_move(const move_t *v, size_t n, const char *old) {
	move_t key = {.old = old};
	return bsearch(&key, v, n, sizeof *v, cmp_moves);
}

/* plfile_follow's: an entry's new place, through each scan's moves in turn, from the last time another file took its
 * path (moves that wait for one playlist are gone over for all). Only when nothing is at the old one any more
 * (or it is the same file: a change of case on the card): an entry whose file is there means that file, whatever moved
 * away from there. So to follow twice is to follow once, and a playlist the computer has updated already stays. */
static bool entry_moved(void *ctx, const char *abs, char **now) {
	const follow_t *f = ctx;
	const char *first = abs + strlen(f->root) + 1, *at = first;
	for (size_t i = 0; i < f->n; i++) {
		if (find_move(f->m[i].taken, f->m[i].n_taken, first)) at = first;
		const move_t *hit = find_move(f->m[i].v, f->m[i].n, at);
		if (hit) at = hit->new;
	}
	if (strcmp(at, first) == 0) return true;
	size_t cap = strlen(f->root) + strlen(at) + 2;
	char *to = malloc(cap);
	if (!to) return false;
	snprintf(to, cap, "%s/%s", f->root, at);
	struct stat st;
	bool there = lstat(abs, &st) == 0;
	if (!there && errno != ENOENT && errno != ENOTDIR) {
		free(to);
		return false;
	}
	if (there && !same_file(abs, to)) free(to);
	else *now = to;
	return true;
}

static void free_follow(follow_t *f) {
	for (size_t i = 0; f->m && i < f->n; i++) {
		free(f->m[i].v);
		free(f->m[i].taken);
	}
	free(f->m);
}

/* A batch's moves of a kind, sorted; NULL when memory ran out. */
static move_t *sorted_moves(const lib_batch_t *b, int kind, size_t *n) {
	*n = b->n[kind];
	move_t *v = malloc((*n ? *n : 1) * sizeof *v);
	for (size_t k = 0; v && k < *n; k++) v[k] = (move_t){b->olds[kind][k], b->news[kind][k]};
	if (v) qsort(v, *n, sizeof *v, cmp_moves);
	return v;
}

static bool make_follow(follow_t *f, const lib_moves_t *b) {
	if (!(f->m = calloc(b->n, sizeof *f->m))) return false;
	f->n = b->n;
	for (size_t i = 0; i < b->n; i++) {
		f->m[i].v = sorted_moves(&b->v[i], LIB_MOVED_FILE, &f->m[i].n);
		f->m[i].taken = sorted_moves(&b->v[i], LIB_MOVED_TAKEN, &f->m[i].n_taken);
		if (!f->m[i].v || !f->m[i].taken) return false;
	}
	return true;
}

/* The library's playlists follow the moves, each by itself: one that cannot be written holds up no other. False when any
 * is to be tried again. */
static bool playlists_follow(library_t *lib, const lib_moves_t *moves) {
	int64_t t0 = now_ms();
	follow_t f = {.root = library_root(lib)};
	char **paths = NULL;
	size_t n = 0, files = 0, entries = 0, left = 0;
	bool ok = make_follow(&f, moves) && library_playlist_paths(lib, &paths, &n);
	if (!ok) fprintf(stderr, "filemove: cannot list the playlists or the moves\n");
	for (size_t i = 0; ok && i < n; i++) {
		size_t changed;
		pl_err_t rc = plfile_follow(paths[i], f.root, entry_moved, &f, &changed);
		struct stat st;
		if (rc != PL_OK) fprintf(stderr, "filemove: playlist %s did not follow (%d)\n", paths[i], (int)rc);
		/* (one too long or not text would not the next time either, nor one that is gone) */
		if (rc == PL_IO && !(lstat(paths[i], &st) != 0 && (errno == ENOENT || errno == ENOTDIR))) left++;
		if (changed) library_playlist_saved(lib, paths[i]); /* the covers its row shows */
		files += changed > 0;
		entries += changed;
	}
	library_free_paths(paths, n);
	free_follow(&f);
	printf("filemove: %zu entries in %zu of %zu playlists followed in %lld ms, %zu to be tried again\n", entries, files, n,
		   (long long)(now_ms() - t0), left);
	return ok && !left;
}

static int book_of(void *ctx, const char *file, char *key, size_t cap) {
	return library_book_of(ctx, file, key, cap);
}

/* user.db follows. *moved: it had not yet. */
static bool userdata_follow(library_t *lib, userdata_t *ud, const lib_moves_t *m, fm_followed_fn followed, void *ctx,
							bool *moved) {
	int64_t t0 = now_ms();
	ud_moves_t *u = calloc(m->n, sizeof *u);
	if (!u) return false;
	size_t files = 0, albums = 0, before = m->n;
	for (size_t i = 0; i < m->n; i++) {
		const lib_batch_t *b = &m->v[i];
#define STRS(p) ((const char *const *)(p))
		u[i] = (ud_moves_t){.batch = b->batch,
							.olds = STRS(b->olds[LIB_MOVED_FILE]), .news = STRS(b->news[LIB_MOVED_FILE]),
							.old_ids = STRS(b->olds[LIB_MOVED_ALBUM]), .new_ids = STRS(b->news[LIB_MOVED_ALBUM]),
							.n = b->n[LIB_MOVED_FILE], .n_ids = b->n[LIB_MOVED_ALBUM]};
	}
	bool ok = userdata_files_moved(ud, u, m->n, book_of, lib, &before);
	for (size_t i = before; ok && i < m->n; i++) {
		if (followed && u[i].n_ids) followed(ctx, "/", "/", u[i].old_ids, u[i].new_ids, u[i].n_ids); /* no path is "/" */
		files += u[i].n;
		albums += u[i].n_ids;
	}
	*moved = files || albums;
	if (*moved)
		printf("filemove: user.db followed %zu files, %zu albums in %lld ms\n", files, albums, (long long)(now_ms() - t0));
	free(u);
	return ok;
}

static void scan_starting(void *ud) {
	userdata_moves_mark(ud, true);
}

void filemove_watch_scans(library_t *lib, userdata_t *ud) {
	if (lib) library_on_scan_start(lib, ud ? scan_starting : NULL, ud);
}

bool filemove_follow_scan(library_t *lib, userdata_t *ud, fm_followed_fn followed, void *ctx) {
	lib_moves_t m;
	bool moved = false, ok = true;
	if (!lib || !ud) return false;
	bool idle = !library_scan_running(lib);
	if (library_moves(lib, &m, &ok)) {
		ok = userdata_follow(lib, ud, &m, followed, ctx, &moved);
		/* While a scan holds library.db the playlists wait: their rows could not be written. */
		if (idle && playlists_follow(lib, &m) && ok && !library_moves_taken(lib, &m))
			fprintf(stderr, "filemove: the moves are taken later\n");
		library_moves_free(&m);
	}
	/* The last scan was whole and all it found is followed: the next one is marked anew. */
	if (idle && ok && !library_moves_noted(lib)) userdata_moves_mark(ud, false);
	return moved;
}
