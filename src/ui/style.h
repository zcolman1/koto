/* The shared colour styles over the palette (spec 5.1, 5.2). Each style sets one colour property
 * (a prop) to one palette role. There are two sets of them:
 *   - the theme set follows the appearance: style_set_appearance refills it in place and every
 *     object that has one repaints;
 *   - the dark set is always the dark appearance; only its accent roles follow the chosen accent.
 *     Now Playing used it until it followed the appearance (2026-10-24); kept for step 6c.
 * An object takes at most one style of a set and prop per selector: applying another replaces it.
 * Fonts are not shared: style_text puts the font on the label as a local style.
 * A local value of the same property (lv_obj_set_style_bg_color, _text_color, ...) wins over the
 * shared style and never follows a switch: do not set local colours on a property you style here.
 * The styles are built on first use (dark), so any call order is valid. */
#ifndef R1_UI_STYLE_H
#define R1_UI_STYLE_H

#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"
#include "src/ui/palette.h"

/* The palette's roles (palette_t's fields), then the values that are the same in both appearances
 * (PAL_*), then the group roles: each is an accent role while its group has the accent
 * (style_set_accent_on), else a neutral one. ICON is the row icons' glyph (accent or text) and
 * ICON_CHIP the box it sits in (accent_chip or surface), each its own group, HEADER the header buttons (accent or text), CTL, CTL_FILL, CTL_PRESSED and
 * ON_CTL the controls (accent, accent_fill, accent_pressed, on_accent or text, plain_fill,
 * plain_pressed, on_plain). */
typedef enum {
	ROLE_BG, ROLE_BG_GROUPED, ROLE_PANEL, ROLE_SURFACE, ROLE_CARD, ROLE_PRESSED, ROLE_SEP, ROLE_SEP_CARD,
	ROLE_POP, ROLE_POP_LINE, ROLE_POP_PRESSED,
	ROLE_TEXT, ROLE_TEXT_DIM, ROLE_TEXT_FAINT, ROLE_ACCENT, ROLE_ACCENT_FILL, ROLE_ACCENT_CHIP, ROLE_ACCENT_PRESSED, ROLE_ON_ACCENT, ROLE_SECOND_FILL, ROLE_ON_SECOND,
	ROLE_KEY, ROLE_KEY_SPECIAL, ROLE_KEY_DOWN, ROLE_MINI,
	ROLE_WHITE, ROLE_BLACK, ROLE_HEART, ROLE_SPOTIFY, ROLE_SPOTIFY_PRESSED, ROLE_REMOVE, ROLE_REMOVE_PRESSED, ROLE_REMOVE_TEXT, ROLE_BAT_OK, ROLE_BAT_LOW, ROLE_NP_TRACK, ROLE_MINI_LINE, ROLE_NP_DIM,
	ROLE_ICON, ROLE_ICON_CHIP, ROLE_HEADER, ROLE_CTL, ROLE_CTL_FILL, ROLE_CTL_PRESSED, ROLE_ON_CTL,
	ROLE_COUNT
} role_t;

/* PROP_BG sets bg_color and bg_opa COVER; the others set text_color, border_color, arc_color and
 * line_color. */
typedef enum { PROP_BG, PROP_TEXT, PROP_BORDER, PROP_ARC, PROP_LINE, PROP_COUNT } style_prop_t;

/* The groups of things that can go without the accent, as bits of a mask: set, the group's roles
 * are the accent's. */
/* ACCENT_ON_CPANEL is the Control Panel's (cpanel.c's look): no role of its own here. */
typedef enum { ACCENT_ON_ICONS = 1, ACCENT_ON_HEADER = 2, ACCENT_ON_CONTROLS = 4, ACCENT_ON_ICON_BOXES = 8, ACCENT_ON_CPANEL = 16, ACCENT_ON_ALL = 31 } accent_on_t;

/* Sets the appearance, accent and accent_on mask at start-up (ui_create, with the saved
 * preferences, before any screen is made). Like style_set_appearance it refills the theme set and
 * repaints, but it does not call the listeners. */
void style_init(appearance_t a, accent_t c, unsigned on);
/* Refills the theme set from a's palette, invalidates the shown screen and the layers, then the
 * listeners. */
void style_set_appearance(appearance_t a);
appearance_t style_appearance(void);
/* Refills BOTH sets for the accent hue c (the dark set follows the accent, not the appearance), repaints,
 * then calls the listeners. */
void style_set_accent(accent_t c);
accent_t style_accent(void);
/* As style_set_accent for the mask of groups that have the accent (ACCENT_ON_*). */
void style_set_accent_on(unsigned on);
unsigned style_accent_on(void);
/* Night mode's warmth changed (nighttint_set): refills both sets through the new table, repaints, then calls the
 * listeners, which bake again what they baked at another warmth (nighttint_warmth). */
void style_set_warmth(void);
/* A role's value as 0xRRGGBB: in the current appearance (for pixels baked at bind time), and in the
 * dark one. Untinted: what a colour on screen is goes through nighttint (the styles already have). */
uint32_t style_rgb(role_t r);
uint32_t style_rgb_dark(role_t r);

/* Gives obj the style of prop p and role r at sel, from the theme set or the dark set, first taking
 * off any other style of that set and prop at sel. */
void style_apply(lv_obj_t *obj, style_prop_t p, role_t r, lv_style_selector_t sel);
void style_apply_dark(lv_obj_t *obj, style_prop_t p, role_t r, lv_style_selector_t sel);
void style_bg(lv_obj_t *obj, role_t r);                             /* PROP_BG at selector 0 */
void style_pressable(lv_obj_t *obj, role_t normal, role_t pressed); /* PROP_BG at 0 and at LV_STATE_PRESSED */
/* A row on the page: no background until pressed (the page's shows, painted once), `pressed` while pressed. */
void style_press_only(lv_obj_t *obj, role_t pressed);
void style_text(lv_obj_t *label, const lv_font_t *font, role_t r);  /* font as a local style (NULL: left as it is); colour shared */
/* As style_apply in the dark set (dark) or the theme set, first taking off the other set's style of that prop at sel:
 * for a part that moves between the two (the status bar over the Control Panel). */
void style_apply_in(lv_obj_t *obj, style_prop_t p, role_t r, lv_style_selector_t sel, bool dark);
/* What a part over a picture is drawn in: the theme set, or light or dark text whatever the appearance (the dark or
 * the light palette's roles). style_apply_ink is style_apply in that set, taking off the others' style first. */
typedef enum { INK_PAGE, INK_LIGHT, INK_DARK } style_ink_t;
void style_apply_ink(lv_obj_t *obj, style_prop_t p, role_t r, lv_style_selector_t sel, style_ink_t ink);
void style_bg_dark(lv_obj_t *obj, role_t r);
void style_pressable_dark(lv_obj_t *obj, role_t normal, role_t pressed);
void style_text_dark(lv_obj_t *label, const lv_font_t *font, role_t r);

/* fn runs after each style_set_appearance (and accent and warmth change), in the order registered: screens and the parts that
 * are not screens refill what they baked (spec 5.3's theme_changed). 32 slots; false when full. */
bool style_listen(void (*fn)(void));

#endif
