/* Screen navigation: a table of registered screens, the stack of where the
 * person has been, the shared header and the swipe back. */
#ifndef R1_UI_NAV_H
#define R1_UI_NAV_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "lvgl.h"
#include "src/ui/heromorph.h"
#include "src/ui/style.h"

typedef enum { SCR_HOME, SCR_LIBRARY, SCR_ALBUMS, SCR_ALBUM, SCR_ARTISTS, SCR_ARTIST, SCR_TRACKS, SCR_GENRES, SCR_BOOKS, SCR_FOLDERS, SCR_FOLDERS2, SCR_PLAYLISTS, SCR_PLAYLIST, SCR_SEARCH, SCR_SETUP, SCR_LOADING, SCR_SETTINGS, SCR_SET_DISPLAY, SCR_SET_CONTROLS, SCR_SET_POWER, SCR_SET_LIBRARY, SCR_SET_SYSTEM, SCR_DATETIME, SCR_BLUETOOTH, SCR_BT_PAIR, SCR_LASTFM, SCR_LASTFM_SIGNIN, SCR_DAC, SCR_DAC_USB, SCR_DAC_BT, SCR_WIFI, SCR_WIFI_JOIN, SCR_STREAMING, SCR_SPOTIFY, SCR_TIDAL, SCR_SP_PLAYLISTS, SCR_SP_ALBUMS, SCR_SP_LIST, SCR_LISTS, SCR_ZONES, SCR_SOUND, SCR_EQ, SCR_EQ_EDIT, SCR_FILEPICK, SCR_FILEPICK2, SCR_ACCENT_ON, SCR_LOCALSEND, SCR_LOCKSET, SCR_NIGHT, SCR_CPTILES, SCR_PLAYLIST_ADD, SCR_PLAYLIST_NAME, SCR_HISTORY_LIST, SCR_FINISHED, SCR_PODCASTS, SCR_SHOW, SCR_POD_SEARCH, SCR_RADIO, SCR_RADIO_SEARCH, SCR_MORE, SCR_AMBIENT, SCR_NPSET, SCR_NPPROF_NAME, SCR_RECAP, SCR_ZONE_CITIES, SCR_DATETIME_SET, SCR_BOOK_AUTHOR, SCR_BOOK_SERIES, SCR_PAGESET, SCR_FILES, SCR_FILES2, SCR_FILE_NAME, SCR_BT_DEVICE, SCR_BT_RENAME, SCR_BT_SENDERS, SCR_LISTENING_STATS, SCR_COLOUR, SCR_SP_LIST2, SCR_BUTTONS, SCR_BUTTON_PICK, SCR_BUTTON_GROUP, SCR_BUTTON_THING, SCR_SP_SEARCH, SCR_SET_SEARCH, SCR_CP_TILES, SCR_CP_WIDGETS, SCR_COUNT } screen_id_t;

typedef struct {
	lv_obj_t *root; /* from nav_make_root; hidden until shown */
	void (*show)(intptr_t arg, int32_t scroll_y); /* about to be shown: bind the data, scroll */
	int32_t (*scroll_y)(void); /* where the screen is scrolled to (saved on leaving) */
	void (*library_changed)(void); /* the scan made progress or finished; may be NULL */
	void (*now_playing_changed)(void); /* another track or book is loaded (or none); may be NULL */
	void (*art_ready)(void); /* cover thumbnails came in (thumbs_dispatch); may be NULL */
	void (*book_saved)(void); /* ui_book_saved was called: re-read the books' places; may be NULL */
	bool (*up)(void); /* back: move within the screen (a level it holds itself) and return true, or false to pop; may be NULL */
	void (*hide)(void); /* another screen is shown instead (it was left, or popped); may be NULL */
	void (*save_state)(char *out, size_t cap); /* optional owned context for this route */
	void (*restore_state)(const char *state); /* before show, including a gesture preview */
	lv_obj_t *azstrip; /* optional: its visible column owns touch instead of navigation */
	bool grouped; /* the page is on bg_grouped (Settings): the status bar and the strip under the mini player follow; false at first */
	bool (*owns_touch)(int32_t x, int32_t y); /* a press here belongs to a control that drags (a slider): no back swipe from it; may be NULL */
	bool (*available)(intptr_t arg, const char *state); /* the route can be opened now (its album still exists); NULL = always */
	void (*play_state_changed)(void); /* what is loaded was paused or resumed (a page with a play button); may be NULL */
	/* A swipe away from the page was cancelled: the bars have followed it again (the status bar back to its colour),
	 * so it lays on them again what its show did (the album and artist pages' backdrop); may be NULL. */
	void (*swipe_cancelled)(void);
	/* The page shows the album pages' backdrop (pagebg): its hide undoes nothing of the next page's show (it only lets
	 * go of its buffer), so a slide away from it ends without showing that page again, which would rebind the other
	 * backdrop page for nothing. False: a slide's end shows the next page again after any hide. */
	bool backdrop;
	bool no_swipe_back; /* swipe right does nothing while this page is on top (Setup, Loading) */
	bool fullscreen;    /* root covers y 0..799 with the status bar hidden */
	bool bar_low;       /* its header is at the bottom, in the mini player's place (which is hidden), its content above it */
	/* Optional shared-element cover hero morph: hero_begin fills out and hides the screen's own cover widget while
	 * the floating cover flies (returns false to fall back to the normal slide); hero_end restores it. */
	bool (*hero_begin)(hero_target_t *out);
	void (*hero_end)(void);
} nav_screen_t;

/* Call once, with the active screen as parent, before registering. */
void nav_init(lv_obj_t *parent);
/* A hidden, full-width container for a screen's root, from under the status bar (y KIT_STATUS_H)
 * to the bottom of the screen: the mini player floats over its last 96 px. */
lv_obj_t *nav_make_root(void);
/* The table keeps the pointer; the struct must outlive the UI. */
void nav_register(screen_id_t id, const nav_screen_t *scr);
/* Whether a screen is registered (nav_go ignores one that is not). */
bool nav_registered(screen_id_t id);
#ifdef R1_HOST
/* The screen registered as id, or NULL, for the host's checks. */
const nav_screen_t *nav_screen(screen_id_t id);
#endif
/* Shows Home; call after registering it. */
void nav_start(void);
/* Whether a swipe right goes back and a swipe left goes forward (both on at first; nav_init reads
 * nav.swipe_back and nav.swipe_forward, where only "0" turns one off). The header's Back and its
 * long press for Home do not depend on them. */
void nav_set_swipes(bool back, bool forward);
/* How Now Playing is reached (ui.np_open; "swipe", else the mini player). On: a swipe left on any page brings it in
 * from the right, and no swipe goes forward whatever nav_set_swipes says. Pages read it with the mini player's place
 * (kit_set_mini_place): ui_set_np_swipe sets both and the pref. */
void nav_set_np_swipe(bool on);
bool nav_np_swipe(void);
/* Whether a swipe right goes back (nav_set_swipes), for Now Playing's own. */
bool nav_swipe_back(void);
/* While scr is the page on top, a swipe right does nothing (Setup: no way out but its button, so no page slides in
 * only to snap back); one screen at a time, NULL for none. */
void nav_no_swipe_back(const nav_screen_t *scr);
/* While set, Home (the header's long press on Back, nav_home) goes back to id instead: first-run Setup, which has no
 * way out but its button. An id no longer in the history is opened again over Home. SCR_COUNT for none. */
void nav_set_home_stop(screen_id_t id);
/* Whether a page opened or left by a tap slides in, as a swipe's does (on at first; nav_init reads nav.page_slide,
 * where only "0" turns it off). Off, the next page is up at once. */
void nav_set_page_slide(bool on);
bool nav_page_slide(void);
/* Whether album pages zoom out of / back into their tapped cover on open, Back, and back-swipe right (on at first;
 * nav_init reads nav.hero_morph, where only "0" turns it off). Off, album pages use normal page slides / swipes. */
void nav_set_hero_morph(bool on);
bool nav_hero_morph(void);
/* The next navigation shows its page at once: the page under it is not in view (Now Playing or the panel was over
 * it), or nothing is on the screen yet. Call it right before that navigation. */
void nav_jump_next(void);
/* Records the source cover for the next nav_go() so a screen with hero_begin/hero_end can morph from it (and morph
 * back into it on Back). Cleared by the next navigation. */
void nav_hero_from(lv_obj_t *art);
void nav_hero_from_area(lv_area_t area);
/* A screen that is not registered is ignored. */
void nav_go(screen_id_t id, intptr_t arg);
/* A new route with owned context (copied immediately), e.g. a directory path. */
void nav_go_state(screen_id_t id, intptr_t arg, const char *state);
/* A jump to a page from outside the pages (the Control Panel, Now Playing, the cable): as nav_go_state, but first every
 * page of its kind leaves the history (any album for an album, the two folder levels count as one kind). Jumps stack,
 * and no kind of page is in the history twice: no run of albums, or Settings, an album, Settings, ..., for Back and
 * Forward to step through. */
void nav_jump_state(screen_id_t id, intptr_t arg, const char *state);
/* The page on top was scrolled by who opened it: it is shown there again at the end of its slide, not at the top. */
void nav_keep_scroll(void);
void nav_back(void);
/* nav_back_past for a run of three screens. */
void nav_back_past3(screen_id_t a, screen_id_t b, screen_id_t c);
/* Pops every entry on top whose screen is a or b (one transition): back to the page below a run of
 * levels that alternate between two roots. Stays at Home. */
void nav_back_past(screen_id_t a, screen_id_t b);
void nav_forward(void);
bool nav_can_forward(void);
/* Forgets the pages Forward would step to (the page on top and Back stay): a task whose pages are left for good (a
 * picker's choice made or given up) cannot be stepped back into. */
void nav_drop_forward(void);
/* Current history depth, Home included (at most NAV_MAX, navstack.h). */
size_t nav_depth(void);
void nav_home(void);
/* While set, every pointer reading goes to fn first; true means navigation ignores it (Now
 * Playing owns the touch while it is open). NULL removes it. */
void nav_set_touch_override(bool (*fn)(bool pressed, int32_t x, int32_t y, uint32_t now));
/* An overlay (the lock) takes the touch while a finger is down: what is under it hears that touch end now, as a
 * release at the last point, so none is left half done (a page half slid, the panel swallowing the next touch).
 * A page drag goes back. Nothing while no finger is down. */
void nav_cancel_touch(void);
/* A key is about to open something over or in place of the page: a finger down is let go of (as nav_cancel_touch, and
 * nothing hears the rest of its touch), and a page still moving after a swipe or a tap arrives. */
void nav_let_go(void);
/* The screen on top, for the pass-through notifications. */
const nav_screen_t *nav_current(void);
/* Its id; SCR_COUNT before nav_init. */
screen_id_t nav_current_id(void);
/* The route on top, with its state as the screen's save_state gives it now ("" when it has
 * none); false before nav_start. */
bool nav_route_now(screen_id_t *id, intptr_t *arg, char *state, size_t cap);
/* The screen and argument of the page Back goes to; false at Home or before nav_start. */
bool nav_route_below(screen_id_t *id, intptr_t *arg);
/* Whether the route can be opened now (its screen's available(); true when it has none). */
bool nav_available(screen_id_t id, intptr_t arg, const char *state);
/* The visible destination during a gesture/settle, or NULL. */
const nav_screen_t *nav_preview(void);
/* A page is sliding or being dragged, or its slide is about to start. */
bool nav_is_moving(void);

/* The page leaving during a page slide, still in view, or NULL. */
const nav_screen_t *nav_leaving(void);
/* Calls fn for every registered screen. */
void nav_foreach(void (*fn)(const nav_screen_t *));

/* The top bar (spec 6.2): KIT_TOPBAR_H tall at the top of root, on the page background, with the
 * title (title style, centred, "..." where it does not fit) and, when `back`, a back target at
 * top-left: a chevron and the previous history entry's title in accent, at least KIT_BAR_TARGET
 * square (72 x 72). A click on it goes back, a long press Home. nav sets that label each time the
 * screen is shown.
 * The title wins: it is as wide as its text, up to 480 - 2 x max(72, right icons) - 16 (no 72
 * without a back target). The back label takes what is left beside it, at most 160 px, cut with
 * "..."; when that is under 48 px the chevron stands alone. A 1 px hairline on the bar's bottom
 * edge shows while a tracked scroller is scrolled down. Screens add their own icons to the bar
 * after making it. */
lv_obj_t *nav_header(lv_obj_t *root, const char *title, bool back);
/* The width the screen's own icons take at the bar's right end (KIT_BAR_TARGET per icon; 0 at first). */
void nav_header_set_right(lv_obj_t *header, int32_t right_w);
/* Which of the bar's two labels show (both at first). A screen that puts its own control in the
 * bar leaves them out: Search's field takes the bar, so it shows the chevron alone, and its title
 * ("Search") is kept, unshown, for the next page's back label. */
void nav_header_set_labels(lv_obj_t *header, bool title, bool back_label);
/* Shows the hairline while lv_obj_get_scroll_y(scroller) > 0. One scroller per header: another
 * call replaces it, NULL stops tracking. */
void nav_header_track(lv_obj_t *header, lv_obj_t *scroller);
/* The page has a large title in its scrolling content (spec 6.3): the bar's small title is left
 * out while the tracked scroller is less than 64 px down and shows from 64 on, and the back
 * label's room follows. With no tracked scroller the small title stays out. Off at first. */
void nav_header_set_large_title(lv_obj_t *header, bool large);
/* The scroll from which the small title shows, for a large title lower on the page (0: 64, as at first). */
void nav_header_set_large_title_at(lv_obj_t *header, int32_t y);
/* The hairline waits until the tracked scroller is past y (0, as at first: it shows at any scroll). */
void nav_header_set_line_at(lv_obj_t *header, int32_t y);
/* The bar over a picture, its title and back and (right) its icons: light or dark whatever the appearance (INK_PAGE,
 * the theme's, at first). An icon added later takes it at the next change. */
void nav_header_set_ink(lv_obj_t *header, style_ink_t ink, style_ink_t right);
/* Over a backdrop (the album and artist pages'): the bar, which has no background of its own, lets it show, and the
 * back chevron and label and the screen's icons in the bar take ROLE_TEXT instead of the accent (ROLE_HEADER); the
 * scrolled hairline as ever. Off at first. A screen that colours an icon itself (a favourite's heart) paints it again
 * after, in nav_header_icon_role. */
void nav_header_set_clear(lv_obj_t *header, bool clear);
/* The role the bar's icons take now: ROLE_TEXT while clear, else ROLE_HEADER. */
role_t nav_header_icon_role(lv_obj_t *header);
/* Replaces the title (rows_header_title). */
void nav_header_set_title(lv_obj_t *header, const char *title);
/* What the bar shows in the title's place, until the next nav_header_set_title: the page's name, on the next page's Back,
 * stays the title. */
void nav_header_show_as(lv_obj_t *header, const char *text);
/* The title in full, as set (the label may show it cut to "..."); "" for anything that is not a
 * header. At most NAV_TITLE_MAX - 1 bytes. */
const char *nav_header_title(lv_obj_t *header);

#endif
