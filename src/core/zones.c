#include "src/core/zones.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#define ZONE_MAX 64

static const char *const regions[] = {"Africa", "America", "Antarctica", "Arctic", "Asia", "Atlantic", "Australia", "Europe", "Indian", "Pacific"};

const char *zones_root(void) {
	const char *r = getenv("R1_ZONEINFO");
	return r && *r ? r : "/usr/share/zoneinfo";
}

/* path is a regular file (a link to one counts) that starts with the TZif magic. */
static bool is_tzif(const char *path) {
	struct stat st;
	if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) return false;
	FILE *f = fopen(path, "rb");
	if (!f) return false;
	char m[4];
	bool ok = fread(m, 1, 4, f) == 4 && memcmp(m, "TZif", 4) == 0;
	fclose(f);
	return ok;
}

bool zones_valid(const char *root, const char *zone) {
	if (!zone || !*zone || zone[0] == '/' || strlen(zone) >= ZONE_MAX || strstr(zone, "..")) return false;
	char p[1024];
	if (snprintf(p, sizeof p, "%s/%s", root, zone) >= (int)sizeof p) return false;
	return is_tzif(p);
}

size_t zones_regions(const char *root, char (*out)[16], size_t cap) {
	size_t n = 0;
	for (size_t i = 0; i < sizeof regions / sizeof *regions && n < cap; i++) {
		size_t nz;
		char **v = zones_list(root, regions[i], &nz);
		if (v && nz > 0) snprintf(out[n++], 16, "%s", regions[i]);
		zones_free(v, nz);
	}
	if (n < cap && zones_valid(root, "UTC")) snprintf(out[n++], 16, "UTC");
	return n;
}

void zones_shown(const char *zone, char *out, size_t cap) {
	if (!cap) return;
	const char *s = strchr(zone, '/');
	s = s ? s + 1 : zone;
	size_t o = 0;
	for (; *s && o + 1 < cap; s++) {
		if (*s == '/') {
			if (o + 3 >= cap) break;
			out[o++] = ' ';
			out[o++] = '/';
			out[o++] = ' ';
		} else {
			out[o++] = *s == '_' ? ' ' : *s;
		}
	}
	out[o] = 0;
}

/* The zone names of zone.tab and zone1970.tab (their third column), sorted; have = a tab was read. */
typedef struct {
	char **v;
	size_t n, cap;
	bool have;
} names_t;

static int by_name(const void *x, const void *y) {
	return strcmp(*(char *const *)x, *(char *const *)y);
}

static void names_read(names_t *t, const char *root, const char *file) {
	char p[1024], line[512];
	snprintf(p, sizeof p, "%s/%s", root, file);
	FILE *f = fopen(p, "r");
	if (!f) return;
	t->have = true;
	while (fgets(line, sizeof line, f)) {
		if (line[0] == '#') continue;
		char *c = line;
		for (int col = 0; col < 2 && c; col++) {
			c = strchr(c, '\t');
			if (c) c++;
		}
		if (!c) continue;
		c[strcspn(c, "\t\r\n")] = '\0';
		if (!*c) continue;
		if (t->n == t->cap) {
			size_t cap = t->cap ? t->cap * 2 : 256;
			char **nv = realloc(t->v, cap * sizeof *nv);
			if (!nv) break;
			t->v = nv;
			t->cap = cap;
		}
		char *d = strdup(c);
		if (d) t->v[t->n++] = d;
	}
	fclose(f);
}

static void names_load(names_t *t, const char *root) {
	memset(t, 0, sizeof *t);
	names_read(t, root, "zone.tab");
	names_read(t, root, "zone1970.tab");
	if (t->n) qsort(t->v, t->n, sizeof *t->v, by_name);
}

static bool names_has(const names_t *t, const char *zone) {
	return !t->have || (t->n && bsearch(&zone, t->v, t->n, sizeof *t->v, by_name) != NULL);
}

static void names_free(names_t *t) {
	zones_free(t->v, t->n);
}

typedef struct {
	char **v;
	size_t n, cap;
	bool fail;
	const names_t *names;
} acc_t;

static void walk(const char *root, const char *rel, acc_t *a, int depth) {
	char dp[1024];
	snprintf(dp, sizeof dp, "%s/%s", root, rel);
	DIR *d = opendir(dp);
	if (!d) {
		if (depth == 0) a->fail = true;
		return;
	}
	struct dirent *e;
	while ((e = readdir(d)) && !a->fail) {
		if (e->d_name[0] == '.') continue;
		char r[ZONE_MAX + 64], p[1200];
		if (snprintf(r, sizeof r, "%s/%s", rel, e->d_name) >= ZONE_MAX) continue;
		snprintf(p, sizeof p, "%s/%s", root, r);
		struct stat st;
		if (lstat(p, &st) != 0) continue;
		if (S_ISDIR(st.st_mode)) {
			if (depth < 4) walk(root, r, a, depth + 1);
		} else if (names_has(a->names, r) && is_tzif(p)) {
			if (a->n == a->cap) {
				size_t c = a->cap ? a->cap * 2 : 64;
				char **nv = realloc(a->v, c * sizeof *nv);
				if (!nv) {
					a->fail = true;
					break;
				}
				a->v = nv;
				a->cap = c;
			}
			char *s = strdup(r);
			if (!s) {
				a->fail = true;
				break;
			}
			a->v[a->n++] = s;
		}
	}
	closedir(d);
}

static int by_shown(const void *x, const void *y) {
	char a[ZONE_MAX + 32], b[ZONE_MAX + 32];
	zones_shown(*(char *const *)x, a, sizeof a);
	zones_shown(*(char *const *)y, b, sizeof b);
	int c = strcasecmp(a, b);
	return c ? c : strcmp(*(char *const *)x, *(char *const *)y);
}

char **zones_list(const char *root, const char *region, size_t *n) {
	*n = 0;
	if (!region || !*region || region[0] == '/' || strchr(region, '/') || strstr(region, "..")) return NULL;
	names_t names;
	names_load(&names, root);
	acc_t a = {.names = &names};
	walk(root, region, &a, 0);
	names_free(&names);
	if (a.fail) {
		zones_free(a.v, a.n);
		return NULL;
	}
	if (a.n) qsort(a.v, a.n, sizeof *a.v, by_shown);
	*n = a.n;
	if (!a.v) a.v = malloc(sizeof *a.v); /* an empty region: a non-NULL array */
	return a.v;
}

void zones_free(char **v, size_t n) {
	for (size_t i = 0; i < n; i++) free(v[i]);
	free(v);
}

bool zones_offset(const char *zone, time_t t, int *offset_min) {
	char tz[ZONE_MAX + 2];
	if (!zone || snprintf(tz, sizeof tz, ":%s", zone) >= (int)sizeof tz) return false;
	const char *old = getenv("TZ");
	char *saved = old ? strdup(old) : NULL;
	setenv("TZ", tz, 1);
	tzset();
	struct tm lt;
	bool ok = localtime_r(&t, &lt) != NULL;
	if (ok) *offset_min = (int)(lt.tm_gmtoff / 60);
	if (saved) setenv("TZ", saved, 1);
	else unsetenv("TZ");
	free(saved);
	tzset();
	return ok;
}
