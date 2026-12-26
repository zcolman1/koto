#ifndef R1_UI_MINIBAR_INCLUDED
#define R1_UI_MINIBAR_INCLUDED

#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"
#include "src/ui/style.h"

/* What is behind the bar while it has a cover (the pref ui.mini; without a cover it is always the plain card). */
typedef enum { MINIBAR_SAME, MINIBAR_BLUR, MINIBAR_COLOUR, MINIBAR_PLAIN, MINIBAR_STYLE_COUNT } minibar_style_t;
minibar_style_t minibar_style_parse(const char *s); /* "same", "colour", "plain", else (unset too) the blur */
const char *minibar_style_name(minibar_style_t t);  /* "same", "blur", "colour" or "plain": what parse reads back */
void minibar_style_changed(void);                   /* ui.mini (or ui.np while same) was set: the bar draws again */

/* The percent of the blurred cover behind the bar, the rest the page's bg. */
#define MINIBAR_KEEP_DARK 36
#define MINIBAR_KEEP_LIGHT 50
/* Of 63: the second line keeps 4.5:1 over any cover (dark text, so light only). */
#define MINIBAR_MIN_LUMA_LIGHT 40

/* The mini player (spec 6.7): a bar docked to the bottom edge, x 0-480, y 716-800 (84 px), on
 * parent (the screen), over the pages: the cover over its own blur, its colour or the plain card
 * (minibar_style_t), the title and artist, and play/pause. Its top corners are rounded and show a strip of the page's
 * background; a tap elsewhere on it opens Now Playing. */
void minibar_create(lv_obj_t *parent);
/* The role of the strip under the bar, which shows in its two top corners: ROLE_BG at first,
 * ROLE_BG_GROUPED over a grouped page (nav sets it each time a page is shown). With any role but
 * ROLE_BG the bar gets a 1 px sep edge along its rounded top, so it stays visible where the page
 * is the bar's own colour (spec 6.7's phase 2 note). */
void minibar_set_page_bg(role_t r);
/* Over the album pages' whole-page backdrop: frame is it (480 x 800 RGB565, screen rows), and the bar's top corners show
 * it instead of the page colour: the bar clear, the strip's corners rounded into a copy of its pixels there (frame is
 * not kept). NULL: the page colour again. Every page change (minibar_set_page_bg) clears it. */
void minibar_set_page_behind(const uint16_t *frame);
/* path NULL: nothing loaded, and the bar says "Not playing" (no second line, Play only with a queue
 * to start; without a card it hides). A book (ui_playing_book) shows its title over the
 * chapter's (minibar_chapter), a station the song (else its name) over its name ("Connecting…" or "Reconnecting…"
 * meanwhile, with pause shown), else the file's title over its artist. */
void minibar_set(const char *path, bool playing);
/* On: the bar stays hidden whatever is loaded (the USB DAC mode); off: it follows minibar_set again. */
void minibar_set_suppressed(bool on);
/* nav_set_np_swipe was called: with it on there is no bar, whatever is loaded. */
void minibar_place_changed(void);
/* ui_play_starting changed: the play button. */
void minibar_start_changed(void);
/* On: an on-screen keyboard is up (keyboard_show), and the bar stays hidden too. Kept apart from
 * minibar_set_suppressed so that neither clears the other. */
void minibar_set_keyboard(bool up);
/* The page on top has the bar's place for itself (nav_screen_t.bar_low); apart from the others too. */
void minibar_set_page_hidden(bool on);
/* The book's chapter title, for the next minibar_set (NULL or "": none, the artist shows). Copied. */
void minibar_chapter(const char *title);
/* Cover thumbnails came in: retry the cover that was missing. */
void minibar_art_ready(void);
/* The bar is about to show from under Now Playing (a close, a drag down): a cover that changed while it was out of
 * sight (hidden, or under Now Playing) is baked now if the UI's still spell has not come yet. */
void minibar_uncover(void);
/* While Now Playing rises from or docks into the bar: rides over `over` at y showing only the text (shifted right by
 * `text_dx` so it stays clear of the expanding cover) and play button at opacity `opa` (0 hides the bar), while Now
 * Playing itself draws the morphing cover and background. minibar_ride_end puts the bar back at rest (covered: Now
 * Playing covers the whole screen, so no redraw is needed). */
void minibar_ride(lv_obj_t *over, int32_t y, lv_opa_t opa, int32_t text_dx, bool show_cover);
void minibar_ride_end(bool covered);
/* Unrounded strip descriptor (KIT_MINI_W x (KIT_MINI_H + KIT_R_MINI), rows 0..KIT_MINI_H-1 valid) while the bar shows a
 * cover strip, for Now Playing's short background handoff under the morphing cover; false when the bar is flat ROLE_MINI. */
bool minibar_strip_dsc(lv_image_dsc_t *out);
/* Every pointer reading while Now Playing is closed: a sideways swipe on the bar (locked 12 px out, at least twice as
 * wide as tall) slides its two lines with the finger (unless skipfx.h's animation pref is off), and on release plays the next track (finger moving left) or
 * the one before (right; never a restart, as ⏮ does more than 3 s in), when it went 160 px or was flicked (swipe.h). True while it has the touch. */
/* With the swipe pref off (skipfx.h) it never takes a touch. */
bool minibar_touch(bool pressed, int32_t x, int32_t y, uint32_t now);
/* The touch is taken away (nav_cancel_touch): the lines go back and no track is skipped. */
void minibar_cancel_touch(void);
/* The title shown ("Not playing" with nothing loaded); for the host check's `mini`. */
const char *minibar_title(void);
const char *minibar_line(void); /* the line under it */
bool minibar_shown(void);       /* the bar shows (for the host check's `mini`) */
int32_t minibar_top(void);      /* the y where the bar begins, the screen's height when it does not show */

#endif
