#include "src/core/fsutil.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

bool fs_make_dirs(const char *dir) {
	char buf[1024];
	size_t len = strlen(dir);
	if (len == 0 || len >= sizeof buf) return false;
	memcpy(buf, dir, len + 1);
	for (size_t i = 1; i <= len; i++) {
		if (buf[i] != '/' && buf[i] != '\0') continue;
		char saved = buf[i];
		buf[i] = '\0';
		if (mkdir(buf, 0755) != 0 && errno != EEXIST) return false;
		buf[i] = saved;
	}
	struct stat st;
	return stat(dir, &st) == 0 && S_ISDIR(st.st_mode);
}

void fs_sync_dir(const char *dir) {
	int fd = open(dir, O_RDONLY | O_DIRECTORY);
	if (fd < 0) return;
	fsync(fd);
	close(fd);
}

/* The folder holding path, and path's last part. */
static void split(const char *path, char *dir, size_t dir_cap, const char **base) {
	const char *slash = strrchr(path, '/');
	*base = slash ? slash + 1 : path;
	if (!slash) snprintf(dir, dir_cap, ".");
	else if (slash == path) snprintf(dir, dir_cap, "/");
	else snprintf(dir, dir_cap, "%.*s", (int)(slash - path), path);
}

bool fs_move_old_dir(const char *old, const char *new_dir, bool link) {
	struct stat o, n;
	bool old_dir = lstat(old, &o) == 0 && S_ISDIR(o.st_mode);
	bool new_there = lstat(new_dir, &n) == 0;
	char parent[1024];
	const char *base;
	split(new_dir, parent, sizeof parent, &base);
	if (old_dir && new_there && S_ISDIR(n.st_mode) && rmdir(new_dir) == 0) new_there = false; /* empty: in the way only */
	if (old_dir && !new_there) {
		if (rename(old, new_dir) != 0) {
			fprintf(stderr, "koto: cannot move %s to %s: %s\n", old, new_dir, strerror(errno));
			return false;
		}
		fs_sync_dir(parent);
		printf("koto: moved %s to %s\n", old, new_dir);
	}
	if (link && lstat(old, &o) != 0 && errno == ENOENT && stat(new_dir, &n) == 0 && S_ISDIR(n.st_mode)) {
		if (symlink(base, old) != 0) {
			fprintf(stderr, "koto: cannot link %s to %s: %s\n", old, base, strerror(errno));
			return false;
		}
		fs_sync_dir(parent);
	}
	return true;
}

bool fs_repath(const char *path, const char *old_prefix, const char *new_prefix, char *out, size_t cap) {
	size_t ol = strlen(old_prefix);
	if (strncmp(path, old_prefix, ol) != 0 || (path[ol] != '\0' && path[ol] != '/')) return false;
	const char *rest = path + ol;
	size_t nl = strlen(new_prefix), rl = strlen(rest);
	if (nl + rl + 1 > cap) return false;
	memcpy(out, new_prefix, nl);
	memcpy(out + nl, rest, rl + 1);
	return true;
}
