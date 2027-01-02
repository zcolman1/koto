#include "src/ui/ui.h"

#include <math.h>
#include <stdlib.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/statvfs.h>
#include <time.h>

#include "src/core/lang.h"
#include "src/core/prefs.h"
#include "src/core/uigate.h"
#include "src/core/utf8.h"
#include "src/device/display.h"
#include "src/ui/backdrop.h"
#include "src/ui/coverflow.h"
#include "src/ui/cpanel.h"
#include "src/ui/emptypage.h"
#include "src/ui/files.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/kbdlogic.h"
#include "src/ui/kit.h"
#include "src/ui/lockscreen.h"
#include "src/ui/minibar.h"
#include "src/ui/nav.h"
#include "src/ui/nighttint.h"
#include "src/ui/nowplaying.h"
#include "src/ui/npbook.h"
#include "src/ui/recapview.h"
#include "src/ui/rows.h"
#include "src/ui/scr_album.h"
#include "src/ui/scr_albums.h"
#include "src/ui/scr_ambient.h"
#include "src/ui/scr_artist.h"
#include "src/ui/scr_artists.h"
#include "src/ui/scr_bluetooth.h"
#include "src/ui/scr_btdevice.h"
#include "src/ui/scr_dac_bt.h"
#include "src/ui/scr_lastfm.h"
#include "src/ui/scr_lastfm_signin.h"
#include "src/ui/scr_accent.h"
#include "src/ui/scr_lists.h"
#include "src/ui/scr_dac.h"
#include "src/ui/scr_dac_usb.h"
#include "src/ui/scr_bookauthors.h"
#include "src/ui/scr_books.h"
#include "src/ui/scr_finished.h"
#include "src/ui/scr_bookseries.h"
#include "src/ui/scr_folders.h"
#include "src/ui/scr_genres.h"
#include "src/ui/scr_home.h"
#include "src/ui/scr_library.h"
#include "src/ui/scr_history.h"
#include "src/ui/scr_playlist.h"
#include "src/ui/scr_pladd.h"
#include "src/ui/scr_filename.h"
#include "src/ui/scr_plname.h"
#include "src/ui/scr_playlists.h"
#include "src/ui/scr_podsearch.h"
#include "src/ui/scr_queue.h"
#include "src/ui/scr_search.h"
#include "src/ui/scr_datetime.h"
#include "src/ui/scr_eqedit.h"
#include "src/ui/scr_loading.h"
#include "src/ui/scr_setup.h"
#include "src/ui/scr_sp_lists.h"
#include "src/ui/scr_spsearch.h"
#include "src/ui/scr_spotify.h"
#include "src/ui/scr_more.h"
#include "src/ui/scr_recap.h"
#include "src/ui/scr_streaming.h"
#include "src/ui/scr_podcasts.h"
#include "src/ui/scr_radio.h"
#include "src/ui/scr_radiosearch.h"
#include "src/ui/scr_show.h"
#include "src/ui/scr_localsend.h"
#include "src/ui/lssheet.h"
#include "src/ui/scr_setsearch.h"
#include "src/ui/scr_settings.h"
#include "src/ui/scr_eq.h"
#include "src/ui/scr_filepick.h"
#include "src/ui/scr_cptiles.h"
#include "src/ui/scr_buttons.h"
#include "src/ui/scr_lockset.h"
#include "src/ui/scr_npset.h"
#include "src/ui/scr_npprofname.h"
#include "src/ui/scr_night.h"
#include "src/ui/scr_pageset.h"
#include "src/ui/scr_sound.h"
#include "src/ui/scr_tracks.h"
#include "src/ui/scr_wifi.h"
#include "src/ui/scr_zones.h"
#include "src/ui/scr_wifijoin.h"
#include "src/ui/spinner.h"
#include "src/ui/powerpage.h"
#include "src/ui/sheet.h"
#include "src/ui/statusbar.h"
#include "src/ui/style.h"
#include "src/ui/theme.h"
#include "src/ui/thumbs.h"
#include "src/ui/touch.h"
#include "src/ui/trackmeta.h"
#include "src/ui/vlist.h"

#define TOAST_MS 3000
#define TOAST_BOTTOM (kit_content_bottom() - 4) /* the toast's bottom edge, y 704: just over the mini player (788 without one) */
#define TOAST_KBD_BOTTOM (800 - KBD_H - 12) /* ... over an on-screen keyboard, clear of its top row */
#define TOAST_W 448 /* at most */
#define TOAST_PAD_V 12
#define TOAST_PAD_H 16
#define TOAST_RADIUS 16
#define TOAST_ICON_GAP 10
#define TOAST_FADE_MS 150
#define TOAST_UNDO_H 80 /* one with Undo is TOAST_W x this, the button all its height */
#define TOAST_UNDO_PAD 24 /* Undo's room at either side of its word */
#define TOAST_UNDO_MIN 112 /* the button's width at least ... */
#define TOAST_UNDO_MAX 200 /* ... and at most */
#define EDGE_W 1 /* the outline of what floats over the pages (float_look) */
#define PILL_H 48
#define PILL_GAP 12 /* the pill above the toast's place */
#define PILL_FADE_MS 150
/* The volume pop-up: a tall pill at the right edge, centred on the volume rocker, as a phone's. The rocker
 * spans screen rows ~221-384 (HiBy's front render: body 422 px, display 333 px = 800 rows, the rocker
 * 92-160 px under the display's top; a side photo agrees), so its centre is row ~303. */
/* At rest a slim line, no speaker or level: they show as a touch grows it into a pill of the size set
 * (ui.volume_size, 0-100): from the small one (VOL_PILL_W x VOL_H) to the large (VOL_BIG_W x VOL_BIG_H), centred on
 * the rocker but never above VOL_BIG_Y. */
#define VOL_W 14
#define VOL_PILL_W 56
#define VOL_TOUCH 24 /* the line takes touches this far round it */
#define VOL_H 240
#define VOL_Y (303 - VOL_H / 2)
#define VOL_ICON_BOTTOM 16 /* the speaker's bottom, above the pill's */
#define VOL_LEVEL_TOP 14   /* the level's top, under the pill's */
#define VOL_MS 1500
#define VOL_FADE_MS 150
/* Touched, the pill grows into a bigger one at the same edge, just under the status bar, for a finer drag: still a
 * pill (its radius half its width), the speaker and level larger. */
#define VOL_GROW_MS 240   /* a spring: most of the way in ~90 ms, a ~1.5 % overshoot, settled by the end */
#define VOL_SHRINK_MS 200 /* a stiffer spring, no overshoot */
#define VOL_BIG_W 112
#define VOL_BIG_H 480
#define VOL_BIG_Y (KIT_STATUS_H + 16)
#define VOL_SLIDE 24     /* it comes in from the edge by this as it fades in, and goes back out */
#define VOL_FILL_MS 90   /* a key's step: the fill eases to the new level */
#define VOL_STRETCH 28   /* a drag past either end stretches the pill, at most this far */
#define VOL_STRETCH_K 80 /* the drag past the end that stretches it half of VOL_STRETCH */
#define VOL_SPRING_MS 220
#define VOL_DIM_OPA 51 /* grown, the rest of the screen dims by 20 % black (a sheet's is 40 %) */

static struct {
	library_t *lib;
	userdata_t *ud;
	const ui_actions_t *act;
	char playing_path[512];
	char playing_book[512];
	char playing_was[512]; /* the path before playing_path */
	char playing_origin[600]; /* the page its queue came from (origin.h), "" for none */
	bool playing;
	ui_start_t start; /* ui_play_start */
	bool ring;		  /* the play buttons' ring is due (ui_play_ring) */
	uint32_t ring_at; /* since when */
	lv_timer_t *ring_timer;
	lv_obj_t *toast, *toast_icon, *toast_text; /* the pill, its glyph (hidden when none) and its text */
	lv_obj_t *toast_undo, *undo_said, *undo_what, *undo_btn; /* what one with Undo shows instead, and its button */
	void (*undo)(void); /* the button's; NULL: a toast without one, or it was pressed */
	bool undo_down;		/* a finger is on the glass, wherever it came down */
	bool undo_owns;		/* the touch under way began on the button: no page gesture hears it */
	lv_timer_t *toast_timer; /* NULL: hidden, or fading out */
	uint32_t toast_ms;		 /* its period */
	bool keyboard;           /* an on-screen keyboard is up: the toast and the pill stand over it */
	/* The volume pop-up: the pill, the fill rising in it (it clips its own copies of the glyph and the level,
	 * drawn on the fill's colour), the glyph and level on the pill's, and its timer. */
	lv_obj_t *vol_dim; /* the whole screen under the pill, dimmed as it grows */
	lv_obj_t *vol, *vol_fill, *vol_icon, *vol_level, *vol_icon_on, *vol_level_on;
	lv_timer_t *vol_timer;
	bool vol_on; /* shown, or fading in */
	int vol_level_v, vol_max; /* the level shown, of max */
	int32_t vol_t;            /* 0 the pill ... 1000 the big pill (vol_geometry) */
	bool vol_pressing; /* a finger on it: the pill grown */
	bool vol_owns;     /* the touch under way began on the pill: no page gesture hears it */
	int vol_size;      /* what a touch grows it into: 0 the small pill ... 100 the large (ui.volume_size) */
	bool vol_preview;  /* shown grown for Sound's size sheet: no touches, no dim */
	int vol_step;      /* the volume step the status bar shows: the preview's level before any pop-up */
	bool vol_shown_once; /* a pop-up has set vol_level_v and vol_max */
	int32_t vol_y0;           /* the drag's start */
	int vol_v0;               /* the level there */
	int32_t vol_fill_q;       /* the fill shown, in 1/16 levels (it eases to vol_level_v * 16) */
	int32_t vol_stretch;      /* px past an end: > 0 up (past the top), < 0 down */
	lv_obj_t *pill, *pill_spinner, *pill_text;
	bool pill_on;	  /* shown, or fading in */
	bool covers_on; /* the pill has switched to the cover text */
	size_t covers_added; /* sets the running cover pass has made so far */
	bool scanning; /* from LIB_SCAN_STARTED to LIB_SCAN_DONE or LIB_SCAN_FAILED */
	ui_actions_t own; /* act's, the plays wrapped (play_actions) */
	bool np_on_play;  /* ui.np_on_play: Now Playing opens at a play */
	bool started;     /* true once ui_create finishes */
	uint32_t lib_gen; /* bumped on any library, favourite, card or fileop change */
} ui;

library_t *ui_library(void) {
	return ui.lib;
}

bool ui_card_space(uint64_t *avail, uint64_t *total) {
	struct statvfs v;
	if (!ui.lib || statvfs(library_root(ui.lib), &v) != 0 || !v.f_blocks) return false;
	if (total) *total = (uint64_t)v.f_blocks * v.f_frsize;
	if (avail) *avail = (uint64_t)v.f_bavail * v.f_frsize;
	return true;
}

uint32_t ui_library_gen(void) {
	return ui.lib_gen;
}

userdata_t *ui_userdata(void) {
	return ui.ud;
}

const ui_actions_t *ui_actions(void) {
	return ui.act ? &ui.own : NULL;
}

const char *ui_playing_path(void) {
	return ui.playing_path;
}

const char *ui_playing_origin(void) {
	return ui.playing_origin;
}

const char *ui_playing_was(void) {
	return ui.playing_was;
}

const char *ui_playing_book(void) {
	return ui.playing_book;
}

bool ui_is_playing(void) {
	return ui.playing;
}

bool ui_scanning(void) {
	return ui.scanning;
}

bool ui_go(const char *page) {
	/* The pages of the library need one open: without it Home's card stands in, and these stay closed. */
	static const struct {
		const char *name;
		screen_id_t id;
		bool needs_library;
	} pages[] = {
		{"library", SCR_LIBRARY, true}, {"albums", SCR_ALBUMS, true}, {"artists", SCR_ARTISTS, true},
		{"tracks", SCR_TRACKS, true}, {"genres", SCR_GENRES, true}, {"books", SCR_BOOKS, true}, {"playlists", SCR_PLAYLISTS, true},
		{"folders", SCR_FOLDERS, true}, {"files", SCR_FILES, true}, {"search", SCR_SEARCH, true}, {"podsearch", SCR_POD_SEARCH, false}, {"settings", SCR_SETTINGS, false}, {"settings-search", SCR_SET_SEARCH, false},
		{"display", SCR_SET_DISPLAY, false}, {"colour", SCR_COLOUR, false}, {"controls", SCR_SET_CONTROLS, false}, {"power", SCR_SET_POWER, false}, {"library-settings", SCR_SET_LIBRARY, false}, {"system", SCR_SET_SYSTEM, false},
		{"bluetooth", SCR_BLUETOOTH, false}, {"lastfm", SCR_LASTFM, false}, {"lastfm-signin", SCR_LASTFM_SIGNIN, false}, {"wifi", SCR_WIFI, false}, {"datetime", SCR_DATETIME, false}, {"lists", SCR_LISTS, false}, {"accenton", SCR_ACCENT_ON, false},
		{"streaming", SCR_STREAMING, false}, {"podcasts", SCR_PODCASTS, false}, {"radio", SCR_RADIO, false}, {"radio-search", SCR_RADIO_SEARCH, false}, {"spotify", SCR_SPOTIFY, false}, {"tidal", SCR_TIDAL, false}, {"localsend", SCR_LOCALSEND, false}, {"more", SCR_MORE, false}, {"listening-stats", SCR_LISTENING_STATS, false}, {"recap", SCR_RECAP, false}, {"ambient", SCR_AMBIENT, false}, {"sound", SCR_SOUND, false}, {"lockset", SCR_LOCKSET, false}, {"npset", SCR_NPSET, false}, {"npprofname", SCR_NPPROF_NAME, false}, {"cptiles", SCR_CPTILES, false}, {"cp-tiles", SCR_CP_TILES, false}, {"cp-widgets", SCR_CP_WIDGETS, false}, {"buttons", SCR_BUTTONS, false}, {"night", SCR_NIGHT, false}, {"pageset", SCR_PAGESET, false}, {"eq", SCR_EQ, false}, {"filepick", SCR_FILEPICK, true}, {"loading", SCR_LOADING, false}, {"setup", SCR_SETUP, false},
	};
	if (!page) return false;
	if (strcmp(page, "home") == 0) {
		nav_home();
		return true;
	}
	if (strcmp(page, "dac") == 0) { /* the USB DAC page, with the DAC mode list under it */
		if (nav_current_id() == SCR_DAC_USB) return true; /* the cable's start, with the page open */
		nav_jump_next(); /* the cable's start: not a tap on a page */
		if (nav_current_id() != SCR_DAC) nav_jump_state(SCR_DAC, 0, NULL);
		nav_jump_next();
		nav_jump_state(SCR_DAC_USB, 0, NULL);
		return true;
	}
	for (size_t i = 0; i < sizeof pages / sizeof pages[0]; i++) {
		if (strcmp(page, pages[i].name) != 0) continue;
		if (pages[i].needs_library && !ui_library()) return false;
		if (!nav_registered(pages[i].id)) return false; /* a page not built yet is unknown */
		if (pages[i].id == SCR_SEARCH) search_reset();
		nav_go(pages[i].id, pages[i].id == SCR_LOADING ? 1 : 0);
		return true;
	}
	return false;
}

/* What floats over the pages (the toast, the pill, the volume): a card with a hairline round it, so it stands out from
 * a grouped page and from a plain one in both appearances. The border counts as padding: a caller takes EDGE_W off its own. */
static void float_look(lv_obj_t *o) {
	style_bg(o, ROLE_CARD);
	style_apply(o, PROP_BORDER, ROLE_SEP_CARD, 0);
	lv_obj_set_style_border_width(o, EDGE_W, 0);
}

/* The toast's bottom edge now. */
static int32_t toast_bottom(void) {
	return ui.keyboard ? TOAST_KBD_BOTTOM : TOAST_BOTTOM;
}

/* The pill sits PILL_GAP above the toast's place: above a one-line toast standing on
 * toast_bottom, or above the toast itself while a taller one shows. So neither covers the
 * other, and a toast moves only with a keyboard. */
static void place_pill(void) {
	if (!ui.pill) return;
	int32_t h = lv_font_get_line_height(type_body) + 2 * TOAST_PAD_V;
	if (!lv_obj_has_flag(ui.toast, LV_OBJ_FLAG_HIDDEN)) {
		lv_obj_update_layout(ui.toast);
		if (lv_obj_get_height(ui.toast) > h) h = lv_obj_get_height(ui.toast);
	}
	lv_obj_align(ui.pill, LV_ALIGN_BOTTOM_MID, 0, -(800 - toast_bottom() + h + PILL_GAP));
}

static void place_toast(void) {
	lv_obj_align(ui.toast, LV_ALIGN_BOTTOM_MID, 0, -(800 - toast_bottom()));
	place_pill();
}

/* keyboard.c's (keyboard_show): an on-screen keyboard came up or went. */
void ui_keyboard_changed(bool up) {
	if (ui.keyboard == up) return;
	ui.keyboard = up;
	if (ui.toast) place_toast(); /* not made yet: the pages, and their keyboards, come first */
}

static void toast_opa(void *obj, int32_t v) {
	lv_obj_set_style_opa(obj, (lv_opa_t)v, 0);
}

/* Off the screen, at once. */
static void toast_gone(void) {
	ui.undo = NULL;
	lv_anim_delete(ui.toast, toast_opa);
	lv_obj_set_style_opa(ui.toast, LV_OPA_TRANSP, 0); /* so the next one fades in */
	lv_obj_add_flag(ui.toast, LV_OBJ_FLAG_HIDDEN);
	place_pill();
}

static void toast_faded_out(lv_anim_t *a) {
	(void)a;
	if (!ui.toast_timer) toast_gone();
}

/* From the opacity it has: a toast shown while the last one fades out comes back from there. */
static void toast_fade(bool in) {
	lv_anim_delete(ui.toast, toast_opa);
	int32_t from = lv_obj_get_style_opa(ui.toast, 0);
	if (in && from == LV_OPA_COVER) return; /* a new text on the one that shows */
	lv_anim_t a;
	lv_anim_init(&a);
	lv_anim_set_var(&a, ui.toast);
	lv_anim_set_exec_cb(&a, toast_opa);
	lv_anim_set_values(&a, from, in ? LV_OPA_COVER : LV_OPA_TRANSP);
	lv_anim_set_duration(&a, TOAST_FADE_MS);
	if (!in) lv_anim_set_completed_cb(&a, toast_faded_out);
	lv_anim_start(&a);
}

static void toast_expired(lv_timer_t *t) {
	(void)t;
	ui.toast_timer = NULL; /* a repeat_count of 1 deletes the timer after this */
	toast_fade(false);
}

lv_obj_t *ui_toast_obj(void) {
	return ui.toast;
}

lv_obj_t *ui_pill_obj(void) {
	return ui.pill;
}

void ui_toast_hide(void) {
	if (!ui.toast) return;
	if (ui.toast_timer) {
		lv_timer_delete(ui.toast_timer);
		ui.toast_timer = NULL;
	}
	toast_gone();
}

#ifdef R1_HOST
void ui_toast_more(uint32_t ms) {
	if (ui.toast_timer) lv_timer_set_period(ui.toast_timer, ui.toast_ms += ms);
}
#endif

/* The toast is up with what it says now, for ms from now. */
static void toast_up(uint32_t ms) {
	lv_obj_remove_flag(ui.toast, LV_OBJ_FLAG_HIDDEN);
	place_pill();
	ui.toast_ms = ms;
	if (ui.toast_timer) {
		lv_timer_set_period(ui.toast_timer, ms);
		lv_timer_reset(ui.toast_timer);
	} else {
		ui.toast_timer = lv_timer_create(toast_expired, ms, NULL);
		lv_timer_set_repeat_count(ui.toast_timer, 1);
	}
	toast_fade(true);
}

/* The look with Undo (a fixed size, its parts placed by hand) or the plain one, as wide as its text. */
static void toast_look(bool undo) {
	lv_obj_set_flag(ui.toast_undo, LV_OBJ_FLAG_HIDDEN, !undo);
	lv_obj_set_flag(ui.toast_text, LV_OBJ_FLAG_HIDDEN, undo);
	if (undo) lv_obj_add_flag(ui.toast_icon, LV_OBJ_FLAG_HIDDEN);
	lv_obj_set_style_pad_ver(ui.toast, undo ? 0 : TOAST_PAD_V - EDGE_W, 0);
	lv_obj_set_style_pad_hor(ui.toast, undo ? 0 : TOAST_PAD_H - EDGE_W, 0);
}

/* Use the actual glyph font when reserving space for wrapped messages. */
static void toast_message(const lv_font_t *font, role_t role, const char *glyph, const char *fmt, va_list ap) {
	if (!ui.toast) return;
	char text[256];
	vsnprintf(text, sizeof text, fmt, ap);
	utf8_cut_end(text);
	ui.undo = NULL;
	toast_look(false);
	int32_t text_w = TOAST_W - 2 * TOAST_PAD_H;
	if (glyph && *glyph) {
		lv_point_t g;
		lv_text_get_size(&g, glyph, font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
		text_w -= g.x + TOAST_ICON_GAP;
		style_text(ui.toast_icon, font, role);
		lv_label_set_text(ui.toast_icon, glyph);
		lv_obj_remove_flag(ui.toast_icon, LV_OBJ_FLAG_HIDDEN);
	} else {
		lv_obj_add_flag(ui.toast_icon, LV_OBJ_FLAG_HIDDEN);
	}
	lv_obj_set_style_max_width(ui.toast_text, text_w, 0);
	lv_label_set_text(ui.toast_text, text);
	toast_up(TOAST_MS);
}

void ui_toast(const char *fmt, ...) {
	va_list ap;
	va_start(ap, fmt);
	toast_message(&icons_r24, ROLE_TEXT, NULL, fmt, ap);
	va_end(ap);
}

void ui_toast_status(toast_kind_t kind, const char *fmt, ...) {
	va_list ap;
	va_start(ap, fmt);
	if (kind == TOAST_ERROR) toast_message(&icons_f24, ROLE_REMOVE_TEXT, ICON_X_CIRCLE, fmt, ap);
	else if (kind == TOAST_BATTERY_EMPTY) toast_message(&icons_r28, ROLE_REMOVE_TEXT, ICON_BATTERY_EMPTY, fmt, ap);
	else if (kind == TOAST_BATTERY_LOW) toast_message(&icons_r28, ROLE_REMOVE_TEXT, ICON_BATTERY_LOW, fmt, ap);
	else toast_message(&icons_r28, ROLE_ACCENT, ICON_BATTERY_CHARGING, fmt, ap);
	va_end(ap);
}

void ui_toast_icon(const char *glyph, const char *fmt, ...) {
	va_list ap;
	va_start(ap, fmt);
	toast_message(&icons_r24, ROLE_TEXT, glyph, fmt, ap);
	va_end(ap);
}

void ui_toast_undo(const char *said, const char *what, void (*undo)(void)) {
	if (!ui.toast) return;
	char line[256];
	snprintf(line, sizeof line, "%s", what);
	utf8_cut_end(line);
	kit_label_set(ui.undo_said, said);
	kit_label_set(ui.undo_what, line);
	ui.undo = undo;
	toast_look(true);
	toast_up(TOAST_MS);
}

void ui_toast_undo_drop(void (*undo)(void)) {
	if (ui.undo && (!undo || ui.undo == undo)) ui_toast_hide();
}

static bool on_undo(int32_t x, int32_t y) {
	lv_area_t a;
	lv_obj_get_coords(ui.undo_btn, &a);
	return x >= a.x1 && x <= a.x2 && y >= a.y1 && y <= a.y2;
}

bool ui_toast_touch(bool pressed, int32_t x, int32_t y) {
	bool was = ui.undo_owns;
	if (!pressed) ui.undo_owns = false;
	else if (!was && !ui.undo_down) ui.undo_owns = ui.undo && on_undo(x, y);
	ui.undo_down = pressed;
	/* A finger on it holds the toast, one fading out too. */
	if (pressed && ui.undo_owns && ui.undo) {
		if (ui.toast_timer) lv_timer_reset(ui.toast_timer);
		else toast_up(TOAST_MS);
	}
	return was || ui.undo_owns;
}

/* A finger that slid off the button before it lifted does nothing. */
static void undo_clicked(lv_event_t *e) {
	lv_point_t p;
	lv_indev_t *indev = lv_event_get_indev(e);
	void (*undo)(void) = ui.undo;
	if (!undo || !indev) return;
	lv_indev_get_point(indev, &p);
	if (!on_undo(p.x, p.y)) return;
	ui_toast_hide(); /* once only; what undo toasts comes in its place */
	undo();
}

static void make_undo(void) {
	const int32_t w = TOAST_W - 2 * EDGE_W, h = TOAST_UNDO_H - 2 * EDGE_W;
	ui.toast_undo = lv_obj_create(ui.toast);
	lv_obj_remove_style_all(ui.toast_undo);
	lv_obj_set_size(ui.toast_undo, w, h);
	lv_obj_remove_flag(ui.toast_undo, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(ui.toast_undo, LV_OBJ_FLAG_HIDDEN);

	/* TR: the button of a toast ("Playing next"): takes the tracks out of the queue again. 150 px at the most */
	const char *word = tr("Undo");
	lv_point_t sz;
	lv_text_get_size(&sz, word, type_headline, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
	int32_t bw = LV_CLAMP(TOAST_UNDO_MIN, sz.x + 2 * TOAST_UNDO_PAD, TOAST_UNDO_MAX);
	ui.undo_btn = lv_obj_create(ui.toast_undo);
	lv_obj_remove_style_all(ui.undo_btn);
	lv_obj_set_size(ui.undo_btn, bw, h);
	lv_obj_align(ui.undo_btn, LV_ALIGN_RIGHT_MID, 0, 0);
	lv_obj_set_style_radius(ui.undo_btn, TOAST_RADIUS - EDGE_W, 0);
	style_press_only(ui.undo_btn, ROLE_PRESSED);
	lv_obj_remove_flag(ui.undo_btn, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_event_cb(ui.undo_btn, undo_clicked, LV_EVENT_CLICKED, NULL);
	lv_obj_t *l = lv_label_create(ui.undo_btn);
	style_text(l, type_headline, ROLE_ACCENT);
	lv_label_set_text(l, word);
	lv_obj_center(l);

	lv_obj_t *line = lv_obj_create(ui.toast_undo);
	lv_obj_remove_style_all(line);
	lv_obj_set_size(line, EDGE_W, h);
	lv_obj_set_x(line, w - bw - EDGE_W);
	style_bg(line, ROLE_SEP_CARD);
	lv_obj_remove_flag(line, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);

	int32_t x = TOAST_PAD_H - EDGE_W, tw = w - bw - EDGE_W - x - 12;
	int32_t h1 = lv_font_get_line_height(type_body), y = (h - h1 - lv_font_get_line_height(type_secondary)) / 2;
	ui.undo_said = kit_label(ui.toast_undo, type_body, ROLE_TEXT, tw);
	lv_obj_set_pos(ui.undo_said, x, y);
	ui.undo_what = kit_label(ui.toast_undo, type_secondary, ROLE_TEXT_DIM, tw);
	lv_obj_set_pos(ui.undo_what, x, y + h1);
}

/* ---- the volume pop-up ------------------------------------------------------ */

/* The width a touch grows it to. */
static int32_t vol_grown_w(void) {
	return VOL_PILL_W + (VOL_BIG_W - VOL_PILL_W) * ui.vol_size / 100;
}

/* The height a touch grows it to: the whole range of a drag. */
static int32_t vol_span(void) {
	return VOL_H + (VOL_BIG_H - VOL_H) * ui.vol_size / 100;
}

/* Its place now: from the line (0) to the pill a touch grows it into (1000), and back as it lets go. */
static void vol_geometry(int32_t t, int32_t *x, int32_t *y, int32_t *w, int32_t *h, int32_t *r) {
	int32_t x0 = 480 - 12 - VOL_W;
	int32_t bw = vol_grown_w(), bh = vol_span();
	int32_t bx = 480 - 12 - bw, by = 303 - bh / 2;
	if (by < VOL_BIG_Y) by = VOL_BIG_Y;
	*x = x0 + (bx - x0) * t / 1000;
	*y = VOL_Y + (by - VOL_Y) * t / 1000;
	*w = VOL_W + (bw - VOL_W) * t / 1000;
	*h = VOL_H + (bh - VOL_H) * t / 1000;
	*r = VOL_W / 2 + (bw / 2 - VOL_W / 2) * t / 1000;
}

/* The speaker for level: crossed out at 0, one wave up to half, two above. */
static const char *vol_glyph(int level) {
	return level <= 0 ? ICON_SPEAKER_X : level * 2 <= ui.vol_max ? ICON_SPEAKER_LOW : ICON_SPEAKER_HIGH;
}

/* The pill at ui.vol_t, filled ui.vol_level_v of ui.vol_max: the speaker at its foot, the level at its top, each
 * drawn again in the fill (its copies moved up by the fill's top). */
static void vol_layout(void) {
	int32_t x, y, w, h, r;
	vol_geometry(ui.vol_t, &x, &y, &w, &h, &r);
	x += VOL_SLIDE * (LV_OPA_COVER - lv_obj_get_style_opa(ui.vol, 0)) / LV_OPA_COVER;
	if (ui.vol_stretch > 0) y -= ui.vol_stretch;
	h += LV_ABS(ui.vol_stretch);
	lv_obj_set_pos(ui.vol, x, y);
	lv_obj_set_size(ui.vol, w, h);
	lv_obj_set_style_radius(ui.vol, r, 0);
	int32_t fh = h * ui.vol_fill_q / (ui.vol_max * 16);
	if (ui.vol_fill_q >= ui.vol_max * 16) fh = h; /* full: the stretch too */
	int32_t top = h - fh;
	lv_obj_set_pos(ui.vol_fill, 0, top);
	lv_obj_set_size(ui.vol_fill, w, fh);
	int32_t icon_y = h - VOL_ICON_BOTTOM - lv_font_get_line_height(lv_obj_get_style_text_font(ui.vol_icon, 0));
	lv_obj_t *icons[2] = {ui.vol_icon, ui.vol_icon_on}, *levels[2] = {ui.vol_level, ui.vol_level_on};
	/* On the line the speaker and level fade in over the grow's later part; the pill always shows them. */
	int32_t t = ui.vol_t;
	lv_opa_t lo = t <= 300 ? LV_OPA_TRANSP : t >= 900 ? LV_OPA_COVER : (lv_opa_t)((t - 300) * 255 / 600);
	for (int i = 0; i < 2; i++) {
		lv_obj_set_style_opa(icons[i], lo, 0);
		lv_obj_set_style_opa(levels[i], lo, 0);
		int32_t dy = i ? -top : 0;
		lv_obj_set_width(icons[i], w);
		lv_obj_set_pos(icons[i], 0, icon_y + dy);
		lv_obj_set_width(levels[i], w);
		lv_obj_set_pos(levels[i], 0, VOL_LEVEL_TOP + dy);
	}
}

static void vol_fill_step(void *var, int32_t v) {
	(void)var;
	ui.vol_fill_q = v;
	vol_layout();
}

/* The number and the speaker for a level, at once; the fill is the caller's. */
static int vol_show_level(int level) {
	if (level < 0) level = 0;
	if (level > ui.vol_max) level = ui.vol_max;
	ui.vol_level_v = level;
	lv_label_set_text_fmt(ui.vol_level, "%d", level);
	lv_label_set_text_fmt(ui.vol_level_on, "%d", level);
	lv_label_set_text(ui.vol_icon, vol_glyph(level));
	lv_label_set_text(ui.vol_icon_on, vol_glyph(level));
	return level;
}

/* The level shown: the number and the speaker at once; the fill eases there (ease) or is put there. A finger on
 * the pill has the fill (on_vol): a level from elsewhere meanwhile changes the number alone. */
static void vol_set_level(int level, bool ease) {
	level = vol_show_level(level);
	if (ui.vol_pressing) return;
	lv_anim_delete(&ui.vol_fill_q, vol_fill_step);
	if (!ease || !ui.vol_on) {
		vol_fill_step(NULL, level * 16);
		return;
	}
	lv_anim_t a;
	lv_anim_init(&a);
	lv_anim_set_var(&a, &ui.vol_fill_q);
	lv_anim_set_exec_cb(&a, vol_fill_step);
	lv_anim_set_values(&a, ui.vol_fill_q, level * 16);
	lv_anim_set_duration(&a, VOL_FILL_MS);
	lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
	a.act_time = 16; /* a refresh: the next frame already moves, rather than showing the start again */
	lv_anim_start(&a);
}

static void vol_stretch_step(void *var, int32_t v) {
	(void)var;
	ui.vol_stretch = v;
	vol_layout();
}

/* A drag over past an end (px, signed as vol_stretch): the stretch, which grows ever slower towards VOL_STRETCH. */
static int32_t vol_rubber(int32_t over) {
	int32_t a = LV_ABS(over);
	int32_t st = VOL_STRETCH * a / (a + VOL_STRETCH_K);
	return over < 0 ? -st : st;
}

/* The fade: the opacity, and the slide in from the edge with it. */
static void vol_opa(void *obj, int32_t v) {
	lv_obj_set_style_opa(obj, (lv_opa_t)v, 0);
	vol_layout();
}

static void vol_fonts(int tier);

static void vol_faded_out(lv_anim_t *a) {
	(void)a;
	if (ui.vol_on) return;
	lv_obj_add_flag(ui.vol, LV_OBJ_FLAG_HIDDEN);
	if (ui.vol_preview) { /* back to the line, and to taking touches */
		ui.vol_preview = false;
		lv_obj_add_flag(ui.vol, LV_OBJ_FLAG_CLICKABLE);
		ui.vol_t = 0;
		vol_fonts(0);
		vol_layout();
	}
}

static void vol_fade(bool in) {
	ui.vol_on = in;
	lv_anim_delete(ui.vol, vol_opa);
	if (in) lv_obj_remove_flag(ui.vol, LV_OBJ_FLAG_HIDDEN);
	lv_anim_t a;
	lv_anim_init(&a);
	lv_anim_set_var(&a, ui.vol);
	lv_anim_set_exec_cb(&a, vol_opa);
	lv_anim_set_values(&a, lv_obj_get_style_opa(ui.vol, 0), in ? LV_OPA_COVER : LV_OPA_TRANSP);
	lv_anim_set_duration(&a, VOL_FADE_MS);
	if (!in) lv_anim_set_completed_cb(&a, vol_faded_out);
	a.act_time = 16; /* a refresh: the next frame already moves, rather than showing the start again */
	lv_anim_start(&a);
}

static void vol_expired(lv_timer_t *t) {
	(void)t;
	ui.vol_timer = NULL; /* a repeat_count of 1 deletes the timer after this */
	vol_fade(false);
}

/* Up for VOL_MS from now; a finger on it keeps it up. */
static void vol_keep(void) {
	if (ui.vol_timer) {
		lv_timer_delete(ui.vol_timer);
		ui.vol_timer = NULL;
	}
	if (ui.vol_pressing) return;
	ui.vol_timer = lv_timer_create(vol_expired, VOL_MS, NULL);
	lv_timer_set_repeat_count(ui.vol_timer, 1);
}

/* A spring from start to end over the duration: damping ratio zeta (< 1 overshoots), stiff enough that it is
 * within 1 % at the end, where it is put on the end exactly. */
static int32_t vol_spring(const lv_anim_t *a, float zeta) {
	if (a->act_time >= (int32_t)a->duration) return a->end_value;
	float T = (float)a->duration / 1000.0f, tau = (float)a->act_time / 1000.0f;
	float w = 4.8f / (zeta * T); /* e^(-zeta w T) ~ 0.8 % */
	float p;
	if (zeta < 1.0f) {
		float wd = w * sqrtf(1.0f - zeta * zeta);
		p = 1.0f - expf(-zeta * w * tau) * (cosf(wd * tau) + zeta / sqrtf(1.0f - zeta * zeta) * sinf(wd * tau));
	} else {
		p = 1.0f - expf(-w * tau) * (1.0f + w * tau);
	}
	return a->start_value + (int32_t)lroundf(p * (float)(a->end_value - a->start_value));
}

static int32_t vol_spring_grow(const lv_anim_t *a) {
	return vol_spring(a, 0.8f);
}

static int32_t vol_spring_shrink(const lv_anim_t *a) {
	return vol_spring(a, 1.0f);
}

/* The speaker and level for the pill's width: 0 the small pill's, 1 a middle size's, 2 the large's. */
static int vol_tier(void) {
	int32_t w = vol_grown_w();
	return w >= 94 ? 2 : w >= 74 ? 1 : 0;
}

/* The speaker and level at a tier: the grown size's once the grow is past where they show (vol_layout's fade), so
 * a shrink never shows them small in a big pill. */
static void vol_fonts(int tier) {
	static int was = -1;
	if (was == tier) return;
	was = tier;
	const lv_font_t *f = tier == 2 ? type_headline : tier == 1 ? type_secondary : type_caption;
	const lv_font_t *g = tier == 2 ? &icons_r28 : &icons_r24;
	lv_obj_set_style_text_font(ui.vol_level, f, 0);
	lv_obj_set_style_text_font(ui.vol_level_on, f, 0);
	lv_obj_set_style_text_font(ui.vol_icon, g, 0);
	lv_obj_set_style_text_font(ui.vol_icon_on, g, 0);
}

static void vol_grow_step(void *obj, int32_t v) {
	(void)obj;
	ui.vol_t = v;
	vol_fonts(v > 300 ? vol_tier() : 0);
	vol_layout();
}

/* Grows the pill to the big one (big) or shrinks it back, from where it is, on a spring. */
static void vol_grow(bool big) {
	lv_anim_delete(&ui.vol_t, vol_grow_step);
	/* The dim comes and goes at once, as a sheet's scrim: each change of it redraws the whole screen (21 ms on the
	 * R1), so a fade would make every frame of the spring a full one. Only the pill's area redraws as it moves. */
	if (big) lv_obj_remove_flag(ui.vol_dim, LV_OBJ_FLAG_HIDDEN);
	else lv_obj_add_flag(ui.vol_dim, LV_OBJ_FLAG_HIDDEN);
	vol_fonts(big || ui.vol_t > 300 ? vol_tier() : 0);
	lv_anim_t a;
	lv_anim_init(&a);
	lv_anim_set_var(&a, &ui.vol_t);
	lv_anim_set_exec_cb(&a, vol_grow_step);
	lv_anim_set_values(&a, ui.vol_t, big ? 1000 : 0);
	lv_anim_set_duration(&a, big ? VOL_GROW_MS : VOL_SHRINK_MS);
	lv_anim_set_path_cb(&a, big ? vol_spring_grow : vol_spring_shrink);
	a.act_time = 16; /* a refresh: the next frame already moves, rather than showing the start again */
	lv_anim_start(&a);
}

/* A press grows the pill and keeps it up. A drag sets the level relative to the finger: up is louder, the big
 * pill's height the whole range. A tap changes nothing. The lift shrinks it back, and it fades VOL_MS later. */
static void on_vol(lv_event_t *e) {
	lv_event_code_t code = lv_event_get_code(e);
	lv_indev_t *pointer = lv_indev_active();
	lv_point_t p = {0};
	if (pointer) lv_indev_get_point(pointer, &p);
	if (code == LV_EVENT_PRESSED) {
		ui.vol_pressing = true;
		ui.vol_y0 = p.y;
		ui.vol_v0 = ui.vol_level_v;
		if (!ui.vol_on) vol_fade(true);
		vol_keep();
		vol_grow(true);
	} else if (code == LV_EVENT_PRESSING && ui.vol_pressing) {
		int32_t dy = ui.vol_y0 - p.y;
		int32_t span = vol_span();
		int v = ui.vol_v0 + (int)((dy * ui.vol_max + (dy >= 0 ? span / 2 : -span / 2)) / span);
		/* Past an end the pill stretches after the finger, from where the end was reached. */
		int32_t top_dy = (int32_t)(ui.vol_max - ui.vol_v0) * span / ui.vol_max;
		int32_t bottom_dy = -(int32_t)ui.vol_v0 * span / ui.vol_max;
		int32_t st = dy > top_dy ? vol_rubber(dy - top_dy) : dy < bottom_dy ? vol_rubber(dy - bottom_dy) : 0;
		if (st != ui.vol_stretch) {
			lv_anim_delete(&ui.vol_stretch, vol_stretch_step);
			vol_stretch_step(NULL, st);
		}
		/* The fill follows the finger smoothly (in 1/16 levels); the number and the volume go in steps. */
		int32_t q = (int32_t)ui.vol_v0 * 16 + (int32_t)((int64_t)dy * ui.vol_max * 16 / span);
		if (q < 0) q = 0;
		if (q > ui.vol_max * 16) q = ui.vol_max * 16;
		if (q != ui.vol_fill_q) {
			lv_anim_delete(&ui.vol_fill_q, vol_fill_step);
			vol_fill_step(NULL, q);
		}
		if (v < 0) v = 0;
		if (v > ui.vol_max) v = ui.vol_max;
		if (v == ui.vol_level_v) return;
		vol_show_level(v);
		if (ui.act && ui.act->set_volume) ui.act->set_volume(v);
	} else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST || code == LV_EVENT_INDEV_RESET) {
		if (!ui.vol_pressing) return; /* INDEV_RESET: lv_indev_reset (a gesture took the touch) */
		ui.vol_pressing = false;
		vol_set_level(ui.vol_level_v, true); /* the fill settles on the level's step */
		vol_grow(false);
		if (ui.vol_stretch) { /* springs back */
			lv_anim_t a;
			lv_anim_init(&a);
			lv_anim_set_var(&a, &ui.vol_stretch);
			lv_anim_set_exec_cb(&a, vol_stretch_step);
			lv_anim_set_values(&a, ui.vol_stretch, 0);
			lv_anim_set_duration(&a, VOL_SPRING_MS);
			lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
			lv_anim_start(&a);
		}
		vol_keep();
	}
}

int ui_volume_size(void) {
	return ui.vol_size;
}

void ui_volume_set_size(int size) {
	if (size < 0) size = 0;
	if (size > 100) size = 100;
	ui.vol_size = size;
	char v[8];
	snprintf(v, sizeof v, "%d", size);
	prefs_set("ui.volume_size", v);
}

void ui_volume_preview(void) {
	if (!ui.vol || ui.vol_pressing) return;
	if (!ui.vol_shown_once) {
		ui.vol_max = 100;
		vol_set_level(ui.vol_step, false);
	}
	ui.vol_preview = true;
	lv_obj_remove_flag(ui.vol, LV_OBJ_FLAG_CLICKABLE); /* the sheet's slider under it keeps its touches */
	lv_anim_delete(&ui.vol_t, vol_grow_step);
	ui.vol_t = 1000;
	vol_fonts(vol_tier());
	if (!ui.vol_on) vol_fade(true);
	vol_layout();
	vol_keep();
}

void ui_volume_state(bool *shown, int *level, bool *grown) {
	*shown = ui.vol && ui.vol_on && !lv_obj_has_flag(ui.vol, LV_OBJ_FLAG_HIDDEN);
	*level = ui.vol_level_v;
	*grown = ui.vol_pressing;
}

bool ui_volume_touch(bool pressed, int32_t x, int32_t y, uint32_t now) {
	(void)now;
	if (!pressed) {
		bool was = ui.vol_owns;
		ui.vol_owns = false;
		return was;
	}
	if (!ui.vol_owns && ui.vol_on && !ui.vol_preview && !lv_obj_has_flag(ui.vol, LV_OBJ_FLAG_HIDDEN)) {
		lv_area_t a;
		lv_obj_get_coords(ui.vol, &a);
		ui.vol_owns = x >= a.x1 - VOL_TOUCH && x <= a.x2 + VOL_TOUCH && y >= a.y1 - VOL_TOUCH && y <= a.y2 + VOL_TOUCH;
	}
	return ui.vol_owns;
}

void ui_volume_popup(int level, int max) {
	if (!ui.vol) return;
	ui.vol_shown_once = true;
	ui.vol_max = max > 0 ? max : 100;
	vol_set_level(level, true);
	if (!ui.vol_on) vol_fade(true);
	vol_keep();
}

static lv_obj_t *vol_label(lv_obj_t *parent, const lv_font_t *font, role_t role, const char *text) {
	lv_obj_t *l = lv_label_create(parent);
	style_text(l, font, role);
	lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
	lv_label_set_text(l, text);
	return l;
}

/* The pill on the top layer, hidden: its fill and the glyph and level twice (on the pill, and in the fill). The
 * pill takes its own drags. */
static void make_vol(void) {
	ui.vol_dim = lv_obj_create(lv_layer_top());
	lv_obj_remove_style_all(ui.vol_dim);
	lv_obj_set_size(ui.vol_dim, LV_PCT(100), LV_PCT(100));
	lv_obj_set_style_bg_color(ui.vol_dim, lv_color_black(), 0);
	lv_obj_set_style_bg_opa(ui.vol_dim, VOL_DIM_OPA, 0);
	lv_obj_remove_flag(ui.vol_dim, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(ui.vol_dim, LV_OBJ_FLAG_HIDDEN);
	ui.vol = lv_obj_create(lv_layer_top());
	lv_obj_remove_style_all(ui.vol);
	lv_obj_set_style_clip_corner(ui.vol, true, 0);
	float_look(ui.vol);
	lv_obj_set_style_pad_all(ui.vol, -EDGE_W, 0); /* its children from its edge: the fill covers the outline */
	lv_obj_remove_flag(ui.vol, LV_OBJ_FLAG_SCROLLABLE);
	/* Floating: sliding in past the screen's edge it never gives the top layer room to scroll, which a drag on a
	 * sheet's slider under the size preview would then do. */
	lv_obj_add_flag(ui.vol, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_FLOATING | TOUCH_FLAG_DRAGS);
	touch_set_read_at_frame(ui.vol);
	lv_obj_add_event_cb(ui.vol, on_vol, LV_EVENT_ALL, NULL);
	lv_obj_set_ext_click_area(ui.vol, VOL_TOUCH);
	ui.vol_icon = vol_label(ui.vol, &icons_r24, ROLE_TEXT, ICON_SPEAKER_HIGH);
	ui.vol_level = vol_label(ui.vol, type_caption, ROLE_TEXT, "");
	/* The fill clips its children: they are drawn on the fill's colour wherever it covers them. */
	ui.vol_fill = lv_obj_create(ui.vol);
	lv_obj_remove_style_all(ui.vol_fill);
	style_bg(ui.vol_fill, ROLE_CTL_FILL);
	lv_obj_remove_flag(ui.vol_fill, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
	ui.vol_icon_on = vol_label(ui.vol_fill, &icons_r24, ROLE_ON_CTL, ICON_SPEAKER_HIGH);
	ui.vol_level_on = vol_label(ui.vol_fill, type_caption, ROLE_ON_CTL, "");
	ui.vol_max = 100;
	/* ui.volume_grow (Large / Small, before the size) maps to the ends. */
	const char *size = prefs_get("ui.volume_size", NULL);
	if (size) ui.vol_size = atoi(size);
	else ui.vol_size = strcmp(prefs_get("ui.volume_grow", "large"), "pill") == 0 ? 0 : 100; /* legacy Large */
	if (ui.vol_size < 0) ui.vol_size = 0;
	if (ui.vol_size > 100) ui.vol_size = 100;
	vol_layout();
	lv_obj_set_style_opa(ui.vol, LV_OPA_TRANSP, 0);
	lv_obj_add_flag(ui.vol, LV_OBJ_FLAG_HIDDEN);
}

/* Loaded thumbnails are in the cache: the screen on top copies them in. */
static void art_ready(void) {
	const nav_screen_t *s = nav_current();
	if (s && s->art_ready) s->art_ready();
	s = nav_preview();
	if (s && s->art_ready) s->art_ready();
	minibar_art_ready();
	nowplaying_art_ready();
	backdrop_art_ready();
	cpanel_art_ready(); /* the panel's blur */
	recapview_art_ready();
	lockscreen_refresh(); /* its covers and the tint's thumb */
}

/* ---- the library-activity pill ---------------------------------------------- */

static void pill_opa(void *obj, int32_t v) {
	lv_obj_set_style_opa(obj, (lv_opa_t)v, 0);
}

static void pill_faded_out(lv_anim_t *a) {
	(void)a;
	if (ui.pill_on) return;
	lv_obj_add_flag(ui.pill, LV_OBJ_FLAG_HIDDEN);
	/* No spinner while hidden: it would keep animating unseen. */
	if (ui.pill_spinner) {
		lv_obj_delete(ui.pill_spinner);
		ui.pill_spinner = NULL;
	}
}

static void pill_fade(bool in) {
	lv_anim_t a;
	lv_anim_init(&a);
	lv_anim_set_var(&a, ui.pill);
	lv_anim_set_exec_cb(&a, pill_opa);
	lv_anim_set_values(&a, lv_obj_get_style_opa(ui.pill, 0), in ? LV_OPA_COVER : LV_OPA_TRANSP);
	lv_anim_set_duration(&a, PILL_FADE_MS);
	if (!in) lv_anim_set_completed_cb(&a, pill_faded_out);
	lv_anim_start(&a); /* replaces a fade still running on the pill */
}

/* A spinner is a widget that takes presses unless told not to. */
static void make_spinner(void) {
	ui.pill_spinner = lv_spinner_create(ui.pill);
	lv_spinner_set_anim_params(ui.pill_spinner, 1000, 270);
	lv_obj_set_size(ui.pill_spinner, 24, 24);
	lv_obj_set_style_arc_width(ui.pill_spinner, 3, LV_PART_MAIN);
	lv_obj_set_style_arc_width(ui.pill_spinner, 3, LV_PART_INDICATOR);
	lv_obj_set_style_arc_opa(ui.pill_spinner, LV_OPA_TRANSP, LV_PART_MAIN);
	style_apply(ui.pill_spinner, PROP_ARC, ROLE_ACCENT, LV_PART_INDICATOR);
	lv_obj_remove_flag(ui.pill_spinner, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_move_to_index(ui.pill_spinner, 0);
}

/* Shows the pill with this text (or changes the text, without a fade). */
static void pill_show(const char *text) {
	if (!ui.pill) return;
	lv_label_set_text(ui.pill_text, text);
	if (ui.pill_on) return;
	ui.pill_on = true;
	if (!ui.pill_spinner) make_spinner();
	lv_obj_remove_flag(ui.pill, LV_OBJ_FLAG_HIDDEN);
	pill_fade(true);
}

static void pill_hide(void) {
	ui.covers_on = false;
	if (!ui.pill || !ui.pill_on) return;
	ui.pill_on = false;
	pill_fade(false);
}

static void make_pill(void) {
	ui.pill = lv_obj_create(lv_layer_top());
	lv_obj_remove_style_all(ui.pill);
	lv_obj_set_size(ui.pill, LV_SIZE_CONTENT, PILL_H);
	lv_obj_set_style_max_width(ui.pill, 448, 0);
	lv_obj_set_style_radius(ui.pill, PILL_H / 2, 0);
	float_look(ui.pill);
	lv_obj_set_style_pad_hor(ui.pill, 16 - EDGE_W, 0);
	lv_obj_set_style_pad_column(ui.pill, 10, 0);
	lv_obj_set_flex_flow(ui.pill, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(ui.pill, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_remove_flag(ui.pill, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_style_opa(ui.pill, LV_OPA_TRANSP, 0); /* so the first show fades in too */
	ui.pill_text = lv_label_create(ui.pill);
	style_text(ui.pill_text, type_secondary, ROLE_TEXT);
	lv_label_set_long_mode(ui.pill_text, LV_LABEL_LONG_MODE_DOTS);
	lv_obj_remove_flag(ui.pill_text, LV_OBJ_FLAG_CLICKABLE);
	place_pill();
	lv_obj_add_flag(ui.pill, LV_OBJ_FLAG_HIDDEN);
}

static unsigned accent_on_saved(void);

/* ---- Now Playing at a play (ui.np_on_play) ---------------------------------------------------------------------- */

/* Asked before the play, so the track it brings is told from the one before. */
static void play_asked(void) {
	if (ui.np_on_play) nowplaying_open_soon();
}

/* What plays was loaded already: no other track comes to open the page. */
static void play_sent(bool loaded) {
	if (ui.np_on_play && loaded && !sheet_is_open() && !cpanel_is_open()) nowplaying_open();
}

static void own_play(const char *const *paths, size_t n, size_t start, int shuffle, const char *label, const char *origin) {
	bool same = start < n && strcmp(paths[start], ui.playing_path) == 0;
	play_asked();
	ui.act->play(paths, n, start, shuffle, label, origin);
	play_sent(same);
}

static void own_play_book(const char *key) {
	bool same = strcmp(key, ui.playing_book) == 0;
	play_asked();
	ui.act->play_book(key);
	play_sent(same);
}

static void own_play_episode(int64_t id) {
	char key[40];
	snprintf(key, sizeof key, "pod:%lld", (long long)id);
	bool same = strcmp(key, ui.playing_book) == 0;
	play_asked();
	ui.act->play_episode(id);
	play_sent(same);
}

static void own_sp_play(const char *key, size_t start, int shuffle, const char *origin) {
	play_asked();
	ui.act->sp_play(key, start, shuffle, origin);
}

/* The screens' table (ui_actions): the app's, but every play of a track, an album, a list or a book says so here first.
 * (A station's opens Now Playing by itself, radio_row_play.) */
static void play_actions(void) {
	if (!ui.act) return;
	ui.own = *ui.act;
	if (ui.act->play) ui.own.play = own_play;
	if (ui.act->play_book) ui.own.play_book = own_play_book;
	if (ui.act->play_episode) ui.own.play_episode = own_play_episode;
	if (ui.act->sp_play) ui.own.sp_play = own_sp_play;
}

bool ui_np_on_play(void) {
	return ui.np_on_play;
}

void ui_set_np_on_play(bool on) {
	ui.np_on_play = on;
	prefs_set("ui.np_on_play", on ? "1" : "0");
}

void ui_create(library_t *lib, userdata_t *ud, const ui_actions_t *act) {
	ui.lib = lib;
	ui.lib_gen++;
	ui.ud = ud;
	ui.act = act;
	play_actions();
	ui.np_on_play = strcmp(prefs_get("ui.np_on_play", "0"), "1") == 0;
	theme_init(NULL); /* before any style or object takes a font */
	theme_no_scroll_install(); /* before any label or image is made */
	style_init(palette_parse(prefs_get("display.appearance", "dark")),
	           palette_accent_parse(prefs_get("display.accent", "")), accent_on_saved()); /* and before any takes a style */
	rows_init(); /* lists rebind on a switch, so covers re-round on the new background */

	lv_obj_t *scr = lv_screen_active();
	style_bg(scr, ROLE_BG);
	style_apply(scr, PROP_TEXT, ROLE_TEXT, 0);
	lv_obj_set_style_pad_all(scr, 0, 0);
	lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

	nav_init(scr);
	kit_set_mini_place(!nav_np_swipe()); /* before the pages take their places */
	home_create();
	library_page_create();
	albums_create();
	album_create();
	artists_create();
	artist_create();
	tracks_create();
	genres_create();
	books_create();
	finished_page_create();
	bookauthors_pages_create();
	bookseries_pages_create();
	folders_create();
	files_create();
	playlists_create();
	playlist_create();
	pladd_create();
	plname_create();
	filename_create();
	history_create();
	search_create();
	pod_search_create();
	setup_create();
	loading_create();
	settings_create();
	setsearch_create();
	datetime_page_create();
	zones_page_create();
	bluetooth_create();
	btdevice_create();
	lastfm_page_create();
	lastfm_signin_create();
	lists_page_create();
	accent_page_create();
	sound_page_create();
	buttons_page_create();
	lockset_page_create();
	npset_page_create();
	npprofname_create();
	cptiles_page_create();
	night_page_create();
	pageset_page_create();
	eq_page_create();
	filepick_create();
	wifi_page_create();
	wifi_join_page_create();
	streaming_create();
	more_create();
	recap_page_create();
	podcasts_create();
	show_page_create();
	radio_page_create();
	radio_search_create();
	localsend_create();
	ambient_page_create();
	spotify_page_create();
	sp_lists_create();
	sp_search_create();
	dac_create();
	eqedit_create();
	statusbar_create(scr); /* over the nav pages, under the mini player and Now Playing */
	minibar_create(scr);
	nowplaying_create(scr); /* over the mini player, under the toast */
	cpanel_create(scr); /* over Now Playing; the sheets and toasts are over it */
	recapview_create(scr); /* the recap's stories: over the bars, Now Playing and the panel, under the lock */
	lockscreen_create(scr); /* over the panel when up, under the status bar it moves over itself, and the sheets */
	thumbs_set_ready_cb(art_ready);
	nav_start();
	sheet_create(); /* before the toast, so a toast shows over it */
	powerpage_create(); /* over the sheets; it moves to the front as it opens */

	/* The toast floats above everything, just over the mini player: a card as wide as
	 * its text (at most TOAST_W), centred, its bottom at toast_bottom. Taps go through it, but for Undo's (make_undo). */
	ui.toast = lv_obj_create(lv_layer_top());
	lv_obj_remove_style_all(ui.toast);
	lv_obj_set_size(ui.toast, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
	float_look(ui.toast);
	lv_obj_set_style_radius(ui.toast, TOAST_RADIUS, 0);
	lv_obj_set_style_pad_ver(ui.toast, TOAST_PAD_V - EDGE_W, 0);
	lv_obj_set_style_pad_hor(ui.toast, TOAST_PAD_H - EDGE_W, 0);
	lv_obj_set_style_pad_column(ui.toast, TOAST_ICON_GAP, 0);
	lv_obj_set_flex_flow(ui.toast, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(ui.toast, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_remove_flag(ui.toast, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
	ui.toast_icon = lv_label_create(ui.toast);
	style_text(ui.toast_icon, &icons_r24, ROLE_TEXT);
	lv_label_set_text(ui.toast_icon, "");
	lv_obj_add_flag(ui.toast_icon, LV_OBJ_FLAG_HIDDEN);
	ui.toast_text = lv_label_create(ui.toast);
	style_text(ui.toast_text, type_body, ROLE_TEXT);
	lv_label_set_long_mode(ui.toast_text, LV_LABEL_LONG_MODE_WRAP);
	lv_obj_set_style_max_width(ui.toast_text, TOAST_W - 2 * TOAST_PAD_H, 0);
	lv_label_set_text(ui.toast_text, "");
	make_undo();
	lv_obj_set_style_opa(ui.toast, LV_OPA_TRANSP, 0); /* so the first one fades in too */
	lv_obj_add_flag(ui.toast, LV_OBJ_FLAG_HIDDEN);
	place_toast();
	make_pill();
	make_vol();
	ui_night_changed(); /* the tint applies from the first frame */
	ui.started = true;
}

bool ui_setup_active(void) {
	return setup_running() || loading_running();
}

void ui_start_setup(void) {
	nav_jump_next(); /* nothing on the screen yet */
	nav_go(SCR_SETUP, 0);
}

void ui_power_sheet(void (*on_choice)(int choice)) {
	sheet_close(); /* the power page is over everything: no sheet stays open under it */
	powerpage_open(on_choice); /* an open one closes first: its -1 goes to its own on_choice */
}

void ui_power_sheet_close(void) {
	powerpage_close();
}

void ui_closing(bool restart) {
	if (display_is_asleep()) return;
	ui_toast_hide(); /* "Battery empty: powering off" has been read */
	powerpage_closing(restart);
	uigate_busy(false); /* no frame follows: whatever closes next runs at full speed */
}

bool ui_sheet_is_open(void) {
	return sheet_is_open();
}

void ui_notice(const char *title, const char *body) {
	sheet_open_text(title, body);
}

void ui_card(ui_card_t page, const char *detail) {
	ui.lib_gen++;
	home_card(page, detail);
}

static void (*usb_choice)(int choice);

static void usb_chosen(void *ud, int choice) {
	(void)ud;
	void (*fn)(int) = usb_choice;
	usb_choice = NULL;
	if (fn) fn(choice);
}

void ui_usb_sheet(void (*on_choice)(int choice)) {
	/* Charge only is ticked: it is what the R1 does while the sheet is open, and what closing it leaves. */
	const sheet_row_t rows[] = {{.kind = SHEET_ROW_CHECK, .text = tr("Mass storage")},
		{.kind = SHEET_ROW_CHECK, .text = tr("Charge only"), .checked = true}, {.kind = SHEET_ROW_CHECK, .text = tr("USB DAC")}};
	sheet_close(); /* whatever is open gets its -1 first */
	usb_choice = on_choice;
	sheet_open_rows(tr("USB connected"), rows, 3, usb_chosen, NULL);
}

void ui_usb_sheet_close(void) {
	if (usb_choice && sheet_is_open()) sheet_close(); /* usb_choice is set only while it is open */
}

void ui_usb_changed(void) {
	cpanel_usb_changed();
}

bool ui_now_playing_open(void) {
	return nowplaying_is_open();
}

bool ui_control_panel_open(void) {
	return cpanel_is_open();
}

void ui_control_panel_close(void) {
	cpanel_close_now();
}

/* The preference is written on the next loop turn, after the frame the user waits for is out:
 * prefs_set is a write, fsync and rename, which would otherwise sit inside the switch. */
static void save_appearance(void *ud) {
	prefs_set("display.appearance", palette_name((appearance_t)(uintptr_t)ud)); /* a failure is logged */
}

void ui_set_appearance(appearance_t a) {
	struct timespec t0, t1;
	clock_gettime(CLOCK_MONOTONIC, &t0);
	style_set_appearance(a);
	lv_refr_now(NULL); /* the layout pass and the full repaint, now: the time the user waits */
	clock_gettime(CLOCK_MONOTONIC, &t1);
	long long ms = ((long long)(t1.tv_sec - t0.tv_sec) * 1000000000LL + (t1.tv_nsec - t0.tv_nsec)) / 1000000;
	printf("appearance: %s in %lld ms\n", palette_name(a), ms);
	fflush(stdout);
	lv_async_call(save_appearance, (void *)(uintptr_t)a);
}

/* The azstrips end where the pages' content does. */
static void place_strip(const nav_screen_t *scr) {
	if (scr->azstrip) lv_obj_set_height(scr->azstrip, kit_content_bottom() - KIT_STATUS_H - KIT_TOPBAR_H);
}

void ui_set_np_swipe(bool on) {
	if (on == nav_np_swipe()) return;
	nav_set_np_swipe(on);
	kit_set_mini_place(!on);
	vlist_bottom_changed();
	nav_foreach(place_strip);
	place_toast();
	minibar_place_changed();
	home_place();
	coverflow_place_changed();
	prefs_set("ui.np_open", on ? "swipe" : "mini");
}

static void save_accent(void *ud) {
	char v[8];
	snprintf(v, sizeof v, "%u", (unsigned)(uintptr_t)ud);
	prefs_set("display.accent", v);
}

void ui_set_accent(accent_t c) {
	c %= ACCENT_HUES;
	style_set_accent(c);
	lv_refr_now(NULL);
	printf("accent: %u\n", (unsigned)c);
	fflush(stdout);
	lv_async_call(save_accent, (void *)(uintptr_t)c);
}

/* Each group's switch is its own key, "1" or "0", the default "1" but for the Control Panel's ("0": its warm
 * look). The boxes were part of the icons' switch until 2026-11: with no key of their own they follow it. */
static const struct {
	unsigned bit;
	const char *key, *name, *def;
} accent_groups[] = {
	{ACCENT_ON_ICONS, "display.accent_icons", "icons", "1"},
	{ACCENT_ON_ICON_BOXES, "display.accent_icon_boxes", "boxes", "1"},
	{ACCENT_ON_HEADER, "display.accent_header", "header", "1"},
	{ACCENT_ON_CONTROLS, "display.accent_controls", "controls", "1"},
	{ACCENT_ON_CPANEL, "display.accent_cpanel", "cpanel", "0"},
};

static unsigned accent_on_saved(void) {
	unsigned on = 0;
	for (size_t i = 0; i < sizeof accent_groups / sizeof accent_groups[0]; i++)
		if (strcmp(prefs_get(accent_groups[i].key, i == 1 ? prefs_get(accent_groups[0].key, "1") : accent_groups[i].def),
			"0") != 0)
			on |= accent_groups[i].bit;
	return on;
}

/* As save_accent: on the next loop turn, and only the keys that change (each prefs_set is a write, fsync and
 * rename). */
static void save_accent_on(void *ud) {
	unsigned on = (unsigned)(uintptr_t)ud;
	for (size_t i = 0; i < sizeof accent_groups / sizeof accent_groups[0]; i++) {
		const char *want = on & accent_groups[i].bit ? "1" : "0", *had = prefs_get(accent_groups[i].key, NULL);
		if (!had || strcmp(had, want) != 0) prefs_set(accent_groups[i].key, want);
	}
}

void ui_set_accent_on(unsigned on) {
	style_set_accent_on(on);
	printf("accent on:");
	for (size_t i = 0; i < sizeof accent_groups / sizeof accent_groups[0]; i++)
		if (on & accent_groups[i].bit) printf(" %s", accent_groups[i].name);
	printf("\n");
	fflush(stdout);
	lv_async_call(save_accent_on, (void *)(uintptr_t)on);
}

#define MEM_LOG_MS (30 * 60 * 1000) /* at a track change, at most this often */

/* LVGL's pool (objects, label texts, the fonts' glyphs) as it stands, now and then: at a scan's end, and at a track
 * change at most every MEM_LOG_MS, so the margin is in the log before it runs out. */
static void mem_log(const char *at, bool always) {
#if LV_USE_STDLIB_MALLOC == LV_STDLIB_BUILTIN
	static bool logged;
	static uint32_t last;
	if (!always && logged && lv_tick_elaps(last) < MEM_LOG_MS) return;
	logged = true;
	last = lv_tick_get();
	lv_mem_monitor_t m;
	lv_mem_monitor(&m);
	printf("lvgl mem: used %zu free %zu max used %zu of %zu (%u %%, frag %u %%) at %s\n", m.total_size - m.free_size,
	       m.free_size, m.max_used, m.total_size, (unsigned)m.used_pct, (unsigned)m.frag_pct, at);
	fflush(stdout);
#else
	(void)at;
	(void)always;
#endif
}

static void notify_now_playing(const nav_screen_t *s) {
	if (s->now_playing_changed) s->now_playing_changed();
}

static void notify_play_state(const nav_screen_t *s) {
	if (s->play_state_changed) s->play_state_changed();
}

/* The pages mark the track loaded (by its path, a book by its key), and some have a play button, which also goes by the
 * page the queue came from; nothing else they show comes from here. So a call that changes none of that (a format or a
 * duration coming in, shuffle, repeat, the Bluetooth codec) leaves them alone, and a pause or a resume reaches only the
 * buttons: a list binding its rows again lays them out and draws them in the frame. */
void ui_now_playing(const ui_np_t *np) {
	const char *path = np->path;
	char was_path[sizeof ui.playing_path], was_book[sizeof ui.playing_book];
	memcpy(was_path, ui.playing_path, sizeof was_path);
	memcpy(was_book, ui.playing_book, sizeof was_book);
	bool was_playing = ui.playing;
	const char *origin = path && np->origin ? np->origin : "";
	bool other_page = strcmp(ui.playing_origin, origin) != 0;
	snprintf(ui.playing_origin, sizeof ui.playing_origin, "%s", origin);
	snprintf(ui.playing_path, sizeof ui.playing_path, "%s", path ? path : "");
	snprintf(ui.playing_book, sizeof ui.playing_book, "%s", path && *path && np->book ? np->book : "");
	ui.playing = np->playing;
	minibar_chapter(np->chapter_title);
	minibar_set(path, np->playing);
	nowplaying_update(np);
	cpanel_now_playing(np);
	lockscreen_now_playing(np);
	bool moved = strcmp(was_path, ui.playing_path) != 0;
	if (moved) memcpy(ui.playing_was, was_path, sizeof ui.playing_was);
	if (moved && ui.playing_path[0]) mem_log("a track change", false);
	if (moved || strcmp(was_book, ui.playing_book) != 0) nav_foreach(notify_now_playing);
	else if (other_page || was_playing != ui.playing) nav_foreach(notify_play_state);
}

/* Most skips and resumes are heard well within RING_AFTER_MS: no ring for those, and none that only blinks. */
#define RING_AFTER_MS 800
#define RING_MIN_MS 500

static void start_paint(void) {
	minibar_start_changed();
	nowplaying_start_changed();
}

static void ring_due(lv_timer_t *t) {
	(void)t;
	ui.ring_timer = NULL; /* a repeat_count of 1 deletes the timer after this */
	ui.ring = ui.start == UI_START_LOADING;
	ui.ring_at = lv_tick_get();
	start_paint();
}

static void ring_in(uint32_t ms) {
	if (ui.ring_timer) lv_timer_delete(ui.ring_timer);
	ui.ring_timer = ms ? lv_timer_create(ring_due, ms, NULL) : NULL;
	if (ui.ring_timer) lv_timer_set_repeat_count(ui.ring_timer, 1);
}

void ui_play_start(ui_start_t s) {
	if (ui.start == s) return;
	ui.start = s;
	uint32_t shown = lv_tick_elaps(ui.ring_at);
	if (s == UI_START_LOADING) {
		ring_in(ui.ring ? 0 : RING_AFTER_MS);
	} else if (s == UI_START_NONE && ui.ring && shown < RING_MIN_MS) {
		ring_in(RING_MIN_MS - shown);
	} else {
		ring_in(0);
		ui.ring = false;
	}
	start_paint();
	nav_foreach(notify_play_state);
}

bool ui_play_ring(void) {
	return ui.ring && (ui.start == UI_START_LOADING || ui.playing);
}

ui_start_t ui_play_starting(void) {
	return ui.start;
}

void ui_status_volume(int step) {
	ui.vol_step = step;
	statusbar_set_volume(step);
	cpanel_volume(step);
	dac_usb_volume(step);
}

void ui_status_battery(int pct, bool charging) {
	statusbar_set_battery(pct, charging);
	cpanel_battery(pct, charging);
}

void ui_status_time(const char *text) {
	statusbar_set_time(text);
	lockscreen_time(text); /* the minute tick: the lock's clock, and its date at midnight */
}

void ui_status_bt(int state) {
	statusbar_set_bt(state);
}

void ui_status_ambient(bool on) {
	statusbar_set_ambient(on);
}

/* The Ambient page, its panel tile, Home's More line and the More page read the state again. */
void ui_ambient_changed(void) {
	ambient_page_changed();
	home_more_changed();
	more_changed();
	cpanel_changed();
}

/* Bluetooth's page, its Settings row and its panel tile read the state again. */
void ui_bt_changed(void) {
	settings_bt_changed();
	cpanel_bt_changed();
	bluetooth_changed();
	btdevice_changed();
	setsearch_changed();
	dac_bt_changed(); /* its Paired devices */
	lockscreen_refresh(); /* Compact's Output card */
}

/* The EQ changed outside the Equalizer page (the panel's tile): whichever of the Equalizer page and
 * the Sound page is the current one is shown again, so its switch, ticks and row read the new state; the editor reads
 * its switch again. */
void ui_eq_changed(void) {
	cpanel_changed(); /* its tile, when a button did it with the panel open */
	screen_id_t id = nav_current_id();
	if (id == SCR_EQ_EDIT) eqedit_state_changed();
	if (id != SCR_EQ && id != SCR_SOUND) return;
	const nav_screen_t *s = nav_current();
	if (s && s->show) s->show(0, s->scroll_y ? s->scroll_y() : 0);
}

/* Night mode changed: the tint follows the effective state (the app never sets it); the tile, the Settings row and the
 * Night mode page read it again. */
void ui_night_changed(void) {
	if (!ui.act || !ui.act->night_get) return;
	ui_night_t n = {0};
	ui.act->night_get(&n);
	int was = nighttint_warmth();
	int next = n.on ? n.warmth : 0;
	if (next == was || !ui.started) {
		nighttint_set(next);
		if (next != was) style_set_warmth();
		cpanel_night_changed();
		settings_night_changed();
		night_page_changed();
		return;
	}
	struct timespec t0, t1;
	clock_gettime(CLOCK_MONOTONIC, &t0);
	nighttint_set(next);
	style_set_warmth();
	cpanel_night_changed();
	settings_night_changed();
	night_page_changed();
	lv_refr_now(NULL);
	clock_gettime(CLOCK_MONOTONIC, &t1);
	long long ms = ((long long)(t1.tv_sec - t0.tv_sec) * 1000000000LL + (t1.tv_nsec - t0.tv_nsec)) / 1000000;
	printf("night: %s in %lld ms\n", next ? "on" : "off", ms);
	fflush(stdout);
}

void ui_screen(bool on) {
	if (!on) sheet_drop_leaving(); /* one closed in the dark is gone at the wake */
	if (!on) recapview_close();
	nowplaying_screen(on);
	spinner_screen(on);
	buttons_screen(on);
	settings_screen(on);
	setup_screen(on);
	loading_screen(on);
}

void ui_lock_raise(void) {
	lockscreen_raise();
	if (lockscreen_is_up()) lv_refr_now(NULL); /* drawn before the panel blanks: the wake shows it at once */
}

bool ui_lock_is_up(void) {
	return lockscreen_is_up();
}

/* Wi-Fi's page, its Settings row and its panel tile read the state again (the status bar hears
 * through ui_status_wifi). */
void ui_wifi_changed(void) {
	settings_wifi_changed();
	setup_wifi_changed();
	cpanel_wifi_changed();
	wifi_page_changed();
}

/* Last.fm's Settings row and its two pages read the state again. */
void ui_lastfm_changed(void) {
	settings_lastfm_changed();
	lastfm_page_changed();
	lastfm_signin_changed();
}

void ui_update_changed(void) {
	settings_update_changed();
}

/* The Spotify screens read their state again here: only the one shown (the others read on show). */
void ui_spotify_changed(void) {
	streaming_changed();
	spotify_page_changed();
	sp_lists_changed();
	pladd_spotify_changed();
	/* A Spotify cover may have come in for the track playing (its key is set before its file is there). */
	minibar_art_ready();
	nowplaying_art_ready();
	nowplaying_spotify_changed(); /* a song liked or not, or the liked songs come */
	cpanel_art_ready();
	lockscreen_refresh(); /* and the lock's cover and backdrop (backdrop_get asks for the thumb again) */
}

/* The radio's pages read their state again (only the one shown); Now Playing and the mini player a station's line,
 * its play button and a logo that came in. */
void ui_radio_changed(void) {
	radio_page_changed();
	radio_search_changed();
	if (ui_is_station(ui.playing_path)) minibar_set(ui.playing_path, ui.playing);
	minibar_art_ready();
	nowplaying_radio_changed();
	nowplaying_art_ready();
}

/* LocalSend: the page, Home's More line and the More page read the state again; the sheet's calls forward to lssheet. */
void ui_ls_changed(void) {
	localsend_changed();
	home_more_changed();
	more_changed();
	cpanel_changed();
}

void ui_ls_offer(const ui_ls_offer_t *o) {
	lssheet_offer(o);
}

void ui_ls_offer_gone(const char *alias) {
	lssheet_gone(alias);
}

/* The joins outstanding, oldest first (ui_wifi_join_from). Full, the oldest is dropped: a result lost
 * (none should be) cannot wedge the queue. */
#define JOINS_MAX 8
static struct {
	struct {
		ui_join_from_t from;
		char ssid[33];
	} q[JOINS_MAX];
	size_t n;
} joins;

void ui_wifi_join_from(ui_join_from_t from, const char *ssid) {
	if (joins.n == JOINS_MAX) {
		memmove(joins.q, joins.q + 1, (JOINS_MAX - 1) * sizeof joins.q[0]);
		joins.n--;
	}
	joins.q[joins.n].from = from;
	snprintf(joins.q[joins.n].ssid, sizeof joins.q[0].ssid, "%s", ssid ? ssid : "");
	joins.n++;
}

/* A join's end goes to the screen that sent the oldest join outstanding. */
void ui_wifi_join_result(int result) {
	if (joins.n == 0) return;
	ui_join_from_t from = joins.q[0].from;
	char ssid[33];
	memcpy(ssid, joins.q[0].ssid, sizeof ssid);
	memmove(joins.q, joins.q + 1, (joins.n - 1) * sizeof joins.q[0]);
	joins.n--;
	if (from == UI_JOIN_PAGE) wifi_join_page_result(result);
	else wifi_page_join_result(result, ssid);
}

void ui_clock_changed(void) {
	datetime_page_clock_changed();
	lockscreen_refresh();
}

void ui_status_wifi(int state) {
	statusbar_set_wifi(state);
}

/* The USB DAC's page and Home's row read the state again; the mini player gives way while on. */
void ui_dac_changed(void) {
	dac_changed();
	home_dac_changed();
	ambient_page_changed(); /* its rows dim in a DAC mode */
	cpanel_changed();
	lockscreen_refresh();
}

/* The Bluetooth DAC's page, the DAC mode list and Home's row read the state again; the mini player
 * gives way while on. */
void ui_btdac_changed(void) {
	dac_changed();
	home_dac_changed();
	ambient_page_changed();
	cpanel_changed();
	lockscreen_refresh();
}

void ui_status_volume_host(bool on) {
	statusbar_set_volume_host(on);
	cpanel_volume_host(on);
}

void ui_position(uint64_t ms) {
	nowplaying_position(ms);
	lockscreen_position(ms);
}

void ui_played_out(void) {
	nowplaying_played_out();
}

void ui_queue_changed(void) {
	if (!ui.playing_path[0]) minibar_set(NULL, false); /* its Play shows with a queue to start */
	nowplaying_queue_changed();
	cpanel_queue_changed(); /* its up next widget */
	lockscreen_refresh(); /* Compact's Up next */
}

void ui_fileop_counted(const char *abs_path, size_t files, uint64_t bytes, bool ok) {
	rows_fileop_counted(abs_path, files, bytes, ok); /* abs_path may be NULL */
	files_fileop_counted(abs_path, files, bytes, ok);
}

void ui_fileop_done(const char *abs_path, size_t deleted, size_t failed) {
	(void)abs_path;
	(void)deleted;
	(void)failed; /* the toast for failures is the app's */
	ui.lib_gen++;
	folders_refresh();
}

void ui_fileop_copy_progress(const char *src, size_t files_done, size_t files_total, uint64_t bytes_done,
							 uint64_t bytes_total) {
	files_copy_progress(src, files_done, files_total, bytes_done, bytes_total);
}

void ui_fileop_copied(const char *src, const char *dest, bool ok, bool cancelled) {
	ui.lib_gen++;
	files_copied(src, dest, ok, cancelled);
}

/* The status bar's sleep glyph: a minutes timer's minutes left, rounded up (as sleep.c tells them). */
static void status_sleep(void) {
	const ui_actions_t *a = ui_actions();
	ui_sleep_t st = {0};
	if (a && a->sleep_state) a->sleep_state(&st);
	statusbar_set_sleep(st.kind == 0 ? -2 : st.kind == 1 ? (int)((st.left_ms + 59999) / 60000) : -1);
}

void ui_sleep_changed(void) {
	status_sleep();
	cpanel_sleep_changed();
	lockscreen_refresh();
}

static void notify_library(const nav_screen_t *s);

void ui_favourites_stale(void) {
	ui.lib_gen++;
	nowplaying_favourites_changed();
}

void ui_favourites_changed(void) {
	ui_favourites_stale();
	nav_foreach(notify_library);
}

void ui_favourite_key(void) {
	if (!nowplaying_loaded()) return;
	if (*ui_playing_book()) npbook_bookmark();
	else nowplaying_favourite();
}

/* What is over the pages goes: the lock, the panel, a sheet, the recap, and Now Playing unless np stays. */
static void close_over(bool np_stays) {
	nav_let_go(); /* first: what it was dragging would else never hear the finger lift */
	lockscreen_dismiss();
	cpanel_close_now();
	if (sheet_is_open()) sheet_close();
	recapview_close();
	if (nowplaying_is_open() && !np_stays) {
		queue_page_close_now();
		nowplaying_close_now();
	}
}

bool ui_open_route(int screen, intptr_t arg, const char *state) {
	screen_id_t id = (screen_id_t)screen, top = SCR_COUNT;
	if (ui_setup_active() || powerpage_is_open()) return false;
	if (!nav_available(id, arg, state ? state : "")) {
		ui_toast("%s", ui_library() ? tr("Not available") : tr("No card"));
		return false;
	}
	close_over(false);
	char now[512];
	intptr_t top_arg = 0;
	nav_route_now(&top, &top_arg, now, sizeof now);
	if (top != id || top_arg != arg) {
		nav_jump_next(); /* what closed was over the page: nothing to slide from */
		if (id == SCR_SEARCH) search_reset();
		if (id == SCR_HOME) nav_home();
		else nav_jump_state(id, arg, state);
	}
	lv_refr_now(NULL);
	return true;
}

/* The album or the artist of the song playing: the library's, or a streaming service's page. */
static bool open_song(bool artist) {
	const char *path = ui_playing_path();
	int64_t album_id = 0, artist_id = 0;
	char name[128];
	const ui_actions_t *a = ui_actions();
	sp_service_t svc = sp_service_of(path);
	if (svc != SVC_COUNT) {
		ui_sp_item_t of = {0};
		const char *id = a && a->sp_track_place && a->sp_track_place(path, &of) ? (artist ? of.artist_id : of.id) : "";
		if (id[0]) {
			char key[64];
			snprintf(key, sizeof key, "%s%s:%s", svc == SVC_TIDAL ? "tidal:" : "", artist ? "artist" : "album", id);
			close_over(false);
			sp_list_jump(key, artist ? "" : of.cover, artist ? of.sub : of.title[0] ? of.title : tr("Album"));
			lv_refr_now(NULL);
			return true;
		}
	} else if (*ui_playing_book() == '\0' && ui_library() &&
		library_track_place(ui_library(), path, &album_id, &artist_id, name, sizeof name)) {
		return artist ? ui_open_route(SCR_ARTIST, (intptr_t)artist_id, name) : ui_open_route(SCR_ALBUM, (intptr_t)album_id, NULL);
	}
	ui_toast("%s", tr("Not in the library"));
	return false;
}

bool ui_open_page(ui_page_t page) {
	static const screen_id_t ids[UI_PAGE_COUNT] = {[UI_PAGE_NOW_PLAYING] = SCR_COUNT, [UI_PAGE_QUEUE] = SCR_COUNT,
		[UI_PAGE_FAVOURITES] = SCR_PLAYLIST, [UI_PAGE_PLAYLISTS] = SCR_PLAYLISTS, [UI_PAGE_BOOKS] = SCR_BOOKS,
		[UI_PAGE_PODCASTS] = SCR_PODCASTS, [UI_PAGE_RADIO] = SCR_RADIO, [UI_PAGE_SPOTIFY] = SCR_SPOTIFY,
		[UI_PAGE_TIDAL] = SCR_TIDAL, [UI_PAGE_SEARCH] = SCR_SEARCH, [UI_PAGE_HOME] = SCR_HOME,
		[UI_PAGE_LYRICS] = SCR_COUNT, [UI_PAGE_SONG_ALBUM] = SCR_COUNT, [UI_PAGE_SONG_ARTIST] = SCR_COUNT,
		[UI_PAGE_ALBUMS] = SCR_ALBUMS, [UI_PAGE_ARTISTS] = SCR_ARTISTS, [UI_PAGE_TRACKS] = SCR_TRACKS,
		[UI_PAGE_FOLDERS] = SCR_FOLDERS, [UI_PAGE_EQ] = SCR_EQ, [UI_PAGE_BLUETOOTH] = SCR_BLUETOOTH,
		[UI_PAGE_SETTINGS] = SCR_SETTINGS};
	if ((unsigned)page >= UI_PAGE_COUNT || ui_setup_active() || powerpage_is_open()) return false;
	const char *why = NULL;
	if (ids[page] == SCR_COUNT) { /* about what is loaded */
		if (!nowplaying_loaded()) why = tr("Not playing");
		else if (page == UI_PAGE_LYRICS && !nowplaying_lyrics_allowed()) why = tr("No lyrics for this track");
	} else if (page != UI_PAGE_FAVOURITES) {
		bool card = page == UI_PAGE_BOOKS || page == UI_PAGE_SEARCH || page == UI_PAGE_ALBUMS || page == UI_PAGE_ARTISTS;
		if (card && !ui_library()) why = tr("No card");
	} else if (ui_library() && !library_has_favourites(ui_library()) &&
		!library_album_count(ui_library(), &(lib_album_query_t){.favourites = true})) {
		why = tr("No favourites yet");
	}
	if (why) {
		ui_toast("%s", why);
		return false;
	}
	if (ids[page] != SCR_COUNT) return ui_open_route(ids[page], 0, NULL);
	if (page == UI_PAGE_SONG_ALBUM || page == UI_PAGE_SONG_ARTIST) return open_song(page == UI_PAGE_SONG_ARTIST);
	close_over(true); /* Now Playing and its Queue are over the pages, not one of them */
	nowplaying_open();
	if (page == UI_PAGE_QUEUE) queue_page_open();
	else if (queue_page_is_open()) queue_page_close();
	if (page == UI_PAGE_LYRICS) nowplaying_lyrics_open();
	lv_refr_now(NULL);
	return true;
}

static void notify_book_saved(const nav_screen_t *s) {
	if (s->book_saved) s->book_saved();
}

void ui_book_saved(void) {
	nav_foreach(notify_book_saved);
}

static void notify_library(const nav_screen_t *s) {
	if (s->library_changed) s->library_changed();
}

void ui_cover_progress(size_t checked, size_t total) {
	char text[128];
	ui.covers_on = true;
	snprintf(text, sizeof text, tr("Adding covers\xe2\x80\xa6 %1$zu of %2$zu"), checked, total);
	pill_show(text);
}

void ui_library_event(const lib_event_t *ev) {
	char text[128];
	ui.lib_gen++;
	bool on_loading = loading_running();
	switch (ev->type) {
	case LIB_SCAN_STARTED:
		ui.covers_on = false;
		ui.covers_added = 0;
		ui.scanning = true;
		if (!on_loading) pill_show(tr("Indexing\xe2\x80\xa6"));
		loading_library_event(ev);
		nav_foreach(notify_library); /* an empty list says it is looking */
		settings_scan_changed();
		cpanel_changed();
		break;
	case LIB_SCAN_PROGRESS:
		snprintf(text, sizeof text, trn("Indexing\xe2\x80\xa6 %zu file", "Indexing\xe2\x80\xa6 %zu files", (long)ev->files), ev->files);
		if (!on_loading) pill_show(text);
		loading_library_event(ev);
		nav_foreach(notify_library);
		break;
	case LIB_SCAN_DONE:
		ui.scanning = false;
		pill_hide();
		if (ui.lib) library_playlist_retry_pending(ui.lib); /* playlist rows queued while the scan held the database */
		minibar_set(ui.playing_path, ui.playing); /* its track may have been indexed just now */
		queue_page_library_changed();
		loading_library_event(ev);
		nav_foreach(notify_library);
		settings_scan_changed();
		emptypage_scan_ended(true);
		cpanel_changed();
		mem_log("the scan's end", true);
		break;
	case LIB_SCAN_FAILED:
		ui.scanning = false;
		pill_hide();
		if (ui.lib) library_playlist_retry_pending(ui.lib);
		queue_page_library_changed();
		loading_library_event(ev);
		nav_foreach(notify_library); /* the playlist lists, with the rows just applied */
		ui_toast_status(TOAST_ERROR, tr("Library scan failed: %s"), ev->message);
		settings_scan_changed();
		emptypage_scan_ended(false);
		cpanel_changed();
		break;
	case LIB_COVERS_PROGRESS:
	case LIB_COVERS_DONE: {
		/* Cover text only once a set has been made: a pass that finds every
		 * album current (an incremental scan) stays on "Indexing". */
		if (ev->added > 0) ui.covers_on = true;
		/* A row that asked before its set was made remembers the missing
		 * file; let it ask again. */
		if (ev->added > ui.covers_added) thumbs_forget_failed();
		ui.covers_added = ev->added;
		if (ui.covers_on && !on_loading) ui_cover_progress(ev->files, ev->total);
		loading_library_event(ev);
		/* This event is sent before the batch commits, so the refresh may
		 * see no new key (a first index). Rows get their keys from the
		 * post-commit event every 20 albums and from COVERS_DONE, and from
		 * this one when a cover was remade. */
		const nav_screen_t *s = nav_current();
		if (s) notify_library(s);
		break;
	}
	}
}
