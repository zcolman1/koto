#include "src/library/plfile.h"

#include "src/core/fsutil.h"
#include "src/core/utf8.h"
#include "src/library/m3u.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#define PL_DIR "Playlists"
#define EXTINF_CAP 512
#define UTF8_MARK "\xEF\xBB\xBF" /* the byte order mark */

/* --- names ----------------------------------------------------------------- */

bool plname_char_ok(uint32_t cp) {
	if (cp < 0x20 || (cp >= 0x7F && cp <= 0x9F) || cp == 0x2028 || cp == 0x2029 || cp > 0x10FFFF)
		return false;
	return cp >= 0x80 || !strchr("\\/:*?\"<>|", (int)cp);
}

/* The next character of valid UTF-8 at *s. */
static uint32_t next_cp(const unsigned char **s) {
	const unsigned char *p = *s;
	uint32_t cp = p[0];
	int extra = cp >= 0xF0 ? 3 : cp >= 0xE0 ? 2 : cp >= 0xC0 ? 1 : 0;
	if (extra)
		cp &= 0x3Fu >> extra;
	for (int i = 1; i <= extra; i++)
		cp = cp << 6 | (p[i] & 0x3F);
	*s = p + 1 + extra;
	return cp;
}

/* name trimmed into out (cap bytes); false when too long for it. */
static bool trimmed(const char *name, char *out, size_t cap) {
	while (*name && isspace((unsigned char)*name))
		name++;
	size_t n = strlen(name);
	while (n > 0 && isspace((unsigned char)name[n - 1]))
		n--;
	if (n >= cap)
		return false;
	memcpy(out, name, n);
	out[n] = '\0';
	return true;
}

/* The trimmed name into out, which holds PL_NAME_MAX + 1 bytes. */
static pl_err_t name_ok(const char *name, char *out) {
	if (!name || !trimmed(name, out, PL_NAME_MAX + 1) || !out[0])
		return PL_BAD_NAME;
	if (!utf8_valid((const uint8_t *)out, strlen(out)))
		return PL_BAD_NAME;
	for (const unsigned char *p = (const unsigned char *)out; *p;)
		if (!plname_char_ok(next_cp(&p)))
			return PL_BAD_NAME;
	return PL_OK;
}

pl_err_t plname_check(const char *name) {
	char t[PL_NAME_MAX + 1];
	return name_ok(name, t);
}

/* --- load, edit ------------------------------------------------------------ */

void plfile_free(plfile_t *p) {
	if (!p)
		return;
	m3u_free(p->entries, p->n);
	free(p->path);
	free(p->dir);
	memset(p, 0, sizeof *p);
}

/* The whole file in memory (NUL-terminated), or with head nonzero its first
 * head bytes at most; NULL when it cannot be read. */
static char *slurp(const char *path, size_t head, size_t *len) {
	FILE *f = fopen(path, "rb");
	if (!f)
		return NULL;
	char *buf = NULL;
	size_t n = 0, cap = 0;
	for (;;) {
		if (n + 4096 + 1 > cap) {
			size_t nc = cap ? cap * 2 : 8192;
			char *nb = nc <= PL_FILE_MAX + 1 ? realloc(buf, nc) : NULL;
			if (!nb) {
				free(buf);
				fclose(f);
				return NULL;
			}
			buf = nb;
			cap = nc;
		}
		size_t want = cap - n - 1;
		if (head && want > head - n)
			want = head - n;
		size_t got = want ? fread(buf + n, 1, want, f) : 0;
		n += got;
		if (got == 0)
			break;
	}
	bool bad = ferror(f);
	fclose(f);
	if (bad) {
		free(buf);
		return NULL;
	}
	buf[n] = '\0';
	*len = n;
	return buf;
}

static char *dir_of(const char *path) {
	const char *slash = strrchr(path, '/');
	size_t n = slash ? (size_t)(slash - path) : 0;
	char *d = malloc(n + 2);
	if (!d)
		return NULL;
	if (slash) {
		memcpy(d, path, n);
		d[n] = '\0';
	} else {
		strcpy(d, ".");
	}
	return d;
}

/* Whether text (len bytes) holds a line m3u_parse cannot read as text (a NUL in it: a binary file, or UTF-16 without its
 * byte order mark), or *lists lines that are not blank or comments. */
static bool nul_line(const char *text, size_t len, size_t *lists) {
	size_t pos = len >= 3 && memcmp(text, UTF8_MARK, 3) == 0 ? 3 : 0;
	bool nul = false;
	*lists = 0;
	while (pos < len) {
		size_t s = pos;
		while (pos < len && text[pos] != '\r' && text[pos] != '\n')
			pos++;
		size_t e = pos++;
		while (s < e && (text[s] == ' ' || text[s] == '\t'))
			s++;
		while (e > s && (text[e - 1] == ' ' || text[e - 1] == '\t'))
			e--;
		if (e == s)
			continue;
		if (memchr(text + s, '\0', e - s))
			nul = true;
		else if (text[s] != '#')
			(*lists)++;
	}
	return nul;
}

/* The first max entries; head: of the file's first bytes only (see plfile_load_head). */
static pl_err_t load(const char *abs_path, const char *root, size_t max, size_t head, plfile_t *out) {
	if (!out)
		return PL_IO;
	memset(out, 0, sizeof *out);
	if (!abs_path || !root)
		return PL_IO;
	size_t len = 0;
	char *text = slurp(abs_path, head, &len);
	out->path = strdup(abs_path);
	out->dir = dir_of(abs_path);
	out->mark = text && ((len >= 3 && memcmp(text, UTF8_MARK, 3) == 0) ||
						 (len >= 2 && (memcmp(text, "\xFF\xFE", 2) == 0 || memcmp(text, "\xFE\xFF", 2) == 0)));
	bool broken = false;
	if (!text || !m3u_to_utf8(&text, &len, PL_FILE_MAX, &broken) || !out->path || !out->dir) {
		free(text);
		plfile_free(out);
		return PL_IO;
	}
	out->n = m3u_parse_max(text, len, out->dir, root, max, &out->truncated, &out->entries);
	size_t lists;
	out->unreadable = nul_line(text, len, &lists) || broken || (out->n == 0 && lists > 0);
	free(text);
	return PL_OK;
}

pl_err_t plfile_load(const char *abs_path, const char *root, plfile_t *out) {
	if (abs_path)
		plfile_recover(abs_path);
	return load(abs_path, root, PL_MAX_ENTRIES, 0, out);
}

pl_err_t plfile_load_head(const char *abs_path, const char *root, size_t max, plfile_t *out) {
	size_t head = max < PL_FILE_MAX / (2 * M3U_LINE_MAX) ? max * 2 * M3U_LINE_MAX : PL_FILE_MAX;
	pl_err_t rc = load(abs_path, root, max, head, out);
	out->truncated = true; /* (never saved) */
	return rc;
}

size_t plfile_add(plfile_t *p, const char *const *abs, size_t n, size_t *skipped, pl_err_t *err) {
	size_t dup = 0, fresh = 0;
	if (err)
		*err = PL_OK;
	if (skipped)
		*skipped = 0;
	if (!p || (n && !abs))
		return 0;
	bool *take = calloc(n ? n : 1, sizeof *take);
	if (!take) {
		if (err)
			*err = PL_IO;
		return 0;
	}
	for (size_t i = 0; i < n; i++) {
		bool seen = false;
		for (size_t j = 0; !seen && j < p->n; j++)
			seen = strcmp(p->entries[j], abs[i]) == 0;
		for (size_t j = 0; !seen && j < i; j++)
			seen = take[j] && strcmp(abs[j], abs[i]) == 0;
		take[i] = !seen;
		if (seen)
			dup++;
		else
			fresh++;
	}
	if (skipped)
		*skipped = dup;
	size_t added = 0;
	if (fresh && p->n + fresh > PL_MAX_ENTRIES) {
		if (err)
			*err = PL_FULL;
	} else if (fresh) {
		char **v = realloc(p->entries, (p->n + fresh) * sizeof *v);
		if (v) {
			p->entries = v;
			size_t start = p->n;
			for (size_t i = 0; i < n; i++) {
				char *c = take[i] ? strdup(abs[i]) : NULL;
				if (take[i] && !c) {
					if (err)
						*err = PL_IO;
					break;
				}
				if (c)
					p->entries[p->n++] = c;
			}
			added = p->n - start;
		} else if (err) {
			*err = PL_IO;
		}
	}
	free(take);
	return added;
}

bool plfile_remove_at(plfile_t *p, size_t i) {
	if (!p || i >= p->n)
		return false;
	free(p->entries[i]);
	memmove(&p->entries[i], &p->entries[i + 1], (p->n - i - 1) * sizeof *p->entries);
	p->n--;
	return true;
}

bool plfile_move(plfile_t *p, size_t from, size_t to) {
	if (!p || from >= p->n || to >= p->n)
		return false;
	char *e = p->entries[from];
	if (from < to)
		memmove(&p->entries[from], &p->entries[from + 1], (to - from) * sizeof *p->entries);
	else if (to < from)
		memmove(&p->entries[to + 1], &p->entries[to], (from - to) * sizeof *p->entries);
	p->entries[to] = e;
	return true;
}

/* --- save ------------------------------------------------------------------ */

/* Control characters (and a line's ends) to spaces, so a name cannot start another line. */
static void flatten(char *s) {
	for (; *s; s++)
		if ((unsigned char)*s < 0x20 || *s == 0x7F)
			*s = ' ';
}

/* A save's steps and a recovery are never interleaved (the scan recovers on its own thread). */
static pthread_mutex_t save_lock = PTHREAD_MUTEX_INITIALIZER;

/* "<path><suffix>", malloc'd (NULL when memory ran out). */
static char *suffixed(const char *path, const char *suffix) {
	size_t pl = strlen(path), sl = strlen(suffix);
	char *s = malloc(pl + sl + 1);
	if (s) {
		memcpy(s, path, pl);
		memcpy(s + pl, suffix, sl + 1);
	}
	return s;
}

static bool is_file(const char *path) {
	struct stat st;
	return lstat(path, &st) == 0 && S_ISREG(st.st_mode);
}

/* plfile_recover, save_lock held. */
static bool recover_locked(const char *path) {
	char *bak = suffixed(path, PL_BACKUP_SUFFIX), *tmp = suffixed(path, ".tmp"), *dir = dir_of(path);
	struct stat st;
	bool there = lstat(path, &st) == 0, gone = !there && errno == ENOENT;
	if (bak && dir && is_file(bak)) {
		if (gone) {
			if (rename(bak, path) == 0) {
				fprintf(stderr, "playlist: %s restored from its backup\n", path);
				fs_sync_dir(dir);
				there = true;
			} else {
				fprintf(stderr, "playlist: cannot restore %s: %s\n", bak, strerror(errno));
			}
		} else if (there && unlink(bak) == 0) {
			fs_sync_dir(dir);
		}
	}
	/* Beside the file, a .tmp is a save cut short (or one done): never the only copy. */
	if (there && tmp && is_file(tmp))
		unlink(tmp);
	free(bak);
	free(tmp);
	free(dir);
	return there;
}

bool plfile_recover(const char *abs_path) {
	if (!abs_path)
		return false;
	pthread_mutex_lock(&save_lock);
	bool there = recover_locked(abs_path);
	pthread_mutex_unlock(&save_lock);
	return there;
}

/* text (len bytes) to path (see plfile_save). */
static pl_err_t write_atomic(const char *path, const char *dir, const char *text, size_t len) {
	char *tmp = suffixed(path, ".tmp"), *bak = suffixed(path, PL_BACKUP_SUFFIX);
	if (!tmp || !bak) {
		free(tmp);
		free(bak);
		return PL_IO;
	}
	pthread_mutex_lock(&save_lock);
	recover_locked(path); /* a backup an earlier cut left is the file again, and what is kept now */
	bool ok = false;
	int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd >= 0) {
		size_t off = 0;
		while (off < len) {
			ssize_t w = write(fd, text + off, len - off);
			if (w < 0 && errno == EINTR)
				continue;
			if (w <= 0)
				break;
			off += (size_t)w;
		}
		ok = off == len && fsync(fd) == 0;
		ok = close(fd) == 0 && ok;
	}
	/* The old file to its backup, then the new one in: neither rename lands on a file. */
	bool kept = ok && rename(path, bak) == 0;
	if (ok && !kept && errno != ENOENT) {
		fprintf(stderr, "playlist: cannot keep %s: %s\n", path, strerror(errno));
		ok = false;
	}
	if (kept)
		fs_sync_dir(dir);
	if (ok && rename(tmp, path) != 0) {
		fprintf(stderr, "playlist: cannot save %s: %s\n", path, strerror(errno));
		ok = false;
		if (kept && rename(bak, path) == 0)
			kept = false;
	}
	if (!ok) {
		unlink(tmp);
	} else {
		fs_sync_dir(dir);
		/* Left by a cut here, the next recovery removes it. */
		if (kept)
			unlink(bak);
	}
	pthread_mutex_unlock(&save_lock);
	free(tmp);
	free(bak);
	return ok ? PL_OK : PL_IO;
}

/* The one path a playlist line (n bytes) lists, malloc'd; NULL when it lists none. */
static char *line_path(const char *line, size_t n, const char *dir, const char *root) {
	char **v = NULL, *path = NULL;
	if (m3u_parse(line, n, dir, root, &v) == 1) {
		path = v[0];
		v[0] = NULL;
	}
	m3u_free(v, path ? 1 : 0);
	return path;
}

static bool lists(const char *line, const char *dir, const char *root, const char *want) {
	char *path = line_path(line, strlen(line), dir, root);
	bool same = path && strcmp(path, want) == 0;
	free(path);
	return same;
}

/* Line (n bytes), which lists old, written for new in the same form; NULL when it cannot be (or memory ran out). */
static char *line_moved(const char *line, size_t n, const char *old, const char *new, const char *dir, const char *root) {
	bool back = memchr(line, '\\', n) && !memchr(line, '/', n);
	const char *old_rel = old + strlen(root) + 1, *new_rel = new + strlen(root) + 1;
	size_t on = strlen(old_rel), rl = 0;
	bool drive = n > 2 && line[1] == ':', whole = (drive || line[0] == '/' || line[0] == '\\') && n > on;
	for (size_t i = 0; whole && i < on; i++) {
		char c = line[n - on + i];
		whole = (c == '\\' ? '/' : c) == old_rel[i];
	}
	/* From the root: what came before the path stays. Else relative, as m3u_write has it past its first line. */
	char *rel = whole ? NULL : m3u_write(&(m3u_entry_t){.path = new}, 1, dir, root, &rl);
	const char *tail = whole ? new_rel : rel ? strchr(rel, '\n') + 1 : NULL;
	size_t head = whole ? n - on : 2, tn = tail ? strcspn(tail, "\n") : 0; /* 2: room for "./" */
	char *out = tail ? malloc(head + tn + 1) : NULL;
	if (out) {
		memcpy(out, whole ? line : "./", head);
		memcpy(out + head, tail, tn);
		out[head + tn] = '\0';
		for (char *c = out + (whole ? head : 0); back && *c; c++)
			if (*c == '/')
				*c = '\\';
		/* "./" only for a path that would read as something else without it ("#1 Hits/..." is a comment). */
		if (!whole && lists(out + 2, dir, root, new))
			memmove(out, out + 2, tn + 1);
		if (!lists(out, dir, root, new)) {
			free(out);
			out = NULL;
		}
	}
	free(rel);
	return out;
}

/* A line of text: from start to next (its line end's included), its words at s up to e. */
typedef struct {
	size_t start, s, e, next;
} line_t;

static bool next_line(const char *text, size_t len, line_t *l) {
	size_t pos = l->start = l->s = l->next;
	if (pos >= len)
		return false;
	while (pos < len && text[pos] != '\r' && text[pos] != '\n')
		pos++;
	l->e = pos++;
	if (pos < len && text[l->e] == '\r' && text[pos] == '\n')
		pos++;
	l->next = pos < len ? pos : len;
	while (l->s < l->e && (text[l->s] == ' ' || text[l->s] == '\t'))
		l->s++;
	while (l->e > l->s && (text[l->e - 1] == ' ' || text[l->e - 1] == '\t'))
		l->e--;
	return true;
}

static bool is_entry(const char *text, const line_t *l) {
	return l->e > l->s && text[l->s] != '#';
}

/* An entry whose file has moved: where its words start, where the file is now, and its words for that. */
typedef struct {
	size_t s;
	char *new, *line;
} hit_t;

/* The entries of text that fn says have moved, for free_hits. PL_IO when memory ran out or fn could not tell. (A NULL
 * of line_path and line_moved is that when errno says so, else a line that lists nothing or cannot list the new path.) */
static pl_err_t find_hits(const char *text, size_t len, size_t from, const char *dir, const char *root,
						  plfile_moved_fn fn, void *ud, hit_t **hits, size_t *n) {
	size_t cap = 0;
	bool ok = true;
	for (line_t l = {.next = from}; ok && next_line(text, len, &l);) {
		if (!is_entry(text, &l))
			continue;
		char *new = NULL, *line = NULL;
		errno = 0;
		char *old = line_path(text + l.s, l.e - l.s, dir, root);
		ok = old ? fn(ud, old, &new) : errno != ENOMEM;
		if (ok && new) {
			errno = 0;
			line = line_moved(text + l.s, l.e - l.s, old, new, dir, root);
			ok = line || errno != ENOMEM;
		}
		if (line && *n == cap) {
			hit_t *v = realloc(*hits, (cap = cap ? cap * 2 : 16) * sizeof *v);
			if (v)
				*hits = v;
			else
				ok = false;
		}
		if (ok && line) {
			(*hits)[(*n)++] = (hit_t){l.s, new, line};
		} else {
			free(line);
			free(new);
		}
		free(old);
	}
	return ok ? PL_OK : PL_IO;
}

static void free_hits(hit_t *hits, size_t n) {
	for (size_t i = 0; i < n; i++) {
		free(hits[i].new);
		free(hits[i].line);
	}
	free(hits);
}

typedef struct {
	char *text;
	size_t len, cap;
	pl_err_t rc;
} out_t;

/* n bytes more. PL_FULL past what could be read again (slurp takes files up to a read short of its cap). */
static void put(out_t *o, const char *text, size_t n) {
	if (o->rc != PL_OK || !n)
		return;
	if (o->len + n + 4096 + 1 > PL_FILE_MAX) {
		o->rc = PL_FULL;
		return;
	}
	if (o->len + n > o->cap) {
		size_t cap = o->len + n + (o->len + n) / 4;
		char *v = realloc(o->text, cap < PL_FILE_MAX ? cap : PL_FILE_MAX);
		if (!v) {
			o->rc = PL_IO;
			return;
		}
		o->text = v;
		o->cap = cap < PL_FILE_MAX ? cap : PL_FILE_MAX;
	}
	memcpy(o->text + o->len, text, n);
	o->len += n;
}

static int cmp_strs(const void *a, const void *b) {
	return strcmp(*(const char *const *)a, *(const char *const *)b);
}

/* text with its hits' lines rewritten. An entry that lists one of the new paths already goes, with its #EXTINF line:
 * it was a file's that is gone, or would be there twice. */
static void rewrite(const char *text, size_t len, size_t from, const char *dir, const char *root, const hit_t *hits,
					size_t n, out_t *o) {
	const char **news = malloc(n * sizeof *news);
	if (!news) {
		o->rc = PL_IO;
		return;
	}
	for (size_t i = 0; i < n; i++)
		news[i] = hits[i].new;
	qsort(news, n, sizeof *news, cmp_strs);
	size_t kept = 0, k = 0; /* text before kept is in o */
	line_t info = {0};		/* the next entry's #EXTINF line, when it has one */
	for (line_t l = {.next = from}; o->rc == PL_OK && next_line(text, len, &l);) {
		if (!is_entry(text, &l)) {
			if (l.e - l.s >= 8 && strncmp(text + l.s, "#EXTINF:", 8) == 0)
				info = l;
			continue;
		}
		if (k < n && hits[k].s == l.s) {
			put(o, text + kept, l.s - kept);
			put(o, hits[k].line, strlen(hits[k].line));
			kept = l.e;
			k++;
		} else {
			errno = 0;
			char *path = line_path(text + l.s, l.e - l.s, dir, root);
			if (!path && errno == ENOMEM)
				o->rc = PL_IO;
			if (path && bsearch(&path, news, n, sizeof *news, cmp_strs)) {
				if (info.next) {
					put(o, text + kept, info.start - kept);
					kept = info.next;
				}
				put(o, text + kept, l.start - kept);
				kept = l.next;
			}
			free(path);
		}
		info = (line_t){0};
	}
	put(o, text + kept, len - kept);
	free(news);
}

pl_err_t plfile_follow(const char *abs_path, const char *root, plfile_moved_fn fn, void *ud, size_t *changed) {
	if (changed)
		*changed = 0;
	if (!abs_path || !root || !fn)
		return PL_IO;
	plfile_recover(abs_path);
	size_t len = 0, listed, n = 0;
	hit_t *hits = NULL;
	struct stat st;
	if (stat(abs_path, &st) == 0 && st.st_size > (off_t)PL_FILE_MAX - 4096 - 1)
		return PL_FULL; /* slurp's cap, before the memory for it is taken */
	char *text = slurp(abs_path, 0, &len), *dir = dir_of(abs_path);
	pl_err_t rc = !text || !dir ? PL_IO : nul_line(text, len, &listed) ? PL_UNREADABLE : PL_OK;
	size_t from = rc == PL_OK && len >= 3 && memcmp(text, "\xEF\xBB\xBF", 3) == 0 ? 3 : 0;
	if (rc == PL_OK)
		rc = find_hits(text, len, from, dir, root, fn, ud, &hits, &n);
	if (rc == PL_OK && n) {
		out_t o = {.rc = PL_OK};
		rewrite(text, len, from, dir, root, hits, n, &o);
		rc = o.rc == PL_OK ? write_atomic(abs_path, dir, o.text, o.len) : o.rc;
		free(o.text);
	}
	if (rc == PL_OK && changed)
		*changed = n;
	free_hits(hits, n);
	free(text);
	free(dir);
	return rc;
}

pl_err_t plfile_save(const plfile_t *p, const char *root, plfile_extinf_fn fn, void *ud) {
	if (p && p->truncated)
		return PL_FULL;
	if (p && p->unreadable)
		return PL_UNREADABLE;
	if (!p || !p->path || !p->dir || !root || (p->n && !p->entries))
		return PL_IO;
	m3u_entry_t *e = calloc(p->n ? p->n : 1, sizeof *e);
	char **info = calloc(p->n ? p->n : 1, sizeof *info);
	pl_err_t rc = PL_IO;
	bool ok = e && info;
	for (size_t i = 0; ok && i < p->n; i++) {
		char buf[EXTINF_CAP];
		const char *abs = p->entries[i];
		buf[0] = '\0';
		if (!fn || !fn(ud, abs, buf, sizeof buf) || !buf[0]) {
			const char *base = strrchr(abs, '/');
			snprintf(buf, sizeof buf, "-1,%s", base ? base + 1 : abs);
		}
		buf[sizeof buf - 1] = '\0';
		flatten(buf);
		info[i] = strdup(buf);
		ok = info[i] != NULL;
		e[i].path = abs;
		e[i].extinf = info[i];
	}
	size_t len = 0;
	char *text = ok ? m3u_write(e, p->n, p->dir, root, &len) : NULL;
	if (text && p->mark) {
		char *t = realloc(text, len + 3);
		if (t) {
			memmove(t + 3, t, len);
			memcpy(t, UTF8_MARK, 3);
			len += 3;
		} else {
			free(text);
		}
		text = t;
	}
	if (text)
		rc = write_atomic(p->path, p->dir, text, len);
	free(text);
	if (info)
		for (size_t i = 0; i < p->n; i++)
			free(info[i]);
	free(info);
	free(e);
	return rc;
}

/* --- create, rename, delete ------------------------------------------------ */

/* The extension of a file name if it is .m3u or .m3u8 (any case): its start, else NULL. */
static const char *pl_ext(const char *name) {
	const char *dot = strrchr(name, '.');
	if (dot && dot > name && (strcasecmp(dot, ".m3u") == 0 || strcasecmp(dot, ".m3u8") == 0))
		return dot;
	return NULL;
}

/* True when dir holds a file the name would collide with: <stem>.m3u or .m3u8 in any case, or whatever else
 * is called "<stem><ext>" in any case. The entry called exactly skip is not counted. The case folding here is ASCII
 * only; the card's (exFAT) goes further, so callers also lstat the exact names (taken_exact). */
static bool name_taken(const char *dir, const char *stem, const char *ext, const char *skip) {
	DIR *d = opendir(dir);
	if (!d)
		return false;
	size_t sl = strlen(stem);
	char full[PL_NAME_MAX + 8];
	snprintf(full, sizeof full, "%s%s", stem, ext);
	bool taken = false;
	struct dirent *de;
	while (!taken && (de = readdir(d))) {
		if (skip && strcmp(de->d_name, skip) == 0)
			continue;
		const char *x = pl_ext(de->d_name);
		taken = strcasecmp(de->d_name, full) == 0 ||
				(x && (size_t)(x - de->d_name) == sl && strncasecmp(de->d_name, stem, sl) == 0);
	}
	closedir(d);
	return taken;
}

/* True when <dir>/<stem>.m3u8 or <dir>/<stem>.m3u exists under that exact spelling, which the card matches with its
 * own, wider, case folding. It does not count when it is the file src (same device and inode): a case-only rename. */
static bool taken_exact(const char *dir, const char *stem, const struct stat *src) {
	static const char *const exts[] = {".m3u8", ".m3u"};
	for (int i = 0; i < 2; i++) {
		char path[1200];
		struct stat st;
		if (snprintf(path, sizeof path, "%s/%s%s", dir, stem, exts[i]) >= (int)sizeof path)
			return true;
		if (lstat(path, &st) != 0)
			continue;
		if (!src || st.st_dev != src->st_dev || st.st_ino != src->st_ino)
			return true;
	}
	return false;
}

static pl_err_t put_path(char *out, size_t cap, const char *dir, const char *stem, const char *ext) {
	if (!out || cap == 0)
		return PL_IO;
	int n = snprintf(out, cap, "%s/%s%s", dir, stem, ext);
	if (n < 0 || (size_t)n >= cap) {
		out[0] = '\0';
		return PL_IO;
	}
	return PL_OK;
}

pl_err_t plfile_create(const char *root, const char *name, char *out_path, size_t cap) {
	char stem[PL_NAME_MAX + 1];
	pl_err_t rc = root ? name_ok(name, stem) : PL_IO;
	if (rc != PL_OK)
		return rc;
	char dir[1024];
	if (snprintf(dir, sizeof dir, "%s/" PL_DIR, root) >= (int)sizeof dir)
		return PL_IO;
	if (put_path(out_path, cap, dir, stem, ".m3u8") != PL_OK)
		return PL_IO;
	if (!fs_make_dirs(dir))
		return PL_IO;
	if (name_taken(dir, stem, ".m3u8", NULL) || taken_exact(dir, stem, NULL))
		return PL_EXISTS;
	/* Created in place and exclusively: a collision missed above fails rather than replaces a playlist. */
	int fd = open(out_path, O_WRONLY | O_CREAT | O_EXCL, 0644);
	if (fd < 0)
		return errno == EEXIST ? PL_EXISTS : PL_IO;
	bool ok = write(fd, "#EXTM3U\n", 8) == 8 && fsync(fd) == 0;
	ok = close(fd) == 0 && ok;
	if (!ok) {
		unlink(out_path);
		return PL_IO;
	}
	fs_sync_dir(dir);
	return PL_OK;
}

pl_err_t plfile_rename(const char *abs_path, const char *name, char *out_path, size_t cap) {
	char stem[PL_NAME_MAX + 1];
	pl_err_t rc = abs_path ? name_ok(name, stem) : PL_IO;
	if (rc != PL_OK)
		return rc;
	plfile_recover(abs_path); /* no backup left under the old name */
	char *dir = dir_of(abs_path);
	const char *base = strrchr(abs_path, '/');
	base = base ? base + 1 : abs_path;
	const char *ext = pl_ext(base);
	char path[1024];
	rc = PL_IO;
	if (dir && ext && put_path(path, sizeof path, dir, stem, ext) == PL_OK) {
		struct stat src;
		if (lstat(abs_path, &src) != 0)
			rc = PL_IO;
		else if (strcmp(path, abs_path) != 0 && (name_taken(dir, stem, ext, base) || taken_exact(dir, stem, &src)))
			rc = PL_EXISTS;
		else if (put_path(out_path, cap, dir, stem, ext) == PL_OK && rename(abs_path, path) == 0) {
			fs_sync_dir(dir);
			rc = PL_OK;
		}
	}
	free(dir);
	return rc;
}

pl_err_t plfile_delete(const char *abs_path) {
	if (!abs_path)
		return PL_IO;
	pthread_mutex_lock(&save_lock);
	bool ok = unlink(abs_path) == 0;
	for (int i = 0; i < 2; i++) {
		char *other = suffixed(abs_path, i ? ".tmp" : PL_BACKUP_SUFFIX);
		if (other)
			unlink(other);
		free(other);
	}
	pthread_mutex_unlock(&save_lock);
	if (!ok)
		return PL_IO;
	char *dir = dir_of(abs_path);
	if (dir)
		fs_sync_dir(dir);
	free(dir);
	return PL_OK;
}
