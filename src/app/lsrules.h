/* The LocalSend rules that need no I/O: the folder pref and its path, the accept sheet's text, the space check, and
 * the Wi-Fi and helper decisions. Pure; unit-tested. */
#ifndef R1_APP_LSRULES_H
#define R1_APP_LSRULES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "src/ui/ui.h"

/* The absolute folder for rel under root (root itself for ""); false when rel escapes root (a ".." part). */
bool ls_folder_abs(const char *root, const char *rel, char *out, size_t cap);
/* The folder abs relative to root: "" for the root itself; false when abs is outside root. */
bool ls_folder_rel(const char *root, const char *abs, char *out, size_t cap);
/* The label of a relative folder: "SD card" for the root, else its parts joined by " › " ("Music › New"). */
void ls_folder_label(const char *rel, char *out, size_t cap);
/* "820 KB", "340 MB", "1.2 GB". */
void ls_size_text(uint64_t bytes, char *out, size_t cap);
/* The files fit the card: bytes plus the 16 MB reserve are at most free_bytes. */
bool ls_fits(uint64_t bytes, uint64_t free_bytes);
/* The sheet's body: the first four names (grouped by folder), "and <k> more", "<n> files · <size>", and the space
 * line when it does not fit. Returns the length written. */
size_t ls_offer_body(const char *const *names, size_t n, int count, uint64_t bytes, uint64_t free_bytes,
	char *out, size_t cap);
/* The finished page's headline: "Received 12 files", "3 of 12 received", "Cancelled", "Card full",
 * "<Alias> cancelled"; files skipped because they existed add ", 9 skipped", and when every file was skipped it is
 * "Skipped 12 files (already there)". */
void ls_result_text(int received, int failed, int skipped, const char *reason, const char *alias, char *out,
	size_t cap);
/* The "If a file exists" choice from its pref and wire value ("keep", "replace", "skip"; anything else, NULL too, is
 * skip, the default), and back. */
ui_ls_existing_t ls_existing_parse(const char *value);
const char *ls_existing_name(ui_ls_existing_t e);
/* Whether Wi-Fi goes back off when the page is left: only if LocalSend turned it on (ours), it is still on, the
 * person did not leave for the Wi-Fi page, and neither Spotify nor a station (radio_running) uses it. */
bool ls_wifi_back_off(bool ours, bool wifi_on, bool left_to_wifi, bool spotify_running, bool radio);
/* Whether Wi-Fi is still LocalSend's after receiving stopped and ls_wifi_back_off said no: only when the page still
 * shows (the screen went off under it) and Spotify or a station alone kept Wi-Fi on, so leaving the page later can
 * still turn it off. A page left decides once. */
bool ls_wifi_still_ours(bool ours, bool wifi_on, bool left_to_wifi, bool spotify_running, bool radio, bool page_shown);
/* Whether the helper should run: the page shows with the screen on, or an offer is open with the screen on, or a
 * transfer runs (it keeps the helper with the screen off; an unanswered offer does not), and Wi-Fi is connected, and
 * there is a card. */
bool ls_helper_wanted(bool page_shown, bool screen_on, bool offer, bool receiving, bool wifi_connected, bool card);

#endif
