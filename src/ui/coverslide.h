/* Now Playing's cover under a sideways swipe: it follows the finger, with the cover of the track that way beside it,
 * and on a skip that one slides in to its place. The page's own cover box moves; the neighbour's is made here.
 * Nothing else of the page changes meanwhile: the owner holds the new track's background and cover (both stalls on the
 * R1) until settle is called, and then draws them and calls coverslide_rest, all in one frame. */
#ifndef R1_UI_COVERSLIDE_H
#define R1_UI_COVERSLIDE_H

#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"
#include "src/ui/pxscale.h"

#define COVERSLIDE_GAP 40 /* between the two: the page's margin, so at rest the neighbour is just out of sight */

typedef struct {
	lv_obj_t *box, *img; /* the page's cover: the box moves, the image draws dsc */
	lv_image_dsc_t *dsc;
	uint16_t **px;       /* dsc's pixels, tinted, the corners rounded; changed by coverslide_begin after a skip */
	bool *ok;            /* they hold a cover (else the box is a placeholder) */
	const uint16_t *raw; /* the same cover as read: neither tinted nor rounded */
	int32_t x, size, radius; /* the box's x at rest */
	pxscale_bg_fn behind; /* what is behind the page at (x, y) from the box's place at rest */
	void (*moved)(int32_t dist); /* the cover is dist px from its place */
	void (*settle)(void); /* the last move is over (a skip's, or the way back) */
} coverslide_cfg_t;

/* The neighbour: a cover's key ("" for none: a placeholder, with the radio icon for a station). */
typedef struct {
	char key[17];
	bool station;
	const uint16_t *raw; /* its pixels as read, when at hand (the cover now: the same album); else NULL */
} coverslide_next_t;

void coverslide_init(const coverslide_cfg_t *);
/* A swipe locked, dir +1 (the finger goes right: the neighbour is on the left) or -1. next NULL: nothing that way, the
 * cover gives a little and comes back. After a skip that has not been settled its neighbour is taken as the page's cover
 * first: true, and *px holds another cover than the page's track. */
bool coverslide_begin(int dir, const coverslide_next_t *next);
void coverslide_drag(int32_t dx); /* from the press, along dir, >= 0 */
void coverslide_release(bool skipped);
bool coverslide_busy(void); /* from begin to rest */
bool coverslide_moving(void); /* a finger has it, or it is gliding */
void coverslide_art_ready(void); /* a thumbnail came in: the neighbour's, perhaps */
/* The page's cover in its place, the neighbour gone, at once; corners: round its corners for its place (false when the
 * caller draws the cover again next). */
void coverslide_rest(bool corners);
void coverslide_free(void); /* the page is closed: the neighbour's pixels go */

#endif
