#include "src/device/storage.h"
#include "src/device/child.h"
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Task 1's probe (R7): the card's uevents are subsystem "block". */
#define CARD_SUBSYSTEM "block"

#define env_or dev_env

static const char *card_dev(void) { return env_or("R1_CARD_DEV", "/dev/mmcblk0p1"); }

bool storage_card_present(void) {
	struct stat st;
	return stat(card_dev(), &st) == 0;
}

bool storage_mounted(const char *mount_point) {
	/* The list holds canonical paths: on the R1 /data is a symlink to usr/data, so a card
	 * mounted at /data/mnt/sd_0 is listed at /usr/data/mnt/sd_0 (the probe). A missing
	 * mount point is compared as given (it is not mounted then). */
	char canon[PATH_MAX];
	if (realpath(mount_point, canon)) mount_point = canon;
	FILE *f = fopen(env_or("R1_MOUNTS", "/proc/mounts"), "r");
	if (!f) return false;
	char line[1024];
	bool found = false;
	while (!found && fgets(line, sizeof(line), f)) {
		/* "device mount_point type options 0 0" */
		char *sp = strchr(line, ' ');
		if (!sp) continue;
		char *mp = sp + 1;
		char *end = strchr(mp, ' ');
		if (!end) continue;
		*end = '\0';
		found = strcmp(mp, mount_point) == 0;
	}
	fclose(f);
	return found;
}

bool storage_mount(const char *mount_point, char *err, size_t cap) {
	if (err && cap) err[0] = '\0';
	if (!dev_mkdir_p(mount_point)) {
		if (err && cap) snprintf(err, cap, "mkdir: %s", strerror(errno));
		return false;
	}
	/* vfat takes utf8 for UTF-8 names (its iocharset=utf8 is not recommended); exFAT has
	 * iocharset only. exFAT also skips access times: reading a file or a folder then writes nothing to the card. */
	static const char *const types[] = {"exfat", "vfat"}, *const opts[] = {"iocharset=utf8,noatime,nodiratime", "utf8"};
	const char *bin = env_or("R1_MOUNT_BIN", "/bin/mount");
	char line[256];
	for (int i = 0; i < 2; i++) {
		const char *argv[] = {bin, "-t", types[i], "-o", opts[i], card_dev(), mount_point, NULL};
		int rc = child_run(argv, child_limit_ms(), line, sizeof line);
		if (rc == 0) return true;
		/* The exFAT attempt's line is the one shown: most cards are exFAT, and vfat's
		 * "wrong fs type" says nothing about them. */
		if (i == 0 && err && cap) snprintf(err, cap, "%s", line[0] ? line : "mount: did not run or timed out");
	}
	return false;
}

bool storage_umount(const char *mount_point, bool lazy) {
	const char *bin = env_or("R1_UMOUNT_BIN", "/bin/umount");
	const char *argv[4];
	int n = 0;
	argv[n++] = bin;
	if (lazy) argv[n++] = "-l";
	argv[n++] = mount_point;
	argv[n] = NULL;
	return child_run(argv, child_limit_ms(), NULL, 0) == 0;
}

bool storage_card_uevent(const uevent_msg_t *m, bool *added) {
	if (!m->subsystem || strcmp(m->subsystem, CARD_SUBSYSTEM) != 0) return false;
	if (!m->devname || !m->action) return false;
	const char *dev = card_dev();
	const char *base = strrchr(dev, '/');
	base = base ? base + 1 : dev;
	if (strcmp(m->devname, base) != 0) return false;
	if (strcmp(m->action, "add") == 0) {
		if (added) *added = true;
		return true;
	}
	if (strcmp(m->action, "remove") == 0) {
		if (added) *added = false;
		return true;
	}
	return false;
}
