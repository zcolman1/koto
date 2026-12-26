/* The check of an r1.upt before Update from SD sends it to recovery (stock recovery's own checks are unknown, and a
 * bad image may leave the rootfs half written). A .upt is an ISO 9660 image (Rock Ridge names) holding ota_config.in
 * and ota_v0/: ota_update.in lists each part (xImage, the kernel; rootfs.squashfs) with its size and md5; each part is
 * cut into 512 KiB chunks named <part>.<NNNN>.<md5>, chunk 0 carrying the whole part's md5 and chunk N chunk N-1's;
 * ota_md5_<part>.<whole md5> lists every chunk's md5 (tools/packer/upt.py writes them). The check:
 *  - the layout: an ISO with ota_config.in, ota_v0/ota_update.in and ota_v0.ok; exactly the two parts, each within its
 *    partition (the kernel 4.5 MiB, the rootfs pack.py's 45,088,768 bytes); every chunk there, of the right size;
 *  - every md5 the image carries, over every byte of every chunk (the file is read once, in 64 KiB pieces);
 *  - the device: check usr/resource/config.json when present. An exact R1 ota_compatibility.in marker
 *    allows a missing config and is required for gzip SquashFS. Stock LZO images need no marker. */
#ifndef R1_CORE_UPTCHECK_H
#define R1_CORE_UPTCHECK_H

#include <stdatomic.h>
#include <stddef.h>

typedef enum {
	UPT_OK,
	UPT_UNREADABLE,   /* it cannot be opened or read (the card went) */
	UPT_NOT_FIRMWARE, /* not a .upt, or one of parts or sizes this check does not know */
	UPT_DAMAGED,      /* cut short, or a byte differs from its md5 */
	UPT_FOREIGN,      /* a firmware image for another player, or one whose player cannot be read */
	UPT_CANCELLED,
} upt_result_t;

/* Shared with the thread that runs the check: progress written by it, cancel read by it (between 64 KiB reads). */
typedef struct {
	atomic_uint permille; /* 0-1000: the bytes summed so far */
	atomic_bool cancel;
} upt_watch_t;

#define UPT_KERNEL_MAX (4608u * 1024)  /* mtd1 is 5 MiB; a few erase blocks kept for bad ones */
#define UPT_ROOTFS_MAX 45088768u       /* mtd2 is 45 MiB, 2 MiB kept back (pack.py's --max-rootfs-bytes) */
#define UPT_FILE_MAX (64u * 1024 * 1024) /* both parts, at their largest, and the ISO's own few hundred KiB */

/* Checks the image at path for the player named device ("R1"). detail gets the reason (a log line, technical) on
 * anything but UPT_OK; device_seen gets the image's player name when it was read (else ""). w may be NULL.
 * One check at a time (its tables are static: 70 KB off the caller's stack). */
upt_result_t upt_check(const char *path, const char *device, upt_watch_t *w, char *detail, size_t detail_cap,
	char *device_seen, size_t seen_cap);

/* Whether the file at path is the one with this SHA-256 (64 lowercase hex digits), every byte of it: UPT_OK, else
 * UPT_DAMAGED (another file), UPT_UNREADABLE or UPT_CANCELLED, and detail. w's progress is left alone. */
upt_result_t upt_signed(const char *path, const char *sha256, upt_watch_t *w, char *detail, size_t detail_cap);

#endif
