#include "src/core/prefs.h"

#include "src/core/fsutil.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The UI thread is the only one that changes this, so it reads it without the lock; mu is for the thread that
 * writes the file (prefs_flush), which reads it while the UI thread may be changing it. */
static struct {
	char *dir;
	char **lines; /* without their newline */
	size_t n;
	bool readonly; /* settings.ini exists but could not be read: never overwrite it */
	bool warned;
	bool unsaved; /* a change the file does not have yet (or a write that failed) */
} p;
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t io = PTHREAD_MUTEX_INITIALIZER; /* one write at a time, taken before mu: an older copy never lands last */
static void (*on_change)(void); /* NULL: a set writes the file itself */

static void drop(void) {
	pthread_mutex_lock(&mu);
	for (size_t i = 0; i < p.n; i++) free(p.lines[i]);
	free(p.lines);
	free(p.dir);
	memset(&p, 0, sizeof p);
	pthread_mutex_unlock(&mu);
}

static bool add_line(char *line) {
	char **grown = realloc(p.lines, (p.n + 1) * sizeof *grown);
	if (!grown) {
		free(line);
		return false;
	}
	p.lines = grown;
	p.lines[p.n++] = line;
	return true;
}

/* The index of the "key=" line, or -1. */
static long find(const char *key) {
	size_t k = strlen(key);
	for (size_t i = 0; i < p.n; i++)
		if (strncmp(p.lines[i], key, k) == 0 && p.lines[i][k] == '=') return (long)i;
	return -1;
}

static bool path_of(char *out, size_t cap, const char *suffix) {
	return p.dir && snprintf(out, cap, "%s/settings.ini%s", p.dir, suffix) < (int)cap;
}

bool prefs_load(const char *dir) {
	prefs_flush(); /* what was loaded before may still be waiting */
	drop();
	if (!dir || !(p.dir = strdup(dir))) return false;
	char path[1100];
	if (!path_of(path, sizeof path, "")) return false;
	FILE *f = fopen(path, "r");
	if (!f) {
		if (errno == ENOENT) return true;
		fprintf(stderr, "prefs: cannot read %s: %s (not saving)\n", path, strerror(errno));
		p.readonly = true;
		return false;
	}
	char *line = NULL;
	size_t cap = 0;
	ssize_t len;
	bool ok = true;
	while (ok && (len = getline(&line, &cap, f)) > 0) {
		if (line[len - 1] == '\n') line[--len] = '\0';
		if (len && line[len - 1] == '\r') line[--len] = '\0';
		char *copy = strdup(line);
		ok = copy && add_line(copy);
	}
	free(line);
	if (ferror(f)) {
		fprintf(stderr, "prefs: cannot read %s: %s (not saving)\n", path, strerror(errno));
		ok = false;
	}
	fclose(f);
	if (!ok) p.readonly = true;
	return ok;
}

bool prefs_load_with_defaults(const char *dir, const char *const *defaults) {
	if (!prefs_load(dir)) return false;
	if (p.n) return true;
	for (; *defaults; defaults++) {
		char *copy = strdup(*defaults);
		if (!copy || !add_line(copy)) {
			p.readonly = true; /* never write a partial set */
			return false;
		}
	}
	return true;
}

const char *prefs_get(const char *key, const char *def) {
	long i = find(key);
	return i < 0 ? def : p.lines[i] + strlen(key) + 1;
}

/* The file's text, malloc'd; NULL when out of memory. */
static char *text_of(size_t *len) {
	size_t n = 0;
	for (size_t i = 0; i < p.n; i++) n += strlen(p.lines[i]) + 1;
	char *text = malloc(n + 1);
	if (!text) return NULL;
	char *at = text;
	for (size_t i = 0; i < p.n; i++) {
		size_t l = strlen(p.lines[i]);
		memcpy(at, p.lines[i], l);
		at[l] = '\n';
		at += l + 1;
	}
	*at = '\0';
	*len = n;
	return text;
}

static bool put_file(const char *dir, const char *path, const char *tmp, const char *text, size_t len) {
	if (!fs_make_dirs(dir)) return false;
	unlink(tmp); /* one left behind keeps its mode */
	int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600); /* Last.fm's session key is in it */
	FILE *f = fd < 0 ? NULL : fdopen(fd, "w");
	if (!f) {
		if (fd >= 0) close(fd);
		return false;
	}
	bool ok = fwrite(text, 1, len, f) == len && fflush(f) == 0 && fsync(fileno(f)) == 0;
	ok = (fclose(f) == 0) && ok;
	ok = ok && rename(tmp, path) == 0;
	if (!ok) unlink(tmp);
	else fs_sync_dir(dir);
	return ok;
}

bool prefs_flush(void) {
	char dir[1024], path[1100], tmp[1110];
	pthread_mutex_lock(&io);
	pthread_mutex_lock(&mu);
	if (!p.unsaved) {
		pthread_mutex_unlock(&mu);
		pthread_mutex_unlock(&io);
		return true;
	}
	errno = 0;
	size_t len = 0;
	char *text = NULL;
	bool ok = snprintf(dir, sizeof dir, "%s", p.dir) < (int)sizeof dir && path_of(path, sizeof path, "") &&
			  path_of(tmp, sizeof tmp, ".tmp") && (text = text_of(&len)) != NULL;
	p.unsaved = false; /* a set from here on is a new change */
	pthread_mutex_unlock(&mu);
	ok = ok && put_file(dir, path, tmp, text, len);
	free(text);
	if (!ok) {
		fprintf(stderr, "prefs: cannot save settings.ini in %s: %s\n", dir, strerror(errno));
		pthread_mutex_lock(&mu);
		p.unsaved = true; /* the next set or flush tries again */
		pthread_mutex_unlock(&mu);
	}
	pthread_mutex_unlock(&io);
	return ok;
}

bool prefs_defer(void (*changed)(void)) {
	on_change = changed;
	return changed || prefs_flush();
}

bool prefs_set(const char *key, const char *value) {
	if (!key || !*key || strpbrk(key, "=\r\n") || !value || strpbrk(value, "\r\n")) {
		fprintf(stderr, "prefs: refused an invalid key or value\n");
		return false;
	}
	long i = find(key);
	bool same = i >= 0 && strcmp(p.lines[i] + strlen(key) + 1, value) == 0;
	if (!same) {
		char *line = malloc(strlen(key) + 1 + strlen(value) + 1);
		if (!line) return false;
		sprintf(line, "%s=%s", key, value);
		pthread_mutex_lock(&mu);
		bool ok = true;
		if (i >= 0) {
			free(p.lines[i]);
			p.lines[i] = line;
		} else {
			ok = add_line(line);
		}
		if (ok && !p.readonly && p.dir) p.unsaved = true;
		pthread_mutex_unlock(&mu);
		if (!ok) return false;
	}
	if (p.readonly || !p.dir) {
		if (!p.warned) fprintf(stderr, "prefs: not saving settings.ini (%s)\n", p.dir ? "it could not be read" : "no directory");
		p.warned = true;
		return false;
	}
	if (on_change) {
		pthread_mutex_lock(&mu);
		bool unsaved = p.unsaved; /* the same value again: only a write that failed is still owed */
		pthread_mutex_unlock(&mu);
		if (unsaved) on_change();
		return true;
	}
	return prefs_flush();
}
