#include "src/ui/scr_npset.h"

#include <stdio.h>
#include <string.h>

#include "src/core/lang.h"
#include "src/core/prefs.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/kit.h"
#include "src/ui/minibar.h"
#include "src/ui/nav.h"
#include "src/ui/nowplaying.h"
#include "src/ui/nplogic.h"
#include "src/ui/npprof.h"
#include "src/ui/sheet.h"
#include "src/ui/style.h"
#include "src/ui/theme.h"
#include "src/ui/ui.h"

/* The grouped look of Settings (scr_lockset.c). */
#define ROOT_H (800 - KIT_STATUS_H)
#define GROUP_H 48
#define LABEL_GAP 8
#define LABEL_X 40
#define GROUP_GAP 16
#define CARD_W 448
#define VALUE_GAP 10
#define VALUE_MIN_W 80
#define SWITCH_W 64
#define TICK_D 36 /* the look in use: a ticked row of a sheet (sheet.c), the check in an accent disc */

typedef enum { R_BG, R_REFLECTION, R_POSITION, R_STRENGTH, R_FADE, R_LENGTH, R_MINI_STYLE, R_MINI_TRANS, R_LYRICS, R_COUNT } row_id_t;

static const char *const names[R_COUNT] = {TR_MARK("Background"), TR_MARK("Reflection"), TR_MARK("Position"), TR_MARK("Opacity"), TR_MARK("Falloff"), TR_MARK("Length"),
	TR_MARK("Style"), TR_MARK("Transition"), TR_MARK("Lyrics button")};
static const char *const mini_names[MINIBAR_STYLE_COUNT] = {TR_MARK("Match background"), TR_MARK("Blurred cover"), TR_MARK("Cover colour"), TR_MARK("Plain")}; /* indexed by minibar_style_t */
static const char *const position_names[2] = {TR_MARK("Below"), TR_MARK("On the floor")}; /* np_look_t's floor */

/* The profiles card's rows: each saved profile, then Save. */
enum { P_SAVE = NP_PROF_MAX };

static struct {
	nav_screen_t scr;
	lv_obj_t *col; /* the scrolling column */
	lv_obj_t *name[R_COUNT], *value[R_COUNT], *sw[R_COUNT];
	lv_obj_t *mini[3];  /* the Mini player section (its label's band, its card, the gap under it): none without one */
	lv_obj_t *bg_card;  /* Background and the selected one's settings, made again at each refresh */
	lv_obj_t *profiles; /* the card, made again at each refresh */
	row_id_t open;      /* the row whose choice sheet or slider is open */
	int set;            /* the np_sets index whose slider is open */
	bool peeked;        /* Now Playing shows under the slider */
	int prof;           /* the profile whose sheet is open */
} s;

/* np.lyrics_button: on unless "0". Not part of the look, so profiles leave it as it is. */
static bool lyrics_button(void) {
	return strcmp(prefs_get("np.lyrics_button", "1"), "0") != 0;
}

static void changed(const np_look_t *l);
static void on_set_row(lv_event_t *e);
static void make_bg_card(const np_look_t *l);
static void make_profiles(void);

/* A reflection slider's value as shown: Opacity and Length in percent, Falloff from 0 (linear) to 100 (the square). */
static void refl_text(row_id_t id, int v, char *buf, size_t n) {
	if (id == R_FADE) snprintf(buf, n, "%d", v - NP_REFL_FADE_LO);
	else snprintf(buf, n, "%d %%", v);
}

static void refresh(void) {
	np_look_t l;
	np_look_read(&l);
	make_bg_card(&l);
	lv_label_set_text(s.value[R_BG], tr(np_bg_label(l.bg)));
	lv_label_set_text(s.value[R_POSITION], tr(position_names[l.floor]));
	char v[16];
	refl_text(R_STRENGTH, l.strength, v, sizeof v);
	lv_label_set_text(s.value[R_STRENGTH], v);
	refl_text(R_FADE, l.fade, v, sizeof v);
	lv_label_set_text(s.value[R_FADE], v);
	refl_text(R_LENGTH, l.reach, v, sizeof v);
	lv_label_set_text(s.value[R_LENGTH], v);
	lv_label_set_text(s.value[R_MINI_STYLE], tr(mini_names[minibar_style_parse(prefs_get("ui.mini", NULL))]));
	lv_label_set_text(s.value[R_MINI_TRANS], tr(nowplaying_morph_label(nowplaying_morph_parse(prefs_get("ui.mini_morph", NULL)))));
	lv_obj_set_state(s.sw[R_REFLECTION], LV_STATE_CHECKED, l.reflection);
	lv_obj_set_state(s.sw[R_LYRICS], LV_STATE_CHECKED, lyrics_button());
	for (int i = R_POSITION; i <= R_LENGTH; i++) { /* dim, and no press, while the reflection is off */
		style_text(s.name[i], NULL, l.reflection ? ROLE_TEXT : ROLE_TEXT_FAINT);
		style_text(s.value[i], NULL, l.reflection ? ROLE_TEXT_DIM : ROLE_TEXT_FAINT);
		lv_obj_set_flag(lv_obj_get_parent(s.name[i]), LV_OBJ_FLAG_CLICKABLE, l.reflection);
	}
	for (size_t i = 0; i < sizeof s.mini / sizeof s.mini[0]; i++) lv_obj_set_flag(s.mini[i], LV_OBJ_FLAG_HIDDEN, nav_np_swipe());
	make_profiles();
}

void npset_page_changed(void) {
	if (!s.scr.root || nav_current_id() != SCR_NPSET || lv_obj_has_flag(s.scr.root, LV_OBJ_FLAG_HIDDEN)) return;
	refresh();
}

/* Saves the look and has Now Playing paint it. */
static void changed(const np_look_t *l) {
	np_look_write(l);
	nowplaying_background_changed();
	refresh();
}

static void on_choice(void *ud, int choice) {
	(void)ud;
	if (choice < 0) return; /* closed otherwise: as it was */
	np_look_t l;
	np_look_read(&l);
	switch (s.open) {
	case R_BG:
		if (choice < NP_BG_COUNT) l.bg = (np_bg_t)choice;
		break;
	case R_POSITION:
		l.floor = choice == 1;
		break;
	case R_MINI_STYLE:
		if (choice < MINIBAR_STYLE_COUNT) {
			prefs_set("ui.mini", minibar_style_name((minibar_style_t)choice));
			minibar_style_changed();
			refresh();
		}
		return;
	case R_MINI_TRANS:
		if (choice < NP_MORPH_COUNT) {
			prefs_set("ui.mini_morph", nowplaying_morph_name((np_morph_t)choice));
			refresh();
		}
		return;
	default:
		return;
	}
	changed(&l);
}

/* The list (TR_MARKed English) and the row's name are translated here: every caller passes marked tables. */
static void open_choice(row_id_t id, const char *const *list, int n, int current) {
	sheet_row_t rows[SHEET_MAX_ROWS];
	for (int i = 0; i < n; i++) rows[i] = (sheet_row_t){.kind = SHEET_ROW_CHECK, .text = tr(list[i]), .checked = i == current};
	s.open = id;
	sheet_open_rows(tr(names[id]), rows, (size_t)n, on_choice, NULL);
}

/* ---- the sliders: Now Playing shows under them, as it changes ------------------- */

static void slider_closed(void) {
	if (s.peeked) nowplaying_peek(false);
	s.peeked = false;
}

/* A slider for what s.open (a reflection row) or s.set (R_COUNT: a background's setting) holds. */
static void open_slider(const char *title, int lo, int hi, int value, int def, void (*text)(int, char *, size_t),
	void (*on_change)(int)) {
	s.peeked = nowplaying_peek(true);
	sheet_value_opts_t o = {.grow = hi - lo > 50, .clear = s.peeked, .dock = s.peeked, .settle = true, .closed = slider_closed};
	sheet_set_value_reset(def);
	sheet_open_value_ex(title, lo, hi, value, lo, &o, text, on_change);
}

static void refl_value_text(int v, char *buf, size_t n) {
	refl_text(s.open, v, buf, n);
}

static void on_refl_value(int v) {
	np_look_t l;
	np_look_read(&l);
	if (s.open == R_STRENGTH) l.strength = v;
	else if (s.open == R_FADE) l.fade = v;
	else if (s.open == R_LENGTH) l.reach = v;
	changed(&l);
}

static void set_value_text(int v, char *buf, size_t n) {
	np_set_text((np_set_t)s.set, v, buf, n);
}

static void on_set_value(int v) {
	np_look_t l;
	np_look_read(&l);
	l.set[s.set] = (short)v;
	changed(&l);
}

static void on_row(lv_event_t *e) {
	row_id_t id = (row_id_t)(intptr_t)lv_event_get_user_data(e);
	np_look_t l;
	np_look_read(&l);
	switch (id) {
	case R_BG: {
		const char *list[NP_BG_COUNT];
		for (int i = 0; i < NP_BG_COUNT; i++) list[i] = np_bg_label((np_bg_t)i);
		open_choice(id, list, NP_BG_COUNT, (int)l.bg);
		break;
	}
	case R_REFLECTION:
		l.reflection = !l.reflection;
		changed(&l);
		break;
	case R_LYRICS:
		prefs_set("np.lyrics_button", lyrics_button() ? "0" : "1");
		nowplaying_lyrics_pref();
		lv_obj_set_state(s.sw[R_LYRICS], LV_STATE_CHECKED, lyrics_button());
		break;
	case R_POSITION:
		if (l.reflection) open_choice(id, position_names, 2, l.floor);
		break;
	case R_STRENGTH:
		s.open = id;
		if (l.reflection)
			open_slider(tr(names[id]), NP_REFL_STRENGTH_LO, NP_REFL_STRENGTH_HI, l.strength, NP_REFL_STRENGTH_DEF,
				refl_value_text, on_refl_value);
		break;
	case R_FADE:
		s.open = id;
		if (l.reflection)
			open_slider(tr(names[id]), NP_REFL_FADE_LO, NP_REFL_FADE_HI, l.fade, NP_REFL_FADE_DEF, refl_value_text,
				on_refl_value);
		break;
	case R_LENGTH:
		s.open = id;
		if (l.reflection)
			open_slider(tr(names[id]), NP_REFL_REACH_LO, 100, l.reach, NP_REFL_REACH_DEF, refl_value_text, on_refl_value);
		break;
	case R_MINI_STYLE:
		open_choice(id, mini_names, MINIBAR_STYLE_COUNT, (int)minibar_style_parse(prefs_get("ui.mini", NULL)));
		break;
	case R_MINI_TRANS: {
		const char *list[NP_MORPH_COUNT];
		for (int i = 0; i < NP_MORPH_COUNT; i++) list[i] = nowplaying_morph_label((np_morph_t)i);
		open_choice(id, list, NP_MORPH_COUNT, (int)nowplaying_morph_parse(prefs_get("ui.mini_morph", NULL)));
		break;
	}
	default:
		break;
	}
}

/* ---- the selected background's settings --------------------------------------- */

static void on_set_row(lv_event_t *e) {
	int set = (int)(intptr_t)lv_event_get_user_data(e);
	np_look_t l;
	np_look_read(&l);
	const np_set_info_t *t = &np_sets[set];
	s.open = R_COUNT;
	s.set = set;
	open_slider(tr(t->name), t->lo, t->hi, l.set[set], t->def, set_value_text, on_set_value);
}

/* ---- profiles -------------------------------------------------------------- */

static void on_prof_choice(void *ud, int choice) {
	(void)ud;
	np_look_t l;
	char name[NP_PROF_NAME_MAX + 1];
	if (choice < 0 || !np_prof_get(s.prof, &l, name, sizeof name)) return;
	if (choice == 0) { /* Use */
		changed(&l);
		ui_toast("%s", name);
	} else { /* Delete */
		np_prof_delete(s.prof);
		refresh();
	}
}

static void on_prof_row(lv_event_t *e) {
	int i = (int)(intptr_t)lv_event_get_user_data(e);
	if (i == P_SAVE) {
		if (np_prof_count() >= NP_PROF_MAX) {
			ui_toast(tr("Delete a profile first"));
			return;
		}
		nav_go(SCR_NPPROF_NAME, 0);
		return;
	}
	np_look_t l;
	char name[NP_PROF_NAME_MAX + 1];
	if (!np_prof_get(i, &l, name, sizeof name)) return;
	s.prof = i;
	const sheet_row_t rows[2] = {{.kind = SHEET_ROW_ACTION, .text = tr("Use")}, {.kind = SHEET_ROW_ACTION, .text = tr("Delete"), .red = true}};
	sheet_open_rows(name, rows, 2, on_prof_choice, NULL);
}

/* A row of the profiles card: its name, and "In use" when it is the look now. */
static void prof_row(int i, const char *text, bool in_use, bool last) {
	lv_obj_t *r = kit_setting_row(s.profiles, text, last);
	lv_obj_add_event_cb(r, on_prof_row, LV_EVENT_CLICKED, (void *)(intptr_t)i);
	if (i == P_SAVE || in_use) style_text(lv_obj_get_child(r, 0), NULL, ROLE_ACCENT);
	if (!in_use) return;
	lv_obj_set_width(lv_obj_get_child(r, 0), CARD_W - 2 * KIT_MARGIN - TICK_D - VALUE_GAP);
	lv_obj_t *t = lv_obj_create(r);
	lv_obj_remove_style_all(t);
	lv_obj_set_size(t, TICK_D, TICK_D);
	lv_obj_set_style_radius(t, LV_RADIUS_CIRCLE, 0);
	style_bg(t, ROLE_ACCENT_FILL);
	lv_obj_remove_flag(t, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	lv_obj_center(kit_icon(t, &icons_r24, ICON_CHECK, ROLE_ON_ACCENT));
	lv_obj_align(t, LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
}

static void make_profiles(void) {
	lv_obj_clean(s.profiles);
	np_look_t now, l;
	np_look_read(&now);
	int n = np_prof_count();
	for (int i = 0; i < n; i++) {
		char name[NP_PROF_NAME_MAX + 1];
		if (np_prof_get(i, &l, name, sizeof name)) prof_row(i, name, np_look_equal(&l, &now), false);
	}
	prof_row(P_SAVE, tr("Save as profile\xe2\x80\xa6"), false, true);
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

static int32_t caret_width(void) {
	static int32_t w;
	if (!w) w = lv_text_get_width(ICON_CARET_RIGHT, (uint32_t)strlen(ICON_CARET_RIGHT), &icons_r24, 0);
	return w;
}

/* A choice row's value and caret, its name (the row's first child) as wide as its text, the value the rest. */
static lv_obj_t *add_value(lv_obj_t *r, const char *name) {
	int32_t right = KIT_MARGIN + caret_width() + VALUE_GAP, name_w = CARD_W - KIT_MARGIN - right;
	int32_t nw = lv_text_get_width(name, (uint32_t)strlen(name), type_body, 0);
	if (nw > name_w - VALUE_GAP - VALUE_MIN_W) nw = name_w - VALUE_GAP - VALUE_MIN_W;
	lv_obj_set_width(lv_obj_get_child(r, 0), nw);
	lv_obj_t *value = kit_label(r, type_secondary, ROLE_TEXT_DIM, name_w - nw - VALUE_GAP);
	lv_obj_set_style_text_align(value, LV_TEXT_ALIGN_RIGHT, 0);
	lv_obj_align(value, LV_ALIGN_RIGHT_MID, -right, 0);
	lv_obj_t *caret = kit_icon(r, &icons_r24, ICON_CARET_RIGHT, ROLE_TEXT_FAINT);
	lv_obj_align(caret, LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
	return value;
}

/* A row: its name, then a value and a caret (a choice sheet), or a switch. */
static void make_row(lv_obj_t *card, row_id_t id, bool last) {
	bool sw_row = id == R_REFLECTION || id == R_LYRICS;
	const char *nm = tr(names[id]);
	lv_obj_t *r = kit_setting_row(card, nm, last);
	lv_obj_add_event_cb(r, on_row, LV_EVENT_CLICKED, (void *)(intptr_t)id);
	s.name[id] = lv_obj_get_child(r, 0);
	if (sw_row) {
		int32_t name_w = CARD_W - 2 * KIT_MARGIN - SWITCH_W - VALUE_GAP;
		lv_obj_set_width(s.name[id], name_w);
		s.sw[id] = kit_switch(r);
		lv_obj_remove_flag(s.sw[id], LV_OBJ_FLAG_CLICKABLE); /* the row takes the tap */
		lv_obj_align(s.sw[id], LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
		return;
	}
	s.value[id] = add_value(r, nm);
}

/* Background, then the settings of the one selected (Plain and Cover colour have none). */
static void make_bg_card(const np_look_t *l) {
	lv_obj_clean(s.bg_card);
	int count = 0, at = 0;
	for (int i = 0; i < NP_SET_COUNT; i++) count += np_sets[i].bg == l->bg;
	make_row(s.bg_card, R_BG, count == 0);
	for (int i = 0; i < NP_SET_COUNT; i++) {
		if (np_sets[i].bg != l->bg) continue;
		const char *nm = tr(np_sets[i].name);
		lv_obj_t *r = kit_setting_row(s.bg_card, nm, ++at == count);
		lv_obj_add_event_cb(r, on_set_row, LV_EVENT_CLICKED, (void *)(intptr_t)i);
		char v[16];
		np_set_text((np_set_t)i, l->set[i], v, sizeof v);
		lv_label_set_text(add_value(r, nm), v);
	}
}

void npset_page_create(void) {
	lv_obj_t *root = nav_make_root();
	s.scr = (nav_screen_t){.root = root, .show = show, .scroll_y = scroll_y, .grouped = true};
	style_bg(root, ROLE_BG_GROUPED);
	lv_obj_t *header = nav_header(root, tr("Now Playing"), true);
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
	kit_large_title(spacer(col, KIT_LARGE_TITLE_H), tr("Now Playing"), 0);

	s.bg_card = section(col, tr("Background"));
	spacer(col, GROUP_GAP);
	lv_obj_t *card = section(col, tr("Over the background"));
	make_row(card, R_REFLECTION, false);
	make_row(card, R_POSITION, false);
	make_row(card, R_STRENGTH, false);
	make_row(card, R_FADE, false);
	make_row(card, R_LENGTH, true);
	spacer(col, GROUP_GAP);
	s.mini[1] = card = section(col, tr("Mini player"));
	s.mini[0] = lv_obj_get_child(col, lv_obj_get_index(card) - 1);
	make_row(card, R_MINI_STYLE, false);
	make_row(card, R_MINI_TRANS, true);
	s.mini[2] = spacer(col, GROUP_GAP);
	card = section(col, tr("Buttons"));
	make_row(card, R_LYRICS, true);
	spacer(col, GROUP_GAP);
	s.profiles = section(col, tr("Profiles"));
	spacer(col, GROUP_GAP);
	lv_obj_t *hint = kit_label(col, type_secondary, ROLE_TEXT_DIM, CARD_W - 2 * KIT_MARGIN);
	lv_label_set_long_mode(hint, LV_LABEL_LONG_MODE_WRAP);
	lv_obj_set_height(hint, LV_SIZE_CONTENT); /* (kit_label makes it one line high) */
	lv_label_set_text(hint, tr("Hold the format badge on Now Playing to switch between profiles."));
	nav_register(SCR_NPSET, &s.scr);
}
