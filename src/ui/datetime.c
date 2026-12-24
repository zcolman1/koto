#include "src/ui/datetime.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "src/app/clock.h"
#include "src/core/lang.h"
#include "src/core/zones.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/kit.h"
#include "src/ui/nav.h"
#include "src/ui/nighttint.h"
#include "src/ui/style.h"
#include "src/ui/theme.h"

#define ROLLER_GAP 9
#define ROLLER_LINE_SPACE 14 /* between a roller's rows */
#define ROLLER_LINE_SPACE_BARE 21 /* ... of the Date and Time wheels with no mini player: they fill the page to its end */
#define ROLLER_R 12
#define FADE_INSET 8 /* the fades' ends short of the row's: clear of its card's round corners, past any text */
#define ROW_FIRST 1 /* a wheel row's first roller: its band is child 0 */
#define ROLLER_ROWS 5 /* lines a wheel shows: the selected one and two each side */
/* The grouped look of Settings (scr_settings.c). */
#define CARD_W 448      /* kit_card_group's width */
#define CARD_GAP 16     /* between the two cards */
#define GROUP_H 43      /* a wheel's section label's band: the label sits at its bottom (both wheels fit over the mini player) */
#define LABEL_GAP 8     /* from the section label to the card below */
#define LABEL_X 40      /* a section label: the card's x 16 and the row's inset 24 */
#define WHEEL_INSET ((CARD_W - (480 - 2 * KIT_MARGIN)) / 2) /* a wheel row in its card */
#define SWITCH_W 64     /* kit_switch's width */
#define VALUE_MIN_W 60  /* the least room a row's value is left beside its name (a translated name is wider than English) */
#define ROW_LINE 1      /* a row's hairline: kit_setting_row's second child */
#define YEAR_MIN 2025
#define YEAR_MAX 2037 /* the target's time_t is 32-bit */
#define VALUE_GAP 10 /* between a row's name, its value and its caret or switch */

static struct {
	lv_obj_t *col;
	lv_obj_t *clock_card; /* the first card: Set manually, Time zone and what the caller adds (the second has the switches) */
	lv_obj_t *wheels; /* the Date and Time wheels' column: the Set manually page's, or col itself */
	lv_obj_t *manual_value; /* the Set manually row's date and time; NULL with the wheels in col */
	lv_obj_t *manual_row;
	lv_obj_t *day, *month, *year, *hour, *ampm, *minute, *zone_value, *sw24, *swshow; /* swshow: NULL in the brief form */
	bool show; /* the brief form's Show time: as it was */
	char zone_name[64]; /* the named zone ("" = the fixed offset): from init, then the zone page's choice */
	int offset_min;     /* the fixed offset, kept as it is while no zone is chosen */
	bool touched; /* a control was pressed since datetime_create */
	bool wheels_touched; /* a wheel was pressed since datetime_create or datetime_saved: else datetime_get reads now */
} dt;

static void (*changed_fn)(void); /* datetime_on_change's: both pages that hold the controls save each change */

/* After the change's own handlers (24-hour clock lays the hour wheel out again first). */
static void changed_async(void *ud) {
	(void)ud;
	if (changed_fn && dt.col) changed_fn();
}

static void on_changed(lv_event_t *e) {
	(void)e;
	if (changed_fn) lv_async_call(changed_async, NULL);
}

static bool away; /* the zone or Set manually page is open over the column: a return keeps it (datetime_returning) */

static void on_touched(lv_event_t *e) {
	(void)e;
	dt.touched = true;
}

static void on_wheel(lv_event_t *e) {
	(void)e;
	dt.touched = dt.wheels_touched = true;
}

static void manual_refresh(void);

static void on_wheel_changed(lv_event_t *e) {
	(void)e;
	manual_refresh();
}

static void on_deleted(lv_event_t *e) {
	(void)e;
	lv_obj_t *wheels = dt.wheels != dt.col ? dt.wheels : NULL;
	memset(&dt, 0, sizeof dt);
	if (wheels) lv_obj_delete(wheels); /* on another page's root: it goes with the column */
}

static lv_obj_t *spacer(lv_obj_t *col, int32_t h) {
	lv_obj_t *g = lv_obj_create(col);
	lv_obj_remove_style_all(g);
	lv_obj_set_size(g, 480, h);
	lv_obj_remove_flag(g, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	return g;
}

/* A section label in the wheels' column, then the card its wheel row goes in. */
static lv_obj_t *wheel_card(const char *text) {
	lv_obj_t *g = spacer(dt.wheels, GROUP_H);
	kit_section_label(g, text, LABEL_X, GROUP_H - lv_font_get_line_height(type_caption) - LABEL_GAP);
	lv_obj_t *card = kit_card_group(dt.wheels);
	lv_obj_set_style_pad_hor(card, WHEEL_INSET, 0);
	return card;
}

/* A wheel row: the rollers stand on the card with no box of their own; one band the row's width marks
 * the selected line behind all of them, and the lines above and below it fade into the card. */

static int32_t line_space = ROLLER_LINE_SPACE; /* the wheels' being made */

static int32_t pitch(void) { /* a roller line and the space under it */
	return lv_font_get_line_height(type_body) + line_space;
}

/* The fades' colour: the card's (or the sheet's) background, both ends of the gradient alike, so only
 * the opacity runs. One shared style per background role, refilled on a theme change. */
#define FADES 3 /* two are used: the wheels' card and Night mode's sheet (surface) */
static struct {
	role_t role;
	lv_style_t style;
} fade[FADES];
static int n_fade;

static void fade_fill(int i) {
	lv_color_t c = nighttint_color(style_rgb(fade[i].role));
	lv_style_set_bg_color(&fade[i].style, c);
	lv_style_set_bg_grad_color(&fade[i].style, c);
}

static void fades_changed(void) {
	for (int i = 0; i < n_fade; i++) fade_fill(i);
	lv_obj_report_style_change(NULL);
}

static lv_style_t *fade_style(role_t bg) {
	for (int i = 0; i < n_fade; i++)
		if (fade[i].role == bg) return &fade[i].style;
	if (n_fade == 0) style_listen(fades_changed);
	int i = n_fade < FADES ? n_fade++ : FADES - 1;
	fade[i].role = bg;
	lv_style_init(&fade[i].style);
	lv_style_set_bg_opa(&fade[i].style, LV_OPA_COVER);
	lv_style_set_bg_grad_dir(&fade[i].style, LV_GRAD_DIR_VER);
	fade_fill(i);
	return &fade[i].style;
}

/* An overlay of the row, out of its layout and of touch: bg's colour over the wheels' outer lines,
 * opaque at the row's edge (top or bottom) and clear at the band. */
static void fade_over(lv_obj_t *r, role_t bg, bool top) {
	lv_obj_t *f = lv_obj_create(r);
	lv_obj_remove_style_all(f);
	lv_obj_add_flag(f, LV_OBJ_FLAG_IGNORE_LAYOUT);
	lv_obj_remove_flag(f, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_style(f, fade_style(bg), 0);
	lv_obj_set_style_bg_main_opa(f, top ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
	lv_obj_set_style_bg_grad_opa(f, top ? LV_OPA_TRANSP : LV_OPA_COVER, 0);
	lv_obj_set_size(f, 480 - 2 * KIT_MARGIN - 2 * FADE_INSET, (ROLLER_ROWS / 2) * pitch());
	lv_obj_align(f, top ? LV_ALIGN_TOP_MID : LV_ALIGN_BOTTOM_MID, 0, 0);
}

/* The row on bg (the card's or the sheet's background), its band band; the rollers go in with roller(),
 * then row_done() puts the fades over them. */
static lv_obj_t *row(lv_obj_t *parent, role_t band) {
	lv_obj_t *r = lv_obj_create(parent);
	lv_obj_remove_style_all(r);
	lv_obj_set_size(r, 480 - 2 * KIT_MARGIN, ROLLER_ROWS * pitch());
	lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
	lv_obj_set_style_pad_column(r, ROLLER_GAP, 0);
	lv_obj_remove_flag(r, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_t *b = lv_obj_create(r);
	lv_obj_remove_style_all(b);
	lv_obj_add_flag(b, LV_OBJ_FLAG_IGNORE_LAYOUT);
	lv_obj_remove_flag(b, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_size(b, LV_PCT(100), pitch());
	lv_obj_set_style_radius(b, ROLLER_R, 0);
	style_bg(b, band);
	lv_obj_center(b);
	return r;
}

static void row_done(lv_obj_t *r, role_t bg) {
	fade_over(r, bg, true);
	fade_over(r, bg, false);
}

/* The AM / PM texts, translated. */
static const char *ampm_name(bool pm) {
	return clock_ampm(pm);
}

/* The AM/PM roller's options: "AM\nPM", translated. */
static void ampm_options(char *out, size_t cap) {
	snprintf(out, cap, "%s\n%s", ampm_name(false), ampm_name(true));
}

/* The rollers share the row's width evenly (a hidden AM/PM leaves no gap). The font and the line
 * space come before the row count: the height is worked out from them when it is set. */
static lv_obj_t *roller(lv_obj_t *parent, const char *options) {
	lv_obj_t *r = lv_roller_create(parent);
	lv_roller_set_options(r, options, LV_ROLLER_MODE_NORMAL);
	lv_obj_set_flex_grow(r, 1);
	lv_obj_set_style_text_font(r, type_body, 0);
	lv_obj_set_style_text_line_space(r, line_space, LV_PART_MAIN);
	lv_obj_set_style_border_width(r, 0, LV_PART_MAIN);
	lv_obj_set_style_pad_all(r, 0, LV_PART_MAIN);
	lv_roller_set_visible_row_count(r, ROLLER_ROWS);
	/* No box: the band behind the row marks the selected line. */
	lv_obj_set_style_bg_opa(r, LV_OPA_TRANSP, LV_PART_MAIN);
	lv_obj_set_style_bg_opa(r, LV_OPA_TRANSP, LV_PART_SELECTED);
	style_apply(r, PROP_TEXT, ROLE_TEXT_DIM, LV_PART_MAIN);
	style_apply(r, PROP_TEXT, ROLE_TEXT, LV_PART_SELECTED);
	lv_obj_add_event_cb(r, on_wheel, LV_EVENT_PRESSED, NULL);
	lv_obj_add_event_cb(r, on_wheel_changed, LV_EVENT_VALUE_CHANGED, NULL);
	return r;
}

/* "1\n2\n...\nn" from first, zero-padded to two digits when pad. */
static void numbers(char *out, size_t cap, int first, int last, bool pad) {
	size_t n = 0;
	out[0] = '\0';
	for (int i = first; i <= last && n + 8 < cap; i++)
		n += (size_t)snprintf(out + n, cap - n, pad ? "%s%02d" : "%s%d", i > first ? "\n" : "", i);
}

static int clampi(int v, int lo, int hi) {
	return v < lo ? lo : v > hi ? hi : v;
}

static bool h24_on(void) {
	return lv_obj_has_state(dt.sw24, LV_STATE_CHECKED);
}

/* The hour roller's options for the mode; sel is the 24-hour hour to show. */
static void set_hours(bool h24, int hour) {
	char opts[160];
	if (h24) {
		numbers(opts, sizeof opts, 0, 23, true);
		lv_roller_set_options(dt.hour, opts, LV_ROLLER_MODE_NORMAL);
		lv_roller_set_selected(dt.hour, (uint32_t)hour, LV_ANIM_OFF);
		lv_obj_add_flag(dt.ampm, LV_OBJ_FLAG_HIDDEN);
	} else {
		numbers(opts, sizeof opts, 1, 12, false);
		lv_roller_set_options(dt.hour, opts, LV_ROLLER_MODE_NORMAL);
		lv_roller_set_selected(dt.hour, (uint32_t)((hour + 11) % 12), LV_ANIM_OFF); /* 0 -> 12, 13 -> 1 */
		lv_roller_set_selected(dt.ampm, hour >= 12, LV_ANIM_OFF);
		lv_obj_remove_flag(dt.ampm, LV_OBJ_FLAG_HIDDEN);
	}
}

static int hour24(bool h24) {
	int sel = (int)lv_roller_get_selected(dt.hour);
	if (h24) return sel;
	return (sel + 1) % 12 + (lv_roller_get_selected(dt.ampm) ? 12 : 0);
}

static void on_24h(lv_event_t *e) {
	(void)e;
	/* hour24 reads the roller as it was laid out for the other mode. */
	bool now = h24_on();
	set_hours(now, hour24(!now));
	manual_refresh();
}

/* The rows of a card can be added to, moved and hidden, so each has a hairline and the last one shown hides its own. */
static void card_lines(lv_obj_t *card) {
	bool last = true;
	for (int32_t i = (int32_t)lv_obj_get_child_count(card) - 1; i >= 0; i--) {
		lv_obj_t *r = lv_obj_get_child(card, i), *line = lv_obj_get_child(r, ROW_LINE);
		if (line) lv_obj_set_flag(line, LV_OBJ_FLAG_HIDDEN, last); /* none yet: the row is being made */
		if (!lv_obj_has_flag(r, LV_OBJ_FLAG_HIDDEN)) last = false;
	}
}

static void on_card_changed(lv_event_t *e) {
	card_lines(lv_event_get_current_target_obj(e));
}

static lv_obj_t *rows_card(void) {
	lv_obj_t *c = kit_card_group(dt.col);
	lv_obj_add_event_cb(c, on_card_changed, LV_EVENT_CHILD_CHANGED, NULL); /* a row moved */
	return c;
}

/* A row with its name, name_w wide. */
static lv_obj_t *card_row(lv_obj_t *card, const char *name, int32_t name_w) {
	lv_obj_t *r = kit_setting_row(card, name, false);
	lv_obj_set_width(lv_obj_get_child(r, 0), name_w);
	card_lines(card);
	return r;
}

/* A row with the text at left, a switch at right; a tap anywhere on the row toggles it. */
static void on_row(lv_event_t *e) {
	lv_obj_t *sw = lv_event_get_user_data(e);
	lv_obj_set_state(sw, LV_STATE_CHECKED, !lv_obj_has_state(sw, LV_STATE_CHECKED));
	lv_obj_send_event(sw, LV_EVENT_VALUE_CHANGED, NULL);
}

static lv_obj_t *switch_row(lv_obj_t *card, const char *text, bool on, bool tracked) {
	lv_obj_t *r = card_row(card, text, CARD_W - 2 * KIT_MARGIN - SWITCH_W - VALUE_GAP);
	/* The row is the target, the full KIT_ROW_TEXT_H; the switch itself is only 38 tall. */
	lv_obj_t *sw = kit_switch(r);
	lv_obj_remove_flag(sw, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_align(sw, LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
	if (on) lv_obj_add_state(sw, LV_STATE_CHECKED);
	lv_obj_add_event_cb(r, on_row, LV_EVENT_CLICKED, sw);
	if (tracked) {
		lv_obj_add_event_cb(r, on_touched, LV_EVENT_PRESSED, NULL);
		lv_obj_add_event_cb(sw, on_changed, LV_EVENT_VALUE_CHANGED, NULL);
	}
	return sw;
}

/* The zone's offset now when a zone is chosen and the database has it. */
static bool zone_now(int *off) {
	return dt.zone_name[0] && zones_valid(zones_root(), dt.zone_name) && zones_offset(dt.zone_name, time(NULL), off);
}

/* The Time zone row's value: "<city> (UTC+hh:mm)", or the offset alone without a zone. */
static void zone_refresh(void) {
	char off[16], text[128];
	int o;
	if (zone_now(&o)) {
		char shown[64], *city;
		clock_offset_label(o, off, sizeof off);
		zones_shown(dt.zone_name, shown, sizeof shown);
		city = strstr(shown, " / ") ? strrchr(shown, '/') + 2 : shown;
		if (strcmp(city, off) == 0) snprintf(text, sizeof text, "%s", off);
		else snprintf(text, sizeof text, "%s (%s)", city, off);
	} else {
		clock_offset_label(dt.offset_min, text, sizeof text);
	}
	lv_label_set_text(dt.zone_value, text);
}

static void on_zone_row(lv_event_t *e) {
	(void)e;
	datetime_open_zones();
}

/* A link row's tap: its page over the column, which a return keeps (datetime_returning). */
static void on_link_row(lv_event_t *e) {
	if (!dt.col) return;
	nav_go((screen_id_t)(intptr_t)lv_event_get_user_data(e), 0);
	away = true; /* after the go: the column's page is hidden by it */
}

/* A row that opens a page: the name at left, a value (returned) and a caret at right. */
static lv_obj_t *link_row(const char *name, lv_event_cb_t cb, void *ud) {
	static int32_t caret_w;
	if (!caret_w) caret_w = lv_text_get_width(ICON_CARET_RIGHT, (uint32_t)strlen(ICON_CARET_RIGHT), &icons_r24, 0);
	const int32_t right = KIT_MARGIN + caret_w + VALUE_GAP, w = CARD_W - KIT_MARGIN - right;
	/* The name as wide as its text, the value the rest. */
	int32_t nw = lv_text_get_width(name, (uint32_t)strlen(name), type_body, 0);
	if (nw > w - VALUE_GAP - VALUE_MIN_W) nw = w - VALUE_GAP - VALUE_MIN_W;
	lv_obj_t *r = card_row(dt.clock_card, name, nw);
	lv_obj_add_event_cb(r, cb, LV_EVENT_CLICKED, ud);
	lv_obj_t *v = kit_label(r, type_secondary, ROLE_TEXT_DIM, w - nw - VALUE_GAP);
	lv_obj_set_style_text_align(v, LV_TEXT_ALIGN_RIGHT, 0);
	lv_obj_align(v, LV_ALIGN_RIGHT_MID, -right, 0);
	lv_obj_align(kit_icon(r, &icons_r24, ICON_CARET_RIGHT, ROLE_TEXT_FAINT), LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
	return v;
}

/* The Set manually row's value: the wheels' date and time ("10 Nov, 15:43" or "10 Nov, 3:43 PM"; with the year
 * a 12-hour value does not fit beside the name). */
static void manual_refresh(void) {
	if (!dt.manual_value) return;
	int year = YEAR_MIN + (int)lv_roller_get_selected(dt.year), month = 1 + (int)lv_roller_get_selected(dt.month);
	int day = 1 + (int)lv_roller_get_selected(dt.day), dim = clock_days_in_month(year, month);
	if (day > dim) day = dim;
	bool h24 = h24_on();
	int h = hour24(h24), m = (int)lv_roller_get_selected(dt.minute);
	char text[64];
	const char *mon = lang_month_in_date(month - 1, true);
	/* TR: day, short month, hour, minute (24-hour): "10 Nov, 15:43". */
	if (h24) snprintf(text, sizeof text, tr("%1$d %2$s, %3$02d:%4$02d"), day, mon, h, m);
	/* TR: day, short month, hour, minute, AM or PM (12-hour): "10 Nov, 3:43 PM". */
	else snprintf(text, sizeof text, tr("%1$d %2$s, %3$d:%4$02d %5$s"), day, mon, (h + 11) % 12 + 1, m, h >= 12 ? ampm_name(true) : ampm_name(false));
	lv_label_set_text(dt.manual_value, text);
}

/* A flex column, 480 wide, scrolling vertically, its children centred (the cards). */
static lv_obj_t *column(lv_obj_t *parent) {
	lv_obj_t *c = lv_obj_create(parent);
	lv_obj_remove_style_all(c);
	lv_obj_set_width(c, 480);
	lv_obj_set_flex_flow(c, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(c, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_add_flag(c, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_scroll_dir(c, LV_DIR_VER);
	return c;
}

/* The Date and Time wheels to c's (the hour as the 24-hour switch has it), a value they do not hold clamped. */
static void wheels_set(const ui_clock_t *c, bool h24) {
	lv_roller_set_selected(dt.day, (uint32_t)clampi(c->day, 1, 31) - 1, LV_ANIM_OFF);
	lv_roller_set_selected(dt.month, (uint32_t)clampi(c->month, 1, 12) - 1, LV_ANIM_OFF);
	lv_roller_set_selected(dt.year, (uint32_t)clampi(c->year, YEAR_MIN, YEAR_MAX) - YEAR_MIN, LV_ANIM_OFF);
	lv_roller_set_selected(dt.minute, (uint32_t)clampi(c->minute, 0, 59), LV_ANIM_OFF);
	set_hours(h24, clampi(c->hour, 0, 23));
}

lv_obj_t *datetime_create(lv_obj_t *parent, const ui_clock_t *init, lv_obj_t *wheels_parent, bool brief) {
	if (dt.col) lv_obj_delete(dt.col);
	char opts[256];
	dt.col = column(parent);
	dt.wheels = wheels_parent ? column(wheels_parent) : dt.col;
	lv_obj_add_event_cb(dt.col, on_deleted, LV_EVENT_DELETE, NULL);
	memcpy(dt.zone_name, init->zone, sizeof dt.zone_name);
	dt.zone_name[sizeof dt.zone_name - 1] = '\0';
	dt.offset_min = init->offset_min;
	away = false;

	/* On a page of their own with no mini player under them the wheels are taller. */
	line_space = wheels_parent && kit_bottom_pad() < KIT_BOTTOM_INSET ? ROLLER_LINE_SPACE_BARE : ROLLER_LINE_SPACE;
	lv_obj_t *r = row(wheel_card(tr("Date")), ROLE_PRESSED);
	numbers(opts, sizeof opts, 1, 31, false);
	dt.day = roller(r, opts);
	char mopts[512] = "";
	for (int i = 0; i < 12; i++) {
		size_t l = strlen(mopts);
		snprintf(mopts + l, sizeof mopts - l, "%s%s", i ? "\n" : "", lang_month(i, true));
	}
	dt.month = roller(r, mopts);
	numbers(opts, sizeof opts, YEAR_MIN, YEAR_MAX, false);
	dt.year = roller(r, opts);
	row_done(r, ROLE_CARD);

	r = row(wheel_card(tr("Time")), ROLE_PRESSED);
	dt.hour = roller(r, "0");
	ampm_options(opts, sizeof opts);
	dt.ampm = roller(r, opts);
	numbers(opts, sizeof opts, 0, 59, true);
	dt.minute = roller(r, opts);
	lv_obj_move_to_index(dt.ampm, ROW_FIRST + 2); /* hour, minute, then AM/PM */
	row_done(r, ROLE_CARD);
	line_space = ROLLER_LINE_SPACE; /* a sheet's (datetime_time_row) */

	dt.clock_card = rows_card();
	dt.show = init->show;
	if (brief) {
		dt.zone_value = link_row(tr("Time zone"), on_zone_row, NULL);
		dt.sw24 = switch_row(dt.clock_card, tr("24-hour clock"), init->h24, true);
		dt.manual_row = lv_obj_get_parent(link_row(tr("Set manually"), on_link_row, (void *)(intptr_t)SCR_DATETIME_SET));
	} else {
		if (wheels_parent) dt.manual_value = link_row(tr("Set manually"), on_link_row, (void *)(intptr_t)SCR_DATETIME_SET);
		dt.zone_value = link_row(tr("Time zone"), on_zone_row, NULL);
		spacer(dt.col, CARD_GAP);
		lv_obj_t *display = rows_card();
		dt.sw24 = switch_row(display, tr("24-hour clock"), init->h24, true);
		dt.swshow = switch_row(display, tr("Show time"), init->show, true);
	}
	zone_refresh();
	lv_obj_add_event_cb(dt.sw24, on_24h, LV_EVENT_VALUE_CHANGED, NULL);
	wheels_set(init, init->h24);
	manual_refresh();
	return dt.col;
}

void datetime_show_manual(bool show) {
	if (!dt.manual_row || lv_obj_has_flag(dt.manual_row, LV_OBJ_FLAG_HIDDEN) == !show) return;
	lv_obj_set_flag(dt.manual_row, LV_OBJ_FLAG_HIDDEN, !show);
	card_lines(dt.clock_card);
}

void datetime_wheels_now(void) {
	const ui_actions_t *a = ui_actions();
	if (!dt.col || dt.wheels_touched || !a || !a->get_clock) return;
	ui_clock_t now;
	a->get_clock(&now);
	wheels_set(&now, h24_on());
	manual_refresh();
}

lv_obj_t *datetime_wheels(void) {
	return dt.wheels != dt.col ? dt.wheels : NULL;
}

void datetime_saved(void) {
	dt.touched = dt.wheels_touched = false;
}

bool datetime_wheels_touched(void) {
	return dt.col && dt.wheels_touched;
}

void datetime_on_change(void (*fn)(void)) {
	changed_fn = fn;
}

lv_obj_t *datetime_add_switch_first(const char *text, bool on) {
	if (!dt.col) return NULL;
	lv_obj_t *sw = switch_row(dt.clock_card, text, on, false);
	lv_obj_move_to_index(lv_obj_get_parent(sw), 0);
	return sw;
}

bool datetime_touched(void) {
	return dt.col && dt.touched;
}

void datetime_get(ui_clock_t *out) {
	memset(out, 0, sizeof *out);
	if (!dt.col) return;
	out->h24 = h24_on();
	out->show = dt.swshow ? lv_obj_has_state(dt.swshow, LV_STATE_CHECKED) : dt.show;
	out->year = YEAR_MIN + (int)lv_roller_get_selected(dt.year);
	out->month = 1 + (int)lv_roller_get_selected(dt.month);
	out->day = 1 + (int)lv_roller_get_selected(dt.day);
	int dim = clock_days_in_month(out->year, out->month);
	if (out->day > dim) out->day = dim;
	out->hour = hour24(out->h24);
	out->minute = (int)lv_roller_get_selected(dt.minute);
	const ui_actions_t *a = ui_actions();
	ui_clock_t now;
	/* Wheels left alone: the clock as it is now, not as it was shown; but a clock the wheels cannot show (an RTC
	 * that lost its time reads 1970 or 2000, shown as 2025) gets what is shown, so the date seen is the one set. */
	bool live = !dt.wheels_touched && a && a->get_clock;
	if (live) {
		a->get_clock(&now);
		live = now.year >= YEAR_MIN && now.year <= YEAR_MAX;
	}
	if (live) {
		out->year = now.year;
		out->month = now.month;
		out->day = now.day;
		out->hour = now.hour;
		out->minute = now.minute;
	}
	int o;
	if (zone_now(&o)) { /* the saved fallback offset matches the zone, as it is now */
		out->offset_min = o;
		memcpy(out->zone, dt.zone_name, sizeof out->zone);
	} else {
		out->offset_min = dt.offset_min;
	}
}

void datetime_open_zones(void) {
	if (!dt.col) return;
	nav_go(SCR_ZONES, 0);
	away = true; /* after the go: the column's page is hidden by it */
}

void datetime_set_zone(const char *zone) {
	if (!dt.col) return;
	snprintf(dt.zone_name, sizeof dt.zone_name, "%s", zone ? zone : "");
	dt.touched = true;
	zone_refresh();
	if (changed_fn) lv_async_call(changed_async, NULL);
}

bool datetime_returning(void) {
	return away && dt.col;
}

/* A page that holds the column or the zone page was hidden: unless the next one is among them, the
 * zone page is not coming back. */
void datetime_hidden(void) {
	screen_id_t now = nav_current_id();
	if (now != SCR_ZONES && now != SCR_ZONE_CITIES && now != SCR_DATETIME_SET && now != SCR_DATETIME && now != SCR_SETUP &&
	    now != SCR_WIFI && now != SCR_WIFI_JOIN)
		away = false;
}

/* ---- a time of day alone (Night mode's From and To) ---- */

/* The row's children: the hour roller, the minute roller, then AM/PM when it is a 12-hour row. */
lv_obj_t *datetime_time_row(lv_obj_t *parent, int minutes, bool h24) {
	char opts[160];
	int hour = clampi(minutes / 60, 0, 23);
	lv_obj_t *r = row(parent, ROLE_POP_PRESSED); /* on the sheet */
	lv_obj_t *h = roller(r, "0");
	numbers(opts, sizeof opts, h24 ? 0 : 1, h24 ? 23 : 12, h24);
	lv_roller_set_options(h, opts, LV_ROLLER_MODE_NORMAL);
	lv_roller_set_selected(h, (uint32_t)(h24 ? hour : (hour + 11) % 12), LV_ANIM_OFF);
	numbers(opts, sizeof opts, 0, 59, true);
	lv_obj_t *m = roller(r, opts);
	lv_roller_set_selected(m, (uint32_t)clampi(minutes % 60, 0, 59), LV_ANIM_OFF);
	lv_obj_t *ap = NULL;
	if (!h24) {
		ampm_options(opts, sizeof opts);
		ap = roller(r, opts);
		lv_roller_set_selected(ap, hour >= 12, LV_ANIM_OFF);
	}
	/* Not the Date & time column's: its "pressed since shown" mark is not this row's to set. */
	lv_obj_remove_event_cb(h, on_wheel);
	lv_obj_remove_event_cb(m, on_wheel);
	lv_obj_remove_event_cb(h, on_wheel_changed);
	lv_obj_remove_event_cb(m, on_wheel_changed);
	if (ap) {
		lv_obj_remove_event_cb(ap, on_wheel);
		lv_obj_remove_event_cb(ap, on_wheel_changed);
	}
	row_done(r, ROLE_POP);
	return r;
}

int datetime_time_get(lv_obj_t *r, bool h24) {
	int h = (int)lv_roller_get_selected(lv_obj_get_child(r, ROW_FIRST));
	int m = (int)lv_roller_get_selected(lv_obj_get_child(r, ROW_FIRST + 1));
	if (!h24) h = (h + 1) % 12 + (lv_roller_get_selected(lv_obj_get_child(r, ROW_FIRST + 2)) ? 12 : 0);
	return h * 60 + m;
}
