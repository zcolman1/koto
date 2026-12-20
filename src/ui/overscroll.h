#ifndef R1_UI_OVERSCROLL_H
#define R1_UI_OVERSCROLL_H

#include <stdbool.h>

#include "lvgl.h"

/* The end of a list (any object with LV_OBJ_FLAG_SCROLL_ELASTIC and no snapping): a drag past it stretches, harder
 * the further it goes; a flick that reaches it runs on past it as far as its speed takes it and springs back; a list
 * left past it springs back at the release. */

/* On a list whose top is a sheet's swipe down: a drag does not stretch it at the top (the sheet moves instead). A
 * flick still runs past it. */
#define OVERSCROLL_FLAG_NO_TOP_PULL LV_OBJ_FLAG_USER_3

/* Takes over LVGL's elastic edges for every list; the pointer is the one touch.c reads. */
void overscroll_install(lv_indev_t *pointer);

/* Each reading of the pointer, before LVGL takes it (touch.c). */
void overscroll_touch(bool pressed);

/* The list springing back on its own (no flick of LVGL's moving it), or NULL: a press on it only stops it. */
lv_obj_t *overscroll_settling(void);

/* The stretch: a pull of `pull` px past the edge shows as this much, never `dim` (the view's height). */
float overscroll_band(float pull, float dim);
/* Its inverse: the pull that shows `shown`. */
float overscroll_unband(float shown, float dim);
/* The spring past the edge, t ms after it was at o0 px moving outward at v0 px/ms: how far out it is (below 0: it
 * went back in); *v its outward speed then. */
float overscroll_spring(float o0, float v0, float t_ms, float *v);

#endif
