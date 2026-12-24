#include "src/ui/scr_setup.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "src/app/lsrules.h"
#include "src/core/lang.h"
#include "src/core/utf8.h"
#include "src/library/library.h"
#include "src/library/text.h"
#include "src/ui/datetime.h"
#include "src/ui/focus.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/kit.h"
#include "src/ui/locklogic.h"
#include "src/ui/nav.h"
#include "src/ui/nighttint.h"
#include "src/ui/palette.h"
#include "src/ui/pickers.h"
#include "src/ui/scr_dac.h"
#include "src/ui/scr_datetime.h"
#include "src/ui/scr_filepick.h"
#include "src/ui/sheet.h"
#include "src/ui/style.h"
#include "src/ui/theme.h"
#include "src/ui/ui.h"

/* Every step is the same page: the heading, one line under it, and its content from BODY_Y; the bar over it and the
 * buttons under it stay while the pages slide. */
#define ROOT_H 800
#define CARD_W 448
#define TOP_BAR_Y 6
#define BTN_Y (ROOT_H - KIT_MARGIN - KIT_BUTTON_H) /* 712 */
#define BTN2_Y (BTN_Y - 12 - KIT_BUTTON_H)         /* the Wi-Fi step's second button, over it */
#define CONTENT_Y (TOP_BAR_Y + KIT_TOPBAR_H + 6)   /* 84 */
#define CONTENT_H (BTN_Y - CONTENT_Y - 16)         /* 612 */
#define HEAD_SUB_Y 54                              /* the heading's second line */
#define BODY_Y 116                                 /* the content, clear of two lines there (a translation's) */
#define CARD_GAP 16
#define PICKER_H 286 /* pickers.c's */
#define SWATCH_COUNT 7
#define SWATCH_ROW_H 84
#define SWATCH_D 40
#define ICON_CHIP_SIZE 44
#define ICON_CHIP_X 16
#define ICON_CHIP_R 11
#define ICON_TEXT_X (ICON_CHIP_X + ICON_CHIP_SIZE + 16) /* 76 */
#define FOLDER_ROW_H 94
#define VALUE_GAP 10
#define DOT_H 8
#define DOT_ACTIVE_W 28
#define DOT_IDLE_W 8
#define DOT_GAP 8
#define DISC_D 148          /* the Wi-Fi step's */
#define GREET_BOTTOM 410    /* the welcome's greeting ends here, the line under it starts at GREET_SUB_Y */
#define GREET_SUB_Y 426
#define GREET_WORDS 8
#define SLIDE_MS 200        /* a page slide's (nav.c) */
#define CLOCK_MS 1000
#define WIFI_BACK_MS 1000   /* the Wi-Fi page shows the network connected for this long, then goes back to Setup */

typedef enum { STEP_WELCOME, STEP_LOOK, STEP_WIFI, STEP_CLOCK, STEP_FOLDERS, STEP_NOWPLAYING, STEP_COUNT } step_t;
#define DOTS (STEP_COUNT - 1) /* the welcome has none */

static const accent_t swatch_hues[SWATCH_COUNT] = {215, 261, 333, 4, 33, 139, 174};

static struct {
	nav_screen_t scr;
	lv_obj_t *header; /* hidden nav header: gives subpages "Setup" as their back label */
	lv_obj_t *back_btn;
	lv_obj_t *dots[DOTS];
	lv_obj_t *pages[STEP_COUNT];
	lv_obj_t *next_btn;
	lv_obj_t *skip_btn, *wifi_btn; /* the Wi-Fi step's, in next_btn's place while there is no connection */
	focus_t focus;                 /* the welcome's */
	lv_obj_t *greet[GREET_WORDS + 1]; /* its words, then the line under them */
	int n_greet;
	/* Appearance */
	picker_appearance_t app_picker;
	lv_obj_t *swatch_disc[SWATCH_COUNT];
	lv_obj_t *swatch_check[SWATCH_COUNT];
	/* Wi-Fi */
	lv_obj_t *wifi_disc, *wifi_icon, *wifi_name, *wifi_line;
	bool wifi_wait;       /* the Wi-Fi page was opened to join a network */
	lv_timer_t *wifi_back; /* ... and one is joined: back to Setup in a moment */
	/* Date & time */
	lv_obj_t *clock_sub, *clock_hm, *clock_ampm, *clock_date;
	lv_obj_t *dt_col;
	/* The library's folders */
	lv_obj_t *music_value, *books_value;
	/* Now Playing */
	picker_np_open_t np_picker;
	lv_obj_t *np_hint;
	lv_timer_t *tick; /* the welcome's frames, or the clock */
	step_t from;      /* a slide's page leaving; step is the one arriving */
	bool sliding;
	step_t step;
	bool running;
	bool screen_off;
} s;

/* The dots with step a's long, on its way (q of 256) to step b's. */
static void place_dots(step_t a, step_t b, int32_t q) {
	const int32_t total_w = DOT_ACTIVE_W + (DOTS - 1) * (DOT_IDLE_W + DOT_GAP), grow = DOT_ACTIVE_W - DOT_IDLE_W;
	int32_t x = (480 - total_w) / 2, y = TOP_BAR_Y + (KIT_TOPBAR_H - DOT_H) / 2;
	int32_t moved = grow * q / 256;
	for (int i = 0; i < DOTS; i++) {
		int32_t w = DOT_IDLE_W;
		if (i + 1 == (int)a) w += grow - moved;
		if (i + 1 == (int)b) w += moved;
		lv_obj_set_pos(s.dots[i], x, y);
		lv_obj_set_size(s.dots[i], w, DOT_H);
		x += w + DOT_GAP;
	}
}

static void refresh_swatches(void) {
	accent_t cur = style_accent();
	appearance_t app = style_appearance();
	for (int i = 0; i < SWATCH_COUNT; i++) {
		if (!s.swatch_disc[i]) continue;
		const palette_t *p = palette_get(app, swatch_hues[i]);
		lv_obj_set_style_bg_color(s.swatch_disc[i], nighttint_color(p->accent_fill), 0);
		lv_obj_set_style_text_color(s.swatch_check[i], nighttint_color(p->on_accent), 0);
		lv_obj_set_flag(s.swatch_check[i], LV_OBJ_FLAG_HIDDEN, cur != swatch_hues[i]);
	}
}

static void on_style_changed(void) {
	picker_appearance_sync(&s.app_picker);
	refresh_swatches();
}

static const char *np_hint_text(void) {
	return nav_np_swipe() ? tr("Swipe left from any page.") : tr("Tap or swipe up from the mini player.");
}

static void refresh_np_hint(void) {
	if (s.np_hint) lv_label_set_text(s.np_hint, np_hint_text());
}

static void on_np_changed(void *ud) {
	(void)ud;
	refresh_np_hint();
}

static void refresh_folders(void) {
	char rel[LIB_DIR_MAX], shown[3 * LIB_DIR_MAX + 16];
	if (s.music_value) {
		lib_music_dir(rel, sizeof rel);
		if (!ui_library()) snprintf(shown, sizeof shown, "%s", tr("No SD card inserted"));
		else if (!rel[0]) snprintf(shown, sizeof shown, "%s", tr("Entire SD card"));
		else ls_folder_label(rel, shown, sizeof shown);
		lv_label_set_text(s.music_value, shown);
	}
	if (s.books_value) {
		lib_books_dir(rel, sizeof rel);
		if (!ui_library()) snprintf(shown, sizeof shown, "%s", tr("No SD card inserted"));
		else if (!rel[0]) snprintf(shown, sizeof shown, "%s", tr("By tag & .m4b only"));
		else ls_folder_label(rel, shown, sizeof shown);
		lv_label_set_text(s.books_value, shown);
	}
}

/* ---- Wi-Fi ------------------------------------------------------------------ */

static bool wifi_read(ui_wifi_state_t *st) {
	const ui_actions_t *a = ui_actions();
	memset(st, 0, sizeof *st);
	if (a && a->wifi_state) a->wifi_state(st);
	return st->on && st->conn == UI_WIFI_CONN_CONNECTED;
}

/* The buttons under the step on show: one to go on, or, on the Wi-Fi step with no network, one to choose it and one
 * to leave it for later. */
static void refresh_buttons(void) {
	ui_wifi_state_t st;
	bool ask = s.step == STEP_WIFI && !wifi_read(&st);
	lv_obj_set_flag(s.next_btn, LV_OBJ_FLAG_HIDDEN, ask);
	lv_obj_set_flag(s.skip_btn, LV_OBJ_FLAG_HIDDEN, !ask);
	lv_obj_set_flag(s.wifi_btn, LV_OBJ_FLAG_HIDDEN, !ask);
	kit_label_set(kit_button_label(s.next_btn), s.step == STEP_WELCOME ? tr("Get started")
		: s.step == STEP_COUNT - 1 ? tr("Finish") : tr("Continue"));
}

static void refresh_wifi(void) {
	ui_wifi_state_t st;
	bool connected = wifi_read(&st), joining = !connected && st.on && st.conn != UI_WIFI_CONN_IDLE;
	char shown[UI_SSID_SHOWN_MAX];
	utf8_sanitize(st.ssid, strlen(st.ssid), shown, sizeof shown);
	style_bg(s.wifi_disc, connected ? ROLE_CTL_FILL : ROLE_ICON_CHIP);
	style_text(s.wifi_icon, NULL, connected ? ROLE_ON_CTL : ROLE_ICON);
	kit_label_set(s.wifi_name, connected || joining ? shown : "");
	kit_label_set(s.wifi_line, connected ? tr("Connected") : joining ? tr("Connecting\xe2\x80\xa6") : "");
	refresh_buttons();
}

static void stop_wifi_back(void) {
	if (s.wifi_back) lv_timer_delete(s.wifi_back);
	s.wifi_back = NULL;
}

/* A network was joined: the person's errand on the Wi-Fi page is done. Not from under a sheet, nor over a page that
 * has not gone back to it yet (the password's). */
static void on_wifi_back(lv_timer_t *t) {
	(void)t;
	ui_wifi_state_t st;
	if (!s.running || !s.wifi_wait || !wifi_read(&st)) {
		stop_wifi_back();
		return;
	}
	if (nav_current_id() != SCR_WIFI || nav_is_moving() || sheet_is_open()) return;
	stop_wifi_back();
	s.wifi_wait = false;
	nav_back();
}

static void on_choose_wifi(lv_event_t *e) {
	(void)e;
	const ui_actions_t *a = ui_actions();
	ui_wifi_state_t st;
	wifi_read(&st);
	if (!st.on && a && a->wifi_set_on) a->wifi_set_on(true);
	s.wifi_wait = true;
	nav_go(SCR_WIFI, 0);
}

/* ---- Date & time ------------------------------------------------------------- */

bool setup_clock_synced(void) {
	const ui_actions_t *a = ui_actions();
	return a && a->clock_synced && a->clock_synced() && (!a->clock_auto || a->clock_auto());
}

static void refresh_clock(void) {
	if (!s.dt_col) return;
	ui_clock_t c;
	datetime_get(&c);
	char hm[16], ampm[16], date[96];
	lock_time_text(c.hour, c.minute, c.h24, hm, sizeof hm, ampm, sizeof ampm);
	kit_label_set(s.clock_hm, hm);
	kit_label_set(s.clock_ampm, ampm);
	lv_obj_set_flag(s.clock_ampm, LV_OBJ_FLAG_HIDDEN, !ampm[0]);
	struct tm tm = {.tm_year = c.year - 1900, .tm_mon = c.month - 1, .tm_mday = c.day, .tm_hour = 12};
	mktime(&tm); /* the weekday */
	/* TR: weekday, day of month, month, year: "Friday, 23 October 2026". */
	snprintf(date, sizeof date, tr("%1$s, %2$d %3$s %4$d"), lang_weekday(tm.tm_wday, false), c.day,
			 lang_month_in_date(c.month - 1, false), c.year);
	kit_label_set(s.clock_date, date);

	bool synced = setup_clock_synced();
	datetime_show_manual(!synced);
	kit_label_set(s.clock_sub, synced ? tr("The time is set over Wi-Fi.") : tr("Check the time and your time zone."));
}

/* A change of the controls: saved, then shown. */
static void on_clock_controls(void) {
	datetime_page_save();
	refresh_clock();
}

static void on_dt_deleted(lv_event_t *e) {
	(void)e;
	s.dt_col = NULL;
}

/* The controls as the clock is now, unless the person is back from a page they opened. */
static void build_clock_step(void) {
	if (!s.dt_col || !datetime_returning()) {
		const ui_actions_t *a = ui_actions();
		ui_clock_t c = {.year = 2026, .month = 1, .day = 1, .hour = 12, .minute = 0, .h24 = true, .show = true};
		if (a && a->get_clock) a->get_clock(&c);
		s.dt_col = datetime_create(s.pages[STEP_CLOCK], &c, datetime_set_page_root(), true);
		lv_obj_add_event_cb(s.dt_col, on_dt_deleted, LV_EVENT_DELETE, NULL);
		datetime_set_page_adopt();
		datetime_on_change(on_clock_controls);
		lv_obj_set_pos(s.dt_col, 0, BODY_Y + 176);
		lv_obj_set_height(s.dt_col, LV_SIZE_CONTENT);
		lv_obj_remove_flag(s.dt_col, LV_OBJ_FLAG_SCROLLABLE);
	}
	refresh_clock();
}

/* ---- the steps --------------------------------------------------------------- */

/* The welcome's frame: the light, and the greeting rising into place a word at a time, then the line under it. */
static void draw_welcome(void) {
	enum { START = 200, STAGGER = 170, RISE_MS = 640, RISE = 22 };
	focus_draw(&s.focus);
	for (int i = 0; i < s.n_greet; i++) {
		uint32_t start = START + i * STAGGER;
		uint32_t age = s.focus.elapsed > start ? s.focus.elapsed - start : 0;
		int32_t left = age >= RISE_MS ? 0 : 256 - (int32_t)age * 256 / RISE_MS;
		left = left * left / 256 * left / 256; /* fast, then settling */
		int32_t full = i == s.n_greet - 1 ? FOCUS_SOFT_OPA : LV_OPA_COVER;
		lv_opa_t opa = (lv_opa_t)(full * (256 - left) / 256);
		if (lv_obj_get_style_text_opa(s.greet[i], 0) == opa) continue;
		lv_obj_set_style_text_opa(s.greet[i], opa, 0);
		lv_obj_set_style_translate_y(s.greet[i], RISE * left / 256, 0);
	}
}

static void on_tick(lv_timer_t *t) {
	(void)t;
	if (s.step == STEP_CLOCK) {
		refresh_clock();
		return;
	}
	draw_welcome();
}

/* What moves on a step: only while it is on show, still, and the screen is on. */
static void rest(void) {
	if (s.tick) lv_timer_delete(s.tick);
	s.tick = NULL;
	picker_np_open_stop(&s.np_picker);
}

static void liven(void) {
	rest();
	if (s.screen_off || s.sliding) return;
	if (s.step == STEP_WELCOME || s.step == STEP_CLOCK) {
		if (s.step == STEP_WELCOME) focus_resume(&s.focus);
		s.tick = lv_timer_create(on_tick, s.step == STEP_CLOCK ? CLOCK_MS : FOCUS_FRAME_MS, NULL);
		on_tick(NULL);
	} else if (s.step == STEP_NOWPLAYING) {
		picker_np_open_start(&s.np_picker);
	}
}

static void slide_step(void *var, int32_t v) {
	(void)var;
	int32_t dir = s.step > s.from ? 1 : -1;
	lv_obj_set_x(s.pages[s.from], -dir * v);
	lv_obj_set_x(s.pages[s.step], dir * (480 - v));
	place_dots(s.from, s.step, v * 256 / 480);
}

/* The step is in its place, the others gone. */
static void slide_end(void) {
	lv_anim_delete(&s, slide_step);
	s.sliding = false;
	for (int i = 0; i < STEP_COUNT; i++) {
		lv_obj_set_flag(s.pages[i], LV_OBJ_FLAG_HIDDEN, i != (int)s.step);
		lv_obj_set_x(s.pages[i], 0);
	}
	place_dots(s.step, s.step, 0);
	if (s.step != STEP_WELCOME) focus_free(&s.focus);
	liven();
}

static void slide_done(lv_anim_t *a) {
	(void)a;
	slide_end();
}

/* The step's page as things are now, its buttons and the bar. */
static void bind_step(void) {
	bool welcome = s.step == STEP_WELCOME;
	lv_obj_set_flag(s.back_btn, LV_OBJ_FLAG_HIDDEN, welcome);
	for (int i = 0; i < DOTS; i++) {
		lv_obj_set_flag(s.dots[i], LV_OBJ_FLAG_HIDDEN, welcome);
		style_bg(s.dots[i], i + 1 == (int)s.step ? ROLE_CTL_FILL : ROLE_TEXT_FAINT);
	}
	if (s.step == STEP_WIFI) refresh_wifi();
	else refresh_buttons();
	if (s.step == STEP_CLOCK) build_clock_step();
	if (s.step == STEP_FOLDERS) refresh_folders();
	if (s.step == STEP_NOWPLAYING) {
		picker_np_open_sync(&s.np_picker);
		refresh_np_hint();
	}
}

static void go_step(step_t to) {
	if (s.sliding) slide_end();
	if (to == s.step) return;
	s.from = s.step;
	s.step = to;
	rest();
	bind_step();
	if (!nav_page_slide() || s.screen_off) {
		slide_end();
		return;
	}
	if (to == STEP_WELCOME) draw_welcome(); /* there as the page comes in */
	s.sliding = true;
	lv_obj_remove_flag(s.pages[to], LV_OBJ_FLAG_HIDDEN);
	lv_anim_t a;
	lv_anim_init(&a);
	lv_anim_set_var(&a, &s);
	lv_anim_set_exec_cb(&a, slide_step);
	lv_anim_set_values(&a, 0, 480);
	lv_anim_set_duration(&a, SLIDE_MS);
	lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
	lv_anim_set_completed_cb(&a, slide_done);
	lv_anim_start(&a);
	slide_step(&s, 0);
}

static void finish_setup(void) {
	const ui_actions_t *a = ui_actions();
	if (a && a->setup_done) a->setup_done();
	rest();
	s.running = false;
	if (nav_registered(SCR_LOADING)) {
		nav_jump_next();
		nav_go(SCR_LOADING, 0);
	} else {
		nav_set_home_stop(SCR_COUNT);
		nav_home();
		dac_bar_sync();
		if (a && a->setup_loading) a->setup_loading(false);
	}
}

static void on_next(lv_event_t *e) {
	(void)e;
	/* A clock that lost its time gets the one shown, which the person has let stand. Refused: they stay on it. */
	if (s.step == STEP_CLOCK && s.dt_col && !datetime_page_save()) return;
	if (s.step + 1 < STEP_COUNT) go_step(s.step + 1);
	else finish_setup();
}

static void on_back_click(lv_event_t *e) {
	(void)e;
	if (s.step > STEP_WELCOME) go_step(s.step - 1);
}

static void on_swatch_click(lv_event_t *e) {
	int idx = (int)(intptr_t)lv_event_get_user_data(e);
	if (idx >= 0 && idx < SWATCH_COUNT) ui_set_accent(swatch_hues[idx]);
}

static void on_music_picked(const char *abs_or_null) {
	if (!abs_or_null || !ui_library()) return;
	char rel[LIB_DIR_MAX];
	if (!ls_folder_rel(library_root(ui_library()), abs_or_null, rel, sizeof rel)) return;
	const ui_actions_t *a = ui_actions();
	if (a && a->set_music_dir) a->set_music_dir(rel, false);
	refresh_folders();
}

static void on_books_picked(const char *abs_or_null) {
	if (!abs_or_null || !ui_library()) return;
	char rel[LIB_DIR_MAX];
	if (!ls_folder_rel(library_root(ui_library()), abs_or_null, rel, sizeof rel)) return;
	const ui_actions_t *a = ui_actions();
	if (a && a->set_books_dir) a->set_books_dir(rel, false);
	refresh_folders();
}

static void open_dir_picker(bool books) {
	if (!ui_library()) {
		ui_toast(tr("No SD card inserted"));
		return;
	}
	char rel[LIB_DIR_MAX], start[1024];
	if (books) lib_books_dir(rel, sizeof rel);
	else lib_music_dir(rel, sizeof rel);
	const char *root = library_root(ui_library());
	if (!ls_folder_abs(root, rel, start, sizeof start)) snprintf(start, sizeof start, "%s", root);
	filepick_open_folder_ex(start, books ? tr("Audiobooks folder") : tr("Music folder"), tr("Use this folder"),
		books ? on_books_picked : on_music_picked);
}

static void on_music_row(lv_event_t *e) {
	(void)e;
	open_dir_picker(false);
}

static void on_books_row(lv_event_t *e) {
	(void)e;
	open_dir_picker(true);
}

/* ---- builders --------------------------------------------------------------- */

static lv_obj_t *make_step_box(lv_obj_t *root) {
	lv_obj_t *box = lv_obj_create(root);
	lv_obj_remove_style_all(box);
	lv_obj_set_pos(box, 0, CONTENT_Y);
	lv_obj_set_size(box, 480, CONTENT_H);
	lv_obj_remove_flag(box, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(box, LV_OBJ_FLAG_HIDDEN);
	return box;
}

static lv_obj_t *make_heading(lv_obj_t *parent, const char *title, const char *sub) {
	lv_obj_t *t = kit_label(parent, type_display, ROLE_TEXT, 480 - 2 * KIT_MARGIN);
	lv_obj_set_pos(t, KIT_MARGIN, 0);
	lv_label_set_text(t, title);
	lv_obj_t *l = lv_label_create(parent);
	style_text(l, type_secondary, ROLE_TEXT_DIM);
	lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
	lv_obj_set_width(l, 480 - 2 * KIT_MARGIN);
	lv_obj_set_pos(l, KIT_MARGIN, HEAD_SUB_Y);
	lv_label_set_text(l, sub);
	return l;
}

/* One centred line of text at y. */
static lv_obj_t *make_line(lv_obj_t *parent, const lv_font_t *font, role_t role, int32_t y) {
	lv_obj_t *l = kit_label(parent, font, role, 480 - 2 * KIT_MARGIN);
	lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_set_pos(l, KIT_MARGIN, y);
	return l;
}

static lv_obj_t *make_folder_row(lv_obj_t *card, const char *glyph, const char *name, bool last, lv_event_cb_t cb, lv_obj_t **val_out) {
	lv_obj_t *r = kit_setting_row(card, name, last);
	lv_obj_set_height(r, FOLDER_ROW_H);
	lv_obj_t *lbl = lv_obj_get_child(r, 0);
	lv_obj_t *line = lv_obj_get_child_count(r) > 1 ? lv_obj_get_child(r, 1) : NULL;

	lv_obj_t *chip = lv_obj_create(r);
	lv_obj_remove_style_all(chip);
	lv_obj_set_size(chip, ICON_CHIP_SIZE, ICON_CHIP_SIZE);
	lv_obj_set_pos(chip, ICON_CHIP_X, (FOLDER_ROW_H - ICON_CHIP_SIZE) / 2);
	lv_obj_set_style_radius(chip, ICON_CHIP_R, 0);
	style_bg(chip, ROLE_ICON_CHIP);
	lv_obj_remove_flag(chip, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	lv_obj_center(kit_icon(chip, &icons_r28, glyph, ROLE_ICON));

	lv_obj_t *caret = kit_icon(r, &icons_r24, ICON_CARET_RIGHT, ROLE_TEXT_DIM);
	lv_obj_align(caret, LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
	int32_t text_w = CARD_W - ICON_TEXT_X - KIT_MARGIN - 24 - VALUE_GAP;

	int32_t name_h = lv_font_get_line_height(type_body);
	int32_t sub_h = lv_font_get_line_height(type_secondary);
	int32_t top = (FOLDER_ROW_H - name_h - sub_h - 4) / 2;
	lv_obj_set_pos(lbl, ICON_TEXT_X, top);
	lv_obj_set_width(lbl, text_w);
	lv_obj_set_align(lbl, LV_ALIGN_TOP_LEFT);

	lv_obj_t *val = kit_label(r, type_secondary, ROLE_TEXT_DIM, text_w);
	lv_obj_set_pos(val, ICON_TEXT_X, top + name_h + 4);
	if (line) {
		lv_obj_set_x(line, ICON_TEXT_X);
		lv_obj_set_width(line, CARD_W - ICON_TEXT_X);
		lv_obj_set_y(line, FOLDER_ROW_H - 1);
	}
	lv_obj_add_event_cb(r, cb, LV_EVENT_CLICKED, NULL);
	*val_out = val;
	return r;
}

/* The greeting's font has U+0020-007E and 00C0-00FF (0xC3 and one more byte in UTF-8): a text with any other letter is
 * in the headings'. */
static bool greet_font_has(const char *text) {
	for (const unsigned char *c = (const unsigned char *)text; *c; c++) {
		if (*c < 0x80) continue;
		if (*c != 0xC3 || !c[1]) return false;
		c++;
	}
	return true;
}

static void build_step_welcome(lv_obj_t *box) {
	/* The light is behind everything, the bar's space at the top too. */
	lv_obj_set_y(box, 0);
	lv_obj_set_height(box, ROOT_H);
	focus_create(&s.focus, box, ROLE_BG_GROUPED, true);

	/* TR: the welcome, in large letters on two short lines: a new line (\n) between them. */
	const char *text = tr("Welcome\nto koto");
	bool own = greet_font_has(text);
	lv_obj_t *row = lv_obj_create(box);
	lv_obj_remove_style_all(row);
	lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	/* Its own height, not its words': they move as they come in. */
	lv_obj_set_size(row, 480 - KIT_MARGIN, GREET_BOTTOM - TOP_BAR_Y);
	lv_obj_set_pos(row, KIT_MARGIN / 2, TOP_BAR_Y);
	lv_obj_add_flag(row, LV_OBJ_FLAG_OVERFLOW_VISIBLE);
	lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW_WRAP);
	lv_obj_set_flex_align(row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
	lv_obj_set_style_pad_column(row, own ? 16 : 10, 0);
	if (own) lv_obj_set_style_pad_row(row, -15, 0); /* the font's lines leave room for accents over capitals */
	for (const char *w = text; *w && s.n_greet < GREET_WORDS;) {
		bool more = s.n_greet < GREET_WORDS - 1; /* the last label takes what is left */
		size_t n = more ? strcspn(w, " \n") : strlen(w);
		lv_obj_t *l = lv_label_create(row);
		style_text(l, own ? &greet_semibold_74 : type_display, ROLE_TEXT);
		if (own) lv_obj_set_style_text_letter_space(l, -3, 0);
		lv_label_set_text_fmt(l, "%.*s", (int)n, w);
		if (w > text && w[-1] == '\n') lv_obj_add_flag(l, LV_OBJ_FLAG_FLEX_IN_NEW_TRACK);
		s.greet[s.n_greet++] = l;
		w += n;
		if (*w) w++;
	}

	lv_obj_t *l = lv_label_create(box);
	style_text(l, type_label, ROLE_TEXT);
	lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
	lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_set_width(l, 400);
	lv_obj_set_pos(l, 40, GREET_SUB_Y);
	lv_label_set_text(l, tr("Let's set up your player."));
	s.greet[s.n_greet++] = l;
}

static void build_step_look(lv_obj_t *box) {
	make_heading(box, tr("Appearance"), tr("Choose how your player looks."));

	lv_obj_t *c1 = kit_card_group(box);
	lv_obj_set_pos(c1, 16, BODY_Y);
	picker_appearance_create(&s.app_picker, c1, false);

	lv_obj_t *c2 = kit_card_group(box);
	lv_obj_set_pos(c2, 16, BODY_Y + PICKER_H + CARD_GAP);

	lv_obj_t *sw_row = lv_obj_create(c2);
	lv_obj_remove_style_all(sw_row);
	lv_obj_set_size(sw_row, CARD_W, SWATCH_ROW_H);
	lv_obj_remove_flag(sw_row, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	int32_t cell_w = 56;
	int32_t start_x = (CARD_W - SWATCH_COUNT * cell_w) / 2;
	for (int i = 0; i < SWATCH_COUNT; i++) {
		lv_obj_t *hit = lv_obj_create(sw_row);
		lv_obj_remove_style_all(hit);
		lv_obj_set_pos(hit, start_x + i * cell_w, 0);
		lv_obj_set_size(hit, cell_w, SWATCH_ROW_H);
		lv_obj_remove_flag(hit, LV_OBJ_FLAG_SCROLLABLE);
		lv_obj_add_flag(hit, LV_OBJ_FLAG_CLICKABLE);
		kit_press_dip(hit);
		lv_obj_add_event_cb(hit, on_swatch_click, LV_EVENT_CLICKED, (void *)(intptr_t)i);

		lv_obj_t *disc = lv_obj_create(hit);
		lv_obj_remove_style_all(disc);
		lv_obj_set_size(disc, SWATCH_D, SWATCH_D);
		lv_obj_center(disc);
		lv_obj_set_style_radius(disc, LV_RADIUS_CIRCLE, 0);
		lv_obj_set_style_bg_opa(disc, LV_OPA_COVER, 0);
		lv_obj_remove_flag(disc, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

		lv_obj_t *chk = lv_label_create(disc);
		lv_obj_set_style_text_font(chk, &icons_r24, 0);
		lv_label_set_text(chk, ICON_CHECK);
		lv_obj_center(chk);
		lv_obj_add_flag(chk, LV_OBJ_FLAG_HIDDEN);

		s.swatch_disc[i] = disc;
		s.swatch_check[i] = chk;
	}
}

static void build_step_wifi(lv_obj_t *box) {
	make_heading(box, tr("Wi-Fi"), tr("For streaming, podcasts and updates."));
	s.wifi_disc = lv_obj_create(box);
	lv_obj_remove_style_all(s.wifi_disc);
	lv_obj_set_size(s.wifi_disc, DISC_D, DISC_D);
	lv_obj_set_pos(s.wifi_disc, (480 - DISC_D) / 2, 190);
	lv_obj_set_style_radius(s.wifi_disc, LV_RADIUS_CIRCLE, 0);
	lv_obj_remove_flag(s.wifi_disc, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	s.wifi_icon = kit_icon(s.wifi_disc, &icons_r64, ICON_WIFI_HIGH, ROLE_ICON);
	lv_obj_center(s.wifi_icon);
	s.wifi_name = make_line(box, type_headline, ROLE_TEXT, 190 + DISC_D + 28);
	s.wifi_line = make_line(box, type_secondary, ROLE_TEXT_DIM, 190 + DISC_D + 28 + 38);
}

static void build_step_clock(lv_obj_t *box) {
	s.clock_sub = make_heading(box, tr("Date & time"), "");
	/* The digits and AM or PM stand on one line, centred together. */
	lv_obj_t *row = lv_obj_create(box);
	lv_obj_remove_style_all(row);
	lv_obj_set_pos(row, 0, BODY_Y + 10);
	lv_obj_set_size(row, 480, lv_font_get_line_height(&count_regular_88));
	lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
	lv_obj_set_style_pad_column(row, 10, 0);
	s.clock_hm = lv_label_create(row);
	style_text(s.clock_hm, &count_regular_88, ROLE_TEXT);
	lv_label_set_text(s.clock_hm, "");
	s.clock_ampm = lv_label_create(row);
	style_text(s.clock_ampm, type_headline, ROLE_TEXT_DIM);
	lv_obj_set_style_translate_y(s.clock_ampm, type_headline->base_line - count_regular_88.base_line, 0);
	lv_label_set_text(s.clock_ampm, "");
	s.clock_date = make_line(box, type_label, ROLE_TEXT_DIM, BODY_Y + 10 + 67 + 22);
}

static void build_step_folders(lv_obj_t *box) {
	make_heading(box, tr("Your library"), tr("Where your music and audiobooks are."));

	lv_obj_t *card = kit_card_group(box);
	lv_obj_set_pos(card, 16, BODY_Y);
	make_folder_row(card, ICON_MUSIC_NOTES, tr("Music folder"), false, on_music_row, &s.music_value);
	make_folder_row(card, ICON_BOOKS, tr("Audiobooks folder"), true, on_books_row, &s.books_value);
	refresh_folders();
}

static void build_step_nowplaying(lv_obj_t *box) {
	make_heading(box, tr("Now Playing"), tr("Choose how to open it."));

	lv_obj_t *card = kit_card_group(box);
	lv_obj_set_pos(card, 16, BODY_Y);
	picker_np_open_create(&s.np_picker, card, false, on_np_changed, NULL);

	s.np_hint = lv_label_create(box);
	style_text(s.np_hint, type_secondary, ROLE_TEXT_DIM);
	lv_label_set_long_mode(s.np_hint, LV_LABEL_LONG_MODE_WRAP);
	lv_obj_set_style_text_align(s.np_hint, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_set_width(s.np_hint, 480 - 2 * KIT_MARGIN);
	lv_obj_set_pos(s.np_hint, KIT_MARGIN, BODY_Y + PICKER_H + 20);
}

/* ---- nav hooks -------------------------------------------------------------- */

static void setup_show(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	(void)scroll_y;
	bool returning = s.running;
	s.running = true;
	nav_drop_forward();
	nav_set_home_stop(SCR_SETUP);
	dac_bar_sync(); /* no mini player during Setup */
	stop_wifi_back();
	s.wifi_wait = false;
	if (!returning) s.step = STEP_WELCOME;
	picker_appearance_sync(&s.app_picker);
	refresh_swatches();
	bind_step();
	slide_end();
}

static void setup_hide(void) {
	if (s.sliding) slide_end();
	rest();
	focus_free(&s.focus);
	datetime_hidden();
}

static bool setup_up(void) {
	if (s.step > STEP_WELCOME) go_step(s.step - 1);
	return true; /* no way out of Setup except finishing */
}

static int32_t setup_scroll_y(void) {
	return 0;
}

bool setup_running(void) {
	return s.running;
}

void setup_wifi_changed(void) {
	if (!s.running) return;
	ui_wifi_state_t st;
	if (s.wifi_wait && !s.wifi_back && wifi_read(&st)) s.wifi_back = lv_timer_create(on_wifi_back, WIFI_BACK_MS, NULL);
	if (s.step == STEP_WIFI) refresh_wifi();
}

void setup_screen(bool on) {
	s.screen_off = !on;
	if (!on) {
		if (s.sliding) slide_end();
		rest();
	} else if (s.running && nav_current_id() == SCR_SETUP && !lv_obj_has_flag(s.scr.root, LV_OBJ_FLAG_HIDDEN)) {
		liven();
	}
}

void setup_create(void) {
	lv_obj_t *root = nav_make_root();
	lv_obj_set_pos(root, 0, 0);
	lv_obj_set_size(root, 480, ROOT_H);
	s.scr = (nav_screen_t){
		.root = root,
		.show = setup_show,
		.scroll_y = setup_scroll_y,
		.up = setup_up,
		.hide = setup_hide,
		.library_changed = refresh_folders, /* a card put in now */
		.grouped = true,
		.no_swipe_back = true,
		.fullscreen = true,
	};
	style_bg(root, ROLE_BG_GROUPED);

	/* Hidden nav_header gives pages pushed over Setup (Filepick, Wi-Fi, Zones, Set manually) "Setup" as their back label. */
	s.header = nav_header(root, tr("Setup"), false);
	lv_obj_add_flag(s.header, LV_OBJ_FLAG_HIDDEN);

	/* The bar: Back and the steps' dots, from the first choice on. */
	s.back_btn = lv_obj_create(root);
	lv_obj_remove_style_all(s.back_btn);
	lv_obj_set_pos(s.back_btn, 0, TOP_BAR_Y);
	lv_obj_set_size(s.back_btn, 140, KIT_TOPBAR_H);
	lv_obj_remove_flag(s.back_btn, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(s.back_btn, LV_OBJ_FLAG_CLICKABLE);
	kit_press_fade(s.back_btn);
	lv_obj_add_event_cb(s.back_btn, on_back_click, LV_EVENT_CLICKED, NULL);
	lv_obj_t *chev = kit_icon(s.back_btn, &icons_r28, ICON_CARET_LEFT, ROLE_HEADER);
	lv_obj_align(chev, LV_ALIGN_LEFT_MID, 14, 0);
	lv_obj_t *blbl = kit_label(s.back_btn, type_label, ROLE_HEADER, 92);
	lv_label_set_text(blbl, tr("Back"));
	lv_obj_align(blbl, LV_ALIGN_LEFT_MID, 44, 0);
	lv_obj_add_flag(s.back_btn, LV_OBJ_FLAG_HIDDEN);

	for (int i = 0; i < DOTS; i++) {
		s.dots[i] = lv_obj_create(root);
		lv_obj_remove_style_all(s.dots[i]);
		lv_obj_set_style_radius(s.dots[i], LV_RADIUS_CIRCLE, 0);
		lv_obj_remove_flag(s.dots[i], LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	}
	for (int i = 0; i < STEP_COUNT; i++) s.pages[i] = make_step_box(root);
	lv_obj_move_to_index(s.pages[STEP_WELCOME], 0); /* keep Back and dots above the departing backdrop */
	build_step_welcome(s.pages[STEP_WELCOME]);
	build_step_look(s.pages[STEP_LOOK]);
	build_step_wifi(s.pages[STEP_WIFI]);
	build_step_clock(s.pages[STEP_CLOCK]);
	build_step_folders(s.pages[STEP_FOLDERS]);
	build_step_nowplaying(s.pages[STEP_NOWPLAYING]);

	s.next_btn = kit_button(root, KIT_BUTTON_PRIMARY, NULL, tr("Continue"), KIT_MARGIN, BTN_Y, 480 - 2 * KIT_MARGIN, on_next, NULL);
	s.wifi_btn = kit_button(root, KIT_BUTTON_PRIMARY, NULL, tr("Choose network"), KIT_MARGIN, BTN2_Y, 480 - 2 * KIT_MARGIN, on_choose_wifi, NULL);
	s.skip_btn = kit_button(root, KIT_BUTTON_SECONDARY, NULL, tr("Not now"), KIT_MARGIN, BTN_Y, 480 - 2 * KIT_MARGIN, on_next, NULL);
	style_pressable(s.skip_btn, ROLE_CARD, ROLE_PRESSED); /* the plain button's colour is the light page's own */

	style_listen(on_style_changed);
	refresh_swatches();

	nav_register(SCR_SETUP, &s.scr);
}
