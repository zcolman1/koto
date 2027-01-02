/* The Control Panel (spec 2026-11-07): a drop-down over the pages, the mini player and Now Playing, sliding down
 * from the top with the status bar on it, the screen under it dimmed by a scrim, or the full screen (cpanel.full;
 * spec 2026-11-07-cpanel-fullscreen). It holds the brightness slider (a line or a bar), in full screen the volume
 * slider, rows of round toggles (the pref cpanel.tiles_order, cptiles.h), in full screen the widgets, the date, the
 * USB, Settings and Power glyphs and a grabber. Opening it does
 * not touch history. While it shows it owns the touch (cpanel_touch), so nothing moves under it. */
#ifndef R1_UI_CPANEL_H
#define R1_UI_CPANEL_H

#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"
#include "src/ui/ui.h"

/* In ui_create after nowplaying_create and before sheet_create: over Now Playing, under the
 * sheets and toasts. */
void cpanel_create(lv_obj_t *parent);
/* Slides it open (reading the brightness into its slider), or closed, from where it is. */
void cpanel_open(void);
void cpanel_close(void);
/* Closes it at once, with no slide. */
void cpanel_close_now(void);
/* While blocked, the pull-down gesture and cpanel_open are ignored and any open panel closes
 * immediately (first-run Setup and library loading screen). */
void cpanel_set_blocked(bool on);
/* True from the moment it shows until it is fully closed. */
bool cpanel_is_open(void);
lv_obj_t *cpanel_root(void);
/* The row under the last one it hides whole (its rounded bottom corners start there), or -1 while it is closed: nav
 * cuts redraws there, so that nothing under it is drawn above. */
int32_t cpanel_opaque_bottom(void);
/* ui_bt_changed: the Bluetooth tile's circle and state. */
void cpanel_bt_changed(void);
/* ui_wifi_changed: the Wi-Fi tile's circle and state ("Off", "On", the network connected to). */
void cpanel_wifi_changed(void);
/* ui_sleep_changed: the Sleep tile's circle and state ("Off", "<n> min", "End of chapter", "End of queue"). */
void cpanel_sleep_changed(void);
/* ui_night_changed: the Night mode tile's lit state and text ("On", "Off", "Until 07:00", "From 21:00"). */
void cpanel_night_changed(void);
/* ui_usb_changed: the USB button's light, and its sheet if open, shown again (Connect comes and goes with the cable). */
void cpanel_usb_changed(void);
/* cpanel.rows: 1-3 rows of four toggles (cptiles.h's cpt_rows_parse; before cpanel_create, read from the prefs).
 * Setting it builds the tiles and the panel's height again at once. */
int cpanel_rows(void);
void cpanel_set_rows(int rows);
/* cpanel.tiles_order, cpanel.full, cpanel.slider, cpanel.volume or cpanel.widgets changed (the Control Panel pages):
 * read again, and the sliders, tiles and widgets are built again at once. */
void cpanel_tiles_changed(void);
/* How many of wanted widgets the panel has room for as it is laid out now: the first of them, in their order. */
int cpanel_widgets_fit(int wanted);
/* A tile's name and glyph by cpt_id_t (the tiles page's rows); "" for an unknown id. */
const char *cpanel_tile_name(int id);
const char *cpanel_tile_glyph(int id);
/* ui_now_playing: the Shuffle and Repeat tiles' state. */
void cpanel_now_playing(const ui_np_t *np);
/* Something a tile shows changed (a DAC, LocalSend, a scan): the tiles read their state again while the panel shows. */
void cpanel_changed(void);
/* ui.c's thumbs ready and Spotify covers: a cover's thumb the backdrop or the now playing widget waited for may be in. */
void cpanel_art_ready(void);
/* Full screen (cpanel.full): the screen's height, with the volume slider and the widgets (cptiles.h's cpw_*). */
bool cpanel_full(void);
/* The volume slider: ui_status_volume's step, and ui_status_volume_host's One volume (it rests at the centre and
 * sends volume_nudge steps). */
void cpanel_volume(int step);
void cpanel_volume_host(bool on);
/* The battery widget: ui_status_battery's level (-1 unknown) and charging. */
void cpanel_battery(int pct, bool charging);
/* ui_queue_changed: the up next widget. */
void cpanel_queue_changed(void);
/* A drag puts the panel's top at y (-height ... 0) and shows it. */
void cpanel_place(int32_t y);
/* A released drag: slides open or closed from where it is. */
void cpanel_settle(bool open);
/* One pointer reading, before nav and Now Playing see it. True means they must ignore it: every
 * reading while it shows, and each of a touch that began in the status bar's band. A drag down
 * from the band opens it, a swipe up on it closes it; both follow the finger and settle past a
 * third of its height. A tap on the scrim below it closes it. */
bool cpanel_touch(bool pressed, int32_t x, int32_t y, uint32_t now);

#endif
