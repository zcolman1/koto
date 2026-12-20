#include "src/ui/scr_dac_bt.h"

#include <stdio.h>
#include <string.h>

#include "src/core/lang.h"
#include "src/ui/dacpage.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/kit.h"
#include "src/ui/nav.h"
#include "src/ui/scr_btdevice.h"
#include "src/ui/scr_dac.h"
#include "src/ui/sheet.h"
#include "src/ui/style.h"
#include "src/ui/theme.h"
#include "src/ui/ui.h"

#define CARD_W DACPAGE_CARD_W
#define LIMIT_H 100   /* the Volume limit row: its name and number, the slider under them */
#define VALUE_GAP 10
#define VOLUME_NAME_W 140
#define SWITCH_W 64 /* kit_switch's width */

static const char *const volume_names[] = {TR_MARK("Independent"), TR_MARK("One volume")};

static struct {
	nav_screen_t scr;
	lv_obj_t *retry, *error;
	dacring_t ring;
	lv_obj_t *title, *blurb;         /* a failed start */
	lv_obj_t *state, *line; /* running */
	lv_obj_t *vol_card, *vol_num;
	lv_obj_t *volume_value, *limit_row, *limit_num;
	lv_obj_t *ldac_sw, *ldac_line, *senders_row, *senders_value;
	dacslider_t vol, limit;
	ui_btdac_state_t st;
} s;

static void read_state(ui_btdac_state_t *st) {
	const ui_actions_t *a = ui_actions();
	memset(st, 0, sizeof *st);
	if (a && a->btdac_state) a->btdac_state(st);
}

static void refresh(void);

/* ---- the sliders ------------------------------------------------------------ */

/* Independent: the same local hardware-volume slider as USB DAC. */
static void volume_moved(int v) {
	const ui_actions_t *a = ui_actions();
	dacpage_number(s.vol_num, v);
	if (a && a->btdac_set_level) a->btdac_set_level(v);
}

static void limit_moved(int v) {
	dacpage_number(s.limit_num, v);
}

static void limit_done(int v) {
	const ui_actions_t *a = ui_actions();
	if (a && a->btdac_set_limit) a->btdac_set_limit(v);
}

bool dac_bt_owns_touch(int32_t x, int32_t y) {
	return dacslider_hit(&s.vol, x, y) || dacslider_hit(&s.limit, x, y);
}

/* ---- the page --------------------------------------------------------------- */

/* The line under the state (two lines' room in every state): Waiting, where to find the R1;
 * connected, the track or Paused. */
static void set_line(const ui_btdac_state_t *st, bool connected) {
	char text[320];
	if (!connected) {
		snprintf(text, sizeof text, "%s", tr("Visible as HiBy R1"));
	} else if (st->has_player && !st->sender_playing) {
		snprintf(text, sizeof text, "%s", tr("Paused"));
	} else {
		const char *dash = st->title[0] && st->artist[0] ? " — " : "";
		snprintf(text, sizeof text, "%s%s%s", st->title, dash, st->artist);
	}
	dacpage_set_text(s.line, text);
}

static void refresh(void) {
	read_state(&s.st);
	const ui_btdac_state_t *st = &s.st;
	bool running = st->on || st->starting; /* starting looks as Waiting: nothing flashes */
	bool connected = st->on && st->connected;
	lv_obj_set_flag(s.retry, LV_OBJ_FLAG_HIDDEN, running || !st->error[0]); /* a failed start: Try again */
	lv_obj_set_flag(s.title, LV_OBJ_FLAG_HIDDEN, running);
	lv_obj_set_flag(s.blurb, LV_OBJ_FLAG_HIDDEN, running);

	/* The pinned error line: the last start's, on the failed page. */
	dacpage_set_text(s.error, running ? "" : st->error);
	lv_obj_set_flag(s.error, LV_OBJ_FLAG_HIDDEN, running || !st->error[0]);

	/* The state; the codec and rate in the badge on the ring (its place is kept: nothing moves), a
	 * refused stream's reason there in red. The ring glows while a sender is connected. */
	dacpage_set_text(s.state, connected ? st->sender : tr("Not connected"));
	lv_obj_set_flag(s.state, LV_OBJ_FLAG_HIDDEN, !running);
	char badge[160] = "", rate[64] = "";
	if (st->rate) dacpage_khz(rate, sizeof rate, st->rate);
	if (connected && st->error[0]) snprintf(badge, sizeof badge, "%s", st->error);
	else if (connected) snprintf(badge, sizeof badge, "%s%s%s", st->codec, st->codec[0] && rate[0] ? " · " : "", rate);
	dacring_set(&s.ring, connected, badge[0] ? badge : NULL, connected && st->error[0]);
	set_line(st, connected);
	lv_obj_set_flag(s.line, LV_OBJ_FLAG_HIDDEN, !running);

	/* Match USB DAC: a local slider only in Independent, a limit only in One volume. */
	bool host = st->mode == UI_DAC_HOST;
	lv_obj_set_flag(s.vol_card, LV_OBJ_FLAG_HIDDEN, !running || host);
	s.vol.off = !running || host;
	if (s.vol.off) dacslider_end(&s.vol);
	if (!dacslider_sliding(&s.vol)) {
		dacslider_paint(&s.vol, st->level);
		dacpage_number(s.vol_num, st->level);
	}
	dacpage_set_text(s.volume_value, tr(volume_names[host ? 1 : 0]));
	/* The limit only while the mode runs: after a failed start the card keeps the Volume choice and LDAC (which may
	 * be why it failed), clear of the pinned error line and Try again. */
	bool limit = host && running;
	lv_obj_set_flag(s.limit_row, LV_OBJ_FLAG_HIDDEN, !limit);
	s.limit.off = !limit;
	if (!limit) dacslider_end(&s.limit);

	if (!dacslider_sliding(&s.limit)) {
		dacslider_paint(&s.limit, st->limit);
		dacpage_number(s.limit_num, st->limit);
	}
	lv_obj_set_state(s.ldac_sw, LV_STATE_CHECKED, st->ldac);

	/* Paired devices: the phones and computers paired (none while the stack is down). */
	int senders = btdevice_senders();
	char count[12];
	snprintf(count, sizeof count, "%d", senders);
	dacpage_set_text(s.senders_value, count);
	lv_obj_set_flag(s.senders_row, LV_OBJ_FLAG_HIDDEN, senders == 0);
	lv_obj_set_flag(s.ldac_line, LV_OBJ_FLAG_HIDDEN, senders == 0);
}

static bool page_visible(void) {
	return !lv_obj_has_flag(s.scr.root, LV_OBJ_FLAG_HIDDEN);
}

void dac_bt_changed(void) {
	if (s.scr.root && page_visible()) refresh();
}

static void on_start(lv_event_t *e) {
	(void)e;
	const ui_actions_t *a = ui_actions();
	if (a && a->btdac_start) a->btdac_start(); /* ui_btdac_changed shows the way */
}

/* Opening the page starts the mode, unless it is up already (leaving forward keeps it running, and the
 * way back is here). The mini player is out of the way from now on. */
static void page_show(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	(void)scroll_y;
	const ui_actions_t *a = ui_actions();
	read_state(&s.st);
	dac_bar_sync();
	if (!s.st.on && !s.st.starting && a && a->btdac_start) a->btdac_start(); /* ui_btdac_changed shows the way */
	refresh();
}

/* Leaving by the way back (back, Home) ends the mode; going on to another page leaves it running. nav
 * has made the destination the top. */
static void page_hide(void) {
	dacslider_end(&s.vol);
	dacslider_end(&s.limit);
	screen_id_t to = nav_current_id();
	const ui_actions_t *a = ui_actions();
	read_state(&s.st);
	if ((to == SCR_DAC || to == SCR_HOME) && (s.st.on || s.st.starting) && a && a->btdac_stop) a->btdac_stop();
	dac_bar_sync(); /* the mini player is back unless the mode still runs */
}

static int32_t no_scroll(void) {
	return 0;
}

/* ---- the parts -------------------------------------------------------------- */

static void volume_chosen(void *ud, int choice) {
	(void)ud;
	const ui_actions_t *a = ui_actions();
	if (choice < 0 || choice > 1) return;
	if (a && a->btdac_set_volume_mode)
		a->btdac_set_volume_mode(choice == 1 ? UI_DAC_HOST : UI_DAC_INDEPENDENT);
	refresh();
}

static void on_volume(lv_event_t *e) {
	(void)e;
	sheet_row_t rows[2];
	for (int i = 0; i < 2; i++)
		rows[i] = (sheet_row_t){.kind = SHEET_ROW_CHECK, .text = tr(volume_names[i]), .checked = i == (int)s.st.mode};
	sheet_open_rows(tr("Volume"), rows, 2, volume_chosen, NULL);
}

/* LDAC: saved at once; while the mode runs the receiver restarts with it, and a connected sender is let go
 * (the toast says why it went). */
static void on_ldac(lv_event_t *e) {
	(void)e;
	const ui_actions_t *a = ui_actions();
	if (!a || !a->btdac_set_ldac) return;
	read_state(&s.st);
	bool connected = s.st.on && s.st.connected;
	a->btdac_set_ldac(!s.st.ldac);
	if (connected) ui_toast(tr("Restarting Bluetooth DAC"));
	refresh();
}

static void on_senders(lv_event_t *e) {
	(void)e;
	btdevice_open_senders();
}

/* The volume card (Independent only): a speaker, the slider and the number. */
static void make_volume_card(lv_obj_t *col) {
	s.vol_card = kit_card_group(col);
	lv_obj_t *row = dacpage_plain(s.vol_card, CARD_W, KIT_ROW_TEXT_H);
	lv_obj_t *icon = kit_icon(row, &icons_r28, ICON_SPEAKER_HIGH, ROLE_TEXT_DIM);
	lv_obj_align(icon, LV_ALIGN_LEFT_MID, KIT_MARGIN, 0);
	int32_t num_w = 56, x = KIT_MARGIN + lv_font_get_line_height(&icons_r28) + 16;
	s.vol_num = kit_label(row, type_body, ROLE_TEXT, num_w);
	lv_obj_set_style_text_align(s.vol_num, LV_TEXT_ALIGN_RIGHT, 0);
	lv_obj_align(s.vol_num, LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
	dacslider_make(&s.vol, row, x, (KIT_ROW_TEXT_H - DACSLIDER_TRACK_H) / 2, CARD_W - KIT_MARGIN - num_w - 16 - x, volume_moved, NULL);
}

/* The same Volume choice and One volume limit as USB DAC. */
static void make_card(lv_obj_t *col) {
	lv_obj_t *card = kit_card_group(col);
	lv_obj_t *r;

	/* Volume: the choice at the right with a caret, as Settings' rows. */
	r = kit_setting_row(card, tr("Volume"), false);
	lv_obj_add_event_cb(r, on_volume, LV_EVENT_CLICKED, NULL);
	int32_t caret_w = lv_text_get_width(ICON_CARET_RIGHT, (uint32_t)strlen(ICON_CARET_RIGHT), &icons_r24, 0);
	int32_t right = KIT_MARGIN + caret_w + VALUE_GAP;
	lv_obj_set_width(lv_obj_get_child(r, 0), VOLUME_NAME_W);
	s.volume_value = kit_label(r, type_secondary, ROLE_TEXT_DIM, CARD_W - KIT_MARGIN - VOLUME_NAME_W - VALUE_GAP - right);
	lv_obj_set_style_text_align(s.volume_value, LV_TEXT_ALIGN_RIGHT, 0);
	lv_obj_align(s.volume_value, LV_ALIGN_RIGHT_MID, -right, 0);
	lv_obj_t *caret = kit_icon(r, &icons_r24, ICON_CARET_RIGHT, ROLE_TEXT_FAINT);
	lv_obj_align(caret, LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);

	/* Volume limit (One volume): its name and level, the slider under them. */
	s.limit_row = dacpage_plain(card, CARD_W, LIMIT_H);
	lv_obj_t *name = kit_label(s.limit_row, type_body, ROLE_TEXT, CARD_W - 2 * KIT_MARGIN - 80);
	lv_label_set_text(name, tr("Volume limit"));
	lv_obj_set_pos(name, KIT_MARGIN, 12);
	s.limit_num = kit_label(s.limit_row, type_secondary, ROLE_TEXT_DIM, 80);
	lv_obj_set_style_text_align(s.limit_num, LV_TEXT_ALIGN_RIGHT, 0);
	lv_obj_align(s.limit_num, LV_ALIGN_TOP_RIGHT, -KIT_MARGIN, 16);
	dacslider_make(&s.limit, s.limit_row, KIT_MARGIN, 66, CARD_W - 2 * KIT_MARGIN, limit_moved, limit_done);

	/* LDAC: the switch at the right; its hairline shows while Paired devices is under it. */
	r = kit_setting_row(card, "LDAC", false);
	s.ldac_line = lv_obj_get_child(r, 1);
	lv_obj_add_event_cb(r, on_ldac, LV_EVENT_CLICKED, NULL);
	lv_obj_set_width(lv_obj_get_child(r, 0), CARD_W - 2 * KIT_MARGIN - SWITCH_W - VALUE_GAP);
	s.ldac_sw = kit_switch(r);
	lv_obj_remove_flag(s.ldac_sw, LV_OBJ_FLAG_CLICKABLE); /* the row takes the tap */
	lv_obj_align(s.ldac_sw, LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);

	/* Paired devices: how many, a caret; the list opens their pages. */
	s.senders_row = kit_setting_row(card, tr("Paired devices"), true);
	lv_obj_add_event_cb(s.senders_row, on_senders, LV_EVENT_CLICKED, NULL);
	s.senders_value = kit_label(s.senders_row, type_secondary, ROLE_TEXT_DIM, 80);
	lv_obj_set_style_text_align(s.senders_value, LV_TEXT_ALIGN_RIGHT, 0);
	lv_obj_align(s.senders_value, LV_ALIGN_RIGHT_MID, -right, 0);
	caret = kit_icon(s.senders_row, &icons_r24, ICON_CARET_RIGHT, ROLE_TEXT_FAINT);
	lv_obj_align(caret, LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
	lv_obj_add_flag(s.senders_row, LV_OBJ_FLAG_HIDDEN);
}

void dac_bt_create(void) {
	s.scr = (nav_screen_t){.show = page_show, .scroll_y = no_scroll, .hide = page_hide, .owns_touch = dac_bt_owns_touch};
	/* The column runs to the bottom: the error line and Try again show only after a failed start, when
	 * there is less above them. */
	lv_obj_t *col = dacpage_make(&s.scr, tr("Bluetooth DAC"), true);
	dacring_make(&s.ring, col, ICON_BLUETOOTH);
	/* A failed start: the heading and what the mode does. */
	s.title = lv_label_create(col);
	style_text(s.title, type_display, ROLE_TEXT);
	lv_label_set_text(s.title, tr("Bluetooth DAC"));
	s.blurb = dacpage_line(col, type_secondary, ROLE_TEXT_DIM);
	lv_label_set_text(s.blurb, tr("Your phone or computer streams to the R1 like a pair of headphones."));
	lv_obj_add_flag(s.title, LV_OBJ_FLAG_HIDDEN); /* refresh shows them */
	lv_obj_add_flag(s.blurb, LV_OBJ_FLAG_HIDDEN);
	/* Running: the state (one line) and the line under it. */
	s.state = dacpage_line(col, type_title, ROLE_TEXT);
	lv_label_set_long_mode(s.state, LV_LABEL_LONG_MODE_DOTS);
	lv_obj_set_height(s.state, lv_font_get_line_height(type_title));
	s.line = dacpage_line(col, type_secondary, ROLE_TEXT_DIM);
	lv_label_set_long_mode(s.line, LV_LABEL_LONG_MODE_DOTS);
	lv_obj_set_height(s.line, 2 * lv_font_get_line_height(type_secondary)); /* dots on the last line */

	make_volume_card(col);
	make_card(col);

	/* Pinned under the content: a failed start's error line, then Try again. */
	dacpage_pinned(s.scr.root, &s.error, &s.retry, on_start);
	nav_register(SCR_DAC_BT, &s.scr);
}
