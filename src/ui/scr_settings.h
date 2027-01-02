#ifndef R1_UI_SCR_SETTINGS_H
#define R1_UI_SCR_SETTINGS_H

#include <stdbool.h>

/* Builds and registers Settings (SCR_SETTINGS) and its category sub-pages
 * (Display, Controls, Power, Library, System). Top-level Settings shows
 * Connections (Wi-Fi, Bluetooth, Last.fm) and the six category entries with
 * icon chips and live status values; each category opens a focused grouped page.
 * Values are read again at every show, and each page keeps its scroll place. */
void settings_create(void);
/* ui_bt_changed: the Bluetooth row's value ("Off", "On", the device's name). */
void settings_bt_changed(void);
void settings_lastfm_changed(void);
/* ui_update_changed: the Updates row, the System row's value, and the sheet of an update just found or
 * downloaded, if System is the page on show. */
void settings_update_changed(void);
/* Night mode changed: Display's Night mode row reads night_get again. */
void settings_night_changed(void);
/* The Control Panel changed the screen timeout, Sleep when idle or the charge limit: the Power page, which may be under it, follows. */
void settings_power_changed(void);
/* ui_wifi_changed: the Wi-Fi row's value ("Off", "On", the network connected to). */
void settings_wifi_changed(void);
/* A scan started or ended (ui_scanning): top-level Library, Rescan library and the articles switch. */
void settings_scan_changed(void);
/* The picker of the music or the audiobooks folder, as the Library page's rows open it; a choice scans the card again. */
void settings_pick_library_folder(bool books);
/* Screen off / on (ui_screen): pauses Display's animated previews while the panel is dark. */
void settings_screen(bool on);

#endif
