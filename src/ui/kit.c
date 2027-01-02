#include "src/ui/kit.h"

#include <string.h>

#include "lvgl_private.h" /* a label's text under its dots */
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/theme.h"

#define BUTTON_GAP 10 /* between a button's icon and its text */
#define CHIP_SIZE 48
#define CHIP_RADIUS 12
#define BADGE_RADIUS 7
#define SWITCH_W 64
#define SWITCH_H 38
#define SWITCH_KNOB_INSET 3 /* the knob is the switch's height less this on each side */
#define SWITCH_SLIDE_MS 80
#define DIP_SCALE 236 /* 92 % of 256 */
#define DIP_IN_MS 80
#define DIP_OUT_MS 180
#define FADE_OPA 102   /* 40 %: a glyph button under the finger */
#define FADE_IN_MS 40
#define FADE_OUT_MS 200
#define HUB_CHIP_SIZE 52     /* a hub row's icon chip: larger than the lists' 48 */
#define HUB_CHIP_RADIUS 13
#define HUB_CHIP_GAP 18
#define HUB_TEXT_X (KIT_MARGIN + HUB_CHIP_SIZE + HUB_CHIP_GAP) /* where a hub row's text starts: 94 */
#define HUB_GLYPH_W 32 /* a plain row's glyph, in the chip's place */
#define HUB_CHEV_RIGHT 456
#define HUB_COUNT_GAP 8 /* between the count and the chevron */
#define HUB_TEXT_GAP 12 /* between the text and the count */
#define HUB_COUNT_MAX 140
#define CARD_GROUP_X 16
#define CARD_GROUP_W 448
#define SECTION_MAX 96 /* bytes of a section label's text, the end cut on a character */

static bool no_mini_place;

static lv_style_t *inset_style(void) {
	static lv_style_t style;
	static bool made;
	if (!made) {
		made = true;
		lv_style_init(&style);
		lv_style_set_pad_bottom(&style, kit_bottom_pad());
	}
	return &style;
}

void kit_set_mini_place(bool on) {
	if (no_mini_place == !on) return;
	no_mini_place = !on;
	lv_style_set_pad_bottom(inset_style(), kit_bottom_pad());
	lv_obj_report_style_change(inset_style());
}

int32_t kit_content_bottom(void) {
	return no_mini_place ? KIT_CONTENT_BOTTOM_BARE : KIT_CONTENT_BOTTOM;
}

int32_t kit_bottom_pad(void) {
	return no_mini_place ? KIT_BOTTOM_INSET_BARE : KIT_BOTTOM_INSET;
}

void kit_bottom_inset(lv_obj_t *col) {
	lv_obj_add_style(col, inset_style(), 0);
}

lv_obj_t *kit_label(lv_obj_t *parent, const lv_font_t *font, role_t role, int32_t w) {
	lv_obj_t *l = lv_label_create(parent);
	style_text(l, font, role);
	lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
	lv_obj_set_size(l, w, lv_font_get_line_height(font)); /* one line: DOTS needs a height */
	lv_label_set_text(l, "");
	return l;
}

#define DOT_BEGIN_INV 0xFFFFFFFF /* lv_label.c's LV_LABEL_DOT_BEGIN_INV: no dots */

/* A label cut with dots keeps the bytes the dots cover in dot[] (LV_LABEL_DOT_NUM + 1 of them, fewer where the text
 * ends sooner) and the rest after the terminator it wrote: the text as set is the head, those bytes, then the tail. */
bool kit_label_is(lv_obj_t *obj, const char *text) {
	const lv_label_t *l = (const lv_label_t *)obj;
	if (!l->text || !text) return false;
	if (l->dot_begin == DOT_BEGIN_INV) return strcmp(l->text, text) == 0;
	size_t head = l->dot_begin, i = 0;
	if (strncmp(l->text, text, head) != 0) return false;
	text += head;
	for (; i < LV_LABEL_DOT_NUM + 1 && l->dot[i]; i++)
		if (text[i] != l->dot[i]) return false;
	if (i < LV_LABEL_DOT_NUM + 1) return text[i] == '\0'; /* it ended under the dots */
	return strcmp(l->text + head + i, text + i) == 0;
}

void kit_label_set(lv_obj_t *l, const char *text) {
	if (text && !kit_label_is(l, text)) lv_label_set_text(l, text);
}

lv_obj_t *kit_icon(lv_obj_t *parent, const lv_font_t *icon_font, const char *glyph, role_t role) {
	lv_obj_t *l = lv_label_create(parent);
	style_text(l, icon_font, role);
	lv_label_set_text(l, glyph);
	return l;
}

lv_obj_t *kit_button(lv_obj_t *parent, kit_button_t kind, const char *glyph, const char *text, int32_t x, int32_t y,
	int32_t w, lv_event_cb_t cb, void *ud) {
	bool primary = kind == KIT_BUTTON_PRIMARY;
	role_t fg = primary ? ROLE_ON_CTL : ROLE_TEXT;
	lv_obj_t *b = lv_obj_create(parent);
	lv_obj_remove_style_all(b);
	lv_obj_set_pos(b, x, y);
	lv_obj_set_size(b, w, KIT_BUTTON_H);
	lv_obj_set_style_radius(b, KIT_R_BUTTON, 0);
	style_pressable(b, primary ? ROLE_CTL_FILL : ROLE_SURFACE, primary ? ROLE_CTL_PRESSED : ROLE_PRESSED);
	lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
	/* The icon and the text, centred together. */
	lv_obj_set_flex_flow(b, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(b, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_column(b, BUTTON_GAP, 0);
	if (cb) lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, ud);
	if (glyph) kit_icon(b, strcmp(glyph, ICON_PLAY) == 0 || strcmp(glyph, ICON_STOP) == 0 ? &icons_f24 : &icons_r24, glyph, fg);
	lv_obj_t *l = lv_label_create(b); /* always the last child */
	style_text(l, type_button, fg);
	lv_label_set_text(l, text ? text : "");
	return b;
}

lv_obj_t *kit_button_label(lv_obj_t *button) {
	return lv_obj_get_child(button, -1);
}

lv_obj_t *kit_icon_button(lv_obj_t *parent, const char *glyph, int32_t x, int32_t y, lv_event_cb_t cb, void *ud) {
	return kit_icon_button_sized(parent, glyph, x, y, KIT_BAR_TARGET, cb, ud);
}

lv_obj_t *kit_icon_button_sized(lv_obj_t *parent, const char *glyph, int32_t x, int32_t y, int32_t size,
	lv_event_cb_t cb, void *ud) {
	lv_obj_t *b = lv_obj_create(parent);
	lv_obj_remove_style_all(b); /* transparent at rest */
	lv_obj_set_pos(b, x, y);
	lv_obj_set_size(b, size, size);
	lv_obj_set_style_radius(b, size / 2, 0);
	style_apply(b, PROP_BG, ROLE_SURFACE, LV_STATE_PRESSED);
	lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
	if (cb) lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, ud);
	lv_obj_center(kit_icon(b, &icons_r32, glyph, ROLE_HEADER));
	return b;
}

lv_obj_t *kit_icon_chip(lv_obj_t *parent, const char *glyph, bool plain) {
	lv_obj_t *c = lv_obj_create(parent);
	lv_obj_remove_style_all(c);
	lv_obj_set_size(c, CHIP_SIZE, CHIP_SIZE);
	lv_obj_set_style_radius(c, CHIP_RADIUS, 0);
	style_bg(c, plain ? ROLE_SURFACE : ROLE_ICON_CHIP);
	lv_obj_remove_flag(c, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_remove_flag(c, LV_OBJ_FLAG_CLICKABLE); /* the row it sits in takes the press */
	lv_obj_center(kit_icon(c, &icons_r28, glyph, plain ? ROLE_TEXT_DIM : ROLE_ICON));
	return c;
}

lv_obj_t *kit_section_label(lv_obj_t *parent, const char *text, int32_t x, int32_t y) {
	char buf[SECTION_MAX + 1];
	size_t n = strlen(text);
	if (n > SECTION_MAX) {
		n = SECTION_MAX;
		while (n > 0 && ((unsigned char)text[n] & 0xC0) == 0x80) n--; /* not inside a UTF-8 character */
	}
	for (size_t i = 0; i < n; i++) {
		char c = text[i];
		buf[i] = (c >= 'a' && c <= 'z') ? (char)(c - 'a' + 'A') : c;
	}
	buf[n] = '\0';
	lv_obj_t *l = lv_label_create(parent);
	style_text(l, type_caption, ROLE_TEXT_DIM);
	lv_obj_set_style_text_letter_space(l, 1, 0);
	lv_label_set_text(l, buf);
	lv_obj_set_pos(l, x, y);
	return l;
}

lv_obj_t *kit_badge(lv_obj_t *parent, const char *text) {
	lv_obj_t *l = lv_label_create(parent);
	style_text(l, type_caption, ROLE_TEXT_DIM);
	style_apply(l, PROP_BORDER, ROLE_TEXT_DIM, 0);
	/* The spec's outline is 1.5 px; a border is whole pixels. */
	lv_obj_set_style_border_width(l, 1, 0);
	lv_obj_set_style_radius(l, BADGE_RADIUS, 0);
	lv_obj_set_style_pad_ver(l, 2, 0);
	lv_obj_set_style_pad_hor(l, 8, 0);
	lv_label_set_text(l, text);
	return l;
}

lv_obj_t *kit_switch(lv_obj_t *parent) {
	lv_obj_t *s = lv_switch_create(parent);
	lv_obj_remove_style_all(s); /* the default theme's colours, outline and transitions */
	lv_obj_set_size(s, SWITCH_W, SWITCH_H);
	lv_obj_set_style_radius(s, LV_RADIUS_CIRCLE, LV_PART_MAIN);
	lv_obj_set_style_radius(s, LV_RADIUS_CIRCLE, LV_PART_INDICATOR);
	lv_obj_set_style_radius(s, LV_RADIUS_CIRCLE, LV_PART_KNOB);
	lv_obj_set_style_pad_all(s, -SWITCH_KNOB_INSET, LV_PART_KNOB);
	lv_obj_set_style_anim_duration(s, SWITCH_SLIDE_MS, LV_PART_MAIN); /* the knob's slide */
	lv_obj_set_style_opa(s, LV_OPA_50, LV_STATE_DISABLED);
	style_bg(s, ROLE_PRESSED);
	style_apply(s, PROP_BG, ROLE_CTL_FILL, (lv_style_selector_t)LV_PART_INDICATOR | LV_STATE_CHECKED);
	style_apply(s, PROP_BG, ROLE_WHITE, LV_PART_KNOB);
	return s;
}

void kit_press_dip(lv_obj_t *obj) {
	static const lv_style_prop_t props[] = {LV_STYLE_TRANSFORM_SCALE_X, LV_STYLE_TRANSFORM_SCALE_Y, LV_STYLE_PROP_INV};
	static lv_style_transition_dsc_t in, out;
	static bool ready;
	if (!obj) return;
	if (!ready) {
		lv_style_transition_dsc_init(&in, props, lv_anim_path_ease_out, DIP_IN_MS, 0, NULL);
		lv_style_transition_dsc_init(&out, props, lv_anim_path_ease_out, DIP_OUT_MS, 0, NULL);
		ready = true;
	}
	lv_obj_set_style_transform_pivot_x(obj, lv_pct(50), 0);
	lv_obj_set_style_transform_pivot_y(obj, lv_pct(50), 0);
	lv_obj_set_style_transform_scale(obj, DIP_SCALE, LV_STATE_PRESSED);
	lv_obj_set_style_transition(obj, &in, LV_STATE_PRESSED); /* the way down */
	lv_obj_set_style_transition(obj, &out, 0);                 /* and back */
}

/* The pressed look's way down (quick) and back (slower), for kit_press_fade and kit_press_ink. */
static void fade_transitions(lv_obj_t *obj, lv_style_prop_t prop) {
	static const lv_style_prop_t opa[] = {LV_STYLE_OPA, LV_STYLE_PROP_INV};
	static const lv_style_prop_t bg[] = {LV_STYLE_BG_OPA, LV_STYLE_PROP_INV};
	static lv_style_transition_dsc_t opa_in, opa_out, bg_in, bg_out;
	static bool ready;
	if (!ready) {
		lv_style_transition_dsc_init(&opa_in, opa, lv_anim_path_ease_out, FADE_IN_MS, 0, NULL);
		lv_style_transition_dsc_init(&opa_out, opa, lv_anim_path_ease_out, FADE_OUT_MS, 0, NULL);
		lv_style_transition_dsc_init(&bg_in, bg, lv_anim_path_ease_out, FADE_IN_MS, 0, NULL);
		lv_style_transition_dsc_init(&bg_out, bg, lv_anim_path_ease_out, FADE_OUT_MS, 0, NULL);
		ready = true;
	}
	bool is_bg = prop == LV_STYLE_BG_OPA;
	lv_obj_set_style_transition(obj, is_bg ? &bg_in : &opa_in, LV_STATE_PRESSED);
	lv_obj_set_style_transition(obj, is_bg ? &bg_out : &opa_out, 0);
}

void kit_press_fade(lv_obj_t *obj) {
	if (!obj) return;
	lv_obj_set_style_opa(obj, FADE_OPA, LV_STATE_PRESSED);
	fade_transitions(obj, LV_STYLE_OPA);
}

void kit_press_ink(lv_obj_t *obj, lv_opa_t pressed) {
	if (!obj) return;
	lv_obj_set_style_bg_opa(obj, pressed, LV_STATE_PRESSED);
	fade_transitions(obj, LV_STYLE_BG_OPA);
}

lv_obj_t *kit_hairline(lv_obj_t *parent, int32_t x, int32_t y, int32_t w, role_t role) {
	lv_obj_t *h = lv_obj_create(parent);
	lv_obj_remove_style_all(h);
	lv_obj_set_pos(h, x, y);
	lv_obj_set_size(h, w, 1);
	style_bg(h, role);
	lv_obj_remove_flag(h, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_remove_flag(h, LV_OBJ_FLAG_CLICKABLE);
	return h;
}

/* A card's corners are round and its rows are square, so a row's own background (a press, a row lifted to be moved) is
 * drawn in the card's shape where the two meet: the card's rounded rectangle in the row's colour, cut to the row. (The
 * card's clip_corner did this before, with two ARGB layers a card on every frame, pressed or not.) At rest a row has no
 * background and this does nothing. */
static void on_row_draw(lv_event_t *e) {
	static lv_area_t clip; /* from the background's begin to its end: nothing else is drawn between them */
	static bool ours;
	lv_obj_t *row = lv_event_get_target_obj(e), *card = lv_obj_get_parent(row);
	lv_event_code_t code = lv_event_get_code(e);
	if (code == LV_EVENT_DRAW_MAIN_END && !ours) return;
	if (lv_obj_get_style_bg_opa(row, 0) == LV_OPA_TRANSP) return;
	const int32_t r = lv_obj_get_style_radius(card, 0);
	lv_area_t ra, ca;
	lv_obj_get_coords(row, &ra);
	lv_obj_get_coords(card, &ca);
	if (code == LV_EVENT_COVER_CHECK) {
		lv_cover_check_info_t *info = lv_event_get_param(e);
		if (info->res == LV_COVER_RES_COVER && (info->area->y1 < ca.y1 + r || info->area->y2 > ca.y2 - r))
			info->res = LV_COVER_RES_NOT_COVER;
		return;
	}
	lv_layer_t *layer = lv_event_get_layer(e);
	if (code == LV_EVENT_DRAW_MAIN_BEGIN) {
		ours = ra.y1 < ca.y1 + r || ra.y2 > ca.y2 - r;
		if (!ours) return;
		clip = layer->_clip_area;
		layer->_clip_area.x2 = layer->_clip_area.x1 - 1; /* empty: the square one is not drawn */
		return;
	}
	ours = false;
	layer->_clip_area = clip;
	if (!lv_area_intersect(&layer->_clip_area, &clip, &ra)) {
		layer->_clip_area = clip;
		return;
	}
	lv_draw_rect_dsc_t dsc;
	lv_draw_rect_dsc_init(&dsc);
	dsc.base.layer = layer;
	lv_obj_init_draw_rect_dsc(row, LV_PART_MAIN, &dsc);
	dsc.radius = r;
	lv_draw_rect(layer, &dsc, &ca);
	layer->_clip_area = clip;
}

/* A row made with a hairline can stand last (the rows after it hidden): the line then ends where the card's corner
 * begins. Its clip is its own (LVGL puts the caller's back after it). */
static void on_row_line_draw(lv_event_t *e) {
	lv_obj_t *line = lv_event_get_target_obj(e), *card = lv_obj_get_parent(lv_obj_get_parent(line));
	const int32_t r = lv_obj_get_style_radius(card, 0);
	lv_area_t la, ca;
	lv_obj_get_coords(line, &la);
	lv_obj_get_coords(card, &ca);
	if (la.y2 <= ca.y2 - r) return;
	if (lv_event_get_code(e) == LV_EVENT_COVER_CHECK) {
		lv_cover_check_info_t *info = lv_event_get_param(e);
		if (info->res == LV_COVER_RES_COVER && info->area->x2 > ca.x2 - r) info->res = LV_COVER_RES_NOT_COVER;
		return;
	}
	lv_layer_t *layer = lv_event_get_layer(e);
	if (layer->_clip_area.x2 > ca.x2 - r) layer->_clip_area.x2 = ca.x2 - r;
}

lv_obj_t *kit_card_group(lv_obj_t *parent) {
	lv_obj_t *g = lv_obj_create(parent);
	lv_obj_remove_style_all(g);
	lv_obj_set_pos(g, CARD_GROUP_X, 0);
	lv_obj_set_width(g, CARD_GROUP_W);
	lv_obj_set_height(g, LV_SIZE_CONTENT);
	style_bg(g, ROLE_CARD);
	lv_obj_set_style_radius(g, KIT_R_BUTTON, 0);
	lv_obj_set_flex_flow(g, LV_FLEX_FLOW_COLUMN);
	lv_obj_remove_flag(g, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	return g;
}

lv_obj_t *kit_setting_row(lv_obj_t *group, const char *name, bool last) {
	lv_obj_t *r = lv_obj_create(group);
	lv_obj_remove_style_all(r);
	lv_obj_set_size(r, CARD_GROUP_W, KIT_ROW_TEXT_H);
	style_press_only(r, ROLE_PRESSED); /* at rest the card's own background shows, painted once */
	static const lv_event_code_t codes[] = {LV_EVENT_DRAW_MAIN_BEGIN, LV_EVENT_DRAW_MAIN_END, LV_EVENT_COVER_CHECK};
	for (size_t i = 0; i < sizeof codes / sizeof codes[0]; i++) lv_obj_add_event_cb(r, on_row_draw, codes[i], NULL);
	lv_obj_remove_flag(r, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(r, LV_OBJ_FLAG_CLICKABLE | KIT_FLAG_SETTING_ROW);
	lv_obj_t *n = kit_label(r, type_body, ROLE_TEXT, CARD_GROUP_W - 2 * KIT_MARGIN);
	lv_obj_set_pos(n, KIT_MARGIN, (KIT_ROW_TEXT_H - lv_font_get_line_height(type_body)) / 2);
	lv_label_set_text(n, name ? name : "");
	if (last) return r;
	lv_obj_t *line = kit_hairline(r, KIT_MARGIN, KIT_ROW_TEXT_H - 1, CARD_GROUP_W - KIT_MARGIN, ROLE_SEP_CARD);
	lv_obj_add_event_cb(line, on_row_line_draw, LV_EVENT_DRAW_MAIN_BEGIN, NULL);
	lv_obj_add_event_cb(line, on_row_line_draw, LV_EVENT_COVER_CHECK, NULL);
	return r;
}

lv_obj_t *kit_large_title(lv_obj_t *parent, const char *text, int32_t y) {
	int32_t line = lv_font_get_line_height(type_display);
	lv_obj_t *l = kit_label(parent, type_display, ROLE_TEXT, 480 - 2 * KIT_MARGIN);
	lv_obj_set_pos(l, KIT_MARGIN, y + (KIT_LARGE_TITLE_H - line) / 2);
	lv_label_set_text(l, text);
	return l;
}

/* A hub row's children, in the order kit_hub_row makes them (the hairline, if any, is last). */
enum { HUB_CHIP, HUB_TITLE, HUB_LINE, HUB_COUNT, HUB_CHEVRON };

static lv_obj_t *hub_child(lv_obj_t *row, int idx) {
	return lv_obj_get_child(row, idx);
}

static bool hub_enabled(lv_obj_t *row) {
	return lv_obj_has_flag(row, LV_OBJ_FLAG_CLICKABLE);
}

/* Everything in the row but the hairline, placed from the row's height and what the title, line and count hold. */
static void hub_layout(lv_obj_t *row) {
	lv_obj_t *title = hub_child(row, HUB_TITLE), *line = hub_child(row, HUB_LINE), *count = hub_child(row, HUB_COUNT),
			 *chev = hub_child(row, HUB_CHEVRON);
	int32_t h = lv_obj_get_style_height(row, 0);
	lv_obj_set_y(hub_child(row, HUB_CHIP), (h - HUB_CHIP_SIZE) / 2);
	lv_obj_set_y(chev, (h - lv_obj_get_height(chev)) / 2);
	int32_t chev_x = HUB_CHEV_RIGHT - lv_obj_get_width(chev);
	lv_point_t sz = {0, 0};
	const char *ct = lv_label_get_text(count);
	if (ct[0]) lv_text_get_size(&sz, ct, type_secondary, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
	int32_t cw = sz.x < HUB_COUNT_MAX ? sz.x : HUB_COUNT_MAX;
	int32_t cx = chev_x - HUB_COUNT_GAP - cw;
	int32_t text_x = KIT_MARGIN + lv_obj_get_style_width(hub_child(row, HUB_CHIP), 0) + HUB_CHIP_GAP;
	int32_t text_w = (cw > 0 ? cx - HUB_TEXT_GAP : chev_x - HUB_COUNT_GAP) - text_x;
	lv_obj_set_width(count, cw);
	lv_obj_set_x(count, cx);
	lv_obj_set_y(count, (h - lv_obj_get_height(count)) / 2);
	lv_obj_set_x(title, text_x);
	lv_obj_set_x(line, text_x);
	lv_obj_set_width(title, text_w);
	lv_obj_set_width(line, text_w);
	int32_t th = lv_obj_get_height(title), lh = lv_obj_get_height(line);
	bool has_line = lv_label_get_text(line)[0] != '\0';
	int32_t top = (h - (th + (has_line ? lh : 0))) / 2;
	lv_obj_set_y(title, top);
	lv_obj_set_y(line, top + th);
}

/* The line's role is kept in the row's user data, so a row switched back on gets it again. */
static void hub_paint_line(lv_obj_t *row) {
	role_t r = hub_enabled(row) ? (role_t)(intptr_t)lv_obj_get_user_data(row) : ROLE_TEXT_FAINT;
	style_text(hub_child(row, HUB_LINE), NULL, r);
}

lv_obj_t *kit_hub_row(lv_obj_t *parent, const char *glyph, const char *title, int32_t y, bool last, lv_event_cb_t cb,
	void *ud) {
	lv_obj_t *row = lv_obj_create(parent);
	lv_obj_remove_style_all(row);
	lv_obj_set_pos(row, 0, y);
	lv_obj_set_size(row, 480, KIT_ROW_HUB_H);
	style_press_only(row, ROLE_SURFACE);
	lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_user_data(row, (void *)(intptr_t)ROLE_TEXT_DIM);
	if (cb) lv_obj_add_event_cb(row, cb, LV_EVENT_CLICKED, ud);

	lv_obj_t *chip = kit_icon_chip(row, glyph, false);
	lv_obj_set_size(chip, HUB_CHIP_SIZE, HUB_CHIP_SIZE);
	lv_obj_set_style_radius(chip, HUB_CHIP_RADIUS, 0);
	lv_obj_set_style_text_font(lv_obj_get_child(chip, 0), &icons_r32, 0);
	lv_obj_set_x(chip, KIT_MARGIN);
	/* Widths are the widest the text may take; hub_layout narrows them (a label cut to a zero width
	 * would keep only its dots). */
	int32_t w = HUB_CHEV_RIGHT - HUB_TEXT_X;
	lv_label_set_text(kit_label(row, type_hub, ROLE_TEXT, w), title ? title : "");
	kit_label(row, type_secondary, ROLE_TEXT_DIM, w);
	kit_label(row, type_secondary, ROLE_TEXT_DIM, HUB_COUNT_MAX);
	lv_obj_t *chev = kit_icon(row, &icons_r24, ICON_CARET_RIGHT, ROLE_TEXT_FAINT);
	lv_obj_update_layout(chev); /* its size, to place it */
	lv_obj_set_x(chev, HUB_CHEV_RIGHT - lv_obj_get_width(chev));
	if (!last) kit_hairline(row, HUB_TEXT_X, KIT_ROW_HUB_H - 1, 480 - HUB_TEXT_X, ROLE_SEP);
	hub_layout(row);
	return row;
}

void kit_hub_row_set(lv_obj_t *row, const char *line, role_t line_role, const char *count) {
	if (line) {
		lv_obj_set_width(hub_child(row, HUB_LINE), HUB_CHEV_RIGHT - HUB_TEXT_X);
		lv_label_set_text(hub_child(row, HUB_LINE), line);
		lv_obj_set_user_data(row, (void *)(intptr_t)line_role);
		hub_paint_line(row);
	}
	if (count) {
		/* The label is cut to the width it has been laid out at: widen it first, so hub_layout
		 * measures the whole text (or the cut at HUB_COUNT_MAX). */
		lv_obj_set_width(hub_child(row, HUB_COUNT), HUB_COUNT_MAX);
		lv_obj_update_layout(hub_child(row, HUB_COUNT));
		lv_label_set_text(hub_child(row, HUB_COUNT), count);
	}
	hub_layout(row);
}

void kit_hub_row_set_height(lv_obj_t *row, int32_t h) {
	if (lv_obj_get_style_height(row, 0) == h) return;
	lv_obj_set_height(row, h);
	lv_obj_t *line = lv_obj_get_child(row, HUB_CHEVRON + 1);
	if (line) lv_obj_set_y(line, h - 1);
	hub_layout(row);
}

int32_t kit_hub_row_h(void) {
	return no_mini_place ? KIT_ROW_HUB_H_BARE : KIT_ROW_HUB_H;
}

void kit_hub_rows_place(lv_obj_t *const *rows, int n, int32_t y) {
	int32_t h = kit_hub_row_h();
	for (int i = 0; i < n; i++, y += h) {
		lv_obj_set_y(rows[i], y);
		kit_hub_row_set_height(rows[i], h);
	}
}

lv_obj_t *kit_hub_row_set_plain(lv_obj_t *row, bool wide) {
	lv_obj_t *chip = hub_child(row, HUB_CHIP);
	lv_obj_remove_style_all(chip);
	lv_obj_set_size(chip, wide ? HUB_CHIP_SIZE : HUB_GLYPH_W, HUB_CHIP_SIZE);
	lv_obj_set_x(chip, KIT_MARGIN);
	style_text(lv_obj_get_child(chip, 0), NULL, ROLE_TEXT_DIM);
	lv_obj_add_flag(hub_child(row, HUB_CHEVRON), LV_OBJ_FLAG_HIDDEN);
	hub_layout(row);
	lv_obj_t *line = lv_obj_get_child(row, HUB_CHEVRON + 1);
	if (line) {
		int32_t x = lv_obj_get_style_x(hub_child(row, HUB_TITLE), 0);
		lv_obj_set_x(line, x);
		lv_obj_set_width(line, 480 - x);
	}
	return chip;
}

void kit_hub_row_set_enabled(lv_obj_t *row, bool on) {
	if (on) lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
	else lv_obj_remove_flag(row, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_t *chip = hub_child(row, HUB_CHIP);
	style_bg(chip, on ? ROLE_ICON_CHIP : ROLE_SURFACE);
	style_text(lv_obj_get_child(chip, 0), NULL, on ? ROLE_ICON : ROLE_TEXT_FAINT);
	style_text(hub_child(row, HUB_TITLE), NULL, on ? ROLE_TEXT : ROLE_TEXT_FAINT);
	hub_paint_line(row);
	if (on) lv_obj_remove_flag(hub_child(row, HUB_CHEVRON), LV_OBJ_FLAG_HIDDEN);
	else lv_obj_add_flag(hub_child(row, HUB_CHEVRON), LV_OBJ_FLAG_HIDDEN);
}
