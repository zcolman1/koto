#include "src/ui/scr_setsearch.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "src/core/lang.h"
#include "src/core/prefs.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/hilite.h"
#include "src/ui/keyboard.h"
#include "src/ui/kit.h"
#include "src/ui/nav.h"
#include "src/ui/nighttint.h"
#include "src/ui/recents.h"
#include "src/ui/rows.h"
#include "src/ui/setfind.h"
#include "src/ui/style.h"
#include "src/ui/theme.h"
#include "src/ui/vlist.h"

#define ROOT_H (800 - KIT_STATUS_H)
#define BODY_H (ROOT_H - KIT_TOPBAR_H)
#define QUERY_MAX 64
/* The field: as Library's search. */
#define FIELD_X KIT_BAR_TARGET
#define FIELD_W (464 - FIELD_X)
#define FIELD_BOX_H 48
#define FIELD_PAD 16
#define FIELD_GAP 12
#define CLEAR_SIZE 48

/* The settings last opened, as Search has its recent searches. What was typed is not kept: a few letters say little. */
#define RECENT_HEAD_H KIT_TOUCH_MIN
#define RECENT_TEXT_X (KIT_MARGIN + 28 + 16) /* after its icon */
#define RECENT_PREF "search.settings" /* recents_line's, of setfind_key's */

enum { C_TITLE = 1, C_SUB = 2, C_CLOCK = -1 }; /* a rows_make_text row's children, and the icon added last */

static struct {
	nav_screen_t scr;
	lv_obj_t *ta, *clear, *body, *none;
	keyboard_t *kb;
	bool kb_up; /* the keyboard was up when the page was left */
	vlist_t *list;
	bool fresh; /* the next show starts afresh */
	uint8_t found[SETMATCH_MAX]; /* what the list shows */
	size_t n;
	recents_t recents;
	bool recent; /* the list shows them */
	uint32_t read_at; /* lv_tick_get at the last setfind_refresh */
} s;

static bool visible(void) {
	return !lv_obj_has_flag(s.scr.root, LV_OBJ_FLAG_HIDDEN);
}

static bool has_text(const char *t) {
	for (; *t; t++)
		if (*t != ' ') return true;
	return false;
}

/* ---- the results ------------------------------------------------------------------ */

#define READ_AGAIN_MS 1000

/* Reads what is there to find: at each show, and while the page shows at the first key after a while and at a tap, as the
 * Control Panel can change it over the page. Not at every key: it reads files. */
static void read_there(void) {
	setfind_refresh();
	s.read_at = lv_tick_get();
}

/* Those of the recent settings that are there now. */
static void list_recents(void) {
	s.n = 0;
	for (size_t i = 0; i < s.recents.n; i++) {
		size_t at = setfind_by_key(s.recents.q[i]);
		if (at != SIZE_MAX) s.found[s.n++] = (uint8_t)at;
	}
}

static void save_recents(void) {
	char line[RECENTS_LINE_CAP];
	recents_line(&s.recents, line, sizeof line);
	prefs_set(RECENT_PREF, line);
}

/* At each key, at once: some hundred short names. */
static void search(void) {
	const char *query = lv_textarea_get_text(s.ta);
	if (has_text(query)) s.n = setfind_search(query, s.found);
	else list_recents();
	bool recent = s.n > 0 && !has_text(query);
	if (recent != s.recent) {
		s.recent = recent;
		lv_obj_set_flag(vlist_header(s.list), LV_OBJ_FLAG_HIDDEN, !recent);
		vlist_set_header_h(s.list, recent ? RECENT_HEAD_H : 0);
	}
	vlist_set_count(s.list, s.n);
	vlist_rebind(s.list);
	lv_obj_set_flag(s.none, LV_OBJ_FLAG_HIDDEN, s.n > 0 || !has_text(query));
}

static void on_tap(lv_event_t *e) {
	size_t i = vlist_index_of(lv_event_get_current_target(e));
	char key[SETFIND_KEY_CAP];
	if (i >= s.n) return;
	read_there();
	if (!setfind_there(s.found[i])) { /* gone since it was listed */
		search();
		return;
	}
	setfind_key(s.found[i], key);
	if (recents_add(&s.recents, key)) save_recents();
	setfind_open(s.found[i]);
}

static void on_recents_clear(lv_event_t *e) {
	(void)e;
	s.recents.n = 0;
	save_recents();
	search();
}

static void make_recent_head(lv_obj_t *head) {
	lv_obj_t *l = kit_section_label(head, tr("Recent"), KIT_MARGIN, (RECENT_HEAD_H - lv_font_get_line_height(type_caption)) / 2);
	lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_t *b = lv_obj_create(head);
	lv_obj_remove_style_all(b);
	lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(b, on_recents_clear, LV_EVENT_CLICKED, NULL);
	kit_press_fade(b);
	lv_obj_t *t = lv_label_create(b);
	style_text(t, type_secondary, ROLE_ACCENT);
	lv_label_set_text(t, tr("Clear"));
	lv_obj_center(t);
	lv_obj_update_layout(t);
	lv_obj_set_size(b, lv_obj_get_width(t) + 2 * KIT_MARGIN, RECENT_HEAD_H);
	lv_obj_align(b, LV_ALIGN_TOP_RIGHT, 0, 0);
}

static lv_obj_t *make_row(void *ud, lv_obj_t *parent) {
	lv_obj_t *r = rows_make_text(ud, parent);
	lv_obj_align(kit_icon(r, &icons_r28, ICON_CLOCK_COUNTER_CLOCKWISE, ROLE_TEXT_DIM), LV_ALIGN_LEFT_MID, KIT_MARGIN, 0);
	lv_obj_add_event_cb(r, on_tap, LV_EVENT_SHORT_CLICKED, NULL);
	return r;
}

/* The name with what matched in the accent, as Library's search marks a title (its match_text says when not). */
static void bind_row(void *ud, lv_obj_t *row, size_t index) {
	(void)ud;
	char where[256] = "", marked[256];
	const char *name = index < s.n ? setfind_name(s.found[index]) : "";
	lv_obj_t *label = lv_obj_get_child(row, C_TITLE);
	size_t start, len;
	lv_obj_set_flag(lv_obj_get_child(row, C_CLOCK), LV_OBJ_FLAG_HIDDEN, !s.recent);
	rows_text_inset(row, s.recent ? RECENT_TEXT_X : KIT_MARGIN);
	bool mark = hilite_find(name, lv_textarea_get_text(s.ta), &start, &len) &&
				lv_text_get_width(name, (uint32_t)strlen(name), type_body, 0) <= lv_obj_get_style_width(label, 0);
	if (index < s.n) setfind_where(s.found[index], where, sizeof where);
	if (mark) hilite_markup(marked, sizeof marked, name, start, len, nighttint_rgb(style_rgb(ROLE_ACCENT)));
	lv_label_set_recolor(label, mark);
	rows_bind(row, NULL, mark ? marked : name, ROLE_TEXT, where, NULL);
}

/* ---- the keyboard and the field --------------------------------------------------- */

static void kb_show(bool on) {
	keyboard_show(s.kb, on);
	if (on) lv_obj_add_state(s.ta, LV_STATE_FOCUSED);
	else lv_obj_remove_state(s.ta, LV_STATE_FOCUSED);
	lv_obj_set_height(s.body, on ? BODY_H - KBD_H : BODY_H);
}

/* The Done key: the results are there already; the keyboard goes down so more of them show. */
static void on_kb_action(void *ud) {
	(void)ud;
	kb_show(false);
}

static void on_field_click(lv_event_t *e) {
	(void)e;
	if (!keyboard_shown(s.kb)) kb_show(true);
}

static bool owns_touch(int32_t x, int32_t y) {
	return keyboard_owns_touch(s.kb, x, y);
}

static void on_changed(lv_event_t *e) {
	(void)e;
	if (!s.list) return; /* the page is being built */
	lv_obj_set_flag(s.clear, LV_OBJ_FLAG_HIDDEN, lv_textarea_get_text(s.ta)[0] == '\0');
	vlist_scroll_to(s.list, 0); /* the best match first */
	if (visible() && lv_tick_elaps(s.read_at) >= READ_AGAIN_MS) read_there();
	search();
}

/* The field holds at most QUERY_MAX bytes of UTF-8 (max_length counts characters). */
static void on_insert(lv_event_t *e) {
	const char *add = lv_event_get_param(e);
	if (!add || ((add[0] == LV_KEY_DEL || add[0] == LV_KEY_BACKSPACE) && !add[1])) return; /* a delete comes through here too */
	if (strlen(lv_textarea_get_text(s.ta)) + strlen(add) > QUERY_MAX) lv_textarea_set_insert_replace(s.ta, "");
}

static void on_clear(lv_event_t *e) {
	(void)e;
	lv_textarea_set_text(s.ta, "");
	kb_show(true);
}

/* ---- the screen ------------------------------------------------------------------- */

static void show(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	read_there();
	if (s.fresh) {
		s.fresh = false;
		s.kb_up = true; /* for a slide's end, which shows the page again */
		lv_textarea_set_text(s.ta, "");
		keyboard_set_page(s.kb, KBD_PAGE_LETTERS);
		kb_show(true);
		search();
		return;
	}
	kb_show(s.kb_up);
	search();
	vlist_scroll_to(s.list, s.recent ? 0 : scroll_y); /* the one just opened is now the first of the recent ones */
}

static void save_state(char *out, size_t cap) {
	snprintf(out, cap, "%c%c%s", keyboard_shown(s.kb) ? '1' : '0', '0' + (int)keyboard_page(s.kb), lv_textarea_get_text(s.ta));
}

static void restore_state(const char *state) {
	if (strlen(state) < 2) return;
	s.fresh = false; /* Back and Forward keep the text */
	lv_textarea_set_text(s.ta, state + 2);
	keyboard_set_page(s.kb, (kbd_page_t)(state[1] - '0'));
	s.kb_up = state[0] == '1';
	kb_show(s.kb_up);
}

/* Left: the keyboard goes down so the next page has the mini player. */
static void hide(void) {
	s.kb_up = keyboard_shown(s.kb);
	kb_show(false);
}

static int32_t scroll_y(void) {
	return vlist_scroll_y(s.list);
}

void setsearch_changed(void) {
	if (!s.list || !visible()) return;
	read_there();
	search();
}

void setsearch_open(void) {
	s.fresh = true;
	nav_go(SCR_SET_SEARCH, 0);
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

void setsearch_create(void) {
	s.fresh = true;
	lv_obj_t *root = nav_make_root();
	s.scr = (nav_screen_t){.root = root, .show = show, .scroll_y = scroll_y, .now_playing_changed = setsearch_changed,
						   .hide = hide, .save_state = save_state, .restore_state = restore_state,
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
	lv_textarea_set_placeholder_text(s.ta, tr("Search settings"));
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
	recents_parse(&s.recents, prefs_get(RECENT_PREF, ""));
	s.list = vlist_create(s.body, KIT_ROW_H, RECENT_HEAD_H, make_row, bind_row, NULL);
	make_recent_head(vlist_header(s.list));
	s.recent = true; /* search puts its head away */
	nav_header_track(header, vlist_scroller(s.list));
	s.none = lv_label_create(s.body);
	style_text(s.none, type_body, ROLE_TEXT_DIM);
	lv_obj_align(s.none, LV_ALIGN_TOP_MID, 0, 32);
	lv_label_set_text(s.none, tr("No results"));
	lv_obj_add_flag(s.none, LV_OBJ_FLAG_HIDDEN);

	s.kb = keyboard_create(root, s.ta, tr("Done"), on_kb_action, NULL);
	kb_show(false);
	nav_register(SCR_SET_SEARCH, &s.scr);
}
