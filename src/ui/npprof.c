#include "src/ui/npprof.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "src/core/lang.h"
#include "src/core/prefs.h"

/* Intensity's old choices (Brightness: Dim, Normal, Bright, Brightest) are the values that keep in dark what they
 * kept. */
const np_set_info_t np_sets[NP_SET_COUNT] = {
	[NP_SET_GRAD_STRENGTH] = {NP_BG_GRADIENT, "np.grad.amount", "np.grad.strength", TR_MARK("Intensity"), 10, 100, 100, true, 3, {50, 75, 100}},
	[NP_SET_GRAD_LENGTH] = {NP_BG_GRADIENT, "np.grad.reach", "np.grad.length", TR_MARK("Length"), 25, 100, 100, true, 3, {50, 75, 100}},
	[NP_SET_BLUR_STRENGTH] = {NP_BG_BLUR, "np.blur.strength", "np.blur.bright", TR_MARK("Intensity"), 0, 100, 50, true, 4, {29, 50, 75, 100}},
	[NP_SET_BLUR_SOFT] = {NP_BG_BLUR, "np.blur.softness", "np.blur.soft", TR_MARK("Softness"), 1, 12, 3, false, 3, {1, 3, 12}},
	[NP_SET_BLUR_COLOUR] = {NP_BG_BLUR, "np.blur.sat", "np.blur.colour", TR_MARK("Saturation"), 0, 200, 100, true, 3, {60, 100, 150}},
	[NP_SET_DUO_STRENGTH] = {NP_BG_DUOTONE, "np.duo.strength", "np.duo.bright", TR_MARK("Intensity"), 0, 100, 50, true, 4, {29, 50, 75, 100}},
	[NP_SET_DUO_CONTRAST] = {NP_BG_DUOTONE, "np.duo.con", "np.duo.contrast", TR_MARK("Contrast"), 0, 100, 50, true, 3, {0, 50, 90}},
	[NP_SET_MESH_STRENGTH] = {NP_BG_MESH, "np.mesh.strength", "np.mesh.bright", TR_MARK("Intensity"), 0, 100, 50, true, 4, {29, 50, 75, 100}},
	[NP_SET_MESH_COLOUR] = {NP_BG_MESH, "np.mesh.sat", "np.mesh.colour", TR_MARK("Saturation"), 0, 200, 100, true, 3, {59, 100, 141}},
	[NP_SET_MESH_BLEND] = {NP_BG_MESH, "np.mesh.spread", "np.mesh.blend", TR_MARK("Blend"), 0, 100, 50, true, 3, {0, 50, 100}},
};

/* A whole number, all of s ("" and anything else: false). */
static bool int_of(const char *s, int *v) {
	if (!s || !*s) return false;
	char *end;
	long n = strtol(s, &end, 10);
	if (*end || n < -100000 || n > 100000) return false;
	*v = (int)n;
	return true;
}

static int in_range(const char *s, int lo, int hi, int def) {
	int v;
	return int_of(s, &v) && v >= lo && v <= hi ? v : def;
}

/* An old choice (a digit) as a value: else (out of range too) the default. */
static short old_choice(int set, char c) {
	const np_set_info_t *t = &np_sets[set];
	return (short)(c >= '0' && c - '0' < t->old_n ? t->old[c - '0'] : t->def);
}

/* Set's value from its key (then from its old key's choice): prefix "np." or "lock.". */
static short set_read(int set, const char *prefix) {
	const np_set_info_t *t = &np_sets[set];
	char key[48];
	snprintf(key, sizeof key, "%s%s", prefix, t->key + 3);
	const char *v = prefs_get(key, NULL);
	if (v) return (short)in_range(v, t->lo, t->hi, t->def);
	snprintf(key, sizeof key, "%s%s", prefix, t->old_key + 3);
	return old_choice(set, prefs_get(key, "")[0]);
}

/* An older reflection length (pixels, else and "bottom" to the page's foot) as a reach. */
static int reach_of_length(const char *v) {
	int px;
	if (!int_of(v, &px) || px <= 0 || px >= NP_REFL_ROOM) return NP_REFL_REACH_DEF;
	int pct = (px * 100 + NP_REFL_ROOM / 2) / NP_REFL_ROOM;
	return pct < NP_REFL_REACH_LO ? NP_REFL_REACH_LO : pct;
}

static bool on(const char *key) {
	return strcmp(prefs_get(key, "0"), "1") == 0;
}

void np_look_defaults(np_look_t *l) {
	for (int i = 0; i < NP_SET_COUNT; i++) l->set[i] = (short)np_sets[i].def;
}

void np_look_read(np_look_t *l) {
	l->bg = np_bg_parse(prefs_get("ui.np", NULL));
	l->reflection = on("np.reflection");
	l->strength = in_range(prefs_get("np.refl.strength", ""), NP_REFL_STRENGTH_LO, NP_REFL_STRENGTH_HI, NP_REFL_STRENGTH_DEF);
	l->fade = in_range(prefs_get("np.refl.fade", ""), NP_REFL_FADE_LO, NP_REFL_FADE_HI, NP_REFL_FADE_DEF);
	const char *reach = prefs_get("np.refl.reach", NULL);
	l->reach = reach ? in_range(reach, NP_REFL_REACH_LO, 100, NP_REFL_REACH_DEF)
					 : reach_of_length(prefs_get("np.refl.length", "bottom"));
	l->floor = on("np.refl.floor");
	for (int i = 0; i < NP_SET_COUNT; i++) l->set[i] = set_read(i, "np.");
}

/* Each set is a write, fsync and rename: only a key that changed pays it. A slider's drag comes here at every step. */
static void put(const char *key, const char *value) {
	if (strcmp(prefs_get(key, ""), value) != 0) prefs_set(key, value);
}

static void put_int(const char *key, int v) {
	char s[16];
	snprintf(s, sizeof s, "%d", v);
	put(key, s);
}

void np_look_write(const np_look_t *l) {
	put("ui.np", np_bg_name(l->bg));
	put("np.reflection", l->reflection ? "1" : "0");
	put_int("np.refl.strength", l->strength);
	put_int("np.refl.fade", l->fade);
	put_int("np.refl.reach", l->reach);
	put("np.refl.floor", l->floor ? "1" : "0");
	for (int i = 0; i < NP_SET_COUNT; i++)
		if (np_sets[i].bg == l->bg) put_int(np_sets[i].key, l->set[i]);
}

bool np_look_equal(const np_look_t *a, const np_look_t *b) {
	if (a->bg != b->bg || a->reflection != b->reflection || a->strength != b->strength || a->fade != b->fade ||
		a->reach != b->reach || a->floor != b->floor)
		return false;
	for (int i = 0; i < NP_SET_COUNT; i++)
		if (np_sets[i].bg == a->bg && a->set[i] != b->set[i]) return false;
	return true;
}

int np_look_value(const np_look_t *l, np_set_t set) {
	int v = l->set[set];
	switch (set) {
	case NP_SET_GRAD_LENGTH:
		return v * 8; /* of the page's 800 rows */
	case NP_SET_DUO_CONTRAST:
		return 60 - v / 2; /* 60 low, 35, 10 high */
	case NP_SET_MESH_COLOUR:
		return v * 170 / 100;
	default:
		return v;
	}
}

int np_look_tune(const np_look_t *l, backdrop_kind_t *kind, backdrop_tune_t *tune) {
	static const backdrop_tune_t normal = BACKDROP_TUNE_NORMAL;
	*tune = normal;
	if (l->bg == NP_BG_MESH) {
		*kind = BACKDROP_MESH;
		tune->mesh_sat = np_look_value(l, NP_SET_MESH_COLOUR);
		tune->mesh_blend = np_look_value(l, NP_SET_MESH_BLEND);
		return np_look_value(l, NP_SET_MESH_STRENGTH);
	}
	if (l->bg == NP_BG_DUOTONE) {
		*kind = BACKDROP_DUOTONE;
		tune->dark_pct = np_look_value(l, NP_SET_DUO_CONTRAST);
		return np_look_value(l, NP_SET_DUO_STRENGTH);
	}
	*kind = BACKDROP_BLUR;
	tune->passes = np_look_value(l, NP_SET_BLUR_SOFT);
	tune->sat_pct = np_look_value(l, NP_SET_BLUR_COLOUR);
	return np_look_value(l, NP_SET_BLUR_STRENGTH);
}

void np_set_text(np_set_t set, int v, char *buf, size_t cap) {
	const np_set_info_t *t = &np_sets[set];
	if (set == NP_SET_BLUR_SOFT) /* passes, shown as a percent of their range, as the others are */
		snprintf(buf, cap, "%d %%", ((v - t->lo) * 100 + (t->hi - t->lo) / 2) / (t->hi - t->lo));
	else if (t->pct) snprintf(buf, cap, "%d %%", v);
	else snprintf(buf, cap, "%d", v);
}

/* np_sets[i]'s key for the lock: "lock." for "np.". */
static void lock_key(int i, char *key, size_t cap) {
	snprintf(key, cap, "lock.%s", np_sets[i].key + 3);
}

bool lock_look_read(np_look_t *l) {
	const char *bg = prefs_get("lock.bg", "blur");
	bool same = strcmp(bg, "np") == 0;
	np_look_read(l); /* the reflection's fields: the lock has none */
	l->reflection = false;
	l->bg = same || strcmp(np_bg_name(np_bg_parse(bg)), bg) != 0 ? NP_BG_BLUR : np_bg_parse(bg);
	for (int i = 0; i < NP_SET_COUNT; i++) l->set[i] = set_read(i, "lock.");
	return same;
}

void lock_look_write(const np_look_t *l, bool same) {
	char key[48];
	put("lock.bg", same ? "np" : np_bg_name(l->bg));
	if (same) return;
	for (int i = 0; i < NP_SET_COUNT; i++) {
		if (np_sets[i].bg != l->bg) continue;
		lock_key(i, key, sizeof key);
		put_int(key, l->set[i]);
	}
}

void lock_look_shown(np_look_t *l) {
	if (lock_look_read(l)) np_look_read(l);
	l->reflection = false;
}

static void prof_key(int i, char *key, size_t cap) {
	snprintf(key, cap, "np.prof.%d", i);
}

int np_prof_count(void) {
	int n = 0;
	char key[24];
	for (; n < NP_PROF_MAX; n++) {
		prof_key(n, key, sizeof key);
		const char *v = prefs_get(key, "");
		if (!v[0]) break;
	}
	return n;
}

/* An older profile's np_sets: a choice digit each (as many as there are; the rest at their defaults). */
static void sets_of_digits(np_look_t *l, const char *digits) {
	size_t got = strlen(digits);
	for (int k = 0; k < NP_SET_COUNT; k++) l->set[k] = old_choice(k, (size_t)k < got ? digits[k] : '\0');
}

/* Format 4's np_sets: values with a comma between (fewer: the rest at their defaults; out of range: the default). */
static void sets_of_values(np_look_t *l, const char *v) {
	np_look_defaults(l);
	for (int k = 0; k < NP_SET_COUNT && *v; k++) {
		char one[12];
		size_t n = strcspn(v, ",");
		snprintf(one, sizeof one, "%.*s", (int)(n < sizeof one ? n : sizeof one - 1), v);
		l->set[k] = (short)in_range(one, np_sets[k].lo, np_sets[k].hi, np_sets[k].def);
		v += n + (v[n] == ',');
	}
}

bool np_prof_get(int i, np_look_t *l, char *name, size_t cap) {
	if (i < 0 || i >= NP_PROF_MAX) return false;
	char key[24], bg[16], len[8], sets[NP_SET_COUNT * 6 + 1] = "";
	prof_key(i, key, sizeof key);
	const char *v = prefs_get(key, "");
	int refl, floor = 0, strength, fade, at = 0; /* (the grain's field skipped: there is none now) */
	if (v[0] == '4') {
		if (sscanf(v, "4;%15[^;];%d;%d;%d;%d;%7[^;];%*d;%60[0-9,];%n", bg, &refl, &floor, &strength, &fade, len, sets, &at) != 7)
			return false;
	} else if (v[0] == '3') {
		if (sscanf(v, "3;%15[^;];%d;%d;%d;%d;%7[^;];%*d;%15[0-9];%n", bg, &refl, &floor, &strength, &fade, len, sets, &at) != 7)
			return false;
	} else if (v[0] == '2') {
		if (sscanf(v, "2;%15[^;];%d;%d;%d;%d;%7[^;];%*d;%n", bg, &refl, &floor, &strength, &fade, len, &at) != 6)
			return false;
	} else if (sscanf(v, "1;%15[^;];%d;%d;%d;%7[^;];%*d;%n", bg, &refl, &strength, &fade, len, &at) != 5) {
		return false;
	}
	if (!at || !v[at]) return false;
	*l = (np_look_t){np_bg_parse(bg), refl == 1, strength, fade, 0, floor == 1, {0}};
	if (l->strength < NP_REFL_STRENGTH_LO || l->strength > NP_REFL_STRENGTH_HI) l->strength = NP_REFL_STRENGTH_DEF;
	if (l->fade < NP_REFL_FADE_LO || l->fade > NP_REFL_FADE_HI) l->fade = NP_REFL_FADE_DEF;
	if (v[0] == '4') {
		l->reach = in_range(len, NP_REFL_REACH_LO, 100, NP_REFL_REACH_DEF);
		sets_of_values(l, sets);
	} else {
		l->reach = reach_of_length(len);
		sets_of_digits(l, sets);
	}
	snprintf(name, cap, "%s", v + at);
	return true;
}

static void prof_put(int i, const np_look_t *l, const char *name) {
	char key[24], v[160], sets[NP_SET_COUNT * 6 + 1];
	prof_key(i, key, sizeof key);
	size_t n = 0;
	for (int k = 0; k < NP_SET_COUNT; k++) n += (size_t)snprintf(sets + n, sizeof sets - n, k ? ",%d" : "%d", l->set[k]);
	snprintf(v, sizeof v, "4;%s;%d;%d;%d;%d;%d;0;%s;%s", np_bg_name(l->bg), l->reflection, l->floor, l->strength, l->fade,
		l->reach, sets, name);
	prefs_set(key, v);
}

bool np_prof_save(const np_look_t *l, const char *name) {
	size_t len = strlen(name);
	if (!len || len > NP_PROF_NAME_MAX || strchr(name, '\n')) return false;
	int n = np_prof_count();
	for (int i = 0; i < n; i++) {
		np_look_t had;
		char old[NP_PROF_NAME_MAX + 1];
		if (np_prof_get(i, &had, old, sizeof old) && strcasecmp(old, name) == 0) {
			prof_put(i, l, name);
			return true;
		}
	}
	if (n == NP_PROF_MAX) return false;
	prof_put(n, l, name);
	return true;
}

void np_prof_delete(int i) {
	int n = np_prof_count();
	if (i < 0 || i >= n) return;
	char key[24], next[24];
	for (int j = i; j < n - 1; j++) {
		prof_key(j, key, sizeof key);
		prof_key(j + 1, next, sizeof next);
		char v[160];
		snprintf(v, sizeof v, "%s", prefs_get(next, ""));
		prefs_set(key, v);
	}
	prof_key(n - 1, key, sizeof key);
	prefs_set(key, "");
}

int np_prof_next(const np_look_t *l) {
	int n = np_prof_count();
	if (!n) return -1;
	for (int i = 0; i < n; i++) {
		np_look_t p;
		char name[NP_PROF_NAME_MAX + 1];
		if (np_prof_get(i, &p, name, sizeof name) && np_look_equal(&p, l)) return (i + 1) % n;
	}
	return 0;
}
