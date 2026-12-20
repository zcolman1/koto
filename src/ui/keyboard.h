/* The on-screen keyboard (spec section 3): a full-width QWERTY band of 44 x 72 keys, a bubble over the
 * pressed character key, each key acting on release (so a finger can slide onto the right key first).
 * The layout and the input rules are kbdlogic's; this draws them and edits a textarea. */
#ifndef R1_UI_KEYBOARD_H
#define R1_UI_KEYBOARD_H

#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"
#include "src/ui/kbdlogic.h"

typedef struct keyboard keyboard_t;
/* A keyboard at the bottom of parent's screen (480 x 330, bottom at y 800), hidden. It edits ta (insert
 * at the cursor, delete before it; ta sends LV_EVENT_VALUE_CHANGED as usual) and calls on_action at the
 * action key. */
keyboard_t *keyboard_create(lv_obj_t *parent, lv_obj_t *ta, const char *action_label, void (*on_action)(void *ud), void *ud);
/* Shows or hides it; while shown the mini player is suppressed (minibar_set_keyboard) and so is Now
 * Playing's pull-up from the bar's place (nowplaying_set_keyboard). Deleting the keyboard's object (with
 * its parent) frees the keyboard and lifts both. */
void keyboard_show(keyboard_t *kb, bool on);
bool keyboard_shown(const keyboard_t *kb);
void keyboard_set_action_enabled(keyboard_t *kb, bool on); /* off: dim, the key does nothing */
void keyboard_set_action_label(keyboard_t *kb, const char *label); /* the action key's text, as keyboard_create took it */
kbd_page_t keyboard_page(const keyboard_t *kb);
void keyboard_set_page(keyboard_t *kb, kbd_page_t page);   /* restore_state */
lv_obj_t *keyboard_obj(keyboard_t *kb);                    /* its root, for tests and layout */
/* The screen point (x, y) is on the shown keyboard, or on its field while the text is wider than it (a drag
 * scrolls it): a page's owns_touch, so neither is a back swipe. */
bool keyboard_owns_touch(const keyboard_t *kb, int32_t x, int32_t y);

#endif
