/* The 160 px picture of the compact album-style headers (spec 7.5): a 2 x 2 mosaic of album
 * covers, or Favourites' heart chip. Each tile is a rows.h art, so its pixels follow the rules
 * there: cover thumbnails come from the loader, corners are baked, and a page binds again on an
 * appearance switch and when thumbnails arrive. */
#ifndef R1_UI_MOSAIC_H
#define R1_UI_MOSAIC_H

#include <stddef.h>

#include "lvgl.h"
#include "src/library/library.h"
#include "src/ui/style.h"

#define MOSAIC_SIZE 160

/* The compact header the album, artist and playlist pages share, in the list's header (the
 * list's first MOSAIC_HEADER_H px): the picture at x 24, y MOSAIC_TOP; the text beside it from
 * MOSAIC_TEXT_X; the pair of 208 px buttons at x 24 and 248, y MOSAIC_BUTTONS_Y. */
#define MOSAIC_HEADER_H 264
/* A header closed off from its tracks by a hairline at its foot (a playlist): the buttons MOSAIC_LINED_GAP below
 * the picture and the line as far below the buttons, at the header's last pixel. */
#define MOSAIC_LINED_GAP 20
#define MOSAIC_LINED_BUTTONS_Y (MOSAIC_TOP + MOSAIC_SIZE + MOSAIC_LINED_GAP)
#define MOSAIC_LINED_LINE_Y (MOSAIC_LINED_BUTTONS_Y + KIT_BUTTON_H + MOSAIC_LINED_GAP)
#define MOSAIC_LINED_H (MOSAIC_LINED_LINE_Y + 1)
#define MOSAIC_TOP 8
#define MOSAIC_TEXT_X 204
#define MOSAIC_TEXT_W 252
#define MOSAIC_BUTTONS_Y 184
#define MOSAIC_BUTTON_W 208
#define MOSAIC_BUTTON2_X 248
#define MOSAIC_COVERS 4 /* the albums a mosaic shows */

/* The detail pages' header (the album page's Compact layout, the artist page, and pagehdr.h's playlist, Spotify and
 * TIDAL list and podcast show pages): a 192 px picture (scaled once from the 220 px thumbnail), the text column beside
 * it, the buttons PAGEHDR_GAP under the picture and the hairline as far under them, at the header's last pixel. */
#define PAGEHDR_ART 192
#define PAGEHDR_ART_THUMB 220
#define PAGEHDR_TEXT_X 236
#define PAGEHDR_TEXT_W 220
#define PAGEHDR_GAP 20
#define PAGEHDR_BUTTONS_Y (MOSAIC_TOP + PAGEHDR_ART + PAGEHDR_GAP)
#define PAGEHDR_LINE_Y (PAGEHDR_BUTTONS_Y + KIT_BUTTON_H + PAGEHDR_GAP)
#define PAGEHDR_H (PAGEHDR_LINE_Y + 1)

/* A label of the header's text column: MOSAIC_TEXT_W wide and `lines` of font tall, at y, cut
 * with "..." where it does not fit. Empty until set. */
lv_obj_t *mosaic_header_label(lv_obj_t *parent, const lv_font_t *font, role_t role, int y, int lines);
/* The same for the PAGEHDR_ column: at PAGEHDR_TEXT_X, PAGEHDR_TEXT_W wide. */
lv_obj_t *mosaic_page_label(lv_obj_t *parent, const lv_font_t *font, role_t role, int y, int lines);
/* Sets the name (a label made at y MOSAIC_TOP) to text, sized to its lines (one, or two where it
 * wraps; longer is cut, measured against the label's own width), and moves `below` (the line under it) to 6 px under the name's last
 * line, so a short name leaves no gap. Returns the y it gave `below`, for a line that follows it
 * (the laid-out y of `below` is stale until the next layout pass). */
int32_t mosaic_header_name(lv_obj_t *name, lv_obj_t *below, const char *text);
/* The same, up to `lines` lines instead of two. */
int32_t mosaic_header_name_lines(lv_obj_t *name, lv_obj_t *below, const char *text, int lines);

/* The album a mosaic's cell shows, for cell 0..3 (row by row) over n >= 2 albums: two albums
 * alternate (0, 1, 1, 0), more fill in order and the fifth on are not shown (n counts at most 4). */
size_t mosaic_cell(size_t cell, size_t n);
/* MOSAIC_SIZE square, empty (a flat ROLE_PRESSED square) until mosaic_bind; only its outer
 * corners are rounded (10). Position it with lv_obj_set_pos. */
lv_obj_t *mosaic_create(lv_obj_t *parent);
/* The same at size px (a thumbnail size, as rows_art_create takes), for a list row. */
lv_obj_t *mosaic_create_sized(lv_obj_t *parent, int size);
/* The same shown at size px, its tiles scaled from a thumb px thumbnail (thumb a thumbnail size, >= size). */
lv_obj_t *mosaic_create_shown(lv_obj_t *parent, int thumb, int size);
/* Shows albums[0..n): none is the flat square, one its whole cover, two or more the four tiles of
 * mosaic_cell, each scaled once from the mosaic's size of thumbnail. Cheap to repeat. */
void mosaic_bind(lv_obj_t *m, const lib_album_t *albums, size_t n);
/* The colour (0xRRGGBB, as shown) the tiles' outer corners are rounded against, a backdrop's average; 0 the page's
 * ROLE_BG again. From the next mosaic_bind. */
void mosaic_set_bg_rgb(lv_obj_t *m, uint32_t rgb);
/* Each shown tile's corners rounded again against the frame behind it, the mosaic's top-left at (x, y) of it
 * (rows_art_round_over). After mosaic_bind. */
void mosaic_round_over(lv_obj_t *m, const uint16_t *frame, int stride, int h, int x, int y);
/* Favourites: a ROLE_SURFACE square (corners 10) with a ROLE_HEART heart, until the next mosaic_bind. */
void mosaic_heart(lv_obj_t *m);

#endif
