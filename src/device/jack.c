#include "src/device/jack.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int jack_state(void) {
	const char *root = getenv("R1_SWITCH");
	if (!root || !*root) root = "/sys/class/switch";
	static const char *const names[] = {"headset", "balance"};
	int res = -1;
	for (int i = 0; i < 2; i++) {
		char path[512], v[32];
		snprintf(path, sizeof(path), "%s/%s/state", root, names[i]);
		FILE *f = fopen(path, "r");
		if (!f) continue;
		bool ok = fgets(v, sizeof(v), f) != NULL;
		fclose(f);
		if (!ok) continue;
		if (atoi(v) == 1) return 1;
		res = 0;
	}
	return res;
}

bool jack_uevent(const uevent_msg_t *m) {
	return m->subsystem && m->name && strcmp(m->subsystem, "switch") == 0 &&
	       (strcmp(m->name, "headset") == 0 || strcmp(m->name, "balance") == 0);
}
