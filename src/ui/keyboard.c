#include "src/ui/keyboard.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/minibar.h"
#include "src/ui/nighttint.h"
#include "src/ui/nowplaying.h"
#include "src/ui/style.h"
#include "src/ui/theme.h"
#include "src/ui/touch.h"
#include "src/ui/ui.h"

#define KEY_CAP 32
#define KEY_R 10       /* a key's corner radius */
#define BUBBLE_W 76
#define BUBBLE_H 96
#define BUBBLE_R 14
#define BUBBLE_RISE 92 /* the bubble's top above its key's top: it overlaps the key by 4 px */
#define BUBBLE_TEXT_Y 10
#define BUBBLE_SHADOW 14
/* How far the band draws outside itself: the bubble over the top row rises 84 px above it, and its
 * shadow a little more (LVGL clips an overflowing child to its parent's ext draw size). */
#define BAND_EXT (BUBBLE_RISE - 8 + BUBBLE_SHADOW)
#define DIM_OPA LV_OPA_40 /* the action key while disabled */

struct keyboard {
	lv_obj_t *band, *bubble, *bubble_label, *ta;
	kbd_state_t st;
	int pressed; /* the key under the finger, -1: none (no press, or above the keyboard) */
	bool down;   /* a press began on the keyboard and has not ended */
	bool shown, action_on;
	char action[64];
	void (*on_action)(void *ud);
	void *ud;
	lv_timer_t *repeat; /* while Backspace is held */
	uint32_t repeat_t0;
	unsigned repeat_done;
};

static size_t keys_of(const keyboard_t *kb, kbd_key_t *k) {
	return kbd_layout(kb->st.page, k, KEY_CAP);
}

/* ---- drawing --------------------------------------------------------------- */

static lv_color_t rgb(role_t r) {
	return nighttint_color(style_rgb(r));
}

/* A key's area on the screen. */
static void key_area(const keyboard_t *kb, const kbd_key_t *k, lv_area_t *a) {
	lv_area_t c;
	lv_obj_get_coords(kb->band, &c);
	a->x1 = c.x1 + k->x;
	a->y1 = c.y1 + k->y;
	a->x2 = a->x1 + k->w - 1;
	a->y2 = a->y1 + k->h - 1;
}

static void invalidate_key(keyboard_t *kb, int key) {
	kbd_key_t k[KEY_CAP];
	if (key < 0 || (size_t)key >= keys_of(kb, k)) return;
	lv_area_t a;
	key_area(kb, &k[key], &a);
	lv_obj_invalidate_area(kb->band, &a);
}

/* text centred in area, one line of font. */
static void draw_text(lv_layer_t *layer, const lv_area_t *area, const char *text, const lv_font_t *font, lv_color_t c,
	lv_opa_t opa) {
	lv_draw_label_dsc_t d;
	lv_draw_label_dsc_init(&d);
	d.font = font;
	d.color = c;
	d.opa = opa;
	d.align = LV_TEXT_ALIGN_CENTER;
	d.text = text;
	d.text_local = 1; /* copied: text may be on the stack */
	int32_t lh = lv_font_get_line_height(font);
	lv_area_t a = *area;
	a.y1 = area->y1 + (lv_area_get_height(area) - lh) / 2;
	a.y2 = a.y1 + lh - 1;
	lv_draw_label(layer, &d, &a);
}

/* Each key: its fill by role and its label or glyph (spec section 3's colours). */
static void draw_key(keyboard_t *kb, lv_layer_t *layer, int i, const kbd_key_t *k) {
	lv_area_t a;
	key_area(kb, k, &a);
	bool pressed = kb->pressed == i;
	role_t fill = pressed ? ROLE_KEY_DOWN : ROLE_KEY_SPECIAL, ink = ROLE_TEXT;
	lv_opa_t opa = LV_OPA_COVER;
	const lv_font_t *font = type_secondary;
	char buf[64];
	const char *text = kbd_label(&kb->st, i, buf, sizeof buf);
	switch (k->kind) {
	case KBD_KEY_CHAR:
		fill = pressed ? ROLE_KEY_DOWN : ROLE_KEY; /* and the bubble shows what is pressed */
		font = type_keys;
		break;
	case KBD_KEY_ACTION:
		fill = pressed && kb->action_on ? ROLE_CTL_PRESSED : ROLE_CTL_FILL;
		ink = ROLE_ON_CTL;
		font = type_np_headline;
		text = kb->action;
		if (!kb->action_on) opa = DIM_OPA;
		break;
	case KBD_KEY_BACKSPACE:
		font = type_keys;
		text = LV_SYMBOL_BACKSPACE; /* kbd_24's Phosphor backspace */
		break;
	case KBD_KEY_SHIFT:
		if (!text) { /* the letters page: the arrow, filled while capitals are on */
			font = kb->st.shift == KBD_SHIFT_OFF ? &icons_r24 : &icons_f24;
			text = ICON_ARROW_FAT_UP;
			if (kb->st.shift == KBD_SHIFT_LOCK) { /* as the action key: no other key has its fill */
				fill = pressed ? ROLE_CTL_PRESSED : ROLE_CTL_FILL;
				ink = ROLE_ON_CTL;
			}
		}
		break;
	default: /* the page key and Space */
		break;
	}
	lv_draw_rect_dsc_t r;
	lv_draw_rect_dsc_init(&r);
	r.bg_color = rgb(fill);
	r.bg_opa = opa;
	r.radius = KEY_R;
	lv_draw_rect(layer, &r, &a);
	if (text && *text) draw_text(layer, &a, text, font, rgb(ink), opa == LV_OPA_COVER ? LV_OPA_COVER : LV_OPA_50);
}

static void on_draw(lv_event_t *e) {
	keyboard_t *kb = lv_event_get_user_data(e);
	lv_layer_t *layer = lv_event_get_layer(e);
	kbd_key_t k[KEY_CAP];
	size_t n = keys_of(kb, k);
	for (size_t i = 0; i < n; i++)
		draw_key(kb, layer, (int)i, &k[i]);
}

static void on_ext_draw_size(lv_event_t *e) {
	lv_event_set_ext_draw_size(e, BAND_EXT);
}

/* ---- input ----------------------------------------------------------------- */

static void stop_repeat(keyboard_t *kb) {
	if (kb->repeat) lv_timer_delete(kb->repeat);
	kb->repeat = NULL;
}

/* Deletes what kbd_repeat_count says is due since Backspace went down. */
static void repeat_tick(lv_timer_t *t) {
	keyboard_t *kb = lv_timer_get_user_data(t);
	unsigned due = kbd_repeat_count(kb->repeat_t0, lv_tick_get());
	for (; kb->repeat_done < due; kb->repeat_done++)
		lv_textarea_delete_char(kb->ta);
	lv_timer_set_period(t, KBD_REPEAT_EVERY_MS);
}

/* The bubble over a character key, with the character as it would type. */
static void place_bubble(keyboard_t *kb, int key, const kbd_key_t *k) {
	char buf[8];
	const char *text = k->kind == KBD_KEY_CHAR ? kbd_label(&kb->st, key, buf, sizeof buf) : NULL;
	if (!text) {
		lv_obj_add_flag(kb->bubble, LV_OBJ_FLAG_HIDDEN);
		return;
	}
	int32_t x = k->x + (k->w - BUBBLE_W) / 2;
	if (x < 0) x = 0;
	if (x > KBD_W - BUBBLE_W) x = KBD_W - BUBBLE_W;
	lv_label_set_text(kb->bubble_label, text);
	lv_obj_set_pos(kb->bubble, x, k->y - BUBBLE_RISE);
	lv_obj_remove_flag(kb->bubble, LV_OBJ_FLAG_HIDDEN);
}

/* The finger is over key now (-1: off the keyboard, above it). */
static void track(keyboard_t *kb, int key) {
	if (key == kb->pressed) return;
	kbd_key_t k[KEY_CAP];
	size_t n = keys_of(kb, k);
	invalidate_key(kb, kb->pressed);
	kb->pressed = key;
	kb->repeat_done = 0; /* a new key: nothing of it repeated yet */
	invalidate_key(kb, key);
	if (key < 0 || (size_t)key >= n) {
		lv_obj_add_flag(kb->bubble, LV_OBJ_FLAG_HIDDEN);
		stop_repeat(kb);
		return;
	}
	place_bubble(kb, key, &k[key]);
	stop_repeat(kb);
	if (k[key].kind == KBD_KEY_BACKSPACE) {
		kb->repeat_t0 = lv_tick_get();
		kb->repeat = lv_timer_create(repeat_tick, KBD_REPEAT_DELAY_MS, kb);
	}
}

/* The key under the pointer now; -1 above the keyboard. */
static int key_at_pointer(const keyboard_t *kb) {
	lv_indev_t *indev = lv_indev_active();
	if (!indev) return -1;
	lv_point_t p;
	lv_indev_get_point(indev, &p);
	lv_area_t c;
	lv_obj_get_coords(kb->band, &c);
	return kbd_hit(kb->st.page, p.x - c.x1, p.y - c.y1);
}

/* The press ends without typing (lost, or the keyboard hidden under it). */
static void cancel_press(keyboard_t *kb) {
	kb->down = false;
	track(kb, -1);
}

static void apply(keyboard_t *kb, int key) {
	kbd_key_t k[KEY_CAP];
	size_t n = keys_of(kb, k);
	if (key < 0 || (size_t)key >= n) return;
	if (k[key].kind == KBD_KEY_ACTION && !kb->action_on) return;
	kbd_page_t page = kb->st.page;
	kbd_shift_t shift = kb->st.shift;
	kbd_out_t o = kbd_release(&kb->st, key, lv_tick_get());
	if (page != kb->st.page || shift != kb->st.shift) lv_obj_invalidate(kb->band); /* labels change */
	if (o.ch) {
		char s[2] = {o.ch, 0};
		lv_textarea_add_text(kb->ta, s);
	}
	if (o.backspace) lv_textarea_delete_char(kb->ta);
	if (o.action && kb->on_action) kb->on_action(kb->ud);
}

static void on_input(lv_event_t *e) {
	keyboard_t *kb = lv_event_get_user_data(e);
	lv_event_code_t code = lv_event_get_code(e);
	if (code == LV_EVENT_PRESSED) {
		kb->down = true;
		track(kb, key_at_pointer(kb));
	} else if (code == LV_EVENT_PRESSING) {
		if (kb->down) track(kb, key_at_pointer(kb));
	} else if (code == LV_EVENT_RELEASED) {
		if (!kb->down) return;
		int key = key_at_pointer(kb);
		bool repeated = kb->repeat_done > 0; /* a held Backspace: its repeats were the deletes, the lift adds none */
		cancel_press(kb);
		if (!repeated) apply(kb, key);
	} else if (code == LV_EVENT_PRESS_LOST || code == LV_EVENT_INDEV_RESET) { /* lv_indev_reset sends the latter */
		cancel_press(kb);
	}
}

/* ---- the component --------------------------------------------------------- */

/* The band went (with its parent): the timer and the struct go with it. */
static void on_delete(lv_event_t *e) {
	keyboard_t *kb = lv_event_get_user_data(e);
	stop_repeat(kb);
	if (kb->shown) {
		minibar_set_keyboard(false);
		nowplaying_set_keyboard(false);
		ui_keyboard_changed(false);
	}
	free(kb);
}

keyboard_t *keyboard_create(lv_obj_t *parent, lv_obj_t *ta, const char *action_label, void (*on_action)(void *ud), void *ud) {
	keyboard_t *kb = calloc(1, sizeof *kb);
	if (!kb) return NULL;
	kb->ta = ta;
	kb->on_action = on_action;
	kb->ud = ud;
	kb->pressed = -1;
	kb->action_on = true;
	snprintf(kb->action, sizeof kb->action, "%s", action_label ? action_label : "");
	kbd_init(&kb->st);

	/* The band: panel, a 1 px sep along its top, the keys drawn on it. The pointer stays with it
	 * (press lock, and touch.c leaves a moving press alone) so a slide crosses keys and a slide up off
	 * it is still its release. */
	lv_obj_t *b = kb->band = lv_obj_create(parent);
	lv_obj_remove_style_all(b);
	lv_obj_set_size(b, KBD_W, KBD_H);
	lv_obj_align(b, LV_ALIGN_BOTTOM_MID, 0, 0);
	style_bg(b, ROLE_PANEL);
	style_apply(b, PROP_BORDER, ROLE_SEP, 0);
	lv_obj_set_style_border_width(b, 1, 0);
	lv_obj_set_style_border_side(b, LV_BORDER_SIDE_TOP, 0);
	lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_SCROLL_CHAIN | LV_OBJ_FLAG_GESTURE_BUBBLE);
	lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_PRESS_LOCK | LV_OBJ_FLAG_OVERFLOW_VISIBLE | TOUCH_FLAG_DRAGS);
	lv_obj_add_event_cb(b, on_draw, LV_EVENT_DRAW_MAIN_END, kb);
	lv_obj_add_event_cb(b, on_ext_draw_size, LV_EVENT_REFR_EXT_DRAW_SIZE, NULL);
	lv_obj_refresh_ext_draw_size(b);
	lv_obj_add_event_cb(b, on_input, LV_EVENT_PRESSED, kb);
	lv_obj_add_event_cb(b, on_input, LV_EVENT_PRESSING, kb);
	lv_obj_add_event_cb(b, on_input, LV_EVENT_RELEASED, kb);
	lv_obj_add_event_cb(b, on_input, LV_EVENT_PRESS_LOST, kb);
	lv_obj_add_event_cb(b, on_input, LV_EVENT_INDEV_RESET, kb);
	lv_obj_add_event_cb(b, on_delete, LV_EVENT_DELETE, kb);

	/* The bubble: over the pressed character key, reaching above the band. */
	lv_obj_t *bu = kb->bubble = lv_obj_create(b);
	lv_obj_remove_style_all(bu);
	lv_obj_set_size(bu, BUBBLE_W, BUBBLE_H);
	style_bg(bu, ROLE_KEY_DOWN);
	lv_obj_set_style_radius(bu, BUBBLE_R, 0);
	lv_obj_set_style_shadow_width(bu, BUBBLE_SHADOW, 0);
	lv_obj_set_style_shadow_offset_y(bu, 4, 0);
	lv_obj_set_style_shadow_opa(bu, LV_OPA_50, 0); /* the shadow colour is black in both appearances */
	lv_obj_remove_flag(bu, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
	kb->bubble_label = lv_label_create(bu);
	style_text(kb->bubble_label, type_display, ROLE_TEXT);
	lv_obj_align(kb->bubble_label, LV_ALIGN_TOP_MID, 0, BUBBLE_TEXT_Y);
	lv_obj_add_flag(bu, LV_OBJ_FLAG_HIDDEN);

	lv_obj_add_flag(b, LV_OBJ_FLAG_HIDDEN);
	return kb;
}

void keyboard_show(keyboard_t *kb, bool on) {
	if (!on) cancel_press(kb);
	kb->shown = on;
	if (on) lv_obj_remove_flag(kb->band, LV_OBJ_FLAG_HIDDEN);
	else lv_obj_add_flag(kb->band, LV_OBJ_FLAG_HIDDEN);
	minibar_set_keyboard(on);
	nowplaying_set_keyboard(on);
	ui_keyboard_changed(on);
}

bool keyboard_shown(const keyboard_t *kb) {
	return kb->shown;
}

void keyboard_set_action_enabled(keyboard_t *kb, bool on) {
	if (kb->action_on == on) return;
	kb->action_on = on;
	kbd_key_t k[KEY_CAP];
	size_t n = keys_of(kb, k);
	for (size_t i = 0; i < n; i++)
		if (k[i].kind == KBD_KEY_ACTION) invalidate_key(kb, (int)i);
}

void keyboard_set_action_label(keyboard_t *kb, const char *label) {
	if (strcmp(kb->action, label) == 0) return;
	snprintf(kb->action, sizeof kb->action, "%s", label);
	kbd_key_t k[KEY_CAP];
	size_t n = keys_of(kb, k);
	for (size_t i = 0; i < n; i++)
		if (k[i].kind == KBD_KEY_ACTION) invalidate_key(kb, (int)i);
}

kbd_page_t keyboard_page(const keyboard_t *kb) {
	return kb->st.page;
}

void keyboard_set_page(keyboard_t *kb, kbd_page_t page) {
	if (page != KBD_PAGE_LETTERS && page != KBD_PAGE_NUM && page != KBD_PAGE_SYM && page != KBD_PAGE_PAD)
		page = KBD_PAGE_LETTERS;
	cancel_press(kb);
	kbd_init(&kb->st);
	kb->st.page = page;
	lv_obj_invalidate(kb->band);
}

lv_obj_t *keyboard_obj(keyboard_t *kb) {
	return kb->band;
}

static bool inside(lv_obj_t *o, int32_t x, int32_t y) {
	lv_area_t c;
	lv_obj_get_coords(o, &c);
	return x >= c.x1 && x <= c.x2 && y >= c.y1 && y <= c.y2;
}

bool keyboard_owns_touch(const keyboard_t *kb, int32_t x, int32_t y) {
	if (kb->shown && inside(kb->band, x, y)) return true;
	return inside(kb->ta, x, y) && lv_obj_is_visible(kb->ta) &&
		(lv_obj_get_scroll_left(kb->ta) > 0 || lv_obj_get_scroll_right(kb->ta) > 0);
}
