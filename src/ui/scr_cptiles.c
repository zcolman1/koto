#include "src/ui/scr_cptiles.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "src/core/lang.h"
#include "src/core/prefs.h"
#include "src/ui/cpanel.h"
#include "src/ui/cplogic.h"
#include "src/ui/cptiles.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/kit.h"
#include "src/ui/nav.h"
#include "src/ui/setfind.h"
#include "src/ui/sheet.h"
#include "src/ui/style.h"
#include "src/ui/theme.h"
#include "src/ui/touch.h"
#include "src/ui/ui.h"

/* The grouped look of Settings (scr_lockset.c). */
#define ROOT_H (800 - KIT_STATUS_H)
#define GROUP_H 48
#define LABEL_GAP 8
#define LABEL_X 40
#define GROUP_GAP 16
#define CARD_W 448
#define VALUE_GAP 10
#define SWITCH_W 64
#define GLYPH_W 28 /* icons_r28, the panel's tile size: the tile glyphs are in no smaller icon font */
#define BADGE_W 24 /* icons_f24, the minus or plus at a tile's or a widget's left */
#define GLYPH_X (KIT_MARGIN + BADGE_W + 18)
#define NAME_X (GLYPH_X + GLYPH_W + 14)
#define HANDLE_W 56 /* the drag handle's touch target, flush with the card's right edge */

/* The main page's rows, which the settings search finds as well (setfind.h), as it does the Rows of Tiles; the tiles and
 * widgets themselves are left out there. */
enum { R_TILES, R_WIDGETS, R_FULL, R_VOLUME, R_SLIDER, R_BG, R_COUNT };
static const char *const names[R_COUNT] = {TR_MARK("Tiles"), TR_MARK("Widgets"), TR_MARK("Full screen"), TR_MARK("Volume slider"), TR_MARK("Slider style"), TR_MARK("Background")};
/* What else the settings search finds a row by. */
static const char *const words[R_COUNT] = {
	[R_TILES] = SET_WORDS("toggles, shortcuts, buttons, order"),
	[R_WIDGETS] = SET_WORDS("cards, order"),
	[R_FULL] = SET_WORDS("size, drop-down"),
	[R_SLIDER] = SET_WORDS("brightness, line, bar"),
	[R_BG] = SET_WORDS("blurred cover, colour, color, look"),
};
static const screen_id_t leads[R_COUNT] = {[R_TILES] = SCR_CP_TILES, [R_WIDGETS] = SCR_CP_WIDGETS};
static const char *const slider_names[] = {TR_MARK("Line"), TR_MARK("Bar")};
static const char *const bg_names[CP_BG_COUNT] = {TR_MARK("Blurred cover"), TR_MARK("Cover colour"), TR_MARK("Plain")}; /* the mini player's */
static const char *const widget_names[CPW_COUNT] = {TR_MARK("Up next"), TR_MARK("Battery"), TR_MARK("Listening time"), TR_MARK("Recently played"),
	TR_MARK("Recently added"), TR_MARK("Most played"), TR_MARK("Continue listening"), TR_MARK("Sleep timer"), TR_MARK("Output"), TR_MARK("Favourites"), TR_MARK("New episodes"), TR_MARK("Storage")};
static const char *const widget_glyphs[CPW_COUNT] = {ICON_QUEUE, ICON_BATTERY_HIGH, ICON_CHART_BAR,
	ICON_CLOCK_COUNTER_CLOCKWISE, ICON_SPARKLE, ICON_FIRE, ICON_BOOKS, ICON_TIMER, ICON_HEADPHONES, ICON_HEART,
	ICON_MICROPHONE, ICON_HARD_DRIVES}; /* in r28 */

/* TR: under a Control Panel widget that is on but does not show: the tiles and sliders leave no space for it */
#define NO_ROOM TR_MARK("No room in this layout")

/* The Rows value and choices: "2 rows", "2 rows \u00b7 8 tiles" (rows, then what they hold). */
static void rows_text(int rows, bool with_tiles, char *out, size_t cap) {
	char r[64];
	snprintf(r, sizeof r, trn("%d row", "%d rows", (long)rows), rows);
	if (!with_tiles) {
		snprintf(out, cap, "%s", r);
		return;
	}
	/* TR: the tile count after "N rows ·" in the Rows choices, e.g. "2 rows · 8 tiles" */
	snprintf(out, cap, trn("%s \u00b7 %d tile", "%s \u00b7 %d tiles", (long)cpt_cap_rows(rows)), r, cpt_cap_rows(rows));
}

typedef enum { P_MAIN, P_TILES, P_WIDGETS, P_COUNT } page_t;
static const screen_id_t screens[P_COUNT] = {SCR_CPTILES, SCR_CP_TILES, SCR_CP_WIDGETS};

static struct {
	struct {
		nav_screen_t scr;
		lv_obj_t *col; /* the scrolling column */
		lv_obj_t *dyn; /* under the title: the cards, built again at every change */
	} page[P_COUNT];
	cpt_order_t order; /* the enabled tiles in panel order */
	cpw_order_t widgets; /* the enabled widgets in their order */
	int nrows;      /* cpanel.rows, 1-3 */
	bool full, bar, volume; /* cpanel.full, cpanel.slider == bar, cpanel.volume */
	cp_bg_t bg;     /* cpanel.bg */
	bool pending;   /* a flush is queued */
	int from;       /* the shown row being dragged, -1 for none */
	bool drag_w;    /* ... on the Widgets page, not Tiles */
	int32_t press_y;
	lv_obj_t *rows[CPT_COUNT]; /* the Shown rows in their order when the drag began */
} s = {.from = -1};

/* ---- the state ---------------------------------------------------------------------- */

static void load(void) {
	s.nrows = cpanel_rows();
	cpt_parse(prefs_get("cpanel.tiles_order", ""), cpt_cap_rows(s.nrows), &s.order);
	cpw_parse(prefs_get("cpanel.widgets", NULL), &s.widgets);
	s.full = strcmp(prefs_get("cpanel.full", "0"), "1") == 0;
	s.bar = strcmp(prefs_get("cpanel.slider", "line"), "bar") == 0;
	s.volume = strcmp(prefs_get("cpanel.volume", "1"), "0") != 0;
	s.bg = cp_bg_parse(prefs_get("cpanel.bg", NULL));
}

/* The volume slider is the full screen panel's. */
static bool there(int id) {
	return id != R_VOLUME || cpanel_full();
}

static bool widget_on(cpw_id_t id) {
	for (int i = 0; i < s.widgets.n; i++)
		if (s.widgets.ids[i] == id) return true;
	return false;
}

/* A pref written only when it changes: each write is a write, an fsync and a rename. */
static void put(const char *key, const char *value) {
	const char *was = prefs_get(key, NULL);
	if (!was || strcmp(was, value) != 0) prefs_set(key, value);
}

static bool is_on(cpt_id_t id) {
	for (int i = 0; i < s.order.n; i++)
		if (s.order.ids[i] == id) return true;
	return false;
}

static void build(page_t p);

/* The page in view is built again and the preferences written on the next loop turn, as display.appearance is (a prefs_set
 * is a write, fsync and rename), and the panel reads the order afterwards: the page then asks it how many widgets fit.
 * Several changes in a turn make one. */
static void flush(void *ud) {
	(void)ud;
	s.pending = false;
	char buf[128];
	cpt_format(&s.order, buf, sizeof buf);
	char rows[4];
	snprintf(rows, sizeof rows, "%d", s.nrows);
	put("cpanel.rows", rows);
	put("cpanel.tiles_order", buf);
	cpw_format(&s.widgets, buf, sizeof buf);
	put("cpanel.widgets", buf);
	put("cpanel.full", s.full ? "1" : "0");
	put("cpanel.slider", s.bar ? "bar" : "line");
	put("cpanel.volume", s.volume ? "1" : "0");
	put("cpanel.bg", cp_bg_name(s.bg));
	cpanel_tiles_changed();
	for (int p = 0; p < P_COUNT; p++)
		if (nav_current_id() == screens[p]) build((page_t)p); /* another is built at its show */
}

static void changed(void) {
	if (s.pending) return;
	s.pending = true;
	lv_async_call(flush, NULL);
}

/* ---- the Rows row ------------------------------------------------------------------- */

static void on_rows_choice(void *ud, int choice) {
	(void)ud;
	int rows = choice + 1;
	if (choice < 0 || choice > 2 || rows == s.nrows) return;
	s.nrows = rows;
	cpanel_set_rows(rows);
	if (s.order.n > cpt_cap_rows(rows)) {
		cpt_clamp(&s.order, cpt_cap_rows(rows));
		ui_toast(trn("Showing the first %d", "Showing the first %d", (long)cpt_cap_rows(rows)), cpt_cap_rows(rows));
	}
	changed();
}

static void on_rows(lv_event_t *e) {
	(void)e;
	sheet_row_t rows[3];
	static char choice[3][96];
	for (int i = 0; i < 3; i++) {
		rows_text(i + 1, true, choice[i], sizeof choice[i]);
		rows[i] = (sheet_row_t){.kind = SHEET_ROW_CHECK, .text = choice[i], .checked = i + 1 == s.nrows};
	}
	sheet_open_rows(tr("Rows"), rows, 3, on_rows_choice, NULL);
}

/* ---- the switches and the slider style --------------------------------------------- */

static void on_full(lv_event_t *e) {
	(void)e;
	s.full = !s.full;
	changed();
}

static void on_volume(lv_event_t *e) {
	(void)e;
	s.volume = !s.volume;
	changed();
}

static void on_slider_choice(void *ud, int choice) {
	(void)ud;
	if (choice < 0 || choice > 1 || (choice == 1) == s.bar) return;
	s.bar = choice == 1;
	changed();
}

static void on_bg_choice(void *ud, int choice) {
	(void)ud;
	if (choice < 0 || choice >= CP_BG_COUNT || (cp_bg_t)choice == s.bg) return;
	s.bg = (cp_bg_t)choice;
	changed();
}

static void on_bg(lv_event_t *e) {
	(void)e;
	sheet_row_t rows[CP_BG_COUNT];
	for (int i = 0; i < CP_BG_COUNT; i++)
		rows[i] = (sheet_row_t){.kind = SHEET_ROW_CHECK, .text = tr(bg_names[i]), .checked = (cp_bg_t)i == s.bg};
	sheet_open_rows(tr("Background"), rows, CP_BG_COUNT, on_bg_choice, NULL);
}

static void on_slider(lv_event_t *e) {
	(void)e;
	sheet_row_t rows[2];
	for (int i = 0; i < 2; i++) rows[i] = (sheet_row_t){.kind = SHEET_ROW_CHECK, .text = tr(slider_names[i]), .checked = (i == 1) == s.bar};
	sheet_open_rows(tr("Slider style"), rows, 2, on_slider_choice, NULL);
}

/* ---- the tile rows ------------------------------------------------------------------ */

static void on_tile(lv_event_t *e) {
	cpt_id_t id = (cpt_id_t)(intptr_t)lv_event_get_user_data(e);
	if (is_on(id)) {
		if (s.order.n <= 1) { /* an empty order is the default: keep one */
			ui_toast(tr("Keep at least one tile"));
			return;
		}
		cpt_disable(&s.order, id);
	} else if (!cpt_enable(&s.order, id, cpt_cap_rows(s.nrows))) {
		/* TR: %1$d is the number of rows, %2$d how many tiles they hold (4 per row) */
		ui_toast(trn("%1$d row shows up to %2$d tiles", "%1$d rows show up to %2$d tiles", (long)s.nrows), s.nrows, cpt_cap_rows(s.nrows));
		return;
	}
	changed();
}

/* Where the drag's rows are drawn: the lifted row (moved last in its card, so it draws over the others) under the
 * finger, and the rows it has passed one row up or down, opening the gap it would drop into (slot). The card is a
 * flex column, so each offset is from the row's place in that layout. */
static int drag_n(void) {
	return s.drag_w ? s.widgets.n : s.order.n;
}

static void place(int slot, int32_t dy) {
	int n = drag_n();
	for (int i = 0; i < n; i++) {
		int at = i < s.from ? i : i == s.from ? n - 1 : i - 1; /* its place in the layout now */
		int32_t y;
		if (i == s.from) {
			y = (int32_t)(s.from - at) * KIT_ROW_TEXT_H + dy;
		} else {
			int want = i;
			if (s.from < slot && i > s.from && i <= slot) want = i - 1;
			if (slot < s.from && i >= slot && i < s.from) want = i + 1;
			y = (int32_t)(want - at) * KIT_ROW_TEXT_H;
		}
		lv_obj_set_style_translate_y(s.rows[i], y, 0);
	}
}

static int slot_of(int32_t dy) {
	return s.from + (dy + (dy >= 0 ? KIT_ROW_TEXT_H / 2 : -KIT_ROW_TEXT_H / 2)) / KIT_ROW_TEXT_H;
}

/* The drag: the row lifts and follows the finger inside its card, the others make room; on release it drops at
 * the nearest row. */
static void on_handle(lv_event_t *e) {
	lv_event_code_t code = lv_event_get_code(e);
	lv_obj_t *row = lv_obj_get_parent(lv_event_get_current_target(e));
	lv_indev_t *in = lv_indev_active();
	lv_point_t p = {0, 0};
	if (in) lv_indev_get_point(in, &p);
	if (code == LV_EVENT_PRESSED) {
		s.drag_w = nav_current_id() == SCR_CP_WIDGETS;
		s.from = (int)(intptr_t)lv_event_get_user_data(e);
		s.press_y = p.y;
		lv_obj_t *card = lv_obj_get_parent(row);
		for (int i = 0; i < drag_n(); i++) s.rows[i] = lv_obj_get_child(card, i);
		lv_obj_remove_flag(s.page[s.drag_w ? P_WIDGETS : P_TILES].col, LV_OBJ_FLAG_SCROLLABLE); /* the column neither scrolls nor clicks meanwhile */
		lv_obj_move_foreground(row);
		style_bg(row, ROLE_PRESSED); /* lifted */
		place(s.from, 0);
		return;
	}
	if (s.from < 0) return;
	int32_t lo = -s.from * KIT_ROW_TEXT_H, hi = (drag_n() - 1 - s.from) * KIT_ROW_TEXT_H;
	int32_t dy = p.y - s.press_y;
	dy = dy < lo ? lo : dy > hi ? hi : dy;
	if (code == LV_EVENT_PRESSING) {
		place(slot_of(dy), dy);
		return;
	}
	if (code != LV_EVENT_RELEASED && code != LV_EVENT_PRESS_LOST && code != LV_EVENT_INDEV_RESET) return;
	int to = code == LV_EVENT_INDEV_RESET ? s.from : slot_of(dy); /* a gesture took the touch: the row goes back */
	for (int i = 0; i < drag_n(); i++) lv_obj_set_style_translate_y(s.rows[i], 0, 0);
	lv_obj_move_to_index(row, s.from);
	style_bg(row, ROLE_CARD);
	lv_obj_add_flag(s.page[s.drag_w ? P_WIDGETS : P_TILES].col, LV_OBJ_FLAG_SCROLLABLE);
	int from = s.from;
	s.from = -1;
	if (to != from) {
		if (s.drag_w) cpw_move(&s.widgets, from, to);
		else cpt_move(&s.order, from, to);
		changed();
	}
}

static void on_widget(lv_event_t *e) {
	cpw_id_t id = (cpw_id_t)(intptr_t)lv_event_get_user_data(e);
	if (widget_on(id)) cpw_disable(&s.widgets, id);
	else {
		cpw_enable(&s.widgets, id);
		if (cpanel_widgets_fit(s.widgets.n) < s.widgets.n) ui_toast(tr(NO_ROOM)); /* its row may be out of view */
	}
	changed();
}

/* A tile's or a widget's row: a minus (shown, idx >= 0) or a plus, which the whole row's tap does, its glyph and name,
 * and for a shown one the drag handle at the right. Not a switch: that would seem to turn on what the tile is for.
 * note: a line under the name, which is then dim, or NULL. can: false dims the plus (the tap says why). */
static void list_row(lv_obj_t *card, const char *label, const char *note, const char *glyph, lv_event_cb_t cb, intptr_t id,
	int idx, bool can, bool last) {
	bool on = idx >= 0;
	lv_obj_t *r = kit_setting_row(card, label, last);
	lv_obj_add_event_cb(r, cb, LV_EVENT_CLICKED, (void *)id);
	lv_obj_t *name = lv_obj_get_child(r, 0);
	int32_t w = CARD_W - NAME_X - VALUE_GAP - (on ? HANDLE_W : KIT_MARGIN);
	lv_obj_set_x(name, NAME_X);
	lv_obj_set_width(name, w);
	if (note) { /* both lines, centred together */
		int32_t nh = lv_font_get_line_height(type_body), top = (KIT_ROW_TEXT_H - nh - lv_font_get_line_height(type_secondary)) / 2;
		style_text(name, NULL, ROLE_TEXT_DIM);
		lv_obj_set_y(name, top);
		lv_obj_t *l = kit_label(r, type_secondary, ROLE_TEXT_DIM, w);
		lv_label_set_text(l, note);
		lv_obj_set_pos(l, NAME_X, top + nh);
	}
	lv_obj_t *badge = kit_icon(r, &icons_f24, on ? ICON_MINUS_CIRCLE : ICON_PLUS_CIRCLE,
		on ? ROLE_REMOVE_TEXT : can ? ROLE_ACCENT : ROLE_TEXT_FAINT);
	lv_obj_align(badge, LV_ALIGN_LEFT_MID, KIT_MARGIN, 0);
	lv_obj_t *g = kit_icon(r, &icons_r28, glyph, on && !note ? ROLE_TEXT : ROLE_TEXT_DIM);
	lv_obj_set_pos(g, GLYPH_X, (KIT_ROW_TEXT_H - lv_font_get_line_height(&icons_r28)) / 2);
	if (!on) return;
	lv_obj_t *h = lv_obj_create(r);
	lv_obj_remove_style_all(h);
	lv_obj_set_size(h, HANDLE_W, KIT_ROW_TEXT_H);
	lv_obj_set_pos(h, CARD_W - HANDLE_W, 0);
	lv_obj_remove_flag(h, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(h, LV_OBJ_FLAG_CLICKABLE | TOUCH_FLAG_DRAGS); /* it keeps the press while the finger moves */
	lv_obj_center(kit_icon(h, &icons_r28, ICON_LIST, ROLE_TEXT_DIM));
	static const lv_event_code_t codes[] = {LV_EVENT_PRESSED, LV_EVENT_PRESSING, LV_EVENT_RELEASED, LV_EVENT_PRESS_LOST,
		LV_EVENT_INDEV_RESET /* lv_indev_reset */};
	for (size_t i = 0; i < sizeof codes / sizeof codes[0]; i++) lv_obj_add_event_cb(h, on_handle, codes[i], (void *)(intptr_t)idx);
}

/* A tile's name here, where it has room to say which of two it is ("Lock", or "Lock screen"). */
static const char *tile_name(cpt_id_t id) {
	if (id == CPT_SLEEP) return tr("Sleep timer");
	/* TR: the Control Panel tile "Lock", in Settings, beside "Lock screen": it locks the screen now */
	if (id == CPT_LOCKNOW) return tr("Lock now");
	return tr(cpanel_tile_name(id));
}

static void tile_row(lv_obj_t *card, cpt_id_t id, int idx, bool last) {
	list_row(card, tile_name(id), NULL, cpanel_tile_glyph(id), on_tile, id, idx, s.order.n < cpt_cap_rows(s.nrows), last);
}

static void widget_row(lv_obj_t *card, cpw_id_t id, int idx, bool fits, bool last) {
	list_row(card, tr(widget_names[id]), fits ? NULL : tr(NO_ROOM), widget_glyphs[id], on_widget, id, idx, true, last);
}

/* ---- the pages ---------------------------------------------------------------------- */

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

/* A section whose label has a count at its right. */
static lv_obj_t *counted_section(lv_obj_t *col, const char *name, const char *count) {
	lv_obj_t *card = section(col, name);
	lv_obj_t *l = kit_label(lv_obj_get_child(col, -2), type_caption, ROLE_TEXT_DIM, 200);
	lv_label_set_text(l, count);
	lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_RIGHT, 0);
	lv_obj_set_pos(l, 480 - LABEL_X - 200, GROUP_H - lv_font_get_line_height(type_caption) - LABEL_GAP);
	return card;
}

/* A row with a switch: the row takes the tap. */
static void switch_row(lv_obj_t *card, const char *label, bool on, lv_event_cb_t cb, bool last) {
	lv_obj_t *r = kit_setting_row(card, label, last);
	lv_obj_add_event_cb(r, cb, LV_EVENT_CLICKED, NULL);
	lv_obj_t *sw = kit_switch(r);
	lv_obj_remove_flag(sw, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_state(sw, LV_STATE_CHECKED, on);
	lv_obj_align(sw, LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
}

/* A row with its value at the right and a caret: the row opens a sheet or a page. */
static void value_row(lv_obj_t *card, const char *label, const char *value, lv_event_cb_t cb, intptr_t ud, bool last) {
	lv_obj_t *r = kit_setting_row(card, label, last);
	lv_obj_add_event_cb(r, cb, LV_EVENT_CLICKED, (void *)ud);
	lv_obj_t *name = lv_obj_get_child(r, 0);
	lv_obj_set_width(name, 200);
	lv_obj_t *v = kit_label(r, type_secondary, ROLE_TEXT_DIM, 160);
	lv_label_set_text(v, value);
	lv_obj_set_style_text_align(v, LV_TEXT_ALIGN_RIGHT, 0);
	lv_obj_align(v, LV_ALIGN_RIGHT_MID, -(KIT_MARGIN + VALUE_GAP + 16), 0);
	lv_obj_t *caret = kit_icon(r, &icons_r24, ICON_CARET_RIGHT, ROLE_TEXT_FAINT);
	lv_obj_align(caret, LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
}

static void tiles_text(char *out, size_t cap) {
	/* TR: how many of the Control Panel's tile places are taken: "6 of 8" */
	snprintf(out, cap, tr("%1$d of %2$d"), s.order.n, cpt_cap_rows(s.nrows));
}

/* "1 of 2 fit", or "" when they all do. */
static void fit_text(int fit, char *out, size_t cap) {
	out[0] = '\0';
	/* TR: how many of the Control Panel's chosen widgets have room in it: "1 of 2 fit" */
	if (fit < s.widgets.n) snprintf(out, cap, tr("%1$d of %2$d fit"), fit, s.widgets.n);
}

static void on_lead(lv_event_t *e) {
	nav_go(leads[(intptr_t)lv_event_get_user_data(e)], 0);
}

/* The layout and the way to the two lists. */
static void build_main(lv_obj_t *dyn) {
	char text[64];
	lv_obj_t *card = kit_card_group(dyn);
	tiles_text(text, sizeof text);
	value_row(card, tr(names[R_TILES]), text, on_lead, R_TILES, false);
	fit_text(cpanel_widgets_fit(s.widgets.n), text, sizeof text);
	if (!s.widgets.n) snprintf(text, sizeof text, "%s", tr("None"));
	else if (!text[0]) snprintf(text, sizeof text, trn("%d shown", "%d shown", (long)s.widgets.n), s.widgets.n);
	value_row(card, tr(names[R_WIDGETS]), text, on_lead, R_WIDGETS, true);

	card = section(dyn, tr("Look"));
	switch_row(card, tr(names[R_FULL]), s.full, on_full, false);
	if (s.full) switch_row(card, tr(names[R_VOLUME]), s.volume, on_volume, false);
	value_row(card, tr(names[R_SLIDER]), tr(slider_names[s.bar]), on_slider, 0, false);
	value_row(card, tr(names[R_BG]), tr(bg_names[s.bg]), on_bg, 0, true);
}

static void build_tiles(lv_obj_t *dyn) {
	char text[64];
	lv_obj_t *card = kit_card_group(dyn);
	rows_text(s.nrows, false, text, sizeof text);
	value_row(card, tr("Rows"), text, on_rows, 0, true);
	tiles_text(text, sizeof text);
	card = counted_section(dyn, tr("Shown"), text);
	for (int i = 0; i < s.order.n; i++) tile_row(card, s.order.ids[i], i, i == s.order.n - 1);
	int more = CPT_COUNT - s.order.n;
	card = section(dyn, tr("More tiles")); /* always some: three rows hold 12 */
	for (int id = 0, k = 0; id < CPT_COUNT; id++)
		if (!is_on((cpt_id_t)id)) tile_row(card, (cpt_id_t)id, -1, ++k == more);
}

/* The first of them show, as many as the panel has room for (cpanel_widgets_fit). */
static void build_widgets(lv_obj_t *dyn) {
	lv_obj_t *card;
	if (s.widgets.n) {
		char text[64];
		int fit = cpanel_widgets_fit(s.widgets.n);
		fit_text(fit, text, sizeof text);
		card = counted_section(dyn, tr("Shown"), text);
		for (int i = 0; i < s.widgets.n; i++) widget_row(card, s.widgets.ids[i], i, i < fit, i == s.widgets.n - 1);
	}
	int more = CPW_COUNT - s.widgets.n;
	if (!more) return;
	card = section(dyn, tr("More widgets"));
	for (int id = 0, k = 0; id < CPW_COUNT; id++)
		if (!widget_on((cpw_id_t)id)) widget_row(card, (cpw_id_t)id, -1, true, ++k == more);
}

/* A page's cards again from the state, the scroll kept. */
static void build(page_t p) {
	lv_obj_t *col = s.page[p].col, *dyn = s.page[p].dyn;
	int32_t keep = lv_obj_get_scroll_y(col);
	lv_obj_clean(dyn);
	if (p == P_MAIN) build_main(dyn);
	else if (p == P_TILES) build_tiles(dyn);
	else build_widgets(dyn);
	lv_obj_update_layout(col);
	lv_obj_scroll_to_y(col, keep, LV_ANIM_OFF);
}

static void show(page_t p, int32_t scroll_y) {
	if (!s.pending) load(); /* else the prefs are still to be written */
	build(p);
	lv_obj_scroll_to_y(s.page[p].col, scroll_y, LV_ANIM_OFF);
}

static void show_main(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	show(P_MAIN, scroll_y);
}

static void show_tiles(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	show(P_TILES, scroll_y);
}

static void show_widgets(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	show(P_WIDGETS, scroll_y);
}

static int32_t scroll_main(void) {
	return lv_obj_get_scroll_y(s.page[P_MAIN].col);
}

static int32_t scroll_tiles(void) {
	return lv_obj_get_scroll_y(s.page[P_TILES].col);
}

static int32_t scroll_widgets(void) {
	return lv_obj_get_scroll_y(s.page[P_WIDGETS].col);
}

/* A press on a row's drag handle is the drag's: a sideways wobble never starts a swipe back. */
static bool owns_touch(int32_t x, int32_t y) {
	lv_point_t p = {x, y};
	lv_obj_t *o = lv_indev_search_obj(nav_current()->root, &p);
	return o && lv_obj_has_flag(o, TOUCH_FLAG_DRAGS);
}

static void make_page(page_t p, const char *title, void (*show_cb)(intptr_t, int32_t), int32_t (*scroll_cb)(void)) {
	lv_obj_t *root = nav_make_root();
	s.page[p].scr = (nav_screen_t){.root = root, .show = show_cb, .scroll_y = scroll_cb, .grouped = true, .owns_touch = owns_touch};
	style_bg(root, ROLE_BG_GROUPED);
	lv_obj_t *header = nav_header(root, title, true);
	lv_obj_t *col = s.page[p].col = lv_obj_create(root);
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
	kit_large_title(spacer(col, KIT_LARGE_TITLE_H), title, 0);

	/* The cards live in one box, cleaned and filled again at every change. */
	lv_obj_t *dyn = s.page[p].dyn = lv_obj_create(col);
	lv_obj_remove_style_all(dyn);
	lv_obj_set_size(dyn, 480, LV_SIZE_CONTENT);
	lv_obj_remove_flag(dyn, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_flex_flow(dyn, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(dyn, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START);
	nav_register(screens[p], &s.page[p].scr);
}

void cptiles_page_create(void) {
	make_page(P_MAIN, tr("Control Panel"), show_main, scroll_main);
	make_page(P_TILES, tr("Tiles"), show_tiles, scroll_tiles);
	make_page(P_WIDGETS, tr("Widgets"), show_widgets, scroll_widgets);
	setfind_page(&(setfind_page_t){.page = SCR_CPTILES, .title = tr("Control Panel"), .there = there});
	setfind_page(&(setfind_page_t){.page = SCR_CP_TILES, .title = tr("Tiles")});
	for (int i = 0; i < R_COUNT; i++)
		setfind_add(&(setfind_row_t){.page = SCR_CPTILES, .id = i, .name = tr(names[i]), .words = words[i], .opens = leads[i]});
	setfind_add(&(setfind_row_t){.page = SCR_CP_TILES, .name = tr("Rows"), .words = SET_WORDS("tiles, number, size")});
}
