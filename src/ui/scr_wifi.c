#include "src/ui/scr_wifi.h"

#include <stdio.h>
#include <string.h>

#include "src/core/lang.h"
#include "src/core/utf8.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/kit.h"
#include "src/ui/nav.h"
#include "src/ui/scr_wifijoin.h"
#include "src/ui/sheet.h"
#include "src/ui/style.h"
#include "src/ui/theme.h"
#include "src/ui/ui.h"

/* The grouped look of Settings and the Bluetooth page (scr_bluetooth.c). */
#define ROOT_H (800 - KIT_STATUS_H)
#define GROUP_H 48    /* a section label's band: the label sits at its bottom */
#define LABEL_GAP 8   /* from the section label to the row below */
#define LABEL_X 40    /* a section label: the card's x 16 and the row's inset 24 */
#define CARD_W 448    /* kit_card_group's width */
#define VALUE_GAP 10  /* between a row's name, its lock or "Not supported" and its arcs */
#define CHECK_GAP 12  /* from the Connected card's check to the name */
#define SWITCH_W 64   /* kit_switch's width */
#define NETS_MAX 20   /* wifi_networks' most */

/* A network's row (kit_setting_row: the name, then the hairline), with "Not supported" or the lock,
 * and the arcs, at the right. */
typedef struct {
	lv_obj_t *obj, *name, *unsupported, *lock, *arcs;
} net_row_t;

static struct {
	nav_screen_t page;
	lv_obj_t *col; /* the scrolling column */
	lv_obj_t *sw;
	lv_obj_t *conn_band, *conn_card, *conn_name, *conn_line, *conn_check, *conn_arcs;
	lv_obj_t *nets_band, *nets_card, *searching;
	net_row_t rows[NETS_MAX];
	ui_wifi_net_t nets[NETS_MAX];
	size_t n;
	ui_wifi_state_t st;
	char subject[33]; /* the Forget sheet's network */
	ui_wifi_net_t pressed; /* the row pressed, as it was then (a scan can re-bind the rows before the release) */
	bool pressed_ok;
	int32_t check_w, arcs_w, lock_w, unsupported_w;
} s;

/* Setting a label lays the page out, so it is set only when the text is new. */
static void set_text(lv_obj_t *l, const char *text) {
	if (strcmp(lv_label_get_text(l), text) != 0) lv_label_set_text(l, text);
}

/* An SSID's bytes as a label shows them: valid UTF-8 (wifi_join and wifi_forget get the raw bytes). */
static const char *shown_ssid(const char *ssid, char out[UI_SSID_SHOWN_MAX]) {
	utf8_sanitize(ssid, strlen(ssid), out, UI_SSID_SHOWN_MAX);
	return out;
}

static int32_t glyph_w(const char *glyph) {
	return lv_text_get_width(glyph, (uint32_t)strlen(glyph), &icons_r24, 0);
}

/* The arcs for 1-3; NULL for 0 (unknown): nothing is drawn. */
static const char *arcs_glyph(int arcs) {
	return arcs >= 3 ? ICON_WIFI_HIGH : arcs == 2 ? ICON_WIFI_MEDIUM : arcs == 1 ? ICON_WIFI_LOW : NULL;
}

static bool shown(void) {
	return s.page.root && !lv_obj_has_flag(s.page.root, LV_OBJ_FLAG_HIDDEN);
}

/* ---- the parts ------------------------------------------------------------- */

static lv_obj_t *spacer(lv_obj_t *col, int32_t h) {
	lv_obj_t *g = lv_obj_create(col);
	lv_obj_remove_style_all(g);
	lv_obj_set_size(g, 480, h);
	lv_obj_remove_flag(g, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	return g;
}

/* A section label: capitals, caption size, at the bottom of a band of GROUP_H. */
static lv_obj_t *band(lv_obj_t *col, const char *name) {
	lv_obj_t *g = spacer(col, GROUP_H);
	kit_section_label(g, name, LABEL_X, GROUP_H - lv_font_get_line_height(type_caption) - LABEL_GAP);
	return g;
}

/* ---- the Forget sheet ------------------------------------------------------- */

static void forget_chosen(void *ud, int choice) {
	(void)ud;
	const ui_actions_t *a = ui_actions();
	if (choice == 0 && a && a->wifi_forget && s.subject[0]) a->wifi_forget(s.subject); /* ui_wifi_changed redraws */
}

static void open_forget(const char *ssid) {
	const sheet_row_t rows[] = {
		{.kind = SHEET_ROW_ACTION, .text = tr("Forget network")},
		{.kind = SHEET_ROW_ACTION, .text = tr("Cancel")},
	};
	char shown[UI_SSID_SHOWN_MAX];
	snprintf(s.subject, sizeof s.subject, "%s", ssid);
	sheet_open_rows(shown_ssid(ssid, shown), rows, 2, forget_chosen, NULL);
}

/* ---- the page -------------------------------------------------------------- */

static void read_wifi(void) {
	const ui_actions_t *a = ui_actions();
	memset(&s.st, 0, sizeof s.st);
	if (a && a->wifi_state) a->wifi_state(&s.st);
	s.n = a && a->wifi_networks && s.st.on ? a->wifi_networks(s.nets, NETS_MAX) : 0;
}

/* The network being joined or joined: the check (connected only), the name over its line, the arcs. */
static void bind_connected(void) {
	bool connected = s.st.conn == UI_WIFI_CONN_CONNECTED;
	const char *glyph = arcs_glyph(s.st.arcs);
	char line[96], shown[UI_SSID_SHOWN_MAX];
	/* TR: %s is the device's IP address: "Connected · 192.168.1.20". */
	if (connected) snprintf(line, sizeof line, tr("Connected \xc2\xb7 %s"), s.st.ip);
	else
		snprintf(line, sizeof line, "%s",
				 s.st.conn == UI_WIFI_CONN_ADDRESSING ? tr("Getting an address\xe2\x80\xa6") : tr("Connecting\xe2\x80\xa6"));
	int32_t x = KIT_MARGIN + (connected ? s.check_w + CHECK_GAP : 0);
	int32_t w = CARD_W - x - KIT_MARGIN - (glyph ? s.arcs_w + VALUE_GAP : 0);
	lv_obj_set_x(s.conn_name, x);
	lv_obj_set_x(s.conn_line, x);
	lv_obj_set_width(s.conn_name, w);
	lv_obj_set_width(s.conn_line, w);
	set_text(s.conn_name, shown_ssid(s.st.ssid, shown));
	set_text(s.conn_line, line);
	lv_obj_set_flag(s.conn_check, LV_OBJ_FLAG_HIDDEN, !connected);
	if (glyph) set_text(s.conn_arcs, glyph);
	lv_obj_set_flag(s.conn_arcs, LV_OBJ_FLAG_HIDDEN, !glyph);
}

/* A network's row: the name, then "Not supported" (unsupported) or the lock (secured), then the arcs.
 * last: no hairline. */
static void bind_row(net_row_t *r, const ui_wifi_net_t *net, bool last) {
	const char *glyph = arcs_glyph(net->arcs);
	int32_t right = glyph ? s.arcs_w + VALUE_GAP : 0;
	bool unsupported = net->security == UI_WIFI_SEC_UNSUPPORTED, locked = net->security == UI_WIFI_SEC_SECURED;
	char shown[UI_SSID_SHOWN_MAX];
	lv_obj_align(r->unsupported, LV_ALIGN_RIGHT_MID, -KIT_MARGIN - right, 0);
	lv_obj_align(r->lock, LV_ALIGN_RIGHT_MID, -KIT_MARGIN - right, 0);
	if (unsupported) right += s.unsupported_w + VALUE_GAP;
	else if (locked) right += s.lock_w + VALUE_GAP;
	lv_obj_set_flag(r->unsupported, LV_OBJ_FLAG_HIDDEN, !unsupported);
	lv_obj_set_flag(r->lock, LV_OBJ_FLAG_HIDDEN, !locked);
	if (glyph) set_text(r->arcs, glyph);
	lv_obj_set_flag(r->arcs, LV_OBJ_FLAG_HIDDEN, !glyph);
	lv_obj_set_width(r->name, CARD_W - 2 * KIT_MARGIN - right);
	set_text(r->name, shown_ssid(net->ssid, shown));
	lv_obj_set_flag(lv_obj_get_child(r->obj, 1), LV_OBJ_FLAG_HIDDEN, last);
	lv_obj_remove_flag(r->obj, LV_OBJ_FLAG_HIDDEN);
}

static void refresh(void) {
	read_wifi();
	lv_obj_set_state(s.sw, LV_STATE_CHECKED, s.st.on);
	bool conn = s.st.on && s.st.conn != UI_WIFI_CONN_IDLE && s.st.ssid[0];
	if (conn) bind_connected();
	lv_obj_set_flag(s.conn_band, LV_OBJ_FLAG_HIDDEN, !conn);
	lv_obj_set_flag(s.conn_card, LV_OBJ_FLAG_HIDDEN, !conn);

	for (size_t i = 0; i < s.n; i++) bind_row(&s.rows[i], &s.nets[i], i + 1 == s.n);
	for (size_t i = s.n; i < NETS_MAX; i++) lv_obj_add_flag(s.rows[i].obj, LV_OBJ_FLAG_HIDDEN);
	lv_obj_set_flag(s.searching, LV_OBJ_FLAG_HIDDEN, s.n > 0);
	lv_obj_set_flag(s.nets_band, LV_OBJ_FLAG_HIDDEN, !s.st.on);
	lv_obj_set_flag(s.nets_card, LV_OBJ_FLAG_HIDDEN, !s.st.on);
}

static void on_switch(lv_event_t *e) {
	(void)e;
	const ui_actions_t *a = ui_actions();
	if (a && a->wifi_set_on) a->wifi_set_on(!lv_obj_has_state(s.sw, LV_STATE_CHECKED)); /* ui_wifi_changed redraws */
}

static void on_connected(lv_event_t *e) {
	(void)e;
	if (s.st.ssid[0]) open_forget(s.st.ssid);
}

/* The press keeps the row's network: a scan or a state change re-binds the pooled rows in place, and the
 * tap or the long press acts on what was under the finger. */
static void on_row_pressed(lv_event_t *e) {
	size_t i = (size_t)(intptr_t)lv_event_get_user_data(e);
	s.pressed_ok = i < s.n;
	if (s.pressed_ok) s.pressed = s.nets[i];
}

static void on_row(lv_event_t *e) {
	(void)e;
	if (!s.pressed_ok) return;
	s.pressed_ok = false;
	const ui_wifi_net_t *net = &s.pressed;
	const ui_actions_t *a = ui_actions();
	if (net->security == UI_WIFI_SEC_UNSUPPORTED) return; /* not supported: nothing */
	if (net->saved || net->security == UI_WIFI_SEC_OPEN) {
		if (a && a->wifi_join) {
			ui_wifi_join_from(UI_JOIN_LIST, net->ssid);
			a->wifi_join(net->ssid, NULL); /* the Connected card shows the progress */
		}
		return;
	}
	wifi_join_page_set(net->ssid, false);
	nav_go(SCR_WIFI_JOIN, 0);
}

static void on_row_long(lv_event_t *e) {
	(void)e;
	if (!s.pressed_ok) return;
	s.pressed_ok = false;
	if (s.pressed.saved) open_forget(s.pressed.ssid);
}

static void page_show(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	const ui_actions_t *a = ui_actions();
	if (a && a->wifi_scan) a->wifi_scan(true);
	refresh();
	lv_obj_update_layout(s.col);
	lv_obj_scroll_to_y(s.col, scroll_y, LV_ANIM_OFF);
}

static void page_hide(void) {
	const ui_actions_t *a = ui_actions();
	if (a && a->wifi_scan) a->wifi_scan(false);
}

static int32_t scroll_y(void) {
	return lv_obj_get_scroll_y(s.col);
}

/* The grouped page's root, top bar, scrolling column and large title (as the Bluetooth page's). */
static lv_obj_t *make_page(void) {
	lv_obj_t *root = nav_make_root();
	s.page = (nav_screen_t){.root = root, .show = page_show, .scroll_y = scroll_y, .hide = page_hide, .grouped = true};
	style_bg(root, ROLE_BG_GROUPED);
	lv_obj_t *header = nav_header(root, tr("Wi-Fi"), true);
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
	kit_large_title(spacer(col, KIT_LARGE_TITLE_H), tr("Wi-Fi"), 0);
	return col;
}

void wifi_page_create(void) {
	s.check_w = glyph_w(ICON_CHECK);
	s.arcs_w = glyph_w(ICON_WIFI_HIGH);
	s.lock_w = glyph_w(ICON_LOCK_SIMPLE);
	s.unsupported_w = lv_text_get_width(tr("Not supported"), strlen(tr("Not supported")), type_secondary, 0);
	lv_obj_t *col = make_page();

	lv_obj_t *card = kit_card_group(col);
	lv_obj_t *r = kit_setting_row(card, tr("Wi-Fi"), true);
	lv_obj_add_event_cb(r, on_switch, LV_EVENT_CLICKED, NULL);
	lv_obj_set_width(lv_obj_get_child(r, 0), CARD_W - 2 * KIT_MARGIN - SWITCH_W - VALUE_GAP);
	s.sw = kit_switch(r);
	lv_obj_remove_flag(s.sw, LV_OBJ_FLAG_CLICKABLE); /* the row takes the tap */
	lv_obj_align(s.sw, LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);

	/* Connected: the name over its line, centred together; the check left of them, the arcs right. */
	s.conn_band = band(col, tr("Connected"));
	s.conn_card = kit_card_group(col);
	r = kit_setting_row(s.conn_card, "", true);
	lv_obj_add_event_cb(r, on_connected, LV_EVENT_CLICKED, NULL);
	s.conn_name = lv_obj_get_child(r, 0);
	int32_t nh = lv_font_get_line_height(type_body);
	int32_t top = (KIT_ROW_TEXT_H - nh - lv_font_get_line_height(type_secondary)) / 2;
	lv_obj_set_pos(s.conn_name, KIT_MARGIN, top);
	s.conn_line = kit_label(r, type_secondary, ROLE_TEXT_DIM, CARD_W - 2 * KIT_MARGIN);
	lv_obj_set_pos(s.conn_line, KIT_MARGIN, top + nh);
	s.conn_check = kit_icon(r, &icons_r24, ICON_CHECK, ROLE_ACCENT);
	lv_obj_align(s.conn_check, LV_ALIGN_LEFT_MID, KIT_MARGIN, 0);
	s.conn_arcs = kit_icon(r, &icons_r24, ICON_WIFI_HIGH, ROLE_TEXT);
	lv_obj_align(s.conn_arcs, LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);

	/* Networks: "Searching…" until the list has a network, then a pooled row for each. */
	s.nets_band = band(col, tr("Networks"));
	s.nets_card = kit_card_group(col);
	s.searching = kit_setting_row(s.nets_card, tr("Searching\xe2\x80\xa6"), true);
	lv_obj_remove_flag(s.searching, LV_OBJ_FLAG_CLICKABLE);
	style_text(lv_obj_get_child(s.searching, 0), NULL, ROLE_TEXT_DIM);
	for (int i = 0; i < NETS_MAX; i++) {
		net_row_t *nr = &s.rows[i];
		nr->obj = kit_setting_row(s.nets_card, "", false);
		lv_obj_add_event_cb(nr->obj, on_row_pressed, LV_EVENT_PRESSED, (void *)(intptr_t)i);
		lv_obj_add_event_cb(nr->obj, on_row, LV_EVENT_SHORT_CLICKED, (void *)(intptr_t)i);
		lv_obj_add_event_cb(nr->obj, on_row_long, LV_EVENT_LONG_PRESSED, (void *)(intptr_t)i);
		nr->name = lv_obj_get_child(nr->obj, 0);
		nr->unsupported = kit_label(nr->obj, type_secondary, ROLE_TEXT_DIM, s.unsupported_w);
		lv_label_set_text(nr->unsupported, tr("Not supported"));
		nr->lock = kit_icon(nr->obj, &icons_r24, ICON_LOCK_SIMPLE, ROLE_TEXT_DIM);
		nr->arcs = kit_icon(nr->obj, &icons_r24, ICON_WIFI_HIGH, ROLE_TEXT);
		lv_obj_align(nr->arcs, LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
		lv_obj_add_flag(nr->obj, LV_OBJ_FLAG_HIDDEN);
	}
	nav_register(SCR_WIFI, &s.page);
	refresh(); /* hidden until shown: the cards as off */
}

void wifi_page_changed(void) {
	if (shown()) refresh();
}

void wifi_page_join_result(int result, const char *ssid) {
	if (result == UI_WIFI_JOIN_OK || result == UI_WIFI_JOIN_CANCELLED) return; /* cancelled: another join took over */
	/* A saved network's password changed: its join page, to type the new one (a join that saves replaces
	 * the old entry), when the person is still on this page; else the toast. */
	if (result == UI_WIFI_JOIN_WRONG_KEY && ssid && ssid[0] && nav_current_id() == SCR_WIFI && !sheet_is_open()) {
		wifi_join_page_set(ssid, true);
		nav_go(SCR_WIFI_JOIN, 0);
		return;
	}
	ui_toast(tr("Couldn't connect"));
}
