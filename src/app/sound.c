#include "src/app/sound.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lvgl.h"
#include "src/app/dacpump.h"
#include "src/app/eqstore.h"
#include "src/core/prefs.h"
#include "src/device/volume.h"
#include "src/engine/dsp.h"

static engine_t *sound_engine;
static sound_hooks_t hooks;
static int speed = 100;      /* the last sound_send_dsp's */
static ui_sound_t pending;   /* the last sound_set's, until it is written */
static bool dirty;
static lv_timer_t *save_timer;

void sound_init(engine_t *engine) {
	sound_engine = engine;
}

void sound_set_hooks(const sound_hooks_t *h) {
	memset(&hooks, 0, sizeof hooks);
	if (h) hooks = *h;
}

/* A whole decimal number within lo..hi, else def. */
static int parse_int(const char *key, int lo, int hi, int def) {
	const char *text = prefs_get(key, "");
	char *end;
	long v = strtol(text, &end, 10);
	if (end == text || *end || v < lo || v > hi) return def;
	return (int)v;
}

static int parse_replaygain(const char *text) {
	if (strcmp(text, "track") == 0) return RG_TRACK;
	if (strcmp(text, "album") == 0) return RG_ALBUM;
	return RG_OFF;
}

static int in_range(int v, int lo, int hi, int def) {
	return v >= lo && v <= hi ? v : def;
}

void sound_get(ui_sound_t *out) {
	if (dirty) {
		*out = pending;
	} else {
		out->replaygain = parse_replaygain(prefs_get("audio.replaygain", "off"));
		out->preamp_tdb = parse_int("audio.preamp_tdb", -120, 120, 5 * parse_int("audio.preamp_hdb", -24, 24, 0));
		out->balance_db = parse_int("audio.balance_db", -20, 20, 0);
		out->dac_filter = parse_int("audio.dac_filter", 0, 4, 0);
		out->high_gain = strcmp(prefs_get("audio.high_gain", "0"), "1") == 0;
		out->max_volume = parse_int("volume.max", 1, 100, 100);
		out->crossfade_s = parse_int("audio.crossfade", 0, 12, 0);
		out->require_output = strcmp(prefs_get("audio.require_output", "0"), "1") == 0;
	}
	out->dsp_override = getenv("R1_DSP") != NULL;
}

int sound_crossfade_ms(void) {
	ui_sound_t s;
	sound_get(&s);
	return s.crossfade_s * 1000;
}

bool sound_require_output(void) {
	return dirty ? pending.require_output : strcmp(prefs_get("audio.require_output", "0"), "1") == 0;
}

int sound_max_volume(void) {
	return dirty ? pending.max_volume : parse_int("volume.max", 1, 100, 100);
}

/* Only a key whose text changes is written (settings.ini is rewritten per
 * key); a default not set stays unset. */
static void put(const char *key, const char *text, const char *def) {
	if (strcmp(prefs_get(key, def), text) != 0) prefs_set(key, text);
}

static void put_int(const char *key, int v, const char *def) {
	char text[16];
	snprintf(text, sizeof text, "%d", v);
	put(key, text, def);
}

static void write_pending(void) {
	static const char *const rg_names[] = {"off", "track", "album"};
	dirty = false;
	put("audio.replaygain", rg_names[pending.replaygain], "off");
	put_int("audio.preamp_tdb", pending.preamp_tdb, "0");
	put("audio.preamp_hdb", "", ""); /* before tenths: read once, then gone */
	put_int("audio.balance_db", pending.balance_db, "0");
	put_int("audio.dac_filter", pending.dac_filter, "0");
	put("audio.high_gain", pending.high_gain ? "1" : "0", "0");
	put_int("volume.max", pending.max_volume, "100");
	put_int("audio.crossfade", pending.crossfade_s, "0");
	put("audio.require_output", pending.require_output ? "1" : "0", "0");
}

static void save_due(lv_timer_t *t) {
	(void)t;
	save_timer = NULL; /* a repeat_count of 1 deletes the timer after this */
	write_pending();
}

/* The save's wait: started again by each change (a held stepper writes once), or cancelled. */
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
		save_timer = lv_timer_create(save_due, SOUND_SAVE_MS, NULL);
		if (save_timer) lv_timer_set_repeat_count(save_timer, 1);
		else write_pending();
	}
}

void sound_flush(void) {
	if (dirty) {
		arm(false);
		write_pending();
	}
	eqstore_flush(); /* a failure is the store's save_failed */
}

void sound_set(const ui_sound_t *in) {
	ui_sound_t was, now = {
		.replaygain = in_range(in->replaygain, RG_OFF, RG_ALBUM, RG_OFF),
		.preamp_tdb = in_range(in->preamp_tdb, -120, 120, 0),
		.balance_db = in_range(in->balance_db, -20, 20, 0),
		.dac_filter = in_range(in->dac_filter, 0, 4, 0),
		.high_gain = in->high_gain,
		.max_volume = in_range(in->max_volume, 1, 100, 100),
		.crossfade_s = in_range(in->crossfade_s, 0, 12, 0),
		.require_output = in->require_output,
	};
	sound_get(&was);
	now.dsp_override = was.dsp_override;
	bool processing = was.replaygain != now.replaygain || was.preamp_tdb != now.preamp_tdb ||
					  was.balance_db != now.balance_db;
	if (!processing && was.dac_filter == now.dac_filter && was.high_gain == now.high_gain &&
		was.max_volume == now.max_volume && was.crossfade_s == now.crossfade_s &&
		was.require_output == now.require_output)
		return; /* nothing to write */
	pending = now;
	dirty = true;
	arm(true);
	if (processing && !now.dsp_override) sound_send_dsp(speed); /* R1_DSP's stay in force */
}

static bool send(const dsp_settings_t *s) {
	if (hooks.send) return hooks.send(s);
	return sound_engine && engine_set_dsp(sound_engine, s);
}

/* Logged in canonical form; settings that are invalid, or cannot be
 * formatted, leave the engine as it is (neutral at start-up). */
void sound_send_dsp(int speed_x100) {
	speed = speed_x100;
	dsp_settings_t s = dsp_settings_neutral();
	const char *env = getenv("R1_DSP");
	if (env) {
		if (!dsp_settings_parse(env, &s)) printf("dsp: bad R1_DSP\n"); /* s is left neutral */
	} else {
		ui_sound_t p;
		sound_get(&p);
		s.rg = (rg_mode_t)p.replaygain;
		s.preamp_tdb = (int16_t)p.preamp_tdb;
		s.balance_db = (int8_t)p.balance_db;
		s.eq_headroom = false; /* the preamp alone cuts: the EQ's headroom never overrides it (Auto preamp lowers it) */
		ui_eq_state_t e;
		sound_eq_state(&e);
		if (e.on) {
			s.eq = eqstore_get(e.active)->eq;
			s.eq.enabled = true;
			if (e.auto_preamp) { /* the slider's value stays: only what is sent is lowered */
				int cut = sound_eq_cut_tdb(e.active);
				if (s.preamp_tdb > cut) s.preamp_tdb = (int16_t)cut;
			}
		}
	}
	s.speed_x100 = (uint16_t)speed_x100;
	dacpump_set_dsp(&s); /* the DAC modes' relays too (at 1x, without ReplayGain) */
	int n = dsp_settings_format(&s, NULL, 0);
	char *text = n >= 0 ? malloc((size_t)n + 1) : NULL;
	if (!text || dsp_settings_format(&s, text, (size_t)n + 1) != n) {
		fprintf(stderr, "r1player: dsp: cannot format the settings; the engine keeps those it has\n");
	} else if (!send(&s)) {
		fprintf(stderr, "r1player: dsp: cannot send the settings; the engine keeps those it has\n");
	} else {
		printf("dsp: %s\n", text);
	}
	free(text);
	fflush(stdout);
}

static bool eq_on(void) {
	return strcmp(prefs_get("eq.on", "0"), "1") == 0;
}

int sound_eq_active(void) {
	int id = parse_int("eq.active", 1, 0x7fffffff, -1);
	return id > 0 && eqstore_get(id) ? id : -1;
}

static bool auto_preamp(void) {
	return strcmp(prefs_get("eq.auto_preamp", "1"), "0") != 0;
}

void sound_eq_state(ui_eq_state_t *out) {
	memset(out, 0, sizeof *out);
	out->auto_preamp = auto_preamp();
	out->active = sound_eq_active();
	if (out->active < 0) return;
	out->on = eq_on();
	snprintf(out->name, sizeof out->name, "%s", eqstore_get(out->active)->name);
}

void sound_eq_changed(void) {
	sound_send_dsp(speed);
}

int sound_eq_cut_tdb(int id) {
	const eq_setting_t *it = eqstore_get(id);
	if (!it) return 0;
	dsp_eq_settings_t eq = it->eq;
	eq.enabled = true;
	int tdb = (int)lround(dsp_eq_headroom_db(&eq, SOUND_EQ_RATE) * 10.0);
	return tdb < -120 ? -120 : tdb > 0 ? 0 : tdb;
}

void sound_eq_set(bool on, int active) {
	if (active >= 0) put_int("eq.active", active, "");
	put("eq.on", on ? "1" : "0", "0");
	sound_eq_changed();
}

void sound_eq_auto_preamp(bool on) {
	put("eq.auto_preamp", on ? "1" : "0", "1");
	sound_eq_changed();
}

void sound_eq_edit(int id, const dsp_eq_settings_t *eq) {
	if (!eqstore_set_eq(id, eq)) return;
	if (id == sound_eq_active()) sound_eq_changed();
}

bool sound_eq_delete(int id) {
	bool active = id == sound_eq_active();
	if (!eqstore_delete(id)) return false;
	if (active) {
		put("eq.active", "", "");
		put("eq.on", "0", "0");
		sound_eq_changed();
	}
	return true;
}

void sound_output_jack(void) {
	ui_sound_t s;
	sound_get(&s);
	if (!dac_filter_set(s.dac_filter)) printf("sound: the digital filter was not written\n");
}
