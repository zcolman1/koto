#ifndef R1_STORAGE_H
#define R1_STORAGE_H
#include "src/device/uevent.h"
#include <stdbool.h>
#include <stddef.h>

/* The SD card. Paths (env overrides for the host): the node R1_CARD_DEV (/dev/mmcblk0p1),
 * the mount list R1_MOUNTS (/proc/mounts), R1_MOUNT_BIN (/bin/mount), R1_UMOUNT_BIN
 * (/bin/umount), R1_MOUNT_LIMIT_MS (10000). Children run at start-up or on a user action. */
bool storage_card_present(void);               /* R1_CARD_DEV exists */
bool storage_mounted(const char *mount_point); /* listed in R1_MOUNTS, compared by its real path */
/* mkdir -p; mount -t exfat -o iocharset=utf8, then -t vfat -o utf8, 10 s each. err: the
 * exFAT attempt's first line (or "mount: did not run or timed out"). */
bool storage_mount(const char *mount_point, char *err, size_t cap);
bool storage_umount(const char *mount_point, bool lazy); /* umount [-l]; 10 s */
/* A card uevent: subsystem block, devname the basename of R1_CARD_DEV, action add or remove. */
bool storage_card_uevent(const uevent_msg_t *m, bool *added);

#endif
