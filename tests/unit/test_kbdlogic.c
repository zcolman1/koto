#include <string.h>

#include "src/ui/kbdlogic.h"
#include "test.h"

/* The value sheet's number pad: 1-9 in rows, 0 and Done in the last; no page or shift keys. */
static void test_kbd_pad(void) {
	kbd_key_t k[40];
	CHECK(kbd_layout(KBD_PAGE_PAD, k, 40) == 14);
	CHECK(k[0].ch == '1' && k[2].ch == '3' && k[3].kind == KBD_KEY_BACKSPACE && k[3].x == 362);
	CHECK(k[7].ch == '-' && k[11].ch == '.' && k[12].ch == '0' && k[12].w == 236 && k[13].kind == KBD_KEY_ACTION);
	for (int i = 0; i < 14; i++) CHECK(k[i].x + k[i].w <= KBD_W && k[i].y + k[i].h <= KBD_H);
	CHECK(kbd_hit(KBD_PAGE_PAD, 239, 120) == 5 && kbd_hit(KBD_PAGE_PAD, 241, 120) == 6); /* 5 and 6 split at 240 */
	CHECK(kbd_hit(KBD_PAGE_PAD, 479, 300) == 13);
	kbd_state_t s;
	kbd_init(&s);
	s.page = KBD_PAGE_PAD;
	CHECK(kbd_release(&s, 7, 0).ch == '-' && kbd_release(&s, 12, 0).ch == '0' && s.page == KBD_PAGE_PAD);
	CHECK(kbd_release(&s, 13, 0).action && kbd_release(&s, 3, 0).backspace);
}
static void test_kbd_hit_gaps_and_edges(void) {
	CHECK(kbd_hit(KBD_PAGE_LETTERS, 0, 0) == 0);        /* q from the corner */
	CHECK(kbd_hit(KBD_PAGE_LETTERS, 47, 40) == 0);      /* the gap's left half is q's */
	CHECK(kbd_hit(KBD_PAGE_LETTERS, 48, 40) == 1);      /* its right half w's */
	CHECK(kbd_hit(KBD_PAGE_LETTERS, 479, 40) == 9);
	CHECK(kbd_hit(KBD_PAGE_LETTERS, 5, 120) == 10);     /* left of a: a */
	CHECK(kbd_hit(KBD_PAGE_LETTERS, 230, 82) == 4);     /* row gap: upper half is row 1 (t) */
	CHECK(kbd_hit(KBD_PAGE_LETTERS, 230, 84) == 14);    /* lower half row 2 (g) */
	CHECK(kbd_hit(KBD_PAGE_LETTERS, 72, 200) == 20);    /* between Shift (ends 70) and z (from 74): split at 72 */
	CHECK(kbd_hit(KBD_PAGE_LETTERS, 71, 200) == 19);
	CHECK(kbd_hit(KBD_PAGE_LETTERS, 400, 329) == 30);   /* bottom edge: the action key */
	CHECK(kbd_hit(KBD_PAGE_LETTERS, 400, 400) == 30);   /* below the keyboard still the last row */
}
static void test_kbd_hit_above(void) { CHECK(kbd_hit(KBD_PAGE_LETTERS, 100, -1) == -1); }
static void test_kbd_shift(void) {
	kbd_state_t s; kbd_init(&s);
	int shift = 19, a = 10, b = 24;
	CHECK(kbd_release(&s, a, 0).ch == 'a');
	kbd_release(&s, shift, 1000);
	CHECK(s.shift == KBD_SHIFT_ONCE);
	CHECK(kbd_release(&s, a, 1100).ch == 'A' && s.shift == KBD_SHIFT_OFF);
	kbd_release(&s, shift, 2000); kbd_release(&s, shift, 2399);  /* double tap within 400 ms */
	CHECK(s.shift == KBD_SHIFT_LOCK);
	CHECK(kbd_release(&s, a, 2500).ch == 'A' && kbd_release(&s, b, 2600).ch == 'B');
	kbd_release(&s, shift, 3000);
	CHECK(s.shift == KBD_SHIFT_OFF);
	kbd_release(&s, shift, 4000); kbd_release(&s, shift, 4400);  /* 400 ms apart: two single taps */
	CHECK(s.shift == KBD_SHIFT_OFF);
}
/* Indices: letters - Shift 19, Backspace 27, page 28, space 29, action 30. 123 - row 2 10-19, left 20,
 * .,?!' 21-25, Backspace 26, page 27, space 28, action 29. #+= - row 2 10-16, left 17, .,?!' 18-22,
 * Backspace 23, page 24, space 25, action 26. */
static void test_kbd_pages(void) {
	kbd_state_t s; kbd_init(&s);
	char buf[8];
	CHECK(strcmp(kbd_label(&s, 28, buf, sizeof buf), "123") == 0);
	kbd_release(&s, 28, 0);
	CHECK(s.page == KBD_PAGE_NUM && strcmp(kbd_label(&s, 27, buf, sizeof buf), "ABC") == 0);
	CHECK(kbd_release(&s, 0, 10).ch == '1' && s.page == KBD_PAGE_NUM);  /* the page stays */
	CHECK(kbd_release(&s, 19, 20).ch == '"');                            /* row 2's last: " */
	CHECK(strcmp(kbd_label(&s, 20, buf, sizeof buf), "#+=") == 0);
	kbd_release(&s, 20, 30);
	CHECK(s.page == KBD_PAGE_SYM && kbd_release(&s, 0, 40).ch == '[');
	CHECK(strcmp(kbd_label(&s, 17, buf, sizeof buf), "123") == 0);
	kbd_release(&s, 24, 50);
	CHECK(s.page == KBD_PAGE_LETTERS);
	CHECK(kbd_release(&s, 29, 60).ch == ' ');
	kbd_out_t o = kbd_release(&s, 27, 70);
	CHECK(o.backspace && o.ch == 0);
	CHECK(kbd_release(&s, 30, 80).action);
}
static void test_kbd_repeat(void) {
	CHECK(kbd_repeat_count(1000, 1499) == 0);
	CHECK(kbd_repeat_count(1000, 1500) == 1);
	CHECK(kbd_repeat_count(1000, 1579) == 1);
	CHECK(kbd_repeat_count(1000, 1580) == 2);
	CHECK(kbd_repeat_count(1000, 900) == 0);
}

void run_kbdlogic_tests(void) {
	RUN(test_kbd_pad);
	RUN(test_kbd_hit_gaps_and_edges);
	RUN(test_kbd_hit_above);
	RUN(test_kbd_shift);
	RUN(test_kbd_pages);
	RUN(test_kbd_repeat);
}
