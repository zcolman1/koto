/* paneltune <216 hex digits> | stock | cal: writes the panel's six gamma tables (E0..E5, 18 values each, in that
 * order) with koto's own writer, src/device/panelcal.c. The live tuner's helper (tools/paneltune.py runs it over
 * adb once per change); koto writes its own tables again at its next start or wake. LG35583 only. */
#include <stdio.h>
#include <string.h>

#include "src/device/panelcal.h"

static int hex(char c) {
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	return -1;
}

int main(int argc, char **argv) {
	if (argc != 2) {
		fprintf(stderr, "usage: paneltune <216 hex digits> | stock | cal\n");
		return 2;
	}
	if (!panelcal_supported()) return 1;
	if (!strcmp(argv[1], "stock") || !strcmp(argv[1], "cal")) {
		panelcal_write(!strcmp(argv[1], "cal"));
		return 0;
	}
	const char *s = argv[1];
	if (strlen(s) != 2 * PANELCAL_TABLES * PANELCAL_PARAMS) {
		fprintf(stderr, "paneltune: want %d hex digits\n", 2 * PANELCAL_TABLES * PANELCAL_PARAMS);
		return 2;
	}
	uint8_t t[PANELCAL_TABLES][PANELCAL_PARAMS];
	for (int i = 0; i < PANELCAL_TABLES * PANELCAL_PARAMS; i++) {
		int hi = hex(s[2 * i]), lo = hex(s[2 * i + 1]);
		if (hi < 0 || lo < 0) {
			fprintf(stderr, "paneltune: not hex at %d\n", 2 * i);
			return 2;
		}
		t[i / PANELCAL_PARAMS][i % PANELCAL_PARAMS] = (uint8_t)(hi << 4 | lo);
	}
	panelcal_write_tables(t);
	return 0;
}
