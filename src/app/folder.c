#include "src/app/folder.h"

#include <dirent.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include "src/decoders/tags.h"

static const char *base_name(const char *path) {
	const char *s = strrchr(path, '/');
	return s ? s + 1 : path;
}

static int by_name(const void *a, const void *b) {
	int c = strcasecmp(base_name(*(char *const *)a), base_name(*(char *const *)b));
	return c ? c : strcmp(*(char *const *)a, *(char *const *)b);
}

void folder_free(char **paths, size_t n) {
	for (size_t i = 0; i < n; i++) free(paths[i]);
	free(paths);
}

size_t folder_list(const char *dir, char ***paths) {
	*paths = NULL;
	DIR *d = opendir(dir);
	if (!d) return 0;
	size_t dlen = strlen(dir);
	while (dlen > 1 && dir[dlen - 1] == '/') dlen--;

	char **v = NULL;
	size_t n = 0, cap = 0;
	struct dirent *de;
	while ((de = readdir(d)) != NULL) {
		if (de->d_name[0] == '.') continue;
		size_t nlen = strlen(de->d_name);
		char *full = malloc(dlen + 1 + nlen + 1);
		if (!full) continue;
		memcpy(full, dir, dlen);
		full[dlen] = '/';
		memcpy(full + dlen + 1, de->d_name, nlen + 1);
		/* By media_kind_of, as the Folders list and the scanner choose: an Ogg
		 * that is neither Vorbis nor Opus is left out, a sniffed file is in. */
		struct stat st;
		if (stat(full, &st) != 0 || !S_ISREG(st.st_mode) || media_kind_of(full) == MEDIA_NONE) {
			free(full);
			continue;
		}
		if (n == cap) {
			size_t ncap = cap ? cap * 2 : 32;
			char **nv = realloc(v, ncap * sizeof *v);
			if (!nv) {
				free(full);
				continue;
			}
			v = nv;
			cap = ncap;
		}
		v[n++] = full;
	}
	closedir(d);
	if (n == 0) {
		free(v);
		return 0;
	}
	qsort(v, n, sizeof *v, by_name);
	*paths = v;
	return n;
}
