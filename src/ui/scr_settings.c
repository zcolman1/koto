#include "src/ui/scr_settings.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "src/app/bookmark.h"
#include "src/app/bookspeed.h"
#include "src/app/lsrules.h"
#include "src/core/lang.h"
#include "src/core/panel_rgb.h"
#include "src/core/prefs.h"
#include "src/core/utf8.h"
#include "src/library/library.h"
#include "src/library/text.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/cpanel.h"
#include "src/ui/cplogic.h"
#include "src/ui/cptiles.h"
#include "src/ui/kit.h"
#include "src/ui/locklogic.h"
#include "src/ui/nav.h"
#include "src/ui/npbook.h"
#include "src/ui/nplogic.h"
#include "src/ui/pagebg.h"
#include "src/ui/pickers.h"
#include "src/ui/scr_buttons.h"
#include "src/ui/scr_filepick.h"
#include "src/ui/scr_setsearch.h"
#include "src/ui/setfind.h"
#include "src/ui/sheet.h"
#include "src/ui/statusbar.h"
#include "src/ui/style.h"
#include "src/ui/scr_history.h"
#include "src/ui/theme.h"
#include "src/ui/ui.h"

#define ROOT_H (800 - KIT_STATUS_H)
#define GROUP_H 48     /* a section label's band: the label sits at its bottom */
#define LABEL_GAP 8    /* from the section label to the row below */
#define LABEL_X 40     /* a section label: the card's x 16 and the row's inset 24 */
#define GROUP_GAP 16   /* from a group's card to the next band */
#define TOP_GAP 12     /* above a first card that has no section label */
#define CARD_W 448     /* kit_card_group's width */
#define VALUE_GAP 10   /* between a row's value and its caret */
#define VALUE_MIN_W 60 /* the least room a row's value is left beside its name (a translated name is wider than English) */
#define SWITCH_W 64    /* kit_switch's width */
#define SWITCH_H 38    /* and its height */
#define ICON_CHIP_SIZE 44 /* top-level Settings row icon chip (icons_r28 centred inside) */
#define ICON_CHIP_X 16
#define ICON_CHIP_R 11
#define ICON_TEXT_X (ICON_CHIP_X + ICON_CHIP_SIZE + 16) /* 76: name and hairline start */
#define STORE_H 92        /* the System page's Storage card: headline, detail and level bar */
#define STORE_TEXT_Y 18   /* headline's top (type_title, baseline at +29) */
#define STORE_OF_Y 24     /* detail's top (type_secondary, baseline at +23: shares the headline's baseline) */
#define STORE_BAR_Y 64    /* level bar's top, 8 px tall */
#define STORE_BAR_H 8
#define STORE_INNER_W (CARD_W - 2 * KIT_MARGIN)
#define STORE_OF_MIN_W 80 /* the least room the detail keeps beside a long free-space string */

typedef enum { PG_MAIN, PG_DISPLAY, PG_COLOUR, PG_CONTROLS, PG_POWER, PG_LIBRARY, PG_SYSTEM, PG_COUNT } page_id_t;

typedef enum {
	/* Top-level Settings hub */
	ROW_WIFI, ROW_BLUETOOTH, ROW_LASTFM,
	ROW_SOUND, ROW_CAT_DISPLAY, ROW_CAT_CONTROLS, ROW_CAT_LIBRARY,
	ROW_CAT_POWER, ROW_CAT_SYSTEM,
	/* Display */
	ROW_ACCENT, ROW_NIGHT, ROW_COLOUR, ROW_PANEL_CAL, ROW_RED, ROW_GREEN, ROW_BLUE,
	ROW_NP, ROW_NP_ON_PLAY, ROW_PAGES, ROW_PLAYLISTS, ROW_BAR_PCT, ROW_BAR_VOLUME,
	/* Controls */
	ROW_LOCK, ROW_TILES, ROW_LISTS, ROW_KEYS_DARK, ROW_BUTTONS, ROW_REMOTE, ROW_PREV_RESTART, ROW_BACK, ROW_FORWARD, ROW_NEXT_FORWARD,
	ROW_REWIND,
	/* Power */
	ROW_TIMEOUT, ROW_STANDBY, ROW_STANDBY_AFTER, ROW_CHARGE_LIMIT, ROW_LIGHTS,
	/* Library */
	ROW_MUSIC_DIR, ROW_BOOKS_DIR, ROW_RESCAN, ROW_ARTICLES, ROW_LISTENING, ROW_CLEAR_HISTORY,
	/* System */
	ROW_DATETIME, ROW_USB, ROW_ADB, ROW_OTA, ROW_OTA_AUTO, ROW_UPDATE, ROW_STOCK, ROW_ABOUT,
	ROW_COUNT
} row_id_t;

/* The rows with a switch in place of a value and a caret. */
static bool is_switch(row_id_t id) {
	return id == ROW_ADB || id == ROW_OTA_AUTO || id == ROW_STANDBY || id == ROW_KEYS_DARK || id == ROW_NEXT_FORWARD || id == ROW_ARTICLES || id == ROW_PANEL_CAL || id == ROW_NP_ON_PLAY ||
		id == ROW_BAR_PCT || id == ROW_BAR_VOLUME || id == ROW_PREV_RESTART;
}

/* The articles row's name if it fits beside the switch, else the stacked name and its second line. */
/* TR: "The", "A" and "An" are the English articles the library ignores when sorting. Give your language's own articles as
 * examples, or keep the English ones. */
#define ARTICLES_FULL() tr("Sort without \u201cThe\u201d, \u201cA\u201d, \u201cAn\u201d")
#define ARTICLES_NAME() tr("Sort without articles")
#define KEYS_SUB() tr("When the screen is off") /* the side-keys row is always stacked: its name is wider than the room */
/* TR: the second line under "Previous restarts song": only once it has played this long */
#define PREV_SUB() tr("After the first 3 seconds")
/* TR: the second line under "Next skips forward" */
#define NEXT_SUB() tr("In audiobooks and podcasts")
/* TR: the second line under "Sort without articles": the same examples as that row's full text */
#define ARTICLES_SUB() tr("\u201cThe\u201d, \u201cA\u201d, \u201cAn\u201d")

/* The page a row leads to, where it does nothing else; the page is never Home, which is 0. */
static const struct {
	screen_id_t page;
	intptr_t arg;
} opens[ROW_COUNT] = {
	[ROW_WIFI] = {SCR_WIFI}, [ROW_BLUETOOTH] = {SCR_BLUETOOTH}, [ROW_LASTFM] = {SCR_LASTFM},
	[ROW_SOUND] = {SCR_SOUND}, [ROW_CAT_DISPLAY] = {SCR_SET_DISPLAY}, [ROW_CAT_CONTROLS] = {SCR_SET_CONTROLS},
	[ROW_CAT_LIBRARY] = {SCR_SET_LIBRARY}, [ROW_CAT_POWER] = {SCR_SET_POWER}, [ROW_CAT_SYSTEM] = {SCR_SET_SYSTEM},
	[ROW_ACCENT] = {SCR_ACCENT_ON}, [ROW_NIGHT] = {SCR_NIGHT}, [ROW_COLOUR] = {SCR_COLOUR}, [ROW_NP] = {SCR_NPSET},
	[ROW_PAGES] = {SCR_PAGESET}, [ROW_PLAYLISTS] = {SCR_PAGESET, 1}, [ROW_LOCK] = {SCR_LOCKSET},
	[ROW_TILES] = {SCR_CPTILES}, [ROW_LISTS] = {SCR_LISTS}, [ROW_BUTTONS] = {SCR_BUTTONS},
	[ROW_LISTENING] = {SCR_LISTENING_STATS}, [ROW_DATETIME] = {SCR_DATETIME},
};

/* What else the settings search finds a row by. */
static const char *const words[ROW_COUNT] = {
	[ROW_WIFI] = SET_WORDS("wifi, network, internet, wireless, wlan"),
	[ROW_BLUETOOTH] = SET_WORDS("headphones, earbuds, speaker, wireless, pair, connect, codec"),
	[ROW_LASTFM] = SET_WORDS("lastfm, scrobble, scrobbling"),
	[ROW_SOUND] = SET_WORDS("audio, volume"),
	[ROW_CAT_DISPLAY] = SET_WORDS("screen, look"),
	[ROW_CAT_CONTROLS] = SET_WORDS("buttons, keys, touch"),
	[ROW_CAT_LIBRARY] = SET_WORDS("music, files"),
	[ROW_CAT_POWER] = SET_WORDS("battery, energy, charging"),
	[ROW_CAT_SYSTEM] = SET_WORDS("device, storage, software"),
	[ROW_ACCENT] = SET_WORDS("colour, color, theme, hue, highlight"),
	[ROW_NIGHT] = SET_WORDS("blue light, warm, tint, evening"),
	[ROW_COLOUR] = SET_WORDS("colour, color, display, white balance"),
	[ROW_PANEL_CAL] = SET_WORDS("color, display"),
	[ROW_RED] = SET_WORDS("colour balance, color balance, white balance"),
	[ROW_GREEN] = SET_WORDS("colour balance, color balance, white balance"),
	[ROW_BLUE] = SET_WORDS("colour balance, color balance, white balance"),
	[ROW_NP] = SET_WORDS("player, background, blurred cover, look, mini player, lyrics, profiles"),
	[ROW_NP_ON_PLAY] = SET_WORDS("player, full screen, when playing"),
	[ROW_PAGES] = SET_WORDS("layout, background, blurred cover, artist pages, look"),
	[ROW_PLAYLISTS] = SET_WORDS("background, blurred cover, look"),
	[ROW_BAR_PCT] = SET_WORDS("percent, charge, status bar, number, hide"),
	[ROW_BAR_VOLUME] = SET_WORDS("level, number, speaker icon, hide"),
	[ROW_LOCK] = SET_WORDS("clock, locked"),
	[ROW_TILES] = SET_WORDS("quick settings, tiles, widgets, toggles, shortcuts"),
	[ROW_LISTS] = SET_WORDS("swipe, scrolling, touch, animation"),
	[ROW_KEYS_DARK] = SET_WORDS("buttons, screen off, pocket, lock, volume keys"),
	[ROW_BUTTONS] = SET_WORDS("keys, remap, double press, hold, shortcut, power button"),
	[ROW_REMOTE] = SET_WORDS("headset, earphones, inline, buttons, wired"),
	[ROW_PREV_RESTART] = SET_WORDS("back, previous track, skip, start again, beginning"),
	[ROW_BACK] = SET_WORDS("rewind, seek, seconds, audiobooks, podcasts"),
	[ROW_FORWARD] = SET_WORDS("fast forward, seek, seconds, audiobooks, podcasts"),
	[ROW_NEXT_FORWARD] = SET_WORDS("button, audiobooks, podcasts, chapter, episode"),
	[ROW_REWIND] = SET_WORDS("resume, go back, audiobooks, podcasts"),
	[ROW_TIMEOUT] = SET_WORDS("display, turn off, screen off, auto lock"),
	[ROW_STANDBY] = SET_WORDS("standby, suspend, battery saving"),
	[ROW_STANDBY_AFTER] = SET_WORDS("standby, suspend, idle, minutes"),
	[ROW_CHARGE_LIMIT] = SET_WORDS("battery, charging, percent"),
	[ROW_LIGHTS] = SET_WORDS("led, brightness"),
	[ROW_MUSIC_DIR] = SET_WORDS("directory, path, sd card"),
	[ROW_BOOKS_DIR] = SET_WORDS("directory, path, sd card"),
	[ROW_RESCAN] = SET_WORDS("refresh, update, index, new music, sd card"),
	[ROW_ARTICLES] = SET_WORDS("the, order, artists, alphabetical"),
	[ROW_LISTENING] = SET_WORDS("statistics, listening time, history, most played"),
	[ROW_CLEAR_HISTORY] = SET_WORDS("delete, erase, recently played, listening stats"),
	[ROW_DATETIME] = SET_WORDS("clock, calendar"),
	[ROW_USB] = SET_WORDS("mass storage, file transfer, computer, cable, dac, charge only"),
	[ROW_ADB] = SET_WORDS("usb debugging, developer, computer"),
	[ROW_OTA] = SET_WORDS("upgrade, new version, firmware, download"),
	[ROW_OTA_AUTO] = SET_WORDS("updates, new version"),
	[ROW_UPDATE] = SET_WORDS("upgrade, firmware, install, file"),
	[ROW_STOCK] = SET_WORDS("original, reboot, hiby"),
	[ROW_ABOUT] = SET_WORDS("version, build, information"),
};

static const char *const appearance_names[] = {TR_MARK("Dark"), TR_MARK("Light")};
static const char *const usb_names[] = {TR_MARK("Ask"), TR_MARK("Mass storage"), TR_MARK("Charge only"), TR_MARK("USB DAC")}; /* indexed by ui_usb_mode_t */
static const char *const lights_names[] = {"Off" /* tr_item_level */, TR_MARK("Dim"), TR_MARK("Normal")}; /* indexed by ui_lights_t */
/* The Charge limit slider's places, 5 % apart: 50 to 95 %, then Off where 100 % would be. */
#define CHARGE_LIMIT_STEP 5
#define CHARGE_LIMIT_LO (50 / CHARGE_LIMIT_STEP)
#define CHARGE_LIMIT_OFF (100 / CHARGE_LIMIT_STEP)
static const char *const timeout_names[] = {TR_MARK("15 s"), TR_MARK("30 s"), TR_MARK("1 min"), TR_MARK("2 min"), TR_MARK("5 min"), TR_MARK("Never")};
static const int timeout_secs[] = {15, 30, 60, 120, 300, 0};
#define TIMEOUT_N 6
static const char *const after_names[] = {TR_MARK("15 s"), TR_MARK("30 s"), TR_MARK("1 min"), TR_MARK("2 min"), TR_MARK("5 min"), TR_MARK("10 min")};
static const int after_secs[] = {15, 30, 60, 120, 300, 600};
#define AFTER_N 6
/* TR: how far a skip back or forward goes */
static const char *const skip_names[BOOKSPEED_SKIPS] = {TR_MARK("5 s"), TR_MARK("10 s"), TR_MARK("15 s"), TR_MARK("30 s"), TR_MARK("45 s"), TR_MARK("60 s"), TR_MARK("90 s")}; /* bookspeed_skips */
/* The most it goes back: less after a shorter pause (bookmark.h). */
static const char *const rewind_names[BOOKMARK_REWIND_COUNT] = {"Off" /* tr_item */, TR_MARK("10 s"), TR_MARK("30 s")}; /* by bookmark_rewind_t */

static struct {
	nav_screen_t scr[PG_COUNT];
	screen_id_t made; /* the page whose rows are being made */
	lv_obj_t *col[PG_COUNT];
	lv_obj_t *value[ROW_COUNT]; /* the value label (under the name for stacked rows) */
	lv_obj_t *caret[ROW_COUNT]; /* the row's caret, NULL where it opens nothing */
	lv_obj_t *sw[ROW_COUNT];    /* the switches, NULL where the row has none */
	lv_obj_t *store_wrap, *store_free, *store_of, *store_track, *store_fill; /* System's Storage card */
	picker_appearance_t app_picker;
	picker_np_open_t np_picker;
	bool screen_off;
	int channel;
	bool rgb_changed;
	ui_system_t sys;
	char version[64], built[64]; /* sys.version and sys.built are copied here */
	char timeout_text[16];       /* the Screen timeout value when it is not one of the six */
	char after_text[16];         /* the Sleep after value when it is not one of the six */
	char update_size[24];        /* "3.5 MB", for the confirm sheet */
	ui_update_phase_t ota;       /* koto's own update, as last shown */
	bool ota_sheet;              /* and its sheet is open */
} s;

/* Reads system state once into s.sys (used by Display, Controls, Power and System). */
static void read_sys(void) {
	const ui_actions_t *a = ui_actions();
	memset(&s.sys, 0, sizeof s.sys);
	if (a && a->get_system) a->get_system(&s.sys);
	snprintf(s.version, sizeof s.version, "%s", s.sys.version ? s.sys.version : tr("unknown"));
	snprintf(s.built, sizeof s.built, "%s", s.sys.built ? s.sys.built : tr("unknown"));
}

/* The Power page: Sleep after is dim (and its taps ignored) while Sleep when idle is off or
 * the device cannot suspend. */
static bool after_usable(void) {
	return s.sys.suspend_available && s.sys.standby_on;
}

/* "75 %", or "Off" for 0. */
static void charge_limit_pct_text(int pct, char *buf, size_t n) {
	if (pct > 0) snprintf(buf, n, "%d %%", pct);
	else snprintf(buf, n, "%s", trc("level", "Off"));
}

/* Whether a row can be used now, for the settings search (setfind_page) and the pages. */
static bool power_there(int id) {
	return id == ROW_STANDBY ? s.sys.suspend_available : id == ROW_STANDBY_AFTER ? after_usable() : true;
}

static bool colour_there(int id) {
	return id == ROW_PANEL_CAL ? s.sys.panel_cal_available : s.sys.panel_cal && s.sys.panel_rgb_available;
}

static void refresh_power(void) {
	read_sys();
	const char *shown = NULL;
	for (int i = 0; i < TIMEOUT_N; i++)
		if (timeout_secs[i] == s.sys.screen_timeout_s) shown = tr(timeout_names[i]);
	if (!shown) { /* set by hand: shown as itself until changed */
		snprintf(s.timeout_text, sizeof s.timeout_text, "%d s", s.sys.screen_timeout_s);
		shown = s.timeout_text;
	}
	lv_label_set_text(s.value[ROW_TIMEOUT], shown);

	lv_obj_set_state(s.sw[ROW_STANDBY], LV_STATE_CHECKED, s.sys.standby_on);
	lv_obj_set_state(s.sw[ROW_STANDBY], LV_STATE_DISABLED, !s.sys.suspend_available);
	lv_obj_set_flag(lv_obj_get_parent(s.sw[ROW_STANDBY]), LV_OBJ_FLAG_CLICKABLE, s.sys.suspend_available);
	shown = NULL;
	for (int i = 0; i < AFTER_N; i++)
		if (after_secs[i] == s.sys.standby_after_s) shown = tr(after_names[i]);
	if (!shown) {
		snprintf(s.after_text, sizeof s.after_text, "%d s", s.sys.standby_after_s);
		shown = s.after_text;
	}
	if (!s.sys.suspend_available) shown = tr("Unavailable");
	lv_label_set_text(s.value[ROW_STANDBY_AFTER], shown);
	role_t r = after_usable() ? ROLE_TEXT : ROLE_TEXT_FAINT;
	style_text(lv_obj_get_child(lv_obj_get_parent(s.value[ROW_STANDBY_AFTER]), 0), NULL, r);
	style_text(s.value[ROW_STANDBY_AFTER], NULL, after_usable() ? ROLE_TEXT_DIM : ROLE_TEXT_FAINT);
	lv_obj_set_flag(lv_obj_get_parent(s.value[ROW_STANDBY_AFTER]), LV_OBJ_FLAG_CLICKABLE, after_usable());

	char limit[32];
	charge_limit_pct_text(s.sys.charge_limit, limit, sizeof limit);
	lv_label_set_text(s.value[ROW_CHARGE_LIMIT], limit);
	lv_label_set_text(s.value[ROW_LIGHTS], tr_item_level(lights_names[s.sys.lights]));
}

/* The Library page and top-level Library row: "Scanning…" while a scan runs, folder labels, and the articles
 * switch from library.strip_articles, disabled while a scan runs (or when the app cannot switch it). */
static void refresh_library(void) {
	const ui_actions_t *a = ui_actions();
	bool scanning = ui_scanning();
	const char *scan_txt = scanning ? tr("Scanning\u2026") : "";
	if (s.value[ROW_CAT_LIBRARY]) lv_label_set_text(s.value[ROW_CAT_LIBRARY], scan_txt);
	if (s.value[ROW_RESCAN]) lv_label_set_text(s.value[ROW_RESCAN], scan_txt);
	char rel[LIB_DIR_MAX], shown[3 * LIB_DIR_MAX + 16];
	if (s.value[ROW_MUSIC_DIR]) {
		lib_music_dir(rel, sizeof rel);
		if (!rel[0]) snprintf(shown, sizeof shown, "%s", tr("Entire SD card"));
		else ls_folder_label(rel, shown, sizeof shown);
		lv_label_set_text(s.value[ROW_MUSIC_DIR], shown);
	}
	if (s.value[ROW_BOOKS_DIR]) {
		lib_books_dir(rel, sizeof rel);
		if (!rel[0]) snprintf(shown, sizeof shown, "%s", tr("By tag & .m4b only"));
		else ls_folder_label(rel, shown, sizeof shown);
		lv_label_set_text(s.value[ROW_BOOKS_DIR], shown);
	}
	if (s.sw[ROW_ARTICLES]) {
		lv_obj_set_state(s.sw[ROW_ARTICLES], LV_STATE_CHECKED, strcmp(prefs_get("library.strip_articles", "1"), "0") != 0);
		lv_obj_set_state(s.sw[ROW_ARTICLES], LV_STATE_DISABLED, scanning || !a || !a->set_strip_articles);
	}
}

static void refresh_storage(void);

void settings_scan_changed(void) {
	refresh_library();
	if (s.scr[PG_SYSTEM].root && !lv_obj_has_flag(s.scr[PG_SYSTEM].root, LV_OBJ_FLAG_HIDDEN)) refresh_storage();
}

/* The Appearance value on top-level Settings and the selected check in Display's visual picker. */
static void appearance_shown(void) {
	bool light = style_appearance() == APPEARANCE_LIGHT;
	if (s.value[ROW_CAT_DISPLAY]) lv_label_set_text(s.value[ROW_CAT_DISPLAY], tr(appearance_names[light ? 1 : 0]));
	picker_appearance_sync(&s.app_picker);
}

/* The Accent row's value, the hue's name. */
static void accent_shown(void) {
	if (s.value[ROW_ACCENT]) lv_label_set_text(s.value[ROW_ACCENT], tr(palette_accent_label(style_accent())));
}

/* Single style_listen callback for both Appearance and Accent labels. */
static void on_style_changed(void) {
	appearance_shown();
	accent_shown();
}

/* "2 rows · 6 tiles", or "Full screen · 2 rows": the panel's layout (the Control Panel page, scr_cptiles.c). */
static void tiles_shown(void) {
	int rows = cpanel_rows();
	cpt_order_t o;
	cpt_parse(prefs_get("cpanel.tiles_order", ""), cpt_cap_rows(rows), &o);
	char text[96], rows_text[64];
	/* TR: the Control Panel row's value is "<rows> · <tiles>", e.g. "2 rows · 6 tiles" */
	snprintf(rows_text, sizeof rows_text, trn("%d row", "%d rows", (long)rows), rows);
	if (cpanel_full()) snprintf(text, sizeof text, "%s \u00b7 %s", tr("Full screen"), rows_text);
	else snprintf(text, sizeof text, trn("%s \u00b7 %d tile", "%s \u00b7 %d tiles", (long)o.n), rows_text, o.n);
	lv_label_set_text(s.value[ROW_TILES], text);
}

static void night_shown(void) {
	const ui_actions_t *a = ui_actions();
	ui_night_t n = {0};
	if (a && a->night_get) a->night_get(&n);
	lv_label_set_text(s.value[ROW_NIGHT], n.schedule && n.clock_set ? tr("Scheduled") : n.on ? trc("switch", "On") : trc("switch", "Off"));
}

void settings_night_changed(void) {
	if (s.value[ROW_NIGHT]) night_shown();
}

static void np_open_shown(void) {
	picker_np_open_sync(&s.np_picker);
}

static void refresh_display(void) {
	read_sys();
	appearance_shown();
	accent_shown();
	night_shown();
	/* "Off" on a panel without it too: "Unavailable", which the page says, doesn't fit beside the name. */
	lv_label_set_text(s.value[ROW_COLOUR], s.sys.panel_cal && s.sys.panel_cal_available ?
	                  trc("switch", "On") : trc("switch", "Off"));
	lv_label_set_text(s.value[ROW_NP], tr(np_bg_label(np_bg_parse(prefs_get("ui.np", NULL)))));
	np_open_shown();
	lv_obj_set_state(s.sw[ROW_NP_ON_PLAY], LV_STATE_CHECKED, ui_np_on_play());
	lv_label_set_text(s.value[ROW_PLAYLISTS], tr(np_bg_label(pagebg_playlist_bg())));
	lv_label_set_text(s.value[ROW_PAGES], tr(np_bg_label(pagebg_bg())));
	lv_obj_set_state(s.sw[ROW_BAR_PCT], LV_STATE_CHECKED, statusbar_pref(STATUSBAR_PREF_PCT));
	lv_obj_set_state(s.sw[ROW_BAR_VOLUME], LV_STATE_CHECKED, statusbar_pref(STATUSBAR_PREF_VOLUME));
}

static int skip_index(bool forward) {
	int secs = bookspeed_skip_s(prefs_get(forward ? "book.forward_s" : "book.back_s", NULL), forward), i = 0;
	while (i < BOOKSPEED_SKIPS - 1 && bookspeed_skips[i] != secs) i++;
	return i;
}

static void refresh_controls(void) {
	read_sys();
	lock_prefs_t p;
	lock_prefs_read(&p);
	lv_label_set_text(s.value[ROW_LOCK], p.on ? trc("switch", "On") : trc("switch", "Off"));
	tiles_shown();
	lv_obj_set_state(s.sw[ROW_KEYS_DARK], LV_STATE_CHECKED, s.sys.keys_screen_off);
	lv_label_set_text(s.value[ROW_BACK], tr(skip_names[skip_index(false)]));
	lv_label_set_text(s.value[ROW_FORWARD], tr(skip_names[skip_index(true)]));
	lv_obj_set_state(s.sw[ROW_NEXT_FORWARD], LV_STATE_CHECKED, strcmp(prefs_get("book.next_forward", "0"), "1") == 0);
	lv_obj_set_state(s.sw[ROW_PREV_RESTART], LV_STATE_CHECKED, strcmp(prefs_get("player.prev_restart", "1"), "0") != 0);
	lv_label_set_text(s.value[ROW_REWIND], tr_item(rewind_names[bookmark_rewind_parse(prefs_get(BOOKMARK_REWIND_PREF, NULL))]));
}

static void refresh_storage(void) {
	if (!s.store_wrap) return;
	uint64_t avail = 0, total = 0;
	bool have = ui_card_space(&avail, &total);
	lv_obj_set_flag(s.store_track, LV_OBJ_FLAG_HIDDEN, !have);
	if (!have) {
		lv_obj_set_height(s.store_wrap, KIT_ROW_TEXT_H);
		lv_obj_set_pos(s.store_free, KIT_MARGIN, (KIT_ROW_TEXT_H - lv_font_get_line_height(type_title)) / 2);
		lv_obj_set_width(s.store_free, STORE_INNER_W);
		kit_label_set(s.store_free, tr("No card"));
		kit_label_set(s.store_of, "");
		return;
	}
	lv_obj_set_height(s.store_wrap, STORE_H);
	lv_obj_set_pos(s.store_free, KIT_MARGIN, STORE_TEXT_Y);
	size_t tracks = 0;
	library_music_counts(ui_library(), NULL, &tracks);
	char f[32], t[32], c[24], freetext[64], cnt[96], of[160];
	cp_size_text(avail, f, sizeof f);
	cp_size_text(total, t, sizeof t);
	cp_count_text(tracks, c, sizeof c);
	/* TR: storage free, %s is a size like "12.5 GB". */
	snprintf(freetext, sizeof freetext, tr("%s free"), f);
	snprintf(cnt, sizeof cnt, trn("%s track", "%s tracks", (long)tracks), c);
	/* TR: %1$s is the card's total size ("64 GB"), %2$s the track count ("1,204 tracks"). */
	snprintf(of, sizeof of, tr("of %1$s \xc2\xb7 %2$s"), t, cnt);
	int32_t fw = lv_text_get_width(freetext, (uint32_t)strlen(freetext), type_title, 0);
	int32_t max_fw = STORE_INNER_W - VALUE_GAP - STORE_OF_MIN_W;
	if (fw > max_fw) fw = max_fw;
	lv_obj_set_width(s.store_free, fw);
	lv_obj_set_pos(s.store_of, KIT_MARGIN + fw + VALUE_GAP, STORE_OF_Y);
	lv_obj_set_width(s.store_of, STORE_INNER_W - fw - VALUE_GAP);
	kit_label_set(s.store_free, freetext);
	kit_label_set(s.store_of, of);
	uint64_t used = avail >= total ? 0 : total - avail;
	lv_obj_set_flag(s.store_fill, LV_OBJ_FLAG_HIDDEN, used == 0);
	if (used > 0) {
		int32_t bw = (int32_t)(used * (uint64_t)STORE_INNER_W / total);
		lv_obj_set_width(s.store_fill, bw < STORE_BAR_H ? STORE_BAR_H : bw > STORE_INNER_W ? STORE_INNER_W : bw);
	}
}

static void refresh_update(void);

static void refresh_system(void) {
	read_sys();
	refresh_storage();
	refresh_update();
	lv_label_set_text(s.value[ROW_USB], tr(usb_names[s.sys.usb]));
	lv_obj_set_state(s.sw[ROW_ADB], LV_STATE_CHECKED, s.sys.adb);
	if (s.sys.update_ready) {
		uint64_t n = s.sys.update_size;
		if (n < 1024 * 1024) snprintf(s.update_size, sizeof s.update_size, "%u KB", (unsigned)((n + 1023) / 1024));
		else snprintf(s.update_size, sizeof s.update_size, "%.1f MB", (double)n / (1024 * 1024));
	}
	/* The caret says the row opens a sheet: it does only when there is a file. */
	if (s.sys.update_ready) lv_obj_remove_flag(s.caret[ROW_UPDATE], LV_OBJ_FLAG_HIDDEN);
	else lv_obj_add_flag(s.caret[ROW_UPDATE], LV_OBJ_FLAG_HIDDEN);
}

static void read_update(ui_update_t *u) {
	const ui_actions_t *a = ui_actions();
	memset(u, 0, sizeof *u);
	if (a && a->update_state) a->update_state(u);
}

/* System's Updates row and its switch, and the System row's value on the first page. */
static void refresh_update(void) {
	ui_update_t u;
	read_update(&u);
	char text[64] = "";
	switch (u.phase) {
	case UI_UPDATE_NONE: break;
	case UI_UPDATE_CHECKING: snprintf(text, sizeof text, "%s", tr("Checking\u2026")); break;
	/* TR: %s is a version, "0.10.0" */
	case UI_UPDATE_FOUND: snprintf(text, sizeof text, tr("%s available"), u.version); break;
	case UI_UPDATE_DOWNLOADING:
		/* TR: an update's download, in a row's value */
		snprintf(text, sizeof text, tr("Downloading %d %%"), u.size ? (int)(u.have * 100 / u.size) : 0);
		break;
	/* TR: %s is a version, "0.10.0": downloaded, it can be installed */
	case UI_UPDATE_READY: snprintf(text, sizeof text, tr("%s ready"), u.version); break;
	}
	s.ota = u.phase;
	kit_label_set(s.value[ROW_OTA], text);
	lv_obj_set_state(s.sw[ROW_OTA_AUTO], LV_STATE_CHECKED, u.auto_check);
	lv_label_set_text(s.value[ROW_CAT_SYSTEM], u.version[0] ? tr("Update available") : "");
}

/* The Bluetooth row's value: "Off", "On", or the device connected for audio. */
static void refresh_bt(void) {
	const ui_actions_t *a = ui_actions();
	ui_bt_state_t st = {0};
	if (a && a->bt_state) a->bt_state(&st);
	lv_label_set_text(s.value[ROW_BLUETOOTH], st.on && st.audio ? st.name : st.on ? trc("switch", "On") : trc("switch", "Off"));
}

void settings_bt_changed(void) {
	if (s.value[ROW_BLUETOOTH]) refresh_bt();
}

/* The Last.fm row's value: the username, or "Off" (signed out, or no card to keep plays on). */
static void refresh_lastfm(void) {
	const ui_actions_t *a = ui_actions();
	ui_lastfm_t st = {0};
	if (a && a->lastfm_state) a->lastfm_state(&st);
	lv_label_set_text(s.value[ROW_LASTFM], st.available && st.signed_in && st.user[0] ? st.user : trc("switch", "Off"));
}

void settings_lastfm_changed(void) {
	if (s.value[ROW_LASTFM]) refresh_lastfm();
}

/* The Wi-Fi row's value: "Off", "On", or the network connected to. */
static void refresh_wifi(void) {
	const ui_actions_t *a = ui_actions();
	ui_wifi_state_t st = {0};
	if (a && a->wifi_state) a->wifi_state(&st);
	char shown[UI_SSID_SHOWN_MAX];
	utf8_sanitize(st.ssid, strlen(st.ssid), shown, sizeof shown);
	lv_label_set_text(s.value[ROW_WIFI], !st.on ? trc("switch", "Off") : st.conn == UI_WIFI_CONN_CONNECTED ? shown : trc("switch", "On"));
}

void settings_wifi_changed(void) {
	if (s.value[ROW_WIFI]) refresh_wifi();
}

static void refresh_main(void) {
	refresh_wifi();
	refresh_bt();
	refresh_lastfm();
	refresh_update();
	appearance_shown();
	refresh_library();
}

/* ---- sheet callbacks -------------------------------------------------------- */

static void on_music_dir_picked(const char *abs_or_null) {
	if (!abs_or_null || !ui_library()) return;
	char rel[LIB_DIR_MAX];
	if (!ls_folder_rel(library_root(ui_library()), abs_or_null, rel, sizeof rel)) return;
	const ui_actions_t *a = ui_actions();
	if (a && a->set_music_dir && !a->set_music_dir(rel, true)) ui_toast(tr("Wait for the scan to finish"));
	refresh_library();
}

static void on_books_dir_picked(const char *abs_or_null) {
	if (!abs_or_null || !ui_library()) return;
	char rel[LIB_DIR_MAX];
	if (!ls_folder_rel(library_root(ui_library()), abs_or_null, rel, sizeof rel)) return;
	const ui_actions_t *a = ui_actions();
	if (a && a->set_books_dir && !a->set_books_dir(rel, true)) ui_toast(tr("Wait for the scan to finish"));
	refresh_library();
}

void settings_pick_library_folder(bool books) {
	if (!ui_library()) {
		ui_toast(tr("No SD card inserted"));
		return;
	}
	if (ui_scanning()) {
		ui_toast(tr("Wait for the scan to finish"));
		return;
	}
	char rel[LIB_DIR_MAX], start[1024];
	if (books) lib_books_dir(rel, sizeof rel);
	else lib_music_dir(rel, sizeof rel);
	const char *root = library_root(ui_library());
	if (!ls_folder_abs(root, rel, start, sizeof start)) snprintf(start, sizeof start, "%s", root);
	filepick_open_folder_ex(start, books ? tr("Audiobooks folder") : tr("Music folder"), tr("Use this folder"),
		books ? on_books_dir_picked : on_music_dir_picked);
}

static void usb_chosen(void *ud, int choice) {
	(void)ud;
	const ui_actions_t *a = ui_actions();
	if (choice < 0 || choice > UI_USB_DAC) return;
	if (a && a->set_usb_mode) a->set_usb_mode((ui_usb_mode_t)choice);
	refresh_system();
}

static void lights_chosen(void *ud, int choice) {
	(void)ud;
	const ui_actions_t *a = ui_actions();
	if (choice < UI_LIGHTS_OFF || choice > UI_LIGHTS_NORMAL) return;
	if (a && a->set_indicator_lights) a->set_indicator_lights((ui_lights_t)choice);
	refresh_power();
}

void settings_power_changed(void) {
	if (s.value[ROW_CHARGE_LIMIT]) refresh_power();
}

static void charge_limit_text(int place, char *buf, size_t n) {
	charge_limit_pct_text(place >= CHARGE_LIMIT_OFF ? 0 : place * CHARGE_LIMIT_STEP, buf, n);
}

static void on_charge_limit(int place) {
	const ui_actions_t *a = ui_actions();
	if (a && a->set_charge_limit) a->set_charge_limit(place >= CHARGE_LIMIT_OFF ? 0 : place * CHARGE_LIMIT_STEP);
	refresh_power();
}

/* The slider's place for a limit: the nearest for one set by hand, which stays as it is until the slider moves. */
static int charge_limit_place(int pct) {
	if (pct <= 0) return CHARGE_LIMIT_OFF;
	int place = (pct + CHARGE_LIMIT_STEP / 2) / CHARGE_LIMIT_STEP;
	return place >= CHARGE_LIMIT_OFF ? CHARGE_LIMIT_OFF - 1 : place; /* a limit is never shown as Off */
}

static void timeout_chosen(void *ud, int choice) {
	(void)ud;
	const ui_actions_t *a = ui_actions();
	if (choice < 0 || choice >= TIMEOUT_N) return;
	if (a && a->set_screen_timeout) a->set_screen_timeout(timeout_secs[choice]);
	refresh_power();
}

static void skip_chosen(void *ud, int choice) { /* ud: the preference */
	if (choice < 0 || choice >= BOOKSPEED_SKIPS) return;
	char secs[8];
	snprintf(secs, sizeof secs, "%d", bookspeed_skips[choice]);
	prefs_set(ud, secs);
	npbook_skips_changed();
	refresh_controls();
}

static void rewind_chosen(void *ud, int choice) {
	(void)ud;
	if (choice < 0 || choice >= BOOKMARK_REWIND_COUNT) return;
	prefs_set(BOOKMARK_REWIND_PREF, bookmark_rewind_name((bookmark_rewind_t)choice)); /* read at each resume */
	refresh_controls();
}

static void after_chosen(void *ud, int choice) {
	(void)ud;
	const ui_actions_t *a = ui_actions();
	if (choice < 0 || choice >= AFTER_N) return;
	if (a && a->set_standby) a->set_standby(s.sys.standby_on, after_secs[choice]);
	refresh_power();
}

static void update_chosen(void *ud, int choice) {
	(void)ud;
	const ui_actions_t *a = ui_actions();
	if (choice == 0 && a && a->update_from_sd) a->update_from_sd();
}

static void ota_chosen(void *ud, int choice) {
	const ui_actions_t *a = ui_actions();
	s.ota_sheet = false;
	if (choice != 0 || !a) return;
	switch ((ui_update_phase_t)(intptr_t)ud) { /* what the sheet was about: it may have moved on under it */
	case UI_UPDATE_FOUND: a->update_download(); break;
	case UI_UPDATE_DOWNLOADING: a->update_cancel(); break;
	case UI_UPDATE_READY: a->update_install(); break;
	default: break;
	}
}

/* The sheet of an update found, coming or here. */
static void open_ota(const ui_update_t *u) {
	char title[48], size[32], body[256];
	snprintf(title, sizeof title, "koto %s", u->version);
	cp_size_text(u->size, size, sizeof size);
	sheet_row_t rows[] = {{.kind = SHEET_ROW_BUTTON}, {.kind = SHEET_ROW_BUTTON, .text = tr("Cancel")}};
	switch (u->phase) {
	case UI_UPDATE_FOUND:
		rows[0].text = tr("Download");
		/* TR: %1$s is a size ("46 MB"), %2$s this koto's version ("0.9.0") */
		snprintf(body, sizeof body, tr("A %1$s download, saved to the card. You have koto %2$s."), size, s.version);
		break;
	case UI_UPDATE_DOWNLOADING:
		rows[0].text = tr("Stop the download");
		rows[1].text = tr("Close");
		snprintf(body, sizeof body, "%s", tr("You can go on listening. What has come is kept if you stop."));
		break;
	case UI_UPDATE_READY:
		rows[0].text = tr("Install");
		snprintf(body, sizeof body, "%s", tr("The R1 restarts into recovery and installs it."));
		break;
	default: return;
	}
	sheet_set_body(body);
	sheet_open_rows(title, rows, 2, ota_chosen, (void *)(intptr_t)u->phase);
	s.ota_sheet = true; /* after: a sheet it takes the place of was closed first */
}

void settings_update_changed(void) {
	if (!s.value[ROW_OTA]) return;
	ui_update_phase_t was = s.ota;
	refresh_update();
	bool found = was == UI_UPDATE_CHECKING && (s.ota == UI_UPDATE_FOUND || s.ota == UI_UPDATE_READY);
	bool here = was == UI_UPDATE_DOWNLOADING && s.ota == UI_UPDATE_READY;
	if (!found && !here) return;
	ui_update_t u;
	read_update(&u);
	if (nav_current_id() == SCR_SET_SYSTEM && (s.ota_sheet || !sheet_is_open())) {
		open_ota(&u);
	} else if (here) {
		/* TR: %s is a version, "0.10.0"; "Settings > System" as those two are translated */
		ui_toast(tr("koto %s is downloaded: install it in Settings > System"), u.version);
	}
}

static void adb_set(bool on) {
	const ui_actions_t *a = ui_actions();
	if (a && a->set_adb && a->set_adb(on)) lv_obj_set_state(s.sw[ROW_ADB], LV_STATE_CHECKED, on);
}

static void adb_on_chosen(void *ud, int choice) {
	(void)ud;
	if (choice == 0) adb_set(true);
}

/* The ADB switch, alone of its row (a stray tap on the row must not open the R1 to a computer): off at once; on once
 * confirmed, as ADB has no password and stays on across restarts. */
static void on_adb_switch(lv_event_t *e) {
	(void)e;
	const ui_actions_t *a = ui_actions();
	if (!a || !a->set_adb) return; /* the switch is disabled */
	if (lv_obj_has_state(s.sw[ROW_ADB], LV_STATE_CHECKED)) {
		adb_set(false);
		return;
	}
	sheet_set_body(tr("Anyone with a USB cable and a computer can get full access to the R1, including saved passwords and logins, until you switch it off."));
	sheet_open_confirm(tr("Turn on ADB"), tr("Turn on"), false, adb_on_chosen, NULL);
}

static void stock_chosen(void *ud, int choice) {
	(void)ud;
	const ui_actions_t *a = ui_actions();
	if (choice == 0 && a && a->boot_stock) a->boot_stock();
}

/* A choice sheet: one tick row per name (TR_MARKed by every caller, translated here), the current one (an index, -1 for none)
 * ticked. The title is translated by the caller. */
static void open_choice_ex(bool level, const char *title, const char *const *names, int n, int current, sheet_fn fn) {
	sheet_row_t rows[SHEET_MAX_ROWS];
	if (n > SHEET_MAX_ROWS) n = SHEET_MAX_ROWS;
	for (int i = 0; i < n; i++) rows[i] = (sheet_row_t){.kind = SHEET_ROW_CHECK, .text = level ? tr_item_level(names[i]) : tr_item(names[i]), .checked = i == current};
	sheet_open_rows(title, rows, (size_t)n, fn, NULL);
}

static void open_choice(const char *title, const char *const *names, int n, int current, sheet_fn fn) {
	open_choice_ex(false, title, names, n, current, fn);
}

static void open_skip(const char *title, bool forward) {
	sheet_row_t rows[BOOKSPEED_SKIPS];
	for (int i = 0; i < BOOKSPEED_SKIPS; i++)
		rows[i] = (sheet_row_t){.kind = SHEET_ROW_CHECK, .text = tr(skip_names[i]), .checked = i == skip_index(forward)};
	sheet_open_rows(title, rows, BOOKSPEED_SKIPS, skip_chosen, forward ? "book.forward_s" : "book.back_s");
}

static int timeout_index(void) {
	for (int i = 0; i < TIMEOUT_N; i++)
		if (timeout_secs[i] == s.sys.screen_timeout_s) return i;
	return -1; /* set by hand: none ticked */
}

static int after_index(void) {
	for (int i = 0; i < AFTER_N; i++)
		if (after_secs[i] == s.sys.standby_after_s) return i;
	return -1; /* set by hand: none ticked */
}

/* ---- row clicks ------------------------------------------------------------- */

static const char *const channels[] = {TR_MARK("Red"), TR_MARK("Green"), TR_MARK("Blue")};
static const int defaults[] = PANEL_RGB_DEFAULT;

static void rgb_text(int v, char *buf, size_t n) {
	snprintf(buf, n, v > 0 ? "+%d" : "%d", v);
}

static void refresh_colour(void) {
	read_sys();
	lv_obj_set_state(s.sw[ROW_PANEL_CAL], LV_STATE_CHECKED, s.sys.panel_cal && s.sys.panel_cal_available);
	lv_obj_set_state(s.sw[ROW_PANEL_CAL], LV_STATE_DISABLED, !s.sys.panel_cal_available);
	lv_obj_set_flag(lv_obj_get_parent(s.sw[ROW_PANEL_CAL]), LV_OBJ_FLAG_CLICKABLE, s.sys.panel_cal_available);
	bool enabled = colour_there(ROW_RED);
	for (int i = 0; i < 3; i++) {
		lv_obj_t *label = s.value[ROW_RED + i];
		char text[16];
		rgb_text(s.sys.panel_rgb[i], text, sizeof text);
		lv_label_set_text(label, s.sys.panel_rgb_available ? text : tr("Unavailable"));
		lv_obj_t *row = lv_obj_get_parent(label);
		lv_obj_set_state(row, LV_STATE_DISABLED, !enabled);
		lv_obj_set_style_opa(row, enabled ? LV_OPA_COVER : LV_OPA_50, 0);
	}
}

static void preview_rgb(int v) {
	const ui_actions_t *a = ui_actions();
	s.sys.panel_rgb[s.channel] = v;
	s.rgb_changed = true;
	a->set_panel_rgb(s.sys.panel_rgb, false);
	char text[16];
	rgb_text(v, text, sizeof text);
	lv_label_set_text(s.value[ROW_RED + s.channel], text);
}

static void save_rgb(void) {
	const ui_actions_t *a = ui_actions();
	if (s.rgb_changed && a && a->set_panel_rgb) a->set_panel_rgb(s.sys.panel_rgb, true);
	s.rgb_changed = false;
}

static void on_row(lv_event_t *e) {
	row_id_t id = (row_id_t)(intptr_t)lv_event_get_user_data(e);
	const ui_actions_t *a = ui_actions();
	if (opens[id].page) {
		nav_go(opens[id].page, opens[id].arg);
		return;
	}
	switch (id) {
	case ROW_REMOTE:
		buttons_remote_open();
		break;
	case ROW_TIMEOUT:
		open_choice(tr("Screen timeout"), timeout_names, TIMEOUT_N, timeout_index(), timeout_chosen);
		break;
	case ROW_STANDBY:
		if (a && a->set_standby && s.sys.suspend_available) {
			a->set_standby(!lv_obj_has_state(s.sw[ROW_STANDBY], LV_STATE_CHECKED), s.sys.standby_after_s);
			refresh_power();
		}
		break;
	case ROW_STANDBY_AFTER:
		if (after_usable()) open_choice(tr("Sleep after"), after_names, AFTER_N, after_index(), after_chosen);
		break;
	case ROW_NP_ON_PLAY:
		ui_set_np_on_play(!ui_np_on_play());
		refresh_display();
		break;
	case ROW_BAR_PCT:
	case ROW_BAR_VOLUME: {
		const char *pref = id == ROW_BAR_PCT ? STATUSBAR_PREF_PCT : STATUSBAR_PREF_VOLUME;
		prefs_set(pref, statusbar_pref(pref) ? "0" : "1");
		statusbar_prefs_changed();
		refresh_display();
		break;
	}
	case ROW_RED:
	case ROW_GREEN:
	case ROW_BLUE:
		if (a && a->set_panel_rgb && s.sys.panel_cal && s.sys.panel_rgb_available) {
			s.channel = id - ROW_RED;
			sheet_set_value_reset(defaults[s.channel]);
			const sheet_value_opts_t opts = {.clear = true, .closed = save_rgb};
			sheet_open_value_ex(tr(channels[s.channel]), -PANEL_RGB_LIMIT, PANEL_RGB_LIMIT,
			                    s.sys.panel_rgb[s.channel], 0, &opts, rgb_text, preview_rgb);
		}
		break;
	case ROW_PANEL_CAL:
		if (a && a->set_panel_cal && s.sys.panel_cal_available) {
			a->set_panel_cal(!lv_obj_has_state(s.sw[ROW_PANEL_CAL], LV_STATE_CHECKED));
			refresh_colour();
		}
		break;
	case ROW_KEYS_DARK:
		if (a && a->set_keys_screen_off) {
			a->set_keys_screen_off(!lv_obj_has_state(s.sw[ROW_KEYS_DARK], LV_STATE_CHECKED));
			refresh_controls();
		}
		break;
	case ROW_BACK:
		open_skip(tr("Skip back"), false);
		break;
	case ROW_FORWARD:
		open_skip(tr("Skip forward"), true);
		break;
	case ROW_NEXT_FORWARD: /* player_key reads it */
		prefs_set("book.next_forward", lv_obj_has_state(s.sw[ROW_NEXT_FORWARD], LV_STATE_CHECKED) ? "0" : "1");
		refresh_controls();
		break;
	case ROW_PREV_RESTART: /* the player reads it at each Previous */
		prefs_set("player.prev_restart", lv_obj_has_state(s.sw[ROW_PREV_RESTART], LV_STATE_CHECKED) ? "0" : "1");
		refresh_controls();
		break;
	case ROW_REWIND:
		sheet_set_body(tr("The most audiobooks and podcasts go back when you play them again. A pause under an hour goes back less, and one under a minute not at all."));
		open_choice(tr("Rewind after a pause"), rewind_names, BOOKMARK_REWIND_COUNT, (int)bookmark_rewind_parse(prefs_get(BOOKMARK_REWIND_PREF, NULL)), rewind_chosen);
		break;
	case ROW_USB:
		open_choice(tr("USB on connect"), usb_names, 4, (int)s.sys.usb, usb_chosen);
		break;
	case ROW_CHARGE_LIMIT: {
		/* settle: each change is saved and may switch the charger, so not at every step of a drag */
		const sheet_value_opts_t opts = {.settle = true};
		sheet_open_value_ex(tr("Charge limit"), CHARGE_LIMIT_LO, CHARGE_LIMIT_OFF, charge_limit_place(s.sys.charge_limit),
		                    CHARGE_LIMIT_LO, &opts, charge_limit_text, on_charge_limit);
		break;
	}
	case ROW_LIGHTS:
		if (a && a->set_indicator_lights)
			open_choice_ex(true, tr("Indicator lights"), lights_names, 3, (int)s.sys.lights, lights_chosen);
		break;
	case ROW_MUSIC_DIR:
		settings_pick_library_folder(false);
		break;
	case ROW_BOOKS_DIR:
		settings_pick_library_folder(true);
		break;
	case ROW_RESCAN: /* a scan's start shows in the row; one that cannot start says so, as the panel's tile */
		if (a && a->rescan && !a->rescan()) ui_toast(ui_scanning() ? tr("Already scanning") : tr("Can't scan right now"));
		break;
	case ROW_ARTICLES: {
		if (ui_scanning() || !a || !a->set_strip_articles) break; /* the switch is disabled */
		bool on = !lv_obj_has_state(s.sw[ROW_ARTICLES], LV_STATE_CHECKED);
		if (a->set_strip_articles(on)) lv_obj_set_state(s.sw[ROW_ARTICLES], LV_STATE_CHECKED, on);
		break;
	}
	case ROW_CLEAR_HISTORY:
		history_open_clear();
		break;
	case ROW_OTA: {
		ui_update_t u;
		read_update(&u);
		if (u.phase == UI_UPDATE_NONE && a && a->update_check) a->update_check();
		else open_ota(&u);
		break;
	}
	case ROW_OTA_AUTO:
		if (a && a->update_set_auto) a->update_set_auto(!lv_obj_has_state(s.sw[ROW_OTA_AUTO], LV_STATE_CHECKED));
		break;
	case ROW_UPDATE: {
		if (!s.sys.update_ready) {
			ui_toast(tr("No r1.upt on the card"));
			break;
		}
		/* The file's name, size and date (local), then what happens. */
		char date[32] = "", body[200];
		time_t t = (time_t)s.sys.update_mtime;
		struct tm lt;
		if (localtime_r(&t, &lt)) strftime(date, sizeof date, "%Y-%m-%d %H:%M", &lt);
		snprintf(body, sizeof body, "%s · %s%s%s\n%s", s.sys.update_name, s.update_size, date[0] ? " · " : "", date,
			tr("The R1 restarts into recovery and installs it."));
		sheet_set_body(body);
		sheet_open_confirm(tr("Update"), tr("Update"), false, update_chosen, NULL);
		break;
	}
	case ROW_STOCK: {
		sheet_set_body(tr("The next start runs the stock player once."));
		sheet_open_confirm(tr("Restart into stock player"), tr("Restart"), false, stock_chosen, NULL);
		break;
	}
	case ROW_ABOUT: {
		char text[160];
		/* TR: two lines, each a label then two spaces then the value (%s) */
		snprintf(text, sizeof text, tr("Version  %s\nBuilt  %s"), s.version, s.built);
		sheet_open_text(tr("About koto"), text);
		break;
	}
	default:
		break;
	}
}

/* ---- builders --------------------------------------------------------------- */

static int32_t caret_width(void) {
	static int32_t w;
	if (!w) w = lv_text_get_width(ICON_CARET_RIGHT, (uint32_t)strlen(ICON_CARET_RIGHT), &icons_r24, 0);
	return w;
}

/* The row in the settings search; section as setfind_row_t's. */
static void findable(row_id_t id, const char *name, const char *section, lv_obj_t *row) {
	setfind_add(&(setfind_row_t){.page = s.made, .id = id, .name = name, .words = words[id], .section = section, .row = row,
								 .opens = opens[id].page, .opens_arg = opens[id].arg});
}

/* A top-level Settings row with a rounded icon chip at the left, name aligned with the hairline,
 * optional live value on the right, and a caret. */
static void make_icon_row(lv_obj_t *card, row_id_t id, const char *glyph, const char *name, bool has_value, bool last) {
	int32_t right = KIT_MARGIN + caret_width() + VALUE_GAP;
	lv_obj_t *r = kit_setting_row(card, name, last);
	lv_obj_add_event_cb(r, on_row, LV_EVENT_CLICKED, (void *)(intptr_t)id);
	findable(id, name, NULL, r);

	lv_obj_t *n = lv_obj_get_child(r, 0);
	lv_obj_set_x(n, ICON_TEXT_X);
	if (!last) { /* hairline aligned with the text, clear of the icon chip */
		lv_obj_t *line = lv_obj_get_child(r, 1);
		lv_obj_set_x(line, ICON_TEXT_X);
		lv_obj_set_width(line, CARD_W - ICON_TEXT_X);
	}

	lv_obj_t *chip = kit_icon_chip(r, glyph, false);
	lv_obj_set_size(chip, ICON_CHIP_SIZE, ICON_CHIP_SIZE);
	lv_obj_set_style_radius(chip, ICON_CHIP_R, 0);
	lv_obj_set_pos(chip, ICON_CHIP_X, (KIT_ROW_TEXT_H - ICON_CHIP_SIZE) / 2);

	int32_t name_w = CARD_W - ICON_TEXT_X - right, value_w = name_w;
	if (has_value) {
		int32_t nw = lv_text_get_width(name, (uint32_t)strlen(name), type_body, 0);
		if (nw > name_w - VALUE_GAP - VALUE_MIN_W) nw = name_w - VALUE_GAP - VALUE_MIN_W;
		value_w = name_w - nw - VALUE_GAP;
		name_w = nw;
	}
	lv_obj_set_width(n, name_w);
	if (has_value) {
		lv_obj_t *v = kit_label(r, type_secondary, ROLE_TEXT_DIM, value_w);
		lv_obj_set_style_text_align(v, LV_TEXT_ALIGN_RIGHT, 0);
		lv_obj_align(v, LV_ALIGN_RIGHT_MID, -right, 0);
		s.value[id] = v;
	}
	s.caret[id] = kit_icon(r, &icons_r24, ICON_CARET_RIGHT, ROLE_TEXT_FAINT);
	lv_obj_align(s.caret[id], LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
}

/* A row of a sub-page card group (kit_setting_row): the name on the left, then at the right the value
 * (secondary, text_dim) and a caret where the row opens a sheet or a page; stacked puts the value
 * under the name (a long one) and the caret at the right. Toggle rows have a switch in place of
 * both. last: no hairline. */
static void make_row(lv_obj_t *group, row_id_t id, const char *name, bool stacked, bool has_value, bool has_caret, bool last) {
	/* From the row's right edge to the room for text: past the caret (or the switch). */
	bool sw_row = is_switch(id);
	int32_t right = KIT_MARGIN + (sw_row ? SWITCH_W + VALUE_GAP : has_caret ? caret_width() + VALUE_GAP : 0);
	lv_obj_t *r = kit_setting_row(group, name, last); /* a row presses one step, to pressed */
	if (id == ROW_ADB) lv_obj_remove_flag(r, LV_OBJ_FLAG_CLICKABLE); /* its switch alone takes the tap */
	else lv_obj_add_event_cb(r, on_row, LV_EVENT_CLICKED, (void *)(intptr_t)id);
	findable(id, name, id == ROW_NP_ON_PLAY ? tr("Open Now Playing") : id == ROW_BAR_PCT || id == ROW_BAR_VOLUME ? tr("Status bar") : NULL, r);

	int32_t name_w = CARD_W - KIT_MARGIN - right, value_w = name_w;
	if (has_value && !stacked) { /* the name as wide as its text, the value the rest */
		int32_t nw = lv_text_get_width(name, (uint32_t)strlen(name), type_body, 0);
		if (nw > name_w - VALUE_GAP - VALUE_MIN_W) nw = name_w - VALUE_GAP - VALUE_MIN_W;
		value_w = name_w - nw - VALUE_GAP;
		name_w = nw;
	}
	lv_obj_t *n = lv_obj_get_child(r, 0);
	lv_obj_set_width(n, name_w);
	if (id == ROW_CLEAR_HISTORY) style_text(n, NULL, ROLE_REMOVE_TEXT);
	int32_t top = 0, nh = lv_font_get_line_height(type_body);
	if (stacked) { /* both lines, centred together */
		top = (KIT_ROW_TEXT_H - nh - lv_font_get_line_height(type_secondary)) / 2;
		lv_obj_set_pos(n, KIT_MARGIN, top);
	}
	if (sw_row) {
		lv_obj_t *sw = kit_switch(r);
		lv_obj_align(sw, LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
		if (id == ROW_ADB) {
			/* Its state is the app's answer (on_adb_switch), not the tap's; its reach the row's height, and the
			 * margins beside it. */
			lv_obj_remove_flag(sw, LV_OBJ_FLAG_CHECKABLE | LV_OBJ_FLAG_CLICK_FOCUSABLE | LV_OBJ_FLAG_SCROLL_ON_FOCUS);
			lv_obj_set_ext_click_area(sw, (KIT_ROW_TEXT_H - SWITCH_H) / 2);
			lv_obj_add_event_cb(sw, on_adb_switch, LV_EVENT_CLICKED, NULL);
			const ui_actions_t *a = ui_actions();
			if (!a || !a->set_adb) lv_obj_add_state(sw, LV_STATE_DISABLED); /* until the app can switch it */
		} else {
			lv_obj_remove_flag(sw, LV_OBJ_FLAG_CLICKABLE); /* the row takes the tap */
		}
		s.sw[id] = sw;
		if (stacked) { /* a long name: its second line under it */
			lv_obj_t *v = kit_label(r, type_secondary, ROLE_TEXT_DIM, name_w);
			lv_label_set_text(v, id == ROW_KEYS_DARK ? KEYS_SUB() : id == ROW_PREV_RESTART ? PREV_SUB() : id == ROW_NEXT_FORWARD ? NEXT_SUB() : ARTICLES_SUB());
			lv_obj_set_pos(v, KIT_MARGIN, top + nh);
		}
	} else {
		if (has_value) {
			lv_obj_t *v = kit_label(r, type_secondary, ROLE_TEXT_DIM, stacked ? name_w : value_w);
			if (stacked) {
				lv_obj_set_pos(v, KIT_MARGIN, top + nh);
			} else {
				lv_obj_set_style_text_align(v, LV_TEXT_ALIGN_RIGHT, 0);
				lv_obj_align(v, LV_ALIGN_RIGHT_MID, -right, 0);
			}
			s.value[id] = v;
		}
		if (has_caret) {
			s.caret[id] = kit_icon(r, &icons_r24, ICON_CARET_RIGHT, ROLE_TEXT_FAINT);
			lv_obj_align(s.caret[id], LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
		}
	}
}

static lv_obj_t *spacer(lv_obj_t *col, int32_t h) {
	lv_obj_t *g = lv_obj_create(col);
	lv_obj_remove_style_all(g);
	lv_obj_set_size(g, 480, h);
	lv_obj_remove_flag(g, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	return g;
}

/* A section label: capitals, caption size, at the bottom of a band of GROUP_H; then the card group
 * its rows go in. */
static lv_obj_t *group(lv_obj_t *col, const char *name) {
	lv_obj_t *g = spacer(col, GROUP_H);
	kit_section_label(g, name, LABEL_X, GROUP_H - lv_font_get_line_height(type_caption) - LABEL_GAP);
	return kit_card_group(col);
}

/* The Storage card on System: free space headline, total & track count on the same baseline, and a usage bar. */
static void make_storage_card(lv_obj_t *card) {
	lv_obj_t *wrap = lv_obj_create(card);
	lv_obj_remove_style_all(wrap);
	lv_obj_set_size(wrap, CARD_W, STORE_H);
	lv_obj_remove_flag(wrap, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	s.store_wrap = wrap;

	s.store_free = kit_label(wrap, type_title, ROLE_TEXT, STORE_INNER_W);
	lv_obj_set_pos(s.store_free, KIT_MARGIN, STORE_TEXT_Y);

	s.store_of = kit_label(wrap, type_secondary, ROLE_TEXT_DIM, STORE_INNER_W);
	lv_obj_set_style_text_align(s.store_of, LV_TEXT_ALIGN_RIGHT, 0);
	lv_obj_set_pos(s.store_of, KIT_MARGIN, STORE_OF_Y);

	s.store_track = lv_obj_create(wrap);
	lv_obj_remove_style_all(s.store_track);
	lv_obj_set_pos(s.store_track, KIT_MARGIN, STORE_BAR_Y);
	lv_obj_set_size(s.store_track, STORE_INNER_W, STORE_BAR_H);
	lv_obj_set_style_radius(s.store_track, STORE_BAR_H / 2, 0);
	style_bg(s.store_track, ROLE_PRESSED);
	lv_obj_remove_flag(s.store_track, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

	s.store_fill = lv_obj_create(s.store_track);
	lv_obj_remove_style_all(s.store_fill);
	lv_obj_set_pos(s.store_fill, 0, 0);
	lv_obj_set_size(s.store_fill, STORE_BAR_H, STORE_BAR_H);
	lv_obj_set_style_radius(s.store_fill, STORE_BAR_H / 2, 0);
	style_bg(s.store_fill, ROLE_CTL_FILL);
	lv_obj_remove_flag(s.store_fill, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
}

/* The space between a group's card and the next band. */
static void gap(lv_obj_t *col) {
	spacer(col, GROUP_GAP);
}

void settings_screen(bool on) {
	s.screen_off = !on;
	if (!on) {
		picker_np_open_stop(&s.np_picker);
	} else if (s.scr[PG_DISPLAY].root && nav_current_id() == SCR_SET_DISPLAY &&
	           !lv_obj_has_flag(s.scr[PG_DISPLAY].root, LV_OBJ_FLAG_HIDDEN)) {
		picker_np_open_start(&s.np_picker);
	}
}

/* Builds a grouped Settings screen with a large title and tracked scrolling column. Its rows are made next. */
static lv_obj_t *make_page(page_id_t pg, screen_id_t id, const char *title, void (*show_fn)(intptr_t, int32_t), int32_t (*scroll_fn)(void)) {
	lv_obj_t *root = nav_make_root();
	s.scr[pg] = (nav_screen_t){.root = root, .show = show_fn, .scroll_y = scroll_fn, .grouped = true};
	style_bg(root, ROLE_BG_GROUPED);
	lv_obj_t *header = nav_header(root, title, true);
	s.made = id;
	setfind_page(&(setfind_page_t){.page = id, .title = title, .there = pg == PG_POWER ? power_there : pg == PG_COLOUR ? colour_there : NULL,
								   .read = read_sys});

	lv_obj_t *col = lv_obj_create(root);
	lv_obj_remove_style_all(col);
	lv_obj_set_pos(col, 0, KIT_TOPBAR_H);
	lv_obj_set_size(col, 480, ROOT_H - KIT_TOPBAR_H);
	kit_bottom_inset(col); /* the last row scrolls clear of the mini player */
	lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(col, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START); /* the 448 wide cards sit at x 16 */
	lv_obj_add_flag(col, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_scroll_dir(col, LV_DIR_VER);
	nav_header_set_large_title(header, true);
	nav_header_track(header, col); /* the bar's hairline shows while the rows are scrolled */
	kit_large_title(spacer(col, KIT_LARGE_TITLE_H), title, 0);
	s.col[pg] = col;
	return col;
}

static void restore_scroll(page_id_t pg, int32_t scroll_y) {
	lv_obj_update_layout(s.col[pg]);
	lv_obj_scroll_to_y(s.col[pg], scroll_y, LV_ANIM_OFF);
}

/* ---- per-page show / scroll callbacks --------------------------------------- */

static void show_main(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	refresh_main();
	restore_scroll(PG_MAIN, scroll_y);
}
static int32_t scroll_main(void) { return lv_obj_get_scroll_y(s.col[PG_MAIN]); }

static void show_display(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	refresh_display();
	restore_scroll(PG_DISPLAY, scroll_y);
	if (!s.screen_off) picker_np_open_start(&s.np_picker);
}
static void hide_display(void) {
	picker_np_open_stop(&s.np_picker);
}
static int32_t scroll_display(void) { return lv_obj_get_scroll_y(s.col[PG_DISPLAY]); }

static void show_colour(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	refresh_colour();
	restore_scroll(PG_COLOUR, scroll_y);
}
static int32_t scroll_colour(void) { return lv_obj_get_scroll_y(s.col[PG_COLOUR]); }

static void show_controls(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	refresh_controls();
	restore_scroll(PG_CONTROLS, scroll_y);
}
static int32_t scroll_controls(void) { return lv_obj_get_scroll_y(s.col[PG_CONTROLS]); }

static void show_power(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	refresh_power();
	restore_scroll(PG_POWER, scroll_y);
}
static int32_t scroll_power(void) { return lv_obj_get_scroll_y(s.col[PG_POWER]); }

static void show_library(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	refresh_library();
	restore_scroll(PG_LIBRARY, scroll_y);
}
static int32_t scroll_library(void) { return lv_obj_get_scroll_y(s.col[PG_LIBRARY]); }

static void show_system(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	refresh_system();
	restore_scroll(PG_SYSTEM, scroll_y);
}
static int32_t scroll_system(void) { return lv_obj_get_scroll_y(s.col[PG_SYSTEM]); }

/* ---- creation --------------------------------------------------------------- */

static void on_search(lv_event_t *e) {
	(void)e;
	setsearch_open();
}

/* Something on the page being made that is a setting but not a row of make_row's: o shows it. */
static void findable_card(const char *name, const char *more, lv_obj_t *o) {
	setfind_add(&(setfind_row_t){.page = s.made, .id = ROW_COUNT, .name = name, .words = more, .row = o});
}

void settings_create(void) {
	/* Top-level Settings hub */
	lv_obj_t *col = make_page(PG_MAIN, SCR_SETTINGS, tr("Settings"), show_main, scroll_main);
	lv_obj_t *header = lv_obj_get_child(s.scr[PG_MAIN].root, 0);
	nav_header_set_right(header, KIT_BAR_TARGET);
	kit_icon_button(header, ICON_MAGNIFYING_GLASS, 480 - KIT_BAR_TARGET, 0, on_search, NULL);
	spacer(col, TOP_GAP);
	lv_obj_t *g = kit_card_group(col);
	make_icon_row(g, ROW_WIFI, ICON_WIFI_HIGH, tr("Wi-Fi"), true, false);
	make_icon_row(g, ROW_BLUETOOTH, ICON_BLUETOOTH, tr("Bluetooth"), true, false);
	make_icon_row(g, ROW_LASTFM, ICON_BROADCAST, "Last.fm", true, true);
	gap(col);
	g = kit_card_group(col);
	make_icon_row(g, ROW_SOUND, ICON_SPEAKER_HIGH, tr("Sound"), false, false);
	make_icon_row(g, ROW_CAT_DISPLAY, ICON_CIRCLE_HALF, tr("Display"), true, false);
	make_icon_row(g, ROW_CAT_CONTROLS, ICON_HAND_TAP, tr("Controls"), false, false);
	make_icon_row(g, ROW_CAT_LIBRARY, ICON_MUSIC_NOTES, tr("Library"), true, true);
	gap(col);
	g = kit_card_group(col);
	make_icon_row(g, ROW_CAT_POWER, ICON_BATTERY_HIGH, tr("Power"), false, false);
	make_icon_row(g, ROW_CAT_SYSTEM, ICON_GEAR_SIX, tr("System"), true, true);
	nav_register(SCR_SETTINGS, &s.scr[PG_MAIN]);

	/* Display */
	col = make_page(PG_DISPLAY, SCR_SET_DISPLAY, tr("Display"), show_display, scroll_display);
	s.scr[PG_DISPLAY].hide = hide_display;
	g = group(col, tr("Appearance"));
	picker_appearance_create(&s.app_picker, g, true);
	findable_card(tr("Appearance"), SET_WORDS("dark, light, theme, black, white"), lv_obj_get_child(g, 0));
	make_row(g, ROW_ACCENT, tr("Accent"), false, true, true, false);
	make_row(g, ROW_NIGHT, tr("Night mode"), false, true, true, false);
	make_row(g, ROW_COLOUR, tr("Screen calibration"), false, true, true, true);
	gap(col);
	g = group(col, tr("Open Now Playing"));
	picker_np_open_create(&s.np_picker, g, true, NULL, NULL);
	findable_card(tr("Open Now Playing"), SET_WORDS("mini player, swipe, gesture"), lv_obj_get_child(g, 0));
	make_row(g, ROW_NP_ON_PLAY, tr("Open automatically"), false, false, false, true);
	gap(col);
	g = group(col, tr("Screens"));
	make_row(g, ROW_NP, tr("Now Playing"), false, true, true, false);
	make_row(g, ROW_PAGES, tr("Album pages"), false, true, true, false);
	make_row(g, ROW_PLAYLISTS, tr("Playlists"), false, true, true, true);
	gap(col);
	/* TR: the bar at the top of the screen, with the time and the battery */
	g = group(col, tr("Status bar"));
	make_row(g, ROW_BAR_PCT, tr("Battery percentage"), false, false, false, false);
	make_row(g, ROW_BAR_VOLUME, tr("Volume"), false, false, false, true);
	nav_register(SCR_SET_DISPLAY, &s.scr[PG_DISPLAY]);

	col = make_page(PG_COLOUR, SCR_COLOUR, tr("Screen calibration"), show_colour, scroll_colour);
	spacer(col, TOP_GAP);
	make_row(kit_card_group(col), ROW_PANEL_CAL, tr("Colour calibration"), false, false, false, true);
	gap(col);
	/* Neutral reference stays visible above the unshaded value sheet. */
	lv_obj_t *strip = spacer(col, 56);
	lv_obj_set_width(strip, CARD_W);
	for (int i = 0; i < 8; i++) {
		lv_obj_t *patch = spacer(strip, 56);
		lv_obj_set_width(patch, CARD_W / 8);
		lv_obj_set_x(patch, i * (CARD_W / 8));
		lv_obj_set_style_bg_color(patch, lv_color_hex(0x010101 * (255 * i / 7)), 0);
		lv_obj_set_style_bg_opa(patch, LV_OPA_COVER, 0);
	}
	g = group(col, tr("Colour balance"));
	for (int i = 0; i < 3; i++)
		make_row(g, ROW_RED + i, tr(channels[i]), false, true, true, i == 2);
	nav_register(SCR_COLOUR, &s.scr[PG_COLOUR]);

	/* Controls */
	col = make_page(PG_CONTROLS, SCR_SET_CONTROLS, tr("Controls"), show_controls, scroll_controls);
	g = group(col, tr("Interface"));
	make_row(g, ROW_LOCK, tr("Lock screen"), false, true, true, false);
	make_row(g, ROW_TILES, tr("Control Panel"), true, true, true, false);
	make_row(g, ROW_LISTS, tr("Lists and gestures"), false, false, true, true);
	gap(col);
	g = group(col, tr("Buttons"));
	make_row(g, ROW_KEYS_DARK, tr("Side keys"), true, false, false, false);
	make_row(g, ROW_BUTTONS, tr("Button actions"), false, true, true, false);
	make_row(g, ROW_REMOTE, tr("Headphone remote"), false, true, true, false);
	/* TR: a switch: Previous goes to the start of the song playing; off, it always goes to the song before */
	make_row(g, ROW_PREV_RESTART, tr("Previous restarts song"), true, false, false, true);
	gap(col);
	g = group(col, tr("Audiobooks & podcasts"));
	/* TR: a setting: how far the back button of a book or a podcast skips, "15 s" */
	make_row(g, ROW_BACK, tr("Skip back"), false, true, true, false);
	/* TR: a setting: how far the forward button of a book or a podcast skips, "30 s" */
	make_row(g, ROW_FORWARD, tr("Skip forward"), false, true, true, false);
	/* TR: a switch: the Next button skips ahead (as far as "Skip forward" says) in a book or a podcast, not to the next chapter or episode */
	make_row(g, ROW_NEXT_FORWARD, tr("Next skips forward"), true, false, false, false);
	/* TR: a setting: how far a book or a podcast goes back when it plays again after a pause */
	make_row(g, ROW_REWIND, tr("Rewind after a pause"), false, true, true, true);
	nav_register(SCR_SET_CONTROLS, &s.scr[PG_CONTROLS]);

	/* Power */
	col = make_page(PG_POWER, SCR_SET_POWER, tr("Power"), show_power, scroll_power);
	g = group(col, tr("Sleep"));
	make_row(g, ROW_TIMEOUT, tr("Screen timeout"), false, true, true, false);
	make_row(g, ROW_STANDBY, tr("Sleep when idle"), false, false, false, false);
	make_row(g, ROW_STANDBY_AFTER, tr("Sleep after"), false, true, true, true);
	gap(col);
	g = group(col, tr("Battery & lights"));
	make_row(g, ROW_CHARGE_LIMIT, tr("Charge limit"), false, true, true, false);
	make_row(g, ROW_LIGHTS, tr("Indicator lights"), false, true, true, true);
	nav_register(SCR_SET_POWER, &s.scr[PG_POWER]);

	/* Library */
	col = make_page(PG_LIBRARY, SCR_SET_LIBRARY, tr("Library"), show_library, scroll_library);
	g = group(col, tr("Folders"));
	make_row(g, ROW_MUSIC_DIR, tr("Music folder"), true, true, true, false);
	make_row(g, ROW_BOOKS_DIR, tr("Audiobooks folder"), true, true, true, true);
	gap(col);
	g = group(col, tr("Indexing"));
	make_row(g, ROW_RESCAN, tr("Rescan library"), false, true, false, false);
	/* Stacked when the whole name does not fit beside the switch (the same room make_row leaves a name). */
	bool long_name = lv_text_get_width(ARTICLES_FULL(), (uint32_t)strlen(ARTICLES_FULL()), type_body, 0) > CARD_W - KIT_MARGIN - (KIT_MARGIN + SWITCH_W + VALUE_GAP);
	make_row(g, ROW_ARTICLES, long_name ? ARTICLES_NAME() : ARTICLES_FULL(), long_name, false, false, true);
	gap(col);
	g = group(col, tr("History"));
	make_row(g, ROW_LISTENING, tr("Listening stats"), false, false, true, false);
	make_row(g, ROW_CLEAR_HISTORY, tr("Clear history"), false, false, false, true);
	nav_register(SCR_SET_LIBRARY, &s.scr[PG_LIBRARY]);

	/* System */
	col = make_page(PG_SYSTEM, SCR_SET_SYSTEM, tr("System"), show_system, scroll_system);
	g = group(col, tr("Device"));
	make_row(g, ROW_DATETIME, tr("Date & time"), false, false, true, false);
	make_row(g, ROW_USB, tr("USB on connect"), false, true, true, false);
	make_row(g, ROW_ADB, "ADB", false, false, false, true);
	gap(col);
	g = group(col, tr("Storage"));
	make_storage_card(g);
	findable_card(tr("Storage"), SET_WORDS("free space, sd card, memory, capacity"), s.store_wrap);
	gap(col);
	g = group(col, tr("Software"));
	make_row(g, ROW_OTA, tr("Updates"), false, true, true, false);
	make_row(g, ROW_OTA_AUTO, tr("Check automatically"), false, false, false, false);
	make_row(g, ROW_UPDATE, tr("Update from SD card"), false, false, true, false);
	make_row(g, ROW_STOCK, tr("Restart into stock player"), false, false, true, false);
	make_row(g, ROW_ABOUT, tr("About"), false, false, true, true);
	nav_register(SCR_SET_SYSTEM, &s.scr[PG_SYSTEM]);

	on_style_changed();
	style_listen(on_style_changed);
	tiles_shown();
}
