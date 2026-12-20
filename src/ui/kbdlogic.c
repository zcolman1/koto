#include "src/ui/kbdlogic.h"

#include <stdio.h>

#include "src/core/lang.h"

#define KEY_CAP 32
#define ROW_Y0 8
#define ROW_H 72
#define ROW_PITCH 78 /* 72 plus the 6 px gap */
#define ROWS 4

static size_t add(kbd_key_t *out, size_t cap, size_t n, kbd_kind_t kind, char ch, int x, int row, int w) {
	if (n < cap)
		out[n] = (kbd_key_t){kind, ch, (int16_t)x, (int16_t)(ROW_Y0 + row * ROW_PITCH), (int16_t)w, ROW_H};
	return n + 1;
}

static size_t add_run(kbd_key_t *out, size_t cap, size_t n, const char *chars, int x, int row, int w, int pitch) {
	for (int i = 0; chars[i]; i++) n = add(out, cap, n, KBD_KEY_CHAR, chars[i], x + i * pitch, row, w);
	return n;
}

/* The pad: four columns of 116 at a 120 pitch; 0 and the action key take two each in the last row. */
static size_t pad_layout(kbd_key_t *out, size_t cap) {
	size_t n = 0;
	n = add_run(out, cap, n, "123", 2, 0, 116, 120);
	n = add(out, cap, n, KBD_KEY_BACKSPACE, 0, 362, 0, 116);
	n = add_run(out, cap, n, "456-", 2, 1, 116, 120);
	n = add_run(out, cap, n, "789.", 2, 2, 116, 120);
	n = add(out, cap, n, KBD_KEY_CHAR, '0', 2, 3, 236);
	n = add(out, cap, n, KBD_KEY_ACTION, 0, 242, 3, 236);
	return n;
}

size_t kbd_layout(kbd_page_t page, kbd_key_t *out, size_t cap) {
	if (page == KBD_PAGE_PAD) return pad_layout(out, cap);
	size_t n = 0;
	const char *r1 = page == KBD_PAGE_LETTERS ? "qwertyuiop" : page == KBD_PAGE_NUM ? "1234567890" : "[]{}#%^*+=";
	n = add_run(out, cap, n, r1, 2, 0, 44, 48);
	if (page == KBD_PAGE_LETTERS) n = add_run(out, cap, n, "asdfghjkl", 26, 1, 44, 48);
	else if (page == KBD_PAGE_NUM) n = add_run(out, cap, n, "-/:;()$&@\"", 2, 1, 44, 48);
	else n = add_run(out, cap, n, "_\\|~<>`", 74, 1, 44, 48);
	n = add(out, cap, n, KBD_KEY_SHIFT, 0, 2, 2, 68);
	if (page == KBD_PAGE_LETTERS) n = add_run(out, cap, n, "zxcvbnm", 74, 2, 44, 48);
	else n = add_run(out, cap, n, ".,?!'", 74, 2, 64, 68);
	n = add(out, cap, n, KBD_KEY_BACKSPACE, 0, 410, 2, 68);
	n = add(out, cap, n, KBD_KEY_PAGE, 0, 2, 3, 92);
	n = add(out, cap, n, KBD_KEY_SPACE, ' ', 98, 3, 236);
	n = add(out, cap, n, KBD_KEY_ACTION, 0, 338, 3, 140);
	return n;
}

int kbd_hit(kbd_page_t page, int x, int y) {
	if (y < 0) return -1;
	kbd_key_t k[KEY_CAP];
	size_t n = kbd_layout(page, k, KEY_CAP);
	/* Row bands split at the middle of the row gaps; the last row runs on. */
	int row = 0;
	while (row < ROWS - 1 && y >= ROW_Y0 + row * ROW_PITCH + ROW_H + (ROW_PITCH - ROW_H) / 2) row++;
	int ry = ROW_Y0 + row * ROW_PITCH;
	int hit = -1;
	for (size_t i = 0; i < n; i++) {
		if (k[i].y != ry) continue;
		if (hit < 0) { hit = (int)i; continue; } /* the first key reaches x 0 */
		int mid = (k[hit].x + k[hit].w + k[i].x) / 2;
		if (x >= mid) hit = (int)i;
	}
	return hit;
}

void kbd_init(kbd_state_t *s) {
	s->page = KBD_PAGE_LETTERS;
	s->shift = KBD_SHIFT_OFF;
	s->shift_tap_ms = 0;
	s->shift_tapped = false;
}

kbd_out_t kbd_release(kbd_state_t *s, int key, uint32_t now_ms) {
	kbd_out_t o = {0, false, false};
	kbd_key_t k[KEY_CAP];
	size_t n = kbd_layout(s->page, k, KEY_CAP);
	if (key < 0 || (size_t)key >= n) return o;
	kbd_key_t *kk = &k[key];
	switch (kk->kind) {
	case KBD_KEY_CHAR:
		o.ch = kk->ch;
		if (s->page == KBD_PAGE_LETTERS) {
			if (s->shift != KBD_SHIFT_OFF && o.ch >= 'a' && o.ch <= 'z') o.ch = (char)(o.ch - 'a' + 'A');
			if (s->shift == KBD_SHIFT_ONCE) { s->shift = KBD_SHIFT_OFF; s->shift_tapped = false; }
		}
		break;
	case KBD_KEY_SPACE: o.ch = ' '; break;
	case KBD_KEY_BACKSPACE: o.backspace = true; break;
	case KBD_KEY_ACTION: o.action = true; break;
	case KBD_KEY_PAGE: s->page = s->page == KBD_PAGE_LETTERS ? KBD_PAGE_NUM : KBD_PAGE_LETTERS; break;
	case KBD_KEY_SHIFT:
		if (s->page != KBD_PAGE_LETTERS) {
			s->page = s->page == KBD_PAGE_NUM ? KBD_PAGE_SYM : KBD_PAGE_NUM;
		} else if (s->shift == KBD_SHIFT_OFF) {
			s->shift = KBD_SHIFT_ONCE; s->shift_tap_ms = now_ms; s->shift_tapped = true;
		} else if (s->shift == KBD_SHIFT_ONCE && s->shift_tapped && now_ms - s->shift_tap_ms < KBD_SHIFT_DOUBLE_MS) {
			s->shift = KBD_SHIFT_LOCK; s->shift_tapped = false;
		} else {
			s->shift = KBD_SHIFT_OFF; s->shift_tapped = false;
		}
		break;
	}
	return o;
}

const char *kbd_label(const kbd_state_t *s, int key, char *buf, size_t cap) {
	kbd_key_t k[KEY_CAP];
	size_t n = kbd_layout(s->page, k, KEY_CAP);
	if (key < 0 || (size_t)key >= n || cap < 2) return NULL;
	switch (k[key].kind) {
	case KBD_KEY_CHAR: {
		char c = k[key].ch;
		if (s->page == KBD_PAGE_LETTERS && s->shift != KBD_SHIFT_OFF) c = (char)(c - 'a' + 'A');
		buf[0] = c; buf[1] = 0;
		return buf;
	}
	case KBD_KEY_SHIFT:
		if (s->page == KBD_PAGE_LETTERS) return NULL;
		snprintf(buf, cap, "%s", s->page == KBD_PAGE_NUM ? "#+=" : "123");
		return buf;
	case KBD_KEY_BACKSPACE: return NULL;
	case KBD_KEY_PAGE: snprintf(buf, cap, "%s", s->page == KBD_PAGE_LETTERS ? "123" : "ABC"); return buf;
	case KBD_KEY_SPACE: snprintf(buf, cap, "%s", tr("space")); return buf;
	case KBD_KEY_ACTION: buf[0] = 0; return buf;
	}
	return NULL;
}

unsigned kbd_repeat_count(uint32_t pressed_ms, uint32_t now_ms) {
	if (now_ms < pressed_ms) return 0;
	uint32_t el = now_ms - pressed_ms;
	if (el < KBD_REPEAT_DELAY_MS) return 0;
	return 1 + (el - KBD_REPEAT_DELAY_MS) / KBD_REPEAT_EVERY_MS;
}
