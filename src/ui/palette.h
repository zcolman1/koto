/* The dark and light palettes (spec 4.1): named colour roles as 0xRRGGBB. Pure C, no LVGL;
 * the shared styles are built on it. Every value is exact in the R1's RGB565 framebuffer. */
#ifndef R1_UI_PALETTE_H
#define R1_UI_PALETTE_H

#include <stdbool.h>
#include <stdint.h>

typedef enum { APPEARANCE_DARK, APPEARANCE_LIGHT } appearance_t;
/* The accent: a hue on the colour wheel, 0 to 359 degrees. The five accent roles are made from it per
 * appearance (palette_get). */
typedef uint16_t accent_t;
#define ACCENT_HUES 360
#define ACCENT_DEFAULT 215 /* blue */

typedef struct {
	uint32_t bg, bg_grouped, panel, surface, card, pressed, sep, sep_card,
		pop, pop_line, pop_pressed, /* a sheet or a pop-up menu over the dimmed page: its colour, the line round a pop-up, a row or pill on it */
		text, text_dim, text_faint, remove, /* remove: the text of a destructive choice or a warning */ accent, accent_fill, accent_chip, accent_pressed,
		on_accent, /* text and glyphs on accent_fill and accent_pressed */
		second_fill, on_second, /* a second action beside an accent_fill one: a hue 60 degrees on, as bright; text and glyphs on it */
		key, key_special, key_down, /* the on-screen keyboard's keys (on panel): characters, the others, any pressed */
		plain_fill, plain_pressed, on_plain, /* controls without the accent: the fill, pressed, and text and glyphs on them */
		mini, /* the mini player's card: in light, a warm tray a step under both page backgrounds */
		np_track, /* Now Playing's seek track */
		mini_line, /* the mini player's second line over the blurred cover: stronger than text_dim */
		np_dim; /* Now Playing's second lines and glyphs over its background: text_dim in dark, darker in light */
} palette_t;

/* The same in both appearances. */
#define PAL_WHITE 0xFFFFFF
#define PAL_BLACK 0x000000
#define PAL_HEART 0xE73831
#define PAL_REMOVE 0xBD3829 /* the red on white, and as a fill; as text on a page: palette_t.remove */
#define PAL_REMOVE_PRESSED 0x9C2C21
#define PAL_SPOTIFY 0x21D763 /* Spotify's green, 0x1ED760, as the panel can show it */
#define PAL_SPOTIFY_PRESSED 0x18AC4D /* pressed: a darker green */
#define PAL_BAT_OK 0x39BE5A
#define PAL_BAT_LOW 0xDE3C31

/* The neutral roles are the same for every hue; the five accent roles are made from hue (taken mod
 * ACCENT_HUES): the accent text 4.5:1 on bg and surface, the fills no brighter than a white glyph
 * or black one keeps 3:1 on, on_accent white unless white fails 3:1 on the fill or the press (then
 * black), every value exact in RGB565. The result stays valid until the next call for a with
 * another hue. second_fill and on_second follow the hue as accent_fill and on_accent do. */
const palette_t *palette_get(appearance_t a, accent_t hue);
/* The saved preference: a hue in decimal ("215"), or a name of the presets before the wheel ("teal")
 * as its hue; NULL, "" or anything else gives ACCENT_DEFAULT. */
accent_t palette_accent_parse(const char *pref);
/* The hue's colour name for Settings: "Red", "Orange", "Yellow", "Green", "Teal", "Blue", "Violet",
 * "Purple" or "Pink". */
const char *palette_accent_label(accent_t hue);
/* The saved preference: "light" gives LIGHT; NULL, "" or anything else gives DARK. */
appearance_t palette_parse(const char *pref);
/* "dark" or "light", the form palette_parse reads back. */
const char *palette_name(appearance_t a);
/* True when rgb survives the panel unchanged: truncated to 5/6/5 bits and expanded back by
 * bit replication (r5 << 3 | r5 >> 2, g6 << 2 | g6 >> 4), it is the same 8-bit value. */
bool palette_565_exact(uint32_t rgb);
/* WCAG 2.x contrast ratio of two colours, 1.0 to 21.0, whichever way round they are given. */
double palette_contrast(uint32_t a, uint32_t b);

#endif
