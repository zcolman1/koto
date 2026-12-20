/* Albums' Cover Flow view: the covers (flowdraw.h) stacked down the screen under a vertical drag, the centred album's
 * title and artist under them, and a fast-scroll bar where the page's A-Z strip is not (a sideways swipe is the page's,
 * as on a list). It owns its covers' memory (about 5 MB) and lets it go a minute after it was last in view. */
#ifndef R1_UI_COVERFLOW_H
#define R1_UI_COVERFLOW_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "lvgl.h"
#include "src/library/library.h"

typedef struct {
	bool (*album)(size_t index, lib_album_t *out);
	void (*open)(size_t index);       /* a tap on the centred cover */
	void (*menu)(size_t index);       /* a hold on it */
	void (*label)(size_t index, char *buf, size_t cap); /* bubble text while dragging the scroll bar; may be NULL */
} coverflow_ops_t;

/* One view, filling body (rows_body). ops must outlive it. */
void coverflow_create(lv_obj_t *body, const coverflow_ops_t *ops);
/* The list is another one or changed: n albums now. The centre stays, clamped. */
void coverflow_set_count(size_t n);
/* Back in view: restore the stage if its covers were let go. */
void coverflow_show(void);
/* Centres index at once, with its cover in the first frame. */
void coverflow_scroll_to(size_t index);
/* The centred album, or the one a fling is heading for. */
size_t coverflow_index(void);
/* The page's A-Z strip shows over the covers' right edge (a sort it can jump): no fast-scroll bar then. */
void coverflow_set_letters(bool on);
void coverflow_art_ready(void);
/* A press at the screen point is the fast-scroll bar's drag, not a page swipe. */
bool coverflow_owns_touch(int32_t x, int32_t y);
/* The centred cover's screen rect while Cover Flow is in view (for a hero morph into an album page). */
bool coverflow_center_area(lv_area_t *out);
/* Hides or restores the centred cover in the stage (used while snapshotting Cover Flow for a hero morph). */
void coverflow_set_center_hidden(bool hidden);
/* The mini player's place came or went (kit_content_bottom): the stage and labels take the room there is. */
void coverflow_place_changed(void);

#endif
