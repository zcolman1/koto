/* The equalizer's saved settings (step 6b-iii, spec section 5): one file per setting, <state dir>/eq/<n>.eq, read
 * once at start-up and held here; edits are written EQSTORE_SAVE_MS after the last one (one write per run of
 * them), everything else at once. */
#include "src/app/eqstore.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "lvgl.h"
#include "src/core/fsutil.h"
#include "src/core/lang.h"
#include "src/core/utf8.h"

#define FILE_MAX 2048    /* a setting's file is about 280 bytes */
#define ID_MAX 100000000 /* a sanity bound on a file name we did not write */

static const uint16_t centres[DSP_EQ_BANDS] = {31, 62, 125, 250, 500, 1000, 2000, 4000, 8000, 16000};

static struct {
	bool have_dir;
	char dir[1024]; /* <state dir>/eq */
	eq_setting_t items[UI_EQ_MAX]; /* newest (highest id) first */
	bool dirty[UI_EQ_MAX];
	size_t n;
	int max_id; /* the highest id seen in the directory this run; ids are never reused */
	bool pending;
} st;

static eqstore_hooks_t hooks;
static lv_timer_t *save_timer;

void eqstore_set_hooks(const eqstore_hooks_t *h) {
	memset(&hooks, 0, sizeof hooks);
	if (h) hooks = *h;
}

bool eqstore_is_graphic(const dsp_eq_settings_t *eq) {
	for (int i = 0; i < DSP_EQ_BANDS; i++) {
		const dsp_eq_band_t *b = &eq->bands[i];
		if (!b->enabled || b->type != DSP_EQ_PEAK || b->hz != centres[i] || b->q_x100 != 141 || b->gain_tdb < -120 ||
			b->gain_tdb > 120 || b->gain_tdb % 5)
			return false;
	}
	return true;
}

static int find(int id) {
	for (size_t i = 0; i < st.n; i++)
		if (st.items[i].id == id) return (int)i;
	return -1;
}

static bool taken(const char *name, int except_id) {
	for (size_t i = 0; i < st.n; i++)
		if (st.items[i].id != except_id && strcmp(st.items[i].name, name) == 0) return true;
	return false;
}

/* in as a name: control characters as spaces, valid UTF-8, trimmed, cut at a character boundary to
 * UI_EQ_NAME_MAX bytes. Empty: none. */
static void clean_name(const char *in, size_t len, char out[UI_EQ_NAME_MAX + 1]) {
	char tmp[256];
	if (len > sizeof tmp - 1) len = sizeof tmp - 1;
	for (size_t i = 0; i < len; i++) tmp[i] = (unsigned char)in[i] < 0x20 || in[i] == 0x7f ? ' ' : in[i];
	tmp[len] = '\0';
	utf8_sanitize(tmp, len, out, UI_EQ_NAME_MAX + 1);
}

/* base, else "base 2", "base 3", ... with base cut (at a boundary) to leave room for the suffix. */
static void unique_name(const char *base, int except_id, char out[UI_EQ_NAME_MAX + 1]) {
	snprintf(out, UI_EQ_NAME_MAX + 1, "%s", base);
	for (int k = 2; taken(out, except_id); k++) {
		char suffix[16];
		int sl = snprintf(suffix, sizeof suffix, " %d", k);
		size_t keep = strlen(base);
		if (keep + (size_t)sl > UI_EQ_NAME_MAX) {
			keep = UI_EQ_NAME_MAX - (size_t)sl;
			while (keep > 0 && ((unsigned char)base[keep] & 0xC0) == 0x80) keep--;
		}
		snprintf(out, UI_EQ_NAME_MAX + 1, "%.*s%s", (int)keep, base, suffix);
	}
}

static bool write_setting(const eq_setting_t *s) {
	char peq[DSP_EQ_BANDS * 40], tmp[1100], final[1100];
	if (dsp_eq_format_filters(&s->eq, peq, sizeof peq) < 0 || strlen(peq) >= sizeof peq - 1) return false;
	if (snprintf(tmp, sizeof tmp, "%s/%d.eq.tmp", st.dir, s->id) >= (int)sizeof tmp ||
		snprintf(final, sizeof final, "%s/%d.eq", st.dir, s->id) >= (int)sizeof final)
		return false;
	FILE *f = fopen(tmp, "w");
	if (!f) {
		fprintf(stderr, "eqstore: cannot write %s: %s\n", tmp, strerror(errno));
		return false;
	}
	fprintf(f, "name=%s\nkind=%s\npeq=%s\n", s->name, s->kind == EQ_GRAPHIC ? "graphic" : "parametric", peq);
	bool ok = fflush(f) == 0 && !ferror(f) && fsync(fileno(f)) == 0;
	ok = fclose(f) == 0 && ok;
	if (ok && rename(tmp, final) != 0) ok = false;
	if (!ok) {
		fprintf(stderr, "eqstore: cannot write %s: %s\n", final, strerror(errno));
		unlink(tmp);
		return false;
	}
	fs_sync_dir(st.dir);
	return true;
}

/* One line "<key>=<value>\n" at *p (advanced past it): the value, NUL-terminated in place. NULL: not that. */
static char *take_line(char **p, const char *key) {
	size_t kl = strlen(key);
	if (strncmp(*p, key, kl) != 0 || (*p)[kl] != '=') return NULL;
	char *v = *p + kl + 1, *nl = strchr(v, '\n');
	if (!nl) return NULL; /* a line without its newline: truncated */
	*nl = '\0';
	*p = nl + 1;
	return v;
}

/* The setting in file <id>.eq, or false (why says so). */
static bool read_setting(int id, eq_setting_t *s, const char **why) {
	char path[1100], buf[FILE_MAX + 1];
	snprintf(path, sizeof path, "%s/%d.eq", st.dir, id);
	FILE *f = fopen(path, "r");
	if (!f) {
		*why = "cannot be read";
		return false;
	}
	size_t got = fread(buf, 1, sizeof buf, f);
	bool err = ferror(f);
	fclose(f);
	if (err || got > FILE_MAX) {
		*why = err ? "cannot be read" : "too long";
		return false;
	}
	buf[got] = '\0';
	*why = "does not parse";
	if (strlen(buf) != got) return false;
	char *p = buf, *name = take_line(&p, "name"), *kind = name ? take_line(&p, "kind") : NULL;
	char *peq = kind ? take_line(&p, "peq") : NULL;
	if (!peq || *p) return false;
	size_t nl = strlen(name);
	if (nl == 0 || nl > UI_EQ_NAME_MAX || !utf8_valid((const uint8_t *)name, nl) || strchr(name, '\r')) return false;
	memset(s, 0, sizeof *s);
	s->id = id;
	memcpy(s->name, name, nl + 1);
	if (strcmp(kind, "graphic") == 0) s->kind = EQ_GRAPHIC;
	else if (strcmp(kind, "parametric") == 0) s->kind = EQ_PARAMETRIC;
	else return false;
	int semis = 0;
	for (const char *c = peq; *c; c++) semis += *c == ';';
	s->eq = dsp_eq_neutral();
	if (semis != DSP_EQ_BANDS - 1 || !dsp_eq_parse_filters(peq, &s->eq)) return false;
	s->eq.enabled = true;
	if (s->kind == EQ_GRAPHIC && !eqstore_is_graphic(&s->eq)) {
		printf("eqstore: %d.eq is not the graphic layout: read as parametric\n", id);
		s->kind = EQ_PARAMETRIC;
	}
	return true;
}

/* "<n>.eq" with n canonical decimal, 1..ID_MAX: n; else 0. */
static int file_id(const char *name) {
	const char *c = name;
	long v = 0;
	if (*c < '1' || *c > '9') return 0;
	for (; *c >= '0' && *c <= '9'; c++) {
		v = v * 10 + (*c - '0');
		if (v > ID_MAX) return 0;
	}
	return strcmp(c, ".eq") == 0 ? (int)v : 0;
}

static int by_id_desc(const void *a, const void *b) {
	int x = ((const eq_setting_t *)a)->id, y = ((const eq_setting_t *)b)->id;
	return (x < y) - (x > y);
}

bool eqstore_init(const char *state_dir) {
	if (save_timer) lv_timer_delete(save_timer);
	save_timer = NULL;
	memset(&st, 0, sizeof st);
	if (!state_dir || snprintf(st.dir, sizeof st.dir, "%s/eq", state_dir) >= (int)sizeof st.dir ||
		!fs_make_dirs(st.dir)) {
		fprintf(stderr, "eqstore: no directory %s/eq: no equalizer settings\n", state_dir ? state_dir : "(none)");
		return false;
	}
	st.have_dir = true;
	DIR *d = opendir(st.dir);
	if (!d) {
		fprintf(stderr, "eqstore: cannot read %s: %s\n", st.dir, strerror(errno));
		return true; /* the directory is there: settings can still be made */
	}
	eq_setting_t *all = NULL;
	size_t n = 0, cap = 0;
	struct dirent *e;
	while ((e = readdir(d))) {
		if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
		int id = file_id(e->d_name);
		if (!id) {
			printf("eqstore: skipped %s/%s (not a setting)\n", st.dir, e->d_name);
			continue;
		}
		if (id > st.max_id) st.max_id = id;
		eq_setting_t s;
		const char *why;
		if (!read_setting(id, &s, &why)) {
			printf("eqstore: skipped %s/%s (%s; left as it is)\n", st.dir, e->d_name, why);
			continue;
		}
		if (n == cap) {
			size_t nc = cap ? cap * 2 : 16;
			eq_setting_t *grown = realloc(all, nc * sizeof *all);
			if (!grown) break;
			all = grown;
			cap = nc;
		}
		all[n++] = s;
	}
	closedir(d);
	if (n) qsort(all, n, sizeof *all, by_id_desc);
	if (n > UI_EQ_MAX) {
		printf("eqstore: %zu settings: the newest %d kept\n", n, UI_EQ_MAX);
		n = UI_EQ_MAX;
	}
	if (n) memcpy(st.items, all, n * sizeof *all);
	st.n = n;
	free(all);
	fflush(stdout);
	return true;
}

size_t eqstore_count(void) {
	return st.n;
}

size_t eqstore_list(eq_setting_t *out, size_t cap) {
	size_t n = st.n < cap ? st.n : cap;
	if (n) memcpy(out, st.items, n * sizeof *out);
	return n;
}

const eq_setting_t *eqstore_get(int id) {
	int i = find(id);
	return i < 0 ? NULL : &st.items[i];
}

/* A new setting (the next id, at the front), written at once; -1 when full, no dir or not written. */
static int add(const char *name, eq_kind_t kind, const dsp_eq_settings_t *eq) {
	if (!st.have_dir || st.n >= UI_EQ_MAX || st.max_id >= ID_MAX) return -1;
	eq_setting_t s;
	memset(&s, 0, sizeof s);
	s.id = st.max_id + 1;
	unique_name(name, -1, s.name);
	s.kind = kind;
	s.eq = *eq;
	s.eq.enabled = true;
	if (!write_setting(&s)) return -1;
	st.max_id = s.id;
	memmove(&st.items[1], &st.items[0], st.n * sizeof st.items[0]);
	memmove(&st.dirty[1], &st.dirty[0], st.n * sizeof st.dirty[0]);
	st.items[0] = s;
	st.dirty[0] = false;
	st.n++;
	return s.id;
}

int eqstore_create(eq_kind_t kind) {
	const char *word = kind == EQ_GRAPHIC ? "Graphic" : "Parametric";
	char name[UI_EQ_NAME_MAX + 1];
	for (int k = 1;; k++) {
		snprintf(name, sizeof name, "%s %d", word, k);
		if (!taken(name, -1)) break;
	}
	dsp_eq_settings_t eq = dsp_eq_neutral();
	if (kind == EQ_GRAPHIC)
		for (int i = 0; i < DSP_EQ_BANDS; i++) eq.bands[i].enabled = true;
	return add(name, kind, &eq);
}

int eqstore_duplicate(int id) {
	int i = find(id);
	if (i < 0) return -1;
	eq_setting_t src = st.items[i];
	return add(src.name, src.kind, &src.eq); /* the name is taken (by src): "<name> 2", "<name> 3", ... */
}

/* The save's wait: started again by each edit, or cancelled. */
static void save_due(lv_timer_t *t) {
	(void)t;
	save_timer = NULL; /* a repeat_count of 1 deletes the timer after this */
	eqstore_flush();
}

static void arm(bool on) {
	if (hooks.arm) {
		hooks.arm(on);
		return;
	}
	if (!on) {
		if (save_timer) lv_timer_delete(save_timer);
		save_timer = NULL;
	} else if (save_timer) {
		lv_timer_reset(save_timer);
	} else {
		save_timer = lv_timer_create(save_due, EQSTORE_SAVE_MS, NULL);
		if (save_timer) lv_timer_set_repeat_count(save_timer, 1);
		else eqstore_flush();
	}
}

static void mark(int i) {
	st.dirty[i] = true;
	st.pending = true;
	arm(true);
}

static bool same_bands(const dsp_eq_settings_t *a, const dsp_eq_settings_t *b) {
	for (int i = 0; i < DSP_EQ_BANDS; i++) {
		const dsp_eq_band_t *x = &a->bands[i], *y = &b->bands[i];
		if (x->enabled != y->enabled || x->type != y->type || x->hz != y->hz || x->gain_tdb != y->gain_tdb ||
			x->q_x100 != y->q_x100)
			return false;
	}
	return true;
}

bool eqstore_set_eq(int id, const dsp_eq_settings_t *eq) {
	int i = find(id);
	if (i < 0) return false;
	dsp_settings_t v = dsp_settings_neutral();
	v.eq = *eq;
	if (!dsp_settings_valid(&v)) return false;
	eq_setting_t *s = &st.items[i];
	if (same_bands(&s->eq, eq)) return true; /* nothing to write */
	memcpy(s->eq.bands, eq->bands, sizeof s->eq.bands);
	s->eq.enabled = true;
	if (s->kind == EQ_GRAPHIC && !eqstore_is_graphic(&s->eq)) s->kind = EQ_PARAMETRIC; /* as it would read back */
	mark(i);
	return true;
}

bool eqstore_rename(int id, const char *name) {
	int i = find(id);
	if (i < 0 || !name) return false;
	char clean[UI_EQ_NAME_MAX + 1];
	clean_name(name, strlen(name), clean);
	if (!clean[0] || taken(clean, id)) return false;
	if (strcmp(st.items[i].name, clean) == 0) return true;
	memcpy(st.items[i].name, clean, sizeof clean);
	mark(i);
	return true;
}

bool eqstore_delete(int id) {
	int i = find(id);
	if (i < 0) return false;
	char path[1100];
	snprintf(path, sizeof path, "%s/%d.eq", st.dir, id);
	if (unlink(path) != 0 && errno != ENOENT) {
		fprintf(stderr, "eqstore: cannot delete %s: %s\n", path, strerror(errno));
		return false;
	}
	fs_sync_dir(st.dir);
	st.n--;
	memmove(&st.items[i], &st.items[i + 1], (st.n - (size_t)i) * sizeof st.items[0]);
	memmove(&st.dirty[i], &st.dirty[i + 1], (st.n - (size_t)i) * sizeof st.dirty[0]);
	return true;
}

bool eqstore_flush(void) {
	if (!st.pending) return true;
	arm(false);
	bool ok = true;
	for (size_t i = 0; i < st.n; i++) {
		if (!st.dirty[i]) continue;
		if (write_setting(&st.items[i])) st.dirty[i] = false;
		else ok = false;
	}
	st.pending = !ok; /* kept: the next edit or flush tries again */
	if (!ok) {
		if (hooks.save_failed) hooks.save_failed();
		else fprintf(stderr, "eqstore: a setting was not saved\n");
	}
	return ok;
}

#define SAY(text)                                \
	do {                                         \
		if (n > 0) snprintf(why, n, "%s", text); \
	} while (0)

int eqstore_import(const char *path, char *why, size_t n) {
	if (!st.have_dir) {
		SAY(tr("Couldn't save the equalizer"));
		return -1;
	}
	if (st.n >= UI_EQ_MAX) {
		SAY(tr("Equalizer list full"));
		return -1;
	}
	char *text = malloc(EQIMPORT_MAX_BYTES + 1);
	FILE *f = text ? fopen(path, "rb") : NULL;
	size_t got = f ? fread(text, 1, EQIMPORT_MAX_BYTES + 1, f) : 0;
	bool ok = f && !ferror(f);
	if (f) fclose(f);
	if (!ok) {
		free(text);
		SAY(tr("Can't read the file"));
		return -1;
	}
	dsp_eq_settings_t eq;
	ok = eqimport_parse(text, got, &eq, why, n);
	free(text);
	if (!ok) return -1;

	const char *base = strrchr(path, '/');
	base = base ? base + 1 : path;
	size_t bl = strlen(base);
	if (bl >= 4 && strcasecmp(base + bl - 4, ".txt") == 0) bl -= 4;
	char name[UI_EQ_NAME_MAX + 1];
	clean_name(base, bl, name);
	if (!name[0]) snprintf(name, sizeof name, "Imported");
	int id = add(name, EQ_PARAMETRIC, &eq);
	if (id < 0) {
		SAY(tr("Couldn't save the equalizer"));
		return -1;
	}
	printf("eqstore: imported %s as %d.eq (%s)\n", path, id, st.items[0].name);
	fflush(stdout);
	return id;
}
