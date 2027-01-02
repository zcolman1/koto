/* The 50 px status bar over the nav pages: at the left the time, then the Wi-Fi and Bluetooth glyphs (while on;
 * grey until connected), the ambient glyph (while ambient plays) and the sleep timer's (while set, with a minutes
 * timer's minutes); at the right the volume step and the battery
 * percentage, each number before its icon, and the battery shell (its fill white, green charging, red low). One object on the active screen, under the mini player
 * and Now Playing (which cover it), never moved by nav's swipes. The UI never reads the device: values arrive
 * through ui_status_*. */
#ifndef R1_UI_STATUSBAR_H
#define R1_UI_STATUSBAR_H

#include <stdbool.h>

#include "lvgl.h"
#include "src/ui/style.h"

/* In ui_create after the nav screens and before minibar_create. */
void statusbar_create(lv_obj_t *parent);
void statusbar_set_volume(int step);
int statusbar_volume(void); /* the step shown, -1 for none (the host checks read it) */
/* What of the right end shows, each on unless "0" (Settings > Display > Status bar): the percentage beside the battery,
 * and the speaker with the volume. */
#define STATUSBAR_PREF_PCT "status.battery_pct"
#define STATUSBAR_PREF_VOLUME "status.volume"
bool statusbar_pref(const char *key);
void statusbar_prefs_changed(void);
/* The USB DAC's One volume: the host holds the level, so the speaker shows with no number. */
void statusbar_set_volume_host(bool on);
bool statusbar_volume_host(void);
/* The Bluetooth glyph, after the Wi-Fi glyph: 0 hidden (off), 1 text_faint (on, nothing connected), 2 text (a
 * device connected for audio). statusbar_bt: the state last set (the host checks read it). */
void statusbar_set_bt(int state);
int statusbar_bt(void);
/* The ambient glyph (cloud-rain), in the text colour, while ambient plays: after the Bluetooth glyph. */
void statusbar_set_ambient(bool on);
/* The Wi-Fi glyph, first after the time: 0 hidden (off), 1 text_faint (on, not connected), 2 text (connected).
 * statusbar_wifi: the state last set (the host checks read it). */
void statusbar_set_wifi(int state);
int statusbar_wifi(void);
/* The sleep timer's glyph, last on the left, in the text colour: minutes -2 hidden (off), -1 the glyph alone (end of
 * chapter, end of queue), else the glyph and the minutes left after it. statusbar_sleep: the value last set. */
void statusbar_set_sleep(int minutes);
int statusbar_sleep(void);
/* pct -1 hides the percentage and the shell. The fill: green charging; red low (<= 10, not charging). */
void statusbar_set_battery(int pct, bool charging);
/* NULL or "": no time. */
void statusbar_set_time(const char *text);
lv_obj_t *statusbar_root(void);
/* The bar's background role: ROLE_BG at first, ROLE_BG_GROUPED over a grouped page (nav sets it
 * each time a page is shown). It also drops statusbar_set_page_image's image: every page change clears it, and a
 * page with a backdrop sets it again in its show, which runs after. */
void statusbar_set_page_bg(role_t r);
/* The album and artist pages' backdrop: the bar shows dsc (480 x KIT_STATUS_H RGB565, kept by the caller) as its
 * background instead of its colour, its text in the theme's text roles as ever; NULL back to the colour. Call it again
 * with the same dsc after its pixels or data pointer changed (the header reach's scroll): it is drawn anew. Over the
 * Control Panel the image waits, hidden, for the panel to close. */
void statusbar_set_page_image(const lv_image_dsc_t *dsc);
/* The bar's text over a page's picture, light or dark whatever the appearance: the left end's (the time and what
 * follows it) and the right's (the volume and the battery), which a cover may have different things under. INK_PAGE the
 * theme's, as every page change leaves both (statusbar_set_page_bg). */
void statusbar_set_ink(style_ink_t left, style_ink_t right);
style_ink_t statusbar_ink(void);
style_ink_t statusbar_ink_right(void);
/* The dsc statusbar_set_page_image shows now, or NULL. */
const lv_image_dsc_t *statusbar_page_image(void);
/* statusbar_set_page_bg's role. */
role_t statusbar_page_bg(void);
/* A page's background for the bar: its role colour, or its backdrop's slice (480 x KIT_STATUS_H, kept by the caller),
 * drawn with the page at x. */
typedef struct {
	role_t role;
	const lv_image_dsc_t *img;
	int32_t x;
	style_ink_t ink, ink_right; /* statusbar_set_ink's for the page */
	bool fullscreen; /* the page owns y 0..KIT_STATUS_H-1: this side of a split bar stays transparent */
} statusbar_page_t;
/* While two pages show side by side (a slide, a swipe): the bar's background is left's over x 0 .. seam - 1 and
 * right's from seam, each moving with its page; the text stays, each part in the ink of the page it is over. Call again each step; statusbar_unsplit when it is
 * over, before either page lets go of its slice. Nothing over the panel. */
void statusbar_split(int32_t seam, const statusbar_page_t *left, const statusbar_page_t *right);
void statusbar_unsplit(void);
/* Clear: hides the bar's background (colour and page slice) while keeping its text in place, so a full-height
 * page transition card can sweep seamlessly behind the status bar's icons. */
void statusbar_set_clear(bool clear);
/* On: the bar moves in front of the Control Panel, transparent, its text in the dark set (dark) or the theme set
 * (the panel's look is light). Off: back to its place among the screen's children and to its page background. */
void statusbar_over_panel(bool on, bool dark);
/* Suppressed: hides every icon and label in the bar while keeping its page-matched background fill
 * (used during first-run Setup and the post-setup library loading screen). */
void statusbar_set_suppressed(bool on);
/* Hidden: hides the bar container itself so a fullscreen page owns y 0..799 with no top gap. */
void statusbar_set_hidden(bool on);
bool statusbar_is_hidden(void);

#endif
