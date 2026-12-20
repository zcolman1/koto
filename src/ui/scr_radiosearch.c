#include "src/ui/scr_radiosearch.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "src/core/lang.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/keyboard.h"
#include "src/ui/kit.h"
#include "src/ui/nav.h"
#include "src/ui/rows.h"
#include "src/ui/scr_radio.h"
#include "src/ui/theme.h"
#include "src/ui/ui.h"
#include "src/ui/vlist.h"

#define ROOT_H (800 - KIT_STATUS_H)
#define BODY_H (ROOT_H - KIT_TOPBAR_H)
#define RESULTS_MAX 50 /* radio.c's most */
#define QUERY_MAX 120
/* The field: as the podcasts' search. */
#define FIELD_X KIT_BAR_TARGET
#define FIELD_W (464 - FIELD_X)
#define FIELD_BOX_H 48
#define FIELD_PAD 16
#define FIELD_GAP 12
#define CLEAR_SIZE 48

static struct {
	nav_screen_t scr;
	lv_obj_t *ta, *clear, *body, *status;
	keyboard_t *kb;
	bool kb_up;   /* the keyboard was up when the page was left */
	vlist_t *list;
	bool fresh;   /* the next show starts afresh */
	bool asked;   /* a search was sent from this page: its results are the list */
	ui_station_t res[RESULTS_MAX]; /* the results as last read */
	size_t n;
	char status_text[128]; /* what the status line shows ("": hidden) */
} s;

static bool visible(void) {
	return s.scr.root && !lv_obj_has_flag(s.scr.root, LV_OBJ_FLAG_HIDDEN);
}

static bool has_text(const char *t) {
	for (; *t; t++)
		if (*t != ' ') return true;
	return false;
}

/* ---- the results ------------------------------------------------------------------ */

/* The status line: "Searching…" while the directory answers, "No stations found" when it did with nothing, the
 * message of a failed search (no connection, or the search failed). */
static void sync_status(const ui_radio_t *st) {
	const char *text = "";
	if (s.asked && st->search == UI_RADIO_SEARCH_SEARCHING) text = tr("Searching\xe2\x80\xa6");
	else if (s.asked && st->search == UI_RADIO_SEARCH_DONE && s.n == 0) text = tr("No stations found");
	else if (s.asked && st->search == UI_RADIO_SEARCH_FAILED) text = st->search_msg;
	if (strcmp(text, s.status_text) == 0) return;
	snprintf(s.status_text, sizeof s.status_text, "%s", text);
	lv_label_set_text(s.status, s.status_text);
	lv_obj_set_flag(s.status, LV_OBJ_FLAG_HIDDEN, !s.status_text[0]);
}

/* The results read again: when the page shows and when the radio says they changed, never per row. */
static void refresh(void) {
	const ui_actions_t *a = ui_actions();
	ui_radio_t st = {0};
	if (a && a->radio_state) a->radio_state(&st);
	s.n = s.asked && a && a->radio_results ? a->radio_results(s.res, RESULTS_MAX) : 0;
	vlist_set_count(s.list, s.n);
	vlist_rebind(s.list);
	sync_status(&st);
}

void radio_search_changed(void) {
	if (visible()) refresh();
}

static void send_search(void) {
	const char *text = lv_textarea_get_text(s.ta);
	const ui_actions_t *a = ui_actions();
	if (!has_text(text) || !a || !a->radio_search) return;
	s.asked = true;
	a->radio_search(text);
	vlist_scroll_to(s.list, 0);
	refresh();
}

/* ---- the keyboard ----------------------------------------------------------------- */

static void kb_show(bool on) {
	keyboard_show(s.kb, on);
	if (on) lv_obj_add_state(s.ta, LV_STATE_FOCUSED);
	else lv_obj_remove_state(s.ta, LV_STATE_FOCUSED);
	lv_obj_set_height(s.body, on ? BODY_H - KBD_H : BODY_H);
}

/* The Search key: the words go, and the keyboard down so the results show. */
static void on_kb_action(void *ud) {
	(void)ud;
	if (!has_text(lv_textarea_get_text(s.ta))) return;
	send_search();
	kb_show(false);
}

static void on_field_click(lv_event_t *e) {
	(void)e;
	if (!keyboard_shown(s.kb)) kb_show(true);
}

static bool owns_touch(int32_t x, int32_t y) {
	return keyboard_owns_touch(s.kb, x, y);
}

static void sync_field(void) {
	if (!s.clear) return; /* the field is being built */
	bool text = lv_textarea_get_text(s.ta)[0] != 0;
	lv_obj_set_flag(s.clear, LV_OBJ_FLAG_HIDDEN, !text);
	keyboard_set_action_enabled(s.kb, has_text(lv_textarea_get_text(s.ta)));
}

static void on_changed(lv_event_t *e) {
	(void)e;
	sync_field();
}

/* The field holds at most QUERY_MAX bytes of UTF-8 (max_length counts characters). */
static void on_insert(lv_event_t *e) {
	const char *add = lv_event_get_param(e);
	/* a delete comes through here too */
	if (!add || ((add[0] == LV_KEY_DEL || add[0] == LV_KEY_BACKSPACE) && !add[1])) return;
	if (strlen(lv_textarea_get_text(s.ta)) + strlen(add) > QUERY_MAX) lv_textarea_set_insert_replace(s.ta, "");
}

/* The clear button empties the field; the results stay until the next search. */
static void on_clear(lv_event_t *e) {
	(void)e;
	lv_textarea_set_text(s.ta, "");
}

/* ---- rows ------------------------------------------------------------------------- */

static bool is_playing(const char *uuid) {
	const char *p = ui_playing_path();
	return strncmp(p, "radio:", 6) == 0 && strcmp(p + 6, uuid) == 0;
}

/* The station alone, and Now Playing. */
static void on_tap(lv_event_t *e) {
	size_t i = vlist_index_of(lv_event_get_current_target(e));
	if (i < s.n) radio_row_play(s.res[i].uuid);
}

/* The +: saved at the end of Radio; the tick: removed. ui_radio_changed binds the row again. */
static void on_side(lv_event_t *e) {
	size_t i = vlist_index_of(lv_obj_get_parent(lv_event_get_current_target(e)));
	const ui_actions_t *a = ui_actions();
	if (i >= s.n || !a) return;
	void (*fn)(const char *) = s.res[i].saved ? a->radio_unsave : a->radio_save;
	if (fn) fn(s.res[i].uuid);
}

static lv_obj_t *make_row(void *ud, lv_obj_t *parent) {
	(void)ud;
	lv_obj_t *r = radio_row_make(parent);
	lv_obj_add_event_cb(lv_obj_get_child(r, RADIO_ROW_SIDE), on_side, LV_EVENT_CLICKED, NULL);
	lv_obj_add_event_cb(r, on_tap, LV_EVENT_SHORT_CLICKED, NULL);
	return r;
}

static void bind_row(void *ud, lv_obj_t *row, size_t index) {
	(void)ud;
	if (index >= s.n) {
		radio_row_bind(row, NULL, ROLE_TEXT);
		radio_row_side(row, NULL, NULL, ROLE_TEXT);
		return;
	}
	const ui_station_t *st = &s.res[index];
	radio_row_bind(row, st, is_playing(st->uuid) ? ROLE_ACCENT : ROLE_TEXT);
	radio_row_side(row, &icons_r24, st->saved ? ICON_CHECK : ICON_PLUS, ROLE_ACCENT);
}

/* ---- the screen ------------------------------------------------------------------- */

static void show(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	if (s.fresh) {
		s.fresh = false;
		s.asked = false;
		lv_textarea_set_text(s.ta, "");
		refresh();
		sync_field();
		keyboard_set_page(s.kb, KBD_PAGE_LETTERS);
		kb_show(true);
		return;
	}
	kb_show(s.kb_up);
	refresh();
	vlist_scroll_to(s.list, scroll_y);
}

static void save_state(char *out, size_t cap) {
	snprintf(out, cap, "%c%c%s", keyboard_shown(s.kb) ? '1' : '0', '0' + (int)keyboard_page(s.kb),
			 lv_textarea_get_text(s.ta));
}

static void restore_state(const char *state) {
	if (strlen(state) < 2) return;
	s.fresh = false; /* Forward must not clear the text */
	lv_textarea_set_text(s.ta, state + 2);
	sync_field();
	keyboard_set_page(s.kb, (kbd_page_t)(state[1] - '0'));
	s.kb_up = state[0] == '1';
	kb_show(s.kb_up);
}

/* Left: the keyboard goes down so the next page has the mini player, and the next visit is afresh. */
static void hide(void) {
	s.kb_up = keyboard_shown(s.kb);
	kb_show(false);
	s.fresh = true;
}

static int32_t scroll_y(void) {
	return vlist_scroll_y(s.list);
}

static void rebind(void) {
	if (visible()) vlist_rebind(s.list);
}

static void style_field(lv_obj_t *ta, int text_x) {
	int pad = (FIELD_BOX_H - lv_font_get_line_height(type_body)) / 2;
	style_text(ta, type_body, ROLE_TEXT);
	style_bg(ta, ROLE_SURFACE);
	lv_obj_set_style_radius(ta, 12, 0);
	lv_obj_set_style_border_width(ta, 0, 0);
	lv_obj_set_style_border_width(ta, 0, LV_STATE_FOCUSED);
	lv_obj_set_style_outline_width(ta, 0, LV_STATE_FOCUS_KEY);
	lv_obj_set_style_pad_left(ta, text_x, 0);
	lv_obj_set_style_pad_right(ta, CLEAR_SIZE, 0);
	lv_obj_set_style_pad_ver(ta, pad, 0);
	lv_obj_set_scrollbar_mode(ta, LV_SCROLLBAR_MODE_OFF);
	style_apply(ta, PROP_TEXT, ROLE_TEXT_DIM, LV_PART_TEXTAREA_PLACEHOLDER);
	style_apply(ta, PROP_BORDER, ROLE_ACCENT, LV_PART_CURSOR | LV_STATE_FOCUSED);
	lv_obj_set_style_border_width(ta, 2, LV_PART_CURSOR | LV_STATE_FOCUSED);
	lv_obj_set_style_anim_duration(ta, 0, LV_PART_CURSOR | LV_STATE_FOCUSED); /* a steady cursor: no endless animation */
}

void radio_search_create(void) {
	s.fresh = true;
	lv_obj_t *root = nav_make_root();
	s.scr = (nav_screen_t){.root = root, .show = show, .scroll_y = scroll_y, .now_playing_changed = rebind,
						   .art_ready = rebind, .hide = hide, .save_state = save_state, .restore_state = restore_state,
						   .owns_touch = owns_touch};
	lv_obj_t *header = nav_header(root, tr("Search"), true); /* the next page's back label */
	nav_header_set_labels(header, false, false);

	lv_obj_t *target = lv_obj_create(header);
	lv_obj_remove_style_all(target);
	lv_obj_set_pos(target, FIELD_X, 0);
	lv_obj_set_size(target, FIELD_W, KIT_TOPBAR_H);
	lv_obj_remove_flag(target, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(target, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(target, on_field_click, LV_EVENT_CLICKED, NULL);

	int box_y = (KIT_TOPBAR_H - FIELD_BOX_H) / 2;
	lv_obj_t *mag = kit_icon(header, &icons_r24, ICON_MAGNIFYING_GLASS, ROLE_TEXT_DIM);
	lv_obj_update_layout(mag);
	int text_x = FIELD_PAD + lv_obj_get_width(mag) + FIELD_GAP;
	s.ta = lv_textarea_create(header);
	style_field(s.ta, text_x);
	lv_textarea_set_one_line(s.ta, true);
	lv_textarea_set_placeholder_text(s.ta, tr("Search stations"));
	lv_textarea_set_max_length(s.ta, QUERY_MAX);
	lv_obj_set_pos(s.ta, FIELD_X, box_y);
	lv_obj_set_size(s.ta, FIELD_W, FIELD_BOX_H);
	lv_obj_add_event_cb(s.ta, on_insert, LV_EVENT_INSERT, NULL);
	lv_obj_add_event_cb(s.ta, on_changed, LV_EVENT_VALUE_CHANGED, NULL);
	lv_obj_add_event_cb(s.ta, on_field_click, LV_EVENT_CLICKED, NULL);
	lv_obj_move_foreground(mag);
	lv_obj_set_pos(mag, FIELD_X + FIELD_PAD, box_y + (FIELD_BOX_H - lv_obj_get_height(mag)) / 2);

	s.clear = lv_obj_create(header);
	lv_obj_remove_style_all(s.clear);
	lv_obj_set_size(s.clear, CLEAR_SIZE, CLEAR_SIZE);
	lv_obj_set_pos(s.clear, FIELD_X + FIELD_W - CLEAR_SIZE, box_y);
	lv_obj_remove_flag(s.clear, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(s.clear, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(s.clear, on_clear, LV_EVENT_CLICKED, NULL);
	lv_obj_center(kit_icon(s.clear, &icons_f24, ICON_X_CIRCLE, ROLE_TEXT_DIM));
	lv_obj_add_flag(s.clear, LV_OBJ_FLAG_HIDDEN);

	s.body = rows_body(root);
	s.list = vlist_create(s.body, KIT_ROW_H, 0, make_row, bind_row, NULL);
	vlist_set_fastscroll(s.list, NULL, NULL);
	nav_header_track(header, vlist_scroller(s.list));
	s.status = lv_label_create(s.body);
	style_text(s.status, type_body, ROLE_TEXT_DIM);
	lv_obj_align(s.status, LV_ALIGN_TOP_MID, 0, 32);
	lv_obj_add_flag(s.status, LV_OBJ_FLAG_HIDDEN);

	s.kb = keyboard_create(root, s.ta, tr("Search"), on_kb_action, NULL);
	keyboard_set_action_enabled(s.kb, false);
	kb_show(false);
	nav_register(SCR_RADIO_SEARCH, &s.scr);
}
