#include "src/ui/scr_localsend.h"

#include <stdio.h>
#include <string.h>

#include "src/app/lsrules.h"
#include "src/core/lang.h"
#include "src/ui/dacpage.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/kit.h"
#include "src/ui/nav.h"
#include "src/ui/rows.h"
#include "src/ui/scr_home.h"
#include "src/ui/style.h"
#include "src/ui/theme.h"
#include "src/ui/ui.h"

#define COL_Y (KIT_TOPBAR_H + KIT_LARGE_TITLE_H) /* the ring and the lines, under the large title */

static struct {
	nav_screen_t scr;
	dacring_t ring;
	lv_obj_t *col, *status, *detail, *bar, *progress, *button, *button_label;
	ui_ls_phase_t phase;
	bool to_wifi; /* the page is being left by its own Choose network button */
} s;

static bool page_visible(void) {
	return s.scr.root && !lv_obj_has_flag(s.scr.root, LV_OBJ_FLAG_HIDDEN);
}

static void show_line(lv_obj_t *l, const char *text) {
	dacpage_set_text(l, text);
	lv_obj_set_flag(l, LV_OBJ_FLAG_HIDDEN, !text[0]);
}

static void mb_text(char *out, size_t cap, uint64_t bytes) {
	snprintf(out, cap, "%llu", (unsigned long long)((bytes + 524288) / 1048576));
}

static void refresh(void) {
	ui_ls_state_t st;
	const ui_actions_t *a = ui_actions();
	memset(&st, 0, sizeof st);
	if (a && a->ls_state) a->ls_state(&st);
	s.phase = st.phase;

	char status[160] = "", detail[320] = "", progress[384] = "", button[64] = "";
	bool bar = false;
	switch (st.phase) {
	case UI_LS_NO_CARD:
		snprintf(status, sizeof status, "%s", tr("Insert a card"));
		snprintf(detail, sizeof detail, "%s", home_card_text());
		if (strcmp(detail, status) == 0) detail[0] = '\0'; /* no card at all: said once */
		break;
	case UI_LS_WIFI_STARTING:
		snprintf(status, sizeof status, "%s", tr("Turning on Wi-Fi\xE2\x80\xA6"));
		break;
	case UI_LS_NO_NETWORK:
		snprintf(status, sizeof status, "%s", tr("Not connected to Wi-Fi"));
		snprintf(button, sizeof button, "%s", tr("Choose network"));
		break;
	case UI_LS_STARTING:
		snprintf(status, sizeof status, "%s", tr("Starting LocalSend\xE2\x80\xA6"));
		break;
	case UI_LS_FAILED:
		snprintf(status, sizeof status, "%s", tr("Couldn't start LocalSend"));
		snprintf(detail, sizeof detail, "%s", st.error);
		snprintf(button, sizeof button, "%s", tr("Retry"));
		break;
	case UI_LS_WAITING:
		snprintf(status, sizeof status, "%s", tr("Visible as HiBy R1"));
		/* TR: first %s is the Wi-Fi network name, second the device's IP address: "on Home Wi-Fi · 192.168.1.20". */
		snprintf(detail, sizeof detail, tr("on %1$s \xC2\xB7 %2$s"), st.ssid, st.ip);
		break;
	case UI_LS_OFFER: {
		char size[24];
		ls_size_text(st.bytes_total, size, sizeof size);
		/* TR: %s is the sending device's name: "Pixel 8 wants to send". */
		snprintf(status, sizeof status, tr("%s wants to send"), st.alias);
		char count[64];
		snprintf(count, sizeof count, trn("%d file", "%d files", (long)st.files_total), st.files_total);
		snprintf(detail, sizeof detail, "%s \xC2\xB7 %s", count, size);
		break;
	}
	case UI_LS_RECEIVING: {
		char x[24], y[24], r[24];
		mb_text(x, sizeof x, st.bytes_done);
		mb_text(y, sizeof y, st.bytes_total);
		snprintf(r, sizeof r, "%u.%u", (unsigned)(st.rate_kbs / 1024), (unsigned)(st.rate_kbs % 1024 * 10 / 1024));
		/* TR: %s is the sending device's name: "Receiving from Pixel 8". */
		snprintf(status, sizeof status, tr("Receiving from %s"), st.alias);
		/* TR: the file being received and how many there are: "File 2 of 5". */
		snprintf(detail, sizeof detail, tr("File %1$d of %2$d"), /* the last file settled, DONE not yet in: n of n */
			st.files_done < st.files_total ? st.files_done + 1 : st.files_total, st.files_total);
		if (st.name[0]) { /* no name before the first PROGRESS */
			size_t at = strlen(detail);
			snprintf(detail + at, sizeof detail - at, " \xC2\xB7 %s", st.name);
		}
		/* TR: megabytes received, megabytes in all, then the speed: "12 MB of 80 MB · 2.4 MB/s". */
		snprintf(progress, sizeof progress, tr("%1$s MB of %2$s MB \xC2\xB7 %3$s MB/s"), x, y, r);
		snprintf(button, sizeof button, "%s", tr("Cancel"));
		bar = true;
		rows_bar_set(s.bar, st.bytes_done, st.bytes_total);
		break;
	}
	case UI_LS_FINISHED: /* still receiving: the page says so, with the last transfer's result under it */
		snprintf(status, sizeof status, "%s", tr("Visible as HiBy R1"));
		/* TR: first %s is the Wi-Fi network name, second the device's IP address: "on Home Wi-Fi · 192.168.1.20". */
		snprintf(detail, sizeof detail, tr("on %1$s \xC2\xB7 %2$s"), st.ssid, st.ip);
		/* TR: first %s is the result line ("3 files received"), second the folder they went to. */
		if (st.folder[0]) snprintf(progress, sizeof progress, tr("%1$s to %2$s"), st.result, st.folder);
		else snprintf(progress, sizeof progress, "%s", st.result);
		break;
	}
	show_line(s.status, status);
	show_line(s.detail, detail);
	show_line(s.progress, progress);
	lv_obj_set_flag(s.bar, LV_OBJ_FLAG_HIDDEN, !bar);
	lv_obj_set_flag(s.button, LV_OBJ_FLAG_HIDDEN, !button[0]);
	if (button[0]) lv_label_set_text(s.button_label, button);
	dacring_set(&s.ring, st.phase == UI_LS_WAITING || st.phase == UI_LS_FINISHED || st.phase == UI_LS_OFFER || st.phase == UI_LS_RECEIVING, NULL, false);
}

static void on_button(lv_event_t *e) {
	(void)e;
	const ui_actions_t *a = ui_actions();
	switch (s.phase) {
	case UI_LS_NO_NETWORK:
		s.to_wifi = true;
		nav_go(SCR_WIFI, 0);
		break;
	case UI_LS_FAILED:
		if (a && a->ls_retry) a->ls_retry();
		break;
	case UI_LS_RECEIVING:
		if (a && a->ls_cancel) a->ls_cancel();
		break;
	default:
		break;
	}
}

/* The button ends above the mini player (music can play while receiving), or near the screen's bottom without one; the
 * column over it. */
static void place(void) {
	int32_t y = 800 - KIT_STATUS_H - kit_bottom_pad() - KIT_BUTTON_H;
	lv_obj_set_y(s.button, y);
	lv_obj_set_height(s.col, y - 8 - COL_Y);
}

/* Showing the page starts receiving; hiding it stops (the app decides what keeps running). to_wifi is true only
 * when the page was left by its own Choose network button, and the flag is read and cleared here. */
static void show(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	(void)scroll_y;
	const ui_actions_t *a = ui_actions();
	s.to_wifi = false;
	place();
	if (a && a->ls_page) a->ls_page(true, false);
	refresh();
}

static void hide(void) {
	const ui_actions_t *a = ui_actions();
	bool to_wifi = s.to_wifi;
	s.to_wifi = false;
	if (a && a->ls_page) a->ls_page(false, to_wifi);
}

static int32_t scroll_y(void) {
	return 0;
}

void localsend_changed(void) {
	if (page_visible()) refresh();
}

void localsend_create(void) {
	lv_obj_t *root = nav_make_root();
	s.scr = (nav_screen_t){.root = root, .show = show, .scroll_y = scroll_y, .hide = hide};
	lv_obj_t *header = nav_header(root, "LocalSend", true);
	nav_header_set_large_title(header, true); /* no scroller is tracked: the large title is the title */
	kit_large_title(root, "LocalSend", KIT_TOPBAR_H);

	lv_obj_t *col = s.col = lv_obj_create(root);
	lv_obj_remove_style_all(col);
	lv_obj_set_pos(col, 0, COL_Y);
	lv_obj_set_width(col, 480);
	lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(col, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_row(col, 12, 0);
	lv_obj_set_style_pad_top(col, 24, 0);
	lv_obj_remove_flag(col, LV_OBJ_FLAG_SCROLLABLE);

	dacring_make(&s.ring, col, ICON_DOWNLOAD_SIMPLE);
	s.status = dacpage_line(col, type_title, ROLE_TEXT);
	s.detail = dacpage_line(col, type_secondary, ROLE_TEXT_DIM);
	s.bar = rows_bar_create(col, 0, 0, DACPAGE_TEXT_W);
	lv_obj_add_flag(s.bar, LV_OBJ_FLAG_HIDDEN);
	s.progress = dacpage_line(col, type_secondary, ROLE_TEXT_DIM);

	s.button = kit_button(root, KIT_BUTTON_PRIMARY, NULL, tr("Retry"), 16, 0, DACPAGE_CARD_W, on_button, NULL);
	s.button_label = kit_button_label(s.button);
	lv_obj_add_flag(s.button, LV_OBJ_FLAG_HIDDEN);
	place();
	nav_register(SCR_LOCALSEND, &s.scr);
}
