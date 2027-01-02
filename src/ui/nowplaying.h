/* Now Playing: a full-screen layer over the screens and the mini player that
 * slides up from the bottom. The layer holds Now Playing and, as its lower half,
 * the Queue sheet that rises over it (scr_queue.h): the Queue button or a swipe
 * up from below the seek band opens it. While the layer is open it owns the
 * touch, so navigation never moves under it. */
#ifndef R1_UI_NOWPLAYING_H
#define R1_UI_NOWPLAYING_H

#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"
#include "src/ui/npprof.h"
#include "src/ui/swipe.h"
#include "src/ui/ui.h"

#define NP_SLIDE_MS 200 /* the slide up or down; 0 turns the animation off */

/* On the active screen, after the mini player: above it, under the top layer (toasts). */
void nowplaying_create(lv_obj_t *parent);
/* Nothing loaded: ignored. */
void nowplaying_open(void);
/* Opens at the update that shows a track other than the one playing now, if it comes within 3 s and the page
 * is still this one with no sheet or the Control Panel over it: for a play whose track is not loaded yet. */
void nowplaying_open_soon(void);
void nowplaying_close(void);
/* Closes it at once, with no slide (the Control Panel's Settings button). */
void nowplaying_close_now(void);
/* ui.np (np_bg_t) was set: the page and its sheets paint the new background. */
void nowplaying_background_changed(void);
/* One pointer reading while the layer is closed. True means it is a pull-up from the mini
 * player that the layer now owns (nav and LVGL leave it alone). */
bool nowplaying_pull_up(bool pressed, int32_t x, int32_t y, uint32_t now);
/* Now Playing a swipe away (nav_np_swipe): nav's swipe left on a page. begin: it locked, dx px out; false, and the rest
 * of the touch is nobody's, with nothing loaded (a toast says so) or while blocked. The layer then follows the finger in
 * from the right edge, over the page, and end opens it or sends it back. The Queue (or Chapters) is on it again when
 * the last close left it open. */
bool nowplaying_side_begin(int32_t dx);
void nowplaying_side_drag(int32_t dx);
void nowplaying_side_end(bool commit);
/* And the way back: a swipe right over the open layer, its readings as swipe_feed gave them. On Now Playing's own page
 * it feeds itself; the Queue and the Chapters page hand theirs on, and the layer goes out with them on it. begin: false,
 * and nothing moves, when the swipe is not one of these (nav_np_swipe or nav_swipe_back is off). */
bool nowplaying_back_drag(swipe_action_t act, int32_t dx);
/* On: the pull-up from the mini player (and the swipe left) does nothing (the USB DAC mode is on, and the bar is hidden). */
void nowplaying_set_blocked(bool on);
/* On: an on-screen keyboard is up (keyboard_show) over the bar's place, and the pull-up does nothing
 * either. Kept apart from nowplaying_set_blocked so that neither clears the other. */
void nowplaying_set_keyboard(bool up);
/* Something is loaded, so nowplaying_open opens. */
bool nowplaying_loaded(void);
/* Customise (npcustom): opens Now Playing without its gestures, its header, its lyrics and what is from the transport down,
 * for a panel in their place. The box returned is over the whole page and takes every touch, *head a box in it over the
 * header's rows, which fades as the header does while the layer slides; both go, with what the caller puts in them, once
 * the layer is out of sight. closed is called when it begins to close, however that came: the page shows the saved look
 * from then. NULL, and nothing done, with nothing loaded or while it is open. */
lv_obj_t *nowplaying_edit(lv_obj_t **head, void (*closed)(void));
/* While customised: the page paints l in place of the saved look, at the next frame however often it is called. draft: a
 * quick coarse paint, for a slider still moving; the last call is to be without it. */
void nowplaying_preview(const np_look_t *l, bool draft);
/* True from the start of an open to the start of a close. */
bool nowplaying_is_open(void);
/* The y where the layer begins, where it is going if it is moving; the screen's height when it does not show, or is
 * part of the way in from the side (it then hides no row whole). */
int32_t nowplaying_top(void);
/* The whole layer, Now Playing and its sheets (the Queue, Chapters); NULL before create. */
lv_obj_t *nowplaying_layer(void);
/* The page on top (Now Playing or the Queue sheet); NULL when closed. */
lv_obj_t *nowplaying_top_root(void);
/* What ui_now_playing was given. Cheap while the layer is closed. */
void nowplaying_update(const ui_np_t *np);
/* The repeat_t last given to nowplaying_update (a book's and an episode's: off). */
int nowplaying_repeat(void);
/* The position heard (ui_position): only the elapsed label and the fill change. */
void nowplaying_position(uint64_t ms);
/* The queue played out: the last position heard is a moment short of the end. */
void nowplaying_played_out(void);
/* Cover thumbnails came in (thumbs_dispatch). */
void nowplaying_art_ready(void);
/* The radio's state changed (ui_radio_changed): a station's line ("Connecting…", "Reconnecting…", its name) and
 * play button again. */
void nowplaying_radio_changed(void);
/* The queue's order or contents changed: the Queue page redraws. */
void nowplaying_queue_changed(void);
/* The heart's tap from a button, the layer open or not: toggles what is loaded and says so in a toast. */
void nowplaying_favourite(void);
/* ui_favourites_changed: the heart's state is read again at the next bind. */
void nowplaying_favourites_changed(void);
/* ui_spotify_changed: a Spotify song playing reads its place in Liked Songs again (the heart now, when shown). */
void nowplaying_spotify_changed(void);
/* The screen went off or on: the lyrics' clock stops in the dark, and the line is right at once at the wake. */
void nowplaying_screen(bool on);
/* ui_play_starting changed: the play buttons. */
void nowplaying_start_changed(void);
/* Now Playing open/close transition from the mini player (pref ui.mini_morph). */
typedef enum {
	NP_MORPH_ZOOM,    /* subtle 84%->100% cover zoom over 280 px (default) */
	NP_MORPH_COMPACT, /* 56->400 px cover expand over 280 px */
	NP_MORPH_FULL,    /* full-travel 716 px cover expand */
	NP_MORPH_SLIDE,   /* no frills: the page slides up whole, the mini player's text fades */
	NP_MORPH_COUNT
} np_morph_t;
np_morph_t nowplaying_morph_parse(const char *s);
const char *nowplaying_morph_name(np_morph_t m);
const char *nowplaying_morph_label(np_morph_t m); /* English, TR_MARKed: caller tr()s it */

/* The loaded track can show lyrics (no stream, station or book), whether or not it has any. */
bool nowplaying_lyrics_allowed(void);
/* Now Playing opens on the lyrics view, or changes to it. */
void nowplaying_lyrics_open(void);
/* Settings' np.lyrics_button changed: the button shows or hides. */
void nowplaying_lyrics_pref(void);
/* "1": the time at the right of the seek bar is what is left, not the length (Settings > Display > Now Playing); read at
 * each change of the place. nowplaying_left_pref: it changed. */
#define NOWPLAYING_LEFT_PREF "np.time_left"
void nowplaying_left_pref(void);

#endif
