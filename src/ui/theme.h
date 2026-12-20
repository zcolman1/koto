/* The type styles shared by every screen (spec 4.2). Colours are in palette.h and style.h, sizes in kit.h. */
#ifndef R1_UI_THEME_H
#define R1_UI_THEME_H

#include "lvgl.h"

/* Builds the Inter type styles below, each with a chain of tiny_ttf fallbacks of
 * the same size (CJK, Latin Extended). The argument is a colon-separated list of
 * font files, tried in order after the font itself; NULL: R1_FONT, else on the
 * target /usr/resource/fonts/msyh.ttf:/usr/resource/fonts/default.otf (the host
 * has no default). A file that can't be read is skipped with one log line; none
 * readable leaves the fonts alone. May be called again (the old chains are freed). */
void theme_init(const char *ttf_path);

/* A child of the display's theme under which every label and image is created not scrollable: LVGL
 * leaves the flag on, and then works out each one's scrollbar extents (child walks, text measuring) on
 * every draw. Nothing in the app scrolls a label or an image. Takes effect for objects created after
 * the call; safe to call again. */
void theme_no_scroll_install(void);

/* Copies of the Inter fonts (fonts/fonts.h) that carry the chain at their own
 * size. display Bold 40, title Semibold 28, headline Semibold 28, body Regular 28,
 * secondary Medium 22, caption Medium 18: the small sizes lifted for the R1's 3-inch
 * screen, the large ones as they were, and the small dim text a weight heavier so it
 * stays crisp. type_keys is kbd_24 itself (the on-screen keyboard), with no fallback. */
extern const lv_font_t *type_display, *type_title, *type_headline, *type_body, *type_secondary, *type_caption,
	*type_keys;
/* Now Playing's styles, which keep their sizes: title Semibold 28,
 * headline Semibold 24, body Regular 24, secondary Regular 20, caption Medium 17. */
extern const lv_font_t *type_np_title, *type_np_headline, *type_np_body, *type_np_secondary, *type_np_caption;
/* The status bar's numbers (Regular 24, in the 50 px bar) and the A-Z strip's letters (Medium 17). */
extern const lv_font_t *type_status, *type_strip;
/* Button labels (Semibold 26): a step under the headings, so buttons do not shout. */
extern const lv_font_t *type_button;
/* Secondary labels that must not compete with what they sit beside (Regular 24): the top bar's back
 * label, and the artist line under an album page's title. */
extern const lv_font_t *type_label;
/* Home's and Library's row titles (Regular 30): few rows and room to spare, so larger than lists. */
extern const lv_font_t *type_hub;

#endif
