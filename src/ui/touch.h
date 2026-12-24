/* The pointer's raw readings, as LVGL reads them: one listener sees every
 * reading (pressed or not) before LVGL processes it. */
#ifndef R1_UI_TOUCH_H
#define R1_UI_TOUCH_H

#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"

/* An object with this flag (or inside one) keeps its press while the finger moves: it takes
 * drags of its own (the seek bar, the A-Z strip). Rollers keep theirs without it. */
#define TOUCH_FLAG_DRAGS LV_OBJ_FLAG_USER_4

/* A drag of obj's own (the fast-scroll bar, the A-Z strip) is read as each frame begins, as a scroll's is
 * (display_set_frame_read): its moves are drawn a frame sooner. Not for keys or other taps: their lift would
 * then come at a fixed point of a frame, which can make the slide it starts late. */
void touch_set_read_at_frame(lv_obj_t *obj);
/* The same for a gesture built on the listener (a page's swipe, a sheet's or the Control Panel's pull, Now Playing's
 * slide): true once it has taken the touch (its SWIPE_BEGIN, its lock), not at the press, since it may still be a tap;
 * false when it lets go. One flag, not a count: one finger makes one gesture, so whoever has the touch sets it, setting it
 * twice is as once, and a gesture that gives up before the lift clears it. The lift (after the listener has seen it) and the
 * next press clear it too, so a path that forgets to cannot leave it on. Nothing on the host, whose mouse is not read so. */
void touch_set_gesture_active(bool active);
bool touch_is_gesture_active(void);
/* display_set_frame_read's answer: a gesture is active, or obj (NULL: a gesture dropped LVGL's press), or one of its
 * parents, was given touch_set_read_at_frame. */
bool touch_reads_at_frame(lv_obj_t *obj);

/* Wraps the pointer's read_cb: the original callback reads, the listener sees
 * the reading, and LVGL gets it unchanged. Call once; NULL is ignored.
 * It also drops a press that moves like a scroll where nothing scrolls (touch.c): such a press
 * would otherwise click on release, or long-press if held. A release far from its press does
 * not click either. */
void touch_install(lv_indev_t *pointer);
/* Called from inside the pointer's read, with lv_tick_get() as now. NULL: none. */
void touch_set_listener(void (*fn)(bool pressed, int32_t x, int32_t y, uint32_t now, void *ud), void *ud);
/* A second slot that only reports activity (the device duties' screen timeout):
 * called from inside the pointer's read for every pressed reading. NULL: none. */
void touch_set_activity(void (*fn)(void));
bool touch_is_down(void); /* a finger is on the screen, by the last reading */
/* LVGL drops the press of a finger that is down, so nothing under it clicks, for something that comes up over it. Also
 * outside a pointer read (a key brought it up). */
void touch_drop_press(void);
/* How long no finger has been on the screen, in ms: 0 while one is (a pointer never pressed: since the tick's start). */
uint32_t touch_still_ms(void);

#endif
