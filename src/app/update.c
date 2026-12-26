#include "src/app/update.h"

#include <dirent.h>
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>

#include "src/app/podnet.h"
#include "src/app/system.h"
#include "src/app/updlogic.h"
#include "src/app/wifi.h"
#include "src/core/fsutil.h"
#include "src/core/lang.h"
#include "src/core/prefs.h"

#define ROOM_LEFT (8u << 20) /* free on the card after the download: the library's database has to fit too */
#define PATH_CAP 1100        /* podnet_job_t's path */

static struct {
	char root[1024];       /* the card's; "" before update_start and after update_shutdown */
	upd_release_t latest;  /* what the last check found, when it is newer than this koto; else version "" */
	bool ready;            /* its image is on the card, whole */
	uint64_t have;         /* the bytes of it on the card so far */
	podnet_job_t *check;   /* podnet's; NULL: none */
	bool by_hand;          /* the person waits for check's answer */
	podnet_job_t *get;
	bool connected;
} up;

static void toast(const char *text) {
	printf("update: toast: %s\n", text);
	ui_toast("%s", tr(text));
}

/* ---- the files ------------------------------------------------------------------------------------------------ */

static void koto_path(char out[PATH_CAP], const char *name) {
	snprintf(out, PATH_CAP, "%s/.koto/%s", up.root, name);
}

static void image_path(char out[PATH_CAP], const char *version, const char *ext) {
	char name[64];
	snprintf(name, sizeof name, "update-%s.upt%s", version, ext);
	koto_path(out, name);
}

static uint64_t size_of(const char *path) {
	struct stat st;
	return stat(path, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0 ? (uint64_t)st.st_size : 0;
}

/* r1.upt at the card's root, whatever its case (a card that tells cases apart may have R1.UPT). */
static bool find_r1(char out[PATH_CAP]) {
	DIR *d = opendir(up.root);
	struct dirent *e;
	bool found = false;
	while (d && !found && (e = readdir(d)))
		if ((found = strcasecmp(e->d_name, "r1.upt") == 0)) snprintf(out, PATH_CAP, "%s/%.6s", up.root, e->d_name);
	if (d) closedir(d);
	return found;
}

static bool move(const char *from, const char *to) {
	if (rename(from, to) == 0) return true;
	printf("update: cannot move %s to %s: %s\n", from, to, strerror(errno));
	return false;
}

/* Images of releases other than the latest go, whole or not. */
static void sweep(void) {
	char dir[PATH_CAP], keep[64], path[PATH_CAP + 256];
	koto_path(dir, "");
	snprintf(keep, sizeof keep, "update-%s.upt", up.latest.version);
	DIR *d = opendir(dir);
	struct dirent *e;
	while (d && (e = readdir(d))) {
		if (strncmp(e->d_name, "update-", 7) != 0 || !strstr(e->d_name, ".upt")) continue;
		if (up.latest.version[0] && strncmp(e->d_name, keep, strlen(keep)) == 0) continue;
		snprintf(path, sizeof path, "%s%s", dir, e->d_name);
		if (unlink(path) == 0) printf("update: %s deleted\n", e->d_name);
	}
	if (d) closedir(d);
}

/* What of the latest's image is on the card. */
static void look(void) {
	char path[PATH_CAP];
	up.ready = false;
	up.have = 0;
	if (!up.latest.version[0]) return;
	image_path(path, up.latest.version, "");
	up.ready = size_of(path) == up.latest.size;
	if (up.ready) {
		up.have = up.latest.size;
		return;
	}
	image_path(path, up.latest.version, ".part");
	up.have = size_of(path);
}

/* r is the latest: the update there is, if it is newer than this koto. */
static void set_latest(const upd_release_t *r) {
	up.latest = *r;
	if (!upd_newer(r->version, system_version())) up.latest.version[0] = '\0';
	sweep();
	look();
}

/* The card as it was before the last install: its image deleted when it is the koto that runs, else back under its own
 * name; the r1.upt it took the place of back. An r1.upt of another size is not the one put there: left alone. */
static void settle(void) {
	upd_release_t r;
	if (!upd_parse(prefs_get("update.installing", ""), &r)) return;
	char r1[PATH_CAP], path[PATH_CAP];
	bool done = !upd_newer(r.version, system_version());
	printf("update: koto %s was to be installed: %s\n", r.version, done ? "it is" : "it is not");
	if (find_r1(r1) && size_of(r1) == r.size) {
		image_path(path, r.version, "");
		if (done) unlink(r1);
		else move(r1, path);
	}
	koto_path(path, "r1.upt.kept");
	if (size_of(path) && !find_r1(r1)) {
		snprintf(r1, sizeof r1, "%s/r1.upt", up.root);
		move(path, r1);
	}
	fs_sync_dir(up.root);
	prefs_set("update.installing", "");
	if (done) {
		printf("update: toast: koto updated to %s\n", r.version);
		/* TR: %s is a version, "0.10.0" */
		ui_toast(tr("koto updated to %s"), r.version);
	} else {
		toast(TR_MARK("The update wasn't installed"));
	}
}

/* ---- the check ------------------------------------------------------------------------------------------------- */

static void check_failed(const char *error) {
	if (strcmp(error, "http-404") == 0) toast(TR_MARK("No update found")); /* the release has no update.txt */
	else if (strcmp(error, "signature") == 0) toast(TR_MARK("The update can't be trusted: its signature is wrong"));
	else if (strcmp(error, "clock") == 0) toast(TR_MARK("Set the date and time first"));
	else toast(TR_MARK("Couldn't check for updates"));
}

static void check_line(podnet_job_t *j, const pod_line_t *l) {
	(void)j;
	if (l->kind != POD_LINE_UPDATE) return;
	upd_release_t r;
	char text[160];
	snprintf(text, sizeof text, "%s %" PRIu64 " %s", l->up_version, l->size, l->up_sha256);
	if (!upd_parse(text, &r)) return;
	printf("update: the latest release is %s, this is %s\n", r.version, system_version());
	prefs_set("update.latest", text);
	set_latest(&r);
}

static void check_end(podnet_job_t *j, podnet_end_t end, const pod_line_t *last) {
	(void)j;
	bool by_hand = up.by_hand;
	up.check = NULL;
	up.by_hand = false;
	if (end == PODNET_STOPPED) return;
	if (end == PODNET_DONE || (last && strcmp(last->error, "http-404") == 0)) {
		char now[24];
		snprintf(now, sizeof now, "%lld", (long long)time(NULL));
		prefs_set("update.checked", now);
	}
	if (by_hand && end == PODNET_FAILED) check_failed(last->error);
	if (by_hand && end == PODNET_DONE && !up.latest.version[0]) toast(TR_MARK("koto is up to date"));
	ui_update_changed();
}

static void start_check(bool by_hand) {
	if (!up.root[0] || up.get) return;
	if (up.check) {
		if (!by_hand || up.by_hand) return;
		if (podnet_running() == up.check) { /* its answer is the person's now */
			up.by_hand = true;
			ui_update_changed();
			return;
		}
		podnet_cancel(up.check); /* it waits behind a download: one that does not, in its place (check_end cleared it) */
	}
	podnet_job_t *j = podnet_job(PODNET_UP_CHECK, by_hand ? PODNET_FIRST : PODNET_LAST, NULL, NULL);
	if (!j) return;
	j->no_wifi_up = !by_hand;
	j->on_line = check_line;
	j->on_end = check_end;
	up.check = j;
	up.by_hand = by_hand;
	podnet_add(j);
	ui_update_changed();
}

static bool auto_on(void) {
	return strcmp(prefs_get("update.auto", "1"), "0") != 0;
}

static void check_if_due(void) {
#if !defined(R1_TARGET)
	if (!getenv("R1NET_UPDATE_URL")) return; /* the host's runs do not ask GitHub by themselves */
#endif
	if (up.connected && auto_on() && upd_check_due(strtoll(prefs_get("update.checked", "0"), NULL, 10), (int64_t)time(NULL)))
		start_check(false);
}

/* ---- the download ----------------------------------------------------------------------------------------------- */

static void get_line(podnet_job_t *j, const pod_line_t *l) {
	(void)j;
	if (l->kind != POD_LINE_PROGRESS) return;
	up.have = l->have;
	ui_update_changed();
}

static void get_end(podnet_job_t *j, podnet_end_t end, const pod_line_t *last) {
	(void)j;
	up.get = NULL;
	if (end == PODNET_STOPPED) return;
	look();
	if (end == PODNET_FAILED) {
		if (strcmp(last->error, "signature") == 0 || strcmp(last->error, "too-big") == 0)
			toast(TR_MARK("The update was damaged on the way. Download it again."));
		else if (strcmp(last->error, "io") == 0) toast(TR_MARK("The update can't be saved to the card"));
		else toast(TR_MARK("The download stopped. Download again to go on."));
	}
	ui_update_changed();
}

/* ---- update.h --------------------------------------------------------------------------------------------------- */

static bool connected_now(void) {
	ui_wifi_state_t w;
	wifi_state(&w);
	return w.on && w.conn == UI_WIFI_CONN_CONNECTED;
}

void update_start(const char *root) {
	snprintf(up.root, sizeof up.root, "%s", root ? root : "");
	if (!up.root[0]) return;
	settle();
	upd_release_t r;
	if (upd_parse(prefs_get("update.latest", ""), &r)) set_latest(&r);
	update_wifi_changed(connected_now()); /* it may have connected already */
}

void update_shutdown(void) {
	up.root[0] = '\0';
}

void update_wifi_changed(bool connected) {
	bool connects = connected && !up.connected;
	up.connected = connected;
	if (connects && up.root[0]) check_if_due();
}

void update_drop_network(void) {
	if (up.check) podnet_cancel(up.check);
	if (up.get) podnet_cancel(up.get);
}

bool update_busy(void) {
	return up.check || up.get;
}

void update_state(ui_update_t *out) {
	memset(out, 0, sizeof *out);
	out->available = up.root[0] != '\0';
	out->auto_check = auto_on();
	snprintf(out->version, sizeof out->version, "%s", up.latest.version);
	out->size = up.latest.size;
	out->have = up.have;
	out->phase = up.get ? UI_UPDATE_DOWNLOADING : up.check && up.by_hand ? UI_UPDATE_CHECKING
		: !up.latest.version[0] ? UI_UPDATE_NONE : up.ready ? UI_UPDATE_READY : UI_UPDATE_FOUND;
}

void update_check(void) {
	if (!up.root[0]) toast(TR_MARK("No SD card inserted"));
	else start_check(true);
}

void update_set_auto(bool on) {
	prefs_set("update.auto", on ? "1" : "0");
	if (on && up.root[0]) check_if_due();
	ui_update_changed();
}

void update_download(void) {
	if (!up.root[0] || !up.latest.version[0] || up.get || up.ready) return;
	char path[PATH_CAP];
	koto_path(path, "");
	struct statvfs v;
	if (!fs_make_dirs(path) || statvfs(path, &v) != 0) {
		toast(TR_MARK("The update can't be saved to the card"));
		return;
	}
	look();
	uint64_t need = up.latest.size > up.have ? up.latest.size - up.have : 0;
	if ((uint64_t)v.f_bavail * v.f_frsize < need + ROOM_LEFT) {
		toast(TR_MARK("Not enough space on the card"));
		return;
	}
	image_path(path, up.latest.version, "");
	podnet_job_t *j = podnet_job(PODNET_UP_GET, PODNET_COVER, up.latest.version, path); /* before the podcasts' downloads */
	if (!j) return;
	j->max_bytes = up.latest.size;
	snprintf(j->sha256, sizeof j->sha256, "%s", up.latest.sha256);
	j->on_line = get_line;
	j->on_end = get_end;
	up.get = j;
	printf("update: downloading koto %s (%" PRIu64 " of %" PRIu64 " bytes are here)\n", up.latest.version, up.have,
		up.latest.size);
	podnet_add(j);
	ui_update_changed();
}

void update_cancel(void) {
	if (up.get) podnet_cancel(up.get);
}

/* The image passed system_install's check: it becomes the card's r1.upt. The pref is on the flash first: the next start
 * then knows of whatever was moved, wherever this stops. */
static bool place(void) {
	char text[160], path[PATH_CAP], r1[PATH_CAP], kept[PATH_CAP];
	upd_text(&up.latest, text, sizeof text);
	if (!prefs_set("update.installing", text) || !prefs_flush()) return false;
	image_path(path, up.latest.version, "");
	koto_path(kept, "r1.upt.kept");
	bool moved = !find_r1(r1) || move(r1, kept);
	snprintf(r1, sizeof r1, "%s/r1.upt", up.root);
	if (moved && move(path, r1)) {
		fs_sync_dir(up.root);
		printf("update: koto %s is the card's r1.upt\n", up.latest.version);
		return true;
	}
	if (size_of(kept)) move(kept, r1);
	prefs_set("update.installing", "");
	return false;
}

/* system_install refused the image: not the signed one any more (changed on the card), or signed and still not for this
 * R1. It goes: only a download makes another. */
static void refused(void) {
	char path[PATH_CAP];
	image_path(path, up.latest.version, "");
	unlink(path);
	look();
	ui_update_changed();
}

void update_install(void) {
	if (!up.root[0] || !up.ready) return;
	char path[PATH_CAP];
	image_path(path, up.latest.version, "");
	system_install(path, up.latest.sha256, place, refused);
}
