#include "src/ui/scr_podsearch.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "src/app/podcasts.h"
#include "src/core/lang.h"
#include "src/ui/fmt.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/keyboard.h"
#include "src/ui/kit.h"
#include "src/ui/nav.h"
#include "src/ui/rows.h"
#include "src/ui/scr_show.h"
#include "src/ui/sheet.h"
#include "src/ui/theme.h"
#include "src/ui/ui.h"
#include "src/ui/vlist.h"

#define ROOT_H (800 - KIT_STATUS_H)
#define BODY_H (ROOT_H - KIT_TOPBAR_H)
#define ART_SHOWN 72 /* the cover, as the spec has it; made at the next thumbnail size up */
#define ART_MADE 160
#define ROW_H 88
#define TEXT_X (KIT_MARGIN + ART_SHOWN + 16)
#define TICK_W 40 /* the tick's room at the right */
#define QUERY_MAX 120
/* The field: as Library's search. */
#define FIELD_X KIT_BAR_TARGET
#define FIELD_W (464 - FIELD_X)
#define FIELD_BOX_H 48
#define FIELD_PAD 16
#define FIELD_GAP 12
#define CLEAR_SIZE 48

enum { C_ART, C_TITLE, C_SUB, C_LINE, C_TICK }; /* a row's children */

static struct {
	nav_screen_t scr;
	lv_obj_t *ta, *clear, *body, *status;
	keyboard_t *kb;
	bool kb_up;     /* the keyboard was up when the page was left */
	vlist_t *list;
	bool fresh;     /* the next show starts afresh */
	bool keep;      /* the page is being left for a show's: it keeps its text and results */
	bool asked;     /* a search was sent from this page: its results are the list */
	unsigned version;   /* pod_results_version as the rows were bound */
	const char *status_text; /* what the status line shows (NULL: hidden) */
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

static size_t result_count(void) {
	return s.asked ? pod_results(NULL) : 0;
}

/* The status line: "Searching…" while Apple answers, "No shows found" when it did with nothing. A failure is the
 * toast's. */
static void sync_status(void) {
	const char *text = NULL;
	if (s.asked && pod_busy(NULL, NULL) == POD_SEARCHING) text = tr("Searching\xe2\x80\xa6");
	else if (s.asked && result_count() == 0 && pod_search_ok()) text = tr("No shows found");
	if (text == s.status_text) return;
	s.status_text = text;
	if (text) lv_label_set_text(s.status, text);
	if (text) lv_obj_remove_flag(s.status, LV_OBJ_FLAG_HIDDEN);
	else lv_obj_add_flag(s.status, LV_OBJ_FLAG_HIDDEN);
}

/* Something changed in the podcasts: results, covers, a show followed; the rows are bound again only when the
 * results changed (not at a download's progress). */
static void pod_changed(void) {
	if (!visible()) return;
	unsigned version = pod_results_version();
	if (version != s.version) {
		s.version = version;
		vlist_set_count(s.list, result_count());
		vlist_rebind(s.list);
	}
	sync_status();
}

static void send_search(void) {
	const char *text = lv_textarea_get_text(s.ta);
	if (!has_text(text)) return;
	s.asked = true;
	pod_search(text);
	vlist_set_count(s.list, 0);
	vlist_scroll_to(s.list, 0);
	sync_status();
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
	if (text) lv_obj_remove_flag(s.clear, LV_OBJ_FLAG_HIDDEN);
	else lv_obj_add_flag(s.clear, LV_OBJ_FLAG_HIDDEN);
	keyboard_set_action_enabled(s.kb, has_text(lv_textarea_get_text(s.ta)));
}

static void on_changed(lv_event_t *e) {
	(void)e;
	sync_field();
}

/* The field holds at most QUERY_MAX bytes of UTF-8 (max_length counts characters). */
static void on_insert(lv_event_t *e) {
	const char *add = lv_event_get_param(e);
	if (!add || ((add[0] == LV_KEY_DEL || add[0] == LV_KEY_BACKSPACE) && !add[1])) return; /* a delete comes through here too */
	if (strlen(lv_textarea_get_text(s.ta)) + strlen(add) > QUERY_MAX) lv_textarea_set_insert_replace(s.ta, "");
}

/* The clear button empties the field; the results stay until the next search. */
static void on_clear(lv_event_t *e) {
	(void)e;
	lv_textarea_set_text(s.ta, "");
}

/* ---- rows ------------------------------------------------------------------------- */

/* A show's page opens, followed or kept for its downloads (Subscribe there follows it again); another's preview
 * (subscribed to from there). */
static void on_tap(lv_event_t *e) {
	const pod_result_t *r;
	size_t n = pod_results(&r), i = vlist_index_of(lv_event_get_current_target(e));
	if (!s.asked || i >= n) return;
	int64_t id;
	s.keep = true;
	if (pod_show_of(r[i].feed, &id)) nav_go(SCR_SHOW, (intptr_t)id);
	else show_page_preview(r[i].feed);
}

/* A row's title and author stop clear of the tick, which keeps to the row's margin (aligned there): the
 * fast-scroll bar moves it in. */
static void row_size(lv_event_t *e) {
	lv_obj_t *r = lv_event_get_target(e);
	int32_t w = lv_obj_get_width(r) - KIT_MARGIN - TICK_W - TEXT_X;
	for (int c = C_TITLE; c <= C_SUB; c++)
		if (w > 0 && lv_obj_get_style_width(lv_obj_get_child(r, c), LV_PART_MAIN) != w) lv_obj_set_width(lv_obj_get_child(r, c), w);
}

static lv_obj_t *make_row(void *ud, lv_obj_t *parent) {
	(void)ud;
	lv_obj_t *r = lv_obj_create(parent);
	lv_obj_remove_style_all(r);
	style_press_only(r, ROLE_SURFACE);
	lv_obj_remove_flag(r, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(r, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_t *art = rows_art_create_capped(r, ART_MADE, ART_SHOWN);
	lv_obj_set_pos(art, KIT_MARGIN, (ROW_H - ART_SHOWN) / 2);
	int body = lv_font_get_line_height(type_body), sec = lv_font_get_line_height(type_secondary);
	int w = 480 - KIT_MARGIN - TICK_W - TEXT_X, y = (ROW_H - body - sec) / 2;
	lv_obj_t *t = kit_label(r, type_body, ROLE_TEXT, w);
	lv_obj_set_pos(t, TEXT_X, y);
	lv_obj_t *a = kit_label(r, type_secondary, ROLE_TEXT_DIM, w);
	lv_obj_set_pos(a, TEXT_X, y + body);
	rows_line(r, TEXT_X);
	lv_obj_t *tick = kit_icon(r, &icons_r24, ICON_CHECK, ROLE_ACCENT);
	lv_obj_align(tick, LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
	lv_obj_add_event_cb(r, row_size, LV_EVENT_SIZE_CHANGED, NULL);
	lv_obj_add_event_cb(r, on_tap, LV_EVENT_SHORT_CLICKED, NULL);
	return r;
}

static void bind_row(void *ud, lv_obj_t *row, size_t index) {
	(void)ud;
	const pod_result_t *r;
	size_t n = s.asked ? pod_results(&r) : 0;
	if (index >= n) {
		rows_art_bind(lv_obj_get_child(row, C_ART), NULL);
		kit_label_set(lv_obj_get_child(row, C_TITLE), "");
		kit_label_set(lv_obj_get_child(row, C_SUB), "");
		lv_obj_add_flag(lv_obj_get_child(row, C_TICK), LV_OBJ_FLAG_HIDDEN);
		return;
	}
	lib_album_t cover = {0};
	snprintf(cover.cover, sizeof cover.cover, "%s", r[index].cover_key);
	rows_art_bind(lv_obj_get_child(row, C_ART), &cover); /* flat until the thumbnail is made */
	kit_label_set(lv_obj_get_child(row, C_TITLE), r[index].title);
	kit_label_set(lv_obj_get_child(row, C_SUB), r[index].author);
	if (r[index].followed) lv_obj_remove_flag(lv_obj_get_child(row, C_TICK), LV_OBJ_FLAG_HIDDEN);
	else lv_obj_add_flag(lv_obj_get_child(row, C_TICK), LV_OBJ_FLAG_HIDDEN);
}

/* ---- the screen ------------------------------------------------------------------- */

static void show(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	s.keep = false;
	if (s.fresh) {
		s.fresh = false;
		s.asked = false;
		lv_textarea_set_text(s.ta, "");
		vlist_set_count(s.list, 0);
		sync_field();
		sync_status();
		keyboard_set_page(s.kb, KBD_PAGE_LETTERS);
		kb_show(true);
		return;
	}
	kb_show(s.kb_up);
	s.version = pod_results_version();
	vlist_set_count(s.list, result_count());
	vlist_rebind(s.list);
	vlist_scroll_to(s.list, scroll_y);
	sync_status();
}

static void save_state(char *out, size_t cap) {
	snprintf(out, cap, "%c%c%s", keyboard_shown(s.kb) ? '1' : '0', '0' + (int)keyboard_page(s.kb), lv_textarea_get_text(s.ta));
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

/* Left: the keyboard goes down so the next page has the mini player; left for anywhere but a show's page, the next
 * visit is afresh. */
static void hide(void) {
	s.kb_up = keyboard_shown(s.kb);
	kb_show(false);
	if (!s.keep) s.fresh = true;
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

void pod_search_create(void) {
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
	lv_textarea_set_placeholder_text(s.ta, tr("Search podcasts"));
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
	s.list = vlist_create(s.body, ROW_H, 0, make_row, bind_row, NULL);
	vlist_set_fastscroll(s.list, NULL, NULL);
	nav_header_track(header, vlist_scroller(s.list));
	s.status = lv_label_create(s.body);
	style_text(s.status, type_body, ROLE_TEXT_DIM);
	lv_obj_align(s.status, LV_ALIGN_TOP_MID, 0, 32);
	lv_obj_add_flag(s.status, LV_OBJ_FLAG_HIDDEN);

	s.kb = keyboard_create(root, s.ta, tr("Search"), on_kb_action, NULL);
	keyboard_set_action_enabled(s.kb, false);
	kb_show(false);
	pod_listen(pod_changed);
	nav_register(SCR_POD_SEARCH, &s.scr);
}

/* ---- Import from file ------------------------------------------------------------- */

static struct {
	char (*paths)[512];
	size_t n;
} imp;

static void import_chosen(void *ud, int choice) {
	(void)ud;
	if (choice >= 0 && (size_t)choice < imp.n) pod_import(imp.paths[choice]);
	free(imp.paths);
	imp.paths = NULL;
	imp.n = 0;
}

void pod_import_sheet(void) {
	free(imp.paths);
	imp.n = pod_opml_files(&imp.paths);
	if (!imp.n) {
		imp.paths = NULL;
		sheet_open_text(tr("Import from file"), tr("No .opml files found on the card"));
		return;
	}
	if (imp.n > SHEET_MAX_ROWS) imp.n = SHEET_MAX_ROWS; /* newest first */
	sheet_row_t rows[SHEET_MAX_ROWS];
	char names[SHEET_MAX_ROWS][160], dates[SHEET_MAX_ROWS][64];
	for (size_t i = 0; i < imp.n; i++) {
		const char *slash = strrchr(imp.paths[i], '/');
		snprintf(names[i], sizeof names[i], "%s", slash ? slash + 1 : imp.paths[i]);
		struct stat st;
		dates[i][0] = 0;
		if (stat(imp.paths[i], &st) == 0) {
			struct tm tm;
			time_t t = st.st_mtime;
			if (localtime_r(&t, &tm)) fmt_date(dates[i], sizeof dates[i], (int64_t)t);
		}
		rows[i] = (sheet_row_t){.kind = SHEET_ROW_VALUE, .text = names[i], .value = dates[i], .stack = true, .no_caret = false};
	}
	sheet_open_rows(tr("Import from file"), rows, imp.n, import_chosen, NULL);
}
