/* What the Queue and the Chapters sheet share: a page of Now Playing's layer that rises over it
 * (D3b, spec 4b §7.2). It owns the page's root (below the screen and hidden until opened), the
 * album's tint behind it (a second image of Now Playing's gradient), the strip at its top (the grab
 * bar, a 64 px cover, what plays and the artist, play/pause; a tap on it lowers the page), the
 * slide, and the swipe down that lowers it. The page adds its heading and its rows under the strip.
 * Every colour is a role of the theme set: the pages follow the appearance, as Now Playing does. */
#ifndef R1_UI_SHEETPAGE_H
#define R1_UI_SHEETPAGE_H

#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"
#include "src/ui/gesture.h"
#include "src/ui/playicon.h"
#include "src/ui/style.h"

#define SHEETPAGE_STRIP_H 96  /* the strip: a tap or a swipe down on it lowers the page */
#define SHEETPAGE_LIST_TOP 168 /* the rows start under the strip and the heading */

typedef struct {
	bool ready, open, sliding; /* open: from the start of an open to the start of a close */
	int32_t y;                 /* root's y, kept in sync before layout runs */
	lv_obj_t *root, *grad;
	lv_obj_t *s_title, *s_artist, *s_img;
	playicon_t s_play_icon;
	pulldown_t close;
	void (*lower)(void); /* the page's close: the strip's tap and a committed swipe down call it */
} sheetpage_t;

/* What sheetpage_close_feed made of a reading while the touch was undecided. */
typedef enum {
	SHEETPAGE_PENDING, /* nothing yet */
	SHEETPAGE_CLOSING, /* the swipe down began: the page follows the finger (sheetpage_close_follow) */
	SHEETPAGE_SWALLOW, /* it began, and closed an open sheet instead: the rest of the touch is nobody's */
} sheetpage_close_t;

/* Once, on the layer, in the order the pages stack. lower: the page's close. */
void sheetpage_create(sheetpage_t *, lv_obj_t *layer, void (*lower)(void));
/* The page becomes open: shown, below the screen if it was hidden. */
void sheetpage_begin_open(sheetpage_t *);
/* Rises from wherever it is to the top. */
void sheetpage_rise(sheetpage_t *);
/* A swipe up, dy px from its press: the top follows the finger at 800 - dy. */
void sheetpage_pull(sheetpage_t *, int32_t dy);
/* No longer open: slides back down, then hides. */
void sheetpage_lower(sheetpage_t *);
/* No longer open: hidden at once, with no slide. */
void sheetpage_hide_now(sheetpage_t *);
bool sheetpage_shown(const sheetpage_t *);

/* For every page: what Now Playing shows, for the strip (strings are copied); cover thumbnails came
 * in; Now Playing's gradient (its buffer, drawn again for each album) or NULL for none. */
void sheetpage_now(const char *title, const char *artist, const char *cover_key, bool playing);
void sheetpage_play(bool playing); /* the strip's play button alone */
void sheetpage_art_ready(void);
void sheetpage_background(const lv_image_dsc_t *gradient);
/* The tint's colour (0xRRGGBB, as shown) at screen y behind a row's cover, for its corners; 0 without a tint. */
uint32_t sheetpage_rgb(const sheetpage_t *, int32_t y);
/* Top corner radius while Now Playing's layer rises or falls with a sheet open (0 at rest). */
void sheetpage_set_radius(int32_t r);
/* Screen y where a sliding shown sheet page begins covering Now Playing whole, or -1. */
int32_t sheetpage_opaque_top(void);
/* True while a sheet page is settled at y <= 0, completely covering Now Playing's page. */
bool sheetpage_covering(void);
/* Notified whenever sheetpage_covering() flips. */
void sheetpage_set_cover_cb(void (*cb)(bool covered));

/* The touch. A press arms the swipe down: from anywhere at or above dead_top (INT32_MAX: anywhere). */
void sheetpage_touch_begin(sheetpage_t *, int32_t dead_top);
sheetpage_close_t sheetpage_close_feed(sheetpage_t *, bool pressed, int32_t x, int32_t y, uint32_t now);
/* Once it is closing: the page follows, then lowers (p->lower) or springs back on the release. */
void sheetpage_close_follow(sheetpage_t *, bool pressed, int32_t x, int32_t y, uint32_t now);
/* A gesture began: the rest of the touch is the page's (LVGL neither scrolls nor clicks for it).
 * False when it closed an open sheet instead. */
bool sheetpage_gesture_begins(void);
/* The rest of this touch is the caller's: LVGL neither scrolls nor clicks for it. */
void sheetpage_lock_touch(void);

/* Small builders for the pages' rows. */
lv_obj_t *sheetpage_box(lv_obj_t *parent, int32_t x, int32_t y, int32_t w, int32_t h); /* transparent */
lv_obj_t *sheetpage_filled(lv_obj_t *parent, int32_t x, int32_t y, int32_t w, int32_t h, role_t bg);
/* A one-line label, its top at y, cut with dots. */
lv_obj_t *sheetpage_label(lv_obj_t *parent, const lv_font_t *font, role_t role, int32_t x, int32_t y, int32_t w);
/* Two one-line labels, the second under the first, the pair centred in a box h tall at y. */
void sheetpage_two_lines(lv_obj_t *parent, int32_t x, int32_t y, int32_t h, int32_t w, const lv_font_t *f1, role_t r1,
		const lv_font_t *f2, role_t r2, lv_obj_t **first, lv_obj_t **second);
lv_obj_t *sheetpage_centred(lv_obj_t *parent, const lv_font_t *font, role_t role, const char *text);
void sheetpage_set_text(lv_obj_t *label, const char *text); /* only when it changed */
/* A list row beside the fast-scroll bar is narrower: its right column (the row's last child) keeps right_inset
 * from the row's right edge, and the text (the children from first, at text_x) stops 8 px clear of it. Call from
 * the bind; nothing before the row is laid out. */
void sheetpage_fit_row(lv_obj_t *row, uint32_t first, int32_t text_x, int32_t right_inset);
void sheetpage_show(lv_obj_t *, bool on);

#endif
