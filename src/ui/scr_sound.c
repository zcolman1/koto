#include "src/ui/scr_sound.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "src/core/lang.h"
#include "src/core/prefs.h"
#include "src/core/volstep.h"
#include "src/ui/eqcurve.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/kit.h"
#include "src/ui/nav.h"
#include "src/ui/setfind.h"
#include "src/ui/sheet.h"
#include "src/ui/style.h"
#include "src/ui/theme.h"
#include "src/ui/ui.h"

/* The grouped look of Settings (scr_settings.c, scr_lists.c). */
#define ROOT_H (800 - KIT_STATUS_H)
#define GROUP_H 48  /* a section label's band: the label sits at its bottom */
#define LABEL_GAP 8 /* from the section label to the row below */
#define LABEL_X 40  /* a section label: the card's x 16 and the row's inset 24 */
#define GROUP_GAP 16
#define CARD_W 448
#define VALUE_GAP 10
#define VALUE_MIN_W 80
#define SWITCH_W 64

typedef enum { R_EQ, R_REPLAYGAIN, R_PREAMP, R_BALANCE, R_HIGH_GAIN, R_MAX_VOLUME, R_VOL_STEP, R_VOL_POPUP, R_CROSSFADE, R_PAUSE, R_RESUME, R_REQUIRE_OUTPUT, R_COUNT } row_id_t;

static const char *const names[R_COUNT] = {TR_MARK("Equalizer"), TR_MARK("ReplayGain"), TR_MARK("Preamp"), TR_MARK("Balance"), TR_MARK("High gain"), TR_MARK("Max volume"), TR_MARK("Volume step"), TR_MARK("Volume pop-up"), TR_MARK("Crossfade"), TR_MARK("Pause on unplug"), TR_MARK("Resume on plug in"), TR_MARK("Require output")};
/* What else the settings search finds a row by. */
static const char *const words[R_COUNT] = {
	[R_EQ] = SET_WORDS("eq, bass, treble, tone, presets"),
	[R_REPLAYGAIN] = SET_WORDS("normalise, normalize, loudness, volume level"),
	[R_PREAMP] = SET_WORDS("gain, volume, headroom"),
	[R_BALANCE] = SET_WORDS("left, right, channels"),
	[R_HIGH_GAIN] = SET_WORDS("headphones, power, loud, impedance"),
	[R_MAX_VOLUME] = SET_WORDS("limit, hearing"),
	[R_VOL_STEP] = SET_WORDS("buttons, keys, increment, faster"),
	[R_VOL_POPUP] = SET_WORDS("popup, size, slider, overlay"),
	[R_CROSSFADE] = SET_WORDS("fade, gapless, transition, between tracks"),
	[R_PAUSE] = SET_WORDS("headphones, disconnect, stop"),
	[R_RESUME] = SET_WORDS("headphones, autoplay, unplug"),
	[R_REQUIRE_OUTPUT] = SET_WORDS("headphones, bluetooth, pause, no speaker"),
};
static const char *const replaygain_names[3] = {"Off" /* tr_item */, TR_MARK("By track"), TR_MARK("By album")};

static struct {
	nav_screen_t scr;
	lv_obj_t *col;
	lv_obj_t *value[R_COUNT]; /* the value labels (every row but the switches) */
	lv_obj_t *name[R_COUNT];
	lv_obj_t *sw[R_COUNT];    /* the switches (High gain, Pause on unplug, Resume on plug in, Require output) */
	row_id_t open;            /* the row whose sheet is open */
	char text[R_COUNT][UI_EQ_NAME_MAX + 64]; /* the value texts: an EQ setting's name, or a translation */
} s;

static void get(ui_sound_t *out) {
	const ui_actions_t *a = ui_actions();
	memset(out, 0, sizeof *out);
	out->max_volume = 100;
	if (a && a->sound_get) a->sound_get(out);
}

static void put(const ui_sound_t *in) {
	const ui_actions_t *a = ui_actions();
	if (a && a->sound_set) a->sound_set(in);
}

static int clampi(int v, int lo, int hi) {
	return v < lo ? lo : v > hi ? hi : v;
}

/* "0 dB", "+0.5 dB" ... "+12 dB", "-3.1 dB" ... from tenths, with U+2212 as the minus; a whole number has no ".0". */
static void preamp_text(char *out, size_t cap, int tdb) {
	if (tdb == 0) {
		snprintf(out, cap, "0 dB");
		return;
	}
	const char *sign = tdb > 0 ? "+" : "\xe2\x88\x92";
	int m = tdb < 0 ? -tdb : tdb;
	if (m % 10) snprintf(out, cap, "%s%d.%d dB", sign, m / 10, m % 10);
	else snprintf(out, cap, "%s%d dB", sign, m / 10);
}

static void balance_text(char *out, size_t cap, int db) {
	if (db == 0) snprintf(out, cap, "%s", tr("Centre"));
	/* TR: balance towards the left channel, in dB: L for left */
	else if (db < 0) snprintf(out, cap, tr("L %d dB"), -db);
	/* TR: balance towards the right channel, in dB: R for right */
	else snprintf(out, cap, tr("R %d dB"), db);
}

static void crossfade_text(char *out, size_t cap, int s) {
	if (s <= 0) snprintf(out, cap, "%s", trc("level", "Off"));
	else snprintf(out, cap, "%d s", s);
}

/* A row's value text in s.text[id]. */
/* The volume pop-up's size (ui_volume_size): its ends by name, a percent between. */
static void popup_size_value(int v, char *buf, size_t n) {
	if (v <= 0) snprintf(buf, n, "%s", tr("Small"));
	else if (v >= 100) snprintf(buf, n, "%s", tr("Large"));
	else snprintf(buf, n, "%d%%", v);
}

static void value_text(row_id_t id, const ui_sound_t *v) {
	char *t = s.text[id];
	size_t cap = sizeof s.text[id];
	switch (id) {
	case R_EQ: { /* the active setting's name while the EQ is heard, else Off */
		const ui_actions_t *a = ui_actions();
		ui_eq_state_t st = {.active = -1};
		if (a && a->eq_state) a->eq_state(&st);
		snprintf(t, cap, "%s", st.on ? st.name : trc("switch", "Off"));
		break;
	}
	case R_REPLAYGAIN:
		snprintf(t, cap, "%s", tr_item(replaygain_names[clampi(v->replaygain, 0, 2)]));
		break;
	case R_PREAMP:
		preamp_text(t, cap, v->preamp_tdb);
		break;
	case R_BALANCE:
		balance_text(t, cap, v->balance_db);
		break;
	case R_MAX_VOLUME:
		snprintf(t, cap, "%d", v->max_volume);
		break;
	case R_VOL_STEP:
		snprintf(t, cap, "%d", volstep_parse(prefs_get(VOLSTEP_PREF, NULL)));
		break;
	case R_CROSSFADE:
		crossfade_text(t, cap, v->crossfade_s);
		break;
	case R_VOL_POPUP:
		popup_size_value(ui_volume_size(), t, cap);
		break;
	default:
		t[0] = 0;
		break;
	}
}

static void get_sys(ui_system_t *out) {
	const ui_actions_t *a = ui_actions();
	memset(out, 0, sizeof *out);
	if (a && a->get_system) a->get_system(out);
}

/* Whether a row can be used now: with no pause as the headphones come out, there is nothing to resume as they go in. */
static bool there(int id) {
	if (id != R_RESUME) return true;
	ui_sound_t v;
	ui_system_t sys;
	get(&v);
	get_sys(&sys);
	return sys.pause_on_unplug || v.require_output;
}

static void refresh(void) {
	ui_sound_t v;
	get(&v);
	for (int i = 0; i < R_COUNT; i++) {
		if (!s.value[i]) continue;
		value_text((row_id_t)i, &v);
		lv_label_set_text(s.value[i], s.text[i]);
	}
	lv_obj_set_state(s.sw[R_HIGH_GAIN], LV_STATE_CHECKED, v.high_gain);
	lv_obj_set_state(s.sw[R_REQUIRE_OUTPUT], LV_STATE_CHECKED, v.require_output);
	ui_system_t sys;
	get_sys(&sys);
	lv_obj_set_state(s.sw[R_PAUSE], LV_STATE_CHECKED, sys.pause_on_unplug);
	lv_obj_set_state(s.sw[R_RESUME], LV_STATE_CHECKED, sys.resume_on_replug);
	bool resume = there(R_RESUME); /* else dim, and no press */
	lv_obj_set_state(s.sw[R_RESUME], LV_STATE_DISABLED, !resume);
	style_text(s.name[R_RESUME], NULL, resume ? ROLE_TEXT : ROLE_TEXT_FAINT);
	lv_obj_set_flag(lv_obj_get_parent(s.sw[R_RESUME]), LV_OBJ_FLAG_CLICKABLE, resume);
}

/* ---- the choice sheets ----------------------------------------------------- */

static void on_choice(void *ud, int choice) {
	(void)ud;
	ui_sound_t v;
	get(&v);
	if (s.open == R_REPLAYGAIN && choice >= 0 && choice < 3) v.replaygain = choice;
	else return; /* closed otherwise: as it was */
	put(&v);
	refresh();
}

/* The list is TR_MARKed by every caller and translated here; the title is the caller's. */
static void open_choice(row_id_t id, const char *title, const char *const *list, int n, int current) {
	sheet_row_t rows[SHEET_MAX_ROWS];
	for (int i = 0; i < n; i++) rows[i] = (sheet_row_t){.kind = SHEET_ROW_CHECK, .text = tr_item(list[i]), .checked = i == current};
	s.open = id;
	sheet_open_rows(title, rows, (size_t)n, on_choice, NULL);
}

static void on_step(void *ud, int choice) {
	(void)ud;
	if (choice < 0 || choice >= VOLSTEP_N) return; /* closed otherwise: as it was */
	prefs_set(VOLSTEP_PREF, volstep_names[choice]); /* player_key reads it */
	refresh();
}

static void open_step(void) {
	sheet_row_t rows[VOLSTEP_N];
	int now = volstep_index(prefs_get(VOLSTEP_PREF, NULL));
	for (int i = 0; i < VOLSTEP_N; i++) rows[i] = (sheet_row_t){.kind = SHEET_ROW_CHIP, .text = volstep_names[i], .checked = i == now};
	sheet_set_body(tr("How far one press of a volume button goes, out of 100."));
	sheet_open_rows(tr("Volume step"), rows, VOLSTEP_N, on_step, NULL);
}

/* ---- the value sheets ------------------------------------------------------ */

/* The slider sheets' text: the page's formatters. */
static void preamp_value(int v, char *buf, size_t n) {
	preamp_text(buf, n, v);
}

static void balance_value(int v, char *buf, size_t n) {
	balance_text(buf, n, v);
}

static void max_volume_value(int v, char *buf, size_t n) {
	snprintf(buf, n, "%d", v);
}

static void crossfade_value(int v, char *buf, size_t n) {
	crossfade_text(buf, n, v);
}

static void preamp_note(char *out, size_t cap, int set_tdb);

/* Each change applies at once (sound_set), clamped here as the prefs are. */
static void on_value(int value) {
	ui_sound_t v;
	get(&v);
	switch (s.open) {
	case R_PREAMP:
		v.preamp_tdb = clampi(value, -120, 120);
		{
			char note[UI_EQ_NAME_MAX + 64];
			preamp_note(note, sizeof note, v.preamp_tdb);
			sheet_update_body(note); /* none past the cut: the value set is in use */
		}
		break;
	case R_BALANCE:
		v.balance_db = clampi(value, -20, 20);
		break;
	case R_CROSSFADE:
		v.crossfade_s = clampi(value, 0, 12);
		break;
	case R_VOL_POPUP: /* a pref of the UI's, not the sound's: shown grown as it changes */
		ui_volume_set_size(value);
		ui_volume_preview();
		refresh();
		return;
	default:
		v.max_volume = clampi(value, 1, 100);
		break;
	}
	put(&v);
	refresh();
}

/* The Preamp sheet's note: the preamp in use while Auto preamp lowers it to the cut the EQ that is on needs (its
 * headroom as the EQ editor shows it), below the Preamp value set. Empty otherwise: no EQ on, Auto preamp off, or a
 * Preamp value at or under the cut (that value is in use). */
static void preamp_note(char *out, size_t cap, int set_tdb) {
	const ui_actions_t *a = ui_actions();
	ui_eq_state_t st;
	dsp_eq_settings_t eq;
	out[0] = 0;
	if (!a || !a->eq_state || !a->eq_get) return;
	a->eq_state(&st);
	if (!st.on || !st.auto_preamp || !a->eq_get(st.active, &eq)) return;
	eq.enabled = true;
	int tdb = (int)lround(dsp_eq_headroom_db(&eq, EQCURVE_RATE) * 10.0);
	if (tdb >= set_tdb) return;
	char g[24];
	preamp_text(g, sizeof g, tdb);
	/* TR: first %s is the preamp in dB, e.g. "-3.1 dB"; second the name of the equalizer preset that sets it */
	snprintf(out, cap, tr("%s in use from %s"), g, st.name);
}

static void open_value(row_id_t id, const char *title) {
	ui_sound_t v;
	get(&v);
	s.open = id;
	/* Each one's Reset: the default its pref has. */
	sheet_set_value_reset(id == R_MAX_VOLUME ? 100 : id == R_VOL_POPUP ? UI_VOLUME_SIZE_DEFAULT : 0);
	if (id == R_PREAMP) {
		static const sheet_value_opts_t typed = {.grow = true, .keypad = 10, .unit = "dB"}; /* tenths */
		char note[UI_EQ_NAME_MAX + 64];
		preamp_note(note, sizeof note, v.preamp_tdb);
		if (note[0]) sheet_set_body(note);
		sheet_open_value_ex(title, -120, 120, v.preamp_tdb, 0, &typed, preamp_value, on_value);
	} else if (id == R_BALANCE) sheet_open_value(title, -20, 20, v.balance_db, 0, balance_value, on_value);
	else if (id == R_CROSSFADE) sheet_open_value(title, 0, 12, v.crossfade_s, 0, crossfade_value, on_value);
	else if (id == R_VOL_POPUP) {
		sheet_open_value(title, 0, 100, ui_volume_size(), 0, popup_size_value, on_value);
		ui_volume_preview();
	}
	else sheet_open_value(title, 1, 100, v.max_volume, 1, max_volume_value, on_value);
}

static void on_row(lv_event_t *e) {
	row_id_t id = (row_id_t)(intptr_t)lv_event_get_user_data(e);
	ui_sound_t v;
	get(&v);
	switch (id) {
	case R_EQ:
		nav_go(SCR_EQ, 0);
		break;
	case R_REPLAYGAIN:
		open_choice(id, tr("ReplayGain"), replaygain_names, 3, clampi(v.replaygain, 0, 2));
		break;
	case R_PREAMP:
		open_value(id, tr("Preamp"));
		break;
	case R_BALANCE:
		open_value(id, tr("Balance"));
		break;
	case R_HIGH_GAIN:
		v.high_gain = !v.high_gain;
		put(&v);
		refresh();
		break;
	case R_MAX_VOLUME:
		open_value(id, tr("Max volume"));
		break;
	case R_VOL_STEP:
		open_step();
		break;
	case R_VOL_POPUP:
		open_value(id, tr("Volume pop-up size"));
		break;
	case R_CROSSFADE:
		open_value(id, tr("Crossfade"));
		break;
	case R_PAUSE: {
		const ui_actions_t *a = ui_actions();
		if (a && a->set_pause_on_unplug) {
			a->set_pause_on_unplug(!lv_obj_has_state(s.sw[R_PAUSE], LV_STATE_CHECKED));
			refresh();
		}
		break;
	}
	case R_RESUME: {
		const ui_actions_t *a = ui_actions();
		if (a && a->set_resume_on_replug) {
			a->set_resume_on_replug(!lv_obj_has_state(s.sw[R_RESUME], LV_STATE_CHECKED));
			refresh();
		}
		break;
	}
	case R_REQUIRE_OUTPUT:
		v.require_output = !v.require_output;
		put(&v);
		refresh();
		break;
	default:
		break;
	}
}

/* ---- the page -------------------------------------------------------------- */

static void show(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	refresh();
	lv_obj_update_layout(s.col);
	lv_obj_scroll_to_y(s.col, scroll_y, LV_ANIM_OFF);
}

static int32_t scroll_y(void) {
	return lv_obj_get_scroll_y(s.col);
}

static lv_obj_t *spacer(lv_obj_t *col, int32_t h) {
	lv_obj_t *g = lv_obj_create(col);
	lv_obj_remove_style_all(g);
	lv_obj_set_size(g, 480, h);
	lv_obj_remove_flag(g, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	return g;
}

/* A section label: capitals, caption size, at the bottom of a band of GROUP_H; then its card. */
static lv_obj_t *section(lv_obj_t *col, const char *name) {
	lv_obj_t *g = spacer(col, GROUP_H);
	kit_section_label(g, name, LABEL_X, GROUP_H - lv_font_get_line_height(type_caption) - LABEL_GAP);
	return kit_card_group(col);
}

/* A row: its name, then a value and a caret (a sheet) or a switch (the row takes the tap). */
static void make_row(lv_obj_t *card, row_id_t id, bool last) {
	static int32_t caret_w;
	if (!caret_w) caret_w = lv_text_get_width(ICON_CARET_RIGHT, (uint32_t)strlen(ICON_CARET_RIGHT), &icons_r24, 0);
	bool sw_row = id == R_HIGH_GAIN || id == R_PAUSE || id == R_RESUME || id == R_REQUIRE_OUTPUT;
	bool stacked = id == R_REQUIRE_OUTPUT;
	int32_t right = KIT_MARGIN + (sw_row ? SWITCH_W : caret_w) + VALUE_GAP;
	const char *nm = tr(names[id]);
	lv_obj_t *r = kit_setting_row(card, nm, last);
	lv_obj_add_event_cb(r, on_row, LV_EVENT_CLICKED, (void *)(intptr_t)id);
	setfind_add(&(setfind_row_t){.page = SCR_SOUND, .id = id, .name = nm, .words = words[id], .row = r, .opens = id == R_EQ ? SCR_EQ : 0});
	int32_t name_w = CARD_W - KIT_MARGIN - right, value_w = name_w;
	if (!sw_row) { /* the name as wide as its text, the value the rest */
		int32_t nw = lv_text_get_width(nm, (uint32_t)strlen(nm), type_body, 0);
		if (nw > name_w - VALUE_GAP - VALUE_MIN_W) nw = name_w - VALUE_GAP - VALUE_MIN_W;
		value_w = name_w - nw - VALUE_GAP;
		name_w = nw;
	}
	s.name[id] = lv_obj_get_child(r, 0);
	lv_obj_set_width(s.name[id], name_w);
	if (sw_row) {
		s.sw[id] = kit_switch(r);
		lv_obj_remove_flag(s.sw[id], LV_OBJ_FLAG_CLICKABLE);
		lv_obj_align(s.sw[id], LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
		if (stacked) {
			int32_t nh = lv_font_get_line_height(type_body);
			int32_t top = (KIT_ROW_TEXT_H - nh - lv_font_get_line_height(type_secondary)) / 2;
			lv_obj_set_pos(s.name[id], KIT_MARGIN, top);
			lv_obj_t *sub = kit_label(r, type_secondary, ROLE_TEXT_DIM, name_w);
			lv_label_set_text(sub, tr("Headphones or Bluetooth"));
			lv_obj_set_pos(sub, KIT_MARGIN, top + nh);
		}
		return;
	}
	lv_obj_t *v = kit_label(r, type_secondary, ROLE_TEXT_DIM, value_w);
	lv_obj_set_style_text_align(v, LV_TEXT_ALIGN_RIGHT, 0);
	lv_obj_align(v, LV_ALIGN_RIGHT_MID, -right, 0);
	s.value[id] = v;
	lv_obj_t *c = kit_icon(r, &icons_r24, ICON_CARET_RIGHT, ROLE_TEXT_FAINT);
	lv_obj_align(c, LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
}

void sound_page_create(void) {
	lv_obj_t *root = nav_make_root();
	s.scr = (nav_screen_t){.root = root, .show = show, .scroll_y = scroll_y, .grouped = true};
	style_bg(root, ROLE_BG_GROUPED);
	lv_obj_t *header = nav_header(root, tr("Sound"), true);
	setfind_page(&(setfind_page_t){.page = SCR_SOUND, .title = tr("Sound"), .there = there});
	lv_obj_t *col = lv_obj_create(root);
	s.col = col;
	lv_obj_remove_style_all(col);
	lv_obj_set_pos(col, 0, KIT_TOPBAR_H);
	lv_obj_set_size(col, 480, ROOT_H - KIT_TOPBAR_H);
	kit_bottom_inset(col); /* the last row scrolls clear of the mini player */
	lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(col, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START);
	lv_obj_add_flag(col, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_scroll_dir(col, LV_DIR_VER);
	nav_header_set_large_title(header, true);
	nav_header_track(header, col);
	kit_large_title(spacer(col, KIT_LARGE_TITLE_H), tr("Sound"), 0);

	lv_obj_t *card = section(col, tr("Processing"));
	make_row(card, R_EQ, false);
	make_row(card, R_REPLAYGAIN, false);
	make_row(card, R_PREAMP, false);
	make_row(card, R_BALANCE, true);
	spacer(col, GROUP_GAP);
	card = section(col, tr("Playback"));
	make_row(card, R_CROSSFADE, false);
	make_row(card, R_PAUSE, false);
	make_row(card, R_RESUME, false);
	make_row(card, R_REQUIRE_OUTPUT, true);
	spacer(col, GROUP_GAP);
	card = section(col, tr("Output"));
	make_row(card, R_HIGH_GAIN, false);
	make_row(card, R_MAX_VOLUME, false);
	make_row(card, R_VOL_STEP, false);
	make_row(card, R_VOL_POPUP, true);
	nav_register(SCR_SOUND, &s.scr);
}
