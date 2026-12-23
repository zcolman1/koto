#include "src/ui/scr_dac.h"

#include <stdio.h>
#include <string.h>

#include "src/core/lang.h"
#include "src/ui/cpanel.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/kit.h"
#include "src/ui/minibar.h"
#include "src/ui/nav.h"
#include "src/ui/nowplaying.h"
#include "src/ui/scr_dac_bt.h"
#include "src/ui/scr_dac_usb.h"
#include "src/ui/statusbar.h"
#include "src/ui/theme.h"
#include "src/ui/ui.h"

enum { ROW_USB, ROW_BT, N_ROWS };
#define ROWS_TOP (KIT_TOPBAR_H + KIT_LARGE_TITLE_H) /* in the page root, under the large title (as Library's) */

static struct {
	nav_screen_t scr;
	lv_obj_t *row[N_ROWS];
	char line[N_ROWS][64]; /* what each row shows: setting a line lays the page out, so only a new one is set */
} s;

static void set_line(int i, const char *line) {
	if (strcmp(s.line[i], line) == 0) return;
	snprintf(s.line[i], sizeof s.line[i], "%s", line);
	kit_hub_row_set(s.row[i], line, ROLE_TEXT_DIM, NULL);
}

/* Only one DAC mode runs at a time: while one does, the other's row says so and is off. */
static void refresh(void) {
	const ui_actions_t *a = ui_actions();
	ui_dac_state_t usb = {0};
	ui_btdac_state_t bt = {0};
	if (a && a->dac_state) a->dac_state(&usb);
	if (a && a->btdac_state) a->btdac_state(&bt);
	bool usb_on = usb.on || usb.starting, bt_on = bt.on || bt.starting;
	set_line(ROW_USB, usb_on ? trc("switch", "On") : bt_on ? tr("Bluetooth DAC is on") : tr("Computer or phone, USB-C"));
	kit_hub_row_set_enabled(s.row[ROW_USB], !bt_on);
	/* The paired sender the stack lists first (it keeps no recency). */
	set_line(ROW_BT, bt_on ? trc("switch", "On") : usb_on ? tr("USB DAC is on") : bt.npaired ? bt.paired[0] : tr("Phone or computer, wireless"));
	kit_hub_row_set_enabled(s.row[ROW_BT], !usb_on);
}

static void on_show(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	(void)scroll_y;
	kit_hub_rows_place(s.row, N_ROWS, ROWS_TOP);
	refresh();
}

static int32_t no_scroll(void) {
	return 0;
}

static void on_row(lv_event_t *e) {
	nav_go((screen_id_t)(intptr_t)lv_event_get_user_data(e), 0);
}

void dac_bar_sync(void) {
	const ui_actions_t *a = ui_actions();
	ui_dac_state_t st = {0};
	ui_btdac_state_t bt = {0};
	if (a && a->dac_state) a->dac_state(&st);
	if (a && a->btdac_state) a->btdac_state(&bt);
	screen_id_t top = nav_current_id();
	bool onboarding = ui_setup_active();
	bool hidden = st.on || st.starting || bt.on || bt.starting || top == SCR_DAC_USB || top == SCR_DAC_BT || onboarding;
	minibar_set_suppressed(hidden);
	nowplaying_set_blocked(hidden);
	statusbar_set_suppressed(onboarding);
	cpanel_set_blocked(onboarding);
}

void dac_changed(void) {
	dac_bar_sync();
	if (s.scr.root && !lv_obj_has_flag(s.scr.root, LV_OBJ_FLAG_HIDDEN)) refresh();
	dac_usb_changed();
	dac_bt_changed();
}

void dac_create(void) {
	lv_obj_t *root = nav_make_root();
	s.scr = (nav_screen_t){.root = root, .show = on_show, .scroll_y = no_scroll};
	lv_obj_t *header = nav_header(root, tr("DAC"), true);
	/* No scroller is tracked, so the bar's small title stays out and the large one is the title. */
	nav_header_set_large_title(header, true);
	kit_large_title(root, tr("DAC"), KIT_TOPBAR_H);
	s.row[ROW_USB] = kit_hub_row(root, ICON_USB, tr("USB DAC"), ROWS_TOP, false, on_row, (void *)(intptr_t)SCR_DAC_USB);
	s.row[ROW_BT] = kit_hub_row(root, ICON_BLUETOOTH, tr("Bluetooth DAC"), ROWS_TOP + KIT_ROW_HUB_H, true, on_row,
		(void *)(intptr_t)SCR_DAC_BT);
	nav_register(SCR_DAC, &s.scr);
	dac_usb_create();
	dac_bt_create();
	refresh();
}
