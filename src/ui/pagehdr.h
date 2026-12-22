/* The detail pages' header (PAGEHDR_* in mosaic.h): in a list's header, the picture at the left, the name and the
 * lines beside it, a row of buttons under the picture and a hairline at the header's foot. Over the page's backdrop
 * (pagebg.h) the bar goes clear, the picture's corners are rounded into the backdrop, the hairline reads over it (or
 * is left out at Cover colour's edge) and the list's rows are told what they lie over.
 *
 * The playlist page, the Spotify and TIDAL list pages and the podcast show page are made with it: one size, one
 * place for each part and one set of buttons, so a change to one is a change to all of them. (An album's page has its
 * own layouts, albumhdr.h; the artist page has the same geometry, by hand.) */
#ifndef R1_UI_PAGEHDR_H
#define R1_UI_PAGEHDR_H

#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"
#include "src/ui/kit.h"
#include "src/ui/mosaic.h"
#include "src/ui/pagebg.h"
#include "src/ui/style.h"
#include "src/ui/vlist.h"

/* The header's backdrop fades out at its hairline. */
#define PAGEHDR_FADE_Y (PAGEBG_LIST_Y + PAGEHDR_LINE_Y)

typedef struct {
	lv_obj_t *bar;  /* the page's top bar (nav_header): clear over the backdrop, its title the name's */
	vlist_t *list;  /* the list whose header this is */
	lv_obj_t *box;  /* in vlist_header(list): the parent of everything below */
	lv_obj_t *art;  /* a mosaic shown at PAGEHDR_ART: a cover, four, or Favourites' heart; the page binds it */
	lv_obj_t *name; /* type_title, up to two lines, at the top of the text column */
	lv_obj_t *line; /* the hairline at the header's foot */
	uint32_t behind; /* the rows' backdrop colour (rows_set_over_backdrop) as last set */
	char key[17];    /* the cover color is of (pagehdr_cover_known) */
	uint32_t color;
} pagehdr_t;

/* The picture, the name and the hairline in list's header (PAGEHDR_H tall: the list is made with it). */
void pagehdr_create(pagehdr_t *h, lv_obj_t *bar, vlist_t *list);
/* A line of the text column (empty, `lines` of font tall); pagehdr_set_name places the first under the name. */
lv_obj_t *pagehdr_label(pagehdr_t *h, const lv_font_t *font, role_t role, int lines);
/* The name, on one line or two, the bar's title taking its place once it has scrolled away, and `below` (the line
 * under it) 6 px under it. Returns the y it gave `below`, for the lines after it. */
int32_t pagehdr_set_name(pagehdr_t *h, const char *text, lv_obj_t *below);

/* A button of the row under the picture (kit_button: 64 tall, the accent for the primary), its text cut with "..."
 * where a language's is too long. pagehdr_place_buttons sizes it. */
lv_obj_t *pagehdr_button(pagehdr_t *h, kit_button_t kind, const char *glyph, const char *text, lv_event_cb_t cb,
	void *ud);
/* A bare round icon at the row's right end, a KIT_BUTTON_H target: a save or a subscription. A press dims it. */
lv_obj_t *pagehdr_circle(pagehdr_t *h, lv_event_cb_t cb, void *ud);
/* The circle's icon: a plus, or a filled tick in `on` (the accent, Spotify's green) once done. */
void pagehdr_circle_set(lv_obj_t *circle, bool done, role_t on);
/* Lays the row out: the buttons shown among first and second (either may be NULL) side by side, 16 apart, over the
 * width that the circle (NULL, or hidden: none) leaves. */
void pagehdr_place_buttons(lv_obj_t *first, lv_obj_t *second, lv_obj_t *circle);

/* Whether the cover's colour is known, reading the cover's thumbnail now if its file is there (so a page opened again
 * has its backdrop in its first frame); its colour then in h->color. False while it is on its way or there is none. */
bool pagehdr_cover_known(pagehdr_t *h, const char *cover);
/* What follows a pagebg_view_bind (over: what it returned): the bar clear or not, the picture's corners against the
 * backdrop (call it before binding the picture again: the mosaic takes the colour at its next bind, then bind, then
 * pagehdr_over_end), the hairline over it (shown only when line, and not at Cover colour's edge) and the rows
 * rebound when what they lie over changed. */
void pagehdr_over_begin(pagehdr_t *h, const pagebg_view_t *bg, bool over);
void pagehdr_over_end(pagehdr_t *h, const pagebg_view_t *bg, bool line);

#endif
