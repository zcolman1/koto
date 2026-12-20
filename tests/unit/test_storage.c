#include "src/device/storage.h"
#include "src/device/usbgadget.h"
#include "tests/unit/test.h"
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static char fix[256];

static void sh(const char *fmt, const char *a) {
	char cmd[1024];
	snprintf(cmd, sizeof(cmd), fmt, a);
	if (system(cmd) != 0) fprintf(stderr, "test_storage: failed: %s\n", cmd);
}

static void put(const char *rel, const char *content) {
	char path[512], dir[512];
	snprintf(path, sizeof(path), "%s/%s", fix, rel);
	snprintf(dir, sizeof(dir), "%s", path);
	*strrchr(dir, '/') = '\0';
	sh("mkdir -p '%s'", dir);
	FILE *f = fopen(path, "w");
	if (f) {
		fputs(content, f);
		fclose(f);
	}
}

static void get(const char *rel, char *out, size_t cap) {
	char path[512];
	snprintf(path, sizeof(path), "%s/%s", fix, rel);
	out[0] = '\0';
	FILE *f = fopen(path, "r");
	if (!f) return;
	if (fgets(out, (int)cap, f)) out[strcspn(out, "\r\n")] = '\0';
	fclose(f);
}

static bool exists(const char *rel) {
	char path[512];
	snprintf(path, sizeof(path), "%s/%s", fix, rel);
	struct stat st;
	return lstat(path, &st) == 0;
}

static void setenv_fix(const char *name, const char *rel) {
	char v[512];
	snprintf(v, sizeof(v), "%s/%s", fix, rel);
	setenv(name, v, 1);
}

static void begin(void) {
	snprintf(fix, sizeof(fix), "/tmp/r1storage_XXXXXX");
	if (!mkdtemp(fix)) fix[0] = '\0';
	setenv_fix("R1_CARD_DEV", "dev/mmcblk0p1");
	setenv_fix("R1_CARD_DISK", "dev/mmcblk0");
	setenv_fix("R1_MOUNTS", "mounts");
	setenv_fix("R1_MOUNT_BIN", "bin/mount");
	setenv_fix("R1_UMOUNT_BIN", "bin/umount");
	setenv_fix("R1_CONFIGFS", "cfs");
	setenv_fix("R1_UDC", "udc");
	setenv_fix("R1_ADB_FLAG", "enableadb");
	setenv_fix("R1_ADB_STOCK_FLAG", "disableadb");
	setenv_fix("R1_ADB_SCRIPT", "bin/adbscript");
	setenv_fix("R1_FFS_DIR", "ffs/hid");
	setenv("R1_TEST_FIX", fix, 1);
	unsetenv("R1_MOUNT_LIMIT_MS");
	/* The fake mount: $2 is the type, $5 the node, $6 the mount point. */
	put("bin/mount",
		"#!/bin/sh\n"
		"if [ \"$2\" = exfat ] && [ -f \"$R1_TEST_FIX/exfat_fails\" ]; then echo 'mount: wrong fs type'; exit 32; fi\n"
		"if [ -f \"$R1_TEST_FIX/all_fail\" ]; then echo \"mount: $2: wrong fs type\"; exit 32; fi\n"
		"if [ -n \"$R1_TEST_FD\" ] && [ -e /proc/$$/fd/$R1_TEST_FD ]; then echo 'mount: fd leaked'; exit 1; fi\n"
		"if [ -f \"$R1_TEST_FIX/slow\" ]; then exec sleep 30; fi\n"
		"echo \"$5 $6 $2 rw 0 0\" >> \"$R1_TEST_FIX/mounts\"\n"
		"echo \"$2\" >> \"$R1_TEST_FIX/types\"\n"
		"echo \"$4\" >> \"$R1_TEST_FIX/opts\"\n");
	put("bin/umount", "#!/bin/sh\necho \"$@\" > \"$R1_TEST_FIX/umounted\"\n");
	put("bin/adbscript", "#!/bin/sh\necho \"$1\" >> \"$R1_TEST_FIX/adbcalls\"\nreadlink /proc/$$/fd/1 > \"$R1_TEST_FIX/adbout1\"\nreadlink /proc/$$/fd/2 > \"$R1_TEST_FIX/adbout2\"\n");
	sh("chmod +x '%s'/bin/*", fix);
}

static void end(void) {
	if (fix[0] && strncmp(fix, "/tmp/r1storage_", 15) == 0) sh("rm -rf '%s'", fix);
}

static void test_storage_present_and_mounted(void) {
	begin();
	CHECK(!storage_card_present());
	put("dev/mmcblk0p1", "");
	CHECK(storage_card_present());
	char mp[600];
	snprintf(mp, sizeof(mp), "%s/sd", fix);
	char line[700];
	snprintf(line, sizeof(line), "proc /proc proc rw 0 0\n/dev/mmcblk0p1 %s exfat rw 0 0\n", mp);
	put("mounts", line);
	CHECK(storage_mounted(mp));
	strcat(mp, "2");
	CHECK(!storage_mounted(mp));
	end();
}

/* The probe: /data is a symlink to usr/data, and /proc/mounts lists the canonical
 * path, /usr/data/mnt/sd_0, for a card mounted at /data/mnt/sd_0. */
static void test_storage_mounted_through_symlink(void) {
	begin();
	char real[PATH_MAX], link[600], mp[700], line[PATH_MAX + 64];
	put("usr/data/mnt/sd_0/.keep", "");
	sh("ln -s usr/data '%s/data'", fix);
	CHECK(realpath(fix, real) != NULL);
	snprintf(line, sizeof(line), "/dev/mmcblk0p1 %s/usr/data/mnt/sd_0 exfat rw 0 0\n", real);
	put("mounts", line);
	snprintf(link, sizeof(link), "%s/data", fix);
	snprintf(mp, sizeof(mp), "%s/mnt/sd_0", link);
	CHECK(storage_mounted(mp));
	snprintf(mp, sizeof(mp), "%s/mnt/sd_1", link); /* missing: not mounted */
	CHECK(!storage_mounted(mp));
	end();
}

static void test_storage_mount_exfat(void) {
	begin();
	char mp[600], err[128], types[64];
	snprintf(mp, sizeof(mp), "%s/mnt/sd", fix);
	CHECK(storage_mount(mp, err, sizeof(err)));
	CHECK(exists("mnt/sd"));
	CHECK(storage_mounted(mp));
	get("types", types, sizeof(types));
	CHECK(strcmp(types, "exfat") == 0);
	get("opts", types, sizeof(types));
	CHECK(strcmp(types, "iocharset=utf8,noatime,nodiratime") == 0);
	end();
}

static void test_storage_child_gets_no_stray_fds(void) {
	begin();
	int fd = open("/dev/null", O_RDONLY); /* no CLOEXEC: like the framebuffer or a playing file */
	char num[16], mp[600], err[128];
	snprintf(num, sizeof(num), "%d", fd);
	setenv("R1_TEST_FD", num, 1);
	snprintf(mp, sizeof(mp), "%s/mnt/sd", fix);
	CHECK(fd > 2 && fd != 10);
	CHECK(storage_mount(mp, err, sizeof(err))); /* the fake fails if it sees the fd */
	unsetenv("R1_TEST_FD");
	close(fd);
	end();
}

static void test_storage_mount_falls_back_to_vfat(void) {
	begin();
	put("exfat_fails", "");
	char mp[600], err[128], types[64];
	snprintf(mp, sizeof(mp), "%s/mnt/sd", fix);
	CHECK(storage_mount(mp, err, sizeof(err)));
	get("types", types, sizeof(types));
	CHECK(strcmp(types, "vfat") == 0);
	get("opts", types, sizeof(types)); /* M7: vfat's own option for UTF-8 names */
	CHECK(strcmp(types, "utf8") == 0);
	CHECK(storage_mounted(mp));
	end();
}

static void test_storage_mount_error_text(void) {
	begin();
	put("all_fail", "");
	char mp[600], err[128];
	snprintf(mp, sizeof(mp), "%s/mnt/sd", fix);
	CHECK(!storage_mount(mp, err, sizeof(err)));
	CHECK(strcmp(err, "mount: exfat: wrong fs type") == 0); /* M3: the exFAT attempt's line */
	CHECK(!storage_mounted(mp));
	end();
}

static void test_storage_mount_time_limit(void) {
	begin();
	put("slow", "");
	setenv("R1_MOUNT_LIMIT_MS", "200", 1);
	char mp[600], err[128];
	snprintf(mp, sizeof(mp), "%s/mnt/sd", fix);
	struct timespec a, b;
	clock_gettime(CLOCK_MONOTONIC, &a);
	CHECK(!storage_mount(mp, err, sizeof(err)));
	clock_gettime(CLOCK_MONOTONIC, &b);
	double s = (double)(b.tv_sec - a.tv_sec) + (double)(b.tv_nsec - a.tv_nsec) / 1e9;
	CHECK(s < 1.0);
	end();
}

static void test_storage_umount(void) {
	begin();
	char got[64];
	CHECK(storage_umount("/x/sd", true));
	get("umounted", got, sizeof(got));
	CHECK(strcmp(got, "-l /x/sd") == 0);
	CHECK(storage_umount("/x/sd", false));
	get("umounted", got, sizeof(got));
	CHECK(strcmp(got, "/x/sd") == 0);
	end();
}

static void test_storage_card_uevent(void) {
	static const char add[] = "add@/devices/mmcblk0/mmcblk0p1\0ACTION=add\0SUBSYSTEM=block\0DEVNAME=mmcblk0p1\0DEVTYPE=partition\0";
	static const char rem[] = "remove@/devices/mmcblk0/mmcblk0p1\0ACTION=remove\0SUBSYSTEM=block\0DEVNAME=mmcblk0p1\0DEVTYPE=partition\0";
	static const char disk[] = "add@/devices/mmcblk0\0ACTION=add\0SUBSYSTEM=block\0DEVNAME=mmcblk0\0DEVTYPE=disk\0";
	static const char sda[] = "add@/devices/sda/sda1\0ACTION=add\0SUBSYSTEM=block\0DEVNAME=sda1\0DEVTYPE=partition\0";
	static const char chg[] = "change@/devices/mmcblk0/mmcblk0p1\0ACTION=change\0SUBSYSTEM=block\0DEVNAME=mmcblk0p1\0";
	begin();
	uevent_msg_t m;
	bool added = false;
	CHECK(uevent_parse(add, sizeof(add) - 1, &m));
	CHECK(storage_card_uevent(&m, &added) && added);
	CHECK(uevent_parse(rem, sizeof(rem) - 1, &m));
	CHECK(storage_card_uevent(&m, &added) && !added);
	CHECK(uevent_parse(disk, sizeof(disk) - 1, &m));
	CHECK(!storage_card_uevent(&m, &added));
	CHECK(uevent_parse(sda, sizeof(sda) - 1, &m));
	CHECK(!storage_card_uevent(&m, &added));
	CHECK(uevent_parse(chg, sizeof(chg) - 1, &m));
	CHECK(!storage_card_uevent(&m, &added));
	end();
}

/* A symlink in the fixture, both paths under fix. */
static void link_fix(const char *target_rel, const char *link_rel) {
	char t[512], l[512];
	snprintf(t, sizeof(t), "%s/%s", fix, target_rel);
	snprintf(l, sizeof(l), "%s/%s", fix, link_rel);
	if (symlink(t, l) != 0) fprintf(stderr, "test_storage: symlink %s failed\n", l);
}

/* Stock's adb_demo as S440adb builds it, with strings of the fixture's own (so a restore
 * from memory is told apart from the stock fallback). */
static void adb_fixture(void) {
	put("cfs/usb_gadget/adb_demo/UDC", "13500000.otg\n");
	put("cfs/usb_gadget/adb_demo/idVendor", "0x1234\n");
	put("cfs/usb_gadget/adb_demo/idProduct", "0xabcd\n");
	put("cfs/usb_gadget/adb_demo/bDeviceClass", "0x00\n");
	put("cfs/usb_gadget/adb_demo/bDeviceSubClass", "0x00\n");
	put("cfs/usb_gadget/adb_demo/bDeviceProtocol", "0x00\n");
	put("cfs/usb_gadget/adb_demo/strings/0x409/manufacturer", "fixture-maker\n");
	put("cfs/usb_gadget/adb_demo/strings/0x409/product", "fixture-adb\n");
	put("cfs/usb_gadget/adb_demo/strings/0x409/serialnumber", "ABC123\n");
	put("cfs/usb_gadget/adb_demo/configs/c.1/MaxPower", "120\n");
	put("cfs/usb_gadget/adb_demo/functions/ffs.adb/x", "");
	link_fix("cfs/usb_gadget/adb_demo/functions/ffs.adb", "cfs/usb_gadget/adb_demo/configs/c.1/ffs.adb");
	put("udc/13500000.otg/state", "configured\n");
}

static void test_usbg_export_into_adb_gadget(void) {
	begin();
	adb_fixture();
	CHECK(usbg_adb_gadget());
	CHECK(!usbg_exported());
	CHECK(usbg_export(true));
	const char *f = "cfs/usb_gadget/adb_demo/functions/mass_storage.0/lun.0/";
	char p[256], v[256], want[600];
	snprintf(p, sizeof(p), "%sfile", f);
	get(p, v, sizeof(v));
	snprintf(want, sizeof(want), "%s/dev/mmcblk0", fix); /* the whole card, as stock exports it */
	CHECK(strcmp(v, want) == 0);
	const char *attrs[][2] = {{"removable", "1"}, {"ro", "0"}, {"nofua", "1"}, {"cdrom", "0"}};
	for (int i = 0; i < 4; i++) {
		snprintf(p, sizeof(p), "%s%s", f, attrs[i][0]);
		get(p, v, sizeof(v));
		CHECK(strcmp(v, attrs[i][1]) == 0);
	}
	char lp[600], rp[PATH_MAX], want_rp[PATH_MAX];
	snprintf(lp, sizeof(lp), "%s/cfs/usb_gadget/adb_demo/configs/c.1/mass_storage.0", fix);
	struct stat st;
	CHECK(lstat(lp, &st) == 0 && S_ISLNK(st.st_mode));
	CHECK(realpath(lp, rp) != NULL);
	snprintf(lp, sizeof(lp), "%s/cfs/usb_gadget/adb_demo/functions/mass_storage.0", fix);
	CHECK(realpath(lp, want_rp) != NULL && strcmp(rp, want_rp) == 0);
	get("cfs/usb_gadget/adb_demo/UDC", v, sizeof(v));
	CHECK(strcmp(v, "13500000.otg") == 0);
	CHECK(usbg_exported());
	CHECK(!usbg_ejected());

	CHECK(usbg_unexport());
	CHECK(!exists("cfs/usb_gadget/adb_demo/functions/mass_storage.0"));
	CHECK(!exists("cfs/usb_gadget/adb_demo/configs/c.1/mass_storage.0"));
	CHECK(exists("cfs/usb_gadget/adb_demo/functions/ffs.adb"));
	get("cfs/usb_gadget/adb_demo/UDC", v, sizeof(v));
	CHECK(strcmp(v, "13500000.otg") == 0);
	CHECK(!usbg_exported());
	end();
}

static void test_usbg_export_own_gadget(void) {
	begin();
	put("cfs/usb_gadget/.keep", "");
	put("udc/13500000.otg/state", "not attached\n");
	CHECK(!usbg_adb_gadget());
	CHECK(usbg_export(true));
	const char *g = "cfs/usb_gadget/r1_storage/";
	char p[256], v[256];
	const char *vals[][2] = {{"idVendor", "0x32BB"}, {"idProduct", "0x0004"}, {"bcdUSB", "0x0200"}, {"bcdDevice", "0x0100"},
		{"strings/0x409/manufacturer", "HiBy"}, {"strings/0x409/product", "R1"}, {"strings/0x409/serialnumber", "HiBy R1"},
		{"configs/c.1/MaxPower", "500"}, {"configs/c.1/strings/0x409/configuration", "storage"},
		{"functions/mass_storage.0/lun.0/removable", "1"}, {"UDC", "13500000.otg"}};
	for (size_t i = 0; i < sizeof(vals) / sizeof(vals[0]); i++) {
		snprintf(p, sizeof(p), "%s%s", g, vals[i][0]);
		get(p, v, sizeof(v));
		CHECK(strcmp(v, vals[i][1]) == 0);
	}
	CHECK(exists("cfs/usb_gadget/r1_storage/configs/c.1/mass_storage.0"));
	CHECK(usbg_exported());
	CHECK(usbg_unexport());
	CHECK(!exists("cfs/usb_gadget/r1_storage"));
	CHECK(!usbg_exported());
	end();
}

static void test_usbg_export_no_medium(void) {
	begin();
	adb_fixture();
	CHECK(usbg_export(false));
	CHECK(!usbg_exported());
	CHECK(usbg_ejected());
	CHECK(usbg_unexport());
	end();
}

static void test_usbg_unbound_gadget_is_not_unbound(void) {
	begin();
	adb_fixture();
	put("cfs/usb_gadget/adb_demo/UDC", "\n"); /* not bound: a write of "" would fail on the kernel */
	int w = usbg_test_unbind_writes();
	CHECK(usbg_export(true));
	CHECK(usbg_test_unbind_writes() == w);
	char v[64];
	get("cfs/usb_gadget/adb_demo/UDC", v, sizeof(v));
	CHECK(strcmp(v, "13500000.otg") == 0);
	CHECK(usbg_unexport());
	CHECK(usbg_test_unbind_writes() == w + 1); /* it was bound now */
	put("cfs/usb_gadget/adb_demo/UDC", "\n");
	CHECK(usbg_export(true));
	put("cfs/usb_gadget/adb_demo/UDC", "\n");
	w = usbg_test_unbind_writes();
	CHECK(usbg_unexport());
	CHECK(usbg_test_unbind_writes() == w);
	end();
}

static void test_usbg_ejected(void) {
	begin();
	adb_fixture();
	CHECK(usbg_export(true));
	CHECK(!usbg_ejected());
	put("cfs/usb_gadget/adb_demo/functions/mass_storage.0/lun.0/file", "\n");
	CHECK(usbg_ejected());
	end();
}

/* Stock's own gadget, left in configfs by a stock player that ran this boot (a
 * development deploy), holds the card too: it is not ours, exported or ejected. */
static void test_usbg_ignores_stock_gadget(void) {
	begin();
	adb_fixture();
	char v[600];
	snprintf(v, sizeof(v), "%s/dev/mmcblk0\n", fix);
	put("cfs/usb_gadget/android0/functions/mass_storage.0/lun.0/file", v);
	CHECK(!usbg_exported());
	CHECK(!usbg_ejected());
	put("cfs/usb_gadget/android0/functions/mass_storage.0/lun.0/file", "\n");
	CHECK(!usbg_ejected());
	CHECK(usbg_export(true));
	CHECK(usbg_exported());
	CHECK(usbg_unexport());
	CHECK(exists("cfs/usb_gadget/android0/functions/mass_storage.0/lun.0/file"));
	end();
}

static void test_usbg_state(void) {
	begin();
	CHECK(usbg_state() == UDC_UNKNOWN);
	put("udc/13500000.otg/state", "configured\n");
	CHECK(usbg_state() == UDC_CONFIGURED);
	put("udc/13500000.otg/state", "not attached\n");
	CHECK(usbg_state() == UDC_NOT_ATTACHED);
	put("udc/13500000.otg/state", "suspended\n");
	CHECK(usbg_state() == UDC_SUSPENDED);
	put("udc/13500000.otg/state", "default\n");
	CHECK(usbg_state() == UDC_POWERED);
	sh("rm -f '%s/udc/13500000.otg/state'", fix);
	CHECK(usbg_state() == UDC_UNKNOWN);
	end();
}

static void test_usbg_udc_uevent(void) {
	static const char u[] = "change@/devices/13500000.otg\0ACTION=change\0SUBSYSTEM=udc\0";
	static const char b[] = "change@/devices/x\0ACTION=change\0SUBSYSTEM=block\0";
	/* The probe: a computer's connect comes as usb_gadget events with USB_STATE. */
	static const char g[] =
		"change@/devices/virtual/usb_gadget/android0\0ACTION=change\0SUBSYSTEM=usb_gadget\0USB_STATE=CONFIGURED\0";
	uevent_msg_t m;
	CHECK(uevent_parse(u, sizeof(u) - 1, &m) && usbg_udc_uevent(&m));
	CHECK(m.usb_state == NULL);
	CHECK(uevent_parse(g, sizeof(g) - 1, &m) && usbg_udc_uevent(&m));
	CHECK(m.usb_state && strcmp(m.usb_state, "CONFIGURED") == 0);
	CHECK(uevent_parse(b, sizeof(b) - 1, &m) && !usbg_udc_uevent(&m));
}

static void test_usbg_adb(void) {
	begin();
	char v[64];
	char err[128];
	CHECK(!usbg_adb_enabled()); /* no flag file: off */
	/* On, with the script not bringing adb_demo up (stock refuses while usb_gadget is in use):
	 * a failure with the reason, still off. */
	err[0] = '\0';
	CHECK(!usbg_adb(true, err, sizeof(err)));
	CHECK(strstr(err, "USB in use") != NULL);
	CHECK(!usbg_adb_enabled());
	/* On: the flag made, and stock's own (its script refuses to start while that exists) gone. */
	put("disableadb", "");
	adb_fixture();
	CHECK(usbg_adb(true, err, sizeof(err)));
	CHECK(exists("enableadb") && usbg_adb_enabled());
	CHECK(!exists("disableadb"));
	get("adbcalls", v, sizeof(v));
	CHECK(strcmp(v, "start") == 0);
	get("adbout1", v, sizeof(v));
	CHECK(strcmp(v, "/dev/null") == 0);
	get("adbout2", v, sizeof(v));
	CHECK(strcmp(v, "/dev/null") == 0);
	/* A script that cannot run at all (rc < 0): a failure with a reason, the flag as it was. */
	setenv_fix("R1_ADB_SCRIPT", "bin/no-such-script");
	err[0] = '\0';
	CHECK(!usbg_adb(false, err, sizeof(err)));
	CHECK(err[0] != '\0');
	CHECK(usbg_adb_enabled());
	/* A script that exits 1 (stock's "already as asked") is still a success. */
	put("bin/adbfail", "#!/bin/sh\nexit 1\n");
	sh("chmod +x '%s/bin/adbfail'", fix);
	setenv_fix("R1_ADB_SCRIPT", "bin/adbfail");
	CHECK(usbg_adb(false, err, sizeof(err)));
	CHECK(!usbg_adb_enabled());
	/* Off again once it ran: the script's stop. */
	setenv_fix("R1_ADB_SCRIPT", "bin/adbscript");
	sh("rm '%s/adbcalls'", fix);
	CHECK(usbg_adb(true, err, sizeof(err)) && usbg_adb(false, err, sizeof(err)));
	get("adbcalls", v, sizeof(v));
	CHECK(strcmp(v, "start") == 0);
	sh("cd '%s' && grep -qx stop adbcalls && touch stopped", fix);
	CHECK(exists("stopped"));
	CHECK(!exists("enableadb"));
	end();
}

/* --- the audio gadget -------------------------------------------------------------- */

/* The whole configfs fixture, one line per entry: a directory, a file and its first line, or
 * a symlink and where it resolves. */
static void snapshot(char *out, size_t cap) {
	char cmd[1024];
	snprintf(cmd, sizeof(cmd),
		"cd '%s/cfs' && find . | sort | while read -r f; do if [ -L \"$f\" ]; then echo \"$f -> $(readlink -f \"$f\")\"; "
		"elif [ -f \"$f\" ]; then echo \"$f = $(head -1 \"$f\")\"; else echo \"$f/\"; fi; done",
		fix);
	out[0] = '\0';
	FILE *p = popen(cmd, "r");
	if (!p) return;
	size_t n = fread(out, 1, cap - 1, p);
	out[n] = '\0';
	pclose(p);
}

static int hid_calls, hid_stops;
static char hid_dir[512];

/* ud: the answer, true to go on. */
static bool hid_ready(const char *ffs_dir, void *ud) {
	hid_calls++;
	snprintf(hid_dir, sizeof(hid_dir), "%s", ffs_dir);
	return *(bool *)ud;
}

static void hid_stop(void *ud) {
	(void)ud;
	hid_stops++;
}

static void check_attr(const char *rel, const char *want) {
	char v[256];
	get(rel, v, sizeof(v));
	if (strcmp(v, want) != 0) fprintf(stderr, "test_storage: %s is \"%s\", want \"%s\"\n", rel, v, want);
	CHECK(strcmp(v, want) == 0);
}

static void test_usbg_dac_up_adb(void) {
	begin();
	adb_fixture();
	/* Any other function's link stays where it is. */
	put("cfs/usb_gadget/adb_demo/functions/other.0/x", "");
	link_fix("cfs/usb_gadget/adb_demo/functions/other.0", "cfs/usb_gadget/adb_demo/configs/c.1/other.0");
	CHECK(!usbg_dac_linked());
	bool go = true;
	char err[128] = "x", want[600];
	hid_calls = hid_stops = 0;
	CHECK(usbg_dac_up(hid_ready, hid_stop, &go, err, sizeof(err)));
	CHECK(err[0] == '\0');
	CHECK(hid_stops == 0);
	const char *g = "cfs/usb_gadget/adb_demo/";
	char p[256];
	const char *vals[][2] = {{"functions/uac_sa.dac/c_chmask", "0x03"}, {"functions/uac_sa.dac/c_ssize", "2"},
		{"functions/uac_sa.dac/p_chmask", "0"}, {"bDeviceClass", "0xEF"}, {"bDeviceSubClass", "0x02"},
		{"bDeviceProtocol", "0x01"}, {"idVendor", "0x32BB"}, {"idProduct", "0x0004"},
		{"strings/0x409/manufacturer", "HiBy"}, {"strings/0x409/product", "HiBy R1"},
		{"strings/0x409/serialnumber", "ABC123"}, {"UDC", "13500000.otg"}};
	for (size_t i = 0; i < sizeof(vals) / sizeof(vals[0]); i++) {
		snprintf(p, sizeof(p), "%s%s", g, vals[i][0]);
		check_attr(p, vals[i][1]);
	}
	CHECK(exists("cfs/usb_gadget/adb_demo/functions/ffs.hid"));
	CHECK(exists("cfs/usb_gadget/adb_demo/configs/c.1/uac_sa.dac"));
	CHECK(exists("cfs/usb_gadget/adb_demo/configs/c.1/other.0"));
	/* uac_sa before ffs.adb (its interface association is hard-coded at 0-1), ffs.hid after. */
	CHECK(strcmp(usbg_test_links(), "uac_sa.dac ffs.adb ffs.hid") == 0);
	CHECK(hid_calls == 1);
	snprintf(want, sizeof(want), "%s/ffs/hid", fix);
	CHECK(strcmp(hid_dir, want) == 0);
	CHECK(usbg_dac_linked());
	CHECK(usbg_dac_down(NULL, NULL));
	end();
}

static void test_usbg_dac_down_restores(void) {
	begin();
	adb_fixture();
	char before[8192], after[8192], err[128];
	snapshot(before, sizeof(before));
	CHECK(usbg_dac_up(NULL, NULL, NULL, err, sizeof(err)));
	CHECK(strcmp(usbg_test_links(), "uac_sa.dac ffs.adb") == 0); /* no HID asked */
	CHECK(!exists("cfs/usb_gadget/adb_demo/functions/ffs.hid"));
	CHECK(usbg_dac_linked());
	CHECK(usbg_dac_down(NULL, NULL));
	CHECK(!usbg_dac_linked());
	CHECK(!exists("cfs/usb_gadget/adb_demo/functions/uac_sa.dac"));
	CHECK(exists("cfs/usb_gadget/adb_demo/configs/c.1/ffs.adb"));
	check_attr("cfs/usb_gadget/adb_demo/bDeviceClass", "0x00");
	check_attr("cfs/usb_gadget/adb_demo/idVendor", "0x1234"); /* adb_demo's own IDs */
	check_attr("cfs/usb_gadget/adb_demo/idProduct", "0xabcd");
	check_attr("cfs/usb_gadget/adb_demo/strings/0x409/manufacturer", "fixture-maker");
	check_attr("cfs/usb_gadget/adb_demo/strings/0x409/product", "fixture-adb");
	snapshot(after, sizeof(after));
	CHECK(strcmp(before, after) == 0);
	/* Down again with nothing up: nothing changes (no stock strings over the gadget's). */
	CHECK(usbg_dac_down(NULL, NULL));
	snapshot(after, sizeof(after));
	CHECK(strcmp(before, after) == 0);
	end();
}

static void test_usbg_dac_up_own_gadget(void) {
	begin();
	put("cfs/usb_gadget/.keep", "");
	put("udc/13500000.otg/state", "not attached\n");
	char err[128];
	CHECK(usbg_dac_up(NULL, NULL, NULL, err, sizeof(err)));
	CHECK(!usbg_adb_gadget());
	const char *g = "cfs/usb_gadget/r1_dac/";
	char p[256];
	const char *vals[][2] = {{"idVendor", "0x32BB"}, {"idProduct", "0x0004"}, {"bDeviceClass", "0xEF"},
		{"bDeviceSubClass", "0x02"}, {"bDeviceProtocol", "0x01"}, {"strings/0x409/manufacturer", "HiBy"},
		{"strings/0x409/product", "HiBy R1"}, {"strings/0x409/serialnumber", "123456"}, /* no efuse here */
		{"functions/uac_sa.dac/c_chmask", "0x03"}, {"UDC", "13500000.otg"}};
	for (size_t i = 0; i < sizeof(vals) / sizeof(vals[0]); i++) {
		snprintf(p, sizeof(p), "%s%s", g, vals[i][0]);
		check_attr(p, vals[i][1]);
	}
	CHECK(strcmp(usbg_test_links(), "uac_sa.dac") == 0);
	CHECK(usbg_dac_linked());
	CHECK(usbg_dac_down(NULL, NULL));
	CHECK(!exists("cfs/usb_gadget/r1_dac"));
	CHECK(!usbg_dac_linked());
	end();
}

static void test_usbg_dac_up_fails_restores(void) {
	begin();
	adb_fixture();
	char before[8192], after[8192], err[128] = "";
	snapshot(before, sizeof(before));
	bool go = false;
	hid_calls = hid_stops = 0;
	CHECK(!usbg_dac_up(hid_ready, hid_stop, &go, err, sizeof(err)));
	CHECK(err[0] != '\0');
	CHECK(hid_calls == 1);
	CHECK(hid_stops == 0); /* it did not start */
	snapshot(after, sizeof(after));
	if (strcmp(before, after) != 0) fprintf(stderr, "before:\n%s\nafter:\n%s\n", before, after);
	CHECK(strcmp(before, after) == 0);
	CHECK(!usbg_dac_linked());
	end();
	/* ADB off: r1_dac is removed again. */
	begin();
	put("cfs/usb_gadget/.keep", "");
	put("udc/13500000.otg/state", "not attached\n");
	err[0] = '\0';
	CHECK(!usbg_dac_up(hid_ready, hid_stop, &go, err, sizeof(err)));
	CHECK(err[0] != '\0');
	CHECK(!exists("cfs/usb_gadget/r1_dac"));
	end();
}

/* The HID side up, then the bind fails: hid_ready turns adb_demo's UDC into a directory (no
 * bind is read back); hid_stop makes it a file again and notes whether the restore had begun. */
static bool stop_before_restore;

static bool hid_ready_breaks_bind(const char *ffs_dir, void *ud) {
	(void)ffs_dir;
	(void)ud;
	hid_calls++;
	sh("rm -f '%s/cfs/usb_gadget/adb_demo/UDC'", fix);
	sh("mkdir '%s/cfs/usb_gadget/adb_demo/UDC'", fix);
	return true;
}

static void hid_stop_mends_bind(void *ud) {
	(void)ud;
	hid_stops++;
	stop_before_restore = exists("cfs/usb_gadget/adb_demo/functions/ffs.hid") &&
		exists("cfs/usb_gadget/adb_demo/functions/uac_sa.dac");
	sh("rmdir '%s/cfs/usb_gadget/adb_demo/UDC'", fix);
	put("cfs/usb_gadget/adb_demo/UDC", "\n");
}

static void test_usbg_dac_up_fails_after_hid(void) {
	begin();
	adb_fixture();
	char before[8192], after[8192], err[128] = "";
	snapshot(before, sizeof(before));
	hid_calls = hid_stops = 0;
	stop_before_restore = false;
	CHECK(!usbg_dac_up(hid_ready_breaks_bind, hid_stop_mends_bind, NULL, err, sizeof(err)));
	CHECK(strcmp(err, "bind") == 0);
	CHECK(hid_calls == 1);
	CHECK(hid_stops == 1);
	CHECK(stop_before_restore);
	snapshot(after, sizeof(after));
	if (strcmp(before, after) != 0) fprintf(stderr, "before:\n%s\nafter:\n%s\n", before, after);
	CHECK(strcmp(before, after) == 0);
	CHECK(!usbg_dac_linked());
	end();
}

/* A second up is refused and touches nothing: what is kept of adb_demo stays its own. */
static void test_usbg_dac_up_twice(void) {
	begin();
	adb_fixture();
	char err[128], up[8192], again[8192];
	CHECK(usbg_dac_up(NULL, NULL, NULL, err, sizeof(err)));
	snapshot(up, sizeof(up));
	CHECK(!usbg_dac_up(NULL, NULL, NULL, err, sizeof(err)));
	CHECK(strcmp(err, "already up") == 0);
	snapshot(again, sizeof(again));
	CHECK(strcmp(up, again) == 0);
	CHECK(usbg_dac_down(NULL, NULL));
	check_attr("cfs/usb_gadget/adb_demo/strings/0x409/manufacturer", "fixture-maker");
	check_attr("cfs/usb_gadget/adb_demo/strings/0x409/product", "fixture-adb");
	end();
}

/* The media keys' files close with the gadget unbound and our links and functions still there
 * (4.4's f_fs unregisters the gadget at their last close; adbd would bind it again at once). */
static bool stop_saw_unbound, stop_saw_ours;

static void hid_stop_notes(void *ud) {
	(void)ud;
	hid_stops++;
	char v[64];
	get("cfs/usb_gadget/adb_demo/UDC", v, sizeof(v));
	stop_saw_unbound = v[0] == '\0';
	stop_saw_ours = exists("cfs/usb_gadget/adb_demo/configs/c.1/ffs.hid") &&
		exists("cfs/usb_gadget/adb_demo/functions/ffs.hid") && exists("cfs/usb_gadget/adb_demo/configs/c.1/uac_sa.dac");
}

static void test_usbg_dac_down_closes_hid_unbound(void) {
	begin();
	adb_fixture();
	char before[8192], after[8192], err[128];
	snapshot(before, sizeof(before));
	bool go = true;
	hid_calls = hid_stops = 0;
	CHECK(usbg_dac_up(hid_ready, hid_stop, &go, err, sizeof(err)));
	stop_saw_unbound = stop_saw_ours = false;
	CHECK(usbg_dac_down(hid_stop_notes, NULL));
	CHECK(hid_stops == 1);
	CHECK(stop_saw_unbound);
	CHECK(stop_saw_ours);
	check_attr("cfs/usb_gadget/adb_demo/UDC", "13500000.otg");
	snapshot(after, sizeof(after));
	if (strcmp(before, after) != 0) fprintf(stderr, "before:\n%s\nafter:\n%s\n", before, after);
	CHECK(strcmp(before, after) == 0);
	end();
}

/* What an earlier start left that a crash's cleanup did not see (no uac_sa link, the role put
 * back): an unlinked ffs.hid kept under a busy mount, a stale r1_dac, a uac_sa link from a
 * teardown that did not finish. The next up clears it first and succeeds. */
static void test_usbg_dac_up_clears_leftovers(void) {
	begin();
	adb_fixture();
	char err[128] = "";
	CHECK(!usbg_dac_leftovers());
	put("cfs/usb_gadget/adb_demo/functions/ffs.hid/x", "");
	CHECK(usbg_dac_leftovers());
	CHECK(!usbg_dac_linked());
	CHECK(usbg_dac_up(NULL, NULL, NULL, err, sizeof(err)));
	CHECK(err[0] == '\0');
	CHECK(!exists("cfs/usb_gadget/adb_demo/functions/ffs.hid"));
	CHECK(strcmp(usbg_test_links(), "uac_sa.dac ffs.adb") == 0);
	CHECK(usbg_dac_down(NULL, NULL));
	CHECK(!usbg_dac_leftovers());
	check_attr("cfs/usb_gadget/adb_demo/UDC", "13500000.otg");
	CHECK(exists("cfs/usb_gadget/adb_demo/configs/c.1/ffs.adb"));
	end();

	/* A stale r1_dac with ADB on: removed, and the mode goes into adb_demo. */
	begin();
	adb_fixture();
	put("cfs/usb_gadget/r1_dac/UDC", "\n");
	put("cfs/usb_gadget/r1_dac/configs/c.1/MaxPower", "500\n");
	put("cfs/usb_gadget/r1_dac/functions/uac_sa.dac/c_chmask", "0x03\n");
	CHECK(usbg_dac_leftovers());
	CHECK(usbg_dac_up(NULL, NULL, NULL, err, sizeof(err)));
	CHECK(!exists("cfs/usb_gadget/r1_dac"));
	CHECK(exists("cfs/usb_gadget/adb_demo/configs/c.1/uac_sa.dac"));
	CHECK(usbg_dac_down(NULL, NULL));
	CHECK(!usbg_dac_leftovers());
	end();

	/* A uac_sa link no up of this run made: not "already up", cleared. */
	begin();
	adb_fixture();
	put("cfs/usb_gadget/adb_demo/functions/uac_sa.dac/c_chmask", "0x03\n");
	link_fix("cfs/usb_gadget/adb_demo/functions/uac_sa.dac", "cfs/usb_gadget/adb_demo/configs/c.1/uac_sa.dac");
	put("cfs/usb_gadget/adb_demo/bDeviceClass", "0xEF\n");
	put("cfs/usb_gadget/adb_demo/idVendor", "0x32BB\n"); /* what a crashed run left */
	put("cfs/usb_gadget/adb_demo/idProduct", "0x0004\n");
	CHECK(usbg_dac_linked() && usbg_dac_leftovers());
	CHECK(usbg_dac_up(NULL, NULL, NULL, err, sizeof(err)));
	CHECK(strcmp(usbg_test_links(), "uac_sa.dac ffs.adb") == 0);
	CHECK(usbg_dac_down(NULL, NULL));
	CHECK(!usbg_dac_leftovers());
	check_attr("cfs/usb_gadget/adb_demo/bDeviceClass", "0x00");
	check_attr("cfs/usb_gadget/adb_demo/strings/0x409/manufacturer", "ingenic"); /* nothing kept: stock's */
	check_attr("cfs/usb_gadget/adb_demo/idVendor", "0x18d1");
	check_attr("cfs/usb_gadget/adb_demo/idProduct", "0xd002");
	end();
}

static void test_usbg_role(void) {
	begin();
	char v[64];
	put("tcs1421_cfg", "NormalDRP\n");
	setenv_fix("R1_TCS1421_CFG", "tcs1421_cfg");
	CHECK(usbg_role_get(v, sizeof(v)) && strcmp(v, "NormalDRP") == 0);
	CHECK(usbg_role_set("Sink"));
	CHECK(usbg_role_get(v, sizeof(v)) && strcmp(v, "Sink") == 0);
	CHECK(usbg_role_set("NormalDRP"));
	check_attr("tcs1421_cfg", "NormalDRP");
	if (geteuid() != 0) { /* root writes a read-only file */
		sh("chmod 0444 '%s/tcs1421_cfg'", fix);
		CHECK(!usbg_role_set("Sink"));
		check_attr("tcs1421_cfg", "NormalDRP");
	}
	setenv_fix("R1_TCS1421_CFG", "no-such/tcs1421_cfg");
	CHECK(!usbg_role_set("Sink"));
	CHECK(!usbg_role_get(v, sizeof(v)));
	unsetenv("R1_TCS1421_CFG");
	end();
}

/* Review Focus 1: r1player killed in the mode. The next start finds uac_sa linked and nothing
 * in memory: adb_demo gets class 0 and stock S440adb's strings back. */
static void test_usbg_dac_cleanup(void) {
	begin();
	adb_fixture();
	const char *g = "cfs/usb_gadget/adb_demo/";
	char p[256];
	sh("rm '%s/cfs/usb_gadget/adb_demo/configs/c.1/ffs.adb'", fix);
	put("cfs/usb_gadget/adb_demo/functions/uac_sa.dac/c_chmask", "0x03\n");
	put("cfs/usb_gadget/adb_demo/functions/ffs.hid/x", "");
	link_fix("cfs/usb_gadget/adb_demo/functions/uac_sa.dac", "cfs/usb_gadget/adb_demo/configs/c.1/uac_sa.dac");
	link_fix("cfs/usb_gadget/adb_demo/functions/ffs.adb", "cfs/usb_gadget/adb_demo/configs/c.1/ffs.adb");
	link_fix("cfs/usb_gadget/adb_demo/functions/ffs.hid", "cfs/usb_gadget/adb_demo/configs/c.1/ffs.hid");
	put("cfs/usb_gadget/adb_demo/bDeviceClass", "0xEF\n");
	put("cfs/usb_gadget/adb_demo/bDeviceSubClass", "0x02\n");
	put("cfs/usb_gadget/adb_demo/bDeviceProtocol", "0x01\n");
	put("cfs/usb_gadget/adb_demo/strings/0x409/manufacturer", "HiBy\n");
	put("cfs/usb_gadget/adb_demo/strings/0x409/product", "HiBy R1\n");
	put("cfs/usb_gadget/adb_demo/idVendor", "0x32BB\n");
	put("cfs/usb_gadget/adb_demo/idProduct", "0x0004\n");
	CHECK(usbg_dac_linked());
	CHECK(usbg_dac_down(NULL, NULL));
	CHECK(!usbg_dac_linked());
	const char *vals[][2] = {{"bDeviceClass", "0x00"}, {"bDeviceSubClass", "0x00"}, {"bDeviceProtocol", "0x00"},
		{"idVendor", "0x18d1"}, {"idProduct", "0xd002"}, /* nothing kept: stock's */
		{"strings/0x409/manufacturer", "ingenic"}, {"strings/0x409/product", "composite-adb"},
		{"strings/0x409/serialnumber", "ABC123"}, {"UDC", "13500000.otg"}};
	for (size_t i = 0; i < sizeof(vals) / sizeof(vals[0]); i++) {
		snprintf(p, sizeof(p), "%s%s", g, vals[i][0]);
		check_attr(p, vals[i][1]);
	}
	CHECK(exists("cfs/usb_gadget/adb_demo/configs/c.1/ffs.adb"));
	CHECK(!exists("cfs/usb_gadget/adb_demo/configs/c.1/uac_sa.dac"));
	CHECK(!exists("cfs/usb_gadget/adb_demo/configs/c.1/ffs.hid"));
	CHECK(!exists("cfs/usb_gadget/adb_demo/functions/uac_sa.dac"));
	CHECK(!exists("cfs/usb_gadget/adb_demo/functions/ffs.hid"));
	CHECK(exists("cfs/usb_gadget/adb_demo/functions/ffs.adb"));
	end();
}

void run_storage_tests(void) {
	RUN(test_storage_present_and_mounted);
	RUN(test_storage_mounted_through_symlink);
	RUN(test_storage_mount_exfat);
	RUN(test_storage_child_gets_no_stray_fds);
	RUN(test_storage_mount_falls_back_to_vfat);
	RUN(test_storage_mount_error_text);
	RUN(test_storage_mount_time_limit);
	RUN(test_storage_umount);
	RUN(test_storage_card_uevent);
	RUN(test_usbg_export_into_adb_gadget);
	RUN(test_usbg_export_own_gadget);
	RUN(test_usbg_export_no_medium);
	RUN(test_usbg_unbound_gadget_is_not_unbound);
	RUN(test_usbg_ejected);
	RUN(test_usbg_ignores_stock_gadget);
	RUN(test_usbg_state);
	RUN(test_usbg_udc_uevent);
	RUN(test_usbg_adb);
	RUN(test_usbg_dac_up_adb);
	RUN(test_usbg_dac_down_restores);
	RUN(test_usbg_dac_up_own_gadget);
	RUN(test_usbg_dac_up_fails_restores);
	RUN(test_usbg_dac_up_fails_after_hid);
	RUN(test_usbg_dac_up_twice);
	RUN(test_usbg_dac_down_closes_hid_unbound);
	RUN(test_usbg_dac_up_clears_leftovers);
	RUN(test_usbg_role);
	RUN(test_usbg_dac_cleanup);
}
