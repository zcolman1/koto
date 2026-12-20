#include "src/ui/scr_lastfm_signin.h"

#include <stdio.h>
#include <string.h>

#include "src/core/lang.h"
#include "src/ui/keyboard.h"
#include "src/ui/kit.h"
#include "src/ui/nav.h"
#include "src/ui/style.h"
#include "src/ui/theme.h"
#include "src/ui/ui.h"

/* In the root's coordinates, as scr_wifijoin.c's: the bar, the title's block, the field and the message line; the
 * keyboard takes the screen's bottom 330 px. */
#define TITLE_Y KIT_TOPBAR_H
#define TITLE_H 64
#define FIELD_X 16
#define FIELD_Y (TITLE_Y + TITLE_H + 8)
#define FIELD_W 448
#define FIELD_H 64
#define FIELD_R 14
#define FIELD_PAD 18
#define MESSAGE_X 28
#define MESSAGE_Y (FIELD_Y + FIELD_H + 10)
#define USER_MAX 63
#define PASS_MAX 127

static struct {
	nav_screen_t scr;
	lv_obj_t *title, *ta, *message;
	keyboard_t *kb;
	char user[USER_MAX + 1];
	bool password; /* the second step */
	bool waiting;  /* a sign-in is out: its end is this page's to show */
} s;

static void set_message(const char *text, role_t role) {
	style_text(s.message, NULL, role);
	lv_label_set_text(s.message, text);
}

static bool signing_in(void) {
	const ui_actions_t *a = ui_actions();
	ui_lastfm_t st = {0};
	if (a && a->lastfm_state) a->lastfm_state(&st);
	return st.signing_in;
}

static void sync_action(void) {
	keyboard_set_action_enabled(s.kb, lv_textarea_get_text(s.ta)[0] != '\0' && !(s.password && signing_in()));
}

/* The step's field: the username in the clear, the password in dots. */
static void set_step(bool password) {
	s.password = password;
	lv_textarea_set_text(s.ta, "");
	lv_textarea_set_password_mode(s.ta, password);
	lv_textarea_set_max_length(s.ta, password ? PASS_MAX : USER_MAX);
	lv_label_set_text(s.title, password ? tr("Last.fm password") : tr("Last.fm username"));
	keyboard_set_action_label(s.kb, password ? tr("Sign in") : tr("Next"));
	if (!password) lv_textarea_set_text(s.ta, s.user);
	keyboard_set_page(s.kb, KBD_PAGE_LETTERS);
	sync_action();
}

/* "Signing in…" while the job runs; when it ends the page goes back, or says why not. */
static void sync(void) {
	const ui_actions_t *a = ui_actions();
	ui_lastfm_t st = {0};
	if (a && a->lastfm_state) a->lastfm_state(&st);
	if (st.signing_in) {
		set_message(tr("Signing in\xe2\x80\xa6"), ROLE_TEXT_DIM);
	} else if (s.waiting) {
		s.waiting = false;
		if (st.signed_in && !st.stale) {
			set_message("", ROLE_TEXT_DIM);
			s.password = false; /* nav_back asks up first: this is the page's end, not a step back */
			if (nav_current_id() == SCR_LASTFM_SIGNIN) nav_back();
			return;
		}
		set_message(st.signin_msg[0] ? st.signin_msg : tr("Couldn't reach Last.fm"), ROLE_HEART);
	}
	sync_action();
}

static void on_changed(lv_event_t *e) {
	(void)e;
	sync_action();
}

static void on_action(void *ud) {
	(void)ud;
	const char *text = lv_textarea_get_text(s.ta);
	if (!text[0]) return;
	if (!s.password) {
		snprintf(s.user, sizeof s.user, "%s", text);
		set_message("", ROLE_TEXT_DIM);
		set_step(true);
		return;
	}
	if (signing_in()) return;
	const ui_actions_t *a = ui_actions();
	if (!a || !a->lastfm_sign_in) return;
	s.waiting = true;
	a->lastfm_sign_in(s.user, text); /* the state may change inside this call */
	lv_textarea_set_text(s.ta, "");
	sync();
}

/* Back from the password goes to the username. */
static bool up(void) {
	if (!s.password) return false;
	set_message("", ROLE_TEXT_DIM);
	set_step(false);
	return true;
}

static bool owns_touch(int32_t x, int32_t y) {
	return keyboard_owns_touch(s.kb, x, y);
}

static void show(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	(void)scroll_y;
	s.waiting = signing_in(); /* one started on an earlier visit still ends here; one that ended while away is not shown */
	keyboard_show(s.kb, true);
	lv_obj_add_state(s.ta, LV_STATE_FOCUSED);
	sync();
}

/* Leaving: the keyboard goes down (the next page has the mini player) and nothing typed is kept. */
static void hide(void) {
	keyboard_show(s.kb, false);
	lv_obj_remove_state(s.ta, LV_STATE_FOCUSED);
	s.user[0] = '\0';
	set_message("", ROLE_TEXT_DIM);
	set_step(false);
}

static int32_t no_scroll(void) {
	return 0;
}

void lastfm_signin_changed(void) {
	if (s.scr.root && !lv_obj_has_flag(s.scr.root, LV_OBJ_FLAG_HIDDEN)) sync();
}

void lastfm_signin_create(void) {
	lv_obj_t *root = nav_make_root();
	s.scr = (nav_screen_t){.root = root, .show = show, .scroll_y = no_scroll, .hide = hide, .up = up, .owns_touch = owns_touch};
	lv_obj_t *header = nav_header(root, tr("Sign in"), true);
	nav_header_set_large_title(header, true); /* the step is the page's own title, below */

	s.title = kit_label(root, type_title, ROLE_TEXT, 480 - 2 * KIT_MARGIN);
	lv_obj_set_pos(s.title, KIT_MARGIN, TITLE_Y + (TITLE_H - lv_font_get_line_height(type_title)) / 2);

	/* The field: surface, a steady cursor (a blinking one keeps the main loop waking). */
	s.ta = lv_textarea_create(root);
	lv_obj_set_pos(s.ta, FIELD_X, FIELD_Y);
	lv_obj_set_size(s.ta, FIELD_W, FIELD_H);
	lv_textarea_set_one_line(s.ta, true);
	lv_textarea_set_password_show_time(s.ta, 0); /* no last character shown before it turns to a dot */
	style_text(s.ta, type_body, ROLE_TEXT);
	style_bg(s.ta, ROLE_SURFACE);
	lv_obj_set_style_radius(s.ta, FIELD_R, 0);
	lv_obj_set_style_border_width(s.ta, 0, 0);
	lv_obj_set_style_border_width(s.ta, 0, LV_STATE_FOCUSED);
	lv_obj_set_style_outline_width(s.ta, 0, LV_STATE_FOCUS_KEY);
	lv_obj_set_style_pad_hor(s.ta, FIELD_PAD, 0);
	lv_obj_set_style_pad_ver(s.ta, (FIELD_H - lv_font_get_line_height(type_body)) / 2, 0);
	lv_obj_set_scrollbar_mode(s.ta, LV_SCROLLBAR_MODE_OFF);
	style_apply(s.ta, PROP_BORDER, ROLE_ACCENT, LV_PART_CURSOR | LV_STATE_FOCUSED);
	lv_obj_set_style_border_width(s.ta, 2, LV_PART_CURSOR | LV_STATE_FOCUSED);
	lv_obj_set_style_anim_duration(s.ta, 0, LV_PART_CURSOR | LV_STATE_FOCUSED);
	lv_obj_remove_flag(s.ta, LV_OBJ_FLAG_SCROLL_ON_FOCUS);
	lv_obj_add_event_cb(s.ta, on_changed, LV_EVENT_VALUE_CHANGED, NULL);

	s.message = kit_label(root, type_secondary, ROLE_TEXT_DIM, FIELD_W - 2 * (MESSAGE_X - FIELD_X));
	lv_obj_set_pos(s.message, MESSAGE_X, MESSAGE_Y);

	s.kb = keyboard_create(root, s.ta, tr("Next"), on_action, NULL);
	keyboard_show(s.kb, false);
	set_step(false);
	nav_register(SCR_LASTFM_SIGNIN, &s.scr);
}
