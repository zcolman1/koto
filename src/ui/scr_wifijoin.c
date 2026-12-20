#include "src/ui/scr_wifijoin.h"

#include <stdio.h>
#include <string.h>

#include "src/core/lang.h"
#include "src/core/utf8.h"
#include "src/device/wpactrl.h" /* wpa_psk_valid only: the page never talks to wpa_supplicant */
#include "src/ui/keyboard.h"
#include "src/ui/kit.h"
#include "src/ui/nav.h"
#include "src/ui/sheet.h"
#include "src/ui/style.h"
#include "src/ui/theme.h"
#include "src/ui/ui.h"

/* In the root's coordinates (it starts under the status bar, y 50): the bar, then the title's block,
 * the field and the message line; the keyboard takes the screen's bottom 330 px (y 470-800). */
#define TITLE_Y KIT_TOPBAR_H
#define TITLE_H 64
#define FIELD_X 16
#define FIELD_Y (TITLE_Y + TITLE_H + 8)
#define FIELD_W 448
#define FIELD_H 64
#define FIELD_R 14
#define FIELD_PAD 18
#define EYE_W 96 /* Show / Hide: the field's right end, a 96 x 64 target */
#define MESSAGE_X 28
#define MESSAGE_Y (FIELD_Y + FIELD_H + 10)
#define PSK_MAX 63

static struct {
	nav_screen_t scr;
	lv_obj_t *header, *title, *ta, *eye_label, *message;
	keyboard_t *kb;
	char ssid[33];
	bool fresh;   /* the next show starts empty (wifi_join_page_set, restore_state) */
	bool wrong;   /* that show says the saved password was wrong (wifi_join_page_set) */
	bool waiting; /* a wifi_join is out: its result comes to wifi_join_page_result */
} s;

static void set_message(const char *text, role_t role) {
	style_text(s.message, NULL, role);
	lv_label_set_text(s.message, text);
}

/* Join takes a password wpa_supplicant takes, and nothing while a join waits. */
static void sync_action(void) {
	keyboard_set_action_enabled(s.kb, !s.waiting && wpa_psk_valid(lv_textarea_get_text(s.ta)));
}

static void on_changed(lv_event_t *e) {
	(void)e;
	sync_action();
}

static void on_join(void *ud) {
	(void)ud;
	const char *pass = lv_textarea_get_text(s.ta);
	if (s.waiting || !wpa_psk_valid(pass)) return;
	s.waiting = true;
	set_message(tr("Connecting\xe2\x80\xa6"), ROLE_TEXT_DIM);
	sync_action();
	const ui_actions_t *a = ui_actions();
	if (a && a->wifi_join) {
		ui_wifi_join_from(UI_JOIN_PAGE, s.ssid);
		a->wifi_join(s.ssid, pass); /* the result may come back inside this call */
	} else {
		wifi_join_page_result(UI_WIFI_JOIN_FAILED);
	}
}

/* Show / Hide: the password in dots or in the clear. */
static void on_eye(lv_event_t *e) {
	(void)e;
	bool dots = !lv_textarea_get_password_mode(s.ta);
	lv_textarea_set_password_mode(s.ta, dots);
	lv_label_set_text(s.eye_label, dots ? tr("Show") : tr("Hide"));
}

/* A slide across the keys is typing, not a back swipe. */
static bool owns_touch(int32_t x, int32_t y) {
	return keyboard_owns_touch(s.kb, x, y);
}

static void show(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	(void)scroll_y;
	char shown[UI_SSID_SHOWN_MAX]; /* valid UTF-8 for the labels; the join sends the raw bytes */
	utf8_sanitize(s.ssid, strlen(s.ssid), shown, sizeof shown);
	lv_label_set_text(s.title, shown);
	nav_header_set_title(s.header, shown); /* kept out of the bar: the label above is the title */
	if (s.fresh) {
		s.fresh = false;
		s.waiting = false;
		lv_textarea_set_text(s.ta, "");
		lv_textarea_set_password_mode(s.ta, true);
		lv_label_set_text(s.eye_label, tr("Show"));
		if (s.wrong) set_message(tr("Wrong password. Try again."), ROLE_HEART);
		else set_message("", ROLE_TEXT_DIM);
		s.wrong = false;
		keyboard_set_page(s.kb, KBD_PAGE_LETTERS);
	}
	keyboard_show(s.kb, true);
	lv_obj_add_state(s.ta, LV_STATE_FOCUSED);
	sync_action();
}

/* Leaving the page: a join that waits is cancelled, the keyboard goes down (the next page has the mini
 * player) and the password is not kept. */
static void hide(void) {
	if (s.waiting) {
		s.waiting = false;
		const ui_actions_t *a = ui_actions();
		if (a && a->wifi_join_cancel) a->wifi_join_cancel();
	}
	keyboard_show(s.kb, false);
	lv_obj_remove_state(s.ta, LV_STATE_FOCUSED);
	lv_textarea_set_text(s.ta, "");
	s.fresh = true;
}

/* The route's context is the network's name, never the password. */
static void save_state(char *out, size_t cap) {
	snprintf(out, cap, "%s", s.ssid);
}

static void restore_state(const char *state) {
	wifi_join_page_set(state, false);
}

static int32_t no_scroll(void) {
	return 0;
}

void wifi_join_page_set(const char *ssid, bool wrong_key) {
	snprintf(s.ssid, sizeof s.ssid, "%s", ssid ? ssid : "");
	s.fresh = true;
	s.wrong = wrong_key;
}

bool wifi_join_page_result(int result) {
	if (!s.waiting) return false;
	s.waiting = false;
	switch (result) {
	case UI_WIFI_JOIN_OK: /* joined: back to the Wi-Fi page, which shows it connected (a sheet over the page closes first) */
		set_message("", ROLE_TEXT_DIM);
		if (nav_current_id() == SCR_WIFI_JOIN) {
			if (sheet_is_open()) sheet_close();
			nav_back();
		}
		break;
	case UI_WIFI_JOIN_WRONG_KEY: set_message(tr("Wrong password. Try again."), ROLE_HEART); break;
	case UI_WIFI_JOIN_CANCELLED: set_message("", ROLE_TEXT_DIM); break; /* cancelled: Wi-Fi went off, or another join */
	default: set_message(tr("Couldn't connect"), ROLE_HEART); break;
	}
	sync_action();
	return true;
}

void wifi_join_page_create(void) {
	lv_obj_t *root = nav_make_root();
	s.scr = (nav_screen_t){.root = root, .show = show, .scroll_y = no_scroll, .hide = hide, .save_state = save_state,
						   .restore_state = restore_state, .owns_touch = owns_touch};
	s.header = nav_header(root, "", true);
	nav_header_set_large_title(s.header, true); /* the network's name is the page's own title, below */

	s.title = kit_label(root, type_title, ROLE_TEXT, 480 - 2 * KIT_MARGIN);
	lv_obj_set_pos(s.title, KIT_MARGIN, TITLE_Y + (TITLE_H - lv_font_get_line_height(type_title)) / 2);

	/* The field: surface, dots, a steady cursor; its right end clears Show / Hide. */
	s.ta = lv_textarea_create(root);
	lv_obj_set_pos(s.ta, FIELD_X, FIELD_Y);
	lv_obj_set_size(s.ta, FIELD_W, FIELD_H);
	lv_textarea_set_one_line(s.ta, true);
	lv_textarea_set_password_mode(s.ta, true);
	lv_textarea_set_max_length(s.ta, PSK_MAX);
	style_text(s.ta, type_body, ROLE_TEXT);
	style_bg(s.ta, ROLE_SURFACE);
	lv_obj_set_style_radius(s.ta, FIELD_R, 0);
	lv_obj_set_style_border_width(s.ta, 0, 0);
	lv_obj_set_style_border_width(s.ta, 0, LV_STATE_FOCUSED);
	lv_obj_set_style_outline_width(s.ta, 0, LV_STATE_FOCUS_KEY);
	lv_obj_set_style_pad_left(s.ta, FIELD_PAD, 0);
	lv_obj_set_style_pad_right(s.ta, EYE_W, 0);
	lv_obj_set_style_pad_ver(s.ta, (FIELD_H - lv_font_get_line_height(type_body)) / 2, 0);
	lv_obj_set_scrollbar_mode(s.ta, LV_SCROLLBAR_MODE_OFF);
	style_apply(s.ta, PROP_BORDER, ROLE_ACCENT, LV_PART_CURSOR | LV_STATE_FOCUSED);
	lv_obj_set_style_border_width(s.ta, 2, LV_PART_CURSOR | LV_STATE_FOCUSED);
	/* A steady cursor: a blinking one is an endless animation, which keeps the main loop waking. */
	lv_obj_set_style_anim_duration(s.ta, 0, LV_PART_CURSOR | LV_STATE_FOCUSED);
	lv_obj_remove_flag(s.ta, LV_OBJ_FLAG_SCROLL_ON_FOCUS);
	lv_obj_add_event_cb(s.ta, on_changed, LV_EVENT_VALUE_CHANGED, NULL);

	lv_obj_t *eye = lv_obj_create(root);
	lv_obj_remove_style_all(eye);
	lv_obj_set_pos(eye, FIELD_X + FIELD_W - EYE_W, FIELD_Y);
	lv_obj_set_size(eye, EYE_W, FIELD_H);
	lv_obj_remove_flag(eye, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(eye, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(eye, on_eye, LV_EVENT_CLICKED, NULL);
	s.eye_label = lv_label_create(eye);
	style_text(s.eye_label, type_secondary, ROLE_TEXT_DIM);
	lv_label_set_text(s.eye_label, tr("Show"));
	lv_obj_center(s.eye_label);

	s.message = kit_label(root, type_secondary, ROLE_TEXT_DIM, FIELD_W - 2 * (MESSAGE_X - FIELD_X));
	lv_obj_set_pos(s.message, MESSAGE_X, MESSAGE_Y);

	s.kb = keyboard_create(root, s.ta, tr("Join"), on_join, NULL);
	keyboard_show(s.kb, false);
	s.fresh = true;
	nav_register(SCR_WIFI_JOIN, &s.scr);
}
