#include "src/ui/scr_eq.h"

#include <stdio.h>
#include <string.h>

#include "src/core/lang.h"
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

#define ROOT_H (800 - KIT_STATUS_H)
#define GROUP_H 48
#define LABEL_GAP 8
#define LABEL_X 40
#define GROUP_GAP 16
#define CARD_W 448
#define SWITCH_W 64
#define EDIT_W 64 /* the trailing edit button: 64 x 64 */
#define EDIT_INSET 8
#define SPARK_W 56 /* a setting's curve, before its name */
#define SPARK_H 40
#define SPARK_GAP 12
#define NOW_H 150 /* the active setting's curve, in the first card */

static struct {
	nav_screen_t scr;
	lv_obj_t *col;
	lv_obj_t *sw;                 /* the switch */
	lv_obj_t *auto_sw, *headroom; /* Auto preamp's switch, and the cut it makes */
	lv_obj_t *name, *now_kind;    /* the switch's row: the active setting's name and kind */
	lv_obj_t *now, *curve;        /* under it its curve, hidden with none */
	lv_obj_t *spark[UI_EQ_MAX], *kind[UI_EQ_MAX]; /* each row's curve and second line */
	int id[UI_EQ_MAX];            /* each row's setting */
	size_t count;
	ui_eq_item_t items[UI_EQ_MAX];
} s;

/* The active setting in the first card, and its row marked. */
static void refresh_marks(void) {
	const ui_actions_t *a = ui_actions();
	ui_eq_state_t st = {.active = -1};
	dsp_eq_settings_t eq = {0};
	if (a && a->eq_state) a->eq_state(&st);
	bool shown = st.active >= 0 && a->eq_get && a->eq_get(st.active, &eq);
	lv_obj_set_state(s.sw, LV_STATE_CHECKED, st.on);
	lv_obj_set_state(s.auto_sw, LV_STATE_CHECKED, st.auto_preamp);
	lv_obj_set_flag(s.now, LV_OBJ_FLAG_HIDDEN, !shown);
	char t[96] = "";
	kit_label_set(s.name, shown ? st.name : tr("Equalizer"));
	kit_label_set(s.now_kind, s.count ? tr("Choose a preset below") : tr("Tap + to add a preset"));
	if (shown) {
		eqcurve_refit(s.curve);
		eqcurve_set(s.curve, &eq, -1, false, st.on);
		eqcurve_headroom(&eq, t, sizeof t);
	}
	kit_label_set(s.headroom, t[0] ? t : tr("Prevents clipping"));
	for (size_t i = 0; i < s.count; i++) {
		bool active = s.id[i] == st.active, on = active && st.on;
		const char *kind = s.items[i].graphic ? tr("Graphic") : tr("Parametric");
		eqcurve_spark_lit(s.spark[i], on);
		/* TR: under the name of the equalizer setting that is chosen; %s is "Graphic" or "Parametric" */
		if (active && shown) kit_label_set(s.now_kind, kind);
		/* TR: under an equalizer preset, the one chosen while the equalizer is on, or off; %s is "Graphic" or "Parametric" */
		if (active) snprintf(t, sizeof t, on ? tr("In use \xc2\xb7 %s") : tr("Selected \xc2\xb7 %s"), kind);
		kit_label_set(s.kind[i], active ? t : kind);
		style_text(s.kind[i], NULL, on ? ROLE_ACCENT : ROLE_TEXT_DIM);
	}
}

static void on_switch_row(lv_event_t *e) {
	(void)e;
	const ui_actions_t *a = ui_actions();
	if (!a || !a->eq_state || !a->eq_set || s.count == 0) return; /* dim and inert with no setting */
	ui_eq_state_t st = {.active = -1};
	a->eq_state(&st);
	if (st.on) a->eq_set(false, -1);
	else if (st.active >= 0) a->eq_set(true, -1);
	else a->eq_set(true, s.items[0].id); /* none active: the newest */
	refresh_marks();
}

static void on_auto_row(lv_event_t *e) {
	(void)e;
	const ui_actions_t *a = ui_actions();
	if (!a || !a->eq_state || !a->eq_auto_preamp) return;
	ui_eq_state_t st = {.active = -1};
	a->eq_state(&st);
	a->eq_auto_preamp(!st.auto_preamp);
	refresh_marks();
}

static void on_setting(lv_event_t *e) {
	const ui_actions_t *a = ui_actions();
	int id = s.id[(intptr_t)lv_event_get_user_data(e)];
	if (a && a->eq_set) a->eq_set(true, id);
	refresh_marks();
}

/* The active setting's curve. */
static void on_now(lv_event_t *e) {
	(void)e;
	const ui_actions_t *a = ui_actions();
	ui_eq_state_t st = {.active = -1};
	if (a && a->eq_state) a->eq_state(&st);
	if (st.active >= 0) nav_go(SCR_EQ_EDIT, st.active);
}

/* The editor alone: what is heard stays as it is. */
static void on_edit(lv_event_t *e) {
	nav_go(SCR_EQ_EDIT, s.id[(intptr_t)lv_event_get_user_data(e)]);
}

static void rebuild(void);

typedef enum { ADD_GRAPHIC, ADD_PARAMETRIC, ADD_IMPORT } add_t;

static void on_add_choice(void *ud, int what) {
	(void)ud;
	const ui_actions_t *a = ui_actions();
	if (what < 0) return;
	if (what == ADD_IMPORT) {
		nav_go(SCR_FILEPICK, 0);
		return;
	}
	if (!a || !a->eq_create) return;
	int id = a->eq_create(what == ADD_GRAPHIC);
	if (id < 0) return; /* toasted */
	rebuild(); /* the page a swipe back uncovers has it */
	nav_go(SCR_EQ_EDIT, id);
}

/* The bar's plus. */
static void on_add(lv_event_t *e) {
	if (s.count >= UI_EQ_MAX) {
		ui_toast(tr("Equalizer list full"));
		return;
	}
	const sheet_row_t options[] = {
		{.kind = SHEET_ROW_ACTION, .text = tr("New graphic"), .icon = ICON_SLIDERS_HORIZONTAL},
		{.kind = SHEET_ROW_ACTION, .text = tr("New parametric"), .icon = ICON_WAVEFORM},
		{.kind = SHEET_ROW_ACTION, .text = tr("Import from card\xe2\x80\xa6"), .icon = ICON_FOLDER_SIMPLE},
	};
	sheet_pop_from(lv_event_get_current_target_obj(e));
	/* TR: the title of the menu that makes a new equalizer preset */
	sheet_open_rows(tr("Add a preset"), options, 3, on_add_choice, NULL);
}

/* ---- the page -------------------------------------------------------------- */

static lv_obj_t *spacer(lv_obj_t *col, int32_t h) {
	lv_obj_t *g = lv_obj_create(col);
	lv_obj_remove_style_all(g);
	lv_obj_set_size(g, 480, h);
	lv_obj_remove_flag(g, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	return g;
}

static lv_obj_t *section(lv_obj_t *col, const char *name) {
	lv_obj_t *g = spacer(col, GROUP_H);
	kit_section_label(g, name, LABEL_X, GROUP_H - lv_font_get_line_height(type_caption) - LABEL_GAP);
	return kit_card_group(col);
}

/* A row's two lines: its name, and a second under it, which it returns. */
static lv_obj_t *two_lines(lv_obj_t *r, int32_t x, int32_t w) {
	lv_obj_t *name = lv_obj_get_child(r, 0);
	int32_t lh = lv_font_get_line_height(type_body), top = (KIT_ROW_TEXT_H - lh - lv_font_get_line_height(type_secondary)) / 2;
	lv_obj_set_width(name, w);
	lv_obj_set_pos(name, x, top);
	lv_obj_t *l = kit_label(r, type_secondary, ROLE_TEXT_DIM, w);
	lv_obj_set_pos(l, x, top + lh);
	return l;
}

/* A setting: its curve, its name over its kind, and the edit button. */
static void make_setting(lv_obj_t *card, size_t i, bool last) {
	const ui_actions_t *a = ui_actions();
	lv_obj_t *r = kit_setting_row(card, s.items[i].name, last);
	lv_obj_add_event_cb(r, on_setting, LV_EVENT_CLICKED, (void *)(intptr_t)i);
	int32_t x = KIT_MARGIN + SPARK_W + SPARK_GAP;
	s.kind[i] = two_lines(r, x, CARD_W - EDIT_INSET - EDIT_W - x);
	dsp_eq_settings_t eq = {0};
	if (a && a->eq_get) a->eq_get(s.id[i], &eq);
	s.spark[i] = eqcurve_spark(r, SPARK_W, SPARK_H, &eq);
	lv_obj_align(s.spark[i], LV_ALIGN_LEFT_MID, KIT_MARGIN, 0);
	lv_obj_t *b = lv_obj_create(r);
	lv_obj_remove_style_all(b);
	lv_obj_set_size(b, EDIT_W, EDIT_W);
	lv_obj_set_style_radius(b, EDIT_W / 2, 0);
	style_apply(b, PROP_BG, ROLE_PRESSED, LV_STATE_PRESSED);
	lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(b, on_edit, LV_EVENT_CLICKED, (void *)(intptr_t)i);
	lv_obj_align(b, LV_ALIGN_RIGHT_MID, -EDIT_INSET, 0);
	lv_obj_center(kit_icon(b, &icons_r28, ICON_SLIDERS_HORIZONTAL, ROLE_TEXT_DIM));
}

/* The active setting's curve under the switch: a tap on it edits it. */
static void make_now(lv_obj_t *card) {
	lv_obj_t *b = s.now = lv_obj_create(card);
	lv_obj_remove_style_all(b);
	lv_obj_set_size(b, CARD_W, NOW_H);
	lv_obj_set_style_radius(b, KIT_R_BUTTON, 0);
	style_press_only(b, ROLE_PRESSED);
	lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(b, on_now, LV_EVENT_CLICKED, NULL);
	s.curve = eqcurve_create(b, CARD_W, NOW_H, true);
}

/* A row with a switch, which takes the tap for it; its second line in *line. */
static lv_obj_t *make_switch(lv_obj_t *card, const char *name, lv_event_cb_t cb, lv_obj_t **sw, lv_obj_t **line) {
	lv_obj_t *r = kit_setting_row(card, name, true);
	lv_obj_add_event_cb(r, cb, LV_EVENT_CLICKED, NULL);
	*line = two_lines(r, KIT_MARGIN, CARD_W - 2 * KIT_MARGIN - SWITCH_W - 10);
	*sw = kit_switch(r);
	lv_obj_remove_flag(*sw, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_align(*sw, LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
	return r;
}

#define AUTO_NAME() tr("Auto preamp")

/* Everything under the large title is made again from the list. */
static void rebuild(void) {
	const ui_actions_t *a = ui_actions();
	while (lv_obj_get_child_count(s.col) > 1) lv_obj_delete(lv_obj_get_child(s.col, 1));
	s.count = a && a->eq_list ? a->eq_list(s.items, UI_EQ_MAX) : 0;
	for (size_t i = 0; i < s.count; i++) s.id[i] = s.items[i].id;

	lv_obj_t *card = kit_card_group(s.col);
	lv_obj_t *r = make_switch(card, "", on_switch_row, &s.sw, &s.now_kind);
	s.name = lv_obj_get_child(r, 0);
	if (s.count == 0) {
		lv_obj_add_state(s.sw, LV_STATE_DISABLED);
		style_text(s.name, NULL, ROLE_TEXT_FAINT);
		lv_obj_remove_flag(r, LV_OBJ_FLAG_CLICKABLE);
	}
	make_now(card);
	if (s.count) {
		card = section(s.col, tr("My presets"));
		for (size_t i = 0; i < s.count; i++) make_setting(card, i, i + 1 == s.count);
	}
	spacer(s.col, GROUP_GAP);
	card = kit_card_group(s.col);
	make_switch(card, AUTO_NAME(), on_auto_row, &s.auto_sw, &s.headroom);
	refresh_marks();
}

static void show(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	rebuild();
	lv_obj_update_layout(s.col);
	lv_obj_scroll_to_y(s.col, scroll_y, LV_ANIM_OFF);
}

static int32_t scroll_y(void) {
	return lv_obj_get_scroll_y(s.col);
}

void eq_page_create(void) {
	lv_obj_t *root = nav_make_root();
	s.scr = (nav_screen_t){.root = root, .show = show, .scroll_y = scroll_y, .grouped = true};
	style_bg(root, ROLE_BG_GROUPED);
	lv_obj_t *header = nav_header(root, tr("Equalizer"), true);
	nav_header_set_right(header, KIT_BAR_TARGET);
	kit_icon_button(header, ICON_PLUS, 480 - KIT_BAR_TARGET, 0, on_add, NULL);
	lv_obj_t *col = lv_obj_create(root);
	s.col = col;
	lv_obj_remove_style_all(col);
	lv_obj_set_pos(col, 0, KIT_TOPBAR_H);
	lv_obj_set_size(col, 480, ROOT_H - KIT_TOPBAR_H);
	kit_bottom_inset(col);
	lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(col, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START);
	lv_obj_add_flag(col, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_scroll_dir(col, LV_DIR_VER);
	nav_header_set_large_title(header, true);
	nav_header_track(header, col);
	kit_large_title(spacer(col, KIT_LARGE_TITLE_H), tr("Equalizer"), 0);
	rebuild();
	nav_register(SCR_EQ, &s.scr);
	setfind_page(&(setfind_page_t){.page = SCR_EQ, .title = tr("Equalizer")});
	setfind_add(&(setfind_row_t){.page = SCR_EQ, .name = AUTO_NAME(), .words = SET_WORDS("gain, headroom, clipping, distortion")});
}
