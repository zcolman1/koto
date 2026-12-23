#include "src/ui/scr_btdevice.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "src/core/lang.h"
#include "src/core/utf8.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/keyboard.h"
#include "src/ui/kit.h"
#include "src/ui/nav.h"
#include "src/ui/sheet.h"
#include "src/ui/style.h"
#include "src/ui/theme.h"
#include "src/ui/ui.h"

/* The grouped look of the Bluetooth page (scr_bluetooth.c). */
#define ROOT_H (800 - KIT_STATUS_H)
#define GROUP_H 48
#define LABEL_GAP 8
#define LABEL_X 40
#define GROUP_GAP 16
#define CARD_W 448
#define VALUE_GAP 10
#define VALUE_MAX 260 /* "Connected · AAC", an address, a name */
#define DEVICES_MAX 32
#define PARTS_H 112   /* the battery parts' row: a caption over a level */
#define BT_NAME_MAX 63   /* ui_bt_device_t.name holds 63 bytes */
#define SENDERS_MAX 8 /* rows of Paired devices */

/* The rename screen's field, as the Files namer's (scr_filename.c). */
#define FIELD_X KIT_MARGIN
#define FIELD_Y (KIT_TOPBAR_H + 16)
#define FIELD_W (480 - 2 * KIT_MARGIN)
#define FIELD_H 64
#define TEXT_X (KIT_MARGIN + 12)
#define NOTE_Y (FIELD_Y + FIELD_H + 10)

typedef struct {
	lv_obj_t *cell, *caption, *level, *bolt;
} part_t;

static struct {
	nav_screen_t page, rename;
	lv_obj_t *header, *title, *col;
	lv_obj_t *bat_band, *bat_card, *parts_row, *bat_row, *bat_value;
	part_t parts[3];
	lv_obj_t *status_row, *status_line, *action_row, *codec_row, *codec_value;
	lv_obj_t *name_row, *name_value, *addr_row, *addr_value, *name_caret;
	lv_obj_t *forget_gap, *forget_card;
	char addr[18];
	ui_bt_device_t dev; /* the latest record of addr (name "" until seen) */
	bool seen;          /* in the list since this page was shown */
	bool leaving;       /* gone from the list: going back */
	ui_bt_state_t st;
	/* Rename */
	lv_obj_t *ta;
	keyboard_t *kb;
	/* Paired devices (the senders) */
	nav_screen_t senders;
	lv_obj_t *none, *rows[SENDERS_MAX];
	char row_addr[SENDERS_MAX][18];
} s;

static bool same(const char *a, const char *b) {
	return a[0] && b[0] && strcasecmp(a, b) == 0;
}

static void set_text(lv_obj_t *l, const char *text) {
	if (strcmp(lv_label_get_text(l), text) != 0) lv_label_set_text(l, text);
}

static const char *shown_name(void) {
	return s.dev.name[0] ? s.dev.name : s.addr;
}

/* bt_state and addr's record; true when the list has it. *listed: the list has any device (it is empty while the
 * stack is down, which it is not while Bluetooth DAC runs with Bluetooth off). */
static bool read_bt(bool *listed) {
	const ui_actions_t *a = ui_actions();
	memset(&s.st, 0, sizeof s.st);
	if (a && a->bt_state) a->bt_state(&s.st);
	ui_bt_device_t d[DEVICES_MAX];
	size_t n = a && a->bt_devices ? a->bt_devices(d, DEVICES_MAX) : 0;
	*listed = n > 0;
	for (size_t i = 0; i < n; i++) {
		if (!same(d[i].addr, s.addr)) continue;
		s.dev = d[i];
		return true;
	}
	return false;
}

/* ---- the parts ------------------------------------------------------------- */

static lv_obj_t *spacer(lv_obj_t *col, int32_t h) {
	lv_obj_t *g = lv_obj_create(col);
	lv_obj_remove_style_all(g);
	lv_obj_set_size(g, 480, h);
	lv_obj_remove_flag(g, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	return g;
}

static lv_obj_t *band(lv_obj_t *col, const char *name) {
	lv_obj_t *g = spacer(col, GROUP_H);
	kit_section_label(g, name, LABEL_X, GROUP_H - lv_font_get_line_height(type_caption) - LABEL_GAP);
	return g;
}

/* A row's value at its right (dim, cut with dots), right_w from the edge. */
static lv_obj_t *row_value(lv_obj_t *row, int32_t right) {
	lv_obj_t *v = kit_label(row, type_secondary, ROLE_TEXT_DIM, VALUE_MAX);
	lv_obj_set_style_text_align(v, LV_TEXT_ALIGN_RIGHT, 0);
	lv_obj_align(v, LV_ALIGN_RIGHT_MID, -right, 0);
	return v;
}

/* The row's name as wide as what its value leaves. */
static void fit_name(lv_obj_t *row, lv_obj_t *value, int32_t right) {
	const char *t = lv_label_get_text(value);
	int32_t w = t[0] ? lv_text_get_width(t, (uint32_t)strlen(t), type_secondary, 0) : 0;
	if (w > VALUE_MAX) w = VALUE_MAX;
	lv_obj_set_width(lv_obj_get_child(row, 0), CARD_W - 2 * KIT_MARGIN - right - (w ? w + VALUE_GAP : 0));
}

static void make_part(part_t *p, lv_obj_t *row, int i, const char *caption) {
	int32_t w = CARD_W / 3;
	p->cell = lv_obj_create(row);
	lv_obj_remove_style_all(p->cell);
	lv_obj_set_size(p->cell, w, PARTS_H);
	lv_obj_set_pos(p->cell, i * w, 0);
	lv_obj_remove_flag(p->cell, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	int32_t cap_h = lv_font_get_line_height(type_secondary), lvl_h = lv_font_get_line_height(type_title);
	int32_t top = (PARTS_H - cap_h - 6 - lvl_h) / 2;
	p->caption = kit_label(p->cell, type_secondary, ROLE_TEXT_DIM, w);
	lv_obj_set_style_text_align(p->caption, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_set_pos(p->caption, 0, top);
	lv_label_set_text(p->caption, caption);
	p->level = lv_label_create(p->cell);
	style_text(p->level, type_title, ROLE_TEXT);
	lv_label_set_text(p->level, "");
	lv_obj_set_y(p->level, top + cap_h + 6);
	p->bolt = kit_icon(p->cell, &icons_r24, ICON_LIGHTNING, ROLE_BAT_OK);
	lv_obj_add_flag(p->bolt, LV_OBJ_FLAG_HIDDEN);
}

/* A part's level centred in its cell, the bolt after it while it charges. */
static void bind_part(part_t *p, int level, bool charging) {
	char t[16];
	if (level >= 0) snprintf(t, sizeof t, "%d%%", level);
	else snprintf(t, sizeof t, "\xe2\x80\x93");
	set_text(p->level, t);
	charging = charging && level >= 0;
	int32_t w = lv_text_get_width(t, (uint32_t)strlen(t), type_title, 0);
	int32_t bw = charging ? lv_text_get_width(ICON_LIGHTNING, (uint32_t)strlen(ICON_LIGHTNING), &icons_r24, 0) + 4 : 0;
	int32_t x = (CARD_W / 3 - w - bw) / 2;
	lv_obj_set_x(p->level, x);
	style_text(p->level, type_title, level >= 0 ? ROLE_TEXT : ROLE_TEXT_FAINT);
	lv_obj_set_flag(p->bolt, LV_OBJ_FLAG_HIDDEN, !charging);
	if (charging) {
		lv_obj_update_layout(p->level);
		lv_obj_set_pos(p->bolt, x + w + 4,
					   lv_obj_get_y(p->level) + (lv_font_get_line_height(type_title) - lv_font_get_line_height(&icons_r24)) / 2);
	}
}

/* ---- the page -------------------------------------------------------------- */

static void go_back_async(void *ud) {
	(void)ud;
	if (nav_current_id() != SCR_BT_DEVICE) return;
	if (sheet_is_open()) sheet_close(); /* else Back would only close it */
	nav_back();
	nav_drop_forward();
	if (nav_current_id() == SCR_BT_DEVICE) s.leaving = false; /* still here: the next refresh tries again */
}

static void refresh(void) {
	bool listed;
	bool found = read_bt(&listed);
	bool up = s.st.on && !s.st.starting; /* Bluetooth for headphones: Connect */
	if (found) s.seen = true;
	else if (listed && !s.leaving) { /* the stack is up without it (forgotten): the page has nothing to show */
		s.leaving = true;
		lv_async_call(go_back_async, NULL);
	}
	nav_header_set_title(s.header, shown_name());
	set_text(s.title, shown_name());

	/* Battery: the parts when the device gives them, else one level. */
	const ui_bt_device_t *d = &s.dev;
	bool parts = found && (d->bat_left >= 0 || d->bat_right >= 0 || d->bat_case >= 0);
	bool one = found && !parts && d->battery >= 0;
	if (parts) {
		bind_part(&s.parts[0], d->bat_left, d->chg_left);
		bind_part(&s.parts[1], d->bat_right, d->chg_right);
		bind_part(&s.parts[2], d->bat_case, d->chg_case);
	}
	if (one) {
		char t[16];
		snprintf(t, sizeof t, "%d%%", d->battery);
		set_text(s.bat_value, t);
	}
	lv_obj_set_flag(s.parts_row, LV_OBJ_FLAG_HIDDEN, !parts);
	lv_obj_set_flag(s.bat_row, LV_OBJ_FLAG_HIDDEN, !one);
	lv_obj_set_flag(s.bat_band, LV_OBJ_FLAG_HIDDEN, !parts); /* one level: its row says Battery */
	lv_obj_set_flag(s.bat_card, LV_OBJ_FLAG_HIDDEN, !parts && !one);

	/* The status and its action. */
	bool connecting = same(s.st.pending, s.addr);
	bool audio = s.st.audio && same(s.st.addr, s.addr);
	bool linked = found && d->connected;
	bool codec = found && audio && d->ncodecs > 1; /* a choice: the Codec row says which, not the status */
	char line[96];
	if (!found) snprintf(line, sizeof line, "%s", s.st.starting ? tr("Turning on\xe2\x80\xa6") : tr("Bluetooth is off"));
	else if (connecting) snprintf(line, sizeof line, "%s", tr("Connecting\xe2\x80\xa6"));
	/* TR: %s is the audio codec's name: "Connected · AAC". */
	else if (audio && s.st.codec[0] && !codec) snprintf(line, sizeof line, tr("Connected \xc2\xb7 %s"), s.st.codec);
	else if (audio || linked) snprintf(line, sizeof line, "%s", tr("Connected"));
	else snprintf(line, sizeof line, "%s", tr("Not connected"));
	set_text(lv_obj_get_child(s.status_row, 0), line);
	const char *action = !found						   ? NULL
						 : connecting || audio || linked ? tr("Disconnect")
						 : d->sender || !up			   ? NULL
														 : tr("Connect");
	if (codec) {
		set_text(s.codec_value, s.st.codec);
		fit_name(s.codec_row, s.codec_value, KIT_MARGIN + 24 + VALUE_GAP);
	}
	lv_obj_set_flag(s.codec_row, LV_OBJ_FLAG_HIDDEN, !codec);
	if (action) set_text(lv_obj_get_child(s.action_row, 0), action);
	lv_obj_set_flag(s.action_row, LV_OBJ_FLAG_HIDDEN, !action);
	lv_obj_set_flag(lv_obj_get_child(s.status_row, 1), LV_OBJ_FLAG_HIDDEN, !action && !codec);
	lv_obj_set_flag(lv_obj_get_child(s.codec_row, 1), LV_OBJ_FLAG_HIDDEN, !action);

	/* Name and address; renaming and forgetting need the stack. */
	set_text(s.name_value, shown_name());
	fit_name(s.name_row, s.name_value, KIT_MARGIN + 24 + VALUE_GAP);
	set_text(s.addr_value, s.addr);
	fit_name(s.addr_row, s.addr_value, KIT_MARGIN);
	bool can = found; /* the stack is up */
	if (can) lv_obj_add_flag(s.name_row, LV_OBJ_FLAG_CLICKABLE);
	else lv_obj_remove_flag(s.name_row, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_flag(s.name_caret, LV_OBJ_FLAG_HIDDEN, !can);
	lv_obj_set_flag(s.forget_gap, LV_OBJ_FLAG_HIDDEN, !can);
	lv_obj_set_flag(s.forget_card, LV_OBJ_FLAG_HIDDEN, !can);
}

static void on_action(lv_event_t *e) {
	(void)e;
	const ui_actions_t *a = ui_actions();
	if (!a) return;
	bool connecting = same(s.st.pending, s.addr), audio = s.st.audio && same(s.st.addr, s.addr);
	if (connecting || audio || s.dev.connected) {
		if (a->bt_disconnect) a->bt_disconnect(s.addr);
	} else if (a->bt_connect) {
		a->bt_connect(s.addr);
	}
}

/* ---- the codec sheet ---- */

static char sheet_codecs[6][8]; /* the sheet's rows after Automatic */

static void codec_chosen(void *ud, int choice) {
	(void)ud;
	const ui_actions_t *a = ui_actions();
	if (choice < 0 || choice > 6 || !a || !a->bt_set_codec) return;
	a->bt_set_codec(s.addr, choice == 0 ? "" : sheet_codecs[choice - 1]);
}

static void on_codec(lv_event_t *e) {
	(void)e;
	sheet_row_t rows[7];
	int n = s.dev.ncodecs < 6 ? s.dev.ncodecs : 6;
	rows[0] = (sheet_row_t){.kind = SHEET_ROW_CHECK, .text = tr("Automatic"), .checked = !s.dev.codec_pref[0]};
	for (int i = 0; i < n; i++) {
		snprintf(sheet_codecs[i], sizeof sheet_codecs[i], "%s", s.dev.codecs[i]);
		rows[i + 1] = (sheet_row_t){.kind = SHEET_ROW_CHECK, .text = sheet_codecs[i],
									.checked = strcmp(s.dev.codec_pref, sheet_codecs[i]) == 0};
	}
	sheet_set_body(tr("A change stops the sound for a moment, and is kept for this device."));
	sheet_open_rows(tr("Codec"), rows, (size_t)n + 1, codec_chosen, NULL);
}

static void on_name(lv_event_t *e) {
	(void)e;
	nav_go(SCR_BT_RENAME, 0);
}

static void forget_chosen(void *ud, int choice) {
	(void)ud;
	const ui_actions_t *a = ui_actions();
	if (choice != 0 || !a || !a->bt_forget || !s.addr[0]) return;
	s.leaving = true;
	a->bt_forget(s.addr);
	if (nav_current_id() == SCR_BT_DEVICE) {
		nav_back();
		nav_drop_forward(); /* the device is gone: Forward does not open its page again */
	}
}

static void on_forget(lv_event_t *e) {
	(void)e;
	const sheet_row_t rows[] = {
		{.kind = SHEET_ROW_ACTION, .text = tr("Forget This Device"), .red = true},
		{.kind = SHEET_ROW_ACTION, .text = tr("Cancel")},
	};
	sheet_set_body(tr("You will need to pair it again to use it with the R1."));
	sheet_open_rows(shown_name(), rows, 2, forget_chosen, NULL);
}

static void page_show(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	refresh();
	lv_obj_update_layout(s.col);
	lv_obj_scroll_to_y(s.col, scroll_y, LV_ANIM_OFF); /* the route's own place: another device's page starts at the top */
}

static int32_t page_scroll(void) {
	return lv_obj_get_scroll_y(s.col);
}

static int32_t no_scroll(void) {
	return 0;
}

static void save_state(char *out, size_t cap) {
	snprintf(out, cap, "%s", s.addr);
}

/* The route's address; a new device starts with no record (its name until the list gives it). */
static void restore_state(const char *state) {
	if (!state || same(state, s.addr)) return;
	snprintf(s.addr, sizeof s.addr, "%.17s", state);
	memset(&s.dev, 0, sizeof s.dev);
	s.seen = s.leaving = false;
}

static bool available(intptr_t arg, const char *state) {
	(void)arg;
	return state && strlen(state) == 17;
}

static void page_hide(void) {
	s.seen = false; /* the next show sees it again before a gone counts */
	s.leaving = false;
}

static void make_page(void) {
	s.page = (nav_screen_t){.show = page_show, .scroll_y = page_scroll, .hide = page_hide, .save_state = save_state,
							.restore_state = restore_state, .available = available};
	lv_obj_t *root = nav_make_root();
	s.page.root = root;
	s.page.grouped = true;
	style_bg(root, ROLE_BG_GROUPED);
	s.header = nav_header(root, "", true);
	lv_obj_t *col = s.col = lv_obj_create(root);
	lv_obj_remove_style_all(col);
	lv_obj_set_pos(col, 0, KIT_TOPBAR_H);
	lv_obj_set_size(col, 480, ROOT_H - KIT_TOPBAR_H);
	kit_bottom_inset(col);
	lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(col, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START);
	lv_obj_add_flag(col, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_scroll_dir(col, LV_DIR_VER);
	nav_header_set_large_title(s.header, true);
	nav_header_track(s.header, col);
	s.title = kit_large_title(spacer(col, KIT_LARGE_TITLE_H), "", 0);

	/* Battery: the parts' row, or one level. */
	s.bat_band = band(col, tr("Battery"));
	s.bat_card = kit_card_group(col);
	s.parts_row = lv_obj_create(s.bat_card);
	lv_obj_remove_style_all(s.parts_row);
	lv_obj_set_size(s.parts_row, CARD_W, PARTS_H);
	lv_obj_remove_flag(s.parts_row, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	static const char *const captions[] = {TR_MARK("Left"), TR_MARK("Right"), TR_MARK("Case")};
	for (int i = 0; i < 3; i++) make_part(&s.parts[i], s.parts_row, i, tr(captions[i]));
	s.bat_row = kit_setting_row(s.bat_card, tr("Battery"), true);
	lv_obj_remove_flag(s.bat_row, LV_OBJ_FLAG_CLICKABLE);
	s.bat_value = row_value(s.bat_row, KIT_MARGIN);

	/* The status, and Connect or Disconnect. */
	spacer(col, GROUP_GAP);
	lv_obj_t *card = kit_card_group(col);
	s.status_row = kit_setting_row(card, "", false);
	lv_obj_remove_flag(s.status_row, LV_OBJ_FLAG_CLICKABLE);
	s.codec_row = kit_setting_row(card, tr("Codec"), false); /* the audio device's, when it offers a choice */
	lv_obj_add_event_cb(s.codec_row, on_codec, LV_EVENT_CLICKED, NULL);
	lv_obj_t *caret = kit_icon(s.codec_row, &icons_r24, ICON_CARET_RIGHT, ROLE_TEXT_FAINT);
	lv_obj_align(caret, LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
	s.codec_value = row_value(s.codec_row, KIT_MARGIN + 24 + VALUE_GAP);
	lv_obj_add_flag(s.codec_row, LV_OBJ_FLAG_HIDDEN);
	s.action_row = kit_setting_row(card, "", true);
	style_text(lv_obj_get_child(s.action_row, 0), NULL, ROLE_ACCENT);
	lv_obj_add_event_cb(s.action_row, on_action, LV_EVENT_CLICKED, NULL);

	/* Name and address. */
	spacer(col, GROUP_GAP);
	card = kit_card_group(col);
	s.name_row = kit_setting_row(card, tr("Name"), false);
	lv_obj_add_event_cb(s.name_row, on_name, LV_EVENT_CLICKED, NULL);
	s.name_caret = kit_icon(s.name_row, &icons_r24, ICON_CARET_RIGHT, ROLE_TEXT_FAINT);
	lv_obj_align(s.name_caret, LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
	s.name_value = row_value(s.name_row, KIT_MARGIN + 24 + VALUE_GAP);
	s.addr_row = kit_setting_row(card, tr("Address"), true);
	lv_obj_remove_flag(s.addr_row, LV_OBJ_FLAG_CLICKABLE);
	s.addr_value = row_value(s.addr_row, KIT_MARGIN);

	/* Forget, apart. */
	s.forget_gap = spacer(col, GROUP_GAP);
	s.forget_card = kit_card_group(col);
	lv_obj_t *r = kit_setting_row(s.forget_card, tr("Forget This Device"), true);
	style_text(lv_obj_get_child(r, 0), NULL, ROLE_REMOVE_TEXT);
	lv_obj_add_event_cb(r, on_forget, LV_EVENT_CLICKED, NULL);
	nav_register(SCR_BT_DEVICE, &s.page);
}

/* ---- Rename ---------------------------------------------------------------- */

static void rename_sync(void) {
	keyboard_set_action_enabled(s.kb, strlen(lv_textarea_get_text(s.ta)) <= BT_NAME_MAX);
}

static void on_typed(lv_event_t *e) {
	(void)e;
	rename_sync();
}

/* The field holds at most BT_NAME_MAX bytes (max_length counts characters). */
static void on_insert(lv_event_t *e) {
	const char *add = lv_event_get_param(e);
	if (!add || !add[0]) return;
	if ((add[0] == LV_KEY_DEL || add[0] == LV_KEY_BACKSPACE) && !add[1]) return;
	if (strlen(lv_textarea_get_text(s.ta)) + strlen(add) > BT_NAME_MAX) lv_textarea_set_insert_replace(s.ta, "");
}

static void on_save(void *ud) {
	(void)ud;
	const ui_actions_t *a = ui_actions();
	const char *t = lv_textarea_get_text(s.ta);
	while (*t == ' ') t++;
	char name[BT_NAME_MAX + 1];
	snprintf(name, sizeof name, "%s", t);
	for (size_t n = strlen(name); n && name[n - 1] == ' '; n--) name[n - 1] = '\0';
	if (!a || !a->bt_rename) return;
	if (!a->bt_rename(s.addr, name)) { /* "": the device's own name again */
		ui_toast(tr("Couldn't rename it"));
		return;
	}
	ui_toast(tr("Renamed"));
	nav_back();
}

static bool rename_owns_touch(int32_t x, int32_t y) {
	return keyboard_owns_touch(s.kb, x, y);
}

static void rename_show(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	(void)scroll_y;
	/* The list cuts names at 63 bytes, maybe inside a character: what is left of it goes. */
	char name[sizeof s.dev.name];
	snprintf(name, sizeof name, "%s", s.dev.name);
	for (size_t n = strlen(name); n && !utf8_valid((const uint8_t *)name, n); n--) name[n - 1] = '\0';
	lv_textarea_set_text(s.ta, name);
	keyboard_set_page(s.kb, KBD_PAGE_LETTERS);
	keyboard_show(s.kb, true);
	lv_obj_add_state(s.ta, LV_STATE_FOCUSED);
	rename_sync();
}

static void rename_hide(void) {
	keyboard_show(s.kb, false);
	lv_obj_remove_state(s.ta, LV_STATE_FOCUSED);
}

static bool rename_available(intptr_t arg, const char *state) {
	(void)arg;
	(void)state;
	return s.addr[0] != '\0';
}

static void make_rename(void) {
	lv_obj_t *root = nav_make_root();
	s.rename = (nav_screen_t){.root = root, .show = rename_show, .scroll_y = no_scroll, .hide = rename_hide,
							  .owns_touch = rename_owns_touch, .available = rename_available};
	nav_header(root, tr("Rename"), true);
	s.ta = lv_textarea_create(root);
	lv_obj_set_pos(s.ta, FIELD_X, FIELD_Y);
	lv_obj_set_size(s.ta, FIELD_W, FIELD_H);
	lv_textarea_set_one_line(s.ta, true);
	lv_textarea_set_max_length(s.ta, BT_NAME_MAX); /* characters; on_insert keeps to the bytes */
	style_text(s.ta, type_body, ROLE_TEXT);
	style_bg(s.ta, ROLE_SURFACE);
	lv_obj_set_style_radius(s.ta, 14, 0);
	lv_obj_set_style_border_width(s.ta, 0, 0);
	lv_obj_set_style_border_width(s.ta, 0, LV_STATE_FOCUSED);
	lv_obj_set_style_outline_width(s.ta, 0, LV_STATE_FOCUS_KEY);
	lv_obj_set_style_pad_hor(s.ta, 18, 0);
	lv_obj_set_style_pad_ver(s.ta, (FIELD_H - lv_font_get_line_height(type_body)) / 2, 0);
	lv_obj_set_scrollbar_mode(s.ta, LV_SCROLLBAR_MODE_OFF);
	style_apply(s.ta, PROP_TEXT, ROLE_TEXT_DIM, LV_PART_TEXTAREA_PLACEHOLDER);
	style_apply(s.ta, PROP_BORDER, ROLE_ACCENT, LV_PART_CURSOR | LV_STATE_FOCUSED);
	lv_obj_set_style_border_width(s.ta, 2, LV_PART_CURSOR | LV_STATE_FOCUSED);
	lv_obj_set_style_anim_duration(s.ta, 0, LV_PART_CURSOR | LV_STATE_FOCUSED);
	lv_obj_remove_flag(s.ta, LV_OBJ_FLAG_SCROLL_ON_FOCUS);
	lv_textarea_set_placeholder_text(s.ta, tr("The device's own name"));
	lv_obj_add_event_cb(s.ta, on_insert, LV_EVENT_INSERT, NULL);
	lv_obj_add_event_cb(s.ta, on_typed, LV_EVENT_VALUE_CHANGED, NULL);
	lv_obj_t *note = kit_label(root, type_secondary, ROLE_TEXT_DIM, FIELD_W - 24);
	lv_obj_set_pos(note, TEXT_X, NOTE_Y);
	lv_label_set_text(note, tr("Leave it empty for its own name"));
	s.kb = keyboard_create(root, s.ta, tr("Save"), on_save, NULL);
	keyboard_show(s.kb, false);
	nav_register(SCR_BT_RENAME, &s.rename);
}

/* ---- Paired devices: the senders ---------------------------------------------- */

static size_t read_senders(ui_bt_device_t *d, size_t cap) {
	const ui_actions_t *a = ui_actions();
	ui_bt_device_t all[DEVICES_MAX];
	size_t n = a && a->bt_devices ? a->bt_devices(all, DEVICES_MAX) : 0, k = 0;
	for (size_t i = 0; i < n && k < cap; i++)
		if (all[i].paired && all[i].sender) d[k++] = all[i];
	return k;
}

static void senders_refresh(void) {
	ui_bt_device_t d[SENDERS_MAX];
	size_t n = read_senders(d, SENDERS_MAX);
	for (size_t i = 0; i < SENDERS_MAX; i++) {
		lv_obj_t *r = s.rows[i];
		lv_obj_set_flag(r, LV_OBJ_FLAG_HIDDEN, i >= n);
		if (i >= n) continue;
		snprintf(s.row_addr[i], sizeof s.row_addr[i], "%.17s", d[i].addr);
		set_text(lv_obj_get_child(r, 0), d[i].name[0] ? d[i].name : d[i].addr);
		lv_obj_t *v = lv_obj_get_child(r, 3);
		set_text(v, d[i].connected ? tr("Connected") : "");
		fit_name(r, v, KIT_MARGIN + 24 + VALUE_GAP);
		lv_obj_set_flag(lv_obj_get_child(r, 1), LV_OBJ_FLAG_HIDDEN, i + 1 == n); /* the hairline */
	}
	lv_obj_set_flag(s.none, LV_OBJ_FLAG_HIDDEN, n > 0);
}

static void on_sender(lv_event_t *e) {
	btdevice_open(s.row_addr[(intptr_t)lv_event_get_user_data(e)]);
}

static void senders_show(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	(void)scroll_y;
	senders_refresh();
}

static void make_senders(void) {
	s.senders = (nav_screen_t){.show = senders_show, .scroll_y = no_scroll};
	lv_obj_t *root = nav_make_root();
	s.senders.root = root;
	s.senders.grouped = true;
	style_bg(root, ROLE_BG_GROUPED);
	lv_obj_t *header = nav_header(root, tr("Paired devices"), true);
	lv_obj_t *col = lv_obj_create(root);
	lv_obj_remove_style_all(col);
	lv_obj_set_pos(col, 0, KIT_TOPBAR_H);
	lv_obj_set_size(col, 480, ROOT_H - KIT_TOPBAR_H);
	kit_bottom_inset(col);
	lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(col, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START);
	lv_obj_add_flag(col, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_scroll_dir(col, LV_DIR_VER);
	nav_header_set_large_title(header, true);
	nav_header_track(header, col);
	kit_large_title(spacer(col, KIT_LARGE_TITLE_H), tr("Paired devices"), 0);
	band(col, tr("Phones and computers"));
	lv_obj_t *card = kit_card_group(col);
	s.none = kit_setting_row(card, tr("None paired yet"), true);
	lv_obj_remove_flag(s.none, LV_OBJ_FLAG_CLICKABLE);
	style_text(lv_obj_get_child(s.none, 0), NULL, ROLE_TEXT_DIM);
	for (int i = 0; i < SENDERS_MAX; i++) {
		lv_obj_t *r = s.rows[i] = kit_setting_row(card, "", false);
		lv_obj_add_event_cb(r, on_sender, LV_EVENT_CLICKED, (void *)(intptr_t)i);
		lv_obj_t *caret = kit_icon(r, &icons_r24, ICON_CARET_RIGHT, ROLE_TEXT_FAINT); /* child 2 */
		lv_obj_align(caret, LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
		row_value(r, KIT_MARGIN + 24 + VALUE_GAP); /* child 3 */
		lv_obj_add_flag(r, LV_OBJ_FLAG_HIDDEN);
	}
	nav_register(SCR_BT_SENDERS, &s.senders);
}

/* ---- the calls --------------------------------------------------------------- */

void btdevice_create(void) {
	make_page();
	make_rename();
	make_senders();
}

void btdevice_open_senders(void) {
	nav_go(SCR_BT_SENDERS, 0);
}

int btdevice_senders(void) {
	ui_bt_device_t d[DEVICES_MAX];
	return (int)read_senders(d, DEVICES_MAX);
}

void btdevice_open(const char *addr) {
	if (!addr || strlen(addr) != 17) return;
	nav_go_state(SCR_BT_DEVICE, 0, addr);
}

void btdevice_changed(void) {
	if (s.page.root && !lv_obj_has_flag(s.page.root, LV_OBJ_FLAG_HIDDEN)) refresh();
	if (s.senders.root && !lv_obj_has_flag(s.senders.root, LV_OBJ_FLAG_HIDDEN)) senders_refresh();
}
