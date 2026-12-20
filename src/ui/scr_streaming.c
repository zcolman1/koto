#include "src/ui/scr_streaming.h"

#include <stdio.h>
#include <string.h>

#include "src/core/lang.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/kit.h"
#include "src/ui/nav.h"
#include "src/ui/scr_spotify.h"
#include "src/ui/ui.h"

#define ROWS_TOP (KIT_TOPBAR_H + KIT_LARGE_TITLE_H) /* in the page root, under the large title */

static struct {
	nav_screen_t scr;
	lv_obj_t *row[SVC_COUNT], *podcasts, *radio;
	char line[SVC_COUNT][sizeof(((ui_sp_state_t *)0)->user) + 16]; /* what the rows show, so a refresh that changes nothing sets nothing */
} s;

/* Each account's name, "Needs Premium", "Couldn't load" (a saved login, stopped or offline), else "Not signed in" (the helpers are asked for it when the screen shows). */
static void refresh(void) {
	const ui_actions_t *a = ui_actions();
	for (int i = 0; i < SVC_COUNT; i++) {
		ui_sp_state_t st = {0};
		if (a && a->sp_state) a->sp_state((sp_service_t)i, &st);
		const char *line = st.state == UI_SP_SIGNED_IN && st.user[0] ? st.user
						   : st.state == UI_SP_NOT_PREMIUM ? tr("Needs Premium")
						   : st.saved ? tr("Couldn't load") : tr("Not signed in");
		if (strcmp(line, s.line[i]) == 0) continue;
		snprintf(s.line[i], sizeof s.line[i], "%s", line);
		kit_hub_row_set(s.row[i], line, ROLE_TEXT_DIM, NULL);
	}
}

static void on_row(lv_event_t *e) {
	nav_go((intptr_t)lv_event_get_user_data(e) == SVC_TIDAL ? SCR_TIDAL : SCR_SPOTIFY, 0);
}

static void on_podcasts(lv_event_t *e) {
	(void)e;
	nav_go(SCR_PODCASTS, 0);
}

static void on_radio(lv_event_t *e) {
	(void)e;
	nav_go(SCR_RADIO, 0);
}

static void show(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	(void)scroll_y;
	sp_family_show(SVC_COUNT); /* the helpers run, so the lines can name the accounts */
	refresh();
	kit_hub_row_set_enabled(s.podcasts, ui_userdata() != NULL); /* the shows live in the card's user.db */
	kit_hub_row_set_enabled(s.radio, ui_userdata() != NULL);    /* and the stations */
}

static void hide(void) {
	sp_family_hide();
}

static int32_t scroll_y(void) {
	return 0;
}

void streaming_changed(void) {
	if (s.scr.root && !lv_obj_has_flag(s.scr.root, LV_OBJ_FLAG_HIDDEN)) refresh();
}

void streaming_create(void) {
	lv_obj_t *root = nav_make_root();
	s.scr = (nav_screen_t){.root = root, .show = show, .scroll_y = scroll_y, .hide = hide};
	lv_obj_t *header = nav_header(root, tr("Online"), true);
	nav_header_set_large_title(header, true); /* no scroller is tracked: the large title is the title */
	kit_large_title(root, tr("Online"), KIT_TOPBAR_H);
	for (int i = 0; i < SVC_COUNT; i++) {
		s.row[i] = kit_hub_row(root, i == SVC_TIDAL ? ICON_TIDAL_LOGO : ICON_SPOTIFY_LOGO, i == SVC_TIDAL ? "TIDAL" : "Spotify",
			ROWS_TOP + i * KIT_ROW_HUB_H, false, on_row, (void *)(intptr_t)i);
		kit_hub_row_set(s.row[i], tr("Not signed in"), ROLE_TEXT_DIM, NULL);
		snprintf(s.line[i], sizeof s.line[i], "%s", tr("Not signed in"));
	}
	s.podcasts = kit_hub_row(root, ICON_MICROPHONE, tr("Podcasts"), ROWS_TOP + SVC_COUNT * KIT_ROW_HUB_H, false, on_podcasts, NULL);
	s.radio = kit_hub_row(root, ICON_RADIO, tr("Radio"), ROWS_TOP + (SVC_COUNT + 1) * KIT_ROW_HUB_H, true, on_radio, NULL);
	nav_register(SCR_STREAMING, &s.scr);
}
