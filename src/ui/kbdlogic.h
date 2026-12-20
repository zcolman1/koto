/* Pure on-screen keyboard logic: layout, hit-testing, shift and page rules, key repeat. No LVGL. */
#ifndef R1_UI_KBDLOGIC_H
#define R1_UI_KBDLOGIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define KBD_W 480
#define KBD_H 330
/* PAD: a number pad on its own (1-9 in rows, 0, '-', '.', Backspace and the action key; no other
 * page is reached from it) for a value sheet's typed entry. */
typedef enum { KBD_PAGE_LETTERS, KBD_PAGE_NUM, KBD_PAGE_SYM, KBD_PAGE_PAD } kbd_page_t;
typedef enum { KBD_KEY_CHAR, KBD_KEY_SHIFT, KBD_KEY_BACKSPACE, KBD_KEY_PAGE, KBD_KEY_SPACE, KBD_KEY_ACTION } kbd_kind_t;
typedef struct { kbd_kind_t kind; char ch; int16_t x, y, w, h; } kbd_key_t; /* ch: the lower-case char; x,y within the keyboard */
typedef enum { KBD_SHIFT_OFF, KBD_SHIFT_ONCE, KBD_SHIFT_LOCK } kbd_shift_t;
typedef struct { kbd_page_t page; kbd_shift_t shift; uint32_t shift_tap_ms; bool shift_tapped; } kbd_state_t;
typedef struct { char ch; bool backspace, action; } kbd_out_t; /* ch 0: nothing to insert */
#define KBD_SHIFT_DOUBLE_MS 400
#define KBD_REPEAT_DELAY_MS 500
#define KBD_REPEAT_EVERY_MS 80

/* The page's keys, row by row (spec section 3); returns the count, at most cap are written. */
size_t kbd_layout(kbd_page_t page, kbd_key_t *out, size_t cap);
/* The key under (x, y) with gaps and edges shared out; -1 for y < 0. */
int kbd_hit(kbd_page_t page, int x, int y);
/* Letters page, shift off. */
void kbd_init(kbd_state_t *s);
/* Applies shift and page keys; a char comes out capitalised as shift says, and ONCE goes back to OFF. */
kbd_out_t kbd_release(kbd_state_t *s, int key, uint32_t now_ms);
/* The key's label ("Q" under shift, "123"/"ABC"/"#+=", "space"); NULL for the letters page's Shift and
 * every Backspace (drawn as glyphs); "" for the action key (its user names it). */
const char *kbd_label(const kbd_state_t *s, int key, char *buf, size_t cap);
/* Deletes due while Backspace is held, the release's own one not counted: 0 before 500 ms, then
 * 1 + (elapsed - 500) / 80. */
unsigned kbd_repeat_count(uint32_t pressed_ms, uint32_t now_ms);

#endif
