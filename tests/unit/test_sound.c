#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "src/app/eqstore.h"
#include "src/app/sound.h"
#include "src/core/prefs.h"
#include "tests/unit/test.h"

static void make_dir(char *dir) {
	strcpy(dir, "/tmp/r1soundXXXXXX");
	CHECK(mkdtemp(dir) != NULL);
}

static void remove_dir(const char *dir) {
	char cmd[600];
	snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir);
	CHECK(system(cmd) == 0);
}

/* The seams: what is sent to the engine, and the save's wait (armed or cancelled). */
static dsp_settings_t sent;
static int sends, arms, cancels;

static bool fake_send(const dsp_settings_t *s) {
	sent = *s;
	sends++;
	return true;
}

static void fake_arm(bool on) {
	if (on) arms++;
	else cancels++;
}

/* Whether <dir>/settings.ini has this line (no file: no line). */
static bool saved_line(const char *dir, const char *line) {
	char path[128], buf[256];
	snprintf(path, sizeof path, "%s/settings.ini", dir);
	FILE *f = fopen(path, "r");
	bool found = false;
	while (f && !found && fgets(buf, sizeof buf, f)) {
		buf[strcspn(buf, "\n")] = '\0';
		found = strcmp(buf, line) == 0;
	}
	if (f) fclose(f);
	return found;
}

static void test_sound_defaults(void) {
	char dir[64];
	make_dir(dir);
	CHECK(prefs_load(dir));
	ui_sound_t s;
	sound_get(&s);
	CHECK(s.replaygain == 0 && s.preamp_tdb == 0 && s.balance_db == 0 && s.dac_filter == 0);
	CHECK(!s.high_gain && s.max_volume == 100 && !s.require_output);
	CHECK(sound_max_volume() == 100);
	CHECK(!sound_require_output());
	remove_dir(dir);
}

static void test_sound_bad_values(void) {
	char dir[64];
	make_dir(dir);
	CHECK(prefs_load(dir));
	prefs_set("audio.replaygain", "loud");
	prefs_set("audio.preamp_tdb", "121");
	prefs_set("audio.balance_db", "-21");
	prefs_set("audio.dac_filter", "5");
	prefs_set("audio.high_gain", "yes");
	prefs_set("audio.require_output", "yes");
	prefs_set("volume.max", "0");
	ui_sound_t s;
	sound_get(&s);
	CHECK(s.replaygain == 0 && s.preamp_tdb == 0 && s.balance_db == 0 && s.dac_filter == 0);
	CHECK(!s.high_gain && s.max_volume == 100 && !s.require_output);
	prefs_set("audio.preamp_tdb", "3x");
	prefs_set("volume.max", "101");
	sound_get(&s);
	CHECK(s.preamp_tdb == 0 && s.max_volume == 100);
	prefs_set("audio.preamp_tdb", "-120");
	prefs_set("volume.max", "1");
	sound_get(&s);
	CHECK(s.preamp_tdb == -120 && s.max_volume == 1 && sound_max_volume() == 1);
	prefs_set("audio.preamp_tdb", ""); /* none: the half dB of before, in tenths */
	prefs_set("audio.preamp_hdb", "-7");
	sound_get(&s);
	CHECK(s.preamp_tdb == -35);
	prefs_set("audio.preamp_hdb", "25");
	sound_get(&s);
	CHECK(s.preamp_tdb == 0);
	remove_dir(dir);
}

static void test_sound_round_trip(void) {
	char dir[64];
	make_dir(dir);
	CHECK(prefs_load(dir));
	ui_sound_t in = {.replaygain = 2, .preamp_tdb = -31, .balance_db = 20, .dac_filter = 4, .high_gain = true, .max_volume = 60};
	sound_set(&in);
	sound_flush();
	CHECK(prefs_load(dir)); /* a new process, as far as the module can tell */
	ui_sound_t out;
	sound_get(&out);
	CHECK(out.replaygain == 2 && out.preamp_tdb == -31 && out.balance_db == 20 && out.dac_filter == 4);
	CHECK(out.high_gain && out.max_volume == 60);
	CHECK(strcmp(prefs_get("audio.replaygain", ""), "album") == 0);
	in.replaygain = 7; /* out of range: the default */
	in.balance_db = -99;
	in.max_volume = 500;
	sound_set(&in);
	sound_get(&out);
	CHECK(out.replaygain == 0 && out.balance_db == 0 && out.max_volume == 100 && out.preamp_tdb == -31);
	sound_flush();
	remove_dir(dir);
}

/* Crossfade: default Off; 0..12 s, anything else Off; saved as audio.crossfade; sound_crossfade_ms is seconds x 1000. */
static void test_crossfade_pref(void) {
	char dir[64];
	make_dir(dir);
	CHECK(prefs_load(dir));
	ui_sound_t s;
	sound_get(&s);
	CHECK(s.crossfade_s == 0 && sound_crossfade_ms() == 0);
	const char *bad[] = {"13", "-1", "x", "6s", ""};
	for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
		prefs_set("audio.crossfade", bad[i]);
		sound_get(&s);
		CHECK(s.crossfade_s == 0 && sound_crossfade_ms() == 0);
	}
	prefs_set("audio.crossfade", "12");
	sound_get(&s);
	CHECK(s.crossfade_s == 12 && sound_crossfade_ms() == 12000);
	prefs_set("audio.crossfade", "0");
	sound_get(&s);
	s.crossfade_s = 6;
	sound_set(&s);
	sound_get(&s);
	CHECK(s.crossfade_s == 6 && sound_crossfade_ms() == 6000);
	sound_flush();
	CHECK(saved_line(dir, "audio.crossfade=6"));
	CHECK(prefs_load(dir));
	sound_get(&s);
	CHECK(s.crossfade_s == 6);
	s.crossfade_s = 13; /* out of range: Off */
	sound_set(&s);
	sound_get(&s);
	CHECK(s.crossfade_s == 0 && sound_crossfade_ms() == 0);
	sound_flush();
	remove_dir(dir);
}

/* Each Processing pref to the settings sent, at the speed last sent (a
 * book's); the EQ neutral (6b-iii); an Output change sends nothing. */
static void test_sound_dsp_from_prefs(void) {
	char dir[64];
	make_dir(dir);
	CHECK(prefs_load(dir));
	prefs_set("audio.replaygain", "track");
	prefs_set("audio.preamp_tdb", "-25");
	prefs_set("audio.balance_db", "-3");
	sends = 0;
	sound_send_dsp(100);
	CHECK(sends == 1 && sent.rg == RG_TRACK && sent.preamp_tdb == -25 && sent.balance_db == -3);
	CHECK(sent.speed_x100 == 100 && !sent.eq.enabled && !sent.eq_headroom); /* the preamp alone cuts */
	sound_send_dsp(150);
	CHECK(sends == 2 && sent.speed_x100 == 150 && sent.rg == RG_TRACK);
	ui_sound_t s;
	sound_get(&s);
	s.replaygain = RG_ALBUM;
	sound_set(&s);
	CHECK(sends == 3 && sent.rg == RG_ALBUM && sent.speed_x100 == 150 && sent.preamp_tdb == -25);
	s.preamp_tdb = 120;
	sound_set(&s);
	CHECK(sends == 4 && sent.preamp_tdb == 120);
	s.balance_db = 20;
	sound_set(&s);
	CHECK(sends == 5 && sent.balance_db == 20 && sent.rg == RG_ALBUM);
	s.dac_filter = 3;
	s.high_gain = true;
	s.max_volume = 40;
	sound_set(&s);
	CHECK(sends == 5); /* the Output group is not the engine's */
	s.preamp_tdb = 121; /* out of range: the default */
	sound_set(&s);
	CHECK(sends == 6 && sent.preamp_tdb == 0);
	sound_flush();
	sound_send_dsp(100);
	remove_dir(dir);
}

/* R1_DSP set: the engine keeps its settings (a book's speed on them), while
 * the prefs still show and save. */
static void test_sound_r1dsp_overrides(void) {
	char dir[64];
	make_dir(dir);
	CHECK(prefs_load(dir));
	setenv("R1_DSP", "rg=album preamp=-2.5 balance=4", 1);
	sends = 0;
	sound_send_dsp(100);
	CHECK(sends == 1 && sent.rg == RG_ALBUM && sent.preamp_tdb == -25 && sent.balance_db == 4);
	ui_sound_t s;
	sound_get(&s);
	CHECK(s.dsp_override && s.replaygain == RG_OFF && s.balance_db == 0);
	s.replaygain = RG_TRACK;
	s.balance_db = -10;
	sound_set(&s);
	CHECK(sends == 1); /* nothing new for the engine */
	sound_get(&s);
	CHECK(s.replaygain == RG_TRACK && s.balance_db == -10 && s.dsp_override);
	sound_flush();
	CHECK(saved_line(dir, "audio.replaygain=track") && saved_line(dir, "audio.balance_db=-10"));
	sound_send_dsp(120);
	CHECK(sends == 2 && sent.rg == RG_ALBUM && sent.balance_db == 4 && sent.speed_x100 == 120);
	unsetenv("R1_DSP");
	sound_send_dsp(100);
	CHECK(sends == 3 && sent.rg == RG_TRACK && sent.balance_db == -10 && sent.preamp_tdb == 0);
	remove_dir(dir);
}

/* Two changes within the wait: one wait (reset), nothing on disk until it
 * ends; sound_flush writes the last one now; with nothing pending it writes
 * nothing (Review Focus 3). */
static void test_sound_flush(void) {
	char dir[64];
	make_dir(dir);
	CHECK(prefs_load(dir));
	arms = cancels = 0;
	ui_sound_t s;
	sound_get(&s);
	s.max_volume = 60;
	sound_set(&s);
	s.max_volume = 59;
	s.dac_filter = 2;
	sound_set(&s);
	CHECK(arms == 2 && cancels == 0);
	CHECK(!saved_line(dir, "volume.max=60") && !saved_line(dir, "volume.max=59"));
	sound_get(&s);
	CHECK(s.max_volume == 59 && s.dac_filter == 2 && sound_max_volume() == 59); /* in force at once */
	sound_set(&s);
	CHECK(arms == 2); /* no change: no write to wait for */
	sound_flush();
	CHECK(cancels == 1);
	CHECK(saved_line(dir, "volume.max=59") && !saved_line(dir, "volume.max=60") && saved_line(dir, "audio.dac_filter=2"));
	char path[128];
	snprintf(path, sizeof path, "%s/settings.ini", dir);
	struct stat before, after;
	CHECK(stat(path, &before) == 0);
	sound_flush();
	CHECK(stat(path, &after) == 0 && after.st_ino == before.st_ino && cancels == 1);
	CHECK(prefs_load(dir)); /* a new process */
	sound_get(&s);
	CHECK(s.max_volume == 59 && s.dac_filter == 2);
	remove_dir(dir);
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

static void no_arm(bool on) {
	(void)on;
}

/* The EQ in the settings sent: the active setting's bands with the master on while eq.on, else the master off;
 * an edit to the active setting is sent at once, to another only saved; an eq.active naming no setting is none;
 * R1_DSP's settings stay in force. */
static void test_sound_eq_send(void) {
	char dir[64];
	make_dir(dir);
	CHECK(prefs_load(dir));
	CHECK(eqstore_init(dir));
	int g = eqstore_create(EQ_GRAPHIC), p = eqstore_create(EQ_PARAMETRIC);
	sends = 0;
	sound_send_dsp(100);
	CHECK(sends == 1 && !sent.eq.enabled);
	ui_eq_state_t st;
	sound_eq_state(&st);
	CHECK(!st.on && st.active == -1 && st.name[0] == '\0');

	sound_eq_set(true, g);
	CHECK(sends == 2 && sent.eq.enabled && same_bands(&sent.eq, &eqstore_get(g)->eq));
	CHECK(strcmp(prefs_get("eq.on", ""), "1") == 0 && atoi(prefs_get("eq.active", "")) == g);
	sound_eq_state(&st);
	CHECK(st.on && st.active == g && strcmp(st.name, "Graphic 1") == 0);

	dsp_eq_settings_t e = eqstore_get(g)->eq;
	e.bands[5].gain_tdb = 35;
	sound_eq_edit(g, &e);
	CHECK(sends == 3 && sent.eq.enabled && sent.eq.bands[5].gain_tdb == 35 && sent.eq.bands[5].hz == 1000);
	dsp_eq_settings_t pe = eqstore_get(p)->eq;
	pe.bands[0] = (dsp_eq_band_t){true, DSP_EQ_LOW_SHELF, 105, 60, 70};
	sound_eq_edit(p, &pe);
	CHECK(sends == 3 && eqstore_get(p)->eq.bands[0].gain_tdb == 60); /* not the active one: saved only */

	sound_send_dsp(150);
	CHECK(sends == 4 && sent.speed_x100 == 150 && sent.eq.enabled);
	sound_eq_set(false, -1);
	CHECK(sends == 5 && !sent.eq.enabled && sent.speed_x100 == 150);
	CHECK(strcmp(prefs_get("eq.on", ""), "0") == 0 && atoi(prefs_get("eq.active", "")) == g);
	sound_eq_state(&st);
	CHECK(!st.on && st.active == g);
	sound_eq_set(true, p);
	CHECK(sends == 6 && sent.eq.enabled && same_bands(&sent.eq, &pe) && sent.speed_x100 == 150);

	prefs_set("eq.active", "99"); /* no such setting: none, the EQ off */
	sound_eq_changed();
	CHECK(sends == 7 && !sent.eq.enabled);
	sound_eq_state(&st);
	CHECK(!st.on && st.active == -1 && st.name[0] == '\0');
	prefs_set("eq.active", "2x");
	CHECK(sound_eq_active() == -1);
	prefs_set("eq.active", "1");
	prefs_set("eq.on", "yes"); /* only 1 is on */
	sound_eq_changed();
	CHECK(sends == 8 && !sent.eq.enabled);

	setenv("R1_DSP", "rg=album", 1);
	sound_eq_set(true, g);
	CHECK(sends == 9 && sent.rg == RG_ALBUM && !sent.eq.enabled); /* R1_DSP's, while the prefs save */
	CHECK(strcmp(prefs_get("eq.on", ""), "1") == 0);
	unsetenv("R1_DSP");
	sound_send_dsp(100);
	CHECK(sends == 10 && sent.eq.enabled && sent.eq.bands[5].gain_tdb == 35);
	sound_eq_set(false, -1);
	sound_flush(); /* the preamp turning an EQ on lowered: nothing held for the next test */
	remove_dir(dir);
}

/* While an EQ is on, the preamp sent is lowered to the cut that setting needs, in the one send: a flat one none, a
 * +6 dB peak -6.1 dB (its headroom, as the editor shows it); a deeper cut stays and a boost goes. The slider
 * (audio.preamp_tdb) never changes, so with the EQ off the preamp sent is the slider's again. */
static void test_sound_eq_preamp_cover(void) {
	char dir[64];
	make_dir(dir);
	CHECK(prefs_load(dir));
	CHECK(eqstore_init(dir));
	int flat = eqstore_create(EQ_GRAPHIC), loud = eqstore_create(EQ_GRAPHIC);
	dsp_eq_settings_t e = eqstore_get(loud)->eq;
	e.bands[5].gain_tdb = 60;
	sound_eq_edit(loud, &e);
	ui_sound_t v;
	sends = 0;
	sound_eq_set(true, flat);
	sound_get(&v);
	CHECK(sends == 1 && v.preamp_tdb == 0 && sent.preamp_tdb == 0); /* the other setting's boost is not this one's */
	CHECK(sound_eq_cut_tdb(flat) == 0 && sound_eq_cut_tdb(loud) == -61 && sound_eq_cut_tdb(-1) == 0);

	sound_eq_set(true, loud);
	sound_get(&v);
	CHECK(sends == 2 && v.preamp_tdb == 0 && sent.preamp_tdb == -61 && sent.eq.enabled); /* the slider kept */
	sound_eq_set(true, flat);
	sound_get(&v);
	CHECK(v.preamp_tdb == 0 && sent.preamp_tdb == 0); /* the cut follows the setting */
	sound_eq_set(true, loud);
	sound_eq_set(false, -1);
	sound_get(&v);
	CHECK(v.preamp_tdb == 0 && sent.preamp_tdb == 0 && !sent.eq.enabled); /* off: the slider's again */

	v.preamp_tdb = -100;
	sound_set(&v);
	sound_eq_set(true, loud);
	sound_get(&v);
	CHECK(v.preamp_tdb == -100 && sent.preamp_tdb == -100); /* deeper: kept */
	v.preamp_tdb = 20;
	sound_set(&v);
	sound_get(&v);
	CHECK(v.preamp_tdb == 20 && sent.preamp_tdb == -61); /* a step while on: still the cut */
	e.bands[5].gain_tdb = 30;
	sound_eq_edit(loud, &e);
	CHECK(sent.preamp_tdb == sound_eq_cut_tdb(loud) && sent.preamp_tdb > -61 && sent.preamp_tdb < 0); /* edits follow */
	sound_eq_set(false, -1);
	sound_get(&v);
	CHECK(v.preamp_tdb == 20 && sent.preamp_tdb == 20);
	sound_flush();
	remove_dir(dir);
}

/* eq.auto_preamp off: an EQ on leaves the preamp sent as set. Turned on again with an EQ on, its cut at once, and off
 * again, the slider's; the slider never changes. */
static void test_sound_eq_auto_preamp_off(void) {
	char dir[64];
	make_dir(dir);
	CHECK(prefs_load(dir));
	CHECK(eqstore_init(dir));
	int loud = eqstore_create(EQ_GRAPHIC);
	dsp_eq_settings_t e = eqstore_get(loud)->eq;
	e.bands[5].gain_tdb = 60;
	sound_eq_edit(loud, &e);
	ui_eq_state_t st;
	sound_eq_state(&st);
	CHECK(st.auto_preamp); /* on by default */
	sound_eq_auto_preamp(false);
	sound_eq_state(&st);
	CHECK(!st.auto_preamp && strcmp(prefs_get("eq.auto_preamp", ""), "0") == 0);
	ui_sound_t v;
	sends = 0;
	sound_eq_set(true, loud);
	sound_get(&v);
	CHECK(sends == 1 && v.preamp_tdb == 0 && sent.preamp_tdb == 0 && sent.eq.enabled);
	sound_eq_auto_preamp(true);
	sound_get(&v);
	CHECK(sends == 2 && v.preamp_tdb == 0 && sent.preamp_tdb == -61);
	sound_eq_auto_preamp(false);
	sound_get(&v);
	CHECK(sends == 3 && v.preamp_tdb == 0 && sent.preamp_tdb == 0);
	sound_eq_set(false, -1);
	sound_eq_auto_preamp(true);
	sound_get(&v);
	CHECK(v.preamp_tdb == 0 && sent.preamp_tdb == 0 && !sent.eq.enabled); /* the EQ off: the slider's */
	sound_flush();
	remove_dir(dir);
}

/* Deleting the active setting while playing (Review Focus 2): the EQ off at once, none active. */
static void test_sound_eq_delete_active(void) {
	char dir[64];
	make_dir(dir);
	CHECK(prefs_load(dir));
	CHECK(eqstore_init(dir));
	int a = eqstore_create(EQ_GRAPHIC), b = eqstore_create(EQ_GRAPHIC);
	sound_eq_set(true, a);
	sends = 0;
	CHECK(sound_eq_delete(b)); /* not the active one */
	CHECK(eqstore_get(b) == NULL && strcmp(prefs_get("eq.on", ""), "1") == 0 && sound_eq_active() == a);
	CHECK(sends == 0);
	CHECK(sound_eq_delete(a));
	CHECK(sends == 1 && !sent.eq.enabled);
	CHECK(strcmp(prefs_get("eq.on", ""), "1") != 0 && sound_eq_active() == -1);
	CHECK(atoi(prefs_get("eq.active", "")) != a);
	ui_eq_state_t st;
	sound_eq_state(&st);
	CHECK(!st.on && st.active == -1);
	CHECK(!sound_eq_delete(a) && sends == 1);
	CHECK(prefs_load(dir)); /* a new process: still off */
	CHECK(strcmp(prefs_get("eq.on", "0"), "1") != 0);
	remove_dir(dir);
}

/* Require output: default off, only "1" is on, saved as audio.require_output, dirty value read immediately. */
static void test_require_output_pref(void) {
	char dir[64];
	make_dir(dir);
	CHECK(prefs_load(dir));
	CHECK(!sound_require_output());
	ui_sound_t s;
	sound_get(&s);
	CHECK(!s.require_output);
	s.require_output = true;
	sends = arms = 0;
	sound_set(&s);
	CHECK(sends == 0 && arms == 1);
	CHECK(sound_require_output());
	sound_get(&s);
	CHECK(s.require_output);
	sound_flush();
	CHECK(saved_line(dir, "audio.require_output=1"));
	CHECK(prefs_load(dir));
	CHECK(sound_require_output());
	sound_get(&s);
	CHECK(s.require_output);
	s.require_output = false;
	sound_set(&s);
	CHECK(!sound_require_output());
	sound_flush();
	CHECK(saved_line(dir, "audio.require_output=0"));
	remove_dir(dir);
}

void run_sound_tests(void) {
	sound_set_hooks(&(sound_hooks_t){.send = fake_send, .arm = fake_arm});
	eqstore_set_hooks(&(eqstore_hooks_t){.arm = no_arm});
	RUN(test_sound_defaults);
	RUN(test_sound_bad_values);
	RUN(test_sound_round_trip);
	RUN(test_crossfade_pref);
	RUN(test_require_output_pref);
	RUN(test_sound_dsp_from_prefs);
	RUN(test_sound_r1dsp_overrides);
	RUN(test_sound_flush);
	RUN(test_sound_eq_send);
	RUN(test_sound_eq_preamp_cover);
	RUN(test_sound_eq_auto_preamp_off);
	RUN(test_sound_eq_delete_active);
	sound_set_hooks(NULL);
	eqstore_set_hooks(NULL);
}
