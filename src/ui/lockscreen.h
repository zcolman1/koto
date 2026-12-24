/* The lock screen (spec 6c): over everything on the screen but the status bar (the top layer's sheets and toast
 * are over it), shown at screen off, a swipe up unlocks. */
#ifndef R1_UI_LOCKSCREEN_H
#define R1_UI_LOCKSCREEN_H

#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"
#include "src/ui/locklogic.h"
#include "src/ui/npprof.h"
#include "src/ui/ui.h"

void lockscreen_create(lv_obj_t *parent); /* the active screen, after the Control Panel; hidden */
void lockscreen_raise(void);              /* at screen off: when lock.on, closes the sheet and panel, shows */
bool lockscreen_is_up(void);
void lockscreen_dismiss(void);            /* gone at once, with no slide (a button opened a page) */
/* The row under its last (a swipe up lifts it), or -1 while it is not up: nav cuts redraws there, so that nothing under
 * it is drawn above. */
int32_t lockscreen_opaque_bottom(void);
void lockscreen_preview(void);                                       /* Settings: shows now; a swipe up returns */
/* Customise (lockcustom): the lock slides down with a box over it for the controls, and one in it (*head) where they have
 * its top; NULL when it is up already. It has no swipe then. closed: it begins to go (lockscreen_edit_close, or the
 * screen went off), and nothing of the controls may act from there. */
lv_obj_t *lockscreen_edit(lv_obj_t **head, void (*closed)(void));
/* It shows these in place of the saved ones, at the next frame however often it is called. draft: a slider moves, and
 * the background is a quick one until a call without. */
void lockscreen_edit_look(const lock_prefs_t *p, const np_look_t *l, bool draft);
void lockscreen_edit_close(void); /* up and away */
bool lockscreen_has_cover(void);  /* what it shows has one: with none it is the big clock, whatever the layout */
void lockscreen_lock_now(void); /* the Control Panel's Lock tile: shows now whatever lock.on (a one-off lock) */
bool lockscreen_touch(bool pressed, int32_t x, int32_t y, uint32_t now); /* nav.c routes touches first */
/* Something over the lock (the power page) has the touch from here: a drag of the lock goes back. */
void lockscreen_let_go(void);
void lockscreen_refresh(void);                                       /* prefs or now-playing changed */
/* What it shows, as ui.c hears it (ui_now_playing, ui_position, ui_status_time: "" while the clock is not set or
 * hidden, and then the lock shows no clock or date). */
void lockscreen_now_playing(const ui_np_t *np);
void lockscreen_position(uint64_t ms);
void lockscreen_time(const char *text);
void lockscreen_release_backdrop(void); /* lock.on switched off: the 768 KB blurred cover goes (rebuilt at a raise) */
lv_obj_t *lockscreen_root(void); /* for the host check's dump */
bool lockscreen_backdrop_shown(void); /* the blurred cover is built and shows (the host check's `lockbd`) */

#endif
