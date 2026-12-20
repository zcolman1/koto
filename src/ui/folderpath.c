#include "src/ui/folderpath.h"
#include "src/core/lang.h"

#include <stdio.h>
#include <string.h>

void folderpath_init(folderpath_t *f, const char *root) {
	memset(f, 0, sizeof *f);
	snprintf(f->path[0], sizeof f->path[0], "%s", root);
	size_t n = strlen(f->path[0]);
	while (n > 1 && f->path[0][n - 1] == '/')
		f->path[0][--n] = 0; /* dirlist strips trailing slashes too */
}

bool folderpath_file(const folderpath_t *f, const char *name, char *out, size_t cap) {
	const char *dir = f->path[f->level];
	size_t dl = strlen(dir), nl = strlen(name);
	bool slash = strcmp(dir, "/") != 0;
	if (dl + slash + nl + 1 > cap) return false;
	memmove(out, dir, dl);
	if (slash) out[dl++] = '/';
	memcpy(out + dl, name, nl + 1);
	return true;
}

int folderpath_child(folderpath_t *f, const char *name) {
	int l = f->level + 1;
	if (l >= FOLDERPATH_LEVELS) return -1;
	if (!folderpath_file(f, name, f->path[l], sizeof f->path[l])) return -1;
	return l;
}

void folderpath_enter(folderpath_t *f, int level, bool entry) {
	if (level < 0 || level >= FOLDERPATH_LEVELS) level = 0;
	f->level = level;
	if (entry) f->base = level;
}

bool folderpath_up(folderpath_t *f) {
	if (f->level <= f->base) return false;
	f->level--;
	return true;
}

const char *folderpath_get(const folderpath_t *f) {
	return f->path[f->level];
}

const char *folderpath_name(const folderpath_t *f) {
	if (f->level == 0) return tr("Folders");
	const char *s = strrchr(f->path[f->level], '/');
	return s ? s + 1 : f->path[f->level];
}
