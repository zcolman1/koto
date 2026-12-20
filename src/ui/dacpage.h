#ifndef R1_UI_DACPAGE_H
#define R1_UI_DACPAGE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "lvgl.h"
#include "src/ui/kit.h"
#include "src/ui/nav.h"
#include "src/ui/style.h"

/* What the DAC pages share (scr_dac_usb.c, scr_dac_bt.c, steps 5d and 5e): the grouped page that does not
 * scroll, its column and the pinned error line and Try again; the ring round the mode's glyph with its
 * badge; and the slider. */

#define DACPAGE_CARD_W 448  /* kit_card_group's width */
#define DACPAGE_TEXT_W (DACPAGE_CARD_W - 2 * KIT_MARGIN)
#define DACSLIDER_TRACK_H 8

/* The grouped page's root (scr->root, scr->grouped), its top bar (title kept for the back label only:
 * the page has its heading; Sound at its right end opens the Sound page) and the column the content
 * goes in, fixed: it does not scroll, and ends above the error line and Try again, or (to_bottom) at the bottom edge, for a page whose running
 * content takes their room (they show only after a failed start). Returns the column. */
lv_obj_t *dacpage_make(nav_screen_t *scr, const char *title, bool to_bottom);
/* Pinned under the column in root: a failed start's error line (red, empty) and Try again (cb). */
void dacpage_pinned(lv_obj_t *root, lv_obj_t **error, lv_obj_t **retry, lv_event_cb_t cb);
/* A plain box, w x h: no style, no scrolling, not clickable. */
lv_obj_t *dacpage_plain(lv_obj_t *parent, int32_t w, int32_t h);
/* A line of text: wraps in DACPAGE_TEXT_W, centred; empty. */
lv_obj_t *dacpage_line(lv_obj_t *parent, const lv_font_t *font, role_t role);
/* Setting a label lays the page out, so it is set only when the text is new. */
void dacpage_set_text(lv_obj_t *l, const char *text);
void dacpage_number(lv_obj_t *l, int v);
/* A rate in kHz: "48 kHz", "44.1 kHz", "352.8 kHz". */
void dacpage_khz(char *out, size_t cap, uint32_t rate);

/* The ring: a circle in the state's colour round a disc in the accent's tint, with the mode's glyph;
 * the badge (the rate, or a refused stream's reason) sits on its bottom edge, in room the ring keeps
 * under it, so nothing below moves when it shows. */
typedef struct {
	lv_obj_t *ring, *pill, *pill_text;
} dacring_t;
void dacring_make(dacring_t *r, lv_obj_t *col, const char *glyph); /* the ring, its glow and the badge */
/* connected: the accent ring with a soft static glow (no animation), else the separator's grey. badge
 * NULL: hidden; badge_error: in red. */
void dacring_set(dacring_t *r, bool connected, const char *badge, bool badge_error);

/* A slider: the track, its fill and the knob, in a row that takes the press. The level (0-100) goes
 * where the finger is, but only once the finger has moved a little across the row and mostly sideways:
 * a tap, or a drag that is mostly up or down, changes nothing. */
typedef struct dacslider dacslider_t;
struct dacslider {
	lv_obj_t *row, *fill, *knob;
	int32_t track_x, track_w;
	int value;
	int32_t x0, y0; /* the press */
	bool pressing, sliding;
	bool off;                 /* it takes no press (dacslider_hit is false) */
	void (*moved)(int value); /* live, while the finger moves it; may be NULL */
	void (*done)(int value);  /* on release, after a slide; may be NULL */
};
/* The track, fill and knob in row: the track at (x, y) in the row, w wide. */
void dacslider_make(dacslider_t *sl, lv_obj_t *row, int32_t x, int32_t y, int32_t w, void (*moved)(int),
	void (*done)(int));
void dacslider_paint(dacslider_t *sl, int v);
/* Whether a press at (x, y) is on the slider: its row, from a little before the track to a little past
 * it (the row's margins are the page's, so a back swipe may begin there). For the page's owns_touch. */
bool dacslider_hit(const dacslider_t *sl, int32_t x, int32_t y);
void dacslider_end(dacslider_t *sl); /* the page is left: a press in progress is dropped */
bool dacslider_sliding(const dacslider_t *sl);

#endif
