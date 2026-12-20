/* The fast-scroll bar: a draggable thumb in a column at the right edge of a long list, with a bubble beside
 * the finger. vlist owns it (vlist_set_fastscroll); pages never make one. The Settings switch reads and sets
 * the pref here. */
#ifndef R1_UI_FASTSCROLL_H
#define R1_UI_FASTSCROLL_H

#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"

/* Pref ui.fastscroll: "fade" (the default) a thin bar over the rows that shows while the list scrolls, "1" (and
 * anything else) the thin bar on a rail, always shown, the rows clear of it. There is no Off: "0", saved when
 * there was, reads as Fading. */
typedef enum { FASTSCROLL_FADING, FASTSCROLL_COLUMN, FASTSCROLL_MODE_COUNT } fastscroll_mode_t;
/* English, TR_MARKed: the caller tr()s them. */
extern const char *const fastscroll_mode_names[FASTSCROLL_MODE_COUNT];
fastscroll_mode_t fastscroll_mode(void);
bool fastscroll_set_mode(fastscroll_mode_t);

typedef struct fastscroll fastscroll_t;
/* What a drag call is: a press's first reading, a later one, its release or press-lost (y where the finger left),
 * or a press dropped by lv_indev_reset (y meaningless: nothing to move to). */
typedef enum { FASTSCROLL_PRESS, FASTSCROLL_MOVE, FASTSCROLL_RELEASE, FASTSCROLL_CANCEL } fastscroll_phase_t;
/* A column AZSTRIP_W wide at parent's right edge, from its top to kit_content_bottom(), hidden. drag(ud, y, phase):
 * y in the column's track (0..track_h, or up to 8 px past either end, the column's own). Freed with its object. */
fastscroll_t *fastscroll_create(lv_obj_t *parent, void (*drag)(void *ud, int32_t y, fastscroll_phase_t phase),
				void *ud);
lv_obj_t *fastscroll_obj(fastscroll_t *);
/* Places the column again for the parent's size and screen place now (create placed it once): to_bottom runs it
 * to the parent's bottom (no mini player under the list) instead of kit_content_bottom(). */
void fastscroll_layout(fastscroll_t *, bool to_bottom);
int32_t fastscroll_track_h(fastscroll_t *); /* column height minus 8 px top and bottom */
/* Hidden while pressed, the press is over: no more drag calls for it, not even the release's. */
void fastscroll_set_shown(fastscroll_t *, bool);
/* A frame is drawn soon, even when nothing else changed: its refresh start applies a pending finger y. */
void fastscroll_request_frame(fastscroll_t *);
/* The thumb's place in the track (fs_thumb's y and len). */
void fastscroll_set_thumb(fastscroll_t *, int32_t y, int32_t len);
void fastscroll_set_bubble(fastscroll_t *, const char *text); /* NULL hides it */
/* An overlay floats over the rows (no column of its own); pill draws the strip's track behind the thumb (the
 * covers'); autohide fades it 1.5 s after a scroll. */
void fastscroll_set_overlay(fastscroll_t *, bool overlay, bool pill, bool autohide);
/* How the bar draws: a 16 px thumb in the column's middle (the covers', on their pill), or a thin thumb at the
 * screen's edge, alone (Fading) or on a faint rail (Column). Held, either thumb widens. */
typedef enum { FASTSCROLL_LOOK_PILL, FASTSCROLL_LOOK_THIN, FASTSCROLL_LOOK_RAIL } fastscroll_look_t;
void fastscroll_set_look(fastscroll_t *, fastscroll_look_t);
void fastscroll_reveal(fastscroll_t *); /* an overlay's scroll: show, restart the idle wait */
void fastscroll_hide_now(fastscroll_t *); /* an autohiding overlay, now, no fade */

#endif
