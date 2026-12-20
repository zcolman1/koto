#include "src/ui/scr_radio.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "src/core/lang.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/kit.h"
#include "src/ui/nav.h"
#include "src/ui/nowplaying.h"
#include "src/ui/nplogic.h"
#include "src/ui/rows.h"
#include "src/ui/sheet.h"
#include "src/ui/theme.h"
#include "src/ui/vlist.h"

#define STATIONS_MAX 200 /* radio.c's most saved */
#define ART 64
#define SIDE_W KIT_TOUCH_MIN
#define TEXT_W (480 - SIDE_W - ROWS_TEXT_X)
#define EDIT_W 120 /* the bar's Edit / Done target, left of the search button */
#define NONE_H 72  /* the note's band under the large title, with no stations */
#define LIST_TOP (KIT_STATUS_H + KIT_TOPBAR_H) /* where the list is on the screen */
#define H 800
#define AUTOSCROLL_MS 16

enum { C_ART, C_ICON, C_TITLE, C_LINE, C_SEP }; /* a row's children before the side target (RADIO_ROW_SIDE) */

static struct {
	nav_screen_t scr;
	lv_obj_t *body, *header, *edit, *edit_label, *flt;
	vlist_t *list;
	ui_station_t *st; /* the saved stations as last read, STATIONS_MAX of room */
	size_t n;
	bool empty;       /* the list's header holds the note and the Search row */
	char sheet_uuid[40]; /* the station whose hold sheet is open */
	/* Edit: handles on the rows; a drag lifts a row (s.from) over a drop slot, the touch read by a timer. */
	bool editing, dirty, lifting;
	size_t from, slot;
	int32_t grab, finger_y;
	int32_t row_w; /* the rows' width as last bound: 480, or less beside the fast-scroll bar */
	lv_timer_t *drag_timer;
	lv_indev_t *drag_indev;
} s;

static bool visible(void) {
	return s.scr.root && !lv_obj_has_flag(s.scr.root, LV_OBJ_FLAG_HIDDEN);
}

/* ---- a station's row (the search page's too) ------------------------------------------------------------------ */

/* Beside the fast-scroll bar a row is narrower: the side target keeps to its right edge (aligned there), the
 * text clear of it. */
static void radio_row_size(lv_event_t *e) {
	lv_obj_t *r = lv_event_get_target(e);
	int32_t w = lv_obj_get_width(r) - SIDE_W - ROWS_TEXT_X;
	for (int c = C_TITLE; c <= C_LINE; c++)
		if (w > 0 && lv_obj_get_style_width(lv_obj_get_child(r, c), LV_PART_MAIN) != w) lv_obj_set_width(lv_obj_get_child(r, c), w);
}

lv_obj_t *radio_row_make(lv_obj_t *parent) {
	lv_obj_t *r = lv_obj_create(parent);
	lv_obj_remove_style_all(r);
	lv_obj_set_size(r, 480, KIT_ROW_H);
	style_press_only(r, ROLE_SURFACE);
	lv_obj_remove_flag(r, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(r, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_t *art = rows_art_create(r, ART);
	lv_obj_set_pos(art, KIT_MARGIN, (KIT_ROW_H - ART) / 2);
	lv_obj_t *icon = kit_icon(r, &icons_r32, ICON_RADIO, ROLE_TEXT_DIM); /* over the flat art while there is no logo */
	lv_obj_update_layout(icon);
	lv_obj_set_pos(icon, KIT_MARGIN + (ART - lv_obj_get_width(icon)) / 2, (KIT_ROW_H - lv_obj_get_height(icon)) / 2);
	int body = lv_font_get_line_height(type_body), sec = lv_font_get_line_height(type_secondary);
	int y = (KIT_ROW_H - body - sec) / 2;
	lv_obj_t *t = kit_label(r, type_body, ROLE_TEXT, TEXT_W);
	lv_obj_set_pos(t, ROWS_TEXT_X, y);
	lv_obj_t *l = kit_label(r, type_secondary, ROLE_TEXT_DIM, TEXT_W);
	lv_obj_set_pos(l, ROWS_TEXT_X, y + body);
	rows_line(r, ROWS_TEXT_X);
	lv_obj_t *side = lv_obj_create(r);
	lv_obj_remove_style_all(side);
	lv_obj_set_size(side, SIDE_W, KIT_ROW_H);
	lv_obj_align(side, LV_ALIGN_TOP_RIGHT, 0, 0);
	lv_obj_remove_flag(side, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(side, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);
	lv_label_create(side);
	lv_obj_add_event_cb(r, radio_row_size, LV_EVENT_SIZE_CHANGED, NULL);
	return r;
}

void radio_row_bind(lv_obj_t *row, const ui_station_t *st, role_t title_role) {
	lv_obj_t *art = lv_obj_get_child(row, C_ART), *icon = lv_obj_get_child(row, C_ICON);
	lv_obj_t *title = lv_obj_get_child(row, C_TITLE), *line = lv_obj_get_child(row, C_LINE);
	if (!st) {
		rows_art_bind(art, NULL);
		lv_obj_add_flag(icon, LV_OBJ_FLAG_HIDDEN);
		kit_label_set(title, "");
		kit_label_set(line, "");
		return;
	}
	lib_album_t logo = {0};
	snprintf(logo.cover, sizeof logo.cover, "%s", st->logo);
	rows_art_bind(art, st->logo[0] ? &logo : NULL); /* flat until the thumbnail is made */
	lv_obj_set_flag(icon, LV_OBJ_FLAG_HIDDEN, st->logo[0] != 0);
	kit_label_set(title, st->name);
	style_text(title, NULL, title_role);
	kit_label_set(line, st->line);
}

void radio_row_side(lv_obj_t *row, const lv_font_t *font, const char *glyph, role_t role) {
	lv_obj_t *side = lv_obj_get_child(row, RADIO_ROW_SIDE), *l = lv_obj_get_child(side, 0);
	lv_obj_set_flag(side, LV_OBJ_FLAG_HIDDEN, glyph == NULL);
	if (!glyph) return;
	style_text(l, font, role);
	lv_label_set_text(l, glyph);
	lv_obj_remove_flag(l, LV_OBJ_FLAG_HIDDEN);
	lv_obj_center(l);
}

void radio_row_play(const char *uuid) {
	const ui_actions_t *a = ui_actions();
	if (!a || !a->radio_play || !uuid) return;
	char path[64];
	snprintf(path, sizeof path, "radio:%s", uuid);
	nowplaying_open_soon();
	a->radio_play(uuid);
	if (strcmp(ui_playing_path(), path) == 0) nowplaying_open(); /* loaded already: no other track comes to open it */
}

/* ---- the stations ---------------------------------------------------------------------------------------------- */

static bool is_playing(const char *uuid) {
	const char *p = ui_playing_path();
	return strncmp(p, "radio:", 6) == 0 && strcmp(p + 6, uuid) == 0;
}

static void bind_entry(lv_obj_t *row, size_t i) {
	if (i >= s.n) radio_row_bind(row, NULL, ROLE_TEXT);
	else radio_row_bind(row, &s.st[i], is_playing(s.st[i].uuid) ? ROLE_ACCENT : ROLE_TEXT);
}

static void bind_row(void *ud, lv_obj_t *row, size_t i) {
	(void)ud;
	/* In Edit the handle shows (its glyph not in the gap a lifted row leaves); while a row is lifted the others show
	 * the places np_drag_map gives. */
	if (lv_obj_get_width(row) > 0) s.row_w = lv_obj_get_width(row);
	if (s.editing) radio_row_side(row, &icons_r28, ICON_LIST, ROLE_TEXT_DIM);
	else radio_row_side(row, NULL, NULL, ROLE_TEXT);
	bool gap = s.lifting && i == s.slot;
	lv_obj_t *glyph = lv_obj_get_child(lv_obj_get_child(row, RADIO_ROW_SIDE), 0);
	lv_obj_set_flag(glyph, LV_OBJ_FLAG_HIDDEN, gap);
	if (gap) radio_row_bind(row, NULL, ROLE_TEXT);
	else bind_entry(row, s.lifting ? np_drag_map(i, s.from, s.slot) : i);
}

static void on_tap(lv_event_t *e) {
	size_t i = vlist_index_of(lv_event_get_current_target(e));
	if (!s.editing && i < s.n) radio_row_play(s.st[i].uuid);
}

static void on_remove_chosen(void *ud, int choice) {
	(void)ud;
	const ui_actions_t *a = ui_actions();
	if (choice == 0 && a && a->radio_unsave) a->radio_unsave(s.sheet_uuid); /* ui_radio_changed reads the page again */
}

static void on_long(lv_obj_t *row) {
	size_t i = vlist_index_of(row);
	if (s.editing || i >= s.n) return;
	snprintf(s.sheet_uuid, sizeof s.sheet_uuid, "%s", s.st[i].uuid);
	const sheet_row_t rows[] = {
		{.kind = SHEET_ROW_ACTION, .text = tr("Remove from Radio"), .red = true},
		{.kind = SHEET_ROW_ACTION, .text = tr("Cancel")},
	};
	sheet_open_rows(s.st[i].name, rows, 2, on_remove_chosen, NULL);
}

static void on_handle_press(lv_event_t *e);
static void on_handle_release(lv_event_t *e);

static lv_obj_t *make_row(void *ud, lv_obj_t *parent) {
	(void)ud;
	lv_obj_t *r = radio_row_make(parent);
	lv_obj_t *side = lv_obj_get_child(r, RADIO_ROW_SIDE);
	lv_obj_add_event_cb(side, on_handle_press, LV_EVENT_PRESSED, NULL);
	lv_obj_add_event_cb(side, on_handle_release, LV_EVENT_RELEASED, NULL);
	lv_obj_add_event_cb(r, on_tap, LV_EVENT_SHORT_CLICKED, NULL);
	rows_on_long_press(r, on_long);
	return r;
}

/* ---- the page's list --------------------------------------------------------------------------------------------- */

static void on_search(lv_event_t *e) {
	(void)e;
	nav_go(SCR_RADIO_SEARCH, 0);
}

/* With no stations, the header has the note and a Search row under the large title. */
static void make_list(bool empty) {
	int32_t header_h = KIT_LARGE_TITLE_H + (empty ? NONE_H + KIT_ROW_TEXT_H : 0);
	s.list = vlist_create(s.body, KIT_ROW_H, header_h, make_row, bind_row, NULL);
	vlist_set_fastscroll(s.list, NULL, NULL);
	lv_obj_t *header = vlist_header(s.list);
	kit_large_title(header, tr("Radio"), 0);
	if (empty) {
		lv_obj_t *none = lv_label_create(header);
		style_text(none, type_body, ROLE_TEXT_DIM);
		lv_label_set_text(none, tr("No stations yet"));
		lv_obj_set_pos(none, KIT_MARGIN, KIT_LARGE_TITLE_H + 16);
		lv_obj_t *row = lv_obj_create(header);
		lv_obj_remove_style_all(row);
		lv_obj_set_pos(row, 0, KIT_LARGE_TITLE_H + NONE_H);
		lv_obj_set_size(row, 480, KIT_ROW_TEXT_H);
		style_press_only(row, ROLE_SURFACE);
		lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
		lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
		lv_obj_add_event_cb(row, on_search, LV_EVENT_CLICKED, NULL);
		lv_obj_t *mag = kit_icon(row, &icons_r28, ICON_MAGNIFYING_GLASS, ROLE_ACCENT);
		lv_obj_update_layout(mag);
		lv_obj_set_pos(mag, KIT_MARGIN, (KIT_ROW_TEXT_H - lv_obj_get_height(mag)) / 2);
		lv_obj_t *text = lv_label_create(row);
		style_text(text, type_body, ROLE_ACCENT);
		lv_label_set_text(text, tr("Search"));
		lv_obj_set_pos(text, KIT_MARGIN + lv_obj_get_width(mag) + 16,
					   (KIT_ROW_TEXT_H - lv_font_get_line_height(type_body)) / 2);
	}
	nav_header_track(s.header, vlist_scroller(s.list));
}

/* The list is made again only when its header changes (the first station saved, or the last removed). */
static void layout(bool empty) {
	if (s.list && empty == s.empty) return;
	if (s.list) vlist_destroy(s.list);
	s.empty = empty;
	make_list(empty);
}

/* Edit's button: shown with stations, reading Edit or Done. */
static void sync_edit_button(void) {
	bool on = s.n > 0;
	lv_obj_set_flag(s.edit, LV_OBJ_FLAG_HIDDEN, !on);
	nav_header_set_right(s.header, KIT_BAR_TARGET + (on ? EDIT_W : 0)); /* the centred title keeps clear of them */
	lv_label_set_text(s.edit_label, s.editing ? tr("Done") : tr("Edit"));
}

/* The stations read again: when the page shows and when the radio says they changed, never per row. */
static void refresh(void) {
	const ui_actions_t *a = ui_actions();
	s.n = s.st && a && a->radio_stations ? a->radio_stations(s.st, STATIONS_MAX) : 0;
	int32_t y = s.list ? vlist_scroll_y(s.list) : 0;
	layout(s.n == 0);
	vlist_set_count(s.list, s.n);
	vlist_rebind(s.list);
	vlist_scroll_to(s.list, y);
	sync_edit_button();
}

void radio_page_changed(void) {
	if (visible() && !s.editing) refresh();
}

/* ---- Edit: a drag handle on every row ---------------------------------------------------------------------------- */

/* Puts the lifted row down: moved to its slot when `move`, else back where it was. */
static void drop(bool move) {
	if (!s.lifting) return;
	s.lifting = false;
	if (s.drag_timer) lv_timer_delete(s.drag_timer);
	s.drag_timer = NULL;
	lv_obj_add_flag(s.flt, LV_OBJ_FLAG_HIDDEN);
	lv_obj_add_flag(vlist_scroller(s.list), LV_OBJ_FLAG_SCROLLABLE);
	if (move && s.from != s.slot && s.from < s.n && s.slot < s.n) {
		ui_station_t lifted = s.st[s.from];
		if (s.from < s.slot) memmove(&s.st[s.from], &s.st[s.from + 1], (s.slot - s.from) * sizeof *s.st);
		else memmove(&s.st[s.slot + 1], &s.st[s.slot], (s.from - s.slot) * sizeof *s.st);
		s.st[s.slot] = lifted;
		s.dirty = true;
	}
	vlist_rebind(s.list);
}

/* The floating row follows the finger, inside the list; the slot is the row under its middle. */
static void follow(void) {
	int32_t fy = s.finger_y - s.grab;
	if (fy < LIST_TOP) fy = LIST_TOP;
	if (fy > H - KIT_ROW_H) fy = H - KIT_ROW_H;
	lv_obj_set_y(s.flt, fy - KIT_STATUS_H);
	size_t slot = np_drop_slot(fy + KIT_ROW_H / 2 - LIST_TOP + vlist_scroll_y(s.list) - KIT_LARGE_TITLE_H, KIT_ROW_H, s.n);
	if (slot != s.slot) {
		s.slot = slot;
		vlist_rebind(s.list);
	}
}

static void drag_tick(lv_timer_t *t) {
	(void)t;
	if (!s.drag_indev || lv_indev_get_state(s.drag_indev) == LV_INDEV_STATE_RELEASED) {
		drop(true);
		return;
	}
	lv_point_t pt;
	lv_indev_get_point(s.drag_indev, &pt);
	s.finger_y = pt.y;
	int32_t d = np_autoscroll(s.finger_y, LIST_TOP, H);
	if (d) vlist_scroll_to(s.list, vlist_scroll_y(s.list) + d); /* bounded by the list's ends */
	follow();
}

static void on_handle_press(lv_event_t *e) {
	lv_indev_t *pointer = lv_indev_active();
	size_t pos = vlist_index_of(lv_obj_get_parent(lv_event_get_current_target(e)));
	if (!s.editing || s.lifting || !pointer || pos >= s.n) return;
	lv_point_t pt;
	lv_indev_get_point(pointer, &pt);
	s.drag_indev = pointer;
	s.lifting = true;
	s.from = s.slot = pos;
	s.finger_y = pt.y;
	s.grab = pt.y - (LIST_TOP + KIT_LARGE_TITLE_H + (int32_t)pos * KIT_ROW_H - vlist_scroll_y(s.list));
	lv_obj_remove_flag(vlist_scroller(s.list), LV_OBJ_FLAG_SCROLLABLE); /* the finger moves the row, not the list */
	lv_obj_set_width(s.flt, s.row_w); /* its grip where the row's handle was */
	bind_entry(s.flt, pos);
	lv_obj_remove_flag(s.flt, LV_OBJ_FLAG_HIDDEN);
	vlist_rebind(s.list); /* the lifted row leaves its gap */
	follow();
	s.drag_timer = lv_timer_create(drag_tick, AUTOSCROLL_MS, NULL);
}

static void on_handle_release(lv_event_t *e) {
	(void)e;
	drop(true);
}

/* Ends Edit; with save, the order shown is the stations' (radio_order, all of them). */
static void end_edit(bool save) {
	drop(false);
	const ui_actions_t *a = ui_actions();
	if (save && s.dirty && s.n && a && a->radio_order) {
		const char **uuids = malloc(s.n * sizeof *uuids);
		if (uuids) {
			for (size_t i = 0; i < s.n; i++)
				uuids[i] = s.st[i].uuid;
			a->radio_order(uuids, s.n);
		}
		free(uuids);
	}
	s.editing = s.dirty = false;
}

static void on_edit(lv_event_t *e) {
	(void)e;
	if (!s.editing) {
		if (!s.n) return;
		s.editing = true;
		s.dirty = false;
		sync_edit_button();
		vlist_rebind(s.list);
	} else {
		end_edit(true);
		refresh(); /* the order as saved */
	}
}

/* ---- the screen -------------------------------------------------------------------------------------------------- */

/* Another screen is shown instead (Back, a swipe, Home): the moves are saved. */
static void hide(void) {
	if (s.editing) end_edit(true);
}

static bool owns_touch(int32_t x, int32_t y) {
	return s.editing && x >= s.row_w - SIDE_W && y >= LIST_TOP; /* a handle's drag is no swipe */
}

static void show(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	drop(false);
	s.editing = s.dirty = false;
	refresh();
	vlist_scroll_to(s.list, scroll_y);
}

static int32_t scroll_y(void) {
	return vlist_scroll_y(s.list);
}

static void rebind(void) {
	if (visible()) vlist_rebind(s.list);
}

void radio_page_create(void) {
	s.st = malloc(STATIONS_MAX * sizeof *s.st);
	lv_obj_t *root = nav_make_root();
	s.scr = (nav_screen_t){.root = root, .show = show, .scroll_y = scroll_y, .now_playing_changed = rebind,
						   .art_ready = rebind, .hide = hide, .owns_touch = owns_touch};
	s.header = nav_header(root, tr("Radio"), true);
	nav_header_set_large_title(s.header, true);
	kit_icon_button(s.header, ICON_MAGNIFYING_GLASS, 480 - KIT_BAR_TARGET, 0, on_search, NULL);
	/* Edit / Done: header text in EDIT_W px left of the search button, transparent until pressed. */
	s.edit = lv_obj_create(s.header);
	lv_obj_remove_style_all(s.edit);
	lv_obj_set_size(s.edit, EDIT_W, KIT_TOPBAR_H);
	lv_obj_set_pos(s.edit, 480 - KIT_BAR_TARGET - EDIT_W, 0);
	lv_obj_set_style_radius(s.edit, KIT_R_BUTTON, 0);
	style_apply(s.edit, PROP_BG, ROLE_SURFACE, LV_STATE_PRESSED);
	lv_obj_remove_flag(s.edit, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(s.edit, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);
	lv_obj_add_event_cb(s.edit, on_edit, LV_EVENT_CLICKED, NULL);
	s.edit_label = lv_label_create(s.edit);
	style_text(s.edit_label, type_label, ROLE_HEADER); /* as the back label */
	lv_label_set_text(s.edit_label, tr("Edit"));
	lv_obj_center(s.edit_label);
	s.body = rows_body(root);
	s.row_w = 480;
	layout(false);
	/* The lifted row, over the list. */
	s.flt = radio_row_make(root);
	lv_obj_set_pos(s.flt, 0, 0);
	radio_row_side(s.flt, &icons_r28, ICON_LIST, ROLE_TEXT);
	style_bg(s.flt, ROLE_PRESSED);
	lv_obj_remove_flag(s.flt, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_remove_flag(lv_obj_get_child(s.flt, RADIO_ROW_SIDE), LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_flag(s.flt, LV_OBJ_FLAG_HIDDEN);
	nav_register(SCR_RADIO, &s.scr);
}
