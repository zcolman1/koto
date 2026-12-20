#include "src/device/radio.h"

#include <dirent.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "src/device/child.h"

#define RADIO_MS 40000 /* the lock (the other radio's turn, or the boot's load), then the chip's firmware */
#define SLEEP_MS 10000 /* each radio's off before a suspend: on the app thread */
#define LOG_TAIL 3000  /* of a failed act's output */

/* $1: the root, "" but in the tests. */
static const struct {
	const char *name, *cmd;
} acts[] = {
	[RADIO_WIFI_LOAD] = {"wifi-load", ". \"$1/usr/bin/aic_radio.sh\" && aic_radio_lock && aic_wifi_load"},
	[RADIO_WIFI_OFF] = {"wifi-off", "sh \"$1/usr/bin/wifi_off.sh\""},
	[RADIO_BT_ON] = {"bt-on", "sh \"$1/usr/bin/bt_enable_aic.sh\""},
	[RADIO_BT_OFF] = {"bt-off", "sh \"$1/usr/bin/bt_disable\""},
};

static const char *root(void) {
	return dev_env("R1_RADIO_ROOT", "");
}

static bool read_word(const char *path, char *buf, size_t cap) {
	FILE *f = fopen(path, "re");
	if (!f) return false;
	bool ok = fgets(buf, (int)cap, f) != NULL;
	fclose(f);
	if (ok) buf[strcspn(buf, " \r\n")] = '\0';
	return ok;
}

static bool exists(const char *path) {
	char p[300];
	snprintf(p, sizeof p, "%s%s", root(), path);
	return access(p, F_OK) == 0;
}

bool radio_aic(void) {
	char path[300], type[16];
	snprintf(path, sizeof path, "%s/run/r1_wireless_type", root());
	return read_word(path, type, sizeof type) && strcmp(type, "aic") == 0;
}

static void log_tail(const char *name, const char *path) {
	FILE *f = fopen(path, "re");
	if (!f) return;
	char line[256];
	if (fseek(f, -LOG_TAIL, SEEK_END) != 0) rewind(f); /* shorter than that */
	while (fgets(line, sizeof line, f)) printf("radio: %s: %.*s\n", name, (int)strcspn(line, "\r\n"), line);
	fclose(f);
}

static bool run_within(radio_act_t act, int limit_ms) {
	const char *name = acts[act].name;
	char log[320], cmd[700];
	snprintf(log, sizeof log, "%s/tmp/koto-radio-%s.log", root(), name);
	/* A file, as hciattach keeps the output open for as long as Bluetooth is on. */
	snprintf(cmd, sizeof cmd,
			 "PATH=$PATH:/bin:/sbin:/usr/bin:/usr/sbin; rm -f \"$2\"; (%s) >\"$2\" 2>&1 && exit 0; rc=$?; "
			 "dmesg 2>/dev/null | grep -iE 'aic|rwnx' | tail -n 20 >>\"$2\"; exit $rc",
			 acts[act].cmd);
	const char *argv[] = {"/bin/sh", "-c", cmd, "radio", root(), log, NULL};
	struct timespec a, b;
	clock_gettime(CLOCK_MONOTONIC, &a);
	int rc = child_run_quiet(argv, limit_ms);
	clock_gettime(CLOCK_MONOTONIC, &b);
	printf("radio: %s: %s (%d, %lld ms)\n", name, rc == 0 ? "ok" : "failed", rc,
		   (long long)(b.tv_sec - a.tv_sec) * 1000 + (b.tv_nsec - a.tv_nsec) / 1000000);
	if (rc != 0) log_tail(name, log);
	return rc == 0;
}

bool radio_run(radio_act_t act) {
	return run_within(act, RADIO_MS);
}

/* The rfkill switch HiBy's driver makes for the chip's Bluetooth power is on. */
static bool bt_powered(void) {
	char dir[300], path[600], word[32];
	snprintf(dir, sizeof dir, "%s/sys/class/rfkill", root());
	DIR *d = opendir(dir);
	if (!d) return false;
	bool on = false;
	struct dirent *de;
	while (!on && (de = readdir(d))) {
		if (strncmp(de->d_name, "rfkill", 6) != 0) continue;
		snprintf(path, sizeof path, "%s/%.40s/name", dir, de->d_name);
		if (!read_word(path, word, sizeof word) || strcmp(word, "bluetooth") != 0) continue;
		snprintf(path, sizeof path, "%s/%.40s/state", dir, de->d_name);
		on = read_word(path, word, sizeof word) && strcmp(word, "1") == 0;
	}
	closedir(d);
	return on;
}

bool radio_sleep(void) {
	/* Their exit statuses don't matter: a chip that never came up fails both, and may sleep. */
	run_within(RADIO_WIFI_OFF, SLEEP_MS);
	run_within(RADIO_BT_OFF, SLEEP_MS);
	bool wifi = exists("/sys/module/aic8800_fdrv"), bt = exists("/sys/class/bluetooth/hci0") || bt_powered();
	if (wifi || bt) printf("radio: still on: %s%s%s\n", wifi ? "Wi-Fi" : "", wifi && bt ? ", " : "", bt ? "Bluetooth" : "");
	return !wifi && !bt;
}
