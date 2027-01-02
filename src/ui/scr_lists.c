#include "src/ui/scr_lists.h"

#include <string.h>

#include "src/core/lang.h"
#include "src/core/prefs.h"
#include "src/ui/azstrip.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/fastscroll.h"
#include "src/ui/kit.h"
#include "src/ui/nav.h"
#include "src/ui/setfind.h"
#include "src/ui/sheet.h"
#include "src/ui/skipfx.h"
#include "src/ui/style.h"
#include "src/ui/theme.h"
#include "src/ui/trackswipe.h"
#include "src/ui/vlist.h"

/* The grouped look of Settings (scr_settings.c, scr_bluetooth.c). */
#define ROOT_H (800 - KIT_STATUS_H)
#define GROUP_H 48  /* a section label's band: the label sits at its bottom */
#define LABEL_GAP 8 /* from the section label to the row below */
#define LABEL_X 40  /* a section label: the card's x 16 and the row's inset 24 */
#define GROUP_GAP 16
#define CARD_W 448
#define VALUE_GAP 10
#define SWITCH_W 64

/* The A-Z strip and the scroll bar always show where a list can use them: no switch turns them off. */
typedef enum { SW_FADE, SW_SCROLLBAR, SW_BACK, SW_FORWARD, SW_SLIDE, SW_ACTIONS, SW_TRACK, SW_ANIM_MINI, SW_ANIM_NP, SW_COUNT } sw_id_t;

static const char *const names[SW_COUNT] = {TR_MARK("Fade on album covers"), TR_MARK("Scroll bar"), TR_MARK("Swipe right to go back"),
	TR_MARK("Swipe left to go forward"), TR_MARK("Slide between pages"), TR_MARK("Swipe tracks in lists"), TR_MARK("Swipe to change track"), TR_MARK("Mini player"), TR_MARK("Now Playing")};
/* The switches that are a pref alone, read by their users at each touch (skipfx.h, trackswipe.h). */
static const char *const pref_of[SW_COUNT] = {[SW_ACTIONS] = TRACKSWIPE_PREF, [SW_TRACK] = SKIPFX_PREF_SWIPE, [SW_ANIM_MINI] = SKIPFX_PREF_ANIM_MINI,
	[SW_ANIM_NP] = SKIPFX_PREF_ANIM_NP};

/* What else the settings search finds a row by. */
static const char *const words[SW_COUNT] = {
	[SW_FADE] = SET_WORDS("letters, alphabet, a-z strip, hide"),
	[SW_SCROLLBAR] = SET_WORDS("scrollbar, fast scroll"),
	[SW_BACK] = SET_WORDS("gesture, navigation"),
	[SW_FORWARD] = SET_WORDS("gesture, navigation"),
	[SW_SLIDE] = SET_WORDS("animation, transition, motion"),
	[SW_ACTIONS] = SET_WORDS("gesture, queue, add to queue, play next"),
	[SW_TRACK] = SET_WORDS("gesture, skip, next, previous"),
	[SW_ANIM_MINI] = SET_WORDS("motion, skip"),
	[SW_ANIM_NP] = SET_WORDS("motion, skip"),
};

static struct {
	nav_screen_t scr;
	lv_obj_t *col; /* the scrolling column */
	lv_obj_t *sw[SW_COUNT]; /* SW_SCROLLBAR has none: its row shows a choice (sb_value) */
	lv_obj_t *sb_value;
} s;

static bool swipe_pref(const char *key) {
	return strcmp(prefs_get(key, "1"), "0") != 0;
}

static bool is_on(sw_id_t id) {
	switch (id) {
	case SW_FADE:
		return azstrip_autohide();
	case SW_BACK:
		return swipe_pref("nav.swipe_back");
	case SW_FORWARD:
		return swipe_pref("nav.swipe_forward");
	case SW_SLIDE:
		return swipe_pref("nav.page_slide");
	case SW_ACTIONS:
	case SW_TRACK:
	case SW_ANIM_MINI:
	case SW_ANIM_NP:
		return swipe_pref(pref_of[id]);
	default:
		return false; /* SW_SCROLLBAR: a choice, not a switch */
	}
}

/* Now Playing a swipe left away: that swipe goes forward no more, and there is no mini player. */
static bool there(int id) {
	return (id != SW_FORWARD && id != SW_ANIM_MINI) || !nav_np_swipe();
}

static void refresh(void) {
	for (int i = 0; i < SW_COUNT; i++)
		if (s.sw[i]) lv_obj_set_state(s.sw[i], LV_STATE_CHECKED, is_on((sw_id_t)i));
	lv_obj_set_flag(lv_obj_get_parent(s.sw[SW_FORWARD]), LV_OBJ_FLAG_HIDDEN, !there(SW_FORWARD));
	lv_obj_set_flag(lv_obj_get_parent(s.sw[SW_ANIM_MINI]), LV_OBJ_FLAG_HIDDEN, !there(SW_ANIM_MINI));
	lv_label_set_text(s.sb_value, tr(fastscroll_mode_names[fastscroll_mode()]));
}

static void on_scrollbar_choice(void *ud, int choice) {
	(void)ud;
	if (choice < 0 || choice >= FASTSCROLL_MODE_COUNT || (fastscroll_mode_t)choice == fastscroll_mode()) return;
	fastscroll_set_mode((fastscroll_mode_t)choice);
	vlist_fastscroll_refresh_all(); /* every live list's bar: shown or not, column or over the rows */
	lv_label_set_text(s.sb_value, tr(fastscroll_mode_names[fastscroll_mode()]));
}

static void on_scrollbar(lv_event_t *e) {
	(void)e;
	sheet_row_t rows[FASTSCROLL_MODE_COUNT];
	for (int i = 0; i < FASTSCROLL_MODE_COUNT; i++)
		rows[i] = (sheet_row_t){.kind = SHEET_ROW_CHECK, .text = tr(fastscroll_mode_names[i]), .checked = (fastscroll_mode_t)i == fastscroll_mode()};
	sheet_open_rows(tr("Scroll bar"), rows, FASTSCROLL_MODE_COUNT, on_scrollbar_choice, NULL);
}

/* The row's tap: flips the switch and saves at once. */
static void on_row(lv_event_t *e) {
	sw_id_t id = (sw_id_t)(intptr_t)lv_event_get_user_data(e);
	bool on = !is_on(id);
	switch (id) {
	case SW_FADE:
		azstrip_set_autohide(on);
		break;
	case SW_BACK:
		prefs_set("nav.swipe_back", on ? "1" : "0");
		nav_set_swipes(on, is_on(SW_FORWARD));
		break;
	case SW_FORWARD:
		prefs_set("nav.swipe_forward", on ? "1" : "0");
		nav_set_swipes(is_on(SW_BACK), on);
		break;
	case SW_SLIDE:
		prefs_set("nav.page_slide", on ? "1" : "0");
		nav_set_page_slide(on);
		break;
	case SW_ACTIONS:
	case SW_TRACK:
	case SW_ANIM_MINI:
	case SW_ANIM_NP:
		prefs_set(pref_of[id], on ? "1" : "0");
		break;
	default:
		return;
	}
	lv_obj_set_state(s.sw[id], LV_STATE_CHECKED, is_on(id));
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

/* A row's name, in the settings search too. */
static lv_obj_t *make_row(lv_obj_t *card, sw_id_t id, bool last) {
	lv_obj_t *r = kit_setting_row(card, tr(names[id]), last);
	setfind_add(&(setfind_row_t){.page = SCR_LISTS, .id = id, .name = tr(names[id]), .words = words[id],
								 .section = id >= SW_ANIM_MINI ? tr("Track swipe animation") : NULL, .row = r});
	return r;
}

static void make_switch(lv_obj_t *card, sw_id_t id, bool last) {
	lv_obj_t *r = make_row(card, id, last);
	lv_obj_add_event_cb(r, on_row, LV_EVENT_CLICKED, (void *)(intptr_t)id);
	lv_obj_set_width(lv_obj_get_child(r, 0), CARD_W - 2 * KIT_MARGIN - SWITCH_W - VALUE_GAP);
	s.sw[id] = kit_switch(r);
	lv_obj_remove_flag(s.sw[id], LV_OBJ_FLAG_CLICKABLE); /* the row takes the tap */
	lv_obj_align(s.sw[id], LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
}

/* A row naming its choice, with a caret: the tap opens a sheet of the choices. */
static void make_value(lv_obj_t *card, sw_id_t id, lv_event_cb_t cb, bool last) {
	lv_obj_t *r = make_row(card, id, last);
	lv_obj_add_event_cb(r, cb, LV_EVENT_CLICKED, NULL);
	lv_obj_set_width(lv_obj_get_child(r, 0), 200);
	s.sb_value = kit_label(r, type_secondary, ROLE_TEXT_DIM, 160);
	lv_obj_set_style_text_align(s.sb_value, LV_TEXT_ALIGN_RIGHT, 0);
	lv_obj_align(s.sb_value, LV_ALIGN_RIGHT_MID, -(KIT_MARGIN + VALUE_GAP + 16), 0);
	lv_obj_t *caret = kit_icon(r, &icons_r24, ICON_CARET_RIGHT, ROLE_TEXT_FAINT);
	lv_obj_align(caret, LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
}

void lists_page_create(void) {
	lv_obj_t *root = nav_make_root();
	s.scr = (nav_screen_t){.root = root, .show = show, .scroll_y = scroll_y, .grouped = true};
	style_bg(root, ROLE_BG_GROUPED);
	lv_obj_t *header = nav_header(root, tr("Lists and gestures"), true);
	setfind_page(&(setfind_page_t){.page = SCR_LISTS, .title = tr("Lists and gestures"), .there = there});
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
	kit_large_title(spacer(col, KIT_LARGE_TITLE_H), tr("Lists and gestures"), 0);

	lv_obj_t *card = section(col, tr("Lists"));
	make_switch(card, SW_FADE, false);
	make_value(card, SW_SCROLLBAR, on_scrollbar, true);
	spacer(col, GROUP_GAP);
	card = section(col, tr("Gestures"));
	make_switch(card, SW_BACK, false);
	make_switch(card, SW_FORWARD, false);
	make_switch(card, SW_SLIDE, false);
	make_switch(card, SW_ACTIONS, false);
	make_switch(card, SW_TRACK, true);
	spacer(col, GROUP_GAP);
	card = section(col, tr("Track swipe animation"));
	make_switch(card, SW_ANIM_MINI, false);
	make_switch(card, SW_ANIM_NP, true);
	nav_register(SCR_LISTS, &s.scr);
}
