#include "src/ui/rows.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "lvgl_private.h" /* lv_cover_check_info_t */
#include "src/app/lsrules.h"
#include "src/core/lang.h"
#include "src/core/utf8.h"
#include "src/ui/bookload.h"
#include "src/ui/bookprog.h"
#include "src/ui/files.h"
#include "src/ui/fmt.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/kit.h"
#include "src/ui/nav.h"
#include "src/ui/nighttint.h"
#include "src/ui/origin.h"
#include "src/ui/pxscale.h"
#include "src/ui/scr_album.h"
#include "src/ui/scr_artist.h"
#include "src/ui/scr_pladd.h"
#include "src/ui/sheet.h"
#include "src/ui/theme.h"
#include "src/ui/thumbs.h"
#include "src/ui/ui.h"
#include "src/ui/vlist.h"

#define BODY_H (800 - KIT_STATUS_H - KIT_TOPBAR_H) /* the root under the top bar, to the screen's bottom */
#define ART 64
#define W 480

lv_obj_t *rows_body(lv_obj_t *root) {
	lv_obj_t *b = lv_obj_create(root);
	lv_obj_remove_style_all(b);
	lv_obj_set_pos(b, 0, KIT_TOPBAR_H);
	lv_obj_set_size(b, W, BODY_H);
	lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLLABLE);
	return b;
}

void rows_header_title(lv_obj_t *header, const char *text) {
	nav_header_set_title(header, text); /* nav keeps the whole text for the next page's back label */
}

/* Row geometry (spec 4.4, 6.4): text and covers start at the page margin, and every row's text
 * ends KIT_MARGIN short of its right edge (x 456 at full width). */
#define END(w) ((w) - KIT_MARGIN)
#define NUM_W 44                   /* a numbered row's number column, at x KIT_MARGIN */
#define NUM_TEXT_X (KIT_MARGIN + NUM_W) /* 68: its title */
#define GAP 8                      /* between a title and the label beside it */
#define BOOK_BAR_H 5
#define BOOK_BAR_GAP 6             /* between a book's line and its bar */
#define LINE_CHILD 4               /* the hairline, after the four fixed children */
#define BADGE LV_OBJ_FLAG_USER_1   /* marks a right-hand label that is a format badge */

static int32_t line_h(const lv_font_t *f) {
	return lv_font_get_line_height(f);
}

/* The title and the line under it, centred together in a row h tall. */
static int32_t title_y(int32_t h) {
	return (h - line_h(type_body) - line_h(type_secondary)) / 2;
}

static int32_t sub_y(int32_t h) {
	return title_y(h) + line_h(type_body);
}

/* A secondary label on the title's line (a duration), centred on it. */
static int32_t beside_y(int32_t h) {
	return title_y(h) + (line_h(type_body) - line_h(type_secondary)) / 2;
}

/* One line of font alone, centred in a row h tall. */
static int32_t alone_y(int32_t h, const lv_font_t *f) {
	return (h - line_h(f)) / 2;
}

static lv_obj_t *row_label(lv_obj_t *row, const lv_font_t *font, role_t role, int x, int y, int w, lv_text_align_t align) {
	lv_obj_t *l = kit_label(row, font, role, w);
	lv_obj_set_style_text_align(l, align, 0);
	lv_obj_set_pos(l, x, y);
	return l;
}

static lv_obj_t *row_base(lv_obj_t *parent) {
	lv_obj_t *r = lv_obj_create(parent);
	lv_obj_remove_style_all(r);
	style_press_only(r, ROLE_SURFACE);
	lv_obj_remove_flag(r, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(r, LV_OBJ_FLAG_CLICKABLE);
	return r;
}

/* A hidden stand-in so the child order stays fixed. */
static lv_obj_t *unused(lv_obj_t *row) {
	lv_obj_t *o = lv_obj_create(row);
	lv_obj_remove_style_all(o);
	lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
	return o;
}

static void show(lv_obj_t *o, bool on) {
	if (on == lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) {
		if (on) lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
		else lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
	}
}

int32_t rows_right_room(const char *right) {
	char t[24];
	size_t n = 0;
	for (; right && right[n] && n + 1 < sizeof t; n++) t[n] = right[n] >= '0' && right[n] <= '9' ? '0' : right[n];
	if (!n) return 0;
	t[n] = '\0'; /* LVGL looks one letter past the length for kerning */
	int32_t w = lv_text_get_width(t, (uint32_t)n, type_secondary, 0);
	return (w < ROWS_RIGHT_W ? w : ROWS_RIGHT_W) + GAP;
}

/* Sets a width only when it is not that already (the value set, which a pending layout has not
 * applied yet), so a bind that keeps the form invalidates nothing. */
static void set_w(lv_obj_t *o, int32_t w) {
	if (w > 0 && lv_obj_get_style_width(o, 0) != w) lv_obj_set_width(o, w);
}

#define LINE_CLEAR 16 /* a row narrowed for the A-Z strip or the scroll bar ends its hairline this far short */

/* The row is narrower than its list (beside the A-Z strip or a Column scroll bar). */
static bool narrowed(lv_obj_t *row) {
	lv_obj_t *list = lv_obj_get_parent(row);
	return list && lv_obj_get_width(row) < lv_obj_get_width(list);
}

/* A narrowed row's background (the press's highlight, a group header's band) stops where its hairline does: the clip
 * ends there while the background is drawn, and is put back before the row's children. The row keeps its width, for its
 * text and its touches. (A gradient with a hard stop did this before: a masked blend a line at a time.) */
static void on_narrow_draw(lv_event_t *e) {
	static int32_t clip_x2; /* from the background's begin to its end: nothing else is drawn between them */
	lv_obj_t *row = lv_event_get_target_obj(e);
	lv_event_code_t code = lv_event_get_code(e);
	lv_area_t a;
	lv_obj_get_coords(row, &a);
	const int32_t last = narrowed(row) ? a.x2 - LINE_CLEAR : a.x2; /* the last column it fills */
	if (code == LV_EVENT_COVER_CHECK) {
		lv_cover_check_info_t *info = lv_event_get_param(e);
		if (info->res == LV_COVER_RES_COVER && info->area->x2 > last) info->res = LV_COVER_RES_NOT_COVER;
		return;
	}
	lv_layer_t *layer = lv_event_get_layer(e);
	if (code == LV_EVENT_DRAW_MAIN_BEGIN) {
		clip_x2 = layer->_clip_area.x2;
		if (clip_x2 > last) layer->_clip_area.x2 = last; /* left of x1: nothing of it is drawn */
	} else {
		layer->_clip_area.x2 = clip_x2;
	}
}

/* The hairline runs to the row's right margin (KIT_MARGIN in), or, in a narrowed row, stops LINE_CLEAR short, clear of
 * the strip's letters; so does the row's background (on_narrow_draw, added the first time a row is narrow). */
static void fit_line(lv_obj_t *row, lv_obj_t *l) {
	int32_t w = lv_obj_get_width(row);
	if (w <= 0) return;
	bool narrow = narrowed(row);
	/* A full-width row's line ends at the right margin, as the header's hairline and the durations do. */
	int32_t len = w - (narrow ? LINE_CLEAR : KIT_MARGIN) - lv_obj_get_style_x(l, 0);
	if (len > 0 && lv_obj_get_style_width(l, 0) != len) lv_obj_set_width(l, len);
	if (!narrow) return;
	uint32_t n = lv_obj_get_event_count(row);
	for (uint32_t i = 0; i < n; i++)
		if (lv_event_dsc_get_cb(lv_obj_get_event_dsc(row, i)) == on_narrow_draw) return;
	static const lv_event_code_t codes[] = {LV_EVENT_DRAW_MAIN_BEGIN, LV_EVENT_DRAW_MAIN_END, LV_EVENT_COVER_CHECK};
	for (size_t i = 0; i < sizeof codes / sizeof codes[0]; i++) lv_obj_add_event_cb(row, on_narrow_draw, codes[i], NULL);
}

static void on_line_row_size(lv_event_t *e) {
	fit_line(lv_event_get_target_obj(e), lv_event_get_user_data(e));
}

lv_obj_t *rows_line(lv_obj_t *row, int32_t x) {
	lv_obj_t *l = kit_hairline(row, x, 0, 1, ROLE_SEP);
	/* As wide as the row from x until the row is laid out (the row clips what passes its edge); then fit_line. */
	lv_obj_set_width(l, lv_pct(100));
	lv_obj_align(l, LV_ALIGN_BOTTOM_LEFT, x, 0);
	lv_obj_add_event_cb(row, on_line_row_size, LV_EVENT_SIZE_CHANGED, l);
	return l;
}

/* Over a backdrop: a hairline ROLE_TEXT at OVER_LINE_OPA, a press ROLE_TEXT at OVER_PRESS_OPA (spec: about 13 %, a
 * translucent press), so what is under the list shows between and under the rows. */
#define OVER_LINE_OPA 33
#define OVER_PRESS_OPA 30

/* A local style prop set to v at sel, or (v < 0) taken off; nothing when it is so already (a bind invalidates nothing). */
static void local_opa(lv_obj_t *o, lv_style_prop_t prop, int v, lv_style_selector_t sel) {
	lv_style_value_t cur;
	bool has = lv_obj_get_local_style_prop(o, prop, &cur, sel) == LV_STYLE_RES_FOUND;
	if (v < 0) {
		if (has) lv_obj_remove_local_style_prop(o, prop, sel);
	} else if (!has || cur.num != v) {
		lv_obj_set_local_style_prop(o, prop, (lv_style_value_t){.num = v}, sel);
	}
}

void rows_line_over(lv_obj_t *line, bool over) {
	if (!line) return;
	style_bg(line, over ? ROLE_TEXT : ROLE_SEP);
	local_opa(line, LV_STYLE_BG_OPA, over ? OVER_LINE_OPA : -1, 0);
}

/* The row's hairline (rows_line): the one its size handler fits, or NULL. No flag marks it: the user flags are taken
 * (USER_4 is touch's TOUCH_FLAG_DRAGS). */
static lv_obj_t *row_line(lv_obj_t *row) {
	uint32_t n = lv_obj_get_event_count(row);
	for (uint32_t i = 0; i < n; i++) {
		lv_event_dsc_t *d = lv_obj_get_event_dsc(row, i);
		if (lv_event_dsc_get_cb(d) == on_line_row_size) return lv_event_dsc_get_user_data(d);
	}
	return NULL;
}

/* One pressable row (or a grid row's cell): its press, its hairline and its art's corners. */
static void over_one(lv_obj_t *r, uint32_t behind_rgb) {
	bool over = behind_rgb != 0;
	if (lv_obj_has_flag(r, LV_OBJ_FLAG_CLICKABLE)) {
		style_apply(r, PROP_BG, over ? ROLE_TEXT : ROLE_SURFACE, LV_STATE_PRESSED);
		local_opa(r, LV_STYLE_BG_OPA, over ? OVER_PRESS_OPA : -1, LV_STATE_PRESSED);
	}
	rows_line_over(row_line(r), over);
	uint32_t n = lv_obj_get_child_count(r);
	for (uint32_t i = 0; i < n; i++) {
		lv_obj_t *c = lv_obj_get_child(r, (int32_t)i);
		if (lv_obj_check_type(c, &lv_image_class) && lv_obj_get_user_data(c)) rows_art_set_bg_rgb(c, behind_rgb);
	}
}

void rows_set_over_backdrop(lv_obj_t *row, uint32_t behind_rgb) {
	if (!row) return;
	if (lv_obj_has_flag(row, LV_OBJ_FLAG_CLICKABLE)) {
		over_one(row, behind_rgb);
		return;
	}
	/* A grid row: its cells are the pressable parts. */
	uint32_t n = lv_obj_get_child_count(row);
	for (uint32_t i = 0; i < n; i++) over_one(lv_obj_get_child(row, (int32_t)i), behind_rgb);
}

/* Moves the hairline's start, when it is not there already. */
static void line_at(lv_obj_t *row, int32_t x) {
	lv_obj_t *l = lv_obj_get_child(row, LINE_CHILD);
	if (lv_obj_get_style_x(l, 0) == x) return;
	lv_obj_set_x(l, x);
	fit_line(row, l);
}

/* The pixels an art image draws, allocated lazily on bind and freed when its screen hides.
 * It draws dsc.header.w square, at most cap: one other than size is scaled once
 * from the size thumbnail when bound, never by LVGL as it draws. Its corners
 * are rounded into the pixels against the colour of what it sits on. The pixels are as night mode shows them
 * (tinted once, when copied), at the warmth recorded. */
enum { ART_LIST_NONE = 0, ART_LIST_LIVE = 1, ART_LIST_RELEASED = 2 };

typedef struct art {
	lv_image_dsc_t dsc;
	lv_obj_t *img;
	struct art *prev, *next;
	uint8_t list_state;
	int size;       /* the thumbnail size loaded */
	int cap;        /* the largest it is shown */
	int alloc_side; /* side px allocated in px (0 when px is NULL) */
	role_t bg;      /* what the art sits on */
	uint32_t bg_rgb; /* or this colour (0xRRGGBB, as shown: night-tinted already), when not 0 (rows_art_set_bg_rgb) */
	uint32_t baked; /* the colour the corners were blended with, or NO_RGB */
	int warmth;     /* the night tint the pixels have (nighttint_warmth) */
	bool circle;
	uint8_t corners; /* the corners rounded: bit 0 top-left, 1 top-right, 2 bottom-left, 3 bottom-right */
	char cover[17]; /* the cover key shown (or last shown before release); "" for a fill */
	char want[17];  /* the cover key last bound, whether it is in or not; "" none */
	uint32_t fill;  /* the fill colour, when cover is "" */
	uint16_t *px;   /* RGB565, alloc_side x alloc_side (NULL until bound, or after release) */
	uint16_t *raw;  /* the four corner squares as copied, before rounding (raw_r x raw_r each), after px */
	int raw_r;      /* their side when they hold the pixels shown, else 0 */
	bool solid;     /* drawn as a native rounded rect (a large placeholder): px not used */
} art_t;

#define ART_LOAD_MS 40 /* rows_art_load_under takes no longer than this and one cover */
#define NO_RGB 0xFFFFFFFFu /* never a 0xRRGGBB */

static art_t *art_lists[3]; /* [ART_LIST_LIVE] and [ART_LIST_RELEASED] */

static void art_set_list(art_t *a, uint8_t state) {
	if (a->list_state == state) return;
	if (a->list_state != ART_LIST_NONE) {
		if (a->prev) a->prev->next = a->next;
		else art_lists[a->list_state] = a->next;
		if (a->next) a->next->prev = a->prev;
		a->prev = a->next = NULL;
	}
	a->list_state = state;
	if (state != ART_LIST_NONE) {
		a->next = art_lists[state];
		if (a->next) a->next->prev = a;
		art_lists[state] = a;
	}
}

static void art_deleted(lv_event_t *e) {
	art_t *a = lv_event_get_user_data(e);
	art_set_list(a, ART_LIST_NONE);
	lv_image_cache_drop(&a->dsc);
	free(a->px);
	free(a);
}

/* The corner radius of a cover drawn shown px square (spec 4.4). */
static int radius_of(int shown) {
	return shown <= ART ? KIT_R_COVER_S : shown < 400 ? KIT_R_COVER_M : KIT_R_COVER_L;
}

/* The side of the corner squares kept for an art of cap px: its largest radius. */
static int raw_side(int cap) {
	return radius_of(cap) > cap / 2 ? cap / 2 : radius_of(cap);
}

/* A size x size picture's r x r corner block: bit 0 top-left, 1 top-right, 2 bottom-left, 3 bottom-right. */
static uint16_t *corner_at(uint16_t *px, int size, int r, int c) {
	return px + (c & 2 ? size - r : 0) * size + (c & 1 ? size - r : 0);
}

/* The colour the art's corners are blended with now. */
static uint32_t art_bg(const art_t *a) {
	return a->bg_rgb ? a->bg_rgb : style_rgb(a->bg);
}

static uint16_t rgb565(uint32_t rgb) {
	return (uint16_t)(((rgb >> 8) & 0xF800) | ((rgb >> 5) & 0x07E0) | ((rgb >> 3) & 0x001F));
}

/* Rounds the masked corners of what px holds against the background's colour now; an unmasked
 * corner keeps its pixels as they were. */
static void art_round(art_t *a) {
	uint32_t bg = art_bg(a);
	uint16_t v = a->bg_rgb ? rgb565(a->bg_rgb) : nighttint_px(bg); /* a backdrop's colour is tinted already */
	int size = (int)a->dsc.header.w, r = radius_of(size);
	if (a->circle) {
		pxscale_round_565(a->px, size, size / 2, v, v);
		a->raw_r = 0;
		a->baked = bg;
		a->warmth = nighttint_warmth();
		return;
	}
	if (r > size / 2) r = size / 2; /* pxscale_round_565 holds the radius to this too */
	uint16_t keep[4][KIT_R_COVER_L * KIT_R_COVER_L];
	for (int c = 0; c < 4; c++)
		if (r > 0 && !(a->corners >> c & 1))
			for (int y = 0; y < r; y++)
				memcpy(&keep[c][y * r], corner_at(a->px, size, r, c) + y * size, (size_t)r * sizeof **keep);
	a->raw_r = 0;
	if (r > 0 && r <= raw_side(a->alloc_side)) { /* the corners as they are, to round again into another background */
		for (int c = 0; c < 4; c++)
			for (int y = 0; y < r; y++)
				memcpy(a->raw + (size_t)c * r * r + (size_t)y * r, corner_at(a->px, size, r, c) + y * size,
					(size_t)r * sizeof *a->raw);
		a->raw_r = r;
	}
	pxscale_round_565(a->px, size, r, v, v);
	for (int c = 0; c < 4; c++)
		if (r > 0 && !(a->corners >> c & 1))
			for (int y = 0; y < r; y++)
				memcpy(corner_at(a->px, size, r, c) + y * size, &keep[c][y * r], (size_t)r * sizeof **keep);
	a->baked = bg;
	a->warmth = nighttint_warmth();
}

/* The corners rounded again, from their pixels before rounding, into the background now (a new background, or mask):
 * the pixels are not copied or scaled again. False when they are not kept. */
static bool art_reround(art_t *a) {
	if (!a->px) return false;
	int size = (int)a->dsc.header.w, r = a->raw_r;
	if (!r || r != (radius_of(size) > size / 2 ? size / 2 : radius_of(size))) return false;
	for (int c = 0; c < 4; c++)
		for (int y = 0; y < r; y++)
			memcpy(corner_at(a->px, size, r, c) + y * size, a->raw + (size_t)c * r * r + (size_t)y * r,
				(size_t)r * sizeof *a->raw);
	art_round(a);
	return true;
}

/* The frame behind an art, for its corners: the art's top-left at (x, y) of a stride x h RGB565 frame. */
typedef struct {
	const uint16_t *frame;
	int stride, x, y;
} over_t;

static uint16_t over_px(int x, int y, void *ud) {
	const over_t *o = ud;
	return o->frame[(size_t)(o->y + y) * (size_t)o->stride + (size_t)(o->x + x)];
}

void rows_art_round_over(lv_obj_t *art, const uint16_t *frame, int stride, int h, int x, int y) {
	art_t *a = art ? lv_obj_get_user_data(art) : NULL;
	if (!a || !a->px || !frame || a->solid || lv_obj_has_flag(art, LV_OBJ_FLAG_HIDDEN)) return; /* a solid placeholder blends natively */
	int size = (int)a->dsc.header.w, r = a->raw_r;
	if (!r || r != (radius_of(size) > size / 2 ? size / 2 : radius_of(size))) return; /* corners not kept */
	if (x < 0 || y < 0 || x + size > stride || y + size > h) return;
	uint16_t keep[4][KIT_R_COVER_L * KIT_R_COVER_L];
	for (int c = 0; c < 4; c++)
		for (int yy = 0; yy < r; yy++) {
			uint16_t *row = corner_at(a->px, size, r, c) + yy * size;
			if (!(a->corners >> c & 1)) memcpy(&keep[c][yy * r], row, (size_t)r * sizeof **keep);
			memcpy(row, a->raw + (size_t)c * r * r + (size_t)yy * r, (size_t)r * sizeof *a->raw);
		}
	over_t o = {frame, stride, x, y};
	pxscale_round_565_over(a->px, size, r, over_px, &o);
	for (int c = 0; c < 4; c++)
		if (!(a->corners >> c & 1))
			for (int yy = 0; yy < r; yy++)
				memcpy(corner_at(a->px, size, r, c) + yy * size, &keep[c][yy * r], (size_t)r * sizeof **keep);
	lv_image_cache_drop(&a->dsc);
	lv_obj_invalidate(art);
}

static void art_fill(art_t *a, uint32_t color) {
	uint16_t v = nighttint_px(color);
	a->cover[0] = '\0';
	a->fill = color;
	uint32_t n = a->dsc.header.w * a->dsc.header.h;
	uint16_t *p = a->px;
	if (n && ((uintptr_t)p & 2)) {
		*p++ = v;
		n--;
	}
	uint32_t vv = (uint32_t)v | ((uint32_t)v << 16);
	uint32_t *w = (uint32_t *)(void *)p;
	uint32_t nw = n >> 1, k = 0;
	for (; k + 4 <= nw; k += 4) {
		w[k] = vv;
		w[k + 1] = vv;
		w[k + 2] = vv;
		w[k + 3] = vv;
	}
	for (; k < nw; k++) w[k] = vv;
	if (n & 1) p[n - 1] = v;
	art_round(a);
}

static bool can_solid(const art_t *a) {
	return a->size > ART && a->corners == 0xF;
}

static void art_show_solid(lv_obj_t *img, art_t *a, uint32_t color) {
	int shown = (int)a->dsc.header.w, r = a->circle ? shown / 2 : radius_of(shown);
	if (r > shown / 2) r = shown / 2;
	a->cover[0] = '\0';
	a->fill = color;
	a->baked = art_bg(a);
	a->warmth = nighttint_warmth();
	a->raw_r = 0;
	if (!a->solid) {
		a->solid = true;
		lv_image_set_src(img, NULL);
		lv_obj_set_size(img, shown, shown);
		lv_obj_set_style_bg_opa(img, LV_OPA_COVER, 0);
		lv_obj_set_style_radius(img, r, 0);
	}
	lv_obj_set_style_bg_color(img, nighttint_color(color), 0);
}

static void art_show_image(lv_obj_t *img, art_t *a) {
	if (a->solid) {
		a->solid = false;
		lv_obj_set_style_bg_opa(img, LV_OPA_TRANSP, 0);
		lv_obj_set_style_radius(img, 0, 0);
		if (a->px) lv_image_set_src(img, &a->dsc);
	}
}

static bool art_ensure_px(art_t *a) {
	int side = (int)a->dsc.header.w;
	if (side < 1) return false;
	if (a->px && a->alloc_side >= side) return true;
	int rr = raw_side(side);
	size_t npix = (size_t)side * (size_t)side;
	uint16_t *buf = malloc((npix + 4 * (size_t)rr * (size_t)rr) * sizeof *buf);
	if (!buf) return false;
	lv_image_cache_drop(&a->dsc);
	free(a->px);
	a->px = buf;
	a->raw = buf + npix;
	a->raw_r = 0;
	a->alloc_side = side;
	a->dsc.data = (const uint8_t *)a->px;
	art_set_list(a, ART_LIST_LIVE);
	if (!a->solid) lv_image_set_src(a->img, &a->dsc); /* else art_show_image's, once px holds a cover */
	return true;
}

static bool art_visible_under(lv_obj_t *o, lv_obj_t *root) {
	for (; o; o = lv_obj_get_parent(o)) {
		if (o == root) return true;
		if (lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) return false;
	}
	return root == NULL;
}

lv_obj_t *rows_art_create_capped(lv_obj_t *parent, int size, int cap) {
	lv_obj_t *img = lv_image_create(parent);
	lv_obj_set_size(img, cap, cap);
	art_t *a = calloc(1, sizeof *a);
	if (!a) return img; /* no pixels: binding leaves it empty */
	a->img = img;
	a->dsc = (lv_image_dsc_t){
		.header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565, .w = cap, .h = cap, .stride = cap * 2},
		.data_size = (uint32_t)cap * cap * 2,
		.data = NULL,
	};
	a->size = size;
	a->cap = cap;
	a->bg = ROLE_BG;
	a->baked = NO_RGB;
	a->corners = 0xF;
	a->fill = style_rgb(ROLE_PRESSED);
	lv_obj_set_user_data(img, a);
	lv_obj_add_event_cb(img, art_deleted, LV_EVENT_DELETE, a);
	if (can_solid(a)) art_show_solid(img, a, a->fill);
	else if (art_visible_under(parent, NULL) && art_ensure_px(a)) art_fill(a, a->fill);
	else art_set_list(a, ART_LIST_RELEASED);
	return img;
}

lv_obj_t *rows_art_create(lv_obj_t *parent, int size) {
	return rows_art_create_capped(parent, size, size);
}

void rows_art_circle(lv_obj_t *art, bool circle) {
	art_t *d = lv_obj_get_user_data(art);
	if (!d || d->circle == circle) return;
	d->circle = circle;
	d->cover[0] = '\0';
	d->baked = NO_RGB;
	if (d->solid) lv_obj_set_style_radius(art, circle ? LV_RADIUS_CIRCLE : radius_of(d->dsc.header.w), 0);
}

void rows_art_set_bg(lv_obj_t *art, role_t bg) {
	art_t *d = lv_obj_get_user_data(art);
	if (!d || d->bg == bg) return;
	d->bg = bg; /* a cover is baked again when next bound */
	if (!d->px || d->solid) {
		d->baked = NO_RGB;
		return;
	}
	if (!d->cover[0]) {
		art_fill(d, d->fill);
		lv_image_cache_drop(&d->dsc);
		lv_obj_invalidate(art);
	}
}

void rows_art_set_bg_rgb(lv_obj_t *art, uint32_t rgb) {
	art_t *d = lv_obj_get_user_data(art);
	if (!d || d->bg_rgb == rgb) return;
	d->bg_rgb = rgb; /* a cover is baked again when next bound */
	if (!d->px || d->solid) {
		d->baked = NO_RGB;
		return;
	}
	if (!d->cover[0]) {
		art_fill(d, d->fill);
		lv_image_cache_drop(&d->dsc);
		lv_obj_invalidate(art);
	}
}

/* Draws art at shown x shown (at most its cap). What it showed is dropped,
 * to be scaled again by the next bind. */
void rows_art_set_shown(lv_obj_t *art, int shown) {
	art_t *d = lv_obj_get_user_data(art);
	if (!d || shown > d->cap || shown < 1 || (int)d->dsc.header.w == shown) return;
	lv_image_cache_drop(&d->dsc);
	d->dsc.header.w = d->dsc.header.h = (uint32_t)shown;
	d->dsc.header.stride = (uint32_t)shown * 2;
	d->dsc.data_size = (uint32_t)shown * (uint32_t)shown * 2;
	lv_obj_set_size(art, shown, shown);
	if (can_solid(d)) {
		d->solid = false; /* force size & radius refresh */
		art_show_solid(art, d, d->fill);
		return;
	}
	art_show_image(art, d);
	if (!d->px) {
		d->cover[0] = '\0';
		d->baked = NO_RGB;
		return;
	}
	if (!art_ensure_px(d)) return;
	art_fill(d, d->fill);
	lv_image_set_src(art, &d->dsc); /* takes the new header */
}

/* The size thumbnail into px at the shown size: a copy when that is the size, else a scale through one buffer the UI
 * thread keeps for it (as large as the largest thumbnail scaled). now: read here if it is not in the cache. */
static bool art_copy(art_t *d, const char *key, bool now) {
	bool (*copy)(const char *key, int size, uint16_t *px) = now ? thumbs_load_now : thumbs_copy;
	int shown = (int)d->dsc.header.w;
	if (shown == d->size) return copy(key, d->size, d->px);
	static uint16_t *scratch;
	static int scratch_size;
	if (scratch_size < d->size) {
		uint16_t *p = realloc(scratch, (size_t)d->size * (size_t)d->size * sizeof *p);
		if (!p) return false;
		scratch = p;
		scratch_size = d->size;
	}
	if (!copy(key, d->size, scratch)) return false;
	pxscale_565(scratch, d->size, d->px, shown);
	return true;
}

/* What art_copy put in px, a cover of this key, is shown. */
static void art_show_cover(lv_obj_t *art, art_t *d, const char *key) {
	if (key != d->cover) snprintf(d->cover, sizeof d->cover, "%s", key);
	int shown = (int)d->dsc.header.w;
	nighttint_buf(d->px, shown, shown, shown);
	art_round(d);
	art_show_image(art, d);
}

/* What already shows, on the background it was rounded against, is neither copied nor redrawn
 * again; a fill still asks thumbs_copy, which queues the load. After an appearance switch (or a night tint) the
 * background differs, so the next bind copies and rounds again. */
bool rows_art_bind(lv_obj_t *art, const lib_album_t *a) {
	art_t *d = lv_obj_get_user_data(art);
	if (!d) return false;
	bool cover = a && a->cover[0];
	snprintf(d->want, sizeof d->want, "%s", cover ? a->cover : "");
	bool same_bg = d->px && d->baked == art_bg(d) && d->warmth == nighttint_warmth();
	if (cover && same_bg && strcmp(d->cover, a->cover) == 0) return false;
	/* The same cover on another background (an album page's backdrop came in): only its corners are rounded again. */
	if (d->px && cover && strcmp(d->cover, a->cover) == 0 && d->warmth == nighttint_warmth() && art_reround(d)) {
		lv_image_cache_drop(&d->dsc);
		lv_obj_invalidate(art);
		return true;
	}
	bool had_px = d->px != NULL;
	if (!art_ensure_px(d)) return false;
	if (cover && art_copy(d, a->cover, false)) {
		if (a->color) d->fill = a->color;
		art_show_cover(art, d, a->cover);
	} else if (had_px && cover && strcmp(d->cover, a->cover) == 0) {
		return false; /* this cover again, under another tint or background, but out of the cache: it shows as it was
			 * until the load's art_ready binds it again (not the placeholder for a moment) */
	} else {
		uint32_t fill = cover && a->color ? a->color : style_rgb(ROLE_PRESSED);
		if (can_solid(d)) {
			if (d->solid && d->fill == fill && d->warmth == nighttint_warmth()) return false;
			art_show_solid(art, d, fill);
			return true;
		}
		if (had_px && !d->cover[0] && !d->solid && d->fill == fill && same_bg) return false;
		art_fill(d, fill);
		art_show_image(art, d);
	}
	lv_image_cache_drop(&d->dsc);
	lv_obj_invalidate(art);
	return true;
}

static bool art_under(lv_obj_t *o, lv_obj_t *root) {
	for (; o; o = lv_obj_get_parent(o))
		if (o == root) return true;
	return false;
}

void rows_art_release_under(lv_obj_t *root) {
	if (!root) return;
	for (art_t *a = art_lists[ART_LIST_LIVE], *next; a; a = next) {
		next = a->next;
		if (!art_under(a->img, root)) continue;
		lv_image_cache_drop(&a->dsc);
		lv_image_set_src(a->img, NULL);
		free(a->px);
		a->px = NULL;
		a->raw = NULL;
		a->raw_r = 0;
		a->alloc_side = 0;
		a->dsc.data = NULL;
		a->baked = NO_RGB;
		art_set_list(a, ART_LIST_RELEASED);
	}
}

void rows_art_restore_under(lv_obj_t *root) {
	if (!root) return;
	for (art_t *a = art_lists[ART_LIST_RELEASED], *next; a; a = next) {
		next = a->next;
		if (a->solid || !art_visible_under(a->img, root)) continue;
		if (!art_ensure_px(a)) continue;
		if (a->cover[0] && art_copy(a, a->cover, false)) {
			art_show_cover(a->img, a, a->cover);
		} else if (can_solid(a)) {
			art_show_solid(a->img, a, a->fill);
		} else {
			art_fill(a, a->fill);
		}
		lv_image_cache_drop(&a->dsc);
		lv_obj_invalidate(a->img);
	}
}

static bool art_on_screen(const art_t *a) {
	lv_area_t c;
	lv_obj_get_coords(a->img, &c);
	int32_t bottom = kit_content_bottom() > KIT_CONTENT_BOTTOM ? 800 : KIT_MINI_Y; /* the mini player's top, or the screen's end */
	return c.y2 >= KIT_STATUS_H + KIT_TOPBAR_H && c.y1 < bottom && c.x2 >= 0 && c.x1 < W;
}

void rows_art_load_under(lv_obj_t *root) {
	if (!root) return;
	lv_obj_update_layout(root);
	uint32_t t0 = lv_tick_get();
	int n = 0;
	for (int list = ART_LIST_LIVE; list <= ART_LIST_RELEASED; list++)
		for (art_t *a = art_lists[list], *next; a; a = next) {
			next = a->next;
			if (!a->want[0] || (a->px && strcmp(a->cover, a->want) == 0) || !art_visible_under(a->img, root) ||
				!art_on_screen(a) || thumbs_failed(a->want, a->size)) continue;
			if (n && lv_tick_elaps(t0) >= ART_LOAD_MS) return; /* the rest come from the loader, as they do on a new page */
			if (!art_ensure_px(a) || !art_copy(a, a->want, true)) continue;
			n++;
			art_show_cover(a->img, a, a->want);
			lv_image_cache_drop(&a->dsc);
			lv_obj_invalidate(a->img);
		}
	if (n) printf("rows: %d covers loaded at show in %u ms\n", n, (unsigned)lv_tick_elaps(t0));
}

#define CHEV_CHILD 5               /* an album row's chevron, after the hairline (rows_album_set_chevron) */
#define CHEV LV_OBJ_FLAG_USER_2    /* marks that chevron */

/* The chevron of an album row, when it has one on. */
static lv_obj_t *album_chevron(lv_obj_t *row) {
	lv_obj_t *c = lv_obj_get_child(row, CHEV_CHILD);
	return c && lv_obj_has_flag(c, CHEV) && !lv_obj_has_flag(c, LV_OBJ_FLAG_HIDDEN) ? c : NULL;
}

/* Where an album row's text and badge end: the margin, or the chevron's room before it. */
static int32_t album_end(lv_obj_t *row) {
	lv_obj_t *c = album_chevron(row);
	return END(lv_obj_get_width(row)) - (c ? lv_obj_get_width(c) + GAP : 0);
}

/* An album row's line ends before its badge, which is as wide as its text. */
static void album_line_width(lv_obj_t *row) {
	lv_obj_t *b = lv_obj_get_child(row, 3);
	int32_t w = album_end(row) - ROWS_TEXT_X;
	if (!lv_obj_has_flag(b, LV_OBJ_FLAG_HIDDEN)) {
		lv_point_t sz;
		lv_text_get_size(&sz, lv_label_get_text(b), lv_obj_get_style_text_font(b, 0),
			lv_obj_get_style_text_letter_space(b, 0), 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
		w -= sz.x + lv_obj_get_style_pad_left(b, 0) + lv_obj_get_style_pad_right(b, 0) +
			2 * lv_obj_get_style_border_width(b, 0) + GAP;
	}
	set_w(lv_obj_get_child(row, 2), w);
}

/* The row's right-hand parts for its width and chevron: title, line, badge and chevron. */
static void album_layout(lv_obj_t *r) {
	lv_obj_t *c = album_chevron(r);
	if (c) lv_obj_set_pos(c, END(lv_obj_get_width(r)) - lv_obj_get_width(c), (KIT_ROW_H - lv_obj_get_height(c)) / 2);
	lv_obj_set_style_translate_x(lv_obj_get_child(r, 3), c ? -(lv_obj_get_width(c) + GAP) : 0, 0);
	set_w(lv_obj_get_child(r, 1), album_end(r) - ROWS_TEXT_X);
	album_line_width(r);
}

static void album_size(lv_event_t *e) {
	album_layout(lv_event_get_target(e));
}

lv_obj_t *rows_make_album(void *ud, lv_obj_t *parent) {
	(void)ud;
	lv_obj_t *r = row_base(parent);
	lv_obj_t *art = rows_art_create(r, ART);
	lv_obj_set_pos(art, KIT_MARGIN, (KIT_ROW_H - ART) / 2);
	row_label(r, type_body, ROLE_TEXT, ROWS_TEXT_X, title_y(KIT_ROW_H), W - KIT_MARGIN - ROWS_TEXT_X, LV_TEXT_ALIGN_LEFT);
	row_label(r, type_secondary, ROLE_TEXT_DIM, ROWS_TEXT_X, sub_y(KIT_ROW_H), W - KIT_MARGIN - ROWS_TEXT_X, LV_TEXT_ALIGN_LEFT);
	/* The format ("FLAC 16/44.1"): a badge on the line's centre, its right edge at the margin. */
	lv_obj_t *b = kit_badge(r, "");
	lv_obj_add_flag(b, BADGE | LV_OBJ_FLAG_HIDDEN);
	int32_t bh = line_h(type_caption) + lv_obj_get_style_pad_top(b, 0) + lv_obj_get_style_pad_bottom(b, 0) +
		2 * lv_obj_get_style_border_width(b, 0);
	lv_obj_align(b, LV_ALIGN_TOP_RIGHT, -KIT_MARGIN, sub_y(KIT_ROW_H) + (line_h(type_secondary) - bh) / 2);
	rows_line(r, ROWS_TEXT_X);
	lv_obj_add_event_cb(r, album_size, LV_EVENT_SIZE_CHANGED, NULL);
	return r;
}

#define CELL_W 220
#define CELL_ART 220
#define CELL_TITLE_Y 228
#define CELL_ARTIST_Y 262

static void pair_size(lv_event_t *e) {
	lv_obj_t *row = lv_event_get_target(e);
	/* Keep the left gutter and column gap; sit closer to a visible A-Z strip. */
	int right = lv_obj_get_width(row) < W ? 4 : 16;
	int w = (lv_obj_get_width(row) - 16 - ROWS_GRID_GAP - right) / 2;
	for (int c = 0; c < 2; c++) {
		lv_obj_t *cell = lv_obj_get_child(row, c), *art = lv_obj_get_child(cell, 0);
		lv_obj_set_pos(cell, 16 + c * (w + ROWS_GRID_GAP), 0);
		lv_obj_set_size(cell, w, ROWS_GRID_H);
		/* Beside the strip the cell is narrower than the 220 px thumbnail:
		 * each cover is scaled once as it binds, not as every frame draws. */
		rows_art_set_shown(art, w < CELL_ART ? w : CELL_ART);
		lv_obj_set_width(lv_obj_get_child(cell, 1), w);
		lv_obj_set_y(lv_obj_get_child(cell, 1), w + CELL_TITLE_Y - CELL_ART);
		lv_obj_set_width(lv_obj_get_child(cell, 2), w);
		lv_obj_set_y(lv_obj_get_child(cell, 2), w + CELL_ARTIST_Y - CELL_ART);
	}
}

lv_obj_t *rows_make_album_pair(void *ud, lv_obj_t *parent) {
	(void)ud;
	lv_obj_t *r = lv_obj_create(parent);
	lv_obj_remove_style_all(r);
	lv_obj_set_size(r, W, ROWS_GRID_H);
	lv_obj_remove_flag(r, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	for (int c = 0; c < 2; c++) {
		lv_obj_t *cell = row_base(r);
		lv_obj_set_pos(cell, c ? 244 : 16, 0);
		lv_obj_set_size(cell, CELL_W, ROWS_GRID_H);
		lv_obj_set_scroll_dir(cell, LV_DIR_NONE);
		lv_obj_t *art = rows_art_create(cell, CELL_ART);
		lv_obj_set_pos(art, 0, 0);
		row_label(cell, type_secondary, ROLE_TEXT, 0, CELL_TITLE_Y, CELL_W, LV_TEXT_ALIGN_LEFT);
		row_label(cell, type_secondary, ROLE_TEXT_DIM, 0, CELL_ARTIST_Y, CELL_W, LV_TEXT_ALIGN_LEFT);
	}
	lv_obj_add_event_cb(r, pair_size, LV_EVENT_SIZE_CHANGED, NULL);
	return r;
}

void rows_album_pair_text_clear(lv_obj_t *row, int32_t clear) {
	lv_obj_t *cell = lv_obj_get_child(row, 1);
	if (!cell) return;
	int32_t w = lv_obj_get_style_width(cell, 0) - clear;
	if (lv_obj_get_style_width(lv_obj_get_child(cell, 1), 0) == w) return; /* as it was: nothing to lay out */
	lv_obj_set_width(lv_obj_get_child(cell, 1), w);
	lv_obj_set_width(lv_obj_get_child(cell, 2), w);
}

/* A text row's title and line run from where they start to the margin. */
static void text_size(lv_event_t *e) {
	lv_obj_t *r = lv_event_get_target(e);
	for (int c = 1; c <= 2; c++) {
		lv_obj_t *l = lv_obj_get_child(r, c);
		set_w(l, END(lv_obj_get_width(r)) - lv_obj_get_style_x(l, 0));
	}
}

lv_obj_t *rows_make_text(void *ud, lv_obj_t *parent) {
	(void)ud;
	lv_obj_t *r = row_base(parent);
	unused(r);
	row_label(r, type_body, ROLE_TEXT, KIT_MARGIN, title_y(KIT_ROW_H), W - 2 * KIT_MARGIN, LV_TEXT_ALIGN_LEFT);
	row_label(r, type_secondary, ROLE_TEXT_DIM, KIT_MARGIN, sub_y(KIT_ROW_H), W - 2 * KIT_MARGIN, LV_TEXT_ALIGN_LEFT);
	unused(r);
	rows_line(r, KIT_MARGIN);
	lv_obj_add_event_cb(r, text_size, LV_EVENT_SIZE_CHANGED, NULL);
	return r;
}

void rows_text_inset(lv_obj_t *row, int32_t x) {
	for (int c = 1; c <= 2; c++) {
		lv_obj_t *l = lv_obj_get_child(row, c);
		if (lv_obj_get_style_x(l, 0) != x) lv_obj_set_x(l, x);
		set_w(l, END(lv_obj_get_width(row)) - x); /* a row not sized yet: text_size does it */
	}
	line_at(row, x);
}

/* A track or numbered row's title runs to what its right-hand label shows. */
static void fit_title(lv_obj_t *r) {
	lv_obj_t *title = lv_obj_get_child(r, 1), *right = lv_obj_get_child(r, 3);
	set_w(title, END(lv_obj_get_width(r)) - rows_right_room(lv_label_get_text(right)) - lv_obj_get_style_x(title, 0));
}

/* A track row's title, line and duration follow the row's width (the A-Z strip or the fast-scroll bar narrows it);
 * so do a numbered row's title and duration (its child 2 is a stand-in). */
static void track_size(lv_event_t *e) {
	lv_obj_t *r = lv_event_get_target(e);
	int32_t end = END(lv_obj_get_width(r)), x = lv_obj_get_style_x(lv_obj_get_child(r, 1), 0);
	fit_title(r);
	set_w(lv_obj_get_child(r, 2), end - x);
	lv_obj_t *right = lv_obj_get_child(r, 3);
	if (lv_obj_get_style_x(right, 0) != end - ROWS_RIGHT_W) lv_obj_set_x(right, end - ROWS_RIGHT_W);
}

static lv_obj_t *make_track(lv_obj_t *parent, bool with_art) {
	int end = END(W);
	lv_obj_t *r = row_base(parent);
	if (with_art) {
		lv_obj_t *art = rows_art_create(r, ART);
		lv_obj_set_pos(art, KIT_MARGIN, (KIT_ROW_H - ART) / 2);
	} else {
		unused(r);
	}
	int x = with_art ? ROWS_TEXT_X : KIT_MARGIN;
	row_label(r, type_body, ROLE_TEXT, x, title_y(KIT_ROW_H), end - ROWS_RIGHT_W - GAP - x, LV_TEXT_ALIGN_LEFT);
	row_label(r, type_secondary, ROLE_TEXT_DIM, x, sub_y(KIT_ROW_H), end - x, LV_TEXT_ALIGN_LEFT);
	row_label(r, type_secondary, ROLE_TEXT_DIM, end - ROWS_RIGHT_W, beside_y(KIT_ROW_H), ROWS_RIGHT_W, LV_TEXT_ALIGN_RIGHT);
	rows_line(r, x);
	lv_obj_add_event_cb(r, track_size, LV_EVENT_SIZE_CHANGED, NULL);
	return r;
}

lv_obj_t *rows_make_track(void *ud, lv_obj_t *parent) {
	(void)ud;
	return make_track(parent, false);
}

lv_obj_t *rows_make_track_art(void *ud, lv_obj_t *parent) {
	(void)ud;
	return make_track(parent, true);
}

lv_obj_t *rows_make_numbered(void *ud, lv_obj_t *parent) {
	(void)ud;
	int end = END(W);
	lv_obj_t *r = row_base(parent);
	/* The number is left-aligned in its column, so 1-9 sit flush with the margin too. */
	row_label(r, type_secondary, ROLE_TEXT_DIM, KIT_MARGIN, alone_y(KIT_ROW_H, type_secondary), NUM_W, LV_TEXT_ALIGN_LEFT);
	row_label(r, type_body, ROLE_TEXT, NUM_TEXT_X, alone_y(KIT_ROW_H, type_body), end - ROWS_RIGHT_W - GAP - NUM_TEXT_X,
		LV_TEXT_ALIGN_LEFT);
	unused(r);
	row_label(r, type_secondary, ROLE_TEXT_DIM, end - ROWS_RIGHT_W, alone_y(KIT_ROW_H, type_secondary), ROWS_RIGHT_W,
		LV_TEXT_ALIGN_RIGHT);
	rows_line(r, NUM_TEXT_X);
	lv_obj_add_event_cb(r, track_size, LV_EVENT_SIZE_CHANGED, NULL);
	return r;
}

/* Child i's text; a stand-in or the art is not a label and is left alone. A row bound again with what it shows
 * (every visible row at a track change, for the one that plays) lays nothing out again and draws nothing. */
static void set_text(lv_obj_t *row, int i, const char *text) {
	lv_obj_t *l = lv_obj_get_child(row, i);
	if (text && lv_obj_check_type(l, &lv_label_class)) kit_label_set(l, text);
}

/* A number label: while its row's track plays (the title in the accent) the level icon in the
 * accent, else the lead (NULL: as it is) in Secondary text_dim. The font and colour change only
 * when that switches, and the label stays centred in its row for either font. */
static void bind_number(lv_obj_t *l, const char *lead, role_t title_role) {
	bool playing = title_role == ROLE_ACCENT;
	if (playing != (lv_obj_get_style_text_font(l, 0) == &icons_f24)) {
		const lv_font_t *f = playing ? &icons_f24 : type_secondary;
		style_text(l, f, playing ? ROLE_ACCENT : ROLE_TEXT_DIM);
		lv_obj_set_y(l, alone_y(KIT_ROW_H, f)); /* numbered and grouped rows are KIT_ROW_H tall */
		if (!lead) lead = ""; /* not the icon any more */
	}
	if (playing) lead = ICON_CHART_BAR;
	if (lead) kit_label_set(l, lead);
}

/* The right-hand label; a badge shows only with text, and the line beside it makes room. */
static void set_right(lv_obj_t *row, const char *text) {
	lv_obj_t *r = lv_obj_get_child(row, 3);
	if (!text || !lv_obj_check_type(r, &lv_label_class)) return;
	kit_label_set(r, text);
	if (lv_obj_has_flag(r, BADGE)) {
		show(r, text[0] != '\0');
		album_line_width(row);
	}
}

static bool has_event(lv_obj_t *row, lv_event_cb_t cb) {
	uint32_t n = lv_obj_get_event_count(row);
	for (uint32_t i = 0; i < n; i++)
		if (lv_event_dsc_get_cb(lv_obj_get_event_dsc(row, i)) == cb) return true;
	return false;
}

/* A row of a title over a line (rows_make_text, _album, _track, _track_art), by its size handler, as row_line finds the
 * hairline. The numbered row shares the track's, but its child 2 is a stand-in; book and grouped rows have their own. */
static bool two_lines(lv_obj_t *row) {
	if (!lv_obj_check_type(lv_obj_get_child(row, 2), &lv_label_class)) return false;
	return has_event(row, text_size) || has_event(row, track_size) || has_event(row, album_size);
}

static void set_y(lv_obj_t *o, int32_t y) {
	if (lv_obj_get_style_y(o, 0) != y) lv_obj_set_y(o, y);
}

/* With no line under it the title, and a duration beside it, are centred in the row; with one, back in their places.
 * A badge that shows is on the line's place and keeps the title over it. */
static void fit_lines(lv_obj_t *row) {
	if (!two_lines(row)) return;
	lv_obj_t *sub = lv_obj_get_child(row, 2), *right = lv_obj_get_child(row, 3);
	bool badge = lv_obj_has_flag(right, BADGE);
	bool alone = lv_label_get_text(sub)[0] == '\0' && !(badge && !lv_obj_has_flag(right, LV_OBJ_FLAG_HIDDEN));
	show(sub, !alone);
	set_y(lv_obj_get_child(row, 1), alone ? alone_y(KIT_ROW_H, type_body) : title_y(KIT_ROW_H)); /* they are KIT_ROW_H tall */
	if (!badge && lv_obj_check_type(right, &lv_label_class))
		set_y(right, alone ? alone_y(KIT_ROW_H, type_secondary) : beside_y(KIT_ROW_H));
}

void rows_bind(lv_obj_t *row, const char *lead, const char *title, role_t title_role, const char *sub, const char *right) {
	lv_obj_t *l = lv_obj_get_child(row, 0);
	if (lv_obj_check_type(l, &lv_label_class)) bind_number(l, lead, title_role);
	set_text(row, 1, title);
	if (title) style_apply(lv_obj_get_child(row, 1), PROP_TEXT, title_role, 0);
	set_text(row, 2, sub);
	set_right(row, right);
	if (has_event(row, track_size)) fit_title(row);
	fit_lines(row);
}

lv_obj_t *rows_bar_create(lv_obj_t *parent, int x, int y, int w) {
	lv_obj_t *b = lv_bar_create(parent);
	lv_obj_remove_flag(b, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_pos(b, x, y);
	lv_obj_set_size(b, w, BOOK_BAR_H);
	lv_bar_set_range(b, 0, 1000);
	lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
	lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, LV_PART_INDICATOR);
	style_apply(b, PROP_BG, ROLE_PRESSED, 0);
	style_apply(b, PROP_BG, ROLE_ACCENT, LV_PART_INDICATOR);
	return b;
}

void rows_bar_set(lv_obj_t *bar, uint64_t done, uint64_t total) {
	lv_bar_set_value(bar, total ? (int32_t)(done * 1000 / total) : 0, LV_ANIM_OFF);
}

/* A book's cover as the album art binds it. */
void rows_art_bind_book(lv_obj_t *art, const lib_book_t *b) {
	lib_album_t a;
	memset(&a, 0, sizeof a);
	if (b) snprintf(a.cover, sizeof a.cover, "%s", b->cover);
	rows_art_bind(art, b ? &a : NULL);
}

#define BOOK_BAR_CHILD 5

/* A book row's title, line and bar follow the row's width (the fast-scroll bar narrows it). */
static void book_size(lv_event_t *e) {
	lv_obj_t *r = lv_event_get_target(e);
	int32_t w = END(lv_obj_get_width(r)) - ROWS_TEXT_X;
	set_w(lv_obj_get_child(r, 1), w);
	set_w(lv_obj_get_child(r, 2), w);
	set_w(lv_obj_get_child(r, BOOK_BAR_CHILD), w);
}

lv_obj_t *rows_make_book(void *ud, lv_obj_t *parent) {
	(void)ud;
	/* The title, the line and the bar, centred together. */
	int32_t h = KIT_ROW_BOOK_H, w = END(W) - ROWS_TEXT_X;
	int32_t y = (h - line_h(type_body) - line_h(type_secondary) - BOOK_BAR_GAP - BOOK_BAR_H) / 2;
	lv_obj_t *r = row_base(parent);
	lv_obj_t *art = rows_art_create(r, ART);
	lv_obj_set_pos(art, KIT_MARGIN, (h - ART) / 2);
	row_label(r, type_body, ROLE_TEXT, ROWS_TEXT_X, y, w, LV_TEXT_ALIGN_LEFT);
	y += line_h(type_body);
	row_label(r, type_secondary, ROLE_TEXT_DIM, ROWS_TEXT_X, y, w, LV_TEXT_ALIGN_LEFT);
	y += line_h(type_secondary) + BOOK_BAR_GAP;
	unused(r);
	rows_line(r, ROWS_TEXT_X);
	rows_bar_create(r, ROWS_TEXT_X, y, w);
	lv_obj_add_event_cb(r, book_size, LV_EVENT_SIZE_CHANGED, NULL);
	return r;
}

void rows_bind_book_lead(lv_obj_t *row, const lib_book_t *b, const userdata_book_t *saved, const char *lead) {
	uint64_t done, total;
	char line[300];
	bookload_progress(ui_library(), b, saved, &done, &total);
	bookprog_line(line, sizeof line, lead, done, total, saved);
	rows_art_bind_book(lv_obj_get_child(row, 0), b);
	rows_bind(row, NULL, b->title, ROLE_TEXT, line, NULL);
	rows_bar_set(lv_obj_get_child(row, BOOK_BAR_CHILD), done, total);
}

void rows_bind_book(lv_obj_t *row, const lib_book_t *b, const userdata_book_t *saved) {
	char shown[128];
	rows_bind_book_lead(row, b, saved, fmt_shown_name(b->author, shown, sizeof shown));
}

/* ---- grouped rows ----------------------------------------------------------- */

enum { G_ART, G_TITLE, G_SUB, G_RIGHT, G_LINE, G_NUMBER }; /* child order */

lv_obj_t *rows_make_grouped(void *ud, lv_obj_t *parent) {
	(void)ud;
	lv_obj_t *r = row_base(parent);
	lv_obj_t *art = rows_art_create(r, ART);
	lv_obj_set_pos(art, KIT_MARGIN, (KIT_ROW_H - ART) / 2);
	rows_art_set_bg(art, ROLE_SURFACE); /* it shows on the header only */
	row_label(r, type_body, ROLE_TEXT, KIT_MARGIN, title_y(KIT_ROW_H), 336, LV_TEXT_ALIGN_LEFT);
	row_label(r, type_secondary, ROLE_TEXT_DIM, KIT_MARGIN, sub_y(KIT_ROW_H), 336, LV_TEXT_ALIGN_LEFT);
	row_label(r, type_secondary, ROLE_TEXT_DIM, END(W) - ROWS_RIGHT_W, beside_y(KIT_ROW_H), ROWS_RIGHT_W, LV_TEXT_ALIGN_RIGHT);
	rows_line(r, KIT_MARGIN);
	row_label(r, type_secondary, ROLE_TEXT_DIM, KIT_MARGIN, alone_y(KIT_ROW_H, type_secondary), NUM_W, LV_TEXT_ALIGN_LEFT);
	return r;
}

/* Moves and sizes a label; LVGL sets nothing that is set already, so a bind that keeps the form invalidates
 * nothing. Not against where it lies: a row bound twice before a layout pass (a track, a disc's heading, a track
 * again) still lies where it was, and the second bind would leave the heading's place set, its title over the number. */
static void place(lv_obj_t *o, int x, int y, int w) {
	lv_obj_set_pos(o, x, y);
	lv_obj_set_width(o, w);
}

/* The header on surface (pressed: pressed), the tracks on the page (pressed: surface); a style that
 * is already there is not applied again. */
static void group_bg(lv_obj_t *row, bool header) {
	if (header) style_pressable(row, ROLE_SURFACE, ROLE_PRESSED);
	else style_press_only(row, ROLE_SURFACE);
	local_opa(row, LV_STYLE_BG_OPA, -1, 0); /* a heading over a backdrop's faint band */
	local_opa(row, LV_STYLE_BG_OPA, -1, LV_STATE_PRESSED);
}

void rows_bind_group_header(lv_obj_t *row, const lib_album_t *a, const char *line) {
	int32_t w = END(lv_obj_get_width(row)) - ROWS_TEXT_X;
	lv_obj_t *art = lv_obj_get_child(row, G_ART);
	show(art, true);
	rows_art_bind(art, a);
	show(lv_obj_get_child(row, G_RIGHT), false);
	show(lv_obj_get_child(row, G_NUMBER), false);
	show(lv_obj_get_child(row, G_LINE), false); /* the surface band is its own divider */
	show(lv_obj_get_child(row, G_SUB), true);
	place(lv_obj_get_child(row, G_TITLE), ROWS_TEXT_X, title_y(KIT_ROW_H), w);
	place(lv_obj_get_child(row, G_SUB), ROWS_TEXT_X, sub_y(KIT_ROW_H), w);
	group_bg(row, true);
	rows_bind(row, NULL, a->title, ROLE_TEXT, line, "");
}

void rows_bind_group_track(lv_obj_t *row, const char *title, role_t title_role, const char *sub, const char *right) {
	int32_t end = END(lv_obj_get_width(row));
	show(lv_obj_get_child(row, G_ART), false);
	show(lv_obj_get_child(row, G_NUMBER), false);
	show(lv_obj_get_child(row, G_SUB), true);
	show(lv_obj_get_child(row, G_LINE), true);
	lv_obj_t *r = lv_obj_get_child(row, G_RIGHT);
	show(r, true);
	place(lv_obj_get_child(row, G_TITLE), KIT_MARGIN, title_y(KIT_ROW_H), end - rows_right_room(right) - KIT_MARGIN);
	place(lv_obj_get_child(row, G_SUB), KIT_MARGIN, sub_y(KIT_ROW_H), end - KIT_MARGIN);
	place(r, end - ROWS_RIGHT_W, beside_y(KIT_ROW_H), ROWS_RIGHT_W);
	line_at(row, KIT_MARGIN);
	group_bg(row, false);
	rows_bind(row, NULL, title, title_role, sub ? sub : "", right);
	set_text(row, G_NUMBER, "");
}

void rows_bind_group_numbered(lv_obj_t *row, const char *number, const char *title, role_t title_role, const char *right) {
	int32_t end = END(lv_obj_get_width(row));
	show(lv_obj_get_child(row, G_ART), false);
	show(lv_obj_get_child(row, G_SUB), false);
	show(lv_obj_get_child(row, G_LINE), true);
	lv_obj_t *n = lv_obj_get_child(row, G_NUMBER), *r = lv_obj_get_child(row, G_RIGHT);
	show(n, true);
	show(r, true);
	lv_obj_set_x(n, KIT_MARGIN); /* its y: bind_number keeps it centred for its font */
	lv_obj_set_width(n, NUM_W);
	place(lv_obj_get_child(row, G_TITLE), NUM_TEXT_X, alone_y(KIT_ROW_H, type_body), end - rows_right_room(right) - NUM_TEXT_X);
	place(r, end - ROWS_RIGHT_W, alone_y(KIT_ROW_H, type_secondary), ROWS_RIGHT_W);
	line_at(row, NUM_TEXT_X);
	group_bg(row, false);
	rows_bind(row, NULL, title, title_role, "", right);
	bind_number(n, number, title_role);
}

void rows_group_line(lv_obj_t *row, bool on) {
	show(lv_obj_get_child(row, G_LINE), on);
}

/* A heading's band over a backdrop: ROLE_TEXT at this opacity, between the hairline's and a press's. */
#define OVER_BAND_OPA 20

void rows_bind_group_heading(lv_obj_t *row, const char *title, const char *line, uint32_t behind_rgb) {
	int32_t w = END(lv_obj_get_width(row)) - KIT_MARGIN;
	show(lv_obj_get_child(row, G_ART), false);
	show(lv_obj_get_child(row, G_RIGHT), false);
	show(lv_obj_get_child(row, G_NUMBER), false);
	show(lv_obj_get_child(row, G_LINE), false); /* the band is its own divider */
	show(lv_obj_get_child(row, G_SUB), true);
	place(lv_obj_get_child(row, G_TITLE), KIT_MARGIN, title_y(KIT_ROW_H), w);
	place(lv_obj_get_child(row, G_SUB), KIT_MARGIN, sub_y(KIT_ROW_H), w);
	bool over = behind_rgb != 0;
	role_t band = over ? ROLE_TEXT : ROLE_SURFACE;
	style_pressable(row, band, band); /* not a button: a press looks as the rest */
	local_opa(row, LV_STYLE_BG_OPA, over ? OVER_BAND_OPA : -1, 0);
	local_opa(row, LV_STYLE_BG_OPA, over ? OVER_BAND_OPA : -1, LV_STATE_PRESSED);
	rows_bind(row, NULL, title, ROLE_TEXT, line, "");
	set_text(row, G_NUMBER, "");
}

void rows_clear(lv_obj_t *row) {
	lv_obj_t *lead = lv_obj_get_child(row, 0);
	if (lv_obj_check_type(lead, &lv_image_class)) rows_art_bind(lead, NULL);
	rows_bind(row, "", "", ROLE_TEXT, "", "");
	lv_obj_t *bar = lv_obj_get_child(row, BOOK_BAR_CHILD);
	if (bar && lv_obj_check_type(bar, &lv_bar_class)) rows_bar_set(bar, 0, 0);
}

void rows_bind_album(lv_obj_t *row, const lib_album_t *a) {
	char line[300];
	fmt_album_line(line, sizeof line, a);
	rows_art_bind(lv_obj_get_child(row, 0), a);
	rows_bind(row, NULL, a->title, ROLE_TEXT, line, a->format);
}

void rows_bind_album_brief(lv_obj_t *row, const lib_album_t *a) {
	rows_art_bind(lv_obj_get_child(row, 0), a);
	char shown[128];
	rows_bind(row, NULL, a->title, ROLE_TEXT, fmt_shown_name(a->artist, shown, sizeof shown), "");
}

void rows_bind_album_cell(lv_obj_t *row, int cell, const lib_album_t *a, const char *line) {
	lv_obj_t *c = lv_obj_get_child(row, cell);
	if (!c) return;
	if (!a) {
		lv_obj_add_flag(c, LV_OBJ_FLAG_HIDDEN);
		return;
	}
	lv_obj_remove_flag(c, LV_OBJ_FLAG_HIDDEN);
	rows_art_bind(lv_obj_get_child(c, 0), a);
	set_text(c, 1, a->title);
	char shown[128];
	set_text(c, 2, line ? line : fmt_shown_name(a->artist, shown, sizeof shown));
}

/* An appearance switch: the colours follow by themselves (shared styles), the covers' corners
 * were blended into the old background, so every list binds its rows again. */
static void appearance_changed(void) {
	vlist_rebind_all();
}

void rows_init(void) {
	static bool done;
	if (!done) done = style_listen(appearance_changed);
}

void rows_play(const lib_track_query_t *q, size_t start, int shuffle, const char *label) {
	library_t *lib = ui_library();
	const ui_actions_t *act = ui_actions();
	if (!lib || !act) return;
	char **paths;
	uint32_t seed = (uint32_t)rand();
	size_t n = library_track_queue(lib, q, LIB_QUEUE_PLAY_MAX, &start, shuffle > 0 ? &seed : NULL, &paths);
	char origin[600];
	origin_now(origin, sizeof origin);
	if (n && start < n) act->play((const char *const *)paths, n, start, shuffle, label, origin);
	library_free_paths(paths, n);
}

/* ---- long press ------------------------------------------------------------- */

static void long_pressed(lv_event_t *e) {
	void (*fn)(lv_obj_t *) = (void (*)(lv_obj_t *))lv_event_get_user_data(e);
	fn(lv_event_get_current_target(e));
}

void rows_on_long_press(lv_obj_t *row, void (*fn)(lv_obj_t *row)) {
	lv_obj_add_event_cb(row, long_pressed, LV_EVENT_LONG_PRESSED, (void *)fn);
}

/* The one open long-press sheet's subject: what Play next / Add to queue take (owned paths; title names a lone
 * track in the toast), the favourite's key (a track by its path relative to the root, an album by its identity)
 * when the sheet has a Favourites row, and the path Delete would remove when it has one. pl: the sheet has Add to
 * playlist… (a library track or album). */
static struct {
	char **paths;
	size_t n;
	char title[128];
	bool fav, album, was_fav, any, pl; /* any: the queue rows are live though the paths are not gathered yet */
	size_t (*gather)(const char *abs_path, char ***paths); /* gathers them when a queue row is chosen */
	char key[2048];
	char del[2048];
	void (*changed)(void);
	void (*remove)(void); /* the red "Remove from playlist" row (a file playlist's track), else NULL */
	/* Go to album / Go to artist (0: no row) and the artist's name for its page. */
	int64_t go_album, go_artist;
	char artist[128];
	int acts[9]; /* the open sheet's rows, by index: what each one does */
} qs;

enum { QA_NEXT, QA_QUEUE, QA_PLAYLIST, QA_ALBUM, QA_ARTIST, QA_FAV, QA_DELETE, QA_REMOVE, QA_CANCEL };

/* Delete's confirm sheet: opened with "Counting…" while the worker counts, reopened with the figures. */
static struct {
	bool active, reopening, counted;
	char path[2048], name[256];
	size_t files;
	uint64_t bytes;
} del;

static void qs_free(void) {
	library_free_paths(qs.paths, qs.n);
	qs.paths = NULL;
	qs.n = 0;
}

static void del_chosen(void *ud, int choice);

static void del_open(void) {
	char title[400], body[256], size[24];
	snprintf(title, sizeof title, tr("Delete '%s'?"), del.name);
	if (!del.counted) {
		/* The count waits behind a copy running (or queued) ahead of it. */
		snprintf(body, sizeof body, "%s", files_copy_pending() ? tr("Waiting for the copy\xe2\x80\xa6") : tr("Counting\xe2\x80\xa6"));
	} else {
		ls_size_text(del.bytes, size, sizeof size);
		struct stat st;
		if (stat(del.path, &st) == 0 && !S_ISDIR(st.st_mode)) snprintf(body, sizeof body, tr("%s. This can't be undone."), size);
		else /* TR: %2$s is a size such as "12.3 MB". */
			snprintf(body, sizeof body, trn("%1$zu file, %2$s. This can't be undone.", "%1$zu files, %2$s. This can't be undone.", (long)del.files), del.files, size);
	}
	sheet_row_t rows[] = {{.kind = SHEET_ROW_ACTION, .text = tr("Delete"), .dim = !del.counted, .red = true},
		{.kind = SHEET_ROW_ACTION, .text = tr("Cancel")}};
	sheet_set_body(body);
	del.reopening = true; /* the sheet it replaces says -1 */
	sheet_open_rows(title, rows, 2, del_chosen, NULL);
	del.reopening = false;
}

static void del_chosen(void *ud, int choice) {
	(void)ud;
	if (del.reopening) return;
	del.active = false;
	const ui_actions_t *act = ui_actions();
	if (choice == 0 && del.counted && act && act->fileop_delete) act->fileop_delete(del.path); /* refusals are toasted */
}

void rows_fileop_counted(const char *abs_path, size_t files, uint64_t bytes, bool ok) {
	(void)ok; /* what could be read is shown; a failure comes up when deleting */
	if (!del.active || !abs_path || strcmp(abs_path, del.path) != 0) return;
	del.counted = true;
	del.files = files;
	del.bytes = bytes;
	if (sheet_is_open()) del_open();
}

void rows_delete_waiting_ended(void) {
	if (del.active && !del.counted && sheet_is_open()) del_open();
}

void rows_delete_confirm(const char *abs_path) {
	const ui_actions_t *act = ui_actions();
	if (!act || !act->fileop_count || !act->fileop_delete || !abs_path || !abs_path[0]) return;
	snprintf(del.path, sizeof del.path, "%s", abs_path);
	const char *slash = strrchr(del.path, '/');
	snprintf(del.name, sizeof del.name, "%.*s", (int)sizeof del.name - 1, slash ? slash + 1 : del.path);
	del.active = true;
	del.counted = false;
	act->fileop_count(del.path);
	del_open();
}

/* Go to album: the album's page; come from it (it is the page below), Back, so album, track list, album... never
 * piles up in the history. */
static void go_album(int64_t id) {
	screen_id_t below;
	intptr_t below_arg;
	if (nav_route_below(&below, &below_arg) && below == SCR_ALBUM && (int64_t)below_arg == id) {
		nav_back();
		return;
	}
	lib_album_t a;
	if (ui_library() && library_album(ui_library(), id, &a)) album_prepare(&a); /* its backdrop starts building */
	nav_go(SCR_ALBUM, (intptr_t)id);
}

static void go_artist(int64_t id, const char *name) {
	screen_id_t below;
	intptr_t below_arg;
	if (nav_route_below(&below, &below_arg) && below == SCR_ARTIST && (int64_t)below_arg == id) {
		nav_back();
		return;
	}
	artist_set_name(name);
	artist_prepare(id);
	nav_go(SCR_ARTIST, (intptr_t)id);
}

/* Makes a track (key: its path relative to the root) or an album (its identity) a favourite, or no more one, and
 * toasts it, or why it could not. True when it was saved. */
static bool set_favourite(const char *key, bool album, bool on) {
	userdata_t *u = ui_userdata();
	if (!u) {
		/* With the card, user.db could not be opened (logged at start-up). */
		ui_toast(ui_library() ? tr("Favourites are unavailable") : tr("Favourites need the card"));
		return false;
	}
	int64_t now = (int64_t)time(NULL);
	if (!(album ? userdata_set_favourite_album(u, key, on, now) : userdata_set_favourite(u, key, on, now))) {
		ui_toast(tr("Could not save the favourite"));
		return false;
	}
	ui_favourites_stale();
	ui_toast(on ? tr("Added to Favourites") : tr("Removed from Favourites"));
	return true;
}

static void qs_chosen(void *ud, int choice) {
	(void)ud;
	const ui_actions_t *act = ui_actions();
	if (choice < 0 || choice >= (int)(sizeof qs.acts / sizeof *qs.acts)) { /* dismissed: nothing chosen */
		qs_free();
		return;
	}
	int what = qs.acts[choice];
	if ((what == QA_NEXT || what == QA_QUEUE) && qs.gather && !qs.n) {
		qs.n = qs.gather(qs.del, &qs.paths);
		if (!qs.n) ui_toast(tr("Nothing to play here"));
	}
	switch (what) {
	case QA_NEXT:
	case QA_QUEUE:
		if (act && act->queue_add && qs.n) act->queue_add((const char *const *)qs.paths, qs.n, what == QA_NEXT, qs.title);
		break;
	case QA_PLAYLIST:
		if (!ui_library()) ui_toast(tr("Playlists need the card"));
		else pladd_open((const char *const *)qs.paths, qs.n);
		break;
	case QA_ALBUM: go_album(qs.go_album); break;
	case QA_ARTIST: go_artist(qs.go_artist, qs.artist); break;
	case QA_FAV:
		if (set_favourite(qs.key, qs.album, !qs.was_fav) && qs.changed) qs.changed();
		break;
	case QA_DELETE: rows_delete_confirm(qs.del); break; /* opens the next sheet */
	case QA_REMOVE: {
		void (*remove)(void) = qs.remove;
		qs_free();
		remove();
		return;
	}
	default: break;
	}
	qs_free();
}

/* Opens the sheet for the subject in qs: the queue rows, Add to playlist… (qs.pl), the Go to rows, Favourites
 * (qs.fav), Delete (qs.del set) and Remove from playlist (qs.remove). */
static void qs_open(const char *title) {
	sheet_row_t rows[9];
	size_t n = 0;
#define QS_ROW(what, ...) (qs.acts[n] = (what), rows[n++] = (sheet_row_t){.kind = SHEET_ROW_ACTION, __VA_ARGS__})
	QS_ROW(QA_NEXT, .text = tr("Play next"), .dim = !qs.n && !qs.any);
	QS_ROW(QA_QUEUE, .text = tr("Add to queue"), .dim = !qs.n && !qs.any);
	if (qs.pl) QS_ROW(QA_PLAYLIST, .text = tr("Add to playlist\xe2\x80\xa6"), .dim = !ui_library() || !qs.n);
	if (qs.go_album) QS_ROW(QA_ALBUM, .text = tr("Go to album"));
	if (qs.go_artist) QS_ROW(QA_ARTIST, .text = tr("Go to artist"));
	if (qs.fav) {
		userdata_t *u = ui_userdata();
		qs.was_fav = u && (qs.album ? userdata_is_favourite_album(u, qs.key) : userdata_is_favourite(u, qs.key));
		QS_ROW(QA_FAV, .text = qs.was_fav ? tr("Remove from Favourites") : tr("Add to Favourites"));
	}
	if (qs.del[0]) QS_ROW(QA_DELETE, .text = tr("Delete"), .red = true);
	if (qs.remove) QS_ROW(QA_REMOVE, .text = tr("Remove from playlist"), .red = true);
	else QS_ROW(QA_CANCEL, .text = tr("Cancel"));
#undef QS_ROW
	sheet_open_rows(title, rows, n, qs_chosen, NULL);
}

/* Starts a subject: closes an open sheet (it says -1 now, while the old subject is still its own) and frees it. */
static void qs_begin(const char *title, bool fav) {
	sheet_close();
	qs_free();
	qs.fav = fav;
	qs.was_fav = false;
	qs.album = false;
	qs.any = false;
	qs.pl = false;
	qs.gather = NULL;
	qs.key[0] = qs.del[0] = '\0';
	qs.changed = NULL;
	qs.remove = NULL;
	qs.go_album = qs.go_artist = 0;
	qs.artist[0] = '\0';
	utf8_copy(qs.title, sizeof qs.title, title);
}

/* The page shown now is this screen for this id (the album's page, the artist's page or their track list): its Go to
 * row would lead nowhere. */
static bool showing(screen_id_t id, int64_t arg) {
	screen_id_t now;
	intptr_t now_arg;
	char state[256]; /* not read: a page's save_state writes it */
	return nav_route_now(&now, &now_arg, state, sizeof state) && now == id && (int64_t)now_arg == arg;
}

/* A library track's Go to rows: its album and its own artist, each left out on its own page. */
static void qs_track_places(const lib_track_t *t) {
	int64_t album = 0, artist = 0;
	if (!library_track_place(ui_library(), t->path, &album, &artist, qs.artist, sizeof qs.artist)) return;
	if (album && !showing(SCR_ALBUM, album)) qs.go_album = album;
	if (artist && !showing(SCR_ARTIST, artist) && !showing(SCR_TRACKS, artist)) qs.go_artist = artist;
}

static bool qs_set_paths(char *const *paths, size_t n) {
	if (!n) return true; /* none: the queue rows are dim */
	qs.paths = calloc(n, sizeof *qs.paths);
	if (!qs.paths) return false;
	for (size_t i = 0; i < n; i++)
		if (!(qs.paths[i] = strdup(paths[i]))) {
			qs.n = i;
			qs_free();
			return false;
		}
	qs.n = n;
	return true;
}

void rows_track_sheet(const lib_track_t *t, void (*changed)(void)) {
	char rel[sizeof qs.key];
	if (!t || !ui_library() || !library_rel(ui_library(), t->path, rel, sizeof rel)) return;
	qs_begin(t->title, true);
	qs.pl = true;
	snprintf(qs.key, sizeof qs.key, "%s", rel);
	qs.changed = changed;
	qs_track_places(t);
	char *p = (char *)t->path;
	if (qs_set_paths(&p, 1)) qs_open(t->title);
}

void rows_playlist_track_sheet(const lib_track_t *t, void (*changed)(void), void (*remove)(void)) {
	char rel[sizeof qs.key];
	if (!t || !ui_library() || !library_rel(ui_library(), t->path, rel, sizeof rel)) return;
	qs_begin(t->title, true);
	qs.pl = true;
	snprintf(qs.key, sizeof qs.key, "%s", rel);
	qs.changed = changed;
	qs.remove = remove;
	char *p = (char *)t->path;
	if (qs_set_paths(&p, 1)) qs_open(t->title);
}

void rows_file_sheet(const lib_track_t *t, const char *abs_path) {
	char rel[sizeof qs.key];
	if (!t || !abs_path || !ui_library() || !library_rel(ui_library(), t->path, rel, sizeof rel)) return;
	qs_begin(t->title, true);
	qs.pl = true;
	snprintf(qs.key, sizeof qs.key, "%s", rel);
	snprintf(qs.del, sizeof qs.del, "%s", abs_path);
	qs_track_places(t);
	char *p = (char *)t->path;
	if (qs_set_paths(&p, 1)) qs_open(t->title);
}

void rows_album_sheet(const lib_album_t *a, void (*changed)(void)) {
	if (!a || !ui_library()) return;
	qs_begin(a->title, true);
	if (!library_album_identity(ui_library(), a->id, qs.key, sizeof qs.key)) return;
	qs.album = true;
	qs.pl = true;
	qs.changed = changed;
	int64_t artist = library_album_artist(ui_library(), a->id); /* 0 for Various Artists: no row */
	if (artist && !showing(SCR_ARTIST, artist) && !showing(SCR_TRACKS, artist)) {
		qs.go_artist = artist;
		utf8_copy(qs.artist, sizeof qs.artist, a->artist);
	}
	char **paths;
	size_t n = library_track_paths(ui_library(), &(lib_track_query_t){.scope = LIB_TRACKS_ALBUM, .id = a->id}, &paths);
	if (qs_set_paths(paths, n)) qs_open(a->title);
	library_free_paths(paths, n);
}

void rows_tracks_sheet(const char *title, const lib_track_query_t *q) {
	if (!q || !ui_library()) return;
	qs_begin(title, false);
	qs.pl = true;
	char **paths;
	size_t n = library_track_paths(ui_library(), q, &paths);
	if (qs_set_paths(paths, n)) qs_open(title);
	library_free_paths(paths, n);
}

void rows_paths_sheet(const char *title, char *const *paths, size_t n, bool deletable, const char *abs_path) {
	if (!n && !(deletable && abs_path)) return;
	qs_begin(title, false);
	if (deletable && abs_path) snprintf(qs.del, sizeof qs.del, "%s", abs_path);
	if (qs_set_paths(paths, n)) qs_open(title);
}

void rows_folder_sheet(const char *title, bool any, size_t (*gather)(const char *abs_path, char ***paths), const char *abs_path) {
	if (!abs_path) return;
	qs_begin(title, false);
	snprintf(qs.del, sizeof qs.del, "%s", abs_path);
	qs.any = any;
	qs.gather = gather;
	qs_open(title);
}

/* ---- book grid -------------------------------------------------------------- */

#define BOOK_CELL_BAR_Y 228    /* the progress bar, 8 px under the 220 px cover */
#define BOOK_CELL_TITLE_Y 242
#define BOOK_CELL_AUTHOR_Y 268 /* the author ends at 294, inside the 300 px row */
enum { BC_ART, BC_TITLE, BC_AUTHOR, BC_BAR }; /* a book cell's children */

lv_obj_t *rows_make_book_pair(void *ud, lv_obj_t *parent) {
	(void)ud;
	lv_obj_t *r = lv_obj_create(parent);
	lv_obj_remove_style_all(r);
	lv_obj_set_size(r, W, ROWS_GRID_H);
	lv_obj_remove_flag(r, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	for (int c = 0; c < 2; c++) {
		lv_obj_t *cell = row_base(r);
		lv_obj_set_pos(cell, c ? 244 : 16, 0);
		lv_obj_set_size(cell, CELL_W, ROWS_GRID_H);
		lv_obj_set_scroll_dir(cell, LV_DIR_NONE);
		lv_obj_t *art = rows_art_create(cell, CELL_ART);
		lv_obj_set_pos(art, 0, 0);
		row_label(cell, type_secondary, ROLE_TEXT, 0, BOOK_CELL_TITLE_Y, CELL_W, LV_TEXT_ALIGN_LEFT);
		row_label(cell, type_secondary, ROLE_TEXT_DIM, 0, BOOK_CELL_AUTHOR_Y, CELL_W, LV_TEXT_ALIGN_LEFT);
		rows_bar_create(cell, 0, BOOK_CELL_BAR_Y, CELL_W);
	}
	return r;
}

void rows_bind_book_cell(lv_obj_t *row, int cell, const lib_book_t *b, const userdata_book_t *saved) {
	lv_obj_t *c = lv_obj_get_child(row, cell);
	if (!c) return;
	if (!b) {
		lv_obj_add_flag(c, LV_OBJ_FLAG_HIDDEN);
		return;
	}
	lv_obj_remove_flag(c, LV_OBJ_FLAG_HIDDEN);
	uint64_t done, total;
	bookload_progress(ui_library(), b, saved, &done, &total);
	rows_art_bind_book(lv_obj_get_child(c, BC_ART), b);
	set_text(c, BC_TITLE, b->title);
	char shown[128];
	set_text(c, BC_AUTHOR, fmt_shown_name(b->author, shown, sizeof shown));
	rows_bar_set(lv_obj_get_child(c, BC_BAR), done, total);
}

/* ---- a link row: a glyph, one line and a chevron ------------------------------ */

#define LINK_TEXT_X ROWS_TEXT_X /* an album row's text */
#define LINK_TEXT_W (END(W) - 24 - GAP - LINK_TEXT_X) /* the title and its dim part's room, before the chevron */

lv_obj_t *rows_make_link(lv_obj_t *parent, const char *glyph) {
	lv_obj_t *r = row_base(parent);
	lv_obj_set_size(r, W, KIT_ROW_H);
	lv_obj_t *g = kit_icon(r, &icons_r28, glyph, ROLE_TEXT_DIM);
	lv_obj_set_width(g, ART); /* the cover's column, the glyph centred in it */
	lv_obj_set_style_text_align(g, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_align(g, LV_ALIGN_LEFT_MID, KIT_MARGIN, 0);
	int32_t y = alone_y(KIT_ROW_H, type_body), w = LINK_TEXT_W;
	row_label(r, type_body, ROLE_TEXT, LINK_TEXT_X, y, w, LV_TEXT_ALIGN_LEFT);
	row_label(r, type_body, ROLE_TEXT_DIM, LINK_TEXT_X, y, w, LV_TEXT_ALIGN_LEFT);
	lv_obj_t *c = kit_icon(r, &icons_r24, ICON_CARET_RIGHT, ROLE_TEXT_FAINT);
	lv_obj_align(c, LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
	rows_line(r, KIT_MARGIN); /* from the margin, as the header's: it ends a section */
	return r;
}

void rows_bind_link(lv_obj_t *row, const char *title, const char *after) {
	lv_obj_t *t = lv_obj_get_child(row, 1), *a = lv_obj_get_child(row, 2);
	kit_label_set(t, title);
	kit_label_set(a, after);
	lv_point_t sz;
	lv_text_get_size(&sz, title, lv_obj_get_style_text_font(t, 0), lv_obj_get_style_text_letter_space(t, 0), 0,
		LV_COORD_MAX, LV_TEXT_FLAG_NONE);
	int32_t max = LINK_TEXT_W, tw = sz.x < max ? sz.x : max;
	set_w(t, tw);
	int32_t x = LINK_TEXT_X + tw + GAP;
	if (lv_obj_get_style_x(a, 0) != x) lv_obj_set_x(a, x);
	set_w(a, max - tw - GAP);
}

/* ---- art corners and the album row's chevron ---------------------------------- */

void rows_art_set_corners(lv_obj_t *art, uint8_t mask) {
	art_t *d = lv_obj_get_user_data(art);
	mask &= 0xF;
	if (!d || d->corners == mask) return;
	d->corners = mask;
	d->baked = NO_RGB; /* what shows was rounded for the old mask: the next bind copies and rounds again */
}

void rows_album_set_chevron(lv_obj_t *row, bool on) {
	lv_obj_t *c = lv_obj_get_child(row, CHEV_CHILD);
	if (!c && on) {
		c = kit_icon(row, &icons_r24, ICON_CARET_RIGHT, ROLE_TEXT_FAINT);
		lv_obj_add_flag(c, CHEV);
		lv_obj_update_layout(c); /* its size, to place it */
	}
	if (!c || !lv_obj_has_flag(c, CHEV)) return;
	show(c, on);
	album_layout(row);
}
