#include "src/device/battery.h"
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool read_attr(const char *root, const char *sup, const char *attr, char *v, size_t cap) {
	char path[512];
	snprintf(path, sizeof(path), "%s/%s/%s", root, sup, attr);
	FILE *f = fopen(path, "r");
	if (!f) return false;
	bool ok = fgets(v, (int)cap, f) != NULL;
	fclose(f);
	if (ok) v[strcspn(v, "\r\n")] = '\0';
	return ok;
}

bool battery_read(battery_t *out) {
	const char *root = getenv("R1_POWER_SUPPLY");
	if (!root || !*root) root = "/sys/class/power_supply";
	out->capacity = -1;
	out->charging = false;
	out->external = false;
	out->voltage_mv = -1;
	DIR *d = opendir(root);
	if (!d) return false;
	bool found = false;
	struct dirent *e;
	while ((e = readdir(d))) {
		if (e->d_name[0] == '.') continue;
		char type[64], v[64];
		if (!read_attr(root, e->d_name, "type", type, sizeof(type))) continue;
		if (strcmp(type, "USB") == 0 || strcmp(type, "Mains") == 0) {
			if (read_attr(root, e->d_name, "online", v, sizeof(v)) && atoi(v) == 1) out->external = true;
		} else if (strcmp(type, "Battery") == 0 && !found && strcmp(e->d_name, "axp_battery") != 0) {
			if (!read_attr(root, e->d_name, "capacity", v, sizeof(v))) continue;
			int c = atoi(v);
			out->capacity = c < 0 ? 0 : c > 100 ? 100 : c;
			out->charging = read_attr(root, e->d_name, "status", v, sizeof(v)) && strcmp(v, "Charging") == 0;
			if (read_attr(root, e->d_name, "voltage_now", v, sizeof(v)) && atol(v) > 0) out->voltage_mv = (int)(atol(v) / 1000);
			found = true;
		}
	}
	closedir(d);
	return found;
}
