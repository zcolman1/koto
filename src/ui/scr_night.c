#include "src/ui/scr_night.h"

#include <stdio.h>
#include <string.h>

#include "src/core/lang.h"
#include "src/ui/datetime.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/kit.h"
#include "src/ui/locklogic.h"
#include "src/ui/nav.h"
#include "src/ui/setfind.h"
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
#define SAVE_MS 600 /* the slider's last change to its save (prefs_set is a write, fsync and rename) */

typedef enum { R_ON, R_WARMTH, R_SCHEDULE, R_FROM, R_TO, R_COUNT } row_id_t;

static const char *const names[R_COUNT] = {TR_MARK("Night mode"), TR_MARK("Warmth"), TR_MARK("Schedule"), TR_MARK("From"), TR_MARK("To")};

/* What else the settings search finds a row by. */
static const char *const words[R_COUNT] = {
	[R_WARMTH] = SET_WORDS("colour temperature, color temperature, strength, intensity, blue light"),
	[R_SCHEDULE] = SET_WORDS("automatic, timer, sunset"),
	[R_FROM] = SET_WORDS("start, begin"),
	[R_TO] = SET_WORDS("end, stop, until"),
};

static struct {
	nav_screen_t scr;
	lv_obj_t *col; /* the scrolling column */
	lv_obj_t *name[R_COUNT];
	lv_obj_t *value[R_COUNT]; /* NULL for the switches */
	lv_obj_t *sw[R_COUNT];
	lv_obj_t *times, *times_gap; /* the From / To card and the space above it: hidden while Schedule is off */
	row_id_t open;               /* the row whose sheet is open */
	lv_obj_t *roller_row;        /* the open time sheet's rollers */
	bool h24;                    /* ... laid out for this clock */
	int warmth;                  /* the slider's last value, not yet saved */
	lv_timer_t *save;
	char text[R_COUNT][96];
} s;

static void get(ui_night_t *n) {
	const ui_actions_t *a = ui_actions();
	memset(n, 0, sizeof *n);
	n->warmth = 50;
	n->from_min = 21 * 60;
	n->to_min = 7 * 60;
	if (a && a->night_get) a->night_get(n);
}

/* Whether a row can be used now: the schedule needs a clock that is set, and its times the schedule. */
static bool there(int id) {
	ui_night_t n;
	get(&n);
	return id < R_SCHEDULE || (n.clock_set && (id == R_SCHEDULE || n.schedule));
}

static bool clock_h24(void) {
	const ui_actions_t *a = ui_actions();
	ui_clock_t c = {.h24 = true};
	if (a && a->get_clock) a->get_clock(&c);
	return c.h24;
}

/* Minutes after midnight as the clock shows them: "07:00", or "7:00 AM" with a 12-hour clock. */
static void time_text(int min, char *out, size_t n) {
	char hm[16], ap[64];
	lock_time_text(min / 60, min % 60, clock_h24(), hm, sizeof hm, ap, sizeof ap);
	if (ap[0]) snprintf(out, n, "%s %s", hm, ap);
	else snprintf(out, n, "%s", hm);
}

static void refresh(void) {
	ui_night_t n;
	get(&n);
	lv_obj_set_state(s.sw[R_ON], LV_STATE_CHECKED, n.on);
	snprintf(s.text[R_WARMTH], sizeof s.text[R_WARMTH], "%d", n.warmth);
	lv_label_set_text(s.value[R_WARMTH], s.text[R_WARMTH]);
	lv_obj_set_state(s.sw[R_SCHEDULE], LV_STATE_CHECKED, n.schedule && n.clock_set);
	/* Without a set clock the schedule cannot run: dim, and it says why. */
	lv_label_set_text(s.value[R_SCHEDULE], n.clock_set ? "" : tr("Set the clock first"));
	style_text(s.name[R_SCHEDULE], NULL, n.clock_set ? ROLE_TEXT : ROLE_TEXT_FAINT);
	style_text(s.value[R_SCHEDULE], NULL, ROLE_TEXT_FAINT);
	lv_obj_set_state(s.sw[R_SCHEDULE], LV_STATE_DISABLED, !n.clock_set);
	lv_obj_set_flag(lv_obj_get_parent(s.name[R_SCHEDULE]), LV_OBJ_FLAG_CLICKABLE, there(R_SCHEDULE));
	time_text(n.from_min, s.text[R_FROM], sizeof s.text[R_FROM]);
	time_text(n.to_min, s.text[R_TO], sizeof s.text[R_TO]);
	lv_label_set_text(s.value[R_FROM], s.text[R_FROM]);
	lv_label_set_text(s.value[R_TO], s.text[R_TO]);
	bool times = there(R_FROM);
	for (int i = 0; i < 2; i++) {
		lv_obj_t *o = i ? s.times : s.times_gap;
		if (times) lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
		else lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
	}
}

void night_page_changed(void) {
	if (!s.scr.root || nav_current_id() != SCR_NIGHT || lv_obj_has_flag(s.scr.root, LV_OBJ_FLAG_HIDDEN)) return;
	refresh();
}

/* ---- Warmth ---------------------------------------------------------------- */

static void flush_save(void) {
	if (!s.save) return;
	lv_timer_delete(s.save);
	s.save = NULL;
	const ui_actions_t *a = ui_actions();
	if (a && a->night_set_warmth) a->night_set_warmth(s.warmth, true);
}

static void on_save(lv_timer_t *t) {
	(void)t;
	flush_save();
}

static void warmth_text(int v, char *buf, size_t n) {
	snprintf(buf, n, "%d", v);
}

/* Applied at once, saved once the sliding stops. */
static void on_warmth(int v) {
	const ui_actions_t *a = ui_actions();
	s.warmth = v;
	if (a && a->night_set_warmth) a->night_set_warmth(v, false);
	if (s.save) lv_timer_reset(s.save);
	else {
		s.save = lv_timer_create(on_save, SAVE_MS, NULL);
		lv_timer_set_repeat_count(s.save, 1);
	}
	refresh();
}

/* ---- From and To ----------------------------------------------------------- */

static int32_t build_rollers(lv_obj_t *panel, int32_t y) {
	ui_night_t n;
	get(&n);
	s.h24 = clock_h24();
	s.roller_row = datetime_time_row(panel, s.open == R_FROM ? n.from_min : n.to_min, s.h24);
	lv_obj_set_pos(s.roller_row, KIT_MARGIN, y + KIT_MARGIN / 2);
	lv_obj_update_layout(s.roller_row);
	return lv_obj_get_height(s.roller_row) + KIT_MARGIN;
}

/* Done: the sheet is closed, its rollers still alive until the next loop turn. */
static void on_time(void *ud, int choice) {
	(void)ud;
	const ui_actions_t *a = ui_actions();
	if (choice != 0 || !s.roller_row || !a || !a->night_set_schedule) return;
	ui_night_t n;
	get(&n);
	int m = datetime_time_get(s.roller_row, s.h24);
	s.roller_row = NULL;
	a->night_set_schedule(n.schedule, s.open == R_FROM ? m : n.from_min, s.open == R_TO ? m : n.to_min);
	ui_night_changed();
}

/* ---- rows ------------------------------------------------------------------ */

static void on_row(lv_event_t *e) {
	row_id_t id = (row_id_t)(intptr_t)lv_event_get_user_data(e);
	const ui_actions_t *a = ui_actions();
	ui_night_t n;
	get(&n);
	switch (id) {
	case R_ON:
		if (a && a->night_set_on) a->night_set_on(!n.on); /* ui_night_changed refreshes */
		break;
	case R_WARMTH: {
		const sheet_value_opts_t opts = {.clear = true}; /* the page shows the tint as it changes */
		s.open = id;
		sheet_set_value_reset(UI_NIGHT_WARMTH_DEFAULT);
		sheet_open_value_ex(tr("Warmth"), 1, 100, n.warmth, 1, &opts, warmth_text, on_warmth);
		break;
	}
	case R_SCHEDULE:
		if (!n.clock_set || !a || !a->night_set_schedule) break; /* needs a clock */
		a->night_set_schedule(!n.schedule, n.from_min, n.to_min);
		ui_night_changed();
		break;
	case R_FROM:
	case R_TO:
		s.open = id;
		sheet_open_custom(tr(names[id]), build_rollers, tr("Done"), on_time, NULL);
		break;
	default:
		break;
	}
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

static lv_obj_t *make_row(lv_obj_t *card, row_id_t id, bool last) {
	static int32_t caret_w;
	if (!caret_w) caret_w = lv_text_get_width(ICON_CARET_RIGHT, (uint32_t)strlen(ICON_CARET_RIGHT), &icons_r24, 0);
	bool sw_row = id == R_ON || id == R_SCHEDULE;
	int32_t right = KIT_MARGIN + (sw_row ? SWITCH_W : caret_w) + VALUE_GAP;
	const char *nm = tr(names[id]);
	lv_obj_t *r = kit_setting_row(card, nm, last);
	setfind_add(&(setfind_row_t){.page = SCR_NIGHT, .id = id, .name = nm, .words = words[id],
								 .section = id > R_SCHEDULE ? tr(names[R_SCHEDULE]) : NULL, .row = r});
	lv_obj_add_event_cb(r, on_row, LV_EVENT_CLICKED, (void *)(intptr_t)id);
	int32_t name_w = CARD_W - KIT_MARGIN - right, value_w = name_w;
	if (id != R_ON) { /* the name as wide as its text, the value the rest */
		int32_t nw = lv_text_get_width(nm, (uint32_t)strlen(nm), type_body, 0);
		if (nw > name_w - VALUE_GAP - VALUE_MIN_W) nw = name_w - VALUE_GAP - VALUE_MIN_W;
		value_w = name_w - nw - VALUE_GAP;
		name_w = nw;
	}
	s.name[id] = lv_obj_get_child(r, 0);
	lv_obj_set_width(s.name[id], name_w);
	if (sw_row) {
		s.sw[id] = kit_switch(r);
		lv_obj_remove_flag(s.sw[id], LV_OBJ_FLAG_CLICKABLE); /* the row takes the tap */
		lv_obj_align(s.sw[id], LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
	}
	if (id != R_ON) {
		/* Schedule's value ("Set the clock first") sits left of its switch. */
		lv_obj_t *v = kit_label(r, type_secondary, ROLE_TEXT_DIM, value_w);
		lv_obj_set_style_text_align(v, LV_TEXT_ALIGN_RIGHT, 0);
		lv_obj_align(v, LV_ALIGN_RIGHT_MID, -right, 0);
		s.value[id] = v;
	}
	if (!sw_row) {
		lv_obj_t *c = kit_icon(r, &icons_r24, ICON_CARET_RIGHT, ROLE_TEXT_FAINT);
		lv_obj_align(c, LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
	}
	return r;
}

static void hidden(void) {
	flush_save(); /* the slider's last value, before the page goes */
}

void night_page_create(void) {
	lv_obj_t *root = nav_make_root();
	s.scr = (nav_screen_t){.root = root, .show = show, .scroll_y = scroll_y, .hide = hidden, .grouped = true};
	style_bg(root, ROLE_BG_GROUPED);
	lv_obj_t *header = nav_header(root, tr("Night mode"), true);
	setfind_page(&(setfind_page_t){.page = SCR_NIGHT, .title = tr("Night mode"), .there = there});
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
	kit_large_title(spacer(col, KIT_LARGE_TITLE_H), tr("Night mode"), 0);

	spacer(col, GROUP_H / 2);
	lv_obj_t *card = kit_card_group(col);
	make_row(card, R_ON, false);
	make_row(card, R_WARMTH, true);
	spacer(col, GROUP_GAP);
	card = kit_card_group(col);
	make_row(card, R_SCHEDULE, true);
	s.times_gap = spacer(col, GROUP_GAP);
	s.times = kit_card_group(col);
	make_row(s.times, R_FROM, false);
	make_row(s.times, R_TO, true);
	nav_register(SCR_NIGHT, &s.scr);
}
