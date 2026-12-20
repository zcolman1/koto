#include "src/core/logcap.h"

#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

bool log_cap(long cap) {
	struct stat out, err;
	if (fstat(STDOUT_FILENO, &out) != 0 || !S_ISREG(out.st_mode) || out.st_size <= (off_t)cap) return false;
	fflush(stdout);
	fflush(stderr);
	bool err_too = fstat(STDERR_FILENO, &err) == 0 && err.st_dev == out.st_dev && err.st_ino == out.st_ino;

	char path[512], old[520];
	ssize_t n = readlink("/proc/self/fd/1", path, sizeof path - 1); /* "<path> (deleted)" fails the rename */
	int fd = -1;
	if (n > 0 && path[0] == '/') {
		path[n] = 0;
		snprintf(old, sizeof old, "%s.1", path);
		if (rename(path, old) == 0) {
			fd = open(path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
			if (fd < 0) rename(old, path); /* back, so the truncate below empties the log, not .1 */
		}
	}
	if (fd >= 0) {
		dup2(fd, STDOUT_FILENO); /* the copies are without O_CLOEXEC: a re-execute keeps them */
		if (err_too) dup2(fd, STDERR_FILENO);
		close(fd);
		printf("log: over %ld bytes; the lines before are in %s\n", cap, old);
		return true;
	}
	if (ftruncate(STDOUT_FILENO, 0) != 0) return false;
	lseek(STDOUT_FILENO, 0, SEEK_SET); /* a log opened without O_APPEND (>) writes from 0 again */
	printf("log: over %ld bytes; emptied (it could not be moved)\n", cap);
	return true;
}
