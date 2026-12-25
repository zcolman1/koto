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

#define PAGE 64 /* playlist rows read at a time */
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

/* The paths (absolute) of the library's playlists, a malloc'd array of malloc'd strings, *n of them; false when
 * memory ran out (what was read is kept). */
static bool playlist_paths(library_t *lib, char ***out, size_t *n) {
	*out = NULL;
	*n = 0;
	lib_playlist_t *page = malloc(PAGE * sizeof *page);
	if (!page) return false;
	bool ok = true;
	size_t cap = 0;
	for (size_t off = 0;; off += PAGE) {
		size_t got = library_playlists(lib, off, PAGE, page);
		for (size_t i = 0; i < got && ok; i++) {
			if (*n == cap) {
				size_t ncap = cap ? cap * 2 : 16;
				char **grown = realloc(*out, ncap * sizeof *grown);
				if (!grown) {
					ok = false;
					break;
				}
				*out = grown;
				cap = ncap;
			}
			if (!((*out)[*n] = strdup(page[i].path)))
				ok = false;
			else
				(*n)++;
		}
		if (!ok || got < PAGE) break;
	}
	free(page);
	return ok;
}

static void free_paths(char **paths, size_t n) {
	for (size_t i = 0; i < n; i++) free(paths[i]);
	free(paths);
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
	int64_t t0 = now_ms();
	bool ok = true;
	char **paths = NULL;
	size_t n_paths = 0;
	plfile_t *moved = NULL; /* the playlists at or under old_abs, loaded before the rename */
	size_t n_moved = 0;
	if (lib) {
		if (!playlist_paths(lib, &paths, &n_paths)) {
			fprintf(stderr, "filemove: out of memory listing the playlists\n");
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
	free_paths(paths, n_paths);
	return res;
}

/* A scan's moves, by old path. */
typedef struct {
	const char *old, *new;
} move_t;
typedef struct {
	const char *root;
	move_t *v;
	size_t n;
} moves_t;

static int cmp_moves(const void *a, const void *b) {
	return strcmp(((const move_t *)a)->old, ((const move_t *)b)->old);
}

/* plfile_follow's: a playlist entry's new place, when a scan found it moved and that still holds: the new file is there
 * and the old one is not (or is the same file, a change of case on the card). */
static char *entry_moved(void *ctx, const char *abs) {
	const moves_t *m = ctx;
	size_t rl = strlen(m->root);
	move_t key = {.old = abs + rl + 1};
	const move_t *hit = bsearch(&key, m->v, m->n, sizeof *m->v, cmp_moves);
	if (!hit) return NULL;
	size_t cap = rl + 1 + strlen(hit->new) + 1;
	char *to = malloc(cap);
	struct stat st;
	if (!to) return NULL;
	snprintf(to, cap, "%s/%s", m->root, hit->new);
	bool gone = lstat(abs, &st) != 0 && (errno == ENOENT || errno == ENOTDIR);
	if ((gone || same_file(abs, to)) && lstat(to, &st) == 0 && S_ISREG(st.st_mode)) return to;
	free(to);
	return NULL;
}

/* The library's playlists follow the moves. One that cannot be is logged and left as it was. */
static void playlists_follow(library_t *lib, const lib_moves_t *moves) {
	moves_t m = {.root = library_root(lib), .n = moves->n[0]};
	if (!m.n) return;
	int64_t t0 = now_ms();
	char **paths = NULL;
	size_t n = 0, files = 0, entries = 0;
	m.v = malloc(m.n * sizeof *m.v);
	if (!m.v || !playlist_paths(lib, &paths, &n)) fprintf(stderr, "filemove: out of memory for the playlists\n");
	if (m.v) {
		for (size_t i = 0; i < m.n; i++) m.v[i] = (move_t){moves->olds[0][i], moves->news[0][i]};
		qsort(m.v, m.n, sizeof *m.v, cmp_moves);
		for (size_t i = 0; i < n; i++) {
			size_t changed = 0;
			pl_err_t rc = plfile_follow(paths[i], m.root, entry_moved, &m, &changed);
			if (rc != PL_OK) fprintf(stderr, "filemove: playlist %s did not follow (%d)\n", paths[i], (int)rc);
			files += changed > 0;
			entries += changed;
		}
	}
	free_paths(paths, n);
	free(m.v);
	printf("filemove: %zu entries in %zu of %zu playlists followed in %lld ms\n", entries, files, n,
		   (long long)(now_ms() - t0));
}

bool filemove_follow_scan(library_t *lib, userdata_t *ud, fm_followed_fn followed, void *ctx) {
	lib_moves_t m;
	if (!lib || !ud || !library_moves(lib, &m)) return false;
	playlists_follow(lib, &m); /* first: a power cut before the moves are taken has them all followed again */
	int64_t t0 = now_ms();
	const char *const *old_ids = (const char *const *)m.olds[1], *const *new_ids = (const char *const *)m.news[1];
	bool ok = userdata_files_moved(ud, (const char *const *)m.olds[0], (const char *const *)m.news[0], m.n[0], old_ids,
								   new_ids, m.n[1]);
	if (ok) {
		if (followed && m.n[1]) followed(ctx, "/", "/", old_ids, new_ids, m.n[1]); /* no path under the root is "/" */
		if (!library_moves_taken(lib, &m)) fprintf(stderr, "filemove: the moves are taken again later\n");
		printf("filemove: user.db followed %zu files, %zu albums in %lld ms\n", m.n[0], m.n[1],
			   (long long)(now_ms() - t0));
	}
	library_moves_free(&m);
	return ok;
}
