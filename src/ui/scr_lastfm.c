#include "src/ui/scr_lastfm.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "src/core/lang.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/kit.h"
#include "src/ui/nav.h"
#include "src/ui/setfind.h"
#include "src/ui/sheet.h"
#include "src/ui/style.h"
#include "src/ui/theme.h"
#include "src/ui/ui.h"

/* The grouped look of Settings (scr_settings.c). */
#define ROOT_H (800 - KIT_STATUS_H)
#define GROUP_GAP 16 /* from a card to the next one */
#define CARD_W 448   /* kit_card_group's width */
#define VALUE_GAP 10 /* between a row's name and its value */
#define SWITCH_W 64  /* kit_switch's width */

typedef struct {
	lv_obj_t *obj, *name, *line, *value;
} row_t;

static struct {
	nav_screen_t scr;
	lv_obj_t *col; /* the scrolling column */
	lv_obj_t *needs_card, *out_card, *acct_card, *gap, *act_card, *auto_sw;
	row_t sign_in, account, waiting, last, rejected, auto_send, send, clear, clear_rejected, sign_out;
	lv_obj_t *old, *future, *metadata, *full, *unknown, *hint;
	ui_lastfm_t st;
} s;

/* Setting a label lays the page out, so it is set only when the text is new. */
static void set_text(lv_obj_t *l, const char *text) {
	if (strcmp(lv_label_get_text(l), text) != 0) lv_label_set_text(l, text);
}

static void read_state(void) {
	const ui_actions_t *a = ui_actions();
	memset(&s.st, 0, sizeof s.st);
	if (a && a->lastfm_state) a->lastfm_state(&s.st);
}

/* The rows that do something, for the settings search; the others only tell. */
enum { F_SIGN_IN, F_SIGN_IN_AGAIN, F_AUTO, F_SEND, F_CLEAR, F_CLEAR_REJECTED, F_SIGN_OUT };

/* Whether such a row is there and can be used, by s.st. */
static bool there(int id) {
	const ui_lastfm_t *st = &s.st;
	if (!st->available) return false;
	if (!st->signed_in) return id == F_SIGN_IN;
	switch (id) {
	case F_SIGN_IN: return false;
	case F_SIGN_IN_AGAIN: return st->stale;
	case F_SEND: return st->waiting > 0 && !st->sending && !st->stale;
	case F_CLEAR: return st->waiting > 0 && !st->sending;
	case F_CLEAR_REJECTED: return st->rejected > 0;
	default: return true;
	}
}

/* A row of a card: the name as wide as its text; with a value, the rest of the width is its, at the right; with a
 * caret, the caret is there instead. */
static row_t make_row(lv_obj_t *card, const char *name, bool last, bool value, bool caret, lv_event_cb_t tap) {
	row_t r = {.obj = kit_setting_row(card, name, last)};
	r.name = lv_obj_get_child(r.obj, 0);
	r.line = lv_obj_get_child(r.obj, 1);
	if (tap) lv_obj_add_event_cb(r.obj, tap, LV_EVENT_CLICKED, NULL);
	else lv_obj_remove_flag(r.obj, LV_OBJ_FLAG_CLICKABLE);
	if (value) {
		int32_t nw = lv_text_get_width(name, (uint32_t)strlen(name), type_body, 0);
		lv_obj_set_width(r.name, nw);
		r.value = kit_label(r.obj, type_secondary, ROLE_TEXT_DIM, CARD_W - 2 * KIT_MARGIN - nw - VALUE_GAP);
		lv_obj_set_style_text_align(r.value, LV_TEXT_ALIGN_RIGHT, 0);
		lv_obj_align(r.value, LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
	}
	if (caret) {
		lv_obj_t *c = kit_icon(r.obj, &icons_r24, ICON_CARET_RIGHT, ROLE_TEXT_FAINT);
		lv_obj_align(c, LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
	}
	return r;
}

/* "Today 14:02", or the date. */
static void when_text(int64_t t, char *out, size_t cap) {
	time_t at = (time_t)t, now = time(NULL);
	struct tm a, n;
	out[0] = '\0';
	if (!localtime_r(&at, &a) || !localtime_r(&now, &n)) return;
	if (a.tm_year == n.tm_year && a.tm_yday == n.tm_yday) /* TR: hour and minute, 24-hour: "Today 14:02". */
		snprintf(out, cap, tr("Today %1$02d:%2$02d"), a.tm_hour, a.tm_min);
	else strftime(out, cap, "%Y-%m-%d", &a);
}

static lv_obj_t *note(lv_obj_t *col) {
	lv_obj_t *l = kit_label(col, type_secondary, ROLE_TEXT_DIM, CARD_W - 2 * KIT_MARGIN);
	lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
	lv_obj_set_height(l, LV_SIZE_CONTENT);
	lv_obj_set_style_margin_top(l, 8, 0);
	return l;
}

static void reason(lv_obj_t *label, int count, const char *name) {
	lv_obj_set_flag(label, LV_OBJ_FLAG_HIDDEN, count <= 0);
	if (count <= 0) return;
	char text[256];
	snprintf(text, sizeof text, tr("%1$s (%2$d)"), name, count);
	set_text(label, text);
}

static void refresh(void) {
	read_state();
	const ui_lastfm_t *st = &s.st;
	bool in = st->available && st->signed_in;
	lv_obj_set_flag(s.needs_card, LV_OBJ_FLAG_HIDDEN, st->available);
	lv_obj_set_flag(s.out_card, LV_OBJ_FLAG_HIDDEN, !st->available || in);
	lv_obj_set_flag(s.acct_card, LV_OBJ_FLAG_HIDDEN, !in);
	lv_obj_set_flag(s.gap, LV_OBJ_FLAG_HIDDEN, !in);
	lv_obj_set_flag(s.act_card, LV_OBJ_FLAG_HIDDEN, !in);
	int unknown = st->rejected - st->too_old - st->future - st->metadata - st->queue_full;
	reason(s.old, in ? st->too_old : 0, tr("More than 14 days old"));
	reason(s.future, in ? st->future : 0, tr("Play time in the future"));
	reason(s.metadata, in ? st->metadata : 0, tr("Track details rejected"));
	reason(s.full, in ? st->queue_full : 0, tr("Queue full"));
	reason(s.unknown, in ? unknown : 0, tr("Reason unavailable"));
	lv_obj_set_flag(s.hint, LV_OBJ_FLAG_HIDDEN, !in || (st->too_old <= 0 && unknown <= 0));
	if (!in) return;

	set_text(s.account.value, st->stale ? tr("Sign in again") : st->user);
	style_text(s.account.value, NULL, st->stale ? ROLE_ACCENT : ROLE_TEXT_DIM);
	lv_obj_set_flag(s.account.obj, LV_OBJ_FLAG_CLICKABLE, st->stale); /* else it only says who */
	char text[64];
	snprintf(text, sizeof text, "%zu", st->waiting);
	set_text(s.waiting.value, text);
	if (st->problem[0]) {
		set_text(s.last.value, st->problem);
	} else if (st->last_sent > 0) {
		when_text(st->last_sent, text, sizeof text);
		set_text(s.last.value, text);
	} else {
		set_text(s.last.value, tr("Not yet"));
	}
	bool rejected = st->rejected > 0;
	snprintf(text, sizeof text, trn("%d play", "%d plays", (long)st->rejected), st->rejected);
	set_text(s.rejected.value, text);
	lv_obj_set_flag(s.rejected.obj, LV_OBJ_FLAG_HIDDEN, !rejected);
	lv_obj_set_flag(s.clear_rejected.obj, LV_OBJ_FLAG_HIDDEN, !rejected);
	lv_obj_set_flag(s.last.line, LV_OBJ_FLAG_HIDDEN, !rejected); /* the card's last row has no hairline */
	set_text(s.send.name, st->sending ? tr("Sending\xe2\x80\xa6") : tr("Send now"));
	bool can_send = there(F_SEND);
	style_text(s.send.name, NULL, can_send || st->sending ? ROLE_TEXT : ROLE_TEXT_FAINT);
	lv_obj_set_flag(s.send.obj, LV_OBJ_FLAG_CLICKABLE, can_send);
	lv_obj_set_state(s.auto_sw, LV_STATE_CHECKED, st->auto_send);
	bool can_clear = there(F_CLEAR);
	style_text(s.clear.name, NULL, can_clear ? ROLE_REMOVE_TEXT : ROLE_TEXT_FAINT);
	lv_obj_set_flag(s.clear.obj, LV_OBJ_FLAG_CLICKABLE, can_clear);
}

static void on_sign_in(lv_event_t *e) {
	(void)e;
	nav_go(SCR_LASTFM_SIGNIN, 0);
}

static void on_account(lv_event_t *e) {
	(void)e;
	read_state();
	if (s.st.stale) nav_go(SCR_LASTFM_SIGNIN, 0);
}

static void on_send(lv_event_t *e) {
	(void)e;
	read_state();
	const ui_actions_t *a = ui_actions();
	if (s.st.waiting > 0 && !s.st.sending && !s.st.stale && a && a->lastfm_send_now) a->lastfm_send_now();
}

static void on_auto(lv_event_t *e) {
	(void)e;
	read_state();
	const ui_actions_t *a = ui_actions();
	if (a && a->lastfm_set_auto) a->lastfm_set_auto(!s.st.auto_send);
}

static void clear_chosen(void *ud, int choice) {
	(void)ud;
	const ui_actions_t *a = ui_actions();
	if (choice == 0 && a && a->lastfm_clear) a->lastfm_clear();
}

/* Asks first: the plays go for good. */
static void on_clear(lv_event_t *e) {
	(void)e;
	read_state();
	const ui_actions_t *a = ui_actions();
	if (s.st.waiting == 0 || s.st.sending || !a || !a->lastfm_clear) return;
	char body[192];
	snprintf(body, sizeof body, trn("Discard the %zu scrobble that hasn't been sent?",
		"Discard the %zu scrobbles that haven't been sent?", (long)s.st.waiting), s.st.waiting);
	sheet_set_body(body);
	sheet_open_confirm("Last.fm", tr("Discard"), true, clear_chosen, NULL);
}

/* Only a count: it does not ask. */
static void on_clear_rejected(lv_event_t *e) {
	(void)e;
	const ui_actions_t *a = ui_actions();
	if (!a || !a->lastfm_clear_rejected) return;
	a->lastfm_clear_rejected();
	lv_obj_update_layout(s.col); /* the page is shorter now: not left scrolled past its end */
	lv_obj_readjust_scroll(s.col, LV_ANIM_ON);
}

static void out_chosen(void *ud, int choice) {
	(void)ud;
	const ui_actions_t *a = ui_actions();
	if (choice == 0 && a && a->lastfm_sign_out) a->lastfm_sign_out();
}

static void on_sign_out(lv_event_t *e) {
	(void)e;
	read_state();
	const ui_actions_t *a = ui_actions();
	if (!a || !a->lastfm_sign_out) return;
	if (s.st.waiting == 0) {
		a->lastfm_sign_out();
		return;
	}
	char body[192];
	snprintf(body, sizeof body, trn("%zu scrobble hasn't been sent. Sign out and discard it?",
		"%zu scrobbles haven't been sent. Sign out and discard them?", (long)s.st.waiting), s.st.waiting);
	sheet_set_body(body);
	sheet_open_confirm("Last.fm", tr("Sign out"), true, out_chosen, NULL);
}

static void page_show(intptr_t arg, int32_t scroll_y) {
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

void lastfm_page_create(void) {
	lv_obj_t *root = nav_make_root();
	s.scr = (nav_screen_t){.root = root, .show = page_show, .scroll_y = scroll_y, .grouped = true};
	style_bg(root, ROLE_BG_GROUPED);
	lv_obj_t *header = nav_header(root, "Last.fm", true);
	setfind_page(&(setfind_page_t){.page = SCR_LASTFM, .title = "Last.fm", .there = there, .read = read_state});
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
	kit_large_title(spacer(col, KIT_LARGE_TITLE_H), "Last.fm", 0);

	s.needs_card = kit_card_group(col);
	lv_obj_t *r = kit_setting_row(s.needs_card, tr("Last.fm needs the card"), true);
	lv_obj_remove_flag(r, LV_OBJ_FLAG_CLICKABLE);
	style_text(lv_obj_get_child(r, 0), NULL, ROLE_TEXT_DIM);

	s.out_card = kit_card_group(col);
	s.sign_in = make_row(s.out_card, tr("Sign in"), true, false, true, on_sign_in);

	s.acct_card = kit_card_group(col);
	s.account = make_row(s.acct_card, tr("Account"), false, true, false, on_account);
	s.waiting = make_row(s.acct_card, tr("Scrobbles to send"), false, true, false, NULL);
	s.last = make_row(s.acct_card, tr("Last sent"), false, true, false, NULL);
	s.rejected = make_row(s.acct_card, tr("Not accepted"), true, true, false, NULL);
	s.old = note(col);
	s.future = note(col);
	s.metadata = note(col);
	s.full = note(col);
	s.unknown = note(col);
	s.hint = note(col);
	lv_label_set_text(s.hint, tr("Last.fm only accepts plays from the past 14 days. Send weekly over Wi-Fi to avoid losing scrobbles."));
	s.gap = spacer(col, GROUP_GAP);
	s.act_card = kit_card_group(col);
	s.auto_send = make_row(s.act_card, tr("Send automatically"), false, false, false, on_auto);
	lv_obj_set_width(s.auto_send.name, CARD_W - 2 * KIT_MARGIN - SWITCH_W - VALUE_GAP);
	s.auto_sw = kit_switch(s.auto_send.obj);
	lv_obj_remove_flag(s.auto_sw, LV_OBJ_FLAG_CLICKABLE); /* the row takes the tap */
	lv_obj_align(s.auto_sw, LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
	s.send = make_row(s.act_card, tr("Send now"), false, false, false, on_send);
	s.clear = make_row(s.act_card, tr("Clear scrobbles to send"), false, false, false, on_clear);
	/* TR: a button: sets the number of plays Last.fm did not accept back to none */
	s.clear_rejected = make_row(s.act_card, tr("Clear not accepted count"), false, false, false, on_clear_rejected);
	s.sign_out = make_row(s.act_card, tr("Sign out"), true, false, false, on_sign_out);
	style_text(s.sign_out.name, NULL, ROLE_REMOVE_TEXT);
	const struct {
		int id;
		const row_t *row;
		const char *name, *words;
	} found[] = {
		{F_SIGN_IN, &s.sign_in, tr("Sign in"), SET_WORDS("log in, login, account, connect")},
		{F_SIGN_IN_AGAIN, &s.account, tr("Sign in again"), SET_WORDS("log in, login, account, connect")}, {F_AUTO, &s.auto_send, tr("Send automatically"), SET_WORDS("scrobble, scrobbling, upload")},
		{F_SEND, &s.send, tr("Send now"), SET_WORDS("scrobble, upload, submit")}, {F_CLEAR, &s.clear, tr("Clear scrobbles to send"), SET_WORDS("delete, discard")},
		{F_CLEAR_REJECTED, &s.clear_rejected, tr("Clear not accepted count"), NULL}, {F_SIGN_OUT, &s.sign_out, tr("Sign out"), SET_WORDS("log out, logout, account, disconnect")},
	};
	for (size_t i = 0; i < sizeof found / sizeof found[0]; i++)
		setfind_add(&(setfind_row_t){.page = SCR_LASTFM, .id = found[i].id, .name = found[i].name, .words = found[i].words, .row = found[i].row->obj,
									 .opens = found[i].id <= F_SIGN_IN_AGAIN ? SCR_LASTFM_SIGNIN : 0});
	nav_register(SCR_LASTFM, &s.scr);
}

void lastfm_page_changed(void) {
	if (s.scr.root && !lv_obj_has_flag(s.scr.root, LV_OBJ_FLAG_HIDDEN)) refresh();
}
