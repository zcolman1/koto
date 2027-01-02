#include "src/ui/scr_pageset.h"

#include <stdint.h>
#include <string.h>

#include "src/core/lang.h"
#include "src/core/prefs.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/kit.h"
#include "src/ui/nav.h"
#include "src/ui/nplogic.h"
#include "src/ui/pagebg.h"
#include "src/ui/scr_album.h"
#include "src/ui/scr_artist.h"
#include "src/ui/setfind.h"
#include "src/ui/style.h"
#include "src/ui/theme.h"

/* The grouped look of Settings (scr_sound.c). */
#define ROOT_H (800 - KIT_STATUS_H)
#define GROUP_H 48
#define GROUP_GAP 16
#define LABEL_GAP 8
#define LABEL_X 40
#define CARD_W 448
#define CHECK_W 40 /* the tick's room at a row's end */
#define VALUE_GAP 10
#define SWITCH_W 64

/* A row's tag in its user data: the look (0..NP_BG_COUNT - 1), REACH0 + the reach, or LAYOUT0 + the layout. */
#define REACH0 100
#define LAYOUT0 200

static struct {
	nav_screen_t scr;
	bool playlist;
	lv_obj_t *header, *title, *album_only[5];
	lv_obj_t *col; /* the scrolling column */
	lv_obj_t *look[NP_BG_COUNT], *reach[PAGEBG_REACH_COUNT], *layout[ALBUM_LAYOUTS]; /* each row's tick */
	lv_obj_t *zoom_sw; /* nav.hero_morph: cover zoom transitions on open, Back, and swipe back */
} s;

static void set_shown(lv_obj_t *o, bool shown) {
	if (shown) lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
	else lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
}

static bool zoom_on(void) {
	return strcmp(prefs_get("nav.hero_morph", "1"), "0") != 0;
}

static void refresh(void) {
	np_bg_t bg = s.playlist ? pagebg_playlist_bg() : pagebg_bg();
	pagebg_reach_t reach = s.playlist ? pagebg_playlist_reach() : pagebg_reach();
	for (int i = 0; i < NP_BG_COUNT; i++) set_shown(s.look[i], i == (int)bg);
	for (int i = 0; i < PAGEBG_REACH_COUNT; i++) set_shown(s.reach[i], i == (int)reach);
	for (int i = 0; i < ALBUM_LAYOUTS; i++) set_shown(s.layout[i], i == (int)album_page_layout());
	if (s.zoom_sw) lv_obj_set_state(s.zoom_sw, LV_STATE_CHECKED, zoom_on());
}

static void on_zoom(lv_event_t *e) {
	(void)e;
	bool on = !zoom_on();
	prefs_set("nav.hero_morph", on ? "1" : "0");
	nav_set_hero_morph(on);
	lv_obj_set_state(s.zoom_sw, LV_STATE_CHECKED, on);
}

static void on_row(lv_event_t *e) {
	int tag = (int)(intptr_t)lv_event_get_user_data(e);
	if (tag >= LAYOUT0) prefs_set("ui.album_layout", album_layout_name((album_layout_t)(tag - LAYOUT0)));
	else if (tag >= REACH0) prefs_set(s.playlist ? "ui.playlists_reach" : "ui.pages_reach", pagebg_reach_name((pagebg_reach_t)(tag - REACH0)));
	else prefs_set(s.playlist ? "ui.playlists" : "ui.pages", np_bg_name((np_bg_t)tag));
	if (!s.playlist) {
		album_page_bg_changed();
		artist_page_bg_changed();
	}
	refresh();
}

static void show(intptr_t arg, int32_t scroll_y) {
	s.playlist = arg != 0;
	const char *title = s.playlist ? tr("Playlists") : tr("Album pages");
	nav_header_set_title(s.header, title);
	kit_label_set(s.title, title);
	for (size_t i = 0; i < sizeof s.album_only / sizeof s.album_only[0]; i++) set_shown(s.album_only[i], !s.playlist);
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

/* A section label: capitals, caption size, at the bottom of a band of GROUP_H; then its card. */
static lv_obj_t *section(lv_obj_t *col, const char *name) {
	lv_obj_t *g = spacer(col, GROUP_H);
	kit_section_label(g, name, LABEL_X, GROUP_H - lv_font_get_line_height(type_caption) - LABEL_GAP);
	return kit_card_group(col);
}

/* A row of a card: its name, and at its end the tick it shows while it is the pick. */
static lv_obj_t *make_row(lv_obj_t *card, const char *name, int tag, bool last) {
	lv_obj_t *r = kit_setting_row(card, name, last);
	lv_obj_add_event_cb(r, on_row, LV_EVENT_CLICKED, (void *)(intptr_t)tag);
	lv_obj_set_width(lv_obj_get_child(r, 0), CARD_W - 2 * KIT_MARGIN - CHECK_W);
	lv_obj_t *tick = kit_icon(r, &icons_r24, ICON_CHECK, ROLE_ACCENT);
	lv_obj_align(tick, LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
	return tick;
}

void pageset_page_create(void) {
	lv_obj_t *root = nav_make_root();
	s.scr = (nav_screen_t){.root = root, .show = show, .scroll_y = scroll_y, .grouped = true};
	style_bg(root, ROLE_BG_GROUPED);
	lv_obj_t *header = s.header = nav_header(root, tr("Album pages"), true);
	/* The settings search opens the page with no argument: the album pages'. */
	setfind_page(&(setfind_page_t){.page = SCR_PAGESET, .title = tr("Album pages")});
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
	s.title = kit_large_title(spacer(col, KIT_LARGE_TITLE_H), tr("Album pages"), 0);

	lv_obj_t *card = section(col, tr("Layout"));
	s.album_only[0] = lv_obj_get_child(col, -2);
	s.album_only[1] = card;
	for (int i = 0; i < ALBUM_LAYOUTS; i++)
		s.layout[i] = make_row(card, tr(album_layout_label((album_layout_t)i)), LAYOUT0 + i, i == ALBUM_LAYOUTS - 1);
	card = section(col, tr("Background"));
	for (int i = 0; i < NP_BG_COUNT; i++) s.look[i] = make_row(card, tr(np_bg_label((np_bg_t)i)), i, i == NP_BG_COUNT - 1);
	card = section(col, tr("Reaches"));
	for (int i = 0; i < PAGEBG_REACH_COUNT; i++)
		s.reach[i] = make_row(card, tr(pagebg_reach_label((pagebg_reach_t)i)), REACH0 + i, i == PAGEBG_REACH_COUNT - 1);
	s.album_only[2] = spacer(col, GROUP_GAP);
	card = section(col, tr("Transitions"));
	s.album_only[3] = lv_obj_get_child(col, -2);
	s.album_only[4] = card;
	lv_obj_t *r = kit_setting_row(card, tr("Zoom from cover"), true);
	setfind_add(&(setfind_row_t){.page = SCR_PAGESET, .name = tr("Zoom from cover"), .words = SET_WORDS("animation, transition, motion"), .row = r});
	lv_obj_add_event_cb(r, on_zoom, LV_EVENT_CLICKED, NULL);
	lv_obj_set_width(lv_obj_get_child(r, 0), CARD_W - 2 * KIT_MARGIN - SWITCH_W - VALUE_GAP);
	s.zoom_sw = kit_switch(r);
	lv_obj_remove_flag(s.zoom_sw, LV_OBJ_FLAG_CLICKABLE); /* the row takes the tap */
	lv_obj_align(s.zoom_sw, LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
	nav_register(SCR_PAGESET, &s.scr);
}
