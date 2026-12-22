#include "src/ui/scr_eqedit.h"

#include <stdio.h>
#include <string.h>

#include "src/core/lang.h"
#include "src/engine/dsp.h"
#include "src/ui/eqcurve.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/keyboard.h"
#include "src/ui/kit.h"
#include "src/ui/nav.h"
#include "src/ui/sheet.h"
#include "src/ui/style.h"
#include "src/ui/theme.h"
#include "src/ui/ui.h"

/* The grouped look of the Sound page (scr_sound.c). */
#define ROOT_H (800 - KIT_STATUS_H)
#define GROUP_GAP 16
#define CURVE_TOP 16 /* from the bar to the curve */
#define CARD_W 448
#define VALUE_GAP 10
#define VALUE_MIN_W 120
#define LINE_GAP 2   /* a filter row: its two lines apart */
#define DOT 6        /* the bar's ⋯: three dots DOT_STEP apart */
#define DOT_STEP 12
/* The rename layer (scr_wifijoin.c's field), in the root's coordinates; the keyboard takes y 470-800. */
#define FIELD_X 16
#define FIELD_Y (KIT_TOPBAR_H + 48)
#define FIELD_W 448
#define FIELD_H 64
#define FIELD_R 14
#define FIELD_PAD 18
#define FIELD_EDGE 1 /* its outline, which counts as padding */
#define LABEL_X 40

#define MIDDOT " \xc2\xb7 " /* " · " */

static const char *const type_names[3] = {TR_MARK("Peak"), TR_MARK("Low shelf"), TR_MARK("High shelf")};

/* ---- shared ---------------------------------------------------------------- */

static const ui_actions_t *acts(void) {
	return ui_actions();
}

/* The setting's list entry (name, kind); false when there is none. */
static bool lookup(int id, ui_eq_item_t *out) {
	static ui_eq_item_t items[UI_EQ_MAX];
	const ui_actions_t *a = acts();
	size_t n = a && a->eq_list ? a->eq_list(items, UI_EQ_MAX) : 0;
	for (size_t i = 0; i < n; i++) {
		if (items[i].id != id) continue;
		*out = items[i];
		return true;
	}
	return false;
}

/* The setting's bands, or the neutral ones (a setting that is gone shows them, and edits nothing). */
static bool load(int id, dsp_eq_settings_t *eq) {
	const ui_actions_t *a = acts();
	if (a && a->eq_get && a->eq_get(id, eq)) return true;
	*eq = dsp_eq_neutral();
	return false;
}

static void edit(int id, const dsp_eq_settings_t *eq) {
	const ui_actions_t *a = acts();
	if (a && a->eq_edit) a->eq_edit(id, eq);
}

static int clampi(int v, int lo, int hi) {
	return v < lo ? lo : v > hi ? hi : v;
}

static lv_obj_t *spacer(lv_obj_t *col, int32_t h) {
	lv_obj_t *g = lv_obj_create(col);
	lv_obj_remove_style_all(g);
	lv_obj_set_size(g, 480, h);
	lv_obj_remove_flag(g, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	return g;
}

/* A grouped page: the root, its bar and a scrolling column holding the curve, which it returns in *curve. */
static lv_obj_t *make_page(nav_screen_t *scr, lv_obj_t **header, lv_obj_t **curve) {
	lv_obj_t *root = nav_make_root();
	scr->root = root;
	scr->grouped = true;
	style_bg(root, ROLE_BG_GROUPED);
	*header = nav_header(root, "", true);
	lv_obj_t *col = lv_obj_create(root);
	lv_obj_remove_style_all(col);
	lv_obj_set_pos(col, 0, KIT_TOPBAR_H);
	lv_obj_set_size(col, 480, ROOT_H - KIT_TOPBAR_H);
	kit_bottom_inset(col); /* the last row scrolls clear of the mini player */
	lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(col, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_add_flag(col, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_scroll_dir(col, LV_DIR_VER);
	nav_header_track(*header, col);
	spacer(col, CURVE_TOP);
	*curve = eqcurve_create(col);
	spacer(col, GROUP_GAP);
	return col;
}

/* A row with its name, then a value label (returned) and a caret. */
static lv_obj_t *value_row(lv_obj_t *card, const char *name, bool last, lv_event_cb_t cb, void *ud) {
	static int32_t caret_w;
	if (!caret_w) caret_w = lv_text_get_width(ICON_CARET_RIGHT, (uint32_t)strlen(ICON_CARET_RIGHT), &icons_r24, 0);
	lv_obj_t *r = kit_setting_row(card, name, last);
	lv_obj_add_event_cb(r, cb, LV_EVENT_CLICKED, ud);
	int32_t right = KIT_MARGIN + caret_w + VALUE_GAP;
	int32_t room = CARD_W - KIT_MARGIN - right;
	int32_t nw = lv_text_get_width(name, (uint32_t)strlen(name), type_body, 0);
	if (nw > room - VALUE_GAP - VALUE_MIN_W) nw = room - VALUE_GAP - VALUE_MIN_W;
	lv_obj_set_width(lv_obj_get_child(r, 0), nw);
	lv_obj_t *v = kit_label(r, type_secondary, ROLE_TEXT_DIM, room - nw - VALUE_GAP);
	lv_obj_set_style_text_align(v, LV_TEXT_ALIGN_RIGHT, 0);
	lv_obj_align(v, LV_ALIGN_RIGHT_MID, -right, 0);
	lv_obj_t *c = kit_icon(r, &icons_r24, ICON_CARET_RIGHT, ROLE_TEXT_FAINT);
	lv_obj_align(c, LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
	return v;
}

/* ---- the editor (SCR_EQ_EDIT) ---------------------------------------------- */

static struct {
	nav_screen_t scr;
	lv_obj_t *header, *col, *curve;
	lv_obj_t *graphic, *reset, *param; /* the graphic bands' card, Reset to flat's, the filters' */
	lv_obj_t *gain[DSP_EQ_BANDS];      /* the graphic rows' values */
	lv_obj_t *ftitle[DSP_EQ_BANDS], *fline[DSP_EQ_BANDS]; /* the filter rows' two lines */
	lv_obj_t *rename, *ta;             /* the rename layer and its field */
	keyboard_t *kb;
	int id;
	bool known, graphic_kind;
	char name[UI_EQ_NAME_MAX + 1];
	dsp_eq_settings_t eq;
	int band; /* the graphic band whose sheet is open */
} ed;

static void editor_refresh(void) {
	char t[96], g[64], hz[64], q[64];
	for (int i = 0; i < DSP_EQ_BANDS; i++) {
		const dsp_eq_band_t *b = &ed.eq.bands[i];
		eq_fmt_gain(b->gain_tdb, g, sizeof g);
		if (ed.graphic_kind) {
			lv_label_set_text(ed.gain[i], g);
			continue;
		}
		eq_fmt_hz(b->hz, hz, sizeof hz);
		eq_fmt_q(b->q_x100, q, sizeof q);
		snprintf(t, sizeof t, "%d" MIDDOT "%s" MIDDOT "%s", i + 1, tr(type_names[clampi((int)b->type, 0, 2)]), hz);
		lv_label_set_text(ed.ftitle[i], t);
		snprintf(t, sizeof t, "%s" MIDDOT, g);
		/* TR: the filter's Q factor (quality), e.g. "Q 0.70"; %s is the number */
		snprintf(t + strlen(t), sizeof t - strlen(t), tr("Q %s"), q);
		lv_label_set_text(ed.fline[i], t);
		style_text(ed.ftitle[i], NULL, b->enabled ? ROLE_TEXT : ROLE_TEXT_FAINT);
		style_text(ed.fline[i], NULL, b->enabled ? ROLE_TEXT_DIM : ROLE_TEXT_FAINT);
	}
	eqcurve_set(ed.curve, &ed.eq);
}

static void editor_apply(void) {
	if (ed.known) edit(ed.id, &ed.eq);
	editor_refresh();
}

/* The graphic slider sheet: half dB, -12..+12, as tenths. */
static void band_text(int v, char *buf, size_t n) {
	eq_fmt_gain(v * 5, buf, n);
}

static void band_changed(int v) {
	ed.eq.bands[ed.band].gain_tdb = (int16_t)(clampi(v, -24, 24) * 5);
	editor_apply();
}

static void on_band(lv_event_t *e) {
	int i = (int)(intptr_t)lv_event_get_user_data(e);
	if (!ed.known) return;
	char title[24];
	eq_fmt_hz(ed.eq.bands[i].hz, title, sizeof title);
	ed.band = i;
	static const sheet_value_opts_t typed = {.keypad = 2, .unit = "dB"}; /* half dB */
	sheet_set_value_reset(0);
	sheet_open_value_ex(title, -24, 24, clampi(ed.eq.bands[i].gain_tdb / 5, -24, 24), 0, &typed, band_text, band_changed);
}

static void on_reset(lv_event_t *e) {
	(void)e;
	if (!ed.known) return;
	for (int i = 0; i < DSP_EQ_BANDS; i++) ed.eq.bands[i].gain_tdb = 0;
	editor_apply();
}

static void on_filter(lv_event_t *e) {
	int slot = (int)(intptr_t)lv_event_get_user_data(e);
	if (ed.known) nav_go(SCR_EQ_FILTER, EQEDIT_FILTER_ARG(ed.id, slot));
}

/* -- rename -- */

static bool renaming(void) {
	return ed.rename && !lv_obj_has_flag(ed.rename, LV_OBJ_FLAG_HIDDEN);
}

static void rename_close(void) {
	if (!renaming()) return;
	lv_obj_add_flag(ed.rename, LV_OBJ_FLAG_HIDDEN);
	keyboard_show(ed.kb, false);
	lv_obj_remove_state(ed.ta, LV_STATE_FOCUSED);
}

/* Empty or only whitespace: not a name. */
static bool blank(const char *s) {
	while (*s == ' ' || *s == '\t') s++;
	return *s == '\0';
}

static void rename_sync(void) {
	keyboard_set_action_enabled(ed.kb, !blank(lv_textarea_get_text(ed.ta)));
}

static void on_name_changed(lv_event_t *e) {
	(void)e;
	rename_sync();
}

static void on_done(void *ud) {
	(void)ud;
	const char *name = lv_textarea_get_text(ed.ta);
	const ui_actions_t *a = acts();
	if (blank(name) || !a || !a->eq_rename) return; /* empty: nothing */
	if (!a->eq_rename(ed.id, name)) {
		ui_toast(tr("That name is taken"));
		return;
	}
	ui_eq_item_t it;
	if (lookup(ed.id, &it)) snprintf(ed.name, sizeof ed.name, "%s", it.name);
	nav_header_set_title(ed.header, ed.name);
	rename_close();
}

static void rename_open(void) {
	lv_textarea_set_text(ed.ta, ed.name);
	lv_obj_remove_flag(ed.rename, LV_OBJ_FLAG_HIDDEN);
	keyboard_set_page(ed.kb, KBD_PAGE_LETTERS);
	keyboard_show(ed.kb, true);
	lv_obj_add_state(ed.ta, LV_STATE_FOCUSED);
	rename_sync();
}

static void make_rename(lv_obj_t *root) {
	ed.rename = lv_obj_create(root);
	lv_obj_remove_style_all(ed.rename);
	lv_obj_set_pos(ed.rename, 0, KIT_TOPBAR_H);
	lv_obj_set_size(ed.rename, 480, ROOT_H - KIT_TOPBAR_H);
	style_bg(ed.rename, ROLE_BG_GROUPED);
	lv_obj_remove_flag(ed.rename, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(ed.rename, LV_OBJ_FLAG_CLICKABLE); /* the page under it takes no taps */
	kit_section_label(ed.rename, tr("Name"), LABEL_X, FIELD_Y - KIT_TOPBAR_H - lv_font_get_line_height(type_caption) - 8);

	ed.ta = lv_textarea_create(ed.rename);
	lv_obj_set_pos(ed.ta, FIELD_X, FIELD_Y - KIT_TOPBAR_H);
	lv_obj_set_size(ed.ta, FIELD_W, FIELD_H);
	lv_textarea_set_one_line(ed.ta, true);
	lv_textarea_set_max_length(ed.ta, UI_EQ_NAME_MAX); /* the store cuts at 40 bytes, at a character */
	style_text(ed.ta, type_body, ROLE_TEXT);
	style_bg(ed.ta, ROLE_CARD);
	style_apply(ed.ta, PROP_BORDER, ROLE_SEP_CARD, 0);
	style_apply(ed.ta, PROP_BORDER, ROLE_SEP_CARD, LV_STATE_FOCUSED);
	lv_obj_set_style_radius(ed.ta, FIELD_R, 0);
	lv_obj_set_style_border_width(ed.ta, FIELD_EDGE, 0);
	lv_obj_set_style_border_width(ed.ta, FIELD_EDGE, LV_STATE_FOCUSED);
	lv_obj_set_style_outline_width(ed.ta, 0, LV_STATE_FOCUS_KEY);
	lv_obj_set_style_pad_hor(ed.ta, FIELD_PAD - FIELD_EDGE, 0);
	lv_obj_set_style_pad_ver(ed.ta, (FIELD_H - lv_font_get_line_height(type_body)) / 2 - FIELD_EDGE, 0);
	lv_obj_set_scrollbar_mode(ed.ta, LV_SCROLLBAR_MODE_OFF);
	style_apply(ed.ta, PROP_BORDER, ROLE_ACCENT, LV_PART_CURSOR | LV_STATE_FOCUSED);
	lv_obj_set_style_border_width(ed.ta, 2, LV_PART_CURSOR | LV_STATE_FOCUSED);
	/* A steady cursor: a blinking one is an endless animation, which keeps the main loop waking. */
	lv_obj_set_style_anim_duration(ed.ta, 0, LV_PART_CURSOR | LV_STATE_FOCUSED);
	lv_obj_remove_flag(ed.ta, LV_OBJ_FLAG_SCROLL_ON_FOCUS);
	lv_obj_add_event_cb(ed.ta, on_name_changed, LV_EVENT_VALUE_CHANGED, NULL);

	ed.kb = keyboard_create(root, ed.ta, tr("Done"), on_done, NULL);
	keyboard_show(ed.kb, false);
	lv_obj_add_flag(ed.rename, LV_OBJ_FLAG_HIDDEN);
}

/* -- the ⋯ sheet -- */

static void on_delete_choice(void *ud, int choice) {
	(void)ud;
	const ui_actions_t *a = acts();
	if (choice != 0 || !ed.known || !a || !a->eq_delete) return;
	a->eq_delete(ed.id);
	ed.known = false;
	nav_back(); /* to the Equalizer page */
}

static void on_more_choice(void *ud, int choice) {
	(void)ud;
	const ui_actions_t *a = acts();
	if (!ed.known || !a) return;
	if (choice == 0) {
		rename_open();
	} else if (choice == 1 && a->eq_duplicate) {
		int id = a->eq_duplicate(ed.id); /* -1 is toasted */
		if (id < 0) return;
		nav_back(); /* the copy's editor in this one's place: back from it is the Equalizer page */
		nav_go(SCR_EQ_EDIT, id);
	} else if (choice == 2) {
		const char *const options[] = {tr("Delete"), tr("Cancel")};
		char title[UI_EQ_NAME_MAX + 64];
		/* TR: the title of the confirmation; %s is the name of an EQ setting */
		snprintf(title, sizeof title, tr("Delete %s?"), ed.name);
		sheet_open(title, options, 2, on_delete_choice, NULL);
	}
}

static void on_more(lv_event_t *e) {
	if (!ed.known || renaming()) return;
	sheet_pop_from(lv_event_get_current_target_obj(e));
	const char *const options[] = {tr("Rename"), tr("Duplicate"), tr("Delete")};
	sheet_open(ed.name, options, 3, on_more_choice, NULL);
}

/* The bar's ⋯ (no such glyph in the icon fonts): three dots in a bar target, in the header buttons' colour. */
static void make_more(lv_obj_t *header) {
	nav_header_set_right(header, KIT_BAR_TARGET);
	lv_obj_t *b = kit_icon_button(header, "", 480 - KIT_BAR_TARGET, 0, on_more, NULL);
	for (int i = -1; i <= 1; i++) {
		lv_obj_t *d = lv_obj_create(b);
		lv_obj_remove_style_all(d);
		lv_obj_set_size(d, DOT, DOT);
		lv_obj_set_style_radius(d, LV_RADIUS_CIRCLE, 0);
		style_bg(d, ROLE_HEADER);
		lv_obj_remove_flag(d, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
		lv_obj_align(d, LV_ALIGN_CENTER, i * DOT_STEP, 0);
	}
}

/* -- the page -- */

static void editor_show(intptr_t arg, int32_t scroll_y) {
	rename_close();
	ed.id = (int)arg;
	ui_eq_item_t it = {.graphic = true};
	ed.known = lookup(ed.id, &it) && load(ed.id, &ed.eq);
	if (!ed.known) {
		ed.eq = dsp_eq_neutral();
		it.name[0] = '\0';
	}
	snprintf(ed.name, sizeof ed.name, "%s", it.name);
	ed.graphic_kind = it.graphic;
	nav_header_set_title(ed.header, ed.name);
	lv_obj_set_flag(ed.graphic, LV_OBJ_FLAG_HIDDEN, !ed.graphic_kind);
	lv_obj_set_flag(ed.reset, LV_OBJ_FLAG_HIDDEN, !ed.graphic_kind);
	lv_obj_set_flag(ed.param, LV_OBJ_FLAG_HIDDEN, ed.graphic_kind);
	editor_refresh();
	lv_obj_update_layout(ed.col);
	lv_obj_scroll_to_y(ed.col, scroll_y, LV_ANIM_OFF);
}

static int32_t editor_scroll_y(void) {
	return lv_obj_get_scroll_y(ed.col);
}

static bool editor_up(void) {
	if (!renaming()) return false;
	rename_close(); /* back closes the keyboard first */
	return true;
}

static void editor_hide(void) {
	rename_close();
}

static bool editor_owns_touch(int32_t x, int32_t y) {
	return renaming() && keyboard_owns_touch(ed.kb, x, y);
}

static void make_editor(void) {
	ed.scr = (nav_screen_t){.show = editor_show, .scroll_y = editor_scroll_y, .up = editor_up, .hide = editor_hide,
		.owns_touch = editor_owns_touch};
	ed.col = make_page(&ed.scr, &ed.header, &ed.curve);
	make_more(ed.header);

	/* Graphic: the ten fixed bands, then Reset to flat. */
	dsp_eq_settings_t n = dsp_eq_neutral();
	ed.graphic = kit_card_group(ed.col);
	for (int i = 0; i < DSP_EQ_BANDS; i++) {
		char hz[24];
		eq_fmt_hz(n.bands[i].hz, hz, sizeof hz);
		ed.gain[i] = value_row(ed.graphic, hz, i == DSP_EQ_BANDS - 1, on_band, (void *)(intptr_t)i);
	}
	ed.reset = lv_obj_create(ed.col); /* a gap, then the row's card, hidden together */
	lv_obj_remove_style_all(ed.reset);
	lv_obj_set_size(ed.reset, 480, LV_SIZE_CONTENT);
	lv_obj_remove_flag(ed.reset, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_style_pad_top(ed.reset, GROUP_GAP, 0);
	lv_obj_t *card = kit_card_group(ed.reset);
	lv_obj_t *r = kit_setting_row(card, tr("Reset to flat"), true);
	style_text(lv_obj_get_child(r, 0), NULL, ROLE_ACCENT);
	lv_obj_add_event_cb(r, on_reset, LV_EVENT_CLICKED, NULL);

	/* Parametric: ten filter rows, "1 · Peak · 105 Hz" over "+5.5 dB · Q 0.70". */
	ed.param = kit_card_group(ed.col);
	int32_t lh1 = lv_font_get_line_height(type_body), lh2 = lv_font_get_line_height(type_secondary);
	int32_t y0 = (KIT_ROW_TEXT_H - lh1 - LINE_GAP - lh2) / 2;
	for (int i = 0; i < DSP_EQ_BANDS; i++) {
		lv_obj_t *row = kit_setting_row(ed.param, "", i == DSP_EQ_BANDS - 1);
		lv_obj_add_event_cb(row, on_filter, LV_EVENT_CLICKED, (void *)(intptr_t)i);
		int32_t w = CARD_W - 2 * KIT_MARGIN - 24 - VALUE_GAP; /* clear of the caret */
		ed.ftitle[i] = lv_obj_get_child(row, 0);
		lv_obj_set_width(ed.ftitle[i], w);
		lv_obj_set_pos(ed.ftitle[i], KIT_MARGIN, y0);
		ed.fline[i] = kit_label(row, type_secondary, ROLE_TEXT_DIM, w);
		lv_obj_set_pos(ed.fline[i], KIT_MARGIN, y0 + lh1 + LINE_GAP);
		lv_obj_t *c = kit_icon(row, &icons_r24, ICON_CARET_RIGHT, ROLE_TEXT_FAINT);
		lv_obj_align(c, LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
	}

	make_rename(ed.scr.root);
	nav_register(SCR_EQ_EDIT, &ed.scr);
}

/* ---- the filter page (SCR_EQ_FILTER) --------------------------------------- */

typedef enum { F_ON, F_TYPE, F_FREQ, F_GAIN, F_Q, F_COUNT } frow_t;

static struct {
	nav_screen_t scr;
	lv_obj_t *header, *col, *curve, *sw;
	lv_obj_t *value[F_COUNT];
	int id, slot;
	bool known;
	dsp_eq_settings_t eq;
} fp;

static dsp_eq_band_t *fband(void) {
	return &fp.eq.bands[fp.slot];
}

static void filter_refresh(void) {
	const dsp_eq_band_t *b = fband();
	char t[64];
	lv_obj_set_state(fp.sw, LV_STATE_CHECKED, b->enabled);
	lv_label_set_text(fp.value[F_TYPE], tr(type_names[clampi((int)b->type, 0, 2)]));
	eq_fmt_hz(b->hz, t, sizeof t);
	lv_label_set_text(fp.value[F_FREQ], t);
	eq_fmt_gain(b->gain_tdb, t, sizeof t);
	lv_label_set_text(fp.value[F_GAIN], t);
	eq_fmt_q(b->q_x100, t, sizeof t);
	lv_label_set_text(fp.value[F_Q], t);
	eqcurve_set(fp.curve, &fp.eq);
}

static void filter_apply(void) {
	if (fp.known) edit(fp.id, &fp.eq);
	filter_refresh();
}

static void hz_text(int v, char *buf, size_t n) {
	eq_fmt_hz(v, buf, n);
}

static void gain_text(int v, char *buf, size_t n) {
	eq_fmt_gain(v, buf, n);
}

static void q_text(int v, char *buf, size_t n) {
	eq_fmt_q(v, buf, n);
}

static void hz_changed(int v) {
	fband()->hz = (uint16_t)clampi(v, 20, 20000);
	filter_apply();
}

static void gain_changed(int v) {
	fband()->gain_tdb = (int16_t)clampi(v, -120, 120);
	filter_apply();
}

static void q_changed(int v) {
	fband()->q_x100 = (uint16_t)clampi(v, 10, 1000);
	filter_apply();
}

static void on_type(void *ud, int choice) {
	(void)ud;
	if (choice < 0 || choice > 2) return; /* closed: as it was */
	fband()->type = (dsp_eq_type_t)choice;
	filter_apply();
}

static void on_frow(lv_event_t *e) {
	frow_t row = (frow_t)(intptr_t)lv_event_get_user_data(e);
	if (!fp.known) return;
	dsp_eq_band_t *b = fband();
	/* Each with typed entry, in the units shown: Hz, dB (tenths), Q (hundredths). */
	static const sheet_value_opts_t freq = {.log = true, .grow = true, .keypad = 1, .unit = "Hz"},
		gain = {.grow = true, .keypad = 10, .unit = "dB"}, q = {.log = true, .grow = true, .keypad = 100};
	switch (row) {
	case F_ON:
		b->enabled = !b->enabled;
		filter_apply();
		break;
	case F_TYPE: {
		sheet_row_t rows[3];
		for (int i = 0; i < 3; i++)
			rows[i] = (sheet_row_t){.kind = SHEET_ROW_CHECK, .text = tr(type_names[i]), .checked = i == (int)b->type};
		sheet_open_rows(tr("Type"), rows, 3, on_type, NULL);
		break;
	}
	case F_FREQ:
		sheet_open_value_ex(tr("Frequency"), 20, 20000, b->hz, 20, &freq, hz_text, hz_changed);
		break;
	case F_GAIN:
		sheet_set_value_reset(0);
		sheet_open_value_ex(tr("Gain"), -120, 120, b->gain_tdb, 0, &gain, gain_text, gain_changed);
		break;
	case F_Q:
		sheet_open_value_ex(tr("Q"), 10, 1000, b->q_x100, 10, &q, q_text, q_changed);
		break;
	default:
		break;
	}
}

static void filter_show(intptr_t arg, int32_t scroll_y) {
	fp.id = (int)(arg / 16);
	fp.slot = clampi((int)(arg % 16), 0, DSP_EQ_BANDS - 1);
	fp.known = load(fp.id, &fp.eq);
	char title[64];
	/* TR: the title of a parametric EQ filter's page; %d is its number, 1 to 10 */
	snprintf(title, sizeof title, tr("Filter %d"), fp.slot + 1);
	nav_header_set_title(fp.header, title);
	filter_refresh();
	lv_obj_update_layout(fp.col);
	lv_obj_scroll_to_y(fp.col, scroll_y, LV_ANIM_OFF);
}

static int32_t filter_scroll_y(void) {
	return lv_obj_get_scroll_y(fp.col);
}

static void make_filter(void) {
	fp.scr = (nav_screen_t){.show = filter_show, .scroll_y = filter_scroll_y};
	fp.col = make_page(&fp.scr, &fp.header, &fp.curve);
	lv_obj_t *card = kit_card_group(fp.col);
	lv_obj_t *r = kit_setting_row(card, trc("switch", "On"), false);
	lv_obj_set_width(lv_obj_get_child(r, 0), CARD_W - 3 * KIT_MARGIN - 64); /* clear of the switch */
	lv_obj_add_event_cb(r, on_frow, LV_EVENT_CLICKED, (void *)(intptr_t)F_ON);
	fp.sw = kit_switch(r);
	lv_obj_remove_flag(fp.sw, LV_OBJ_FLAG_CLICKABLE); /* the row takes the tap */
	lv_obj_align(fp.sw, LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
	static const char *const names[F_COUNT] = {"" /* F_ON: the row above */, TR_MARK("Type"), TR_MARK("Frequency"), TR_MARK("Gain"), TR_MARK("Q")};
	for (int i = F_TYPE; i < F_COUNT; i++)
		fp.value[i] = value_row(card, tr(names[i]), i == F_COUNT - 1, on_frow, (void *)(intptr_t)i);
	nav_register(SCR_EQ_FILTER, &fp.scr);
}

void eqedit_create(void) {
	make_editor();
	make_filter();
}
