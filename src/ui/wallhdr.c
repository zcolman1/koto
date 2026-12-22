#include "src/ui/wallhdr.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "src/core/lang.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/kit.h"
#include "src/ui/nav.h"
#include "src/ui/rows.h"
#include "src/ui/theme.h"
#include "src/ui/thumbs.h"

/* The list header's rows (screen - PAGEBG_LIST_Y). The covers' last row fades under the name: shorter than an
 * album's poster, since a page of songs is for its songs. */
#define BUTTONS_Y 300
#define LINE_Y (BUTTONS_Y + KIT_BUTTON_H + 20)
#define TEXT_W (480 - 2 * KIT_MARGIN)
#define GAP 16
#define PLAY_W (TEXT_W - KIT_BUTTON_H - GAP)
#define HEART_W 32
#define HEART_GAP 12
#define THUMB 160
#define CHROMA_MIN 56 /* between a colour's strongest and weakest channel: less is a grey */

static int32_t meta_y(void) {
	return BUTTONS_Y - 20 - lv_font_get_line_height(type_label);
}

static int32_t name_y(void) {
	return meta_y() - 2 - lv_font_get_line_height(type_display);
}

int32_t wallhdr_wait_y(void) {
	return BUTTONS_Y - 20;
}

uint32_t wallhdr_color(const uint32_t *colors, size_t n) {
	uint32_t first = 0;
	for (size_t i = 0; i < n; i++) {
		int r = (int)(colors[i] >> 16 & 255), g = (int)(colors[i] >> 8 & 255), b = (int)(colors[i] & 255);
		if (LV_MAX3(r, g, b) - LV_MIN3(r, g, b) >= CHROMA_MIN) return colors[i];
		if (!first) first = colors[i];
	}
	return first;
}

void wallhdr_create(wallhdr_t *h, lv_obj_t *bar, vlist_t *list, pagebg_view_t *bg, lv_event_cb_t on_play,
	lv_event_cb_t on_shuffle, void *ud) {
	memset(h, 0, sizeof *h);
	h->bar = bar;
	h->list = list;
	h->bg = bg;
	lv_obj_t *box = h->box = lv_obj_create(vlist_header(list));
	lv_obj_remove_style_all(box);
	lv_obj_set_pos(box, 0, 0);
	lv_obj_set_size(box, 480, LINE_Y + 1);
	lv_obj_remove_flag(box, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_flag(box, LV_OBJ_FLAG_HIDDEN);
	h->name = kit_label(box, type_display, ROLE_TEXT, TEXT_W);
	lv_obj_set_pos(h->name, KIT_MARGIN, name_y());
	h->heart = kit_icon(box, &icons_f32, ICON_HEART, ROLE_HEART);
	h->meta = kit_label(box, type_label, ROLE_TEXT_DIM, TEXT_W);
	lv_obj_set_pos(h->meta, KIT_MARGIN, meta_y());
	/* An album poster's buttons: a wide capsule, and a circle at the margin. */
	h->play = kit_button(box, KIT_BUTTON_PRIMARY, ICON_PLAY, tr("Play"), KIT_MARGIN, BUTTONS_Y, PLAY_W, on_play, ud);
	lv_obj_set_style_radius(h->play, KIT_BUTTON_H / 2, 0);
	h->shuffle = kit_icon_button_sized(box, ICON_SHUFFLE, KIT_MARGIN + PLAY_W + GAP, BUTTONS_Y, KIT_BUTTON_H, on_shuffle, ud);
	style_pressable(h->shuffle, ROLE_SURFACE, ROLE_PRESSED);
	style_apply(lv_obj_get_child(h->shuffle, 0), PROP_TEXT, ROLE_TEXT, 0);
	h->line = kit_hairline(box, KIT_MARGIN, LINE_Y, TEXT_W, ROLE_SEP);
}

void wallhdr_show(wallhdr_t *h, bool on) {
	int32_t gone = name_y() + lv_font_get_line_height(type_display); /* the scroll that takes the name under the bar */
	if (on) {
		vlist_set_header_h(h->list, LINE_Y + 1);
		nav_header_set_large_title_at(h->bar, gone); /* each time: the other header's name sets its own */
	}
	if (on == h->on) return;
	h->on = on;
	lv_obj_set_flag(h->box, LV_OBJ_FLAG_HIDDEN, !on);
	nav_header_set_line_at(h->bar, on ? gone : 0); /* no line across the covers */
	if (!on) nav_header_set_ink(h->bar, h->ink = INK_PAGE, INK_PAGE);
}

void wallhdr_set(wallhdr_t *h, const char *name, const char *meta, bool buttons, bool green) {
	lv_point_t sz;
	lv_text_get_size(&sz, name, type_display, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
	int32_t w = LV_MIN(sz.x, TEXT_W - HEART_GAP - HEART_W);
	lv_obj_set_width(h->name, w);
	kit_label_set(h->name, name);
	lv_obj_set_pos(h->heart, KIT_MARGIN + w + HEART_GAP,
		name_y() + (lv_font_get_line_height(type_display) - lv_font_get_line_height(&icons_f32)) / 2);
	kit_label_set(h->meta, meta);
	lv_obj_set_flag(h->play, LV_OBJ_FLAG_HIDDEN, !buttons);
	lv_obj_set_flag(h->shuffle, LV_OBJ_FLAG_HIDDEN, !buttons);
	style_pressable(h->play, green ? ROLE_SPOTIFY : ROLE_CTL_FILL, green ? ROLE_SPOTIFY_PRESSED : ROLE_CTL_PRESSED);
	for (uint32_t i = 0; i < lv_obj_get_child_count(h->play); i++)
		style_apply(lv_obj_get_child(h->play, (int32_t)i), PROP_TEXT, green ? ROLE_BLACK : ROLE_ON_CTL, 0);
}

void wallhdr_covers(wallhdr_t *h, const lib_album_t *albums, size_t n) {
	pagebg_wall_t w = {0};
	uint32_t color[PAGEBG_WALL] = {0};
	for (size_t i = 0; i < n && w.n < PAGEBG_WALL; i++) {
		if (!albums[i].cover[0]) continue;
		color[w.n] = albums[i].color;
		for (int k = 0; k < h->wall.n; k++) /* what the bind found out of one it had already */
			if ((h->wall.in >> k & 1) && strcmp(h->wall.cover[k], albums[i].cover) == 0) {
				w.in |= (uint16_t)(1u << w.n);
				if (!color[w.n]) color[w.n] = h->color[k];
			}
		snprintf(w.cover[w.n++], sizeof w.cover[0], "%s", albums[i].cover);
	}
	h->wall = w;
	memcpy(h->color, color, sizeof color);
}

/* Which more covers can be read: those not in the cache are read now, for the page to have them in its first frame. One
 * found once stays so: the cache may drop it since, and only a build of the wall needs it again. */
static void find_in(wallhdr_t *h) {
	uint16_t *px = NULL;
	for (int k = 0; k < h->wall.n; k++) {
		if (h->wall.in >> k & 1) continue;
		const char *key = h->wall.cover[k];
		bool in = thumbs_cached(key, THUMB) != NULL;
		if (!in && !thumbs_failed(key, THUMB)) {
			if (!px) px = malloc(THUMB * THUMB * sizeof *px);
			in = px && thumbs_load_now(key, THUMB, px);
		}
		if (!in) continue;
		h->wall.in |= (uint16_t)(1u << k);
		if (!h->color[k]) h->color[k] = thumbs_color(key);
	}
	free(px);
}

/* The bar's text reads over the covers behind it as they scroll. */
static void ink_bar(wallhdr_t *h) {
	int mid = (KIT_STATUS_H + PAGEBG_LIST_Y) / 2; /* the rows the text is in, the middle of the bar */
	h->ink = pagebg_view_ink(h->bg, PAGEBG_INK_LEFT, mid - 16, mid + 16, h->ink);
	nav_header_set_ink(h->bar, h->ink, INK_PAGE);
}

void wallhdr_bind_bg(wallhdr_t *h, bool line) {
	find_in(h);
	/* An album poster's own shape: the fade ends as far above the buttons. */
	bool over = pagebg_view_bind_wall(h->bg, &h->wall, wallhdr_color(h->color, h->wall.n), PAGEBG_LIST_Y + LINE_Y,
		PAGEBG_LIST_Y + name_y(), PAGEBG_LIST_Y + BUTTONS_Y - 26, vlist_scroll_y(h->list));
	nav_header_set_clear(h->bar, over);
	ink_bar(h);
	lv_obj_set_flag(h->line, LV_OBJ_FLAG_HIDDEN, !line || pagebg_view_edge(h->bg));
}

void wallhdr_scrolled(wallhdr_t *h) {
	pagebg_view_scroll(h->bg, vlist_scroll_y(h->list));
	ink_bar(h);
}
