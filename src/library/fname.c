#include "src/library/fname.h"

#include <dirent.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/statvfs.h>

#define CLEAN_MAX 4096

bool fname_char_ok(uint32_t cp) {
	return cp >= 0x20 && cp != 0x7f && !(cp < 0x80 && strchr("/\\:*?\"<>|", (int)cp));
}

bool fname_check(const char *name) {
	size_t n = strlen(name);
	if (n == 0 || n > FNAME_MAX_BYTES) return false;
	if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) return false;
	for (const char *p = name; *p; p++) /* a byte of a multi-byte character is 0x80 or more: allowed */
		if (!fname_char_ok((unsigned char)*p)) return false;
	return true;
}

bool fname_taken(const char *dir, const char *name, const char *except) {
	DIR *d = opendir(dir);
	if (!d) return false;
	bool taken = false;
	struct dirent *de;
	while (!taken && (de = readdir(d)) != NULL) {
		if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
		if (except && strcmp(de->d_name, except) == 0) continue;
		taken = strcasecmp(de->d_name, name) == 0;
	}
	closedir(d);
	return taken;
}

bool fname_list_read(const char *dir, fname_list_t *out) {
	out->names = NULL;
	out->n = 0;
	DIR *d = opendir(dir);
	if (!d) return false;
	size_t cap = 0;
	bool ok = true;
	struct dirent *de;
	errno = 0;
	while (ok && (de = readdir(d)) != NULL) {
		if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
		if (out->n == cap) {
			size_t ncap = cap ? cap * 2 : 32;
			char **grown = realloc(out->names, ncap * sizeof *grown);
			if (!grown) {
				ok = false;
				break;
			}
			out->names = grown;
			cap = ncap;
		}
		if (!(out->names[out->n] = strdup(de->d_name))) ok = false;
		else out->n++;
		errno = 0;
	}
	if (ok && errno != 0) ok = false; /* readdir's error */
	closedir(d);
	return ok;
}

bool fname_list_taken(const fname_list_t *l, const char *name, const char *except) {
	for (size_t i = 0; l && i < l->n; i++) {
		if (except && strcmp(l->names[i], except) == 0) continue;
		if (strcasecmp(l->names[i], name) == 0) return true;
	}
	return false;
}

void fname_list_free(fname_list_t *l) {
	for (size_t i = 0; i < l->n; i++) free(l->names[i]);
	free(l->names);
	l->names = NULL;
	l->n = 0;
}

/* Writes path without "//", "." and ".." parts into out; false when it is not absolute or does not fit. */
static bool clean(const char *path, char *out, size_t cap) {
	if (path[0] != '/') return false;
	size_t n = 0;
	for (const char *p = path; *p;) {
		while (*p == '/') p++;
		const char *e = p;
		while (*e && *e != '/') e++;
		size_t len = (size_t)(e - p);
		if (len == 0 || (len == 1 && p[0] == '.')) {
			/* nothing */
		} else if (len == 2 && p[0] == '.' && p[1] == '.') {
			while (n > 0 && out[n - 1] != '/') n--;
			if (n > 0) n--;
		} else {
			if (n + 1 + len + 1 > cap) return false;
			out[n] = '/';
			memcpy(out + n + 1, p, len);
			n += 1 + len;
		}
		p = e;
	}
	if (n == 0) out[n++] = '/';
	out[n] = '\0';
	return true;
}

bool fname_protected(const char *root, const char *abs) {
	char r[CLEAN_MAX], a[CLEAN_MAX];
	if (!clean(root, r, sizeof r) || !clean(abs, a, sizeof a)) return false;
	size_t rl = strlen(r);
	if (rl == 1) rl = 0; /* the root: "/.koto" */
	static const char koto[] = "/.koto";
	size_t kl = sizeof koto - 1;
	if (strncmp(a, r, rl) != 0 || strncmp(a + rl, koto, kl) != 0) return false;
	return a[rl + kl] == '\0' || a[rl + kl] == '/';
}

bool fname_free_bytes(const char *dir, uint64_t *out) {
	struct statvfs sv;
	if (statvfs(dir, &sv) != 0) return false;
	*out = (uint64_t)sv.f_bavail * (uint64_t)sv.f_frsize;
	return true;
}

bool fname_copy_fits(size_t files, uint64_t bytes, uint64_t free_bytes) {
	uint64_t slack = (uint64_t)files * FNAME_CLUSTER_SLACK + FNAME_SPACE_MARGIN;
	return bytes <= free_bytes && slack <= free_bytes - bytes;
}
