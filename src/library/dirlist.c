#include "src/library/dirlist.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include "src/decoders/tags.h"
#include "src/library/text.h"

#define PATH_MAX_BYTES 511
#define KEY_CAP 300

typedef struct {
	dirent_t e;
	char key[KEY_CAP];
} rec_t;

static bool has_txt_suffix(const char *name, size_t nl) {
	return nl >= 4 && strcasecmp(name + nl - 4, ".txt") == 0;
}

static int by_key(const void *a, const void *b) {
	const rec_t *x = a, *y = b;
	if (x->e.dir != y->e.dir) return x->e.dir ? -1 : 1;
	int c = strcmp(x->key, y->key);
	return c ? c : strcmp(x->e.name, y->e.name);
}

static void free_recs(rec_t *v, size_t n) {
	for (size_t i = 0; i < n; i++)
		free(v[i].e.name);
	free(v);
}

void dirlist_free(dirent_t *e, size_t n) {
	for (size_t i = 0; i < n; i++)
		free(e[i].name);
	free(e);
}

ssize_t dirlist_read(const char *dir, dirlist_filter_t filter, dirent_t **out) {
	return dirlist_read_ex(dir, filter, false, out);
}

ssize_t dirlist_read_ex(const char *dir, dirlist_filter_t filter, bool hidden, dirent_t **out) {
	*out = NULL;
	DIR *d = opendir(dir);
	if (!d) return -1;
	size_t dlen = strlen(dir);
	while (dlen > 1 && dir[dlen - 1] == '/')
		dlen--;
	if (dlen == 1 && dir[0] == '/') dlen = 0; /* the root: "/name", not "//name" */
	rec_t *v = NULL;
	size_t n = 0, cap = 0;
	struct dirent *de;
	int err = 0;
	for (;;) {
		errno = 0;
		de = readdir(d);
		if (!de) {
			err = errno;
			break;
		}
		const char *name = de->d_name;
		if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) continue;
		if (!hidden && lib_skipped_name(name)) continue;
		size_t nl = strlen(name);
		if (dlen + 1 + nl > PATH_MAX_BYTES) {
			fprintf(stderr, "folders: path too long in %s: %s\n", dir, name);
			continue;
		}
		char full[PATH_MAX_BYTES + 1];
		memcpy(full, dir, dlen);
		full[dlen] = '/';
		memcpy(full + dlen + 1, name, nl + 1);
		struct stat st;
		if (lstat(full, &st) != 0) { /* links are skipped, like the scanner's */
			if (errno != ENOENT) fprintf(stderr, "folders: %s: %s\n", full, strerror(errno));
			continue;
		}
		bool is_dir = S_ISDIR(st.st_mode);
		if (!is_dir) {
			if (!S_ISREG(st.st_mode)) continue;
			if (filter == DIRLIST_TXT ? !has_txt_suffix(name, nl)
				: filter == DIRLIST_AUDIO && media_kind_of(full) == MEDIA_NONE)
				continue;
		}
		if (n == cap) {
			size_t ncap = cap ? cap * 2 : 64;
			rec_t *nv = realloc(v, ncap * sizeof *v);
			if (!nv) {
				err = ENOMEM;
				break;
			}
			v = nv;
			cap = ncap;
		}
		char *copy = strdup(name);
		if (!copy) {
			err = ENOMEM;
			break;
		}
		v[n].e = (dirent_t){copy, is_dir, is_dir ? 0 : (int64_t)st.st_size, (int64_t)st.st_mtime};
		lib_sortkey(name, lib_strip_articles(), v[n].key, sizeof v[n].key);
		n++;
	}
	closedir(d);
	if (err) {
		fprintf(stderr, "folders: %s: %s\n", dir, strerror(err));
		free_recs(v, n);
		return -1;
	}
	if (n == 0) {
		free(v);
		return 0;
	}
	qsort(v, n, sizeof *v, by_key);
	dirent_t *res = malloc(n * sizeof *res);
	if (!res) {
		free_recs(v, n);
		return -1;
	}
	for (size_t i = 0; i < n; i++)
		res[i] = v[i].e;
	free(v);
	*out = res;
	return (ssize_t)n;
}
