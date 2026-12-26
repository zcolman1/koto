#include "src/ui/style.h"

#include "lvgl_private.h" /* an object's list of styles, to find the one apply replaces */
#include "src/ui/nighttint.h"

#define SET_THEME 0
#define SET_DARK 1
#define SET_LIGHT 2
#define SETS 3
#define MAX_LISTENERS 32

static struct {
	lv_style_t styles[SETS][PROP_COUNT][ROLE_COUNT]; /* [set][prop][role] */
	bool built;
	appearance_t appearance;
	accent_t accent;
	unsigned on; /* ACCENT_ON_*; every group has the accent until told otherwise */
	void (*listeners[MAX_LISTENERS])(void);
	int n_listeners;
} st = {.accent = ACCENT_DEFAULT, .on = ACCENT_ON_ALL};

static uint32_t role_rgb(const palette_t *p, role_t r) {
	bool icons = st.on & ACCENT_ON_ICONS, boxes = st.on & ACCENT_ON_ICON_BOXES, header = st.on & ACCENT_ON_HEADER, ctl = st.on & ACCENT_ON_CONTROLS;
	switch (r) {
	case ROLE_BG: return p->bg;
	case ROLE_BG_GROUPED: return p->bg_grouped;
	case ROLE_PANEL: return p->panel;
	case ROLE_SURFACE: return p->surface;
	case ROLE_CARD: return p->card;
	case ROLE_PRESSED: return p->pressed;
	case ROLE_SEP: return p->sep;
	case ROLE_SEP_CARD: return p->sep_card;
	case ROLE_POP: return p->pop;
	case ROLE_POP_LINE: return p->pop_line;
	case ROLE_POP_PRESSED: return p->pop_pressed;
	case ROLE_TEXT: return p->text;
	case ROLE_TEXT_DIM: return p->text_dim;
	case ROLE_TEXT_FAINT: return p->text_faint;
	case ROLE_ACCENT: return p->accent;
	case ROLE_ACCENT_FILL: return p->accent_fill;
	case ROLE_ACCENT_CHIP: return p->accent_chip;
	case ROLE_ACCENT_PRESSED: return p->accent_pressed;
	case ROLE_ON_ACCENT: return p->on_accent;
	case ROLE_SECOND_FILL: return p->second_fill;
	case ROLE_ON_SECOND: return p->on_second;
	case ROLE_KEY: return p->key;
	case ROLE_KEY_SPECIAL: return p->key_special;
	case ROLE_KEY_DOWN: return p->key_down;
	case ROLE_MINI: return p->mini;
	case ROLE_WHITE: return PAL_WHITE;
	case ROLE_BLACK: return PAL_BLACK;
	case ROLE_HEART: return PAL_HEART;
	case ROLE_SPOTIFY: return PAL_SPOTIFY;
	case ROLE_SPOTIFY_PRESSED: return PAL_SPOTIFY_PRESSED;
	case ROLE_REMOVE: return PAL_REMOVE;
	case ROLE_REMOVE_PRESSED: return PAL_REMOVE_PRESSED;
	case ROLE_REMOVE_TEXT: return p->remove;
	case ROLE_BAT_OK: return PAL_BAT_OK;
	case ROLE_BAT_LOW: return PAL_BAT_LOW;
	case ROLE_NP_TRACK: return p->np_track;
	case ROLE_MINI_LINE: return p->mini_line;
	case ROLE_NP_DIM: return p->np_dim;
	case ROLE_ICON: return icons ? p->accent : p->text;
	case ROLE_ICON_CHIP: return boxes ? p->accent_chip : p->surface;
	case ROLE_HEADER: return header ? p->accent : p->text;
	case ROLE_CTL: return ctl ? p->accent : p->text;
	case ROLE_CTL_FILL: return ctl ? p->accent_fill : p->plain_fill;
	case ROLE_CTL_PRESSED: return ctl ? p->accent_pressed : p->plain_pressed;
	case ROLE_ON_CTL: return ctl ? p->on_accent : p->on_plain;
	case ROLE_COUNT: break;
	}
	return PAL_BLACK;
}

/* Sets every style of the set from the palette, as night mode shows it (nighttint_color). A property a style
 * already has is replaced in place, so the objects that have the style keep it. */
static void fill(int set, const palette_t *pal) {
	lv_style_t (*s)[ROLE_COUNT] = st.styles[set];
	for (int r = 0; r < ROLE_COUNT; r++) {
		lv_color_t c = nighttint_color(role_rgb(pal, (role_t)r));
		lv_style_set_bg_color(&s[PROP_BG][r], c);
		lv_style_set_bg_opa(&s[PROP_BG][r], LV_OPA_COVER);
		lv_style_set_text_color(&s[PROP_TEXT][r], c);
		lv_style_set_border_color(&s[PROP_BORDER][r], c);
		lv_style_set_arc_color(&s[PROP_ARC][r], c);
		lv_style_set_line_color(&s[PROP_LINE][r], c);
	}
}

/* Initialises and fills every style once, on the first call of any entry point, so any call order
 * is valid: the theme set starts dark and blue until told otherwise. Nothing re-initialises
 * a style later, as objects hold them. */
static void build(void) {
	if (st.built) return;
	for (int set = 0; set < SETS; set++)
		for (int p = 0; p < PROP_COUNT; p++)
			for (int r = 0; r < ROLE_COUNT; r++) lv_style_init(&st.styles[set][p][r]);
	st.built = true;
	fill(SET_DARK, palette_get(APPEARANCE_DARK, st.accent));
	fill(SET_LIGHT, palette_get(APPEARANCE_LIGHT, st.accent));
	fill(SET_THEME, palette_get(st.appearance, st.accent));
}

/* Repaints what a display shows: the screen (and the one sliding out), and the bottom, top and sys
 * layers (the sheets and the toast). fill() only changes the values of properties the styles already
 * had, so nothing needs re-measuring or re-laying out: the walk lv_obj_report_style_change(NULL) made
 * over every object of every built screen cost 100+ ms on the R1. The screens not shown paint with the
 * new values when they next show. */
static void repaint(void) {
	for (lv_display_t *d = lv_display_get_next(NULL); d; d = lv_display_get_next(d)) {
		lv_obj_t *o[] = {lv_display_get_screen_active(d), lv_display_get_screen_prev(d), lv_display_get_layer_bottom(d),
				 lv_display_get_layer_top(d), lv_display_get_layer_sys(d)};
		for (size_t i = 0; i < sizeof o / sizeof o[0]; i++)
			if (o[i]) lv_obj_invalidate(o[i]);
	}
}

/* Refills the theme set for a and repaints (see repaint). */
static void refill(appearance_t a, accent_t c) {
	build();
	st.appearance = a;
	st.accent = c;
	fill(SET_DARK, palette_get(APPEARANCE_DARK, c));
	fill(SET_LIGHT, palette_get(APPEARANCE_LIGHT, c));
	fill(SET_THEME, palette_get(a, c));
	repaint();
}

void style_init(appearance_t a, accent_t c, unsigned on) {
	st.on = on & ACCENT_ON_ALL;
	refill(a, c);
}

void style_set_appearance(appearance_t a) {
	refill(a, st.accent);
	for (int i = 0; i < st.n_listeners; i++) st.listeners[i]();
}

void style_set_accent(accent_t c) {
	refill(st.appearance, c);
	for (int i = 0; i < st.n_listeners; i++) st.listeners[i]();
}

void style_set_warmth(void) {
	refill(st.appearance, st.accent);
	for (int i = 0; i < st.n_listeners; i++) st.listeners[i]();
}

accent_t style_accent(void) {
	return st.accent;
}

void style_set_accent_on(unsigned on) {
	st.on = on & ACCENT_ON_ALL;
	refill(st.appearance, st.accent);
	for (int i = 0; i < st.n_listeners; i++) st.listeners[i]();
}

unsigned style_accent_on(void) {
	return st.on;
}

appearance_t style_appearance(void) {
	return st.appearance;
}

uint32_t style_rgb(role_t r) {
	return role_rgb(palette_get(st.appearance, st.accent), r);
}

uint32_t style_rgb_dark(role_t r) {
	return role_rgb(palette_get(APPEARANCE_DARK, st.accent), r);
}

/* The style of the set and prop the object has at the selector, or NULL. At most one is there, as only apply adds them. */
static const lv_style_t *held_style(int set, const lv_obj_t *obj, style_prop_t p, lv_style_selector_t sel) {
	uintptr_t first = (uintptr_t)st.styles[set][p], end = (uintptr_t)(st.styles[set][p] + ROLE_COUNT);
	for (uint32_t i = 0; i < obj->style_cnt; i++) {
		const lv_obj_style_t *os = &obj->styles[i];
		uintptr_t at = (uintptr_t)os->style;
		if (!os->is_local && !os->is_trans && os->selector == sel && at >= first && at < end) return os->style;
	}
	return NULL;
}

/* Rows call this on every bind while a list scrolls, so it costs at most one style refresh: none
 * when the role is already there, one in-place swap for another role, one add for the first. */
static void apply(int set, lv_obj_t *obj, style_prop_t p, role_t r, lv_style_selector_t sel) {
	if (!obj || (unsigned)p >= PROP_COUNT || (unsigned)r >= ROLE_COUNT) return;
	build();
	lv_style_t *want = &st.styles[set][p][r];
	const lv_style_t *held = held_style(set, obj, p, sel);
	if (held == want) return;
	if (held) lv_obj_replace_style(obj, held, want, sel);
	else lv_obj_add_style(obj, want, sel);
}

void style_apply(lv_obj_t *obj, style_prop_t p, role_t r, lv_style_selector_t sel) {
	apply(SET_THEME, obj, p, r, sel);
}

void style_apply_dark(lv_obj_t *obj, style_prop_t p, role_t r, lv_style_selector_t sel) {
	apply(SET_DARK, obj, p, r, sel);
}

void style_apply_ink(lv_obj_t *obj, style_prop_t p, role_t r, lv_style_selector_t sel, style_ink_t ink) {
	if (!obj || (unsigned)p >= PROP_COUNT) return;
	build();
	int want = ink == INK_LIGHT ? SET_DARK : ink == INK_DARK ? SET_LIGHT : SET_THEME;
	for (int set = 0; set < SETS; set++) {
		const lv_style_t *other = set == want ? NULL : held_style(set, obj, p, sel);
		if (other) lv_obj_remove_style(obj, (lv_style_t *)other, sel);
	}
	apply(want, obj, p, r, sel);
}

void style_apply_in(lv_obj_t *obj, style_prop_t p, role_t r, lv_style_selector_t sel, bool dark) {
	style_apply_ink(obj, p, r, sel, dark ? INK_LIGHT : INK_PAGE);
}

void style_bg(lv_obj_t *obj, role_t r) {
	apply(SET_THEME, obj, PROP_BG, r, 0);
}

void style_pressable(lv_obj_t *obj, role_t normal, role_t pressed) {
	apply(SET_THEME, obj, PROP_BG, normal, 0);
	apply(SET_THEME, obj, PROP_BG, pressed, LV_STATE_PRESSED);
}

void style_press_only(lv_obj_t *obj, role_t pressed) {
	if (!obj) return;
	build();
	const lv_style_t *held = held_style(SET_THEME, obj, PROP_BG, 0);
	if (held) lv_obj_remove_style(obj, (lv_style_t *)held, 0);
	apply(SET_THEME, obj, PROP_BG, pressed, LV_STATE_PRESSED);
}

void style_text(lv_obj_t *label, const lv_font_t *font, role_t r) {
	if (label && font) lv_obj_set_style_text_font(label, font, 0);
	apply(SET_THEME, label, PROP_TEXT, r, 0);
}

void style_bg_dark(lv_obj_t *obj, role_t r) {
	apply(SET_DARK, obj, PROP_BG, r, 0);
}

void style_pressable_dark(lv_obj_t *obj, role_t normal, role_t pressed) {
	apply(SET_DARK, obj, PROP_BG, normal, 0);
	apply(SET_DARK, obj, PROP_BG, pressed, LV_STATE_PRESSED);
}

void style_text_dark(lv_obj_t *label, const lv_font_t *font, role_t r) {
	if (label && font) lv_obj_set_style_text_font(label, font, 0);
	apply(SET_DARK, label, PROP_TEXT, r, 0);
}

bool style_listen(void (*fn)(void)) {
	if (!fn || st.n_listeners >= MAX_LISTENERS) return false;
	st.listeners[st.n_listeners++] = fn;
	return true;
}
