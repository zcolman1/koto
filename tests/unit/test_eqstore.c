#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "src/app/eqstore.h"
#include "src/core/utf8.h"
#include "tests/unit/test.h"

/* --- the parser ---------------------------------------------------------- */

static bool parse(const char *text, dsp_eq_settings_t *eq, char *why) {
	why[0] = '\0';
	return eqimport_parse(text, strlen(text), eq, why, 128);
}

static bool band_is(const dsp_eq_band_t *b, bool on, dsp_eq_type_t type, int hz, int gain, int q) {
	return b->enabled == on && b->type == type && b->hz == hz && b->gain_tdb == gain && b->q_x100 == q;
}

/* Unused slots: off, the graphic centres, 0 dB, Q 1.41. */
static bool neutral_from(const dsp_eq_settings_t *eq, int first) {
	dsp_eq_settings_t n = dsp_eq_neutral();
	for (int i = first; i < DSP_EQ_BANDS; i++)
		if (!band_is(&eq->bands[i], false, DSP_EQ_PEAK, n.bands[i].hz, 0, 141)) return false;
	return true;
}

/* AutoEQ's ParametricEQ.txt as written (Review Focus 3): a BOM, CRLF, Preamp, ten PK/LSC/HSC filters. */
static void test_import_autoeq_verbatim(void) {
	const char *text = "\xEF\xBB\xBFPreamp: -6.2 dB\r\n"
					   "Filter 1: ON LSC Fc 105 Hz Gain 6.0 dB Q 0.70\r\n"
					   "Filter 2: ON PK Fc 105.4 Hz Gain 5.55 dB Q 0.704\r\n"
					   "Filter 3: ON PK Fc 213 Hz Gain -2.3 dB Q 0.95\r\n"
					   "Filter 4: ON PK Fc 1350 Hz Gain 1.9 dB Q 1.66\r\n"
					   "Filter 5: ON PK Fc 2851 Hz Gain -3.4 dB Q 2.49\r\n"
					   "Filter 6: ON PK Fc 3800 Hz Gain 4.1 dB Q 3.05\r\n"
					   "Filter 7: ON PK Fc 5960 Hz Gain -5.0 dB Q 4.20\r\n"
					   "Filter 8: ON PK Fc 7444 Hz Gain 2.0 dB Q 2.00\r\n"
					   "Filter 9: ON PK Fc 19863 Hz Gain -1.0 dB Q 0.50\r\n"
					   "Filter 10: ON HSC Fc 10000 Hz Gain -2.5 dB Q 0.70\r\n";
	dsp_eq_settings_t eq;
	char why[128];
	CHECK(parse(text, &eq, why));
	CHECK(band_is(&eq.bands[0], true, DSP_EQ_LOW_SHELF, 105, 60, 70));
	CHECK(band_is(&eq.bands[1], true, DSP_EQ_PEAK, 105, 56, 70)); /* 105.4 -> 105, 5.55 -> 5.6, 0.704 -> 0.70 */
	CHECK(band_is(&eq.bands[2], true, DSP_EQ_PEAK, 213, -23, 95));
	CHECK(band_is(&eq.bands[3], true, DSP_EQ_PEAK, 1350, 19, 166));
	CHECK(band_is(&eq.bands[4], true, DSP_EQ_PEAK, 2851, -34, 249));
	CHECK(band_is(&eq.bands[5], true, DSP_EQ_PEAK, 3800, 41, 305));
	CHECK(band_is(&eq.bands[6], true, DSP_EQ_PEAK, 5960, -50, 420));
	CHECK(band_is(&eq.bands[7], true, DSP_EQ_PEAK, 7444, 20, 200));
	CHECK(band_is(&eq.bands[8], true, DSP_EQ_PEAK, 19863, -10, 50));
	CHECK(band_is(&eq.bands[9], true, DSP_EQ_HIGH_SHELF, 10000, -25, 70));
	CHECK(!eq.enabled); /* the master is the caller's */
}

static void test_import_off(void) {
	dsp_eq_settings_t eq;
	char why[128];
	CHECK(parse("Filter 1: OFF PK Fc 500 Hz Gain -4.5 dB Q 2.00\n", &eq, why));
	CHECK(band_is(&eq.bands[0], false, DSP_EQ_PEAK, 500, -45, 200));
	CHECK(neutral_from(&eq, 1));
}

static void test_import_types(void) {
	dsp_eq_settings_t eq;
	char why[128];
	CHECK(parse("Filter 1: ON PEQ Fc 1000 Hz Gain 3 dB Q 1\n"
				"Filter 2: ON LS Fc 80 Hz Gain 4 dB Q 0.71\n"
				"Filter 3: ON HS Fc 8000 Hz Gain -2 dB Q 0.71\n",
				&eq, why));
	CHECK(band_is(&eq.bands[0], true, DSP_EQ_PEAK, 1000, 30, 100));
	CHECK(band_is(&eq.bands[1], true, DSP_EQ_LOW_SHELF, 80, 40, 71));
	CHECK(band_is(&eq.bands[2], true, DSP_EQ_HIGH_SHELF, 8000, -20, 71));
	CHECK(neutral_from(&eq, 3));
}

static void test_import_case(void) {
	dsp_eq_settings_t eq;
	char why[128];
	CHECK(parse("preamp: -3 db\nfilter 1: on pk fc 250 hz gain 1.5 db q 1.41\nFILTER 2: ON HSC FC 9000 HZ GAIN 2 DB Q 0.7\n",
				&eq, why));
	CHECK(band_is(&eq.bands[0], true, DSP_EQ_PEAK, 250, 15, 141));
	CHECK(band_is(&eq.bands[1], true, DSP_EQ_HIGH_SHELF, 9000, 20, 70));
}

static void test_import_unnumbered(void) {
	dsp_eq_settings_t eq;
	char why[128];
	CHECK(parse("Filter: ON PK Fc 60 Hz Gain 2 dB Q 0.5\nFilter: ON PK Fc 120 Hz Gain -2 dB Q 0.5\n", &eq, why));
	CHECK(band_is(&eq.bands[0], true, DSP_EQ_PEAK, 60, 20, 50));
	CHECK(band_is(&eq.bands[1], true, DSP_EQ_PEAK, 120, -20, 50));
	CHECK(neutral_from(&eq, 2));
}

static void test_import_skipped_lines(void) {
	dsp_eq_settings_t eq;
	char why[128];
	CHECK(parse("# made by hand\n\nChannel: L R\nDevice: something\n  Filter 1: ON PK Fc 440 Hz Gain 1 dB Q 3\n"
				"# Filter 2: ON LP Fc 100 Hz\n",
				&eq, why));
	CHECK(band_is(&eq.bands[0], true, DSP_EQ_PEAK, 440, 10, 300));
	CHECK(neutral_from(&eq, 1));
}

/* Each refusal with its exact reason; eq is left as it was. */
static void test_import_refusals(void) {
	static const struct {
		const char *text, *why;
	} cases[] = {
		{"Filter 1: ON PK Fc 100 Hz Gain 1 dB Q 1\nFilter 2: ON LS 12dB Fc 100 Hz Gain 3 dB\n",
		 "Filter 2: no Q"},
		{"Filter 1: ON PK Fc 100 Hz Gain 1 dB Q 1\nFilter 2: ON LSC Fc 100 Hz Gain 3 dB\n", "Filter 2: no Q"},
		{"Filter 1: ON LP Fc 100 Hz\n", "Filter 1: LP not supported"},
		{"Filter 1: ON hpq Fc 100 Hz Q 0.7\n", "Filter 1: HPQ not supported"},
		{"Filter 1: ON PK Fc 100 Hz Gain 1 dB Q 1\nFilter 2: ON PK Fc 200 Hz Gain 1 dB Q 1\n"
		 "Filter 3: ON PK Fc 300 Hz Gain 14 dB Q 1\n",
		 "Filter 3: bad gain"},
		{"Filter 3: ON PK Fc 300 Hz Gain -12.05 dB Q 1\n", "Filter 3: bad gain"},
		{"Filter 3: ON PK Fc 300 Hz Gain 1 dB Q 12\n", "Filter 3: bad Q"},
		{"Filter 3: ON PK Fc 300 Hz Gain 1 dB Q 0.094\n", "Filter 3: bad Q"},
		{"Filter 3: ON PK Fc 25000 Hz Gain 1 dB Q 1\n", "Filter 3: bad frequency"},
		{"Filter 3: ON PK Fc 19.4 Hz Gain 1 dB Q 1\n", "Filter 3: bad frequency"},
		{"Filter 3: ON PK Fc 300 Hz Q 1\n", "Filter 3: incomplete"},
		{"Filter 3: ON PK Fc 300 Hz Gain 2 dB BW Oct 1\n", "Filter 3: incomplete"},
		{"Preamp: -1 dB\n# nothing\n", "No filters found"},
		{"", "No filters found"},
	};
	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
		dsp_eq_settings_t eq = dsp_eq_neutral();
		eq.bands[0].gain_tdb = 77;
		char why[128];
		bool ok = parse(cases[i].text, &eq, why);
		CHECK(!ok);
		if (strcmp(why, cases[i].why) != 0) fprintf(stderr, "case %zu: \"%s\"\n", i, why);
		CHECK(strcmp(why, cases[i].why) == 0);
		CHECK(eq.bands[0].gain_tdb == 77);
	}
	/* Rounded into range is in range: 19.5 Hz is 20 Hz, 12.04 dB is 12.0 dB, 0.095 is 0.10. */
	dsp_eq_settings_t eq;
	char why[128];
	CHECK(parse("Filter 1: ON PK Fc 19.5 Hz Gain 12.04 dB Q 0.095\n", &eq, why));
	CHECK(band_is(&eq.bands[0], true, DSP_EQ_PEAK, 20, 120, 10));
}

static void test_import_counts(void) {
	char text[2048] = "";
	for (int i = 1; i <= 11; i++) {
		char line[80];
		snprintf(line, sizeof line, "Filter %d: ON PK Fc %d Hz Gain 1 dB Q 1\n", i, 100 * i);
		strcat(text, line);
	}
	dsp_eq_settings_t eq;
	char why[128];
	CHECK(!parse(text, &eq, why) && strcmp(why, "Too many filters") == 0);
	*strstr(text, "Filter 11") = '\0';
	CHECK(parse(text, &eq, why) && band_is(&eq.bands[9], true, DSP_EQ_PEAK, 1000, 10, 100));

	size_t big = EQIMPORT_MAX_BYTES + 1;
	char *t = malloc(big);
	CHECK(t != NULL);
	if (!t) return;
	memset(t, '#', big);
	memcpy(t, "Filter 1: ON PK Fc 100 Hz Gain 1 dB Q 1\n", 40);
	why[0] = '\0';
	CHECK(!eqimport_parse(t, big, &eq, why, sizeof why) && strcmp(why, "Can't read the file") == 0);
	t[big - 2] = '\n'; /* exactly 64 KB is read */
	CHECK(eqimport_parse(t, big - 1, &eq, why, sizeof why));
	free(t);
}

/* --- the store ----------------------------------------------------------- */

static int arms, cancels, failures;

static void fake_arm(bool on) {
	if (on) arms++;
	else cancels++;
}

static void fake_failed(void) {
	failures++;
}

static void make_dir(char *dir) {
	strcpy(dir, "/tmp/r1eqXXXXXX");
	CHECK(mkdtemp(dir) != NULL);
}

static void remove_dir(const char *dir) {
	char cmd[600];
	snprintf(cmd, sizeof cmd, "chmod -R u+w '%s'; rm -rf '%s'", dir, dir);
	CHECK(system(cmd) == 0);
}

static void put_file(const char *dir, const char *name, const char *text) {
	char path[256];
	snprintf(path, sizeof path, "%s/eq/%s", dir, name);
	FILE *f = fopen(path, "w");
	CHECK(f != NULL);
	if (!f) return;
	fputs(text, f);
	fclose(f);
}

static bool file_exists(const char *dir, const char *name) {
	char path[256];
	struct stat st;
	snprintf(path, sizeof path, "%s/eq/%s", dir, name);
	return stat(path, &st) == 0;
}

static ino_t file_ino(const char *dir, int id) {
	char path[256];
	struct stat st;
	snprintf(path, sizeof path, "%s/eq/%d.eq", dir, id);
	return stat(path, &st) == 0 ? st.st_ino : 0;
}

/* The file's text (empty if none). */
static void file_text(const char *dir, int id, char *buf, size_t n) {
	char path[256];
	snprintf(path, sizeof path, "%s/eq/%d.eq", dir, id);
	buf[0] = '\0';
	FILE *f = fopen(path, "r");
	if (!f) return;
	size_t got = fread(buf, 1, n - 1, f);
	buf[got] = '\0';
	fclose(f);
}

static bool bands_same(const dsp_eq_settings_t *a, const dsp_eq_settings_t *b) {
	for (int i = 0; i < DSP_EQ_BANDS; i++) {
		const dsp_eq_band_t *x = &a->bands[i], *y = &b->bands[i];
		if (x->enabled != y->enabled || x->type != y->type || x->hz != y->hz || x->gain_tdb != y->gain_tdb ||
			x->q_x100 != y->q_x100)
			return false;
	}
	return true;
}

static void test_eqstore_roundtrip(void) {
	char dir[64];
	make_dir(dir);
	CHECK(eqstore_init(dir));
	CHECK(eqstore_count() == 0);
	int g = eqstore_create(EQ_GRAPHIC), p = eqstore_create(EQ_PARAMETRIC);
	CHECK(g == 1 && p == 2);
	const eq_setting_t *s = eqstore_get(g);
	CHECK(s && strcmp(s->name, "Graphic 1") == 0 && s->kind == EQ_GRAPHIC && eqstore_is_graphic(&s->eq));
	s = eqstore_get(p);
	CHECK(s && strcmp(s->name, "Parametric 1") == 0 && s->kind == EQ_PARAMETRIC);
	dsp_eq_settings_t neutral = dsp_eq_neutral();
	CHECK(s && bands_same(&s->eq, &neutral)); /* all off, the centres, 0 dB, Q 1.41 */
	CHECK(!eqstore_get(3));

	dsp_eq_settings_t ge = eqstore_get(g)->eq, pe = eqstore_get(p)->eq;
	ge.bands[0].gain_tdb = 60;
	ge.bands[9].gain_tdb = -35;
	pe.bands[2] = (dsp_eq_band_t){true, DSP_EQ_LOW_SHELF, 105, 56, 70};
	pe.bands[7] = (dsp_eq_band_t){false, DSP_EQ_HIGH_SHELF, 12345, -120, 1000};
	CHECK(eqstore_set_eq(g, &ge) && eqstore_set_eq(p, &pe));
	CHECK(!eqstore_set_eq(9, &pe));
	CHECK(eqstore_flush());
	char text[512];
	file_text(dir, g, text, sizeof text);
	CHECK(strncmp(text, "name=Graphic 1\nkind=graphic\npeq=1:peak:31:6.0:1.41;", 51) == 0);
	file_text(dir, p, text, sizeof text);
	CHECK(strncmp(text, "name=Parametric 1\nkind=parametric\npeq=0:peak:31:0.0:1.41;", 57) == 0);

	CHECK(eqstore_init(dir)); /* a new process */
	eq_setting_t list[UI_EQ_MAX];
	CHECK(eqstore_count() == 2 && eqstore_list(list, UI_EQ_MAX) == 2);
	CHECK(list[0].id == p && list[1].id == g); /* newest first */
	CHECK(strcmp(list[0].name, "Parametric 1") == 0 && list[0].kind == EQ_PARAMETRIC && bands_same(&list[0].eq, &pe));
	CHECK(strcmp(list[1].name, "Graphic 1") == 0 && list[1].kind == EQ_GRAPHIC && bands_same(&list[1].eq, &ge));
	CHECK(eqstore_list(list, 1) == 1 && list[0].id == p);

	int d = eqstore_duplicate(g);
	CHECK(d == 3 && strcmp(eqstore_get(d)->name, "Graphic 1 2") == 0 && eqstore_get(d)->kind == EQ_GRAPHIC);
	CHECK(bands_same(&eqstore_get(d)->eq, &ge) && file_exists(dir, "3.eq"));
	CHECK(eqstore_delete(g) && !file_exists(dir, "1.eq") && !eqstore_get(g) && eqstore_count() == 2);
	CHECK(!eqstore_delete(g));
	CHECK(eqstore_create(EQ_GRAPHIC) == 4 && strcmp(eqstore_get(4)->name, "Graphic 1") == 0); /* the lowest free */
	remove_dir(dir);
}

static void test_eqstore_names(void) {
	char dir[64];
	make_dir(dir);
	CHECK(eqstore_init(dir));
	int a = eqstore_create(EQ_GRAPHIC), b = eqstore_create(EQ_GRAPHIC);
	CHECK(strcmp(eqstore_get(b)->name, "Graphic 2") == 0);
	CHECK(!eqstore_rename(a, "Graphic 2")); /* taken */
	CHECK(!eqstore_rename(a, "") && !eqstore_rename(a, "   "));
	CHECK(!eqstore_rename(99, "Free"));
	CHECK(strcmp(eqstore_get(a)->name, "Graphic 1") == 0);
	CHECK(eqstore_rename(a, "Graphic 1")); /* its own name */
	CHECK(eqstore_rename(a, "  Desk\nbass ") && strcmp(eqstore_get(a)->name, "Desk bass") == 0);

	char euro[64] = "";
	for (int i = 0; i < 20; i++) strcat(euro, "\xE2\x82\xAC"); /* 60 bytes */
	CHECK(eqstore_rename(b, euro));
	const char *n = eqstore_get(b)->name;
	CHECK(strlen(n) == 39 && utf8_valid((const uint8_t *)n, strlen(n)) && strncmp(n, euro, 39) == 0);
	CHECK(eqstore_flush());
	CHECK(eqstore_init(dir));
	CHECK(strcmp(eqstore_get(a)->name, "Desk bass") == 0 && strlen(eqstore_get(b)->name) == 39);

	/* Imports named after the file, deduped with " 2", " 3", room made for the suffix. */
	char path[256];
	snprintf(path, sizeof path, "%s/Desk bass.TXT", dir);
	FILE *f = fopen(path, "w");
	CHECK(f != NULL);
	if (f) {
		fputs("Filter 1: ON PK Fc 100 Hz Gain 1 dB Q 1\n", f);
		fclose(f);
	}
	char why[128];
	int i1 = eqstore_import(path, why, sizeof why);
	CHECK(i1 > 0 && strcmp(eqstore_get(i1)->name, "Desk bass 2") == 0 && eqstore_get(i1)->kind == EQ_PARAMETRIC);
	int i2 = eqstore_import(path, why, sizeof why);
	CHECK(i2 > i1 && strcmp(eqstore_get(i2)->name, "Desk bass 3") == 0);
	int dup = eqstore_duplicate(a);
	CHECK(dup > i2 && strcmp(eqstore_get(dup)->name, "Desk bass 4") == 0);
	int dup2 = eqstore_duplicate(b); /* 39 bytes + " 2" > 40: the base is cut at a boundary */
	n = eqstore_get(dup2)->name;
	CHECK(strlen(n) == 38 && strncmp(n, euro, 36) == 0 && strcmp(n + 36, " 2") == 0);
	remove_dir(dir);
}

static void test_eqstore_limit(void) {
	char dir[64];
	make_dir(dir);
	CHECK(eqstore_init(dir));
	for (int i = 0; i < UI_EQ_MAX; i++) CHECK(eqstore_create(i % 2 ? EQ_GRAPHIC : EQ_PARAMETRIC) == i + 1);
	CHECK(eqstore_count() == UI_EQ_MAX);
	CHECK(eqstore_create(EQ_GRAPHIC) == -1 && eqstore_duplicate(1) == -1);
	char path[256], why[128];
	snprintf(path, sizeof path, "%s/a.txt", dir);
	FILE *f = fopen(path, "w");
	if (f) {
		fputs("Filter 1: ON PK Fc 100 Hz Gain 1 dB Q 1\n", f);
		fclose(f);
	}
	CHECK(eqstore_import(path, why, sizeof why) == -1 && strcmp(why, "Equalizer list full") == 0);
	CHECK(eqstore_count() == UI_EQ_MAX);
	CHECK(eqstore_delete(7));
	CHECK(eqstore_import(path, why, sizeof why) == UI_EQ_MAX + 1);
	remove_dir(dir);

	/* No directory: nothing listed, and nothing can be added. */
	CHECK(!eqstore_init("/proc/r1-no-such-dir"));
	CHECK(eqstore_count() == 0 && eqstore_create(EQ_GRAPHIC) == -1);
	CHECK(eqstore_import("/etc/hostname", why, sizeof why) == -1 && strcmp(why, "Couldn't save the equalizer") == 0);
}

/* Start-up with damage (Review Focus 4): each bad file skipped and left on disk; ids never collide with them. */
static void test_eqstore_damaged(void) {
	char dir[64];
	make_dir(dir);
	CHECK(eqstore_init(dir));
	CHECK(eqstore_create(EQ_GRAPHIC) == 1);
	CHECK(eqstore_flush());
	char good[512];
	file_text(dir, 1, good, sizeof good);
	char truncated[512];
	snprintf(truncated, sizeof truncated, "%.*s", (int)(strlen(good) - 6), good);
	put_file(dir, "2.eq", truncated);
	put_file(dir, "3.eq", "name=Odd\nkind=weird\npeq=1:peak:31:0.0:1.41\n");
	put_file(dir, "4.eq", "name=\nkind=graphic\npeq=1:peak:31:0.0:1.41\n");
	put_file(dir, "5.eq", "");
	put_file(dir, "6.eq", "name=Short\nkind=parametric\npeq=1:peak:31:0.0:1.41\n"); /* one filter, not ten */
	put_file(dir, "tmp", "junk");
	put_file(dir, "9.eq.tmp", good);
	put_file(dir, "07.eq", good);
	put_file(dir, "x.eq", good);
	CHECK(eqstore_init(dir));
	eq_setting_t list[UI_EQ_MAX];
	CHECK(eqstore_list(list, UI_EQ_MAX) == 1 && list[0].id == 1 && strcmp(list[0].name, "Graphic 1") == 0);
	CHECK(!eqstore_get(2) && !eqstore_get(3) && !eqstore_get(7) && !eqstore_get(9));
	CHECK(file_exists(dir, "2.eq") && file_exists(dir, "3.eq") && file_exists(dir, "tmp") && file_exists(dir, "9.eq.tmp"));
	CHECK(eqstore_create(EQ_PARAMETRIC) == 7); /* past 6.eq, the highest present */
	remove_dir(dir);
}

/* A kind=graphic file whose filters are not the graphic layout reads as parametric. */
static void test_eqstore_kind_check(void) {
	char dir[64];
	make_dir(dir);
	CHECK(eqstore_init(dir));
	int g = eqstore_create(EQ_GRAPHIC);
	CHECK(eqstore_flush());
	char text[512];
	file_text(dir, g, text, sizeof text);
	char *c = strstr(text, ":62:");
	CHECK(c != NULL);
	if (!c) return;
	char moved[512];
	snprintf(moved, sizeof moved, "%.*s:63:%s", (int)(c - text), text, c + 4);
	put_file(dir, "2.eq", moved);
	char odd[512];
	c = strstr(text, ":62:0.0");
	snprintf(odd, sizeof odd, "%.*s:62:0.3%s", (int)(c - text), text, c + 7); /* not a multiple of 0.5 dB */
	put_file(dir, "3.eq", odd);
	CHECK(eqstore_init(dir));
	CHECK(eqstore_count() == 3);
	CHECK(eqstore_get(1)->kind == EQ_GRAPHIC);
	CHECK(eqstore_get(2)->kind == EQ_PARAMETRIC && eqstore_get(2)->eq.bands[1].hz == 63);
	CHECK(eqstore_get(3)->kind == EQ_PARAMETRIC && eqstore_get(3)->eq.bands[1].gain_tdb == 3);

	dsp_eq_settings_t e = eqstore_get(1)->eq;
	CHECK(eqstore_is_graphic(&e));
	e.bands[4].gain_tdb = -120;
	CHECK(eqstore_is_graphic(&e));
	e.bands[4].q_x100 = 140;
	CHECK(!eqstore_is_graphic(&e));
	e.bands[4].q_x100 = 141;
	e.bands[4].enabled = false;
	CHECK(!eqstore_is_graphic(&e));
	e.bands[4].enabled = true;
	e.bands[4].type = DSP_EQ_LOW_SHELF;
	CHECK(!eqstore_is_graphic(&e));
	remove_dir(dir);
}

/* A held - / + (Review Focus 1): twenty edits arm the wait each time and write nothing; the flush writes once. A
 * failed write calls save_failed, and the edit holds. */
static void test_eqstore_debounce(void) {
	char dir[64];
	make_dir(dir);
	CHECK(eqstore_init(dir));
	int id = eqstore_create(EQ_GRAPHIC);
	ino_t created = file_ino(dir, id);
	CHECK(created != 0);
	arms = cancels = failures = 0;
	dsp_eq_settings_t e = eqstore_get(id)->eq;
	for (int i = 1; i <= 20; i++) {
		e.bands[3].gain_tdb = (int16_t)(i * 5);
		CHECK(eqstore_set_eq(id, &e));
		CHECK(eqstore_get(id)->eq.bands[3].gain_tdb == i * 5); /* held at once */
	}
	CHECK(arms == 20 && cancels == 0);
	CHECK(file_ino(dir, id) == created);
	char text[512];
	file_text(dir, id, text, sizeof text);
	CHECK(strstr(text, ":250:0.0:") != NULL);
	CHECK(eqstore_set_eq(id, &e) && arms == 20); /* no change: nothing to write */
	CHECK(eqstore_flush());
	ino_t written = file_ino(dir, id);
	CHECK(cancels == 1 && written != created);
	file_text(dir, id, text, sizeof text);
	CHECK(strstr(text, ":250:10.0:") != NULL);
	CHECK(eqstore_flush() && file_ino(dir, id) == written && cancels == 1); /* nothing pending */
	CHECK(failures == 0);

	char eqdir[128];
	snprintf(eqdir, sizeof eqdir, "%s/eq", dir);
	CHECK(chmod(eqdir, 0500) == 0);
	e.bands[3].gain_tdb = -5;
	CHECK(eqstore_set_eq(id, &e));
	if (access(eqdir, W_OK) != 0) { /* not as root */
		CHECK(!eqstore_flush() && failures == 1);
		CHECK(eqstore_get(id)->eq.bands[3].gain_tdb == -5);
		CHECK(chmod(eqdir, 0700) == 0);
		CHECK(eqstore_flush() && failures == 1); /* still pending, written now */
		file_text(dir, id, text, sizeof text);
		CHECK(strstr(text, ":250:-0.5:") != NULL);
	}
	remove_dir(dir);
}

void run_eqstore_tests(void) {
	RUN(test_import_autoeq_verbatim);
	RUN(test_import_off);
	RUN(test_import_types);
	RUN(test_import_case);
	RUN(test_import_unnumbered);
	RUN(test_import_skipped_lines);
	RUN(test_import_refusals);
	RUN(test_import_counts);
	eqstore_set_hooks(&(eqstore_hooks_t){.arm = fake_arm, .save_failed = fake_failed});
	RUN(test_eqstore_roundtrip);
	RUN(test_eqstore_names);
	RUN(test_eqstore_limit);
	RUN(test_eqstore_damaged);
	RUN(test_eqstore_kind_check);
	RUN(test_eqstore_debounce);
	eqstore_set_hooks(NULL);
}
