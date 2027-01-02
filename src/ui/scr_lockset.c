#include "src/ui/scr_lockset.h"

#include <string.h>

#include "src/core/lang.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/kit.h"
#include "src/ui/lockcustom.h"
#include "src/ui/locklogic.h"
#include "src/ui/lockscreen.h"
#include "src/ui/nav.h"
#include "src/ui/nowplaying.h"
#include "src/ui/setfind.h"
#include "src/ui/style.h"
#include "src/ui/theme.h"

/* The grouped look of Settings (scr_sound.c). */
#define ROOT_H (800 - KIT_STATUS_H)
#define GROUP_H 48
#define LABEL_GAP 8
#define LABEL_X 40
#define GROUP_GAP 16
#define CARD_W 448
#define VALUE_GAP 10
#define SWITCH_W 64

typedef enum { R_ON, R_LOOK, R_PREVIEW, R_COUNT } row_id_t;

static const char *const names[R_COUNT] = {TR_MARK("Lock screen"), TR_MARK("Customise"), TR_MARK("Preview")};

/* What else the settings search finds a row by. */
static const char *const words[R_COUNT] = {
	[R_LOOK] = SET_WORDS("customize, look, background, clock, wallpaper, widgets"),
	[R_PREVIEW] = SET_WORDS("try, show"),
};

static struct {
	nav_screen_t scr;
	lv_obj_t *col; /* the scrolling column */
	lv_obj_t *name[R_COUNT];
	lv_obj_t *sw;
	lv_obj_t *hint; /* under Customise's card while there is nothing to show it on */
} s;

/* Whether a row under the switch can be used now: not while the lock screen is off. */
static bool there(int id) {
	lock_prefs_t p;
	lock_prefs_read(&p);
	return p.on && (id != R_LOOK || nowplaying_loaded());
}

static void refresh(void) {
	lock_prefs_t p;
	lock_prefs_read(&p);
	lv_obj_set_state(s.sw, LV_STATE_CHECKED, p.on);
	for (int i = R_LOOK; i < R_COUNT; i++) { /* dim, and no press, while the lock screen is off */
		bool on = there(i);
		style_text(s.name[i], NULL, on ? ROLE_TEXT : ROLE_TEXT_FAINT);
		lv_obj_set_flag(lv_obj_get_parent(s.name[i]), LV_OBJ_FLAG_CLICKABLE, on);
	}
	lv_obj_set_flag(s.hint, LV_OBJ_FLAG_HIDDEN, !p.on || nowplaying_loaded());
}

static void on_row(lv_event_t *e) {
	switch ((row_id_t)(intptr_t)lv_event_get_user_data(e)) {
	case R_ON: {
		lock_prefs_t p;
		lock_prefs_read(&p);
		p.on = !p.on;
		lock_prefs_write(&p);
		if (!p.on) lockscreen_release_backdrop(); /* no lock to show it on */
		refresh();
		break;
	}
	case R_LOOK:
		lockcustom_open();
		break;
	case R_PREVIEW:
		lockscreen_preview();
		break;
	default:
		break;
	}
}

/* ---- the page -------------------------------------------------------------- */

void lockset_page_changed(void) {
	if (!s.scr.root || nav_current_id() != SCR_LOCKSET || lv_obj_has_flag(s.scr.root, LV_OBJ_FLAG_HIDDEN)) return;
	refresh();
}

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

/* A row: its name, then a caret or the switch. */
static void make_row(lv_obj_t *card, row_id_t id, bool last) {
	bool sw_row = id == R_ON;
	lv_obj_t *r = kit_setting_row(card, tr(names[id]), last);
	setfind_add(&(setfind_row_t){.page = SCR_LOCKSET, .id = id, .name = tr(names[id]), .words = words[id], .row = r});
	lv_obj_add_event_cb(r, on_row, LV_EVENT_CLICKED, (void *)(intptr_t)id);
	s.name[id] = lv_obj_get_child(r, 0);
	int32_t right = sw_row ? SWITCH_W : lv_text_get_width(ICON_CARET_RIGHT, (uint32_t)strlen(ICON_CARET_RIGHT), &icons_r24, 0);
	lv_obj_set_width(s.name[id], CARD_W - 2 * KIT_MARGIN - right - VALUE_GAP);
	lv_obj_t *end = sw_row ? kit_switch(r) : kit_icon(r, &icons_r24, ICON_CARET_RIGHT, ROLE_TEXT_FAINT);
	lv_obj_align(end, LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
	if (!sw_row) return;
	s.sw = end;
	lv_obj_remove_flag(s.sw, LV_OBJ_FLAG_CLICKABLE); /* the row takes the tap */
}

void lockset_page_create(void) {
	lv_obj_t *root = nav_make_root();
	s.scr = (nav_screen_t){.root = root, .show = show, .scroll_y = scroll_y, .grouped = true};
	style_bg(root, ROLE_BG_GROUPED);
	lv_obj_t *header = nav_header(root, tr("Lock screen"), true);
	setfind_page(&(setfind_page_t){.page = SCR_LOCKSET, .title = tr("Lock screen"), .there = there});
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
	kit_large_title(spacer(col, KIT_LARGE_TITLE_H), tr("Lock screen"), 0);

	lv_obj_t *card = section(col, tr("Lock"));
	make_row(card, R_ON, true);
	spacer(col, GROUP_GAP);
	card = section(col, tr("Look"));
	make_row(card, R_LOOK, false);
	make_row(card, R_PREVIEW, true);
	s.hint = kit_label(col, type_secondary, ROLE_TEXT_DIM, CARD_W - 2 * KIT_MARGIN);
	lv_label_set_long_mode(s.hint, LV_LABEL_LONG_MODE_WRAP);
	lv_obj_set_height(s.hint, LV_SIZE_CONTENT); /* (kit_label makes it one line high) */
	lv_obj_set_style_margin_top(s.hint, GROUP_GAP, 0);
	lv_label_set_text(s.hint, tr("Play something to customise the lock screen"));
	nav_register(SCR_LOCKSET, &s.scr);
}
