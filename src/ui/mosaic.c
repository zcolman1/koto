#include "src/ui/mosaic.h"

#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/kit.h"
#include "src/ui/rows.h"

#define TILES 4
#define HEART_CHILD TILES /* the heart chip, after the four tiles */

size_t mosaic_cell(size_t cell, size_t n) {
	if (n > TILES) n = TILES;
	if (n == 2) return cell == 1 || cell == 2 ? 1 : 0;
	return n ? cell % n : 0;
}

lv_obj_t *mosaic_create_shown(lv_obj_t *parent, int thumb, int size) {
	lv_obj_t *m = lv_obj_create(parent);
	lv_obj_remove_style_all(m);
	lv_obj_set_size(m, size, size);
	lv_obj_set_user_data(m, (void *)(intptr_t)size);
	lv_obj_remove_flag(m, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	for (int c = 0; c < TILES; c++) {
		/* The thumb's thumbnail, scaled from it once at bind (unless it is the size shown). The first tile shows the
		 * whole cover alone at size, the others only ever a quarter tile: their pixels are that large. */
		lv_obj_t *art = rows_art_create_capped(m, thumb, c ? size / 2 : size);
		lv_obj_set_pos(art, (c & 1) * (size / 2), (c >> 1) * (size / 2));
	}
	lv_obj_t *chip = lv_obj_create(m);
	lv_obj_remove_style_all(chip);
	lv_obj_set_size(chip, size, size);
	lv_obj_set_style_radius(chip, KIT_R_COVER_M, 0);
	lv_obj_remove_flag(chip, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	style_bg(chip, ROLE_SURFACE);
	lv_obj_align(kit_icon(chip, &icons_f44, ICON_HEART, ROLE_HEART), LV_ALIGN_CENTER, 0, 0);
	lv_obj_add_flag(chip, LV_OBJ_FLAG_HIDDEN);
	mosaic_bind(m, NULL, 0);
	return m;
}

lv_obj_t *mosaic_create_sized(lv_obj_t *parent, int size) {
	return mosaic_create_shown(parent, size, size);
}

lv_obj_t *mosaic_create(lv_obj_t *parent) {
	return mosaic_create_sized(parent, MOSAIC_SIZE);
}

static void set_hidden(lv_obj_t *o, bool hidden) {
	if (hidden != lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) {
		if (hidden) lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
		else lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
	}
}

void mosaic_bind(lv_obj_t *m, const lib_album_t *albums, size_t n) {
	set_hidden(lv_obj_get_child(m, HEART_CHILD), true);
	bool tiled = n >= 2;
	int size = (int)(intptr_t)lv_obj_get_user_data(m), tile = size / 2;
	for (int c = 0; c < TILES; c++) {
		lv_obj_t *art = lv_obj_get_child(m, c);
		/* One cover or none is the first tile alone at full size, all four corners round; four tiles
		 * round only the outer corner each. */
		set_hidden(art, !tiled && c > 0);
		if (!tiled && c > 0) continue;
		rows_art_set_corners(art, tiled ? (uint8_t)(1u << c) : 0xF);
		rows_art_set_shown(art, tiled ? tile : size);
		lv_obj_set_pos(art, (tiled ? c & 1 : 0) * tile, (tiled ? c >> 1 : 0) * tile);
		rows_art_bind(art, n ? &albums[tiled ? mosaic_cell((size_t)c, n) : 0] : NULL);
	}
}

void mosaic_set_bg_rgb(lv_obj_t *m, uint32_t rgb) {
	for (int c = 0; c < TILES; c++) rows_art_set_bg_rgb(lv_obj_get_child(m, c), rgb);
}

void mosaic_round_over(lv_obj_t *m, const uint16_t *frame, int stride, int h, int x, int y) {
	for (int c = 0; c < TILES; c++) {
		lv_obj_t *art = lv_obj_get_child(m, c);
		rows_art_round_over(art, frame, stride, h, x + (int)lv_obj_get_style_x(art, 0), y + (int)lv_obj_get_style_y(art, 0));
	}
}

void mosaic_heart(lv_obj_t *m) {
	for (int c = 0; c < TILES; c++)
		set_hidden(lv_obj_get_child(m, c), true);
	set_hidden(lv_obj_get_child(m, HEART_CHILD), false);
}

static lv_obj_t *column_label(lv_obj_t *parent, const lv_font_t *font, role_t role, int x, int w, int y, int lines) {
	lv_obj_t *l = lv_label_create(parent);
	style_text(l, font, role);
	lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
	lv_obj_set_pos(l, x, y);
	lv_obj_set_size(l, w, lines * lv_font_get_line_height(font));
	lv_label_set_text(l, "");
	return l;
}

lv_obj_t *mosaic_header_label(lv_obj_t *parent, const lv_font_t *font, role_t role, int y, int lines) {
	return column_label(parent, font, role, MOSAIC_TEXT_X, MOSAIC_TEXT_W, y, lines);
}

lv_obj_t *mosaic_page_label(lv_obj_t *parent, const lv_font_t *font, role_t role, int y, int lines) {
	return column_label(parent, font, role, PAGEHDR_TEXT_X, PAGEHDR_TEXT_W, y, lines);
}

int32_t mosaic_header_name(lv_obj_t *name, lv_obj_t *below, const char *text) {
	return mosaic_header_name_lines(name, below, text, 2);
}

int32_t mosaic_header_name_lines(lv_obj_t *name, lv_obj_t *below, const char *text, int lines) {
	const lv_font_t *f = lv_obj_get_style_text_font(name, 0);
	int32_t lh = lv_font_get_line_height(f);
	lv_point_t sz;
	/* The width set, not lv_obj_get_width: a header made just now (the artist page's grid, at its first show) is not
	 * laid out yet, its width 0, and the name would measure two lines. */
	int32_t w = lv_obj_get_style_width(name, 0);
	lv_text_get_size(&sz, text, f, lv_obj_get_style_text_letter_space(name, 0), lv_obj_get_style_text_line_space(name, 0),
		w > 0 ? w : lv_obj_get_width(name), LV_TEXT_FLAG_NONE);
	int32_t h = sz.y < lh ? lh : sz.y > lines * lh ? lines * lh : sz.y;
	if (lv_obj_get_height(name) != h) lv_obj_set_height(name, h); /* before the text: the dots follow the height */
	lv_label_set_text(name, text);
	/* The style's y, not lv_obj_get_y: the laid-out position lags a set_y until the next layout pass. */
	int32_t y = lv_obj_get_style_y(name, 0) + h + 6;
	lv_obj_set_y(below, y);
	return y;
}
