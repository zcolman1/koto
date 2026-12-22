#include "src/ui/scr_lockset.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "src/core/lang.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/kit.h"
#include "src/ui/locklogic.h"
#include "src/ui/lockscreen.h"
#include "src/ui/nav.h"
#include "src/ui/nplogic.h"
#include "src/ui/npprof.h"
#include "src/ui/sheet.h"
#include "src/ui/style.h"
#include "src/ui/theme.h"
#include "src/ui/ui.h"

/* The grouped look of Settings (scr_sound.c). */
#define ROOT_H (800 - KIT_STATUS_H)
#define GROUP_H 48
#define LABEL_GAP 8
#define LABEL_X 40
#define GROUP_GAP 16
#define CARD_W 448
#define VALUE_GAP 10
#define VALUE_MIN_W 80
#define SWITCH_W 64

typedef enum { R_ON, R_STYLE, R_POS, R_DATE, R_COLOUR, R_PREVIEW, R_COUNT, R_BG = R_COUNT } row_id_t;

static const char *const names[R_COUNT] = {TR_MARK("Lock screen"), TR_MARK("Clock style"), TR_MARK("Clock position"), TR_MARK("Date format"), TR_MARK("Colour"), TR_MARK("Preview")};
static const char *const style_names[] = {TR_MARK("Light"), TR_MARK("Regular"), TR_MARK("Bold"), TR_MARK("Mono"), TR_MARK("Serif")};
static const char *const pos_names[] = {TR_MARK("Left"), TR_MARK("Centre"), TR_MARK("Right")};
static const char *const colour_names[] = {TR_MARK("Cover tint"), TR_MARK("White"), TR_MARK("Accent")};

static struct {
	nav_screen_t scr;
	lv_obj_t *col; /* the scrolling column */
	lv_obj_t *name[R_COUNT];
	lv_obj_t *value[R_COUNT]; /* NULL for the switch and Preview */
	lv_obj_t *caret[R_COUNT];
	lv_obj_t *sw;
	lv_obj_t *bg_card; /* Background and the selected one's settings: made again at each refresh */
	lv_obj_t *bg_hint; /* "Follows Now Playing's", while it does */
	row_id_t open;                /* the row whose sheet is open */
	int set;                      /* the np_sets index whose slider is open */
	char date[LOCK_DATE_NONE + 1][64]; /* today's date in each format; the sheet copies its texts, the row shows one */
} s;

/* Today's date in each of the four formats (the last: "None"). */
static void date_texts(void) {
	const ui_actions_t *a = ui_actions();
	ui_clock_t c = {.year = 2026, .month = 1, .day = 1};
	if (a && a->get_clock) a->get_clock(&c);
	struct tm tm = {.tm_year = c.year - 1900, .tm_mon = c.month - 1, .tm_mday = c.day, .tm_hour = 12};
	mktime(&tm); /* fills tm_wday (0 = Sunday) */
	for (int f = LOCK_DATE_LONG; f < LOCK_DATE_NONE; f++)
		lock_date_text((lock_date_t)f, c.year, c.month, c.day, tm.tm_wday, s.date[f], sizeof s.date[f]);
	snprintf(s.date[LOCK_DATE_NONE], sizeof s.date[LOCK_DATE_NONE], "%s", tr("None"));
}

static void make_bg_card(bool on);

static void refresh(void) {
	lock_prefs_t p;
	lock_prefs_read(&p);
	date_texts();
	lv_obj_set_state(s.sw, LV_STATE_CHECKED, p.on);
	lv_label_set_text(s.value[R_STYLE], tr(style_names[p.font]));
	lv_label_set_text(s.value[R_POS], tr(pos_names[p.pos]));
	lv_label_set_text(s.value[R_DATE], s.date[p.date]);
	lv_label_set_text(s.value[R_COLOUR], tr(colour_names[p.colour]));
	for (int i = R_STYLE; i < R_COUNT; i++) { /* dim, and no press, while the lock screen is off */
		style_text(s.name[i], NULL, p.on ? ROLE_TEXT : ROLE_TEXT_FAINT);
		if (s.value[i]) style_text(s.value[i], NULL, p.on ? ROLE_TEXT_DIM : ROLE_TEXT_FAINT);
		lv_obj_set_flag(lv_obj_get_parent(s.name[i]), LV_OBJ_FLAG_CLICKABLE, p.on);
	}
	make_bg_card(p.on);
}

static void on_choice(void *ud, int choice) {
	(void)ud;
	if (choice < 0) return; /* closed otherwise: as it was */
	lock_prefs_t p;
	lock_prefs_read(&p);
	switch (s.open) {
	case R_BG: { /* 0: Now Playing's, else a background */
		np_look_t l;
		lock_look_read(&l);
		if (choice > 0 && choice <= NP_BG_COUNT) l.bg = (np_bg_t)(choice - 1);
		if (choice <= NP_BG_COUNT) lock_look_write(&l, choice == 0);
		lockscreen_refresh();
		refresh();
		return;
	}
	case R_STYLE:
		if (choice <= LOCK_FONT_SERIF) p.font = (lock_font_t)choice;
		break;
	case R_POS:
		if (choice <= LOCK_POS_RIGHT) p.pos = (lock_pos_t)choice;
		break;
	case R_DATE:
		if (choice <= LOCK_DATE_NONE) p.date = (lock_date_t)choice;
		break;
	case R_COLOUR:
		if (choice <= LOCK_COLOUR_ACCENT) p.colour = (lock_colour_t)choice;
		break;
	default:
		return;
	}
	lock_prefs_write(&p);
	lockscreen_refresh();
	refresh();
}

/* A choice sheet over texts already translated (a table's tr_list, the dates); the title is the row's name or Background. */
static void open_choice(row_id_t id, const char *const *list, int n, int current) {
	sheet_row_t rows[SHEET_MAX_ROWS];
	for (int i = 0; i < n; i++) rows[i] = (sheet_row_t){.kind = SHEET_ROW_CHECK, .text = list[i], .checked = i == current};
	s.open = id;
	sheet_open_rows(id == R_BG ? tr("Background") : tr(names[id]), rows, (size_t)n, on_choice, NULL);
}

/* out[i] = tr(in[i]): the TR_MARKed table as the sheet shows it. */
static void tr_list(const char **out, const char *const *in, int n) {
	for (int i = 0; i < n; i++) out[i] = tr(in[i]);
}

static void on_row(lv_event_t *e) {
	row_id_t id = (row_id_t)(intptr_t)lv_event_get_user_data(e);
	lock_prefs_t p;
	lock_prefs_read(&p);
	if (id == R_ON) {
		p.on = !p.on;
		lock_prefs_write(&p);
		if (!p.on) lockscreen_release_backdrop(); /* no lock to show it on */
		refresh();
		return;
	}
	if (!p.on) return; /* the rows under the switch are inert while it is off */
	switch (id) {
	case R_STYLE: {
		const char *list[5];
		tr_list(list, style_names, 5);
		open_choice(id, list, 5, p.font);
		break;
	}
	case R_POS: {
		const char *list[3];
		tr_list(list, pos_names, 3);
		open_choice(id, list, 3, p.pos);
		break;
	}
	case R_DATE: {
		const char *list[LOCK_DATE_NONE + 1];
		for (int i = 0; i <= LOCK_DATE_NONE; i++) list[i] = s.date[i];
		open_choice(id, list, LOCK_DATE_NONE + 1, p.date);
		break;
	}
	case R_COLOUR: {
		const char *list[3];
		tr_list(list, colour_names, 3);
		open_choice(id, list, 3, p.colour);
		break;
	}
	case R_PREVIEW:
		lockscreen_preview();
		break;
	default:
		break;
	}
}

/* ---- the background ---------------------------------------------------------- */

#define SAME_LABEL() tr("Same as Now Playing")

static void set_value_text(int v, char *buf, size_t n) {
	np_set_text((np_set_t)s.set, v, buf, n);
}

static void on_set_value(int v) {
	np_look_t l;
	lock_look_read(&l);
	l.set[s.set] = (short)v;
	lock_look_write(&l, false);
	lockscreen_refresh();
	refresh();
}

/* Background's row (R_BG) or a setting of the selected one (its np_sets index). */
static void on_bg_row(lv_event_t *e) {
	int id = (int)(intptr_t)lv_event_get_user_data(e);
	lock_prefs_t p;
	lock_prefs_read(&p);
	if (!p.on) return; /* inert while the lock screen is off */
	np_look_t l;
	bool same = lock_look_read(&l);
	if (id == R_BG) {
		const char *list[NP_BG_COUNT + 1] = {SAME_LABEL()};
		for (int i = 0; i < NP_BG_COUNT; i++) list[i + 1] = tr(np_bg_label((np_bg_t)i));
		open_choice(R_BG, list, NP_BG_COUNT + 1, same ? 0 : (int)l.bg + 1);
	} else {
		const np_set_info_t *t = &np_sets[id];
		sheet_value_opts_t o = {.grow = t->hi - t->lo > 50, .settle = true}; /* the lock rebuilds its background */
		s.set = id;
		sheet_set_value_reset(t->def);
		sheet_open_value_ex(tr(t->name), t->lo, t->hi, l.set[id], t->lo, &o, set_value_text, on_set_value);
	}
}

static int32_t caret_width(void) {
	static int32_t w;
	if (!w) w = lv_text_get_width(ICON_CARET_RIGHT, (uint32_t)strlen(ICON_CARET_RIGHT), &icons_r24, 0);
	return w;
}

/* A row of the background card: its name as wide as its text, then the value and a caret. */
static void bg_row(int id, const char *name, const char *value, bool last, bool on) {
	lv_obj_t *r = kit_setting_row(s.bg_card, name, last);
	lv_obj_add_event_cb(r, on_bg_row, LV_EVENT_CLICKED, (void *)(intptr_t)id);
	lv_obj_set_flag(r, LV_OBJ_FLAG_CLICKABLE, on);
	lv_obj_t *n = lv_obj_get_child(r, 0);
	style_text(n, NULL, on ? ROLE_TEXT : ROLE_TEXT_FAINT);
	int32_t right = KIT_MARGIN + caret_width() + VALUE_GAP, name_w = CARD_W - KIT_MARGIN - right;
	int32_t nw = lv_text_get_width(name, (uint32_t)strlen(name), type_body, 0);
	if (nw > name_w - VALUE_GAP - VALUE_MIN_W) nw = name_w - VALUE_GAP - VALUE_MIN_W;
	lv_obj_set_width(n, nw);
	lv_obj_t *v = kit_label(r, type_secondary, on ? ROLE_TEXT_DIM : ROLE_TEXT_FAINT, name_w - nw - VALUE_GAP);
	lv_obj_set_style_text_align(v, LV_TEXT_ALIGN_RIGHT, 0);
	lv_obj_align(v, LV_ALIGN_RIGHT_MID, -right, 0);
	lv_label_set_text(v, value);
	lv_obj_align(kit_icon(r, &icons_r24, ICON_CARET_RIGHT, ROLE_TEXT_FAINT), LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
}

/* Background, then (its own look) the selected one's settings; following Now Playing's, the hint. */
static void make_bg_card(bool on) {
	np_look_t l;
	bool same = lock_look_read(&l);
	lv_obj_clean(s.bg_card);
	int count = 0, at = 0;
	for (int i = 0; !same && i < NP_SET_COUNT; i++) count += np_sets[i].bg == l.bg;
	bg_row(R_BG, tr("Background"), same ? SAME_LABEL() : tr(np_bg_label(l.bg)), count == 0, on);
	for (int i = 0; !same && i < NP_SET_COUNT; i++)
		if (np_sets[i].bg == l.bg) {
			char v[16];
			np_set_text((np_set_t)i, l.set[i], v, sizeof v);
			bg_row(i, tr(np_sets[i].name), v, ++at == count, on);
		}
	lv_obj_set_flag(s.bg_hint, LV_OBJ_FLAG_HIDDEN, !same);
}

/* ---- the page -------------------------------------------------------------- */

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

/* A row: its name, then a value and a caret (a choice sheet), a caret alone (Preview), or the switch. */
static void make_row(lv_obj_t *card, row_id_t id, bool has_value, bool last) {
	static int32_t caret_w;
	if (!caret_w) caret_w = lv_text_get_width(ICON_CARET_RIGHT, (uint32_t)strlen(ICON_CARET_RIGHT), &icons_r24, 0);
	bool sw_row = id == R_ON;
	int32_t right = KIT_MARGIN + (sw_row ? SWITCH_W : caret_w) + VALUE_GAP;
	const char *nm = tr(names[id]);
	lv_obj_t *r = kit_setting_row(card, nm, last);
	lv_obj_add_event_cb(r, on_row, LV_EVENT_CLICKED, (void *)(intptr_t)id);
	int32_t name_w = CARD_W - KIT_MARGIN - right, value_w = name_w;
	if (has_value) { /* the name as wide as its text, the value the rest */
		int32_t nw = lv_text_get_width(nm, (uint32_t)strlen(nm), type_body, 0);
		if (nw > name_w - VALUE_GAP - VALUE_MIN_W) nw = name_w - VALUE_GAP - VALUE_MIN_W;
		value_w = name_w - nw - VALUE_GAP;
		name_w = nw;
	}
	s.name[id] = lv_obj_get_child(r, 0);
	lv_obj_set_width(s.name[id], name_w);
	if (sw_row) {
		s.sw = kit_switch(r);
		lv_obj_remove_flag(s.sw, LV_OBJ_FLAG_CLICKABLE); /* the row takes the tap */
		lv_obj_align(s.sw, LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
		return;
	}
	if (has_value) {
		lv_obj_t *v = kit_label(r, type_secondary, ROLE_TEXT_DIM, value_w);
		lv_obj_set_style_text_align(v, LV_TEXT_ALIGN_RIGHT, 0);
		lv_obj_align(v, LV_ALIGN_RIGHT_MID, -right, 0);
		s.value[id] = v;
	}
	s.caret[id] = kit_icon(r, &icons_r24, ICON_CARET_RIGHT, ROLE_TEXT_FAINT);
	lv_obj_align(s.caret[id], LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
}

void lockset_page_create(void) {
	lv_obj_t *root = nav_make_root();
	s.scr = (nav_screen_t){.root = root, .show = show, .scroll_y = scroll_y, .grouped = true};
	style_bg(root, ROLE_BG_GROUPED);
	lv_obj_t *header = nav_header(root, tr("Lock screen"), true);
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
	make_row(card, R_ON, false, true);
	spacer(col, GROUP_GAP);
	card = section(col, tr("Look"));
	make_row(card, R_STYLE, true, false);
	make_row(card, R_POS, true, false);
	make_row(card, R_DATE, true, false);
	make_row(card, R_COLOUR, true, true);
	spacer(col, GROUP_GAP);
	s.bg_card = section(col, tr("Background"));
	s.bg_hint = kit_label(col, type_secondary, ROLE_TEXT_DIM, CARD_W - 2 * KIT_MARGIN);
	lv_label_set_long_mode(s.bg_hint, LV_LABEL_LONG_MODE_WRAP);
	lv_obj_set_height(s.bg_hint, LV_SIZE_CONTENT); /* (kit_label makes it one line high) */
	lv_obj_set_style_pad_top(s.bg_hint, 10, 0);
	/* TR: the arrow is a single right-pointing angle: the path Settings > Display > Now Playing */
	lv_label_set_text(s.bg_hint, tr("Follows the background set in Display \xe2\x80\xba Now Playing, without its reflection."));
	spacer(col, GROUP_GAP);
	card = kit_card_group(col);
	make_row(card, R_PREVIEW, false, true);
	nav_register(SCR_LOCKSET, &s.scr);
}
