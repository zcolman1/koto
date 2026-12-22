#include "src/ui/pagehdr.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/nav.h"
#include "src/ui/rows.h"
#include "src/ui/theme.h"
#include "src/ui/thumbs.h"

#define BUTTON_GAP (MOSAIC_BUTTON2_X - KIT_MARGIN - MOSAIC_BUTTON_W) /* 16 */
#define ROW_W (480 - 2 * KIT_MARGIN)
#define BUTTON_PAD 12 /* the least room left at each end of a button (kit_button has no padding of its own) */
#define ICON_ROOM (32 + 10) /* a button's icon (icons_*24) and the gap after it */

static bool shown(const lv_obj_t *o) {
	return o && !lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN);
}

static void set_shown(lv_obj_t *o, bool on) {
	if (on == lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) lv_obj_set_flag(o, LV_OBJ_FLAG_HIDDEN, !on);
}

void pagehdr_create(pagehdr_t *h, lv_obj_t *bar, vlist_t *list) {
	memset(h, 0, sizeof *h);
	h->bar = bar;
	h->list = list;
	h->box = lv_obj_create(vlist_header(list));
	lv_obj_remove_style_all(h->box);
	lv_obj_set_pos(h->box, 0, 0);
	lv_obj_set_size(h->box, 480, PAGEHDR_H);
	lv_obj_remove_flag(h->box, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	h->art = mosaic_create_shown(h->box, PAGEHDR_ART_THUMB, PAGEHDR_ART);
	lv_obj_set_pos(h->art, KIT_MARGIN, MOSAIC_TOP);
	h->name = mosaic_page_label(h->box, type_title, ROLE_TEXT, MOSAIC_TOP, 2);
	h->line = kit_hairline(h->box, KIT_MARGIN, PAGEHDR_LINE_Y, ROW_W, ROLE_SEP);
	nav_header_set_large_title(bar, true); /* the name stands for the title until it has scrolled away */
}

lv_obj_t *pagehdr_label(pagehdr_t *h, const lv_font_t *font, role_t role, int lines) {
	return mosaic_page_label(h->box, font, role, MOSAIC_TOP, lines);
}

int32_t pagehdr_set_name(pagehdr_t *h, const char *text, lv_obj_t *below) {
	int32_t y = mosaic_header_name(h->name, below, text);
	nav_header_set_large_title_at(h->bar, MOSAIC_TOP + lv_obj_get_style_height(h->name, 0));
	return y;
}

lv_obj_t *pagehdr_button(pagehdr_t *h, kit_button_t kind, const char *glyph, const char *text, lv_event_cb_t cb,
	void *ud) {
	lv_obj_t *b = kit_button(h->box, kind, glyph, text, KIT_MARGIN, PAGEHDR_BUTTONS_Y, MOSAIC_BUTTON_W, cb, ud);
	lv_obj_t *l = kit_button_label(b);
	lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
	lv_obj_set_height(l, lv_font_get_line_height(type_button));
	return b;
}

lv_obj_t *pagehdr_circle(pagehdr_t *h, lv_event_cb_t cb, void *ud) {
	lv_obj_t *c = kit_icon_button_sized(h->box, ICON_PLUS_CIRCLE, 480 - KIT_MARGIN - KIT_BUTTON_H, PAGEHDR_BUTTONS_Y,
		KIT_BUTTON_H, cb, ud);
	lv_obj_set_style_bg_opa(c, LV_OPA_TRANSP, LV_STATE_PRESSED); /* a bare icon: no disc at rest or pressed */
	lv_obj_set_style_opa(c, LV_OPA_60, LV_STATE_PRESSED);
	pagehdr_circle_set(c, false, ROLE_ACCENT);
	return c;
}

void pagehdr_circle_set(lv_obj_t *circle, bool done, role_t on) {
	lv_obj_t *icon = lv_obj_get_child(circle, 0);
	const lv_font_t *font = done ? &icons_f44 : &icons_r44;
	if (lv_obj_get_style_text_font(icon, 0) != font) lv_obj_set_style_text_font(icon, font, 0);
	kit_label_set(icon, done ? ICON_CHECK_CIRCLE : ICON_PLUS_CIRCLE);
	style_apply(icon, PROP_TEXT, done ? on : ROLE_TEXT, 0);
}

/* A button at x, w wide, its text no wider than it leaves (beside the icon, when it has one). */
static void place(lv_obj_t *b, int32_t x, int32_t w) {
	if (lv_obj_get_style_x(b, 0) != x) lv_obj_set_x(b, x);
	if (lv_obj_get_style_width(b, 0) != w) lv_obj_set_width(b, w);
	lv_obj_t *l = kit_button_label(b), *icon = lv_obj_get_child(b, 0);
	int32_t room = w - 2 * BUTTON_PAD;
	if (icon != l && shown(icon)) room -= ICON_ROOM;
	if (lv_obj_get_style_max_width(l, 0) != room) lv_obj_set_style_max_width(l, room, 0);
}

void pagehdr_place_buttons(lv_obj_t *first, lv_obj_t *second, lv_obj_t *circle) {
	int32_t w = ROW_W - (shown(circle) ? KIT_BUTTON_H + BUTTON_GAP : 0);
	bool a = shown(first), b = shown(second);
	if (a && b) {
		int32_t each = (w - BUTTON_GAP) / 2;
		place(first, KIT_MARGIN, each);
		place(second, KIT_MARGIN + each + BUTTON_GAP, each);
	} else if (a || b) {
		place(a ? first : second, KIT_MARGIN, w);
	}
}

bool pagehdr_cover_known(pagehdr_t *h, const char *cover) {
	if (strcmp(h->key, cover) != 0) {
		snprintf(h->key, sizeof h->key, "%s", cover);
		h->color = 0;
	}
	if (!cover[0]) return false;
	if (!h->color) h->color = thumbs_color(cover);
	if (!h->color && !thumbs_cached(cover, PAGEHDR_ART_THUMB) && !thumbs_failed(cover, PAGEHDR_ART_THUMB)) {
		uint16_t *px = malloc(PAGEHDR_ART_THUMB * PAGEHDR_ART_THUMB * sizeof *px);
		if (px && thumbs_load_now(cover, PAGEHDR_ART_THUMB, px)) h->color = thumbs_color(cover);
		free(px);
	}
	return h->color || thumbs_cached(cover, PAGEHDR_ART_THUMB);
}

void pagehdr_over_begin(pagehdr_t *h, const pagebg_view_t *bg, bool over) {
	nav_header_set_clear(h->bar, over);
	mosaic_set_bg_rgb(h->art, bg->mean);
}

void pagehdr_over_end(pagehdr_t *h, const pagebg_view_t *bg, bool line) {
	if (shown(h->art)) mosaic_round_over(h->art, bg->px, PAGEBG_W, PAGEBG_H, KIT_MARGIN, PAGEBG_LIST_Y + MOSAIC_TOP);
	uint32_t behind = pagebg_view_behind(bg);
	rows_line_over(h->line, behind != 0);
	set_shown(h->line, line && !pagebg_view_edge(bg)); /* the colour's edge is the header's end */
	if (behind != h->behind) {
		h->behind = behind;
		vlist_rebind(h->list);
	}
}
