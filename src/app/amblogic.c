#include "src/app/amblogic.h"

#include <errno.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "src/decoders/decoder.h"
#include "src/device/volume.h"
#include "src/engine/ambient.h"

/* Audio the decoders open, but not DSD (its own path, never mixed), and no hidden file (macOS's "._" files). */
static bool usable(const char *name) {
	if (!name || name[0] == '.' || !decoder_supported_path(name)) return false;
	const char *dot = strrchr(name, '.');
	return !(dot && (strcasecmp(dot, ".dsf") == 0 || strcasecmp(dot, ".dff") == 0));
}

static int by_name(const void *a, const void *b) {
	return strcasecmp(*(char *const *)a, *(char *const *)b);
}

size_t amb_files_pick(char **names, size_t n) {
	size_t k = 0;
	for (size_t i = 0; i < n; i++) {
		if (usable(names[i])) names[k++] = names[i];
		else free(names[i]);
	}
	if (k) qsort(names, k, sizeof *names, by_name);
	for (size_t i = AMB_MAX_FILES; i < k; i++) free(names[i]);
	return k < AMB_MAX_FILES ? k : AMB_MAX_FILES;
}

void amb_display_name(const char *file, char *out, size_t n) {
	if (!n) return;
	out[0] = '\0';
	if (!file) return;
	const char *dot = strrchr(file, '.');
	size_t len = dot && dot != file ? (size_t)(dot - file) : strlen(file);
	if (len >= n) len = n - 1;
	memcpy(out, file, len);
	out[len] = '\0';
}

int amb_level_parse(const char *pref) {
	if (!pref || !*pref) return AMB_LEVEL_DEFAULT;
	char *end;
	errno = 0;
	long v = strtol(pref, &end, 10);
	if (errno || *end) return AMB_LEVEL_DEFAULT;
	return v < AMB_LEVEL_MIN ? AMB_LEVEL_MIN : v > AMB_LEVEL_MAX ? AMB_LEVEL_MAX : (int)v;
}

bool amb_mode_parse(const char *pref) {
	return pref && strcmp(pref, "independent") == 0;
}

int amb_volume_parse(const char *pref, int fallback) {
	if (!pref || !*pref) return fallback;
	char *end;
	errno = 0;
	long v = strtol(pref, &end, 10);
	if (errno || *end) return fallback;
	return v < 0 ? 0 : v > 100 ? 100 : (int)v;
}

void amb_plan(int music_raw, bool independent, int level_db, int step_raw, bool high, bool lift, amb_plan_t *out) {
	out->boost = 0;
	out->to = 255;
	out->music_db10 = 0;
	if (music_raw < 0) {
		out->hw = -1;
		out->amb_db10 = (independent || level_db > 0 ? 0 : level_db) * 10;
		return;
	}
	int a = independent ? step_raw : music_raw >= 255 ? 255 : music_raw - 2 * level_db;
	if (lift && independent) out->to = step_raw;
	else if (lift && level_db > 0) out->boost = 2 * level_db;
	int h = out->hw = volume_lifted(music_raw, out->boost, out->to, high);
	if (h < 255 && music_raw >= 255) out->music_db10 = AMB_GAIN_MIN_DB * 10;
	else if (h < 255) out->music_db10 = -(music_raw - h) * 5;
	out->amb_db10 = a >= 255 || h >= 255 ? AMB_GAIN_MIN_DB * 10 : a <= h ? 0 : -(a - h) * 5;
}

/* The curve only grows quieter as the step falls, so the first step from the top whose raw passes the target and the
 * one above it are the two nearest. */
int amb_step_for(int music_raw, int level_db, bool high) {
	int want = music_raw - 2 * level_db;
	for (int step = 100; step > 1; step--) {
		int raw = volume_to_raw_gain(step, high);
		if (raw < want) continue;
		if (step < 100 && want - volume_to_raw_gain(step + 1, high) <= raw - want) return step + 1;
		return step;
	}
	int above = volume_to_raw_gain(2, high);
	return want - above <= volume_to_raw_gain(1, high) - want ? 2 : 1;
}

int amb_level_for(int music_raw, int step, bool high) {
	int d = volume_to_raw_gain(step, high) - music_raw; /* half dB quieter than the music */
	int db = d >= 0 ? -((d + 1) / 2) : -d / 2;
	return db < AMB_LEVEL_MIN ? AMB_LEVEL_MIN : db > AMB_LEVEL_MAX ? AMB_LEVEL_MAX : db;
}
