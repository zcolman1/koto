#include "src/ui/scr_ambient.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "src/app/amblogic.h"
#include "src/core/lang.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/kit.h"
#include "src/ui/nav.h"
#include "src/ui/sheet.h"
#include "src/ui/style.h"
#include "src/ui/theme.h"
#include "src/ui/ui.h"

/* The grouped look of Settings (scr_sound.c). */
#define ROOT_H (800 - KIT_STATUS_H)
#define GROUP_H 48
#define LABEL_GAP 8
#define LABEL_X 40
#define GROUP_GAP 16
#define CARD_W 448
#define VALUE_GAP 10
#define VALUE_MIN_W 80
#define SWITCH_W 64
#define NOTE_GAP 8   /* from a card to the dim line under it */
#define EMPTY_PAD 24 /* above and below On the card's dim line, in its card */
#define NOISES 3
#define SOUND_NAME_W 96 /* a sound name's bytes, as ui_amb_state_t.name */

#define NOTE_SYNCED() tr("The volume keys change music and ambient together.")
#define NOTE_INDEPENDENT() tr("The volume keys change the music only.")

static const char *const mode_names[] = {TR_MARK("Synchronised"), TR_MARK("Independent")};

/* A row's id: the switch, the Volume choice, the level (Independent's step), then sound i at R_SOUND + i. */
enum { R_ON, R_MODE, R_LEVEL, R_SOUND };

static struct {
	nav_screen_t scr;
	lv_obj_t *col; /* the scrolling column */
	lv_obj_t *on_name, *on_value, *sw;       /* the Ambient row */
	lv_obj_t *mode_name, *mode_value;        /* the Volume row: Synchronised or Independent */
	lv_obj_t *level_name, *level_value;      /* Synchronised's Level row, Independent's Volume */
	lv_obj_t *note;                          /* the dim line under the card */
	lv_obj_t *files;                         /* On the card's card, built again when the list changes */
	lv_obj_t *sound[NOISES + AMB_MAX_FILES]; /* each sound's name */
	int nfiles;
	char names[AMB_MAX_FILES][SOUND_NAME_W]; /* the files as On the card shows them */
	char level[24];
} s;

static void get(ui_amb_state_t *st) {
	const ui_actions_t *a = ui_actions();
	memset(st, 0, sizeof *st);
	st->available = true;
	st->level_db = AMB_LEVEL_DEFAULT;
	st->step = AMB_STEP_FALLBACK;
	st->current = -1;
	if (a && a->amb_state) a->amb_state(st);
}

/* "-18 dB" with U+2212 as the minus; "0 dB"; "+6 dB". */
static void level_text(int db, char *out, size_t n) {
	if (db < 0) snprintf(out, n, "\xe2\x88\x92%d dB", -db);
	else snprintf(out, n, db > 0 ? "+%d dB" : "%d dB", db);
}

/* Independent's step, as the volume shows it: "12". */
static void step_text(int step, char *out, size_t n) {
	snprintf(out, n, "%d", step);
}

static void refresh(void) {
	ui_amb_state_t st;
	get(&st);
	lv_obj_set_state(s.sw, LV_STATE_CHECKED, st.on);
	lv_obj_set_state(s.sw, LV_STATE_DISABLED, !st.available);
	lv_label_set_text(s.on_value, st.available ? "" : tr("Not in DAC mode"));
	lv_label_set_text(s.mode_value, tr(mode_names[st.independent]));
	lv_label_set_text(s.level_name, st.independent ? tr("Volume") : tr("Level"));
	if (st.independent) step_text(st.step, s.level, sizeof s.level);
	else level_text(st.level_db, s.level, sizeof s.level);
	lv_label_set_text(s.level_value, s.level);
	lv_label_set_text(s.note, st.independent ? NOTE_INDEPENDENT() : NOTE_SYNCED());
	role_t name = st.available ? ROLE_TEXT : ROLE_TEXT_FAINT, value = st.available ? ROLE_TEXT_DIM : ROLE_TEXT_FAINT;
	style_text(s.on_name, NULL, name);
	style_text(s.mode_name, NULL, name);
	style_text(s.mode_value, NULL, value);
	style_text(s.level_name, NULL, name);
	style_text(s.level_value, NULL, value);
	/* Dimmed, a row takes no press either: it does nothing. */
	lv_obj_t *const tops[] = {s.on_name, s.mode_name, s.level_name};
	for (size_t i = 0; i < sizeof tops / sizeof tops[0]; i++)
		lv_obj_set_flag(lv_obj_get_parent(tops[i]), LV_OBJ_FLAG_CLICKABLE, st.available);
	for (int i = 0; i < NOISES + s.nfiles; i++) {
		style_text(s.sound[i], NULL, !st.available ? ROLE_TEXT_FAINT : i == st.current ? ROLE_ACCENT : ROLE_TEXT);
		lv_obj_set_flag(lv_obj_get_parent(s.sound[i]), LV_OBJ_FLAG_CLICKABLE, st.available);
	}
}

void ambient_page_changed(void) {
	if (!s.scr.root || nav_current_id() != SCR_AMBIENT || lv_obj_has_flag(s.scr.root, LV_OBJ_FLAG_HIDDEN)) return;
	refresh();
}

/* ---- the rows -------------------------------------------------------------- */

/* Each step applies at once and is saved shortly after the last (amb_set_level, amb_set_volume); ui_ambient_changed
 * refreshes the page. */
static void on_level(int db) {
	const ui_actions_t *a = ui_actions();
	if (a && a->amb_set_level) a->amb_set_level(db);
}

static void on_step(int step) {
	const ui_actions_t *a = ui_actions();
	if (a && a->amb_set_volume) a->amb_set_volume(step);
}

static void mode_chosen(void *ud, int choice) {
	(void)ud;
	const ui_actions_t *a = ui_actions();
	if (choice < 0 || choice > 1 || !a || !a->amb_set_volume_mode) return;
	a->amb_set_volume_mode(choice == 1);
}

/* Taps are ignored in a DAC mode: the rows are dimmed. */
static void on_row(lv_event_t *e) {
	int id = (int)(intptr_t)lv_event_get_user_data(e);
	const ui_actions_t *a = ui_actions();
	ui_amb_state_t st;
	get(&st);
	if (!st.available || !a) return;
	if (id == R_ON) {
		if (a->amb_set_on) a->amb_set_on(!st.on);
	} else if (id == R_MODE) {
		sheet_row_t rows[2];
		for (int i = 0; i < 2; i++)
			rows[i] = (sheet_row_t){.kind = SHEET_ROW_CHECK, .text = tr(mode_names[i]), .checked = i == st.independent};
		sheet_open_rows(tr("Volume"), rows, 2, mode_chosen, NULL);
	} else if (id == R_LEVEL && st.independent) {
		sheet_open_value(tr("Volume"), 0, 100, st.step, 0, step_text, on_step);
	} else if (id == R_LEVEL) {
		sheet_set_value_reset(AMB_LEVEL_DEFAULT);
		sheet_open_value(tr("Level"), AMB_LEVEL_MIN, AMB_LEVEL_MAX, st.level_db, AMB_LEVEL_MIN, level_text, on_level);
	} else if (a->amb_choose) {
		a->amb_choose(id - R_SOUND);
	}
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

/* Dim text in type_secondary, wrapped at w, at x in a box as tall as it (with pad above and below). */
static lv_obj_t *dim_text(lv_obj_t *parent, const char *text, int32_t box_w, int32_t x, int32_t pad) {
	lv_obj_t *g = lv_obj_create(parent);
	lv_obj_remove_style_all(g);
	lv_obj_set_size(g, box_w, LV_SIZE_CONTENT);
	lv_obj_set_style_pad_top(g, pad, 0);
	lv_obj_set_style_pad_bottom(g, pad, 0);
	lv_obj_remove_flag(g, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	lv_obj_t *l = lv_label_create(g);
	style_text(l, type_secondary, ROLE_TEXT_DIM);
	lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
	lv_obj_set_width(l, box_w - 2 * x);
	lv_obj_set_x(l, x);
	lv_label_set_text(l, text);
	return g;
}

/* A sound's row: its name, the whole row the tap. */
static void sound_row(lv_obj_t *card, int i, const char *name, bool last) {
	lv_obj_t *r = kit_setting_row(card, name, last);
	lv_obj_add_event_cb(r, on_row, LV_EVENT_CLICKED, (void *)(intptr_t)(R_SOUND + i));
	s.sound[i] = lv_obj_get_child(r, 0);
}

/* On the card's rows, or the dim line when there are none. */
static void build_files(void) {
	lv_obj_clean(s.files);
	if (!s.nfiles) {
		dim_text(s.files, tr("Add sounds to the Ambient folder on the card"), CARD_W, KIT_MARGIN, EMPTY_PAD);
		return;
	}
	for (int k = 0; k < s.nfiles; k++) sound_row(s.files, NOISES + k, s.names[k], k == s.nfiles - 1);
}

/* The folder read again; On the card built again when its list changed. */
static void load_files(void) {
	const ui_actions_t *a = ui_actions();
	int n = (a && a->amb_refresh ? a->amb_refresh() : NOISES) - NOISES;
	if (n < 0) n = 0;
	if (n > AMB_MAX_FILES) n = AMB_MAX_FILES;
	bool same = n == s.nfiles;
	for (int k = 0; k < n; k++) {
		char name[SOUND_NAME_W] = "";
		if (a && a->amb_name) a->amb_name(NOISES + k, name, sizeof name);
		if (strcmp(name, s.names[k]) != 0) {
			same = false;
			snprintf(s.names[k], sizeof s.names[k], "%s", name);
		}
	}
	s.nfiles = n;
	if (!same) build_files();
}

/* ---- the page -------------------------------------------------------------- */

static void show(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	load_files();
	refresh();
	lv_obj_update_layout(s.col);
	lv_obj_scroll_to_y(s.col, scroll_y, LV_ANIM_OFF);
}

static int32_t scroll_y(void) {
	return lv_obj_get_scroll_y(s.col);
}

/* A row with a value and a caret at its right (as Settings' rows): its name's label and the value's. */
static lv_obj_t *value_row(lv_obj_t *card, const char *name, int id, bool last, lv_obj_t **value) {
	int32_t caret_w = lv_text_get_width(ICON_CARET_RIGHT, (uint32_t)strlen(ICON_CARET_RIGHT), &icons_r24, 0);
	lv_obj_t *r = kit_setting_row(card, name, last);
	lv_obj_add_event_cb(r, on_row, LV_EVENT_CLICKED, (void *)(intptr_t)id);
	int32_t right = KIT_MARGIN + caret_w + VALUE_GAP;
	int32_t nw = lv_text_get_width(tr("Volume"), (uint32_t)strlen(tr("Volume")), type_body, 0); /* the wider of the names */
	int32_t nl = lv_text_get_width(tr("Level"), (uint32_t)strlen(tr("Level")), type_body, 0);
	if (nl > nw) nw = nl;
	if (nw > CARD_W - KIT_MARGIN - right - VALUE_GAP - VALUE_MIN_W)
		nw = CARD_W - KIT_MARGIN - right - VALUE_GAP - VALUE_MIN_W;
	lv_obj_t *n = lv_obj_get_child(r, 0);
	lv_obj_set_width(n, nw);
	*value = kit_label(r, type_secondary, ROLE_TEXT_DIM, CARD_W - KIT_MARGIN - right - nw - VALUE_GAP);
	lv_obj_set_style_text_align(*value, LV_TEXT_ALIGN_RIGHT, 0);
	lv_obj_align(*value, LV_ALIGN_RIGHT_MID, -right, 0);
	lv_obj_t *c = kit_icon(r, &icons_r24, ICON_CARET_RIGHT, ROLE_TEXT_FAINT);
	lv_obj_align(c, LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
	return n;
}

/* The Ambient row (a switch, "Not in DAC mode" left of it), the Volume row (Synchronised or Independent) and the
 * Level row (Independent's Volume), each a value and a caret. */
static void make_top(lv_obj_t *card) {
	lv_obj_t *r = kit_setting_row(card, tr("Ambient"), false);
	lv_obj_add_event_cb(r, on_row, LV_EVENT_CLICKED, (void *)(intptr_t)R_ON);
	int32_t right = KIT_MARGIN + SWITCH_W + VALUE_GAP;
	int32_t nw = lv_text_get_width(tr("Ambient"), (uint32_t)strlen(tr("Ambient")), type_body, 0);
	s.on_name = lv_obj_get_child(r, 0);
	lv_obj_set_width(s.on_name, nw);
	s.sw = kit_switch(r);
	lv_obj_remove_flag(s.sw, LV_OBJ_FLAG_CLICKABLE); /* the row takes the tap */
	lv_obj_align(s.sw, LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
	s.on_value = kit_label(r, type_secondary, ROLE_TEXT_FAINT, CARD_W - KIT_MARGIN - right - nw - VALUE_GAP);
	lv_obj_set_style_text_align(s.on_value, LV_TEXT_ALIGN_RIGHT, 0);
	lv_obj_align(s.on_value, LV_ALIGN_RIGHT_MID, -right, 0);

	s.mode_name = value_row(card, tr("Volume"), R_MODE, false, &s.mode_value);
	s.level_name = value_row(card, tr("Level"), R_LEVEL, true, &s.level_value);
}

void ambient_page_create(void) {
	static const char *const noises[NOISES] = {TR_MARK("White noise"), TR_MARK("Pink noise"), TR_MARK("Brown noise")};
	lv_obj_t *root = nav_make_root();
	s.scr = (nav_screen_t){.root = root, .show = show, .scroll_y = scroll_y, .grouped = true};
	style_bg(root, ROLE_BG_GROUPED);
	lv_obj_t *header = nav_header(root, tr("Ambient"), true);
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
	kit_large_title(spacer(col, KIT_LARGE_TITLE_H), tr("Ambient"), 0);

	spacer(col, GROUP_H / 2);
	make_top(kit_card_group(col));
	s.note = lv_obj_get_child(dim_text(col, NOTE_SYNCED(), 480, LABEL_X, NOTE_GAP), 0);
	lv_obj_t *card = section(col, tr("Built in"));
	for (int i = 0; i < NOISES; i++) sound_row(card, i, tr(noises[i]), i == NOISES - 1);
	spacer(col, GROUP_GAP);
	s.files = section(col, tr("On the card"));
	build_files();
	nav_register(SCR_AMBIENT, &s.scr);
}
