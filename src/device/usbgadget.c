#include "src/device/usbgadget.h"
#include "src/device/child.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* Task 1's probe: a computer's connect and disconnect come as "usb_gadget" events
 * (USB_STATE CONNECTED, CONFIGURED, DISCONNECTED); a "udc" change comes on the
 * disconnect only. The computer's eject empties lun.0/file with no uevent. */
#define UDC_SUBSYSTEM "udc"
#define GADGET_SUBSYSTEM "usb_gadget"

#define ADB_GADGET "adb_demo"
#define OWN_GADGET "r1_storage"
#define FUNC "mass_storage.0"
#define DAC_GADGET "r1_dac" /* the audio gadget with ADB off */
#define UAC_FUNC "uac_sa.dac"
#define ADB_FUNC "ffs.adb"
#define HID_FUNC "ffs.hid"

/* Only these two: stock's own gadget (android0, left by a stock player that ran this
 * boot) holds the card too, and is not ours. */
static const char *const gadgets[] = {ADB_GADGET, OWN_GADGET};

/* The whole card, as stock exports it: the computer sees its partition table. */
static const char *card_disk(void) { return dev_env("R1_CARD_DISK", "/dev/mmcblk0"); }
static const char *configfs(void) { return dev_env("R1_CONFIGFS", "/sys/kernel/config"); }

/* --- small file helpers ------------------------------------------------------ */

static bool write_attr(const char *path, const char *v) {
	int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0) return false;
	char buf[256];
	int n = snprintf(buf, sizeof(buf), "%s\n", v);
	bool ok = write(fd, buf, (size_t)n) == n;
	if (close(fd) < 0) ok = false;
	return ok;
}

static bool read_attr(const char *path, char *v, size_t cap) {
	FILE *f = fopen(path, "r");
	if (!f) return false;
	bool ok = fgets(v, (int)cap, f) != NULL;
	fclose(f);
	if (!ok) v[0] = '\0';
	v[strcspn(v, "\r\n")] = '\0';
	return true;
}

static bool is_dir(const char *path) {
	struct stat st;
	return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

/* Removes a tree. configfs removes its attribute files itself, so a plain rmdir works
 * there; the walk is for a host fixture, where they are real files. Symlinks are
 * unlinked, never followed. */
static void rm_tree(const char *path) {
	DIR *d = opendir(path);
	if (!d) return;
	struct dirent *e;
	while ((e = readdir(d))) {
		if (e->d_name[0] == '.' && (!e->d_name[1] || (e->d_name[1] == '.' && !e->d_name[2]))) continue;
		char sub[512];
		snprintf(sub, sizeof(sub), "%s/%s", path, e->d_name);
		struct stat st;
		if (lstat(sub, &st) < 0) continue;
		if (S_ISDIR(st.st_mode)) {
			rm_tree(sub);
			rmdir(sub);
		} else {
			unlink(sub);
		}
	}
	closedir(d);
}

static bool rmdir_force(const char *path) {
	if (rmdir(path) == 0 || errno == ENOENT) return true;
	if (errno != ENOTEMPTY) return false;
	rm_tree(path);
	return rmdir(path) == 0;
}

/* --- paths ------------------------------------------------------------------- */

static void gpath(char *out, size_t cap, const char *g, const char *rel) {
	snprintf(out, cap, "%s/usb_gadget/%s%s%s", configfs(), g, rel ? "/" : "", rel ? rel : "");
}

/* The first entry of R1_UDC, e.g. "13500000.otg". */
static bool first_udc(char *out, size_t cap) {
	DIR *d = opendir(dev_env("R1_UDC", "/sys/class/udc"));
	if (!d) return false;
	bool found = false;
	struct dirent *e;
	while (!found && (e = readdir(d))) {
		if (e->d_name[0] == '.') continue;
		snprintf(out, cap, "%s", e->d_name);
		found = true;
	}
	closedir(d);
	return found;
}

/* --- state ------------------------------------------------------------------- */

udc_state_t usbg_state(void) {
	char udc[256], path[512], v[64];
	if (!first_udc(udc, sizeof(udc))) return UDC_UNKNOWN;
	snprintf(path, sizeof(path), "%s/%s/state", dev_env("R1_UDC", "/sys/class/udc"), udc);
	if (!read_attr(path, v, sizeof(v))) return UDC_UNKNOWN;
	if (strcmp(v, "configured") == 0) return UDC_CONFIGURED;
	if (strcmp(v, "not attached") == 0) return UDC_NOT_ATTACHED;
	if (strcmp(v, "suspended") == 0) return UDC_SUSPENDED;
	return UDC_POWERED;
}

bool usbg_udc_uevent(const uevent_msg_t *m) {
	return m->subsystem && (strcmp(m->subsystem, UDC_SUBSYSTEM) == 0 || strcmp(m->subsystem, GADGET_SUBSYSTEM) == 0);
}

bool usbg_adb_gadget(void) {
	char p[512];
	gpath(p, sizeof(p), ADB_GADGET, NULL);
	return is_dir(p);
}

/* The gadget holding the storage function (adb_demo first), or NULL. */
static const char *gadget_with_function(void) {
	char p[512];
	for (size_t i = 0; i < sizeof(gadgets) / sizeof(gadgets[0]); i++) {
		gpath(p, sizeof(p), gadgets[i], "functions/" FUNC);
		if (is_dir(p)) return gadgets[i];
	}
	return NULL;
}

static bool lun_file(const char *g, char *v, size_t cap) {
	char p[512];
	gpath(p, sizeof(p), g, "functions/" FUNC "/lun.0/file");
	return read_attr(p, v, cap);
}

bool usbg_exported(void) {
	char v[512];
	for (size_t i = 0; i < sizeof(gadgets) / sizeof(gadgets[0]); i++)
		if (lun_file(gadgets[i], v, sizeof(v)) && strcmp(v, card_disk()) == 0) return true;
	return false;
}

bool usbg_ejected(void) {
	char v[512];
	for (size_t i = 0; i < sizeof(gadgets) / sizeof(gadgets[0]); i++)
		if (lun_file(gadgets[i], v, sizeof(v)) && v[0] == '\0') return true;
	return false;
}

/* --- export ------------------------------------------------------------------ */

static int unbind_writes; /* counted for the tests */
int usbg_test_unbind_writes(void) { return unbind_writes; }

/* Writing "" to the UDC of a gadget that is not bound fails (ENODEV) on the kernel, as
 * stock's usb_dev_mass_storage.sh guards: unbind only when it is bound. */
static bool unbind(const char *g) {
	char p[512], cur[256];
	gpath(p, sizeof(p), g, "UDC");
	if (!read_attr(p, cur, sizeof(cur)) || !cur[0] || strcmp(cur, "none") == 0) return true;
	unbind_writes++;
	return write_attr(p, "");
}

static bool bind(const char *g, const char *fallback) {
	char p[512], udc[128];
	if (!first_udc(udc, sizeof(udc))) {
		if (!fallback || !*fallback) return false;
		snprintf(udc, sizeof(udc), "%s", fallback);
	}
	gpath(p, sizeof(p), g, "UDC");
	return write_attr(p, udc);
}

static bool set(const char *g, const char *rel, const char *v) {
	char p[512];
	gpath(p, sizeof(p), g, rel);
	return write_attr(p, v);
}

static bool mk(const char *g, const char *rel) {
	char p[512];
	gpath(p, sizeof(p), g, rel);
	return dev_mkdir_p(p);
}

/* stock's usb_dev_mass_storage.sh IDs: r1_storage and r1_dac carry them, and the mode puts them
 * on adb_demo (its own, 18d1:d002, make a PC name the card "Nexus 4 (debug)"). */
#define HIBY_VID "0x32BB"
#define HIBY_PID "0x0004"
#define DAC_PRODUCT "HiBy R1" /* the card's name on the host */

/* stock's usb_dev_mass_storage.sh values; r1_storage and r1_dac differ in the product, the
 * serial and the configuration's name. */
static bool create_own_gadget(const char *g, const char *product, const char *serial, const char *configuration) {
	return mk(g, NULL) && set(g, "bDeviceClass", "0x00") && set(g, "bcdUSB", "0x0200") && set(g, "bcdDevice", "0x0100") &&
		set(g, "idVendor", HIBY_VID) && set(g, "idProduct", HIBY_PID) && mk(g, "strings/0x409") &&
		set(g, "strings/0x409/manufacturer", "HiBy") && set(g, "strings/0x409/product", product) &&
		set(g, "strings/0x409/serialnumber", serial) && mk(g, "configs/c.1") && set(g, "configs/c.1/MaxPower", "500") &&
		set(g, "configs/c.1/bmAttributes", "0x80") && mk(g, "configs/c.1/strings/0x409") &&
		set(g, "configs/c.1/strings/0x409/configuration", configuration);
}

static bool mount_configfs(void) {
	char p[512];
	snprintf(p, sizeof(p), "%s/usb_gadget", configfs());
	if (is_dir(p)) return true;
	const char *argv[] = {dev_env("R1_MOUNT_BIN", "/bin/mount"), "-t", "configfs", "none", configfs(), NULL};
	child_run(argv, child_limit_ms(), NULL, 0);
	return is_dir(p);
}

/* One of ours (r1_storage, r1_dac), its functions already out: remove it all, and let go of
 * configfs (stock's ADB script refuses to start while usb_gadget exists). */
static bool remove_own_gadget(const char *g) {
	char p[512];
	bool ok = true;
	const char *rels[] = {"configs/c.1/strings/0x409", "configs/c.1", "strings/0x409", NULL};
	for (int i = 0; rels[i]; i++) {
		gpath(p, sizeof(p), g, rels[i]);
		ok = rmdir_force(p) && ok;
	}
	gpath(p, sizeof(p), g, NULL);
	ok = rmdir_force(p) && ok;
	snprintf(p, sizeof(p), "%s/usb_gadget", configfs());
	DIR *d = opendir(p);
	bool empty = true;
	if (d) {
		struct dirent *e;
		while ((e = readdir(d)))
			if (e->d_name[0] != '.') empty = false;
		closedir(d);
	}
	if (empty) {
		const char *argv[] = {dev_env("R1_UMOUNT_BIN", "/bin/umount"), configfs(), NULL};
		child_run(argv, child_limit_ms(), NULL, 0);
	}
	return ok;
}

bool usbg_export(bool medium) {
	if (!mount_configfs()) return false;
	const char *g = ADB_GADGET;
	char saved[256] = "";
	if (!usbg_adb_gadget()) {
		g = OWN_GADGET;
		char p[512];
		gpath(p, sizeof(p), g, NULL);
		if (!is_dir(p) && !create_own_gadget(g, "R1", "HiBy R1", "storage")) return false;
	} else {
		char p[512];
		gpath(p, sizeof(p), g, "UDC");
		read_attr(p, saved, sizeof(saved));
	}
	if (!unbind(g)) return false;
	/* mkdir of the function makes lun.0 in configfs; the mkdir of lun.0 ignores EEXIST. */
	bool ok = mk(g, "functions/" FUNC) && mk(g, "functions/" FUNC "/lun.0") && set(g, "functions/" FUNC "/lun.0/ro", "0") &&
		set(g, "functions/" FUNC "/lun.0/removable", "1") && set(g, "functions/" FUNC "/lun.0/nofua", "1") &&
		set(g, "functions/" FUNC "/lun.0/cdrom", "0") && set(g, "functions/" FUNC "/lun.0/file", medium ? card_disk() : "") &&
		mk(g, "configs/c.1");
	if (ok) {
		char target[512], link[512];
		gpath(target, sizeof(target), g, "functions/" FUNC);
		gpath(link, sizeof(link), g, "configs/c.1/" FUNC);
		ok = symlink(target, link) == 0 || errno == EEXIST;
	}
	/* Bind again even after a failure, so the gadget is not left unbound. */
	bool bound = bind(g, saved);
	return ok && bound;
}

bool usbg_unexport(void) {
	const char *g = gadget_with_function();
	if (!g) return true;
	char saved[256] = "", p[512];
	gpath(p, sizeof(p), g, "UDC");
	read_attr(p, saved, sizeof(saved));
	unbind(g);
	gpath(p, sizeof(p), g, "configs/c.1/" FUNC);
	unlink(p);
	gpath(p, sizeof(p), g, "functions/" FUNC);
	bool ok = rmdir_force(p);
	if (strcmp(g, ADB_GADGET) == 0) return bind(g, saved) && ok;
	return remove_own_gadget(g) && ok;
}

/* --- ADB --------------------------------------------------------------------- */

static const char *adb_flag(void) { return dev_env("R1_ADB_FLAG", "/usr/data/enableadb"); }

bool usbg_adb_enabled(void) { return access(adb_flag(), F_OK) == 0; }

static bool put_flag(const char *path, bool there) {
	if (!there) return unlink(path) == 0 || errno == ENOENT;
	int fd = open(path, O_WRONLY | O_CREAT, 0644);
	if (fd < 0) return false;
	close(fd);
	return true;
}

bool usbg_adb(bool on, char *err, size_t cap) {
	if (err && cap) err[0] = '\0';
	/* Stock's own flag, which koto's builds before ADB was off by default made: S440adb refuses to start while it exists. */
	const char *flag = adb_flag(), *stock_off = dev_env("R1_ADB_STOCK_FLAG", "/usr/data/disableadb");
	bool had = usbg_adb_enabled();
	if (!put_flag(flag, on) || (on && !put_flag(stock_off, false))) {
		put_flag(flag, had);
		if (err && cap) snprintf(err, cap, "cannot write the flag");
		return false;
	}
	const char *argv[] = {dev_env("R1_ADB_SCRIPT", "/etc/init.d/adb/S440adb"), on ? "start" : "stop", NULL};
	int rc = child_run_quiet(argv, child_limit_ms());
	/* Stock's start/stop exit 1 for a state that is already as asked; the flag decides. But a
	 * script that did not run at all (missing, killed, timed out) changed nothing: the flag goes back. */
	const char *why = NULL;
	if (rc < 0 || rc == 127) why = "the ADB script did not run"; /* child_run: 127 is its exec failing */
	/* Stock's start refuses (exit 1) while usb_gadget exists, e.g. the card exported: ADB is on
	 * only if its gadget is there now. */
	else if (on && !usbg_adb_gadget()) why = "could not start (USB in use)";
	if (why) {
		put_flag(flag, had);
		if (err && cap) snprintf(err, cap, "%s", why);
		return false;
	}
	return true;
}

/* --- USB-C role ---------------------------------------------------------------- */

static const char *role_path(void) { return dev_env("R1_TCS1421_CFG", "/sys/devices/platform/tcs1421/tcs1421_cfg"); }

bool usbg_role_get(char *out, size_t cap) { return read_attr(role_path(), out, cap) && out[0]; }

bool usbg_role_set(const char *role) {
	char v[64];
	return write_attr(role_path(), role) && usbg_role_get(v, sizeof(v)) && strcmp(v, role) == 0;
}

/* --- the audio gadget ---------------------------------------------------------- */

/* device-notes "USB DAC probe": uac_sa writes its interface association as interfaces 0-1
 * whatever its real numbers are, so it is linked before ffs.adb (and ffs.hid after). adbd
 * binds adb_demo by itself after an unbind, with whatever links exist then: it is stopped
 * around the unbind, relink and bind, and continued 200 ms after. */

static const char *const class_attrs[3] = {"bDeviceClass", "bDeviceSubClass", "bDeviceProtocol"};
static const char *const dac_class[3] = {"0xEF", "0x02", "0x01"}; /* interface association */
static const char *const no_class[3] = {"0x00", "0x00", "0x00"};
static const char *const string_attrs[2] = {"strings/0x409/manufacturer", "strings/0x409/product"};
static const char *const dac_strings[2] = {"HiBy", DAC_PRODUCT};
static const char *const id_attrs[2] = {"idVendor", "idProduct"};
static const char *const dac_ids[2] = {HIBY_VID, HIBY_PID};
static const char *const stock_ids[2] = {"0x18d1", "0xd002"}; /* adb_demo's, S440adb's */
static const char *const stock_strings[2] = {"ingenic", "composite-adb"}; /* S440adb's */

/* adb_demo as usbg_dac_up found it, for usbg_dac_down; not valid after a crash. */
static struct {
	bool valid;
	char udc[128], cls[3][16], ids[2][16], strs[2][128];
} kept;

static char links_made[64]; /* for the tests */
const char *usbg_test_links(void) { return links_made; }

/* On the host (R1_CONFIGFS set) there is no adbd to stop and no functionfs to mount. */
static bool on_target(void) {
	const char *c = getenv("R1_CONFIGFS");
	return !c || !*c;
}

static const char *ffs_dir(void) { return dev_env("R1_FFS_DIR", "/dev/usb-ffs/hid"); }

/* SIGSTOP or SIGCONT to adbd, found by /proc/<pid>/comm. */
static void adbd_signal(int sig) {
	if (!on_target()) return;
	DIR *d = opendir("/proc");
	if (!d) return;
	struct dirent *e;
	while ((e = readdir(d))) {
		char *end, p[64], comm[32];
		long pid = strtol(e->d_name, &end, 10);
		if (pid <= 1 || *end) continue;
		snprintf(p, sizeof(p), "/proc/%ld/comm", pid);
		if (read_attr(p, comm, sizeof(comm)) && strcmp(comm, "adbd") == 0) kill((pid_t)pid, sig);
	}
	closedir(d);
}

static void adbd_continue(void) {
	if (!on_target()) return;
	struct timespec ts = {0, 200 * 1000000L};
	nanosleep(&ts, NULL);
	adbd_signal(SIGCONT);
}

/* A step of the audio gadget's that failed: its name, the path and errno, for the log (the device's
 * "did not all go back" needs them). Returns false. */
static bool failed(const char *step, const char *path) {
	printf("dac: gadget: %s %s: %s\n", step, path, strerror(errno));
	return false;
}

static bool set_all(const char *g, const char *const rels[], const char *const vals[], size_t n) {
	bool ok = true;
	for (size_t i = 0; i < n; i++) {
		if (set(g, rels[i], vals[i])) continue;
		char p[512];
		gpath(p, sizeof(p), g, rels[i]);
		ok = failed("write", p);
	}
	return ok;
}

static bool is_uac(const char *name) { return strncmp(name, "uac_sa.", 7) == 0; }
static bool is_ours(const char *name) { return is_uac(name) || strcmp(name, HID_FUNC) == 0; }

/* The entries of <g>/<rel> that match, removed when ok is not NULL (a link unlinked, a
 * function rmdir'd; *ok false if one stays). Returns how many matched. */
static int matching(const char *g, const char *rel, bool (*match)(const char *), bool *ok) {
	char dir[512], names[8][64];
	gpath(dir, sizeof(dir), g, rel);
	DIR *d = opendir(dir);
	if (!d) return 0;
	int n = 0;
	struct dirent *e;
	while ((e = readdir(d)) && n < 8)
		if (match(e->d_name)) snprintf(names[n++], sizeof(names[0]), "%.63s", e->d_name);
	closedir(d);
	for (int i = 0; ok && i < n; i++) { /* not while reading the directory */
		char p[1024];
		snprintf(p, sizeof(p), "%s/%s", dir, names[i]);
		struct stat st;
		bool link = lstat(p, &st) == 0 && S_ISLNK(st.st_mode);
		if (!(link ? unlink(p) == 0 : rmdir_force(p))) *ok = failed(link ? "unlink" : "rmdir", p);
	}
	return n;
}

static bool link_function(const char *g, const char *f) {
	char rel[128], target[512], link[512];
	snprintf(rel, sizeof(rel), "functions/%s", f);
	gpath(target, sizeof(target), g, rel);
	snprintf(rel, sizeof(rel), "configs/c.1/%s", f);
	gpath(link, sizeof(link), g, rel);
	if (symlink(target, link) != 0 && errno != EEXIST) return false;
	size_t len = strlen(links_made);
	snprintf(links_made + len, sizeof(links_made) - len, "%s%s", len ? " " : "", f);
	return true;
}

/* A bind write can fail (EBUSY) though the gadget is bound: UDC is read back instead. */
static bool bind_checked(const char *g, const char *fallback) {
	char p[512], cur[128] = "";
	bool wrote = bind(g, fallback);
	int err = errno;
	gpath(p, sizeof(p), g, "UDC");
	if (read_attr(p, cur, sizeof(cur)) && cur[0] && strcmp(cur, "none") != 0) return true;
	if (wrote) printf("dac: gadget: bind %s: written, but reads \"%s\"\n", p, cur);
	errno = err;
	return wrote ? false : failed("bind", p);
}

static bool unbind_logged(const char *g) {
	char p[512];
	gpath(p, sizeof(p), g, "UDC");
	return unbind(g) || failed("unbind", p);
}

/* True when functionfs is not mounted (any more). While it is (EBUSY: the HID side still holds
 * ep0), functions/ffs.hid must stay: removing it under the mount frees what the umount later
 * writes through (f_fs on 4.4). */
static bool unmount_ffs(void) {
	if (!on_target() || umount2(ffs_dir(), 0) == 0 || errno == EINVAL || errno == ENOENT) return true;
	return failed("umount", ffs_dir());
}

/* functionfs mounted at ffs_dir (/proc/mounts); never on the host. */
static bool ffs_mounted(void) {
	if (!on_target()) return false;
	FILE *f = fopen("/proc/mounts", "re");
	if (!f) return false;
	char line[512], dir[256], type[64];
	bool found = false;
	while (!found && fgets(line, sizeof(line), f))
		found = sscanf(line, "%*s %255s %63s", dir, type) == 2 && strcmp(dir, ffs_dir()) == 0 && strcmp(type, "functionfs") == 0;
	fclose(f);
	return found;
}

/* Our links out, functionfs unmounted, our functions out (ffs.hid only once unmounted). */
static bool remove_ours(const char *g) {
	bool ok = true;
	matching(g, "configs/c.1", is_ours, &ok);
	bool unmounted = unmount_ffs();
	matching(g, "functions", unmounted ? is_ours : is_uac, &ok);
	return unmounted && ok;
}

/* Stock's uac_device_config.sh: the first 6 characters of efuse_chip_id's second field. */
static void dac_serial(char out[8]) {
	char line[128];
	if (!read_attr("/proc/jz/efuse/efuse_chip_id", line, sizeof(line)) || sscanf(line, "%*s %6s", out) != 1)
		snprintf(out, 8, "123456");
}

static void keep_adb(void) {
	const char *g = ADB_GADGET;
	char p[512];
	gpath(p, sizeof(p), g, "UDC");
	if (!read_attr(p, kept.udc, sizeof(kept.udc))) kept.udc[0] = '\0';
	for (int i = 0; i < 3; i++) {
		gpath(p, sizeof(p), g, class_attrs[i]);
		if (!read_attr(p, kept.cls[i], sizeof(kept.cls[i]))) snprintf(kept.cls[i], sizeof(kept.cls[i]), "%s", no_class[i]);
	}
	for (int i = 0; i < 2; i++) {
		gpath(p, sizeof(p), g, id_attrs[i]);
		if (!read_attr(p, kept.ids[i], sizeof(kept.ids[i]))) snprintf(kept.ids[i], sizeof(kept.ids[i]), "%s", stock_ids[i]);
		gpath(p, sizeof(p), g, string_attrs[i]);
		if (!read_attr(p, kept.strs[i], sizeof(kept.strs[i]))) snprintf(kept.strs[i], sizeof(kept.strs[i]), "%s", stock_strings[i]);
	}
	kept.valid = true;
}

/* adb_demo carries something of ours: a link, a function, or the audio class. */
static bool adb_has_ours(void) {
	const char *g = ADB_GADGET;
	char p[512], v[64];
	gpath(p, sizeof(p), g, "bDeviceClass");
	bool dac_class_set = read_attr(p, v, sizeof(v)) && strcasecmp(v, dac_class[0]) == 0; /* configfs reads 0xef */
	return dac_class_set || matching(g, "configs/c.1", is_ours, NULL) || matching(g, "functions", is_ours, NULL);
}

static bool dac_gadget_exists(void) {
	char p[512];
	gpath(p, sizeof(p), DAC_GADGET, NULL);
	return is_dir(p);
}

/* adb_demo back to ADB only (adbd stopped): with nothing kept, class 0 and S440adb's IDs and strings.
 * Untouched when nothing of ours is in it. */
static bool restore_adb(void) {
	const char *g = ADB_GADGET;
	char p[512];
	if (!kept.valid && !adb_has_ours()) return true;
	bool ok = unbind_logged(g);
	ok = remove_ours(g) && ok;
	char link[512];
	struct stat st;
	gpath(p, sizeof(p), g, "functions/" ADB_FUNC);
	gpath(link, sizeof(link), g, "configs/c.1/" ADB_FUNC);
	if (is_dir(p) && lstat(link, &st) != 0 && !link_function(g, ADB_FUNC)) ok = failed("link", link);
	const char *cls[3], *ids[2], *strs[2];
	for (int i = 0; i < 3; i++) cls[i] = kept.valid ? kept.cls[i] : no_class[i];
	for (int i = 0; i < 2; i++) ids[i] = kept.valid ? kept.ids[i] : stock_ids[i];
	for (int i = 0; i < 2; i++) strs[i] = kept.valid ? kept.strs[i] : stock_strings[i];
	ok = set_all(g, class_attrs, cls, 3) && ok;
	ok = set_all(g, id_attrs, ids, 2) && ok;
	ok = set_all(g, string_attrs, strs, 2) && ok;
	return bind_checked(g, kept.valid ? kept.udc : NULL) && ok;
}

static bool remove_dac_gadget(void) {
	const char *g = DAC_GADGET;
	if (!dac_gadget_exists()) return true;
	bool ok = unbind_logged(g);
	if (!remove_ours(g)) return false; /* ffs.hid still mounted: the gadget stays for the next down */
	if (remove_own_gadget(g)) return ok;
	char p[512];
	gpath(p, sizeof(p), g, NULL);
	return failed("remove", p);
}

/* Both gadgets back, adbd stopped. The order matters on 4.4's f_fs: the last close of a ready
 * functionfs unregisters the gadget holding it, and adbd, told of the unbind, binds adb_demo
 * again at once with whatever links exist then. So each gadget holding ours is unbound first,
 * then hid_stop (may be NULL) closes the media keys' files (adbd stopped, nothing bound: the
 * close unbinds nothing), and only then are the links, the mount and the functions removed. What
 * was kept stays until it has all gone back, for the caller's second usbg_dac_down. */
static bool put_back(void (*hid_stop)(void *ud), void *ud) {
	bool dac = dac_gadget_exists(), adb = usbg_adb_gadget() && (kept.valid || adb_has_ours());
	bool ok = true;
	if (dac) ok = unbind_logged(DAC_GADGET) && ok;
	if (adb) ok = unbind_logged(ADB_GADGET) && ok;
	if (hid_stop) hid_stop(ud);
	if (dac) ok = remove_dac_gadget() && ok;
	if (adb) ok = restore_adb() && ok;
	ok = unmount_ffs() && ok; /* a mount left with no function of ours in either gadget */
	if (ok) kept.valid = false;
	return ok;
}

/* The gadget built and bound, adbd stopped; NULL, or the step that failed. *hid_up: hid_ready
 * returned true. */
static const char *build(const char *g, bool adb, bool (*hid_ready)(const char *, void *), void *ud, bool *hid_up) {
	if (!adb) {
		char serial[8];
		dac_serial(serial);
		if (!create_own_gadget(g, DAC_PRODUCT, serial, "dac")) return "make r1_dac";
	}
	if (!unbind_logged(g)) return "unbind";
	/* ffs.adb comes out to go back in after uac_sa; any other function stays linked. */
	bool ok = true;
	char p[512];
	matching(g, "configs/c.1", is_ours, &ok);
	gpath(p, sizeof(p), g, "configs/c.1/" ADB_FUNC);
	if (!ok || (unlink(p) != 0 && errno != ENOENT)) return "unlink";
	if (!mk(g, "functions/" UAC_FUNC) || !set(g, "functions/" UAC_FUNC "/c_chmask", "0x03") ||
		!set(g, "functions/" UAC_FUNC "/c_ssize", "2") || !set(g, "functions/" UAC_FUNC "/p_chmask", "0"))
		return "make uac_sa";
	if (hid_ready) {
		if (!mk(g, "functions/" HID_FUNC)) return "make ffs.hid";
		if (on_target() && (!dev_mkdir_p(ffs_dir()) || mount("hid", ffs_dir(), "functionfs", 0, NULL) != 0))
			return "mount functionfs";
		if (!hid_ready(ffs_dir(), ud)) return "start the HID keys";
		*hid_up = true;
	}
	/* The IDs too, while unbound: the host reads them at the enumeration the bind makes. */
	if (!set_all(g, class_attrs, dac_class, 3) || !set_all(g, id_attrs, dac_ids, 2) ||
		!set_all(g, string_attrs, dac_strings, 2))
		return "class, IDs and strings";
	if (!link_function(g, UAC_FUNC) || (adb && !link_function(g, ADB_FUNC)) || (hid_ready && !link_function(g, HID_FUNC)))
		return "link";
	if (!bind_checked(g, adb ? kept.udc : NULL)) return "bind";
	return NULL;
}

static bool live; /* usbg_dac_up succeeded, and no usbg_dac_down since */

bool usbg_dac_up(bool (*hid_ready)(const char *ffs_dir, void *ud), void (*hid_stop)(void *ud), void *ud, char *err,
	size_t cap) {
	if (err && cap) err[0] = '\0';
	links_made[0] = '\0';
	const char *why = NULL;
	if (live && usbg_dac_linked()) {
		why = "already up"; /* what is kept of adb_demo is not overwritten */
	} else if (!mount_configfs()) {
		why = "mount configfs";
	} else {
		adbd_signal(SIGSTOP);
		/* What an earlier run or a teardown that did not finish left (ffs.hid kept under a busy
		 * mount, the mount, r1_dac, a link) goes first, as a crash's would: else the mount or the
		 * bind fails until a reboot. */
		if (usbg_dac_leftovers()) {
			printf("dac: gadget: clearing what an earlier start left\n");
			if (!put_back(NULL, NULL)) why = "clear what was left";
			else if (!mount_configfs()) why = "mount configfs"; /* r1_dac's removal let go of it */
		}
		bool hid_up = false;
		if (!why) {
			bool adb = usbg_adb_gadget();
			if (adb) keep_adb();
			why = build(adb ? ADB_GADGET : DAC_GADGET, adb, hid_ready, ud, &hid_up);
		}
		/* After the bind; already the default, written so a changed default cannot silently
		 * break the clock. Skipped when the node is missing. */
		const char *fb = "/sys/devices/virtual/uac_sa/uac_sa/dynamic_feedback";
		if (!why && access(fb, F_OK) == 0 && !write_attr(fb, "1")) why = "dynamic_feedback";
		if (why) {
			printf("dac: gadget: the start failed at %s; putting it back\n", why);
			put_back(hid_up ? hid_stop : NULL, ud); /* its files closed after the unbind, before the umount */
		}
		live = !why;
		adbd_continue();
	}
	if (why && err && cap) snprintf(err, cap, "%s", why);
	return !why;
}

bool usbg_dac_down(void (*hid_stop)(void *ud), void *ud) {
	live = false;
	adbd_signal(SIGSTOP);
	bool ok = put_back(hid_stop, ud);
	adbd_continue();
	return ok;
}

bool usbg_dac_leftovers(void) {
	return dac_gadget_exists() || (usbg_adb_gadget() && adb_has_ours()) || ffs_mounted();
}

void usbg_adbd_continue(void) {
	adbd_signal(SIGCONT);
}

bool usbg_dac_linked(void) {
	return matching(ADB_GADGET, "configs/c.1", is_uac, NULL) > 0 || matching(DAC_GADGET, "configs/c.1", is_uac, NULL) > 0;
}
