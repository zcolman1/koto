#include "src/ui/scr_dac_usb.h"

#include <stdio.h>
#include <string.h>

#include "src/core/lang.h"
#include "src/ui/dacpage.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/kit.h"
#include "src/ui/scr_dac.h"
#include "src/ui/nav.h"
#include "src/ui/sheet.h"
#include "src/ui/style.h"
#include "src/ui/theme.h"
#include "src/ui/ui.h"

/* The grouped look of Settings (scr_settings.c, scr_bluetooth.c). */
#define CARD_W DACPAGE_CARD_W
#define VALUE_GAP 10  /* between a row's value and its caret or switch */
#define SWITCH_W 64   /* kit_switch's width */
#define VOLUME_NAME_W 140 /* the Volume row's name, the choice takes the rest */
#define LIMIT_H 100   /* the Volume limit row: its name and number, the slider under them */

static const char *const volume_names[] = {TR_MARK("Independent"), TR_MARK("One volume")}; /* indexed by ui_dac_volume_mode_t */

static struct {
	nav_screen_t scr;
	lv_obj_t *retry, *error;
	dacring_t ring;
	lv_obj_t *title, *blurb;   /* off */
	lv_obj_t *state, *bt_line; /* on */
	lv_obj_t *vol_card, *vol_row, *vol_num;       /* the volume card: Independent / One volume */
	lv_obj_t *charge_sw, *volume_value, *limit_row, *limit_num;
	dacslider_t vol, limit;
	ui_dac_state_t st;
} s;

static void read_state(ui_dac_state_t *st) {
	const ui_actions_t *a = ui_actions();
	memset(st, 0, sizeof *st);
	if (a && a->dac_state) a->dac_state(st);
}

/* ---- the sliders ------------------------------------------------------------ */

/* Independent: the slider sets dac.volume as the side keys do (no pop-up). */
static void volume_moved(int v) {
	const ui_actions_t *a = ui_actions();
	dacpage_number(s.vol_num, v);
	if (a && a->set_volume) a->set_volume(v);
}

static void limit_moved(int v) {
	dacpage_number(s.limit_num, v);
}

static void limit_done(int v) {
	const ui_actions_t *a = ui_actions();
	if (a && a->dac_set_limit) a->dac_set_limit(v);
}

bool dac_usb_owns_touch(int32_t x, int32_t y) {
	return dacslider_hit(&s.vol, x, y) || dacslider_hit(&s.limit, x, y);
}

/* ---- the page --------------------------------------------------------------- */

static void refresh(void) {
	read_state(&s.st);
	const ui_dac_state_t *st = &s.st;
	bool active = st->on || st->starting;
	bool running = active; /* the running screen from the page's opening (nothing flashes while it starts); a failed start, the heading and blurb */
	bool streaming = st->on && st->playing && !st->refused;
	lv_obj_set_flag(s.retry, LV_OBJ_FLAG_HIDDEN, active || !st->error[0]); /* a failed start: Try again in the button's place */
	lv_obj_set_flag(s.title, LV_OBJ_FLAG_HIDDEN, running);
	/* After a failed start in One volume the card has the Volume limit row: the blurb makes room. */
	lv_obj_set_flag(s.blurb, LV_OBJ_FLAG_HIDDEN, running || st->mode == UI_DAC_HOST);
	bool connected = st->on && (st->host || st->playing); /* starting, the host seen is the one before the gadget's rebind */

	/* The pinned error line: the last start's, on the Off page. */
	dacpage_set_text(s.error, active ? "" : st->error);
	lv_obj_set_flag(s.error, LV_OBJ_FLAG_HIDDEN, active || !st->error[0]);

	/* The state; the rate in the badge on the ring (its place is kept: nothing moves), a refused
	 * stream's reason there in red. The ring glows while a host is connected. */
	const char *state = streaming ? tr("Playing") : connected ? tr("Connected") : tr("Not connected");
	dacpage_set_text(s.state, state);
	lv_obj_set_flag(s.state, LV_OBJ_FLAG_HIDDEN, !running);
	char rate[64], refused[96] = "";
	dacpage_khz(rate, sizeof rate, st->rate);
	if (running && st->refused) {
		/* TR: %s is a sample rate such as "96 kHz": "96 kHz not supported". */
		if (st->rate) snprintf(refused, sizeof refused, tr("%s not supported"), rate);
		else snprintf(refused, sizeof refused, "%s", tr("Format not supported"));
	}
	dacring_set(&s.ring, connected, refused[0] ? refused : streaming ? rate : NULL, refused[0] != '\0');
	lv_obj_set_flag(s.bt_line, LV_OBJ_FLAG_HIDDEN, !(running && st->bt_connected));

	/* The volume card: the slider (Independent); none in One volume, where the host holds the volume. */
	bool host = st->mode == UI_DAC_HOST;
	lv_obj_set_flag(s.vol_card, LV_OBJ_FLAG_HIDDEN, !running || host); /* One volume: the host holds it */
	lv_obj_set_flag(s.vol_row, LV_OBJ_FLAG_HIDDEN, host);
	if (!dacslider_sliding(&s.vol)) {
		dacslider_paint(&s.vol, st->volume);
		dacpage_number(s.vol_num, st->volume);
	}

	/* The card. */
	if (st->charge) lv_obj_add_state(s.charge_sw, LV_STATE_CHECKED);
	else lv_obj_remove_state(s.charge_sw, LV_STATE_CHECKED);
	dacpage_set_text(s.volume_value, tr(volume_names[host ? 1 : 0]));
	lv_obj_set_flag(s.limit_row, LV_OBJ_FLAG_HIDDEN, !host);
	if (!dacslider_sliding(&s.limit)) {
		dacslider_paint(&s.limit, st->limit);
		dacpage_number(s.limit_num, st->limit);
	}
}

static bool page_visible(void) {
	return !lv_obj_has_flag(s.scr.root, LV_OBJ_FLAG_HIDDEN);
}

void dac_usb_changed(void) {
	if (s.scr.root && page_visible()) refresh();
}

void dac_usb_volume(int step) {
	if (!s.scr.root || !page_visible() || dacslider_sliding(&s.vol) || step < 0) return;
	dacslider_paint(&s.vol, step);
	dacpage_number(s.vol_num, step);
}

static struct {
	void (*cancelled)(void);
} ask;

static void take_card_chosen(void *ud, int choice) {
	(void)ud;
	const ui_actions_t *a = ui_actions();
	if (choice == 0 && a && a->dac_start) a->dac_start(); /* takes the card back: the app restarts into the mode */
	else if (ask.cancelled) ask.cancelled();
}

void dac_usb_start(void (*cancelled)(void)) {
	const ui_actions_t *a = ui_actions();
	if (!a || !a->dac_start) return;
	ui_system_t sys = {0};
	if (a->get_system) a->get_system(&sys);
	if (!sys.usb_storage) {
		a->dac_start(); /* ui_dac_changed shows the way */
		return;
	}
	ask.cancelled = cancelled;
	const sheet_row_t rows[] = {
		{.kind = SHEET_ROW_ACTION, .text = tr("Start USB DAC"), .red = true},
		{.kind = SHEET_ROW_ACTION, .text = tr("Cancel")},
	};
	sheet_set_body(tr("The computer is using the card. Eject it on the computer first, or a copy in progress may be damaged."));
	sheet_open_rows(tr("Take the card back?"), rows, 2, take_card_chosen, NULL);
}

static void on_start(lv_event_t *e) {
	(void)e;
	dac_usb_start(NULL);
}

static void on_charge(lv_event_t *e) {
	(void)e;
	const ui_actions_t *a = ui_actions();
	if (a && a->dac_set_charge) a->dac_set_charge(!lv_obj_has_state(s.charge_sw, LV_STATE_CHECKED));
	refresh();
}

static void volume_chosen(void *ud, int choice) {
	(void)ud;
	const ui_actions_t *a = ui_actions();
	if (choice < 0 || choice > 1) return;
	if (a && a->dac_set_volume_mode) a->dac_set_volume_mode(choice == 1 ? UI_DAC_HOST : UI_DAC_INDEPENDENT);
	refresh(); /* while on, the level changes at once: ui_dac_changed follows */
}

static void on_volume(lv_event_t *e) {
	(void)e;
	sheet_row_t rows[2];
	for (int i = 0; i < 2; i++)
		rows[i] = (sheet_row_t){.kind = SHEET_ROW_CHECK, .text = tr(volume_names[i]), .checked = i == (int)s.st.mode};
	sheet_open_rows(tr("Volume"), rows, 2, volume_chosen, NULL);
}

/* Opening the page starts the mode, unless it is up already (the bar's Sound and the Control Panel's Settings
 * button leave it running, and the way back is here). The mini player is out of the way from now on. */
static void page_show(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	(void)scroll_y;
	const ui_actions_t *a = ui_actions();
	read_state(&s.st);
	dac_bar_sync();
	if (!s.st.on && !s.st.starting && a && a->dac_start) dac_usb_start(nav_back); /* asked off: the page goes */
	refresh();
}

/* Leaving by the way back (back, Home) ends the mode; going on to another page (the bar's Sound, the
 * Control Panel's Settings button) leaves it running. nav has made the destination the top. */
static void page_hide(void) {
	dacslider_end(&s.vol);
	dacslider_end(&s.limit);
	screen_id_t to = nav_current_id();
	const ui_actions_t *a = ui_actions();
	read_state(&s.st);
	if ((to == SCR_DAC || to == SCR_HOME) && (s.st.on || s.st.starting) && a && a->dac_stop) a->dac_stop();
	dac_bar_sync(); /* the mini player is back unless the mode still runs */
}

static int32_t no_scroll(void) {
	return 0;
}

/* ---- the parts -------------------------------------------------------------- */

/* The volume card (Independent only): a speaker, the slider and the number. */
static void make_volume_card(lv_obj_t *col) {
	s.vol_card = kit_card_group(col);
	s.vol_row = dacpage_plain(s.vol_card, CARD_W, KIT_ROW_TEXT_H);
	lv_obj_t *icon = kit_icon(s.vol_row, &icons_r28, ICON_SPEAKER_HIGH, ROLE_TEXT_DIM);
	lv_obj_align(icon, LV_ALIGN_LEFT_MID, KIT_MARGIN, 0);
	int32_t num_w = 56, x = KIT_MARGIN + lv_font_get_line_height(&icons_r28) + 16;
	s.vol_num = kit_label(s.vol_row, type_body, ROLE_TEXT, num_w);
	lv_obj_set_style_text_align(s.vol_num, LV_TEXT_ALIGN_RIGHT, 0);
	lv_obj_align(s.vol_num, LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
	dacslider_make(&s.vol, s.vol_row, x, (KIT_ROW_TEXT_H - DACSLIDER_TRACK_H) / 2, CARD_W - KIT_MARGIN - num_w - 16 - x, volume_moved, NULL);
}

/* The compact card: Charge while DAC, Volume and (One volume) Volume limit. */
static void make_card(lv_obj_t *col) {
	lv_obj_t *card = kit_card_group(col);
	lv_obj_t *r = kit_setting_row(card, tr("Charge while DAC"), false);
	lv_obj_add_event_cb(r, on_charge, LV_EVENT_CLICKED, NULL);
	lv_obj_set_width(lv_obj_get_child(r, 0), CARD_W - 2 * KIT_MARGIN - SWITCH_W - VALUE_GAP);
	s.charge_sw = kit_switch(r);
	lv_obj_remove_flag(s.charge_sw, LV_OBJ_FLAG_CLICKABLE); /* the row takes the tap */
	lv_obj_align(s.charge_sw, LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);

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
}

void dac_usb_create(void) {
	s.scr = (nav_screen_t){.show = page_show, .scroll_y = no_scroll, .hide = page_hide, .owns_touch = dac_usb_owns_touch};
	lv_obj_t *col = dacpage_make(&s.scr, tr("USB DAC"), false);
	dacring_make(&s.ring, col, ICON_USB);
	/* Off: the heading and what the mode does. */
	s.title = lv_label_create(col);
	style_text(s.title, type_display, ROLE_TEXT);
	lv_label_set_text(s.title, tr("USB DAC"));
	s.blurb = dacpage_line(col, type_secondary, ROLE_TEXT_DIM);
	lv_label_set_text(s.blurb, tr("Plays your computer's or phone's audio through the headphone jack."));
	lv_obj_add_flag(s.title, LV_OBJ_FLAG_HIDDEN); /* a failed start's only: refresh shows them */
	lv_obj_add_flag(s.blurb, LV_OBJ_FLAG_HIDDEN);
	/* On: the state and the Bluetooth line. */
	s.state = dacpage_line(col, type_title, ROLE_TEXT);
	s.bt_line = dacpage_line(col, type_secondary, ROLE_TEXT_DIM);
	lv_label_set_text(s.bt_line, tr("Plays through the headphone jack"));

	make_volume_card(col);
	make_card(col);

	/* Pinned under the content: a failed start's error line, then Try again. */
	dacpage_pinned(s.scr.root, &s.error, &s.retry, on_start);
	nav_register(SCR_DAC_USB, &s.scr);
}
