#include "src/ui/scr_eqedit.h"

#include <stdio.h>
#include <string.h>

#include "src/core/lang.h"
#include "src/engine/dsp.h"
#include "src/ui/cplogic.h"
#include "src/ui/eqcurve.h"
#include "src/ui/eqtape.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/keyboard.h"
#include "src/ui/kit.h"
#include "src/ui/nav.h"
#include "src/ui/sheet.h"
#include "src/ui/style.h"
#include "src/ui/theme.h"
#include "src/ui/ui.h"

#define EQ_SEND_MS 60 /* a run of changes goes to the sound this often: each is a crossfade and a search for the headroom */
#define ROOT_H (800 - KIT_STATUS_H)
#define CARD_X 16
#define CARD_W 448
#define GAP 10
/* The curve's card: from under the bar to the cells, its head over the plot. */
#define CURVE_Y (KIT_TOPBAR_H + 2)
#define HEAD_H 52
#define HEAD_PAD 16
#define SW_H 38 /* the switch's pill, its target KIT_TOUCH_MIN */
#define SW_PAD 14
#define SW_DOT 10
#define SW_GAP 8
/* The bands: two rows of five. */
#define COLS 5
#define CELL_W 83
#define CELL_H KIT_TOUCH_MIN
#define CELL_GAP 8
#define CELL_R 14
#define CELL_PAD 10
#define CELLS_H (2 * CELL_H + CELL_GAP)
/* The control's card. */
#define PAD 6
#define TAB_W ((CARD_W - 2 * PAD) / T_COUNT)
#define TAB_H 66
#define TAB_R 14
#define ROW_H 84
#define STEP_W 92
#define STEP_H 74
#define TAPE_H 74
#define CTL_H (ROW_H + TAPE_H)
#define STEP_INSET 8
#define NUM_W (CARD_W - 2 * (STEP_INSET + STEP_W + 8)) /* the value, between the two */
#define PENCIL_GAP 4
#define CAPTION_W (NUM_W - 2 * (24 + PENCIL_GAP))
#define FIRST_GRAPHIC 5 /* 1 kHz: picked until another is */
#define HOLD_FAST 12    /* a held minus or plus: this many steps, then HOLD_BY at a time */
#define HOLD_BY 5
/* Typing (a value or the name): a field in the cells' place, the keyboard under it (screen y 470-800). */
#define TYPE_Y 278 /* the root's: the curve stays over it */
#define FIELD_Y 34
#define FIELD_H 64
#define FIELD_R 14
#define FIELD_PAD 18
#define FIELD_EDGE 1 /* its outline, which counts as padding */
#define HINT_Y (FIELD_Y + FIELD_H + 8)
#define LABEL_X 40

typedef enum { T_TYPE, T_HZ, T_GAIN, T_Q, T_COUNT } tab_t;
enum { TYPES = 4 }; /* Off, then the three of dsp_eq_type_t */

static const char *const tab_names[T_COUNT] = {TR_MARK("Type"), TR_MARK("Frequency"), TR_MARK("Gain"), TR_MARK("Q")};
static const char *const type_names[3] = {TR_MARK("Peak"), TR_MARK("Low shelf"), TR_MARK("High shelf")};
/* A type's response as a small line. */
#define SHAPE_W 20
#define SHAPE_H 12
static const lv_point_precise_t shapes[3][6] = {
	{{1, 10}, {5, 10}, {8, 2}, {11, 2}, {14, 10}, {18, 10}},
	{{1, 2}, {3, 2}, {6, 2}, {13, 10}, {15, 10}, {18, 10}},
	{{1, 10}, {3, 10}, {6, 10}, {13, 2}, {15, 2}, {18, 2}},
};

static struct {
	nav_screen_t scr;
	lv_obj_t *header;
	lv_obj_t *card, *curve, *headroom; /* the curve's card */
	lv_obj_t *sw, *sw_dot, *sw_text;
	lv_obj_t *cells, *cell[DSP_EQ_BANDS], *hz[DSP_EQ_BANDS], *gain[DSP_EQ_BANDS], *shape[DSP_EQ_BANDS];
	lv_obj_t *panel, *tabs, *tab[T_COUNT], *tab_value[T_COUNT]; /* the control's card */
	lv_obj_t *ctl, *caption, *pencil, *num, *types, *type[TYPES];
	lv_obj_t *typing, *type_name, *ta, *unit, *hint; /* the field over the cells, hidden until something is typed */
	keyboard_t *kb;
	bool renaming; /* the field's text is the name, not a value */
	int id;
	bool known, graphic, used, on; /* the setting is there; its kind; it is the one chosen; it is heard */
	char name[UI_EQ_NAME_MAX + 1];
	dsp_eq_settings_t eq;
	int slot[DSP_EQ_BANDS]; /* the band each cell shows */
	int cur;                /* the cell picked */
	tab_t what;             /* what the control moves */
	int held;               /* the steps of a held minus or plus */
	bool unsent;
	lv_timer_t *send;
} ed;

/* ---- the setting ------------------------------------------------------------ */

/* The setting's list entry (name, kind); false when there is none. */
static bool lookup(int id, ui_eq_item_t *out) {
	static ui_eq_item_t items[UI_EQ_MAX];
	const ui_actions_t *a = ui_actions();
	size_t n = a && a->eq_list ? a->eq_list(items, UI_EQ_MAX) : 0;
	for (size_t i = 0; i < n; i++) {
		if (items[i].id != id) continue;
		*out = items[i];
		return true;
	}
	return false;
}

static dsp_eq_band_t *band(void) {
	return &ed.eq.bands[ed.slot[ed.cur]];
}

static void send_now(void) {
	if (!ed.unsent) return;
	ed.unsent = false;
	const ui_actions_t *a = ui_actions();
	if (ed.known && a && a->eq_edit) a->eq_edit(ed.id, &ed.eq);
	char t[96];
	eqcurve_headroom(&ed.eq, t, sizeof t);
	kit_label_set(ed.headroom, t);
}

static void on_send(lv_timer_t *t) {
	if (ed.unsent) {
		send_now();
		return;
	}
	lv_timer_delete(t); /* the run is over */
	ed.send = NULL;
}

static void flush(void) {
	if (ed.send) lv_timer_delete(ed.send);
	ed.send = NULL;
	send_now();
}

/* The first change of a run is sent at once, the next ones each EQ_SEND_MS. */
static void send_soon(void) {
	ed.unsent = true;
	if (ed.send) return;
	send_now();
	ed.send = lv_timer_create(on_send, EQ_SEND_MS, NULL);
}

/* A filter's place in the cells: by frequency, those never used (off, at 0 dB) last. */
static int sort_key(const dsp_eq_band_t *b) {
	return b->hz + (!b->enabled && !b->gain_tdb ? 1 << 16 : 0);
}

static void sort_cells(void) {
	int was = ed.slot[ed.cur];
	for (int i = 0; i < DSP_EQ_BANDS; i++) {
		int k = i;
		for (; !ed.graphic && k > 0 && sort_key(&ed.eq.bands[ed.slot[k - 1]]) > sort_key(&ed.eq.bands[i]); k--) ed.slot[k] = ed.slot[k - 1];
		ed.slot[k] = i;
	}
	for (int i = 0; i < DSP_EQ_BANDS; i++)
		if (ed.slot[i] == was) ed.cur = i;
}

/* ---- what the control moves -------------------------------------------------- */

static eqtape_scale_t scale(void) {
	if (ed.graphic) return EQTAPE_HALF_DB;
	return ed.what == T_HZ ? EQTAPE_HZ : ed.what == T_Q ? EQTAPE_Q : EQTAPE_GAIN;
}

static int value(void) {
	return ed.what == T_HZ ? band()->hz : ed.what == T_Q ? band()->q_x100 : band()->gain_tdb;
}

static void value_text(int v, char *buf, size_t n) {
	if (ed.what == T_HZ) eq_fmt_hz(v, buf, n);
	else if (ed.what == T_Q) eq_fmt_q(v, buf, n);
	else eq_fmt_gain(v, buf, n);
}

/* ---- painting ----------------------------------------------------------------- */

static void set_shape(lv_obj_t *line, dsp_eq_type_t type, role_t r) {
	const lv_point_precise_t *p = shapes[type];
	if (lv_line_get_points(line) != p) lv_line_set_points(line, p, 6);
	style_apply(line, PROP_LINE, r, 0);
}

static void paint_cell(int i) {
	const dsp_eq_band_t *b = &ed.eq.bands[ed.slot[i]];
	bool on = i == ed.cur;
	char t[24];
	eq_fmt_hz_short(b->hz, t, sizeof t);
	kit_label_set(ed.hz[i], t);
	if (b->enabled) eq_fmt_gain_short(b->gain_tdb, t, sizeof t);
	kit_label_set(ed.gain[i], b->enabled ? t : trc("switch", "Off"));
	role_t dim = on ? ROLE_ON_CTL : b->enabled ? ROLE_TEXT_DIM : ROLE_TEXT_FAINT;
	style_text(ed.hz[i], NULL, dim);
	style_text(ed.gain[i], NULL, on ? ROLE_ON_CTL : b->enabled ? ROLE_TEXT : ROLE_TEXT_FAINT);
	style_pressable(ed.cell[i], on ? ROLE_CTL_FILL : ROLE_CARD, on ? ROLE_CTL_PRESSED : ROLE_PRESSED);
	bool shelf = !ed.graphic && b->type != DSP_EQ_PEAK;
	lv_obj_set_flag(ed.shape[i], LV_OBJ_FLAG_HIDDEN, !shelf);
	if (shelf) set_shape(ed.shape[i], b->type, dim);
}

static int type_choice(void) {
	return band()->enabled ? 1 + (int)band()->type : 0;
}

static const char *type_text(int choice) {
	return choice ? tr(type_names[choice - 1]) : trc("switch", "Off");
}

static int32_t text_w(const char *t, const lv_font_t *font) {
	return lv_text_get_width(t, (uint32_t)strlen(t), font, 0);
}

/* t in l, in the smaller of two fonts where it is wider than w ("12.345 kHz"). */
static void set_fitting(lv_obj_t *l, const char *t, const lv_font_t *font, const lv_font_t *smaller, int32_t w) {
	if (text_w(t, font) > w) font = smaller;
	if (lv_obj_get_style_text_font(l, 0) != font) lv_obj_set_style_text_font(l, font, 0);
	kit_label_set(l, t);
}

static void paint_tabs(void) {
	char t[24];
	for (int i = 0; i < T_COUNT; i++) {
		if (i == T_HZ) eq_fmt_hz(band()->hz, t, sizeof t);
		else if (i == T_GAIN) eq_fmt_gain(band()->gain_tdb, t, sizeof t);
		else if (i == T_Q) eq_fmt_q(band()->q_x100, t, sizeof t);
		set_fitting(ed.tab_value[i], i == T_TYPE ? type_text(type_choice()) : t, type_secondary, type_caption, TAB_W - 4);
		if (i == (int)ed.what) style_bg(ed.tab[i], ROLE_PRESSED);
		else style_press_only(ed.tab[i], ROLE_PRESSED);
	}
	for (int i = 0; i < TYPES; i++) {
		bool on = i == type_choice();
		style_pressable(ed.type[i], on ? ROLE_CTL_FILL : ROLE_PRESSED, on ? ROLE_CTL_PRESSED : ROLE_KEY_DOWN);
		style_text(lv_obj_get_child(ed.type[i], 0), NULL, on ? ROLE_ON_CTL : ROLE_TEXT);
		if (i) set_shape(lv_obj_get_child(ed.type[i], 1), (dsp_eq_type_t)(i - 1), on ? ROLE_ON_CTL : ROLE_TEXT_DIM);
	}
}

/* The control: the value picked; slide: the scale moves to it. */
static void paint_ctl(bool slide) {
	if (!ed.graphic) paint_tabs();
	bool types = !ed.graphic && ed.what == T_TYPE;
	lv_obj_set_flag(ed.types, LV_OBJ_FLAG_HIDDEN, !types);
	lv_obj_set_flag(ed.ctl, LV_OBJ_FLAG_HIDDEN, types);
	if (types) return;
	char t[48];
	if (ed.graphic) eq_fmt_hz(band()->hz, t, sizeof t);
	/* TR: one of a parametric EQ's ten filters; %d is its number, 1 to 10 */
	else snprintf(t, sizeof t, tr("Filter %d"), ed.cur + 1);
	kit_label_set(ed.caption, t);
	lv_obj_set_width(ed.caption, LV_MIN(text_w(t, type_caption), CAPTION_W));
	lv_obj_align_to(ed.pencil, ed.caption, LV_ALIGN_OUT_RIGHT_MID, PENCIL_GAP, 0);
	value_text(value(), t, sizeof t);
	set_fitting(ed.num, t, type_display, type_title, NUM_W);
	eqtape_set(scale(), value(), slide);
}

static void paint_curve(void) {
	eqcurve_set(ed.curve, &ed.eq, ed.slot[ed.cur], ed.on);
}

static void paint_switch(void) {
	/* TR: the equalizer is on: the button that turns it off and on to compare */
	kit_label_set(ed.sw_text, ed.on ? tr("EQ on") : ed.used ? tr("EQ off") :
		/* TR: the equalizer setting shown is not the one chosen: the same button, which chooses it */
		tr("Not in use"));
	style_text(ed.sw_text, NULL, ed.on ? ROLE_TEXT : ROLE_TEXT_DIM);
	style_bg(ed.sw_dot, ed.on ? ROLE_CTL_FILL : ROLE_TEXT_FAINT);
}

static void read_state(void) {
	const ui_actions_t *a = ui_actions();
	ui_eq_state_t st = {.active = -1};
	if (a && a->eq_state) a->eq_state(&st);
	ed.used = st.active == ed.id;
	ed.on = st.on && ed.used;
	paint_switch();
}

static void paint(void) {
	for (int i = 0; i < DSP_EQ_BANDS; i++) paint_cell(i);
	paint_ctl(false);
	paint_curve();
}

/* The band picked is another by now: its cell, its control and the curve, then the sound. */
static void changed(bool slide) {
	paint_cell(ed.cur);
	paint_ctl(slide);
	paint_curve();
	send_soon();
}

/* ---- the control ---------------------------------------------------------------- */

static void set_value(int v, bool slide) {
	if (!ed.known || v == value()) return;
	dsp_eq_band_t *b = band();
	if (ed.what == T_HZ) b->hz = (uint16_t)v;
	else if (ed.what == T_Q) b->q_x100 = (uint16_t)v;
	else {
		if (!b->gain_tdb) b->enabled = true; /* a filter that was never used comes on with its first gain */
		b->gain_tdb = (int16_t)v;
	}
	changed(slide);
}

static void on_tape(int v) {
	set_value(v, false);
}

/* A step at a tap, not at the press; held, one after another. */
static void on_step(lv_event_t *e) {
	int dir = (int)(intptr_t)lv_event_get_user_data(e);
	lv_event_code_t code = lv_event_get_code(e);
	if (code == LV_EVENT_PRESSED) ed.held = 0;
	else if (code == LV_EVENT_SHORT_CLICKED || code == LV_EVENT_LONG_PRESSED || code == LV_EVENT_LONG_PRESSED_REPEAT)
		set_value(eqtape_move(scale(), value(), ed.held++ < HOLD_FAST ? dir : dir * HOLD_BY), true);
}

static void on_cell(lv_event_t *e) {
	int i = (int)(intptr_t)lv_event_get_user_data(e), was = ed.cur;
	if (i == was) return;
	ed.cur = i;
	paint_cell(was);
	paint_cell(i);
	paint_ctl(false);
	paint_curve();
}

static void on_tab(lv_event_t *e) {
	ed.what = (tab_t)(intptr_t)lv_event_get_user_data(e);
	paint_ctl(false);
}

static void on_type(lv_event_t *e) {
	int i = (int)(intptr_t)lv_event_get_user_data(e);
	if (!ed.known || i == type_choice()) return;
	band()->enabled = i > 0; /* off keeps the type */
	if (i) band()->type = (dsp_eq_type_t)(i - 1);
	changed(false);
}

/* The EQ off and on again, to hear the difference; a setting not in use is put to use. */
static void on_switch(lv_event_t *e) {
	(void)e;
	const ui_actions_t *a = ui_actions();
	if (!ed.known || !a || !a->eq_set) return;
	flush();
	a->eq_set(!ed.on, ed.id);
	read_state();
	paint_curve();
}

/* ---- typing: a value, or the name ------------------------------------------------ */

static void layout(void);

static bool is_typing(void) {
	return !lv_obj_has_flag(ed.typing, LV_OBJ_FLAG_HIDDEN);
}

static void typing_show(bool on) {
	if (on == is_typing()) return;
	lv_obj_set_flag(ed.typing, LV_OBJ_FLAG_HIDDEN, !on);
	keyboard_show(ed.kb, on);
	lv_obj_set_state(ed.ta, LV_STATE_FOCUSED, on);
	layout();
}

/* Empty or only whitespace: not a name. */
static bool blank(const char *s) {
	while (*s == ' ' || *s == '\t') s++;
	return *s == '\0';
}

static void set_hint(const char *text, bool warn) {
	kit_label_set(ed.hint, text);
	style_text(ed.hint, NULL, warn ? ROLE_REMOVE_TEXT : ROLE_TEXT_DIM);
}

/* "From 20 Hz to 20 kHz", in the value's own words. */
static void hint_range(bool warn) {
	char lo[32], hi[32], t[160];
	value_text(eqtape_lo(scale()), lo, sizeof lo);
	value_text(eqtape_hi(scale()), hi, sizeof hi);
	snprintf(t, sizeof t, tr("From %1$s to %2$s"), lo, hi);
	set_hint(t, warn);
}

static void on_text(lv_event_t *e) {
	(void)e;
	keyboard_set_action_enabled(ed.kb, !blank(lv_textarea_get_text(ed.ta)));
	if (!ed.renaming) hint_range(false);
}

static void rename_done(const char *name) {
	const ui_actions_t *a = ui_actions();
	if (blank(name) || !a || !a->eq_rename) return;
	if (!a->eq_rename(ed.id, name)) {
		set_hint(tr("That name is taken"), true);
		return;
	}
	ui_eq_item_t it;
	if (lookup(ed.id, &it)) snprintf(ed.name, sizeof ed.name, "%s", it.name);
	nav_header_set_title(ed.header, ed.name);
	typing_show(false);
}

/* A typed value's units: Hz, tenths of a dB (half dB for a graphic band), hundredths. */
static int typed_scale(void) {
	return ed.graphic ? 2 : ed.what == T_HZ ? 1 : ed.what == T_Q ? 100 : 10;
}

static void on_done(void *ud) {
	(void)ud;
	const char *text = lv_textarea_get_text(ed.ta);
	if (ed.renaming) {
		rename_done(text);
		return;
	}
	int by = ed.graphic ? eqtape_step(EQTAPE_HALF_DB, 0) : 1, v;
	switch (sheet_typed_value(text, typed_scale(), eqtape_lo(scale()) / by, eqtape_hi(scale()) / by, &v)) {
	case SHEET_TYPED_OK:
		typing_show(false);
		set_value(v * by, true);
		break;
	case SHEET_TYPED_RANGE:
		hint_range(true);
		break;
	default:
		set_hint(tr("Not a number"), true);
		break;
	}
}

static void type_open(bool rename, const char *label, const char *text, const char *placeholder, const char *unit) {
	ed.renaming = rename;
	kit_label_set(ed.type_name, label);
	kit_label_set(ed.unit, unit);
	lv_textarea_set_accepted_chars(ed.ta, rename ? NULL : "0123456789.-");
	lv_textarea_set_max_length(ed.ta, rename ? UI_EQ_NAME_MAX : 8); /* the store cuts a name at 40 bytes, at a character */
	lv_textarea_set_placeholder_text(ed.ta, placeholder);
	lv_textarea_set_text(ed.ta, text);
	keyboard_set_page(ed.kb, rename ? KBD_PAGE_LETTERS : KBD_PAGE_PAD);
	set_hint("", false);
	on_text(NULL);
	typing_show(true);
}

/* A tap on the value. */
static void on_num(lv_event_t *e) {
	(void)e;
	if (!ed.known) return;
	char now[24], label[96];
	int by = ed.graphic ? eqtape_step(EQTAPE_HALF_DB, 0) : 1;
	sheet_typed_text(value() / by, typed_scale(), now, sizeof now);
	snprintf(label, sizeof label, "%s \xc2\xb7 %s", lv_label_get_text(ed.caption), tr(tab_names[ed.what]));
	type_open(false, label, "", now, ed.what == T_HZ ? "Hz" : ed.what == T_Q ? "" : "dB");
}

/* A tap over the field: as it was. */
static void on_card(lv_event_t *e) {
	(void)e;
	typing_show(false);
}

/* ---- the bar's three dots ----------------------------------------------------------- */

static void on_delete_choice(void *ud, int choice) {
	(void)ud;
	const ui_actions_t *a = ui_actions();
	if (choice != 0 || !ed.known || !a || !a->eq_delete) return;
	ed.unsent = false;
	a->eq_delete(ed.id);
	ed.known = false;
	nav_back(); /* to the Equalizer page */
}

static void reset_flat(void) {
	for (int i = 0; i < DSP_EQ_BANDS; i++) ed.eq.bands[i].gain_tdb = 0;
	eqcurve_refit(ed.curve);
	paint();
	send_soon();
}

typedef enum { M_RENAME, M_DUPLICATE, M_RESET, M_DELETE, M_COUNT } more_t;

static void on_more_choice(void *ud, int choice) {
	(void)ud;
	const ui_actions_t *a = ui_actions();
	if (!ed.known || !a || choice < 0) return;
	if (!ed.graphic && choice >= M_RESET) choice++; /* no such row for filters */
	if (choice == M_RENAME) {
		type_open(true, tr("Name"), ed.name, "", "");
	} else if (choice == M_DUPLICATE && a->eq_duplicate) {
		flush();
		int id = a->eq_duplicate(ed.id); /* -1 is toasted */
		if (id < 0) return;
		nav_back(); /* the copy's editor in this one's place: back from it is the Equalizer page */
		nav_go(SCR_EQ_EDIT, id);
	} else if (choice == M_RESET) {
		reset_flat();
	} else if (choice == M_DELETE) {
		const char *const options[] = {tr("Delete"), tr("Cancel")};
		char title[UI_EQ_NAME_MAX + 64];
		/* TR: the title of the confirmation; %s is the name of an equalizer preset */
		snprintf(title, sizeof title, tr("Delete %s?"), ed.name);
		sheet_open(title, options, 2, on_delete_choice, NULL);
	}
}

static void on_more(lv_event_t *e) {
	if (!ed.known || is_typing()) return;
	sheet_pop_from(lv_event_get_current_target_obj(e));
	const char *options[M_COUNT] = {tr("Rename"), tr("Duplicate")};
	size_t n = M_RESET;
	if (ed.graphic) options[n++] = tr("Reset to flat");
	options[n++] = tr("Delete");
	sheet_open(ed.name, options, n, on_more_choice, NULL);
}

/* ---- the page ------------------------------------------------------------------------ */

/* The cells and the control end where the page's content does; the curve has what is left over them, or over the field. */
static void layout(void) {
	int32_t bottom = kit_content_bottom() - KIT_STATUS_H;
	int32_t top = ed.graphic ? 0 : PAD + TAB_H, panel_h = top + CTL_H + PAD;
	lv_obj_set_flag(ed.tabs, LV_OBJ_FLAG_HIDDEN, ed.graphic);
	lv_obj_set_pos(ed.panel, CARD_X, bottom - panel_h);
	lv_obj_set_height(ed.panel, panel_h);
	lv_obj_set_y(ed.ctl, top);
	lv_obj_set_y(ed.types, top);
	int32_t cells_y = bottom - panel_h - GAP - CELLS_H;
	lv_obj_set_flag(ed.cells, LV_OBJ_FLAG_HIDDEN, is_typing());
	lv_obj_set_y(ed.cells, cells_y);
	int32_t h = (is_typing() ? TYPE_Y : cells_y - GAP) - CURVE_Y;
	lv_obj_set_height(ed.card, h);
	eqcurve_set_height(ed.curve, h - HEAD_H);
	paint_curve();
}

static void editor_show(intptr_t arg, int32_t scroll_y) {
	(void)scroll_y;
	flush();
	lv_obj_add_flag(ed.typing, LV_OBJ_FLAG_HIDDEN);
	keyboard_show(ed.kb, false);
	bool other = (int)arg != ed.id;
	ed.id = (int)arg;
	const ui_actions_t *a = ui_actions();
	ui_eq_item_t it = {.graphic = true};
	ed.known = lookup(ed.id, &it) && a->eq_get && a->eq_get(ed.id, &ed.eq);
	if (!ed.known) { /* a setting that is gone: neutral bands, which edit nothing */
		ed.eq = dsp_eq_neutral();
		it.name[0] = '\0';
	}
	snprintf(ed.name, sizeof ed.name, "%s", it.name);
	ed.graphic = it.graphic;
	nav_header_set_title(ed.header, ed.name);
	sort_cells();
	if (other || ed.graphic) ed.what = T_GAIN;
	if (other) ed.cur = ed.graphic ? FIRST_GRAPHIC : 0;
	eqcurve_refit(ed.curve);
	read_state();
	paint();
	char t[96];
	eqcurve_headroom(&ed.eq, t, sizeof t);
	kit_label_set(ed.headroom, t);
	layout();
}

static bool editor_up(void) {
	if (!is_typing()) return false;
	typing_show(false); /* back closes the keyboard first */
	return true;
}

static void editor_hide(void) {
	flush();
	lv_obj_add_flag(ed.typing, LV_OBJ_FLAG_HIDDEN);
	keyboard_show(ed.kb, false);
}

/* The scale and the two buttons beside the value: a drag there is never a swipe back. */
static bool editor_owns_touch(int32_t x, int32_t y) {
	if (is_typing()) return keyboard_owns_touch(ed.kb, x, y);
	if (sheet_is_open() || !lv_obj_is_visible(ed.ctl)) return false;
	lv_area_t a;
	lv_obj_get_coords(ed.ctl, &a);
	return y >= a.y1 && y <= a.y2;
}

void eqedit_state_changed(void) {
	read_state();
	paint_curve();
}

/* ---- making it ------------------------------------------------------------------------ */

static lv_obj_t *plain(lv_obj_t *parent, int32_t x, int32_t y, int32_t w, int32_t h) {
	lv_obj_t *o = lv_obj_create(parent);
	lv_obj_remove_style_all(o);
	lv_obj_set_pos(o, x, y);
	lv_obj_set_size(o, w, h);
	lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	return o;
}

static lv_obj_t *button(lv_obj_t *parent, int32_t x, int32_t y, int32_t w, int32_t h, int32_t r, lv_event_cb_t cb, lv_event_code_t code, int ud) {
	lv_obj_t *b = plain(parent, x, y, w, h);
	lv_obj_set_style_radius(b, r, 0);
	lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(b, cb, code, (void *)(intptr_t)ud);
	return b;
}

static lv_obj_t *card(lv_obj_t *root, int32_t y, int32_t h) {
	lv_obj_t *c = plain(root, CARD_X, y, CARD_W, h);
	style_bg(c, ROLE_CARD);
	lv_obj_set_style_radius(c, KIT_R_CARD, 0);
	return c;
}

static lv_obj_t *centred(lv_obj_t *parent, const lv_font_t *font, role_t r, int32_t y, int32_t w) {
	lv_obj_t *l = kit_label(parent, font, r, w);
	lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_align(l, LV_ALIGN_TOP_MID, 0, y);
	return l;
}

static lv_obj_t *add_shape(lv_obj_t *parent) {
	lv_obj_t *l = lv_line_create(parent);
	lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_size(l, SHAPE_W, SHAPE_H);
	lv_obj_set_style_line_width(l, 2, 0);
	lv_obj_set_style_line_rounded(l, true, 0);
	return l;
}

static void make_curve(lv_obj_t *root) {
	ed.card = card(root, CURVE_Y, HEAD_H + CELL_H);
	lv_obj_add_flag(ed.card, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(ed.card, on_card, LV_EVENT_CLICKED, NULL);
	ed.curve = eqcurve_create(ed.card, CARD_W, CELL_H);
	lv_obj_set_y(ed.curve, HEAD_H);

	int32_t lh = lv_font_get_line_height(type_secondary);
	const char *names[] = {tr("EQ on"), tr("EQ off"), tr("Not in use")};
	int32_t w = 0; /* the widest: the pill keeps its place */
	for (int i = 0; i < 3; i++) w = LV_MAX(w, text_w(names[i], type_secondary));
	int32_t sw = 2 * SW_PAD + SW_DOT + SW_GAP + w, inset = (HEAD_H - SW_H) / 2;
	ed.sw = button(ed.card, CARD_W - sw - inset, inset, sw, SW_H, SW_H / 2, on_switch, LV_EVENT_CLICKED, 0);
	style_pressable(ed.sw, ROLE_PRESSED, ROLE_KEY_DOWN);
	lv_obj_set_ext_click_area(ed.sw, (KIT_TOUCH_MIN - SW_H) / 2 + 1);
	ed.sw_dot = plain(ed.sw, SW_PAD, (SW_H - SW_DOT) / 2, SW_DOT, SW_DOT);
	lv_obj_set_style_radius(ed.sw_dot, LV_RADIUS_CIRCLE, 0);
	ed.sw_text = kit_label(ed.sw, type_secondary, ROLE_TEXT, w);
	lv_obj_set_pos(ed.sw_text, SW_PAD + SW_DOT + SW_GAP, (SW_H - lh) / 2);
	ed.headroom = kit_label(ed.card, type_secondary, ROLE_TEXT_DIM, CARD_W - sw - inset - HEAD_PAD - GAP);
	lv_obj_set_pos(ed.headroom, HEAD_PAD, (HEAD_H - lh) / 2);
}

static void make_cells(lv_obj_t *root) {
	ed.cells = plain(root, CARD_X, 0, CARD_W, CELLS_H);
	int32_t h1 = lv_font_get_line_height(type_caption), h2 = lv_font_get_line_height(type_secondary), y = (CELL_H - h1 - h2) / 2;
	for (int i = 0; i < DSP_EQ_BANDS; i++) {
		int32_t x = i % COLS * (CELL_W + CELL_GAP);
		lv_obj_t *b = ed.cell[i] = button(ed.cells, x, i / COLS * (CELL_H + CELL_GAP), CELL_W, CELL_H, CELL_R, on_cell, LV_EVENT_CLICKED, i);
		ed.hz[i] = kit_label(b, type_caption, ROLE_TEXT_DIM, CELL_W - CELL_PAD);
		lv_obj_set_pos(ed.hz[i], CELL_PAD, y);
		ed.gain[i] = kit_label(b, type_secondary, ROLE_TEXT, CELL_W - CELL_PAD);
		lv_obj_set_pos(ed.gain[i], CELL_PAD, y + h1);
		ed.shape[i] = add_shape(b);
		lv_obj_set_pos(ed.shape[i], CELL_W - SHAPE_W - 6, y + (h1 - SHAPE_H) / 2);
	}
}

static void make_tabs(void) {
	ed.tabs = plain(ed.panel, PAD, PAD, T_COUNT * TAB_W, TAB_H);
	int32_t h1 = lv_font_get_line_height(type_caption), h2 = lv_font_get_line_height(type_secondary), y = (TAB_H - h1 - h2) / 2;
	for (int i = 0; i < T_COUNT; i++) {
		ed.tab[i] = button(ed.tabs, i * TAB_W, 0, TAB_W, TAB_H, TAB_R, on_tab, LV_EVENT_CLICKED, i);
		lv_label_set_text(centred(ed.tab[i], type_caption, ROLE_TEXT_DIM, y, TAB_W - 4), tr(tab_names[i]));
		ed.tab_value[i] = centred(ed.tab[i], type_secondary, ROLE_TEXT, y + h1, TAB_W - 4);
	}
	ed.types = plain(ed.panel, 0, 0, CARD_W, CTL_H);
	int32_t gap = 8, w = (CARD_W - 2 * PAD - gap) / 2, h = (CTL_H - 2 * gap) / 2;
	for (int i = 0; i < TYPES; i++) {
		lv_obj_t *b = ed.type[i] = button(ed.types, PAD + i % 2 * (w + gap), gap + i / 2 * (h + gap), w, h, TAB_R, on_type, LV_EVENT_CLICKED, i);
		lv_obj_t *l = kit_label(b, type_secondary, ROLE_TEXT, w - 2 * HEAD_PAD - SHAPE_W);
		lv_label_set_text(l, type_text(i));
		lv_obj_align(l, LV_ALIGN_LEFT_MID, HEAD_PAD, 0);
		if (i) lv_obj_align(add_shape(b), LV_ALIGN_RIGHT_MID, -HEAD_PAD, 0);
	}
}

static void make_ctl(void) {
	ed.ctl = plain(ed.panel, 0, 0, CARD_W, CTL_H);
	for (int i = 0; i < 2; i++) {
		lv_obj_t *b = button(ed.ctl, i ? CARD_W - STEP_INSET - STEP_W : STEP_INSET, STEP_INSET, STEP_W, STEP_H, TAB_R, on_step, LV_EVENT_ALL, i ? 1 : -1);
		style_pressable(b, ROLE_PRESSED, ROLE_KEY_DOWN);
		lv_obj_center(kit_icon(b, &icons_r28, i ? ICON_PLUS : ICON_MINUS, ROLE_TEXT));
	}
	lv_obj_t *mid = button(ed.ctl, (CARD_W - NUM_W) / 2, STEP_INSET, NUM_W, STEP_H, TAB_R, on_num, LV_EVENT_CLICKED, 0);
	style_press_only(mid, ROLE_PRESSED);
	int32_t h1 = lv_font_get_line_height(type_caption), h2 = lv_font_get_line_height(type_display), y = (STEP_H - h1 - h2) / 2;
	ed.caption = centred(mid, type_caption, ROLE_TEXT_DIM, y, CAPTION_W);
	ed.pencil = kit_icon(mid, &icons_r24, ICON_PENCIL_SIMPLE, ROLE_TEXT_FAINT);
	ed.num = centred(mid, type_display, ROLE_TEXT, y + h1, NUM_W);
	lv_obj_set_y(eqtape_create(ed.ctl, CARD_W, TAPE_H, on_tape), ROW_H);
}

static void make_typing(lv_obj_t *root) {
	lv_obj_t *l = ed.typing = plain(root, 0, TYPE_Y, 480, ROOT_H - TYPE_Y);
	style_bg(l, ROLE_BG_GROUPED);
	lv_obj_add_flag(l, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN); /* the cells under it take no taps */
	ed.type_name = kit_label(l, type_caption, ROLE_TEXT_DIM, 480 - 2 * LABEL_X);
	lv_obj_set_pos(ed.type_name, LABEL_X, FIELD_Y - lv_font_get_line_height(type_caption) - 4);

	lv_obj_t *f = ed.ta = lv_textarea_create(l);
	lv_obj_set_pos(f, CARD_X, FIELD_Y);
	lv_obj_set_size(f, CARD_W, FIELD_H);
	lv_textarea_set_one_line(f, true);
	style_text(f, type_body, ROLE_TEXT);
	style_apply(f, PROP_TEXT, ROLE_TEXT_FAINT, LV_PART_TEXTAREA_PLACEHOLDER);
	style_bg(f, ROLE_CARD);
	style_apply(f, PROP_BORDER, ROLE_SEP_CARD, 0);
	style_apply(f, PROP_BORDER, ROLE_SEP_CARD, LV_STATE_FOCUSED);
	lv_obj_set_style_radius(f, FIELD_R, 0);
	lv_obj_set_style_border_width(f, FIELD_EDGE, 0);
	lv_obj_set_style_border_width(f, FIELD_EDGE, LV_STATE_FOCUSED);
	lv_obj_set_style_outline_width(f, 0, LV_STATE_FOCUS_KEY);
	lv_obj_set_style_pad_hor(f, FIELD_PAD - FIELD_EDGE, 0);
	lv_obj_set_style_pad_ver(f, (FIELD_H - lv_font_get_line_height(type_body)) / 2 - FIELD_EDGE, 0);
	lv_obj_set_scrollbar_mode(f, LV_SCROLLBAR_MODE_OFF);
	style_apply(f, PROP_BORDER, ROLE_ACCENT, LV_PART_CURSOR | LV_STATE_FOCUSED);
	lv_obj_set_style_border_width(f, 2, LV_PART_CURSOR | LV_STATE_FOCUSED);
	/* A steady cursor: a blinking one is an endless animation, which keeps the main loop waking. */
	lv_obj_set_style_anim_duration(f, 0, LV_PART_CURSOR | LV_STATE_FOCUSED);
	lv_obj_remove_flag(f, LV_OBJ_FLAG_SCROLL_ON_FOCUS);
	lv_obj_add_event_cb(f, on_text, LV_EVENT_VALUE_CHANGED, NULL);
	ed.unit = kit_label(l, type_body, ROLE_TEXT_DIM, 60);
	lv_obj_set_style_text_align(ed.unit, LV_TEXT_ALIGN_RIGHT, 0);
	lv_obj_set_pos(ed.unit, CARD_X + CARD_W - FIELD_PAD - 60, FIELD_Y + (FIELD_H - lv_font_get_line_height(type_body)) / 2);
	ed.hint = kit_label(l, type_secondary, ROLE_TEXT_DIM, 480 - 2 * LABEL_X);
	lv_obj_set_pos(ed.hint, LABEL_X, HINT_Y);

	ed.kb = keyboard_create(root, f, tr("Done"), on_done, NULL);
	keyboard_show(ed.kb, false);
}

void eqedit_create(void) {
	lv_obj_t *root = nav_make_root();
	ed.scr = (nav_screen_t){.root = root, .show = editor_show, .up = editor_up, .hide = editor_hide,
		.owns_touch = editor_owns_touch, .grouped = true};
	style_bg(root, ROLE_BG_GROUPED);
	ed.header = nav_header(root, "", true);
	nav_header_set_right(ed.header, KIT_BAR_TARGET);
	kit_icon_button(ed.header, ICON_DOTS_THREE, 480 - KIT_BAR_TARGET, 0, on_more, NULL);
	make_curve(root);
	make_cells(root);
	ed.panel = card(root, 0, 0);
	make_tabs();
	make_ctl();
	make_typing(root);
	ed.eq = dsp_eq_neutral();
	ed.id = -1;
	nav_register(SCR_EQ_EDIT, &ed.scr);
}
