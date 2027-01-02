/* The kit (spec 4.4, 4.5, 6.5): the sizes of the layout and small builders for the parts every
 * screen uses, made only of the shared styles (style.h) and the type fonts (theme.h). A colour
 * here is a role, so it follows an appearance switch; the builders set no local colour.
 * Position and size args are in the parent's coordinates. */
#ifndef R1_UI_KIT_H
#define R1_UI_KIT_H

#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"
#include "src/ui/style.h"

#define KIT_STATUS_H 50       /* the status bar, y 0-50, as stock's */
#define KIT_TOPBAR_H 72       /* y 50-122 */
#define KIT_BAR_TARGET 72     /* a top-bar icon target, and the back target's smallest */
#define KIT_LARGE_TITLE_H 64  /* a page's large title block (kit_large_title); the small title shows once it has scrolled away */
#define KIT_MARGIN 24         /* the page's side margin */
#define KIT_ROW_H 80          /* art rows */
#define KIT_ROW_TEXT_H 76     /* text-only rows (Settings, sheets) */
#define KIT_ROW_HUB_H 100     /* hub rows (kit_hub_row): Home, Online, More, DAC (kit_hub_row_h) */
#define KIT_ROW_HUB_H_BARE 111 /* ... and without a mini player: Home's six share out the page to its end */
#define KIT_ROW_BOOK_H 100
#define KIT_BUTTON_H 64
#define KIT_TOUCH_MIN 64      /* the smallest target anywhere in the app */
#define KIT_MINI_X 0          /* the mini player: a bar docked to the bottom edge, full width */
#define KIT_MINI_Y 716
#define KIT_MINI_W 480
#define KIT_MINI_H 84
#define KIT_CONTENT_BOTTOM 708 /* where a page's content ends above the mini player (kit_content_bottom) */
#define KIT_CONTENT_BOTTOM_BARE 792 /* ... and without one (nav_np_swipe) */
#define KIT_BOTTOM_INSET 92   /* the bottom padding of every list, so its last row clears the mini player (kit_bottom_pad) */
#define KIT_BOTTOM_INSET_BARE 24 /* ... and without one */
#define KIT_R_COVER_S 8       /* 64 px covers */
#define KIT_R_COVER_M 10      /* 160 and 220 px */
#define KIT_R_COVER_L 14      /* 400 px */
#define KIT_R_BUTTON 16
#define KIT_R_CARD 20
#define KIT_R_SHEET 24        /* a sheet's top corners */
#define KIT_R_MINI 18

typedef enum { KIT_BUTTON_PRIMARY, KIT_BUTTON_SECONDARY } kit_button_t;

/* Whether pages leave the mini player its place at the bottom (they do at first); off while Now Playing is a swipe
 * away (ui_set_np_swipe). kit_bottom_inset's objects follow at once; what reads the two below places itself again. */
void kit_set_mini_place(bool on);
int32_t kit_content_bottom(void); /* the y where a page's content ends */
int32_t kit_bottom_pad(void);     /* the space under a list's last row */
/* Pads a page's scrolling column by kit_bottom_pad, now and as it changes. */
void kit_bottom_inset(lv_obj_t *col);

/* One line of text, w wide and as tall as the font's line, ending in "..." where it does not fit.
 * Empty until the caller sets the text. */
lv_obj_t *kit_label(lv_obj_t *parent, const lv_font_t *font, role_t role, int32_t w);
/* Whether label l holds text (the whole of it: a label cut with "..." is compared as it was set). */
bool kit_label_is(lv_obj_t *l, const char *text);
/* Sets l's text unless it holds that already: a set lays the label out again and redraws it. */
void kit_label_set(lv_obj_t *l, const char *text);
/* A glyph (an ICON_* string) of an icon font, as wide and tall as the glyph. */
lv_obj_t *kit_icon(lv_obj_t *parent, const lv_font_t *icon_font, const char *glyph, role_t role);

/* A 64 px tall button, w wide, with the icon (glyph, NULL for none) and the text centred together
 * 10 px apart. Primary: accent fill, white. Secondary: surface, text colour. cb runs on a click.
 * The icon is a filled one (icons_f24) for ICON_PLAY and ICON_STOP and a regular one (icons_r24) for any other. */
lv_obj_t *kit_button(lv_obj_t *parent, kit_button_t kind, const char *glyph, const char *text, int32_t x, int32_t y,
	int32_t w, lv_event_cb_t cb, void *ud);
/* The button's text label, for a caller that renames it. */
lv_obj_t *kit_button_label(lv_obj_t *button);
/* A KIT_BAR_TARGET square target with an accent icons_r32 glyph centred in it. Transparent until pressed. */
lv_obj_t *kit_icon_button(lv_obj_t *parent, const char *glyph, int32_t x, int32_t y, lv_event_cb_t cb, void *ud);
/* The same, a size x size square target. KIT_BAR_PAIR: each of a pair of top-bar icons side by side (the album page's
 * heart and more, the artist page's more and toggle), placed (KIT_TOPBAR_H - KIT_BAR_PAIR) / 2 down, so the two glyphs
 * sit closer than two KIT_BAR_TARGETs would put them; never under 64, the touch rule. */
#define KIT_BAR_PAIR 64
lv_obj_t *kit_icon_button_sized(lv_obj_t *parent, const char *glyph, int32_t x, int32_t y, int32_t size,
	lv_event_cb_t cb, void *ud);
/* A 48 x 48 rounded square holding a glyph, not clickable (a row takes the press): accent on
 * accent_chip, or, when plain, text_dim on surface. */
lv_obj_t *kit_icon_chip(lv_obj_t *parent, const char *glyph, bool plain);

/* The section's name in capitals (ASCII letters; other bytes are kept), caption size, text_dim. */
lv_obj_t *kit_section_label(lv_obj_t *parent, const char *text, int32_t x, int32_t y);
/* A format badge: caption text_dim in a 1 px text_dim outline. Sized by its text. */
lv_obj_t *kit_badge(lv_obj_t *parent, const char *text);
/* A 64 x 38 switch: pressed-grey when off, accent fill when on, a white knob. LVGL's own, so it is
 * clickable and checkable; a row that takes the tap itself removes LV_OBJ_FLAG_CLICKABLE. */
lv_obj_t *kit_switch(lv_obj_t *parent);

/* A round button that dips to 92 % under the finger and springs back when let go. Only the scale moves: the press
 * colour and the action are not delayed, and the press lock keeps the press while it is smaller. */
void kit_press_dip(lv_obj_t *obj);
/* A glyph button (or a label, its state set by hand) fades to 40 % under the finger, at once, and back when let
 * go. The whole object and its children fade; its own opacity at rest is untouched. Not with kit_press_dip. */
void kit_press_fade(lv_obj_t *obj);
/* A tinted bar (a bg_opa at rest) deepens to `pressed` bg_opa under the finger, and back when let go. */
void kit_press_ink(lv_obj_t *obj, lv_opa_t pressed);
#define KIT_INK_PRESSED 51 /* 20 %: a 9 % text-colour bar (Now Playing's Up next) under the finger */
/* A 1 px line, w wide, in a role (ROLE_SEP, ROLE_SEP_CARD). */
lv_obj_t *kit_hairline(lv_obj_t *parent, int32_t x, int32_t y, int32_t w, role_t role);
/* A group of Settings rows (spec 7.6): a column at x 16, 448 wide and as tall as its rows, on
 * card, radius 16, clipping its rows to the corners. kit_setting_row adds the rows. */
lv_obj_t *kit_card_group(lv_obj_t *parent);
/* A KIT_ROW_TEXT_H tall, 448 wide row of a card group, pressable (card, then pressed): the name
 * (body, 400 wide at most, cut with "...") at x 24, centred in the row, and a sep_card hairline
 * from x 24 at the bottom unless `last`. The name is the row's first child and the hairline the
 * second; the caller adds the value, the caret or the switch after them. The row has KIT_FLAG_SETTING_ROW. */
#define KIT_FLAG_SETTING_ROW LV_OBJ_FLAG_USER_2
lv_obj_t *kit_setting_row(lv_obj_t *group, const char *name, bool last);
/* The page's large title: display size, text colour, at x KIT_MARGIN, centred in the 64 px block
 * that starts at y. On Home, Audiobooks and Settings. */
lv_obj_t *kit_large_title(lv_obj_t *parent, const char *text, int32_t y);

/* A KIT_ROW_HUB_H tall row at y, full width, on the page background (surface while pressed), for
 * Home and Library: glyph (an icons_r28 ICON_*) in an accent chip at x 24, the title (body) from
 * x 90, an optional status line (secondary, text_dim) under it, a count (secondary, text_dim) at
 * the right ending 8 px before the chevron, and the chevron ending at x 456. A hairline from x 90
 * closes the row unless `last`. cb runs on LV_EVENT_CLICKED. The row keeps its line's role in its
 * user data: do not use that. */
lv_obj_t *kit_hub_row(lv_obj_t *parent, const char *glyph, const char *title, int32_t y, bool last, lv_event_cb_t cb,
	void *ud);
/* Sets the status line (in line_role) and the count; NULL leaves one as it is, "" empties it. With
 * no line the title is centred alone, with one the two lines are centred together. The line and the
 * count are cut with "..." so they never overlap. */
void kit_hub_row_set(lv_obj_t *row, const char *line, role_t line_role, const char *count);
/* Another height than KIT_ROW_HUB_H, everything in the row centred in it. */
void kit_hub_row_set_height(lv_obj_t *row, int32_t h);
/* A hub page's row height: KIT_ROW_HUB_H, or KIT_ROW_HUB_H_BARE with no mini player's place (kit_set_mini_place). */
int32_t kit_hub_row_h(void);
/* A hub page's n rows, top to bottom from y, each kit_hub_row_h() tall: from the page's show, as the height changes. */
void kit_hub_rows_place(lv_obj_t *const *rows, int n, int32_t y);
/* Off: the title and the line are text_faint, the chip's glyph is text_faint on surface, the row
 * ignores presses and the chevron is hidden. kit_hub_row makes a row that is on. */
void kit_hub_row_set_enabled(lv_obj_t *row, bool on);

/* Hide the chevron and return the bare icon container. Keep the full chip width
 * for pages with artwork alongside their icons. For rows that stay enabled. */
lv_obj_t *kit_hub_row_set_plain(lv_obj_t *row, bool wide);

#endif
