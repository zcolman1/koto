#include "src/ui/scr_setup.h"

#include <stdio.h>
#include <string.h>

#include "src/app/lsrules.h"
#include "src/core/lang.h"
#include "src/core/utf8.h"
#include "src/library/library.h"
#include "src/library/text.h"
#include "src/ui/datetime.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/kit.h"
#include "src/ui/nav.h"
#include "src/ui/nighttint.h"
#include "src/ui/palette.h"
#include "src/ui/pickers.h"
#include "src/ui/scr_dac.h"
#include "src/ui/scr_datetime.h"
#include "src/ui/scr_filepick.h"
#include "src/ui/style.h"
#include "src/ui/theme.h"
#include "src/ui/ui.h"

#define ROOT_H 800
#define CARD_W 448
#define TOP_BAR_Y 6
#define BTN_Y (ROOT_H - KIT_MARGIN - KIT_BUTTON_H) /* 712 */
#define CONTENT_Y (TOP_BAR_Y + KIT_TOPBAR_H + 6)   /* 84 */
#define CONTENT_H (BTN_Y - CONTENT_Y - 16)         /* 612 */
#define SWATCH_COUNT 7
#define SWATCH_ROW_H 76
#define SWATCH_D 38
#define ICON_CHIP_SIZE 44
#define ICON_CHIP_X 16
#define ICON_CHIP_R 11
#define ICON_TEXT_X (ICON_CHIP_X + ICON_CHIP_SIZE + 16) /* 76 */
#define VALUE_GAP 10
#define HEAD_SUB_Y 52 /* a step heading's second line */
#define DOT_H 8
#define DOT_ACTIVE_W 28
#define DOT_IDLE_W 8
#define DOT_GAP 8

typedef enum { STEP_LOOK, STEP_NOWPLAYING, STEP_FOLDERS, STEP_CLOCK, STEP_COUNT } step_t;

static const accent_t swatch_hues[SWATCH_COUNT] = {215, 261, 333, 4, 33, 139, 174};

static struct {
	nav_screen_t scr;
	lv_obj_t *header; /* hidden nav header: gives subpages "Setup" as their back label */
	lv_obj_t *back_btn;
	lv_obj_t *dots[STEP_COUNT];
	lv_obj_t *pages[STEP_COUNT];
	lv_obj_t *next_btn;
	/* Step 0: Look & accent */
	picker_appearance_t app_picker;
	lv_obj_t *swatch_disc[SWATCH_COUNT];
	lv_obj_t *swatch_check[SWATCH_COUNT];
	lv_obj_t *accent_value;
	/* Step 1: Now Playing */
	picker_np_open_t np_picker;
	lv_obj_t *np_hint;
	/* Step 2: Library folders */
	lv_obj_t *music_value, *books_value;
	/* Step 3: Date & time */
	lv_obj_t *dt_col, *wifi_value;
	step_t step;
	bool running;
	bool screen_off;
} s;

static void refresh_dots(void) {
	int32_t total_w = DOT_ACTIVE_W + (STEP_COUNT - 1) * DOT_IDLE_W + (STEP_COUNT - 1) * DOT_GAP;
	int32_t x = (480 - total_w) / 2;
	int32_t y = TOP_BAR_Y + (KIT_TOPBAR_H - DOT_H) / 2;
	for (int i = 0; i < STEP_COUNT; i++) {
		int32_t w = i == (int)s.step ? DOT_ACTIVE_W : DOT_IDLE_W;
		lv_obj_set_pos(s.dots[i], x, y);
		lv_obj_set_size(s.dots[i], w, DOT_H);
		style_bg(s.dots[i], i <= (int)s.step ? ROLE_CTL_FILL : ROLE_TEXT_FAINT);
		lv_obj_set_style_opa(s.dots[i], i < (int)s.step ? 120 : LV_OPA_COVER, 0);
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
	if (s.accent_value) lv_label_set_text(s.accent_value, tr(palette_accent_label(cur)));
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
		if (!rel[0]) snprintf(shown, sizeof shown, "%s", tr("Entire SD card"));
		else ls_folder_label(rel, shown, sizeof shown);
		lv_label_set_text(s.music_value, shown);
	}
	if (s.books_value) {
		lib_books_dir(rel, sizeof rel);
		if (!rel[0]) snprintf(shown, sizeof shown, "%s", tr("By tag & .m4b only"));
		else ls_folder_label(rel, shown, sizeof shown);
		lv_label_set_text(s.books_value, shown);
	}
}

static void wifi_refresh(void) {
	if (!s.wifi_value) return;
	const ui_actions_t *a = ui_actions();
	ui_wifi_state_t st = {0};
	if (a && a->wifi_state) a->wifi_state(&st);
	char shown[UI_SSID_SHOWN_MAX];
	utf8_sanitize(st.ssid, strlen(st.ssid), shown, sizeof shown);
	lv_label_set_text(s.wifi_value, !st.on ? trc("switch", "Off") : st.conn == UI_WIFI_CONN_CONNECTED ? shown : trc("switch", "On"));
}

static void on_clock_auto(lv_event_t *e) {
	const ui_actions_t *a = ui_actions();
	if (a && a->set_clock_auto) a->set_clock_auto(lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED));
}

static void on_dt_deleted(lv_event_t *e) {
	(void)e;
	s.dt_col = s.wifi_value = NULL;
}

static void build_clock_step(void) {
	if (s.dt_col) {
		wifi_refresh();
		return;
	}
	const ui_actions_t *a = ui_actions();
	ui_clock_t c = {.year = 2026, .month = 1, .day = 1, .hour = 12, .minute = 0, .h24 = true, .show = true};
	if (a && a->get_clock) a->get_clock(&c);
	datetime_on_change(NULL); /* saved on Get started */
	s.dt_col = datetime_create(s.pages[STEP_CLOCK], &c, datetime_set_page_root());
	lv_obj_add_event_cb(s.dt_col, on_dt_deleted, LV_EVENT_DELETE, NULL);
	datetime_set_page_adopt(false);
	lv_obj_t *sw = datetime_add_switch_first(tr("Set automatically"), !a || !a->clock_auto || a->clock_auto());
	lv_obj_add_event_cb(sw, on_clock_auto, LV_EVENT_VALUE_CHANGED, NULL);
	s.wifi_value = datetime_add_link(tr("Wi-Fi"), SCR_WIFI);
	wifi_refresh();

	lv_obj_t *title = kit_label(s.dt_col, type_display, ROLE_TEXT, 480 - 2 * KIT_MARGIN);
	lv_label_set_text(title, tr("Date & time"));
	lv_obj_t *line = kit_label(s.dt_col, type_secondary, ROLE_TEXT_DIM, 480 - 2 * KIT_MARGIN);
	lv_label_set_text(line, tr("Sync your clock or set it manually."));
	/* As make_heading places them, the cards under them. */
	lv_obj_set_style_margin_bottom(title, HEAD_SUB_Y - lv_font_get_line_height(type_display), 0);
	lv_obj_set_style_margin_bottom(line, 16, 0);
	lv_obj_move_to_index(title, 0);
	lv_obj_move_to_index(line, 1);

	/* The first card's rows, the network ones up front. */
	lv_obj_t *order[] = {datetime_row(DATETIME_ROW_ZONE), lv_obj_get_parent(s.wifi_value), lv_obj_get_parent(sw),
		datetime_row(DATETIME_ROW_MANUAL)};
	for (int i = 0; i < (int)(sizeof order / sizeof order[0]); i++)
		if (order[i]) lv_obj_move_to_index(order[i], i);

	lv_obj_set_pos(s.dt_col, 0, 0);
	lv_obj_set_size(s.dt_col, 480, CONTENT_H);
	lv_obj_set_style_pad_bottom(s.dt_col, 24, 0);
}

static void set_step(step_t next) {
	if (next >= STEP_COUNT) next = STEP_COUNT - 1;
	s.step = next;
	for (int i = 0; i < STEP_COUNT; i++)
		lv_obj_set_flag(s.pages[i], LV_OBJ_FLAG_HIDDEN, i != (int)s.step);
	lv_obj_set_flag(s.back_btn, LV_OBJ_FLAG_HIDDEN, s.step == STEP_LOOK);
	lv_label_set_text(kit_button_label(s.next_btn), s.step == STEP_CLOCK ? tr("Get started") : tr("Continue"));
	refresh_dots();

	if (s.step == STEP_NOWPLAYING && !s.screen_off) {
		picker_np_open_sync(&s.np_picker);
		refresh_np_hint();
		picker_np_open_start(&s.np_picker);
	} else {
		picker_np_open_stop(&s.np_picker);
	}
	if (s.step == STEP_FOLDERS) refresh_folders();
	if (s.step == STEP_CLOCK) build_clock_step();
}

static void finish_setup(void) {
	const ui_actions_t *a = ui_actions();
	if (s.dt_col) {
		ui_clock_t c;
		datetime_get(&c);
		if (a && a->set_clock && !a->set_clock(&c)) return; /* stay on clock step; set_clock toasted why */
	}
	if (a && a->setup_done) a->setup_done();
	picker_np_open_stop(&s.np_picker);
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
	if (s.step + 1 < STEP_COUNT) set_step(s.step + 1);
	else finish_setup();
}

static void on_back_click(lv_event_t *e) {
	(void)e;
	if (s.step > STEP_LOOK) set_step(s.step - 1);
}

static void on_swatch_click(lv_event_t *e) {
	int idx = (int)(intptr_t)lv_event_get_user_data(e);
	if (idx >= 0 && idx < SWATCH_COUNT) ui_set_accent(swatch_hues[idx]);
}

static void on_accent_custom(lv_event_t *e) {
	(void)e;
	nav_go(SCR_ACCENT_ON, 0);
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

static lv_obj_t *make_folder_row(lv_obj_t *card, const char *glyph, const char *name, bool last, lv_event_cb_t cb, lv_obj_t **val_out) {
	lv_obj_t *r = kit_setting_row(card, name, last);
	lv_obj_set_height(r, 94);
	lv_obj_t *lbl = lv_obj_get_child(r, 0);
	lv_obj_t *line = lv_obj_get_child_count(r) > 1 ? lv_obj_get_child(r, 1) : NULL;

	lv_obj_t *chip = lv_obj_create(r);
	lv_obj_remove_style_all(chip);
	lv_obj_set_size(chip, ICON_CHIP_SIZE, ICON_CHIP_SIZE);
	lv_obj_set_pos(chip, ICON_CHIP_X, (94 - ICON_CHIP_SIZE) / 2);
	lv_obj_set_style_radius(chip, ICON_CHIP_R, 0);
	style_bg(chip, ROLE_ICON_CHIP);
	lv_obj_remove_flag(chip, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	lv_obj_center(kit_icon(chip, &icons_r28, glyph, ROLE_ICON));

	lv_obj_t *caret = kit_icon(r, &icons_r24, ICON_CARET_RIGHT, ROLE_TEXT_DIM);
	lv_obj_align(caret, LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
	int32_t text_w = CARD_W - ICON_TEXT_X - KIT_MARGIN - 24 - VALUE_GAP;

	int32_t name_h = lv_font_get_line_height(type_body);
	int32_t sub_h = lv_font_get_line_height(type_secondary);
	int32_t top = (94 - name_h - sub_h - 4) / 2;
	lv_obj_set_pos(lbl, ICON_TEXT_X, top);
	lv_obj_set_width(lbl, text_w);
	lv_obj_set_align(lbl, LV_ALIGN_TOP_LEFT);

	lv_obj_t *val = kit_label(r, type_secondary, ROLE_TEXT_DIM, text_w);
	lv_obj_set_pos(val, ICON_TEXT_X, top + name_h + 4);
	if (line) {
		lv_obj_set_x(line, ICON_TEXT_X);
		lv_obj_set_width(line, CARD_W - ICON_TEXT_X);
		lv_obj_set_y(line, 93);
	}
	lv_obj_add_event_cb(r, cb, LV_EVENT_CLICKED, NULL);
	*val_out = val;
	return r;
}

static void build_step_look(lv_obj_t *box) {
	make_heading(box, tr("Welcome to koto"), tr("Choose how your player looks."));

	/* Card 1: Visual Light / Dark appearance picker */
	lv_obj_t *c1 = kit_card_group(box);
	lv_obj_set_pos(c1, 16, 96);
	picker_appearance_create(&s.app_picker, c1, false);

	/* Card 2: Quick accent swatches + Custom colour link */
	lv_obj_t *c2 = kit_card_group(box);
	lv_obj_set_pos(c2, 16, 96 + 286 + 16);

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
	kit_hairline(sw_row, KIT_MARGIN, SWATCH_ROW_H - 1, CARD_W - KIT_MARGIN, ROLE_SEP_CARD);

	lv_obj_t *custom = kit_setting_row(c2, tr("Accent colour"), true);
	lv_obj_t *caret = kit_icon(custom, &icons_r24, ICON_CARET_RIGHT, ROLE_TEXT_DIM);
	lv_obj_align(caret, LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
	s.accent_value = kit_label(custom, type_body, ROLE_TEXT_DIM, 160);
	lv_obj_set_style_text_align(s.accent_value, LV_TEXT_ALIGN_RIGHT, 0);
	lv_obj_align(s.accent_value, LV_ALIGN_RIGHT_MID, -(KIT_MARGIN + 24 + VALUE_GAP), 0);
	lv_obj_add_event_cb(custom, on_accent_custom, LV_EVENT_CLICKED, NULL);
}

static void on_np_on_play(lv_event_t *e) {
	lv_obj_t *sw = lv_event_get_user_data(e);
	ui_set_np_on_play(!ui_np_on_play());
	lv_obj_set_state(sw, LV_STATE_CHECKED, ui_np_on_play());
}

static void build_step_nowplaying(lv_obj_t *box) {
	s.np_hint = make_heading(box, tr("Now Playing"), np_hint_text());

	lv_obj_t *card = kit_card_group(box);
	lv_obj_set_pos(card, 16, 68);
	picker_np_open_create(&s.np_picker, card, false, on_np_changed, NULL);
	lv_obj_align_to(s.np_hint, card, LV_ALIGN_OUT_BOTTOM_MID, 0, 16);

	lv_obj_t *options = kit_card_group(box);
	lv_obj_t *row = kit_setting_row(options, tr("Open automatically"), true);
	lv_obj_set_width(lv_obj_get_child(row, 0), CARD_W - 2 * KIT_MARGIN - 64 - VALUE_GAP);
	lv_obj_t *sw = kit_switch(row);
	lv_obj_align(sw, LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
	lv_obj_remove_flag(sw, LV_OBJ_FLAG_CLICKABLE); /* the whole row takes the tap */
	lv_obj_set_state(sw, LV_STATE_CHECKED, ui_np_on_play());
	lv_obj_add_event_cb(row, on_np_on_play, LV_EVENT_CLICKED, sw);
	lv_obj_align_to(options, card, LV_ALIGN_OUT_BOTTOM_MID, 0, 88); /* room for two lines of hint */
}

static void build_step_folders(lv_obj_t *box) {
	make_heading(box, tr("Your library"), tr("Choose where music and audiobooks live on your card."));

	lv_obj_t *card = kit_card_group(box);
	lv_obj_set_pos(card, 16, 132);
	make_folder_row(card, ICON_MUSIC_NOTES, tr("Music folder"), false, on_music_row, &s.music_value);
	make_folder_row(card, ICON_BOOKS, tr("Audiobooks folder"), true, on_books_row, &s.books_value);

	lv_obj_t *note = lv_label_create(box);
	style_text(note, type_secondary, ROLE_TEXT_DIM);
	lv_label_set_long_mode(note, LV_LABEL_LONG_MODE_WRAP);
	lv_obj_set_width(note, 480 - 2 * KIT_MARGIN);
	lv_obj_set_pos(note, KIT_MARGIN, 132 + 188 + 24);
	lv_label_set_text(note, tr("Files in your audiobooks folder, .m4b files, and Audiobook-tagged tracks appear in Audiobooks. You can change these anytime in Settings."));
	refresh_folders();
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
	if (!returning) s.step = STEP_LOOK;
	picker_appearance_sync(&s.app_picker);
	refresh_swatches();
	refresh_folders();
	wifi_refresh();
	set_step(s.step);
}

static void setup_hide(void) {
	picker_np_open_stop(&s.np_picker);
	datetime_hidden();
}

static bool setup_up(void) {
	if (s.step > STEP_LOOK) {
		set_step(s.step - 1);
		return true;
	}
	return true; /* no way out of Setup except finishing */
}

static int32_t setup_scroll_y(void) {
	return 0;
}

bool setup_running(void) {
	return s.running;
}

void setup_wifi_changed(void) {
	wifi_refresh();
}

void setup_screen(bool on) {
	s.screen_off = !on;
	if (!on) {
		picker_np_open_stop(&s.np_picker);
	} else if (s.running && s.step == STEP_NOWPLAYING && nav_current_id() == SCR_SETUP &&
	           !lv_obj_has_flag(s.scr.root, LV_OBJ_FLAG_HIDDEN)) {
		picker_np_open_start(&s.np_picker);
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
		.grouped = true,
		.no_swipe_back = true,
		.fullscreen = true,
	};
	style_bg(root, ROLE_BG_GROUPED);

	/* Hidden nav_header gives pages pushed over Setup (Accent, Filepick, Wi-Fi, Zones) "Setup" as their back label. */
	s.header = nav_header(root, tr("Setup"), false);
	lv_obj_add_flag(s.header, LV_OBJ_FLAG_HIDDEN);

	/* Wizard top bar: Back target (steps 1..3) and centered step progress pills. */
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

	for (int i = 0; i < STEP_COUNT; i++) {
		s.dots[i] = lv_obj_create(root);
		lv_obj_remove_style_all(s.dots[i]);
		lv_obj_set_style_radius(s.dots[i], LV_RADIUS_CIRCLE, 0);
		lv_obj_remove_flag(s.dots[i], LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	}
	refresh_dots();

	for (int i = 0; i < STEP_COUNT; i++) s.pages[i] = make_step_box(root);
	build_step_look(s.pages[STEP_LOOK]);
	build_step_nowplaying(s.pages[STEP_NOWPLAYING]);
	build_step_folders(s.pages[STEP_FOLDERS]);

	s.next_btn = kit_button(root, KIT_BUTTON_PRIMARY, NULL, tr("Continue"), KIT_MARGIN, BTN_Y, 480 - 2 * KIT_MARGIN, on_next, NULL);

	style_listen(on_style_changed);
	refresh_swatches();

	nav_register(SCR_SETUP, &s.scr);
}
