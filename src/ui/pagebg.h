/* The backdrop of the album and artist pages: one of Now Playing's six looks (prefs ui.pages) at its default
 * settings, over the whole page or only the header (ui.pages_reach). Two buffers (the page shown and the one it
 * slides from or to), each painted from a cover. */
#ifndef PAGEBG_HEADER_H
#define PAGEBG_HEADER_H

#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"
#include "src/ui/nplogic.h"
#include "src/ui/palette.h"
#include "src/ui/style.h"

#define PAGEBG_W 480
#define PAGEBG_H 800            /* screen rows: row 0 is the status bar's top */
#define PAGEBG_FADE_LEN 176     /* header reach, cover looks: rows over which it fades out, ending at fade_y */
#define PAGEBG_DARKEN_FROM 240  /* whole page, cover looks: from this row ... */
#define PAGEBG_DARKEN_PCT 35    /* ... mixed toward bg linearly, this much at row 799 */
#define PAGEBG_GRAD_END 560     /* whole page, Gradient: where its ramp reaches bg (header: fade_y) */
#define PAGEBG_LIST_Y 122       /* a page list's top (under the status bar and the top bar) in its rows at scroll 0 */

typedef enum { PAGEBG_REACH_PAGE, PAGEBG_REACH_HEADER, PAGEBG_REACH_COUNT } pagebg_reach_t;

np_bg_t pagebg_bg_parse(const char *s);            /* NULL/unknown: NP_BG_GRADIENT */
pagebg_reach_t pagebg_reach_parse(const char *s);  /* "page": PAGE, else HEADER */
const char *pagebg_reach_name(pagebg_reach_t r);   /* "page", "header" */
const char *pagebg_reach_label(pagebg_reach_t r);  /* "Whole page", "Header": English, the caller tr()s it */
np_bg_t pagebg_bg(void);                           /* prefs ui.pages */
pagebg_reach_t pagebg_reach(void);                 /* prefs ui.pages_reach */

/* Playlist settings inherit each album choice until explicitly picked. */
np_bg_t pagebg_playlist_bg(void);
pagebg_reach_t pagebg_playlist_reach(void);

/* Pure. Paints PAGEBG_W x PAGEBG_H into dst for look bg at Now Playing's default settings (np_sets[i].def), from
 * thumb160 (160 x 160 RGB565, NULL when not loaded) or the cover's dominant colour, bg_rgb being the page colour
 * (ROLE_BG) of appearance a. Cover looks without thumb160 paint Cover colour's flat tint (np_page_tint) instead.
 * Cover looks: HEADER mixes rows fade_y - PAGEBG_FADE_LEN .. fade_y to bg_rgb, every row from fade_y bg_rgb; PAGE
 * darkens as above. Cover colour: the tint, solid; HEADER ends sharp at fade_y, bg_rgb from it. Gradient: the full tint at row 0 ramping to bg_rgb at fade_y (HEADER) or PAGEBG_GRAD_END (PAGE), bg_rgb
 * after. Every mix is a fine fraction a row, made before the dither, so it does not band. False (dst untouched) for
 * NP_BG_PLAIN, or no thumb160 and dominant 0. No night tint. What a build makes (without its night tint),
 * each pixel worked out. */
bool pagebg_paint(uint16_t *dst, np_bg_t bg, pagebg_reach_t reach, int fade_y, const uint16_t *thumb160,
	uint32_t dominant, uint32_t bg_rgb, appearance_t a);

/* Pure. Of rows y0..y1 (exclusive) of a PAGEBG_W wide RGB565 buffer: the mean colour (0xRRGGBB, each channel's
 * average of the 8-bit levels; 0 for no rows) and the WCAG luminance of the brightest pixel (0..1). In integers, one
 * conversion at the end. */
void pagebg_measure(const uint16_t *px, int y0, int y1, uint32_t *mean, double *max_lum);

/* Whether a page with this cover key ("" none) and dominant colour has a backdrop under the current prefs: the look is
 * not Plain, and there is something to paint (a cover for the cover looks, else its colour). */
bool pagebg_will(const char *cover_key, uint32_t dominant);
/* The look chosen is made from the cover (blur, duotone, mesh): the one a press begins (pagebg_prepare). */
bool pagebg_cover_look(void);

/* The backdrop's buffers: two, so the page a slide brings has its own while the one it leaves still shows its. Each is
 * built whole before the page that shows it is drawn: a colour's look (each row one colour) at once; a cover's look
 * (blur, mesh, duotone) from the cover's 160 px thumbnail, started when a finger presses the row that opens the page
 * (pagebg_prepare) and finished in the page's show. A buffer goes once no page has it and no press builds it. */

/* At LV_EVENT_PRESSED of a row or tile that opens an album or artist page: the backdrop that page will show (its cover
 * key, dominant colour and fade row) starts building, its thumbnail asked for, at most 4 ms a refresh while the finger
 * stays down. A press that becomes a scroll or a page's drag, or ends without a page bound to it, stops it, and its
 * buffer goes. Nothing for a colour's look (built in the show, quickly), a page that has it already, or no cover. */
void pagebg_prepare(const char *cover_key, uint32_t dominant, int fade_y);
/* The poster: the cover itself over the backdrop, PAGEBG_W square from the screen's top (from its 400 px thumbnail), as
 * it is down to a little above title_y (the title's first row on the screen), fading from there into the look below.
 * Always the header's reach, scrolling with the list; a Plain look has Gradient's under it. Without the thumbnail, the
 * look alone. */
void pagebg_prepare_poster(const char *cover_key, uint32_t dominant, int fade_y, int title_y);
/* The wall: a poster made of several covers in place of one, PAGEBG_WALL_SIDE to a row, each at its 160 px thumbnail's own
 * size: the middle row whole, the top one cut by the screen's edge and the last fading under the page's name. It is shaded a little toward the page's colour behind the bars, and what it fades into
 * is the look of the wall itself. */
#define PAGEBG_WALL_SIDE 3
#define PAGEBG_WALL (PAGEBG_WALL_SIDE * PAGEBG_WALL_SIDE)
typedef struct {
	char cover[PAGEBG_WALL][17]; /* the cover keys, the first n */
	uint8_t n;
	uint16_t in; /* bit k: cover k's thumbnail can be read; another's tiles are left flat until it can */
} pagebg_wall_t;
/* The cover (of n) that a cell of the wall shows, row by row: in order from the middle row's first cell, then the last row
 * and the top one, and again from the first where there are fewer than cells, never beside or under itself when there are two or more. */
size_t pagebg_wall_cell(size_t cell, size_t n);
/* A press's build is under way, or done and not yet taken by a page. */
bool pagebg_preparing(void);
/* For tests: one slice of the press's build, without its refresh's pointer check (false when nothing is left). */
bool pagebg_prepare_step(void);
/* Where a build gets the cover's 160 px thumbnail (thumbs by default). now false (a press): IN when px has it, COMING
 * while it loads, NONE when it never will. now true (a page's show, once COMING was said): read now, IN or NONE. */
typedef enum { PAGEBG_THUMB_NONE, PAGEBG_THUMB_COMING, PAGEBG_THUMB_IN } pagebg_thumb_t;
extern pagebg_thumb_t (*pagebg_thumb_fn)(const char *key, int size, uint16_t *px, bool now);
/* A buffer (or a build's thumbnail and paint) is allocated: for the host checks' `pagebg` line. */
bool pagebg_held(void);
/* No page slides, no press builds and no check for unwanted buffers is to come: what the page shows is its backdrop
 * as it stays (for the host checks' `await pagebg`). */
bool pagebg_settled(void);

/* A page's view of a buffer: an lv_image as its root's first child (behind its bar and list), 480 x 750, showing rows
 * 50..799, and the status bar's 480 x 50 slice above it (statusbar_set_page_image). Whole page: both fixed while the
 * list scrolls, and the mini player's top corners over the backdrop (minibar_set_page_behind). Header: both follow the
 * list's scroll (the image at y -scroll, the bar rows scroll .. scroll + 49) until everything in view is past fade_y,
 * the page colour, when the image hides and the bar has its own colour. The album and the artist page each have one. */
typedef struct pagebg_view {
	lv_obj_t *img;
	lv_image_dsc_t page, bar;
	const uint16_t *px; /* the buffer shown; NULL none (plain) */
	bool will;          /* the page has a backdrop: what lies over it takes its colours */
	pagebg_reach_t reach;
	int fade_y;
	int32_t scroll;  /* the list's, at the last bind or scroll */
	uint32_t mean;   /* the shown buffer's average of rows 50..fade (or 50..799), never 0; 0 none */
	bool edge;       /* the frame is one flat colour ending sharp at fade_y (pagebg_view_edge) */
	uint32_t serial; /* the build the image shows */
	int slot;        /* the buffer the page has, -1 none */
	style_ink_t ink, ink_right; /* the status bar's over it: the time's end, and the battery's */
	struct pagebg_view *next; /* every view made, listed */
} pagebg_view_t;
void pagebg_view_create(pagebg_view_t *v, lv_obj_t *root);
/* The page's backdrop for the cover key and dominant colour, placed for scroll (the list's offset), in place when this
 * returns: built now if the buffer the page has (or a press built) is not it, finished if a press began it, nothing
 * if a buffer holds it already (a page's again, or the other page's for the same cover). Logs "pagebg: built in N ms
 * (P ms on press, S ms at show)" once a build is shown. True when the page has one (pagebg_will, and something could
 * be painted). False: a plain page, the image hidden and the status bar back to its colour. */
bool pagebg_view_bind(pagebg_view_t *v, const char *cover_key, uint32_t dominant, int fade_y, int32_t scroll);
bool pagebg_view_bind_playlist(pagebg_view_t *v, const char *cover_key, uint32_t dominant, int fade_y, int32_t scroll);
bool pagebg_view_bind_poster(pagebg_view_t *v, const char *cover_key, uint32_t dominant, int fade_y, int title_y,
	int32_t scroll);
/* The wall's (one cover alone: its poster, shaded the same), gone into the look below by row end_y; the look is the playlist pages'. */
bool pagebg_view_bind_wall(pagebg_view_t *v, const pagebg_wall_t *wall, uint32_t dominant, int fade_y, int title_y,
	int end_y, int32_t scroll);
/* The ink that reads over screen rows y0..y1 of a poster as it is scrolled now, at one of the places the bars have text
 * (was: the ink there so far, kept in a close call); INK_PAGE for any other view. The status bar's the view sets
 * itself. */
typedef enum { PAGEBG_INK_LEFT, PAGEBG_INK_RIGHT, PAGEBG_INK_CORNER, PAGEBG_INKS } pagebg_ink_t;
style_ink_t pagebg_view_ink(const pagebg_view_t *v, pagebg_ink_t at, int y0, int y1, style_ink_t was);
/* The list scrolled: the header reach's image and slice follow it (nothing for the whole page or none). */
void pagebg_view_scroll(pagebg_view_t *v, int32_t scroll);
/* The shown frame is one flat colour ending sharp at fade_y (Cover colour on the header, or a cover look without its
 * thumbnail): the edge is the header's end, and the page leaves its hairline there out. */
bool pagebg_view_edge(const pagebg_view_t *v);
/* What the page's rows are over (rows_set_over_backdrop): over the whole page reach, the backdrop's mean; else 0. */
uint32_t pagebg_view_behind(const pagebg_view_t *v);
/* Text over the backdrop: the cover's tint against the brightest of the frame (backdrop_tint_over); 0 while shown
 * without a thumbnail or not shown, else 0xRRGGBB with bit 24 set (mask it off). */
uint32_t pagebg_view_tint(const pagebg_view_t *v);
/* The page is left (its hide): the image hides and the page lets go of its buffer, which goes once the page change
 * is over unless the next page has it too. The status bar's slice and the mini player's corners are nav's to drop. */
void pagebg_view_hide(pagebg_view_t *v);

#endif
