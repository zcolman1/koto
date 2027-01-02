#include "src/ui/scr_datetime.h"

#include "src/core/lang.h"
#include "src/ui/datetime.h"
#include "src/ui/kit.h"
#include "src/ui/nav.h"
#include "src/ui/scr_setup.h"
#include "src/ui/setfind.h"
#include "src/ui/style.h"
#include "src/ui/ui.h"

#define ROOT_H (800 - KIT_STATUS_H)
#define TOP_GAP 12 /* under the large title: the first card has no section label (scr_settings.c) */

/* Two pages: Date & time (the switches, the Time zone row and a Set manually row) and Set manually (the
 * Date and Time wheels), the second holding the wheels the first's controls own (datetime_create). No Done:
 * a switch or zone change is saved at once, the wheels when Set manually is left. */
static nav_screen_t scr, set_scr;
static lv_obj_t *header, *set_header, *col;

bool datetime_page_save(void) {
	const ui_actions_t *a = ui_actions();
	ui_clock_t c;
	datetime_get(&c);
	if (!a || !a->set_clock) return true;
	if (!a->set_clock(&c)) return false;
	datetime_saved();
	datetime_wheels_now(); /* a zone change can shift the displayed date and time */
	return true;
}

static void save(void) {
	datetime_page_save();
}

lv_obj_t *datetime_set_page_root(void) {
	return set_scr.root;
}

void datetime_set_page_adopt(void) {
	lv_obj_t *wheels = datetime_wheels();
	if (!wheels) return;
	lv_obj_set_pos(wheels, 0, KIT_TOPBAR_H);
	lv_obj_set_height(wheels, ROOT_H - KIT_TOPBAR_H);
	kit_bottom_inset(wheels);
	nav_header_track(set_header, wheels);
}

/* Set automatically: clock.auto, saved at once (the network sets the clock on its next connect). */
static void on_auto(lv_event_t *e) {
	const ui_actions_t *a = ui_actions();
	if (a && a->set_clock_auto) a->set_clock_auto(lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED));
}

/* The controls can go with another page's (Setup makes its own set). */
static void on_col_deleted(lv_event_t *e) {
	if (lv_event_get_target_obj(e) == col) col = NULL;
}

/* The large title's block, at the top of the column. */
static void add_title(void) {
	lv_obj_t *g = lv_obj_create(col);
	lv_obj_remove_style_all(g);
	lv_obj_set_size(g, 480, KIT_LARGE_TITLE_H + TOP_GAP);
	lv_obj_remove_flag(g, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	kit_large_title(g, tr("Date & time"), 0);
	lv_obj_move_to_index(g, 0);
}

/* The controls from the clock as it is now, Set automatically at the top; scrolled to scroll_y. */
static void build(int32_t scroll_y) {
	const ui_actions_t *a = ui_actions();
	ui_clock_t c = {.year = 2026, .month = 1, .day = 1, .hour = 12, .minute = 0, .h24 = true, .show = true};
	if (a && a->get_clock) a->get_clock(&c);
	col = datetime_create(scr.root, &c, set_scr.root, false);
	lv_obj_add_event_cb(col, on_col_deleted, LV_EVENT_DELETE, NULL);
	add_title();
	datetime_on_change(save);
	lv_obj_t *sw = datetime_add_switch_first(tr("Set automatically"), !a || !a->clock_auto || a->clock_auto());
	lv_obj_add_event_cb(sw, on_auto, LV_EVENT_VALUE_CHANGED, NULL);
	lv_obj_set_pos(col, 0, KIT_TOPBAR_H);
	lv_obj_set_height(col, ROOT_H - KIT_TOPBAR_H);
	kit_bottom_inset(col); /* the last control scrolls clear of the mini player */
	nav_header_track(header, col); /* the bar's title and hairline show while it is scrolled */
	datetime_set_page_adopt();
	if (scroll_y > 0) {
		lv_obj_update_layout(col);
		lv_obj_scroll_to_y(col, scroll_y, LV_ANIM_OFF);
	}
}

static void datetime_show(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	if (datetime_returning()) return; /* back from the zone or Set manually page: the controls as the person left them */
	build(scroll_y);
}

static int32_t datetime_scroll_y(void) {
	return col ? lv_obj_get_scroll_y(col) : 0;
}

/* The wheels are the Date & time controls' own: shown only over them. */
static bool set_available(intptr_t arg, const char *state) {
	(void)arg;
	(void)state;
	return datetime_wheels() != NULL;
}

static void set_show(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	(void)scroll_y;
	datetime_wheels_now();
}

static int32_t set_scroll_y(void) {
	return 0;
}

/* Set manually is left (back, a swipe, a jump elsewhere): a wheel moved, the clock is set to them. */
static void set_hide(void) {
	if (datetime_wheels_touched()) {
		/* A late sync can supersede the manual step while its wheels are open. */
		if (setup_running() && setup_clock_synced()) {
			datetime_saved();
			datetime_wheels_now();
		} else save();
	}
	datetime_hidden();
}

void datetime_page_create(void) {
	lv_obj_t *root = nav_make_root();
	scr = (nav_screen_t){.root = root, .show = datetime_show, .scroll_y = datetime_scroll_y, .hide = datetime_hidden,
		.grouped = true};
	style_bg(root, ROLE_BG_GROUPED);
	header = nav_header(root, tr("Date & time"), true);
	setfind_page(&(setfind_page_t){.page = SCR_DATETIME, .title = tr("Date & time")});
	nav_header_set_large_title(header, true);
	nav_register(SCR_DATETIME, &scr);
	/* The controls are made at each show (build, datetime_create): the settings search finds their rows by name. Set
	 * manually is not opened itself, as its wheels are the controls'. */
	static const struct {
		const char *name, *words;
	} rows[] = {
		{TR_MARK("Set automatically"), SET_WORDS("network time, sync, internet, clock")}, {TR_MARK("Set manually"), SET_WORDS("clock, hour, minute, day, month, year")},
		{TR_MARK("Time zone"), SET_WORDS("timezone, city, country, utc, summer time")}, {TR_MARK("24-hour clock"), SET_WORDS("12-hour, am, pm, time format")},
		{TR_MARK("Show time"), SET_WORDS("clock, status bar")},
	};
	for (size_t i = 0; i < sizeof rows / sizeof rows[0]; i++)
		setfind_add(&(setfind_row_t){.page = SCR_DATETIME, .name = tr(rows[i].name), .words = rows[i].words});

	lv_obj_t *set_root = nav_make_root();
	set_scr = (nav_screen_t){.root = set_root, .show = set_show, .scroll_y = set_scroll_y, .hide = set_hide,
		.available = set_available, .grouped = true};
	style_bg(set_root, ROLE_BG_GROUPED);
	set_header = nav_header(set_root, tr("Set manually"), true);
	nav_register(SCR_DATETIME_SET, &set_scr);
}

/* Ruling R11: the page shows the clock the network set, where it is scrolled, unless the person has
 * pressed one of its controls since it was shown (their choice is not undone under them). */
void datetime_page_clock_changed(void) {
	if (nav_current_id() != SCR_DATETIME || lv_obj_has_flag(scr.root, LV_OBJ_FLAG_HIDDEN) || datetime_touched()) return;
	build(col ? lv_obj_get_scroll_y(col) : 0);
}
