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
	filemove_follow_scan(lib, ud, followed, ctx); /* what waits is for the files as they are now */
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

/* --- what a scan found moved on a computer -------------------------------------- */

#define PLAYLIST_TRIES 5 /* a playlist that cannot be written is left as it is after this many */

/* The playlists rewritten while a scan held library.db: their rows (with the covers they show) are written once it is
 * over. The UI thread's. */
static char **rewritten;
static size_t n_rewritten;

/* The files one scan found moved, by old path. */
typedef struct {
	const char *old, *new;
	bool over; /* another file is at the old path now */
} move_t;
typedef struct {
	int64_t batch;
	move_t *v;
	size_t n;
} moves_t;
/* The scans' moves a playlist has yet to follow, and what plfile_follow's callbacks need. */
typedef struct {
	const char *root, *path; /* path: the playlist's */
	userdata_t *ud;
	moves_t *m;
	size_t n, from;	   /* m[from..n): not followed by this playlist */
	const char **news; /* every new path, sorted */
	size_t n_news;
	bool chained; /* an old path has another file now: following twice would be wrong */
	bool oom;
	ud_follow_pl_t at;
} follow_t;

static int cmp_moves(const void *a, const void *b) {
	return strcmp(((const move_t *)a)->old, ((const move_t *)b)->old);
}

static int cmp_strs(const void *a, const void *b) {
	return strcmp(*(const char *const *)a, *(const char *const *)b);
}

static char *under(const char *root, const char *rel) {
	size_t cap = strlen(root) + strlen(rel) + 2;
	char *p = malloc(cap);
	if (p) snprintf(p, cap, "%s/%s", root, rel);
	return p;
}

/* Whether what was at mv->old is not there any more: a scan saw another file take its place, another moved there, or
 * there is none (or it is the same file, a change of case on the card). Else it was put back since. */
static bool left(follow_t *f, const move_t *mv) {
	if (mv->over || bsearch(&mv->old, f->news, f->n_news, sizeof *f->news, cmp_strs)) return true;
	struct stat st;
	char *old = under(f->root, mv->old), *new = under(f->root, mv->new);
	bool yes = old && new && ((lstat(old, &st) != 0 && (errno == ENOENT || errno == ENOTDIR)) || same_file(old, new));
	if (!old || !new) f->oom = true;
	free(old);
	free(new);
	return yes;
}

/* plfile_follow's: a playlist entry's new place, through each scan's moves in turn, when a file is there. */
static char *entry_moved(void *ctx, const char *abs) {
	follow_t *f = ctx;
	const char *first = abs + strlen(f->root) + 1, *at = first;
	for (size_t i = f->from; i < f->n; i++) {
		move_t key = {.old = at};
		const move_t *hit = bsearch(&key, f->m[i].v, f->m[i].n, sizeof *f->m[i].v, cmp_moves);
		if (!hit) continue;
		if (!left(f, hit)) return NULL;
		at = hit->new;
	}
	if (strcmp(at, first) == 0) return NULL;
	struct stat st;
	char *to = under(f->root, at);
	if (!to) f->oom = true;
	else if (lstat(to, &st) == 0 && S_ISREG(st.st_mode)) return to;
	free(to);
	return NULL;
}

static uint64_t sum_more(uint64_t h, const char *text, size_t len) { /* FNV-1a */
	for (size_t i = 0; i < len; i++) h = (h ^ (unsigned char)text[i]) * 1099511628211u;
	return h;
}
#define SUM_START 14695981039346656037u

/* plfile_follow's, before the file is written: what will be in it is noted when a power cut would otherwise leave no
 * telling whether it was. */
static bool entry_write(void *ctx, const char *text, size_t len) {
	follow_t *f = ctx;
	if (f->oom) return false;
	if (!f->chained) return true;
	f->at.plan = f->m[f->n - 1].batch;
	f->at.sum = (int64_t)sum_more(SUM_START, text, len);
	return userdata_follow_pl_set(f->ud, f->path, &f->at);
}

static bool file_sum_is(const char *path, int64_t sum) {
	FILE *in = fopen(path, "rb");
	if (!in) return false;
	char buf[4096];
	uint64_t h = SUM_START;
	size_t n;
	while ((n = fread(buf, 1, sizeof buf, in)) > 0) h = sum_more(h, buf, n);
	bool ok = !ferror(in);
	fclose(in);
	return ok && (int64_t)h == sum;
}

/* The playlist at path follows f's moves; *changed is how many entries did. False when it is to be tried again. */
static bool playlist_follow(follow_t *f, const char *path, size_t *changed) {
	*changed = 0;
	f->path = path;
	f->from = 0;
	f->oom = false;
	if (!userdata_follow_pl(f->ud, path, &f->at)) return false;
	plfile_recover(path);
	if (f->at.plan && file_sum_is(path, f->at.sum)) f->at.done = f->at.plan;
	for (size_t i = 0; f->at.done && i < f->n; i++)
		if (f->m[i].batch == f->at.done) f->from = i + 1;
	if (f->from == f->n || f->at.tries >= PLAYLIST_TRIES) return true;
	pl_err_t rc = plfile_follow(path, f->root, entry_moved, entry_write, f, changed);
	if (rc == PL_OK) {
		if (!*changed || !f->chained) return true;
		f->at.done = f->m[f->n - 1].batch;
		userdata_follow_pl_set(f->ud, path, &f->at); /* (else the sum tells) */
		return true;
	}
	struct stat st;
	if (rc != PL_IO || (lstat(path, &st) != 0 && errno == ENOENT)) {
		fprintf(stderr, "filemove: playlist %s cannot follow (%d)\n", path, (int)rc);
		return true; /* nor would it the next time */
	}
	f->at.tries++;
	fprintf(stderr, "filemove: playlist %s did not follow (%d of %d)\n", path, f->at.tries, PLAYLIST_TRIES);
	return userdata_follow_pl_set(f->ud, path, &f->at) && f->at.tries >= PLAYLIST_TRIES;
}

static void free_follow(follow_t *f) {
	for (size_t i = 0; f->m && i < f->n; i++) free(f->m[i].v);
	free(f->m);
	free(f->news);
}

/* The n batches at b in f, for look-up. False when memory ran out. */
static bool make_follow(follow_t *f, const lib_batch_t *b, size_t n) {
	size_t all = 0;
	for (size_t i = 0; i < n; i++) all += b[i].n[LIB_MOVED_FILE];
	f->m = calloc(n ? n : 1, sizeof *f->m);
	f->news = malloc((all ? all : 1) * sizeof *f->news);
	if (!f->m || !f->news) return false;
	f->n = n;
	for (size_t i = 0; i < n; i++) {
		moves_t *m = &f->m[i];
		m->batch = b[i].batch;
		m->n = b[i].n[LIB_MOVED_FILE];
		if (!(m->v = malloc((m->n ? m->n : 1) * sizeof *m->v))) return false;
		for (size_t k = 0; k < m->n; k++) {
			m->v[k] = (move_t){b[i].olds[LIB_MOVED_FILE][k], b[i].news[LIB_MOVED_FILE][k], b[i].over[k]};
			f->news[f->n_news++] = m->v[k].new;
		}
		qsort(m->v, m->n, sizeof *m->v, cmp_moves);
	}
	qsort(f->news, f->n_news, sizeof *f->news, cmp_strs);
	for (size_t i = 0; i < n && !f->chained; i++)
		for (size_t k = 0; k < f->m[i].n && !f->chained; k++)
			f->chained = f->m[i].v[k].over ||
						 bsearch(&f->m[i].v[k].old, f->news, f->n_news, sizeof *f->news, cmp_strs) != NULL;
	return true;
}

static void note_rewritten(const char *path) {
	char **v = realloc(rewritten, (n_rewritten + 1) * sizeof *v);
	if (!v) return; /* the next scan writes its row */
	rewritten = v;
	if ((v[n_rewritten] = strdup(path))) n_rewritten++;
}

/* The library's playlists follow the moves they have not yet. False when any is to be tried again. */
static bool playlists_follow(library_t *lib, userdata_t *ud, const lib_moves_t *moves) {
	int64_t last = userdata_playlists_followed(ud);
	if (last < 0) return false;
	size_t from = moves->n;
	while (from > 0 && moves->v[from - 1].batch != last) from--;
	if (from == moves->n) return true;
	int64_t t0 = now_ms();
	follow_t f = {.root = library_root(lib), .ud = ud};
	char **paths = NULL;
	size_t n = 0, files = 0, entries = 0;
	bool ok = make_follow(&f, moves->v + from, moves->n - from) && playlist_paths(lib, &paths, &n);
	if (!ok) fprintf(stderr, "filemove: out of memory for the playlists\n");
	for (size_t i = 0; ok && f.n_news && i < n; i++) {
		size_t changed;
		if (!playlist_follow(&f, paths[i], &changed)) ok = false;
		if (changed) note_rewritten(paths[i]);
		files += changed > 0;
		entries += changed;
	}
	ok = ok && userdata_playlists_followed_set(ud, moves->v[moves->n - 1].batch);
	free_paths(paths, n);
	free_follow(&f);
	printf("filemove: %zu entries in %zu of %zu playlists followed in %lld ms%s\n", entries, files, n,
		   (long long)(now_ms() - t0), ok ? "" : " (to be tried again)");
	return ok;
}

/* user.db follows. *moved: it had not yet. */
static bool userdata_follow(userdata_t *ud, const lib_moves_t *m, fm_followed_fn followed, void *ctx, bool *moved) {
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
							.old_keys = STRS(b->olds[LIB_MOVED_BOOK]), .new_keys = STRS(b->news[LIB_MOVED_BOOK]),
							.n = b->n[LIB_MOVED_FILE], .n_ids = b->n[LIB_MOVED_ALBUM], .n_keys = b->n[LIB_MOVED_BOOK]};
	}
	bool ok = userdata_files_moved(ud, u, m->n, &before);
	for (size_t i = before; ok && i < m->n; i++) {
		if (followed && u[i].n_ids) followed(ctx, "/", "/", u[i].old_ids, u[i].new_ids, u[i].n_ids); /* no path is "/" */
		files += u[i].n;
		albums += u[i].n_ids;
	}
	*moved = ok && before < m->n;
	if (*moved)
		printf("filemove: user.db followed %zu files, %zu albums in %lld ms\n", files, albums, (long long)(now_ms() - t0));
	free(u);
	return ok;
}

bool filemove_follow_scan(library_t *lib, userdata_t *ud, fm_followed_fn followed, void *ctx) {
	lib_moves_t m;
	bool moved = false;
	if (!lib || !ud) return false;
	bool idle = !library_scan_running(lib); /* else library.db is busy: what is written there waits for the scan's end */
	if (library_moves(lib, &m)) {
		bool ok = userdata_follow(ud, &m, followed, ctx, &moved);
		if (!playlists_follow(lib, ud, &m)) ok = false;
		if (ok && idle && !library_moves_taken(lib, &m)) fprintf(stderr, "filemove: the moves are taken later\n");
		library_moves_free(&m);
	}
	if (idle && n_rewritten) {
		for (size_t i = 0; i < n_rewritten; i++) library_playlist_saved(lib, rewritten[i]);
		free_paths(rewritten, n_rewritten);
		rewritten = NULL;
		n_rewritten = 0;
	}
	return moved;
}
