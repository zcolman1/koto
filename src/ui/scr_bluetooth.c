#include "src/ui/scr_bluetooth.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "src/core/lang.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/kit.h"
#include "src/ui/nav.h"
#include "src/ui/scr_btdevice.h"
#include "src/ui/setfind.h"
#include "src/ui/style.h"
#include "src/ui/theme.h"
#include "src/ui/ui.h"

/* The grouped look of Settings (scr_settings.c). */
#define ROOT_H (800 - KIT_STATUS_H)
#define GROUP_H 48     /* a section label's band: the label sits at its bottom */
#define LABEL_GAP 8    /* from the section label to the row below */
#define LABEL_X 40     /* a section label: the card's x 16 and the row's inset 24 */
#define GROUP_GAP 16   /* from a group's card to the next one */
#define CARD_W 448     /* kit_card_group's width */
#define VALUE_GAP 10   /* between a row's name and its value, icon or switch */
#define VALUE_MAX 180  /* the most a row's value takes ("Connected", "Connecting…") */
#define SWITCH_W 64    /* kit_switch's width */
#define DEVICES_MAX 32 /* read from bt_devices */
#define MINE_MAX 8     /* rows of MY DEVICES */
#define SCAN_MAX 12    /* rows of the scan list */
#define INFO_W 72      /* the ⓘ's target at a row's right end: it opens the device's page */

/* A device's row (kit_setting_row: the name, then the hairline), with the value or the signal
 * icon at the right; My devices' rows end in an ⓘ that opens the device's page. */
typedef struct {
	lv_obj_t *obj, *name, *value, *icon, *info;
	char addr[18];
	bool linked; /* MY DEVICES: connected or connecting, so a tap disconnects */
} dev_row_t;

static struct {
	nav_screen_t page, pair;
	lv_obj_t *page_col, *pair_col;           /* their scrolling columns */
	lv_obj_t *sw, *switch_line;              /* the switch and its row's hairline */
	lv_obj_t *conn, *conn_name, *conn_line, *conn_battery, *conn_info; /* the device connected for audio */
	lv_obj_t *turning;                       /* "Turning on…" while the stack comes up */
	char conn_addr[18];
	lv_obj_t *mine_band, *mine_card, *gap, *new_card;
	dev_row_t mine[MINE_MAX];
	lv_obj_t *searching; /* the scan list's row while it has no device */
	dev_row_t scan[SCAN_MAX];
	bool scan_open;     /* the scan list shows (from its show to its hide) */
	bool scanning;      /* bt_scan(true) was sent */
	char tapped[18];    /* the scan list's device being paired, "" none */
	ui_bt_device_t dev[DEVICES_MAX];
	size_t n;
	ui_bt_state_t st;
} s;

static bool same(const char *a, const char *b) {
	return a[0] && b[0] && strcasecmp(a, b) == 0;
}

/* Setting a label lays the page out, so it is set only when the text is new. */
static void set_text(lv_obj_t *l, const char *text) {
	if (strcmp(lv_label_get_text(l), text) != 0) lv_label_set_text(l, text);
}

static const char *dev_name(const ui_bt_device_t *d) {
	return d->name[0] ? d->name : d->addr;
}

static void read_bt(void) {
	const ui_actions_t *a = ui_actions();
	memset(&s.st, 0, sizeof s.st);
	if (a && a->bt_state) a->bt_state(&s.st);
	s.n = a && a->bt_devices ? a->bt_devices(s.dev, DEVICES_MAX) : 0;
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

/* The grouped page's root, top bar and scrolling column (as Settings'). */
static lv_obj_t *make_page(nav_screen_t *scr, const char *title, bool large) {
	lv_obj_t *root = nav_make_root();
	scr->root = root;
	scr->grouped = true;
	style_bg(root, ROLE_BG_GROUPED);
	lv_obj_t *header = nav_header(root, title, true);
	lv_obj_t *col = lv_obj_create(root);
	lv_obj_remove_style_all(col);
	lv_obj_set_pos(col, 0, KIT_TOPBAR_H);
	lv_obj_set_size(col, 480, ROOT_H - KIT_TOPBAR_H);
	kit_bottom_inset(col); /* the last row scrolls clear of the mini player */
	lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(col, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START);
	lv_obj_add_flag(col, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_scroll_dir(col, LV_DIR_VER);
	nav_header_set_large_title(header, large);
	nav_header_track(header, col);
	if (large) kit_large_title(spacer(col, KIT_LARGE_TITLE_H), title, 0);
	return col;
}

/* The ⓘ at row's right end: its own target, INFO_W wide and the row's height, so a press on it is not the row's. */
static lv_obj_t *info_target(lv_obj_t *row, lv_event_cb_t cb, void *ud) {
	lv_obj_t *t = lv_obj_create(row);
	lv_obj_remove_style_all(t);
	lv_obj_set_size(t, INFO_W, KIT_ROW_TEXT_H);
	lv_obj_align(t, LV_ALIGN_RIGHT_MID, 0, 0);
	lv_obj_remove_flag(t, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(t, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(t, cb, LV_EVENT_CLICKED, ud);
	lv_obj_t *icon = kit_icon(t, &icons_r24, ICON_INFO, ROLE_ACCENT);
	lv_obj_align(icon, LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
	return t;
}

/* A pooled device row, hidden until bound. info: an ⓘ at the right end that opens the device's page. */
static void make_dev_row(dev_row_t *r, lv_obj_t *card, lv_event_cb_t tap, lv_event_cb_t info, intptr_t i) {
	r->obj = kit_setting_row(card, "", false);
	lv_obj_add_event_cb(r->obj, tap, LV_EVENT_CLICKED, (void *)i);
	r->info = info ? info_target(r->obj, info, (void *)i) : NULL;
	int32_t right = info ? INFO_W - 8 : KIT_MARGIN;
	r->name = lv_obj_get_child(r->obj, 0);
	r->value = kit_label(r->obj, type_secondary, ROLE_TEXT_DIM, VALUE_MAX);
	lv_obj_set_style_text_align(r->value, LV_TEXT_ALIGN_RIGHT, 0);
	lv_obj_align(r->value, LV_ALIGN_RIGHT_MID, -right, 0);
	r->icon = kit_icon(r->obj, &icons_r24, ICON_CELL_SIGNAL_HIGH, ROLE_TEXT_DIM);
	lv_obj_align(r->icon, LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
	lv_obj_add_flag(r->obj, LV_OBJ_FLAG_HIDDEN);
}

/* Shows the row for d with a value (NULL: none) or else a glyph (NULL: none); the name takes the
 * rest of the width. last: no hairline. */
static void bind_row(dev_row_t *r, const ui_bt_device_t *d, const char *value, const char *glyph, bool last) {
	snprintf(r->addr, sizeof r->addr, "%s", d->addr);
	int32_t right = r->info ? INFO_W - 8 - KIT_MARGIN : 0;
	if (value) {
		set_text(r->value, value);
		int32_t w = lv_text_get_width(value, (uint32_t)strlen(value), type_secondary, 0);
		right += (w > VALUE_MAX ? VALUE_MAX : w) + VALUE_GAP;
	} else if (glyph) {
		set_text(r->icon, glyph);
		right += lv_text_get_width(glyph, (uint32_t)strlen(glyph), &icons_r24, 0) + VALUE_GAP;
	}
	lv_obj_set_flag(r->value, LV_OBJ_FLAG_HIDDEN, !value);
	lv_obj_set_flag(r->icon, LV_OBJ_FLAG_HIDDEN, value || !glyph);
	lv_obj_set_width(r->name, CARD_W - 2 * KIT_MARGIN - right);
	set_text(r->name, dev_name(d));
	lv_obj_set_flag(lv_obj_get_child(r->obj, 1), LV_OBJ_FLAG_HIDDEN, last);
	lv_obj_remove_flag(r->obj, LV_OBJ_FLAG_HIDDEN);
}

/* ---- the page -------------------------------------------------------------- */

/* A row of MY DEVICES. */
static bool mine(const ui_bt_device_t *d) {
	return d->paired && !d->sender && !(s.st.audio && same(d->addr, s.st.addr));
}

/* Whether a device can be paired: the stack is up. */
static bool there(int id) {
	(void)id;
	return s.st.on && !s.st.starting;
}

static void refresh_page(void) {
	read_bt();
	if (s.st.on) lv_obj_add_state(s.sw, LV_STATE_CHECKED);
	else lv_obj_remove_state(s.sw, LV_STATE_CHECKED);

	/* The device connected for audio: its name, "Connected · AAC" and its battery when known. */
	const ui_bt_device_t *conn = NULL;
	for (size_t i = 0; i < s.n && s.st.audio; i++)
		if (same(s.dev[i].addr, s.st.addr)) conn = &s.dev[i];
	bool shown = s.st.on && s.st.audio;
	if (shown) {
		char line[96], battery[16] = "";
		snprintf(s.conn_addr, sizeof s.conn_addr, "%s", s.st.addr);
		/* TR: %s is the audio codec's name: "Connected · AAC". */
		if (s.st.codec[0]) snprintf(line, sizeof line, tr("Connected \xc2\xb7 %s"), s.st.codec);
		else snprintf(line, sizeof line, "%s", tr("Connected"));
		if (conn && conn->battery >= 0) snprintf(battery, sizeof battery, "%d%%", conn->battery);
		int32_t right = INFO_W - 8 - KIT_MARGIN +
						(battery[0] ? lv_text_get_width(battery, (uint32_t)strlen(battery), type_secondary, 0) + VALUE_GAP : 0);
		lv_obj_set_width(s.conn_name, CARD_W - 2 * KIT_MARGIN - right);
		lv_obj_set_width(s.conn_line, CARD_W - 2 * KIT_MARGIN - right);
		set_text(s.conn_name, conn ? dev_name(conn) : s.st.name);
		set_text(s.conn_line, line);
		set_text(s.conn_battery, battery);
	}
	lv_obj_set_flag(s.conn, LV_OBJ_FLAG_HIDDEN, !shown);
	/* The stack takes about 5 s to come up: the devices wait for it. */
	bool up = there(0), turning = s.st.on && s.st.starting;
	lv_obj_set_flag(s.turning, LV_OBJ_FLAG_HIDDEN, !turning);
	lv_obj_set_flag(s.switch_line, LV_OBJ_FLAG_HIDDEN, !shown && !turning); /* a row under the switch */

	/* MY DEVICES: the paired ones, but for the one above and the phones and computers (the Bluetooth DAC page's). */
	size_t k = 0, last = 0;
	for (size_t i = 0; i < s.n; i++)
		if (mine(&s.dev[i])) last = i;
	for (size_t i = 0; i < s.n && k < MINE_MAX && up; i++) {
		const ui_bt_device_t *d = &s.dev[i];
		if (!mine(d)) continue;
		bool connecting = same(d->addr, s.st.pending);
		dev_row_t *r = &s.mine[k++];
		r->linked = connecting || d->connected;
		bind_row(r, d, connecting ? tr("Connecting\xe2\x80\xa6") : d->connected ? tr("Connected") : NULL, NULL,
			i == last || k == MINE_MAX);
	}
	for (size_t i = k; i < MINE_MAX; i++) lv_obj_add_flag(s.mine[i].obj, LV_OBJ_FLAG_HIDDEN);
	lv_obj_set_flag(s.mine_band, LV_OBJ_FLAG_HIDDEN, k == 0);
	lv_obj_set_flag(s.mine_card, LV_OBJ_FLAG_HIDDEN, k == 0);
	lv_obj_set_flag(s.gap, LV_OBJ_FLAG_HIDDEN, !up);
	lv_obj_set_flag(s.new_card, LV_OBJ_FLAG_HIDDEN, !up);
}

static void on_switch(lv_event_t *e) {
	(void)e;
	const ui_actions_t *a = ui_actions();
	if (a && a->bt_set_on) a->bt_set_on(!lv_obj_has_state(s.sw, LV_STATE_CHECKED)); /* ui_bt_changed redraws */
}

static void on_connected(lv_event_t *e) {
	(void)e;
	const ui_actions_t *a = ui_actions();
	if (a && a->bt_disconnect && s.conn_addr[0]) a->bt_disconnect(s.conn_addr);
}

static void on_mine(lv_event_t *e) {
	const dev_row_t *r = &s.mine[(intptr_t)lv_event_get_user_data(e)];
	const ui_actions_t *a = ui_actions();
	if (!a) return;
	if (r->linked) {
		if (a->bt_disconnect) a->bt_disconnect(r->addr);
	} else if (a->bt_connect) {
		a->bt_connect(r->addr);
	}
}

static void on_mine_info(lv_event_t *e) {
	btdevice_open(s.mine[(intptr_t)lv_event_get_user_data(e)].addr);
}

static void on_conn_info(lv_event_t *e) {
	(void)e;
	if (s.conn_addr[0]) btdevice_open(s.conn_addr);
}

static void on_new(lv_event_t *e) {
	(void)e;
	nav_go(SCR_BT_PAIR, 0);
}

static void restore_scroll(lv_obj_t *col, int32_t scroll_y) {
	lv_obj_update_layout(col);
	lv_obj_scroll_to_y(col, scroll_y, LV_ANIM_OFF);
}

static void page_show(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	refresh_page();
	restore_scroll(s.page_col, scroll_y);
}

static int32_t page_scroll_y(void) {
	return lv_obj_get_scroll_y(s.page_col);
}

static void make_main(void) {
	setfind_page(&(setfind_page_t){.page = SCR_BLUETOOTH, .title = tr("Bluetooth"), .there = there, .read = read_bt});
	s.page = (nav_screen_t){.show = page_show, .scroll_y = page_scroll_y};
	lv_obj_t *col = s.page_col = make_page(&s.page, tr("Bluetooth"), true);

	lv_obj_t *card = kit_card_group(col);
	lv_obj_t *r = kit_setting_row(card, tr("Bluetooth"), false);
	lv_obj_add_event_cb(r, on_switch, LV_EVENT_CLICKED, NULL);
	lv_obj_set_width(lv_obj_get_child(r, 0), CARD_W - 2 * KIT_MARGIN - SWITCH_W - VALUE_GAP);
	s.switch_line = lv_obj_get_child(r, 1);
	s.sw = kit_switch(r);
	lv_obj_remove_flag(s.sw, LV_OBJ_FLAG_CLICKABLE); /* the row takes the tap */
	lv_obj_align(s.sw, LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);

	/* The connected device: the name over its line, centred together, the battery at the right. */
	s.conn = kit_setting_row(card, "", true);
	lv_obj_add_event_cb(s.conn, on_connected, LV_EVENT_CLICKED, NULL);
	s.conn_name = lv_obj_get_child(s.conn, 0);
	int32_t nh = lv_font_get_line_height(type_body);
	int32_t top = (KIT_ROW_TEXT_H - nh - lv_font_get_line_height(type_secondary)) / 2;
	lv_obj_set_pos(s.conn_name, KIT_MARGIN, top);
	s.conn_line = kit_label(s.conn, type_secondary, ROLE_TEXT_DIM, CARD_W - 2 * KIT_MARGIN);
	lv_obj_set_pos(s.conn_line, KIT_MARGIN, top + nh);
	s.conn_battery = kit_label(s.conn, type_secondary, ROLE_TEXT_DIM, VALUE_MAX);
	lv_obj_set_style_text_align(s.conn_battery, LV_TEXT_ALIGN_RIGHT, 0);
	lv_obj_align(s.conn_battery, LV_ALIGN_RIGHT_MID, -(INFO_W - 8), 0);
	s.conn_info = info_target(s.conn, on_conn_info, NULL);
	lv_obj_add_flag(s.conn, LV_OBJ_FLAG_HIDDEN);
	s.turning = kit_setting_row(card, tr("Turning on\xe2\x80\xa6"), true);
	lv_obj_remove_flag(s.turning, LV_OBJ_FLAG_CLICKABLE);
	style_text(lv_obj_get_child(s.turning, 0), NULL, ROLE_TEXT_DIM);
	lv_obj_add_flag(s.turning, LV_OBJ_FLAG_HIDDEN);

	s.mine_band = band(col, tr("My devices"));
	s.mine_card = kit_card_group(col);
	for (int i = 0; i < MINE_MAX; i++) make_dev_row(&s.mine[i], s.mine_card, on_mine, on_mine_info, i);
	s.gap = spacer(col, GROUP_GAP);
	s.new_card = kit_card_group(col);
	r = kit_setting_row(s.new_card, tr("Pair new device"), true);
	lv_obj_add_event_cb(r, on_new, LV_EVENT_CLICKED, NULL);
	setfind_add(&(setfind_row_t){.page = SCR_BLUETOOTH, .name = tr("Pair new device"), .words = SET_WORDS("headphones, earbuds, speaker, add, connect"), .row = r,
								 .opens = SCR_BT_PAIR});
	lv_obj_t *caret = kit_icon(r, &icons_r24, ICON_CARET_RIGHT, ROLE_TEXT_FAINT);
	lv_obj_align(caret, LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
	nav_register(SCR_BLUETOOTH, &s.page);
}

/* ---- the scan list ----------------------------------------------------------- */

/* Discovery runs while the list shows and the stack is up. */
static void scan_sync(void) {
	bool want = s.scan_open && s.st.on && !s.st.starting;
	if (want == s.scanning) return;
	s.scanning = want;
	const ui_actions_t *a = ui_actions();
	if (a && a->bt_scan) a->bt_scan(want);
}

static const char *signal_glyph(int rssi) {
	if (rssi == 0) return NULL; /* not seen by the scan */
	return rssi >= -60 ? ICON_CELL_SIGNAL_HIGH : rssi >= -75 ? ICON_CELL_SIGNAL_MEDIUM : ICON_CELL_SIGNAL_LOW;
}

/* A row of the scan list: not paired (or the one pairing), and no phone or computer (they pair through Bluetooth
 * DAC: the R1 is no source for them). */
static bool scanned(const ui_bt_device_t *d) {
	return same(d->addr, s.tapped) || (!d->paired && !d->sender);
}

static void refresh_pair(void) {
	read_bt();
	if (s.tapped[0]) {
		if (s.st.audio && same(s.st.addr, s.tapped)) { /* paired and connected: the page shows it */
			s.tapped[0] = '\0';
			if (nav_current_id() == SCR_BT_PAIR) nav_back();
		} else if (!same(s.st.pending, s.tapped)) {
			s.tapped[0] = '\0'; /* it failed (the glue's toast says so) */
		}
	}
	scan_sync();
	/* The devices not paired (the one pairing stays while it connects), audio ones first (bt_devices'
	 * order). */
	size_t k = 0, last = 0;
	for (size_t i = 0; i < s.n; i++)
		if (scanned(&s.dev[i])) last = i;
	for (size_t i = 0; i < s.n && k < SCAN_MAX && s.st.on; i++) {
		const ui_bt_device_t *d = &s.dev[i];
		if (!scanned(d)) continue;
		const char *progress = NULL;
		if (same(d->addr, s.st.pending)) progress = d->paired ? tr("Connecting\xe2\x80\xa6") : tr("Pairing\xe2\x80\xa6");
		dev_row_t *r = &s.scan[k++];
		bind_row(r, d, progress, signal_glyph(d->rssi), i == last || k == SCAN_MAX);
	}
	for (size_t i = k; i < SCAN_MAX; i++) lv_obj_add_flag(s.scan[i].obj, LV_OBJ_FLAG_HIDDEN);
	set_text(lv_obj_get_child(s.searching, 0), s.st.on ? tr("Searching\xe2\x80\xa6") : tr("Bluetooth is off"));
	lv_obj_set_flag(s.searching, LV_OBJ_FLAG_HIDDEN, k > 0);
}

static void on_scan(lv_event_t *e) {
	const dev_row_t *r = &s.scan[(intptr_t)lv_event_get_user_data(e)];
	const ui_actions_t *a = ui_actions();
	if (s.tapped[0] || !a || !a->bt_pair) return; /* one pairing at a time */
	snprintf(s.tapped, sizeof s.tapped, "%s", r->addr);
	a->bt_pair(r->addr); /* ui_bt_changed shows the progress */
	refresh_pair();      /* and a pair that never began lets the next tap through */
}

static void pair_show(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	s.scan_open = true;
	s.tapped[0] = '\0';
	refresh_pair();
	restore_scroll(s.pair_col, scroll_y);
}

static int32_t pair_scroll_y(void) {
	return lv_obj_get_scroll_y(s.pair_col);
}

static void pair_hide(void) {
	s.scan_open = false;
	scan_sync();
}

static void make_pair(void) {
	s.pair = (nav_screen_t){.show = pair_show, .scroll_y = pair_scroll_y, .hide = pair_hide};
	lv_obj_t *col = s.pair_col = make_page(&s.pair, tr("Pair new device"), true);
	band(col, tr("Devices"));
	lv_obj_t *card = kit_card_group(col);
	s.searching = kit_setting_row(card, "", true);
	lv_obj_remove_flag(s.searching, LV_OBJ_FLAG_CLICKABLE);
	style_text(lv_obj_get_child(s.searching, 0), NULL, ROLE_TEXT_DIM);
	for (int i = 0; i < SCAN_MAX; i++) make_dev_row(&s.scan[i], card, on_scan, NULL, i);
	nav_register(SCR_BT_PAIR, &s.pair);
}

void bluetooth_create(void) {
	make_main();
	make_pair();
}

void bluetooth_changed(void) {
	if (s.page.root && !lv_obj_has_flag(s.page.root, LV_OBJ_FLAG_HIDDEN)) refresh_page();
	if (s.scan_open) refresh_pair();
}
