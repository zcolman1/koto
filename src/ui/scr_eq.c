#include "src/ui/scr_eq.h"

#include <stdio.h>
#include <string.h>

#include "src/core/lang.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/kit.h"
#include "src/ui/nav.h"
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
#define TICK_W 24
#define TEXT_GAP 8

static struct {
	nav_screen_t scr;
	lv_obj_t *col;
	lv_obj_t *sw;                 /* the switch */
	lv_obj_t *auto_sw;            /* Auto preamp's switch */
	lv_obj_t *tick[UI_EQ_MAX];    /* each row's tick */
	int id[UI_EQ_MAX];            /* each row's setting */
	size_t count;
	ui_eq_item_t items[UI_EQ_MAX];
} s;

static void refresh_marks(void) {
	const ui_actions_t *a = ui_actions();
	ui_eq_state_t st = {.active = -1};
	if (a && a->eq_state) a->eq_state(&st);
	lv_obj_set_state(s.sw, LV_STATE_CHECKED, st.on);
	lv_obj_set_state(s.auto_sw, LV_STATE_CHECKED, st.auto_preamp);
	for (size_t i = 0; i < s.count; i++) {
		lv_obj_set_flag(s.tick[i], LV_OBJ_FLAG_HIDDEN, s.id[i] != st.active);
		style_text(s.tick[i], NULL, st.on ? ROLE_ACCENT : ROLE_TEXT_FAINT);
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

static void on_edit(lv_event_t *e) {
	const ui_actions_t *a = ui_actions();
	int id = s.id[(intptr_t)lv_event_get_user_data(e)];
	if (a && a->eq_set) a->eq_set(true, id);
	refresh_marks();
	nav_go(SCR_EQ_EDIT, id);
}

static void rebuild(void);

static void rebuild_later(void *ud) {
	(void)ud;
	rebuild();
}

typedef enum { ADD_GRAPHIC, ADD_PARAMETRIC, ADD_IMPORT } add_t;

static void on_add(lv_event_t *e) {
	const ui_actions_t *a = ui_actions();
	add_t what = (add_t)(intptr_t)lv_event_get_user_data(e);
	if (s.count >= UI_EQ_MAX) {
		ui_toast(tr("Equalizer list full"));
		return;
	}
	if (what == ADD_IMPORT) {
		nav_go(SCR_FILEPICK, 0);
		return;
	}
	if (!a || !a->eq_create) return;
	int id = a->eq_create(what == ADD_GRAPHIC);
	if (id < 0) return; /* toasted */
	lv_async_call(rebuild_later, NULL); /* the row that was tapped goes with the old list */
	nav_go(SCR_EQ_EDIT, id);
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

static void make_setting(lv_obj_t *card, size_t i, const ui_eq_item_t *it, bool last) {
	lv_obj_t *r = kit_setting_row(card, it->name, last);
	lv_obj_add_event_cb(r, on_setting, LV_EVENT_CLICKED, (void *)(intptr_t)i);
	int32_t tick_x = CARD_W - EDIT_INSET - EDIT_W - TEXT_GAP - TICK_W;
	lv_obj_t *name = lv_obj_get_child(r, 0);
	int32_t lh = lv_font_get_line_height(type_body), sh = lv_font_get_line_height(type_secondary);
	int32_t top = (KIT_ROW_TEXT_H - lh - sh) / 2;
	lv_obj_set_width(name, tick_x - TEXT_GAP - KIT_MARGIN);
	lv_obj_set_y(name, top);
	lv_obj_t *kind = kit_label(r, type_secondary, ROLE_TEXT_DIM, tick_x - TEXT_GAP - KIT_MARGIN);
	lv_obj_set_pos(kind, KIT_MARGIN, top + lh);
	lv_label_set_text(kind, it->graphic ? tr("Graphic") : tr("Parametric"));
	s.tick[i] = kit_icon(r, &icons_r24, ICON_CHECK, ROLE_ACCENT);
	lv_obj_align(s.tick[i], LV_ALIGN_LEFT_MID, tick_x, 0);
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

static void make_add(lv_obj_t *card, add_t what, const char *text, bool dim, bool last) {
	lv_obj_t *r = kit_setting_row(card, text, last);
	lv_obj_add_event_cb(r, on_add, LV_EVENT_CLICKED, (void *)(intptr_t)what);
	if (dim) style_text(lv_obj_get_child(r, 0), NULL, ROLE_TEXT_FAINT);
	if (what == ADD_IMPORT) {
		lv_obj_t *c = kit_icon(r, &icons_r24, ICON_CARET_RIGHT, ROLE_TEXT_FAINT);
		lv_obj_align(c, LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
	}
}

/* Everything under the large title is made again from the list. */
static void rebuild(void) {
	const ui_actions_t *a = ui_actions();
	while (lv_obj_get_child_count(s.col) > 1) lv_obj_delete(lv_obj_get_child(s.col, 1));
	s.count = a && a->eq_list ? a->eq_list(s.items, UI_EQ_MAX) : 0;
	for (size_t i = 0; i < s.count; i++) s.id[i] = s.items[i].id;

	lv_obj_t *card = kit_card_group(s.col);
	lv_obj_t *r = kit_setting_row(card, tr("Equalizer"), false);
	lv_obj_add_event_cb(r, on_switch_row, LV_EVENT_CLICKED, NULL);
	lv_obj_set_width(lv_obj_get_child(r, 0), CARD_W - 2 * KIT_MARGIN - SWITCH_W - 10);
	s.sw = kit_switch(r);
	lv_obj_remove_flag(s.sw, LV_OBJ_FLAG_CLICKABLE); /* the row takes the tap */
	lv_obj_align(s.sw, LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
	if (s.count == 0) {
		lv_obj_add_state(s.sw, LV_STATE_DISABLED);
		style_text(lv_obj_get_child(r, 0), NULL, ROLE_TEXT_FAINT);
		lv_obj_remove_flag(r, LV_OBJ_FLAG_CLICKABLE);
	}
	r = kit_setting_row(card, tr("Auto preamp"), true);
	lv_obj_add_event_cb(r, on_auto_row, LV_EVENT_CLICKED, NULL);
	lv_obj_set_width(lv_obj_get_child(r, 0), CARD_W - 2 * KIT_MARGIN - SWITCH_W - 10);
	s.auto_sw = kit_switch(r);
	lv_obj_remove_flag(s.auto_sw, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_align(s.auto_sw, LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
	if (s.count) {
		card = section(s.col, tr("My settings"));
		for (size_t i = 0; i < s.count; i++) make_setting(card, i, &s.items[i], i + 1 == s.count);
	}
	bool full = s.count >= UI_EQ_MAX;
	spacer(s.col, s.count ? GROUP_GAP : 0);
	card = section(s.col, tr("Add"));
	make_add(card, ADD_GRAPHIC, tr("New graphic"), full, false);
	make_add(card, ADD_PARAMETRIC, tr("New parametric"), full, false);
	make_add(card, ADD_IMPORT, tr("Import from card\xe2\x80\xa6"), full, true);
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
}
