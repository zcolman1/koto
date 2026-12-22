#include "src/ui/scr_accent.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "src/core/lang.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/kit.h"
#include "src/ui/nav.h"
#include "src/ui/nighttint.h"
#include "src/ui/style.h"
#include "src/ui/theme.h"
#include "src/ui/touch.h"
#include "src/ui/ui.h"

/* The grouped look of Settings (scr_settings.c, scr_lists.c). */
#define ROOT_H (800 - KIT_STATUS_H)
#define GROUP_H 48  /* a section label's band: the label sits at its bottom */
#define LABEL_GAP 8 /* from the section label to the row below */
#define LABEL_X 40  /* a section label: the card's x 16 and the row's inset 24 */
#define CARD_W 448
#define VALUE_GAP 10
#define SWITCH_W 64

/* The wheel: a ring of hues, 0 at the top and clockwise, each in its accent fill, in a box of the card. */
#define WHEEL_BOX_H 352
#define RING_D 320                 /* the ring's outer diameter */
#define RING_W 52                  /* its thickness */
#define RING_R (RING_D / 2)
#define RING_IN (RING_R - RING_W)  /* its inner radius */
#define GRAB 24                    /* a press this far either side of the ring still takes it */
#define KNOB_D (RING_W + 8)        /* the knob: a disc of the hue in a white ring, over the ring */
#define KNOB_BORDER 4
#define SWATCH_D 168               /* the centre: a disc of the hue's fill with its name on it */

typedef enum { SW_ICONS, SW_BOXES, SW_HEADER, SW_CONTROLS, SW_CPANEL, SW_COUNT } sw_id_t;

static const struct {
	const char *name;
	unsigned bit;
} groups[SW_COUNT] = {
	{TR_MARK("Row icons"), ACCENT_ON_ICONS},
	{TR_MARK("Row icon boxes"), ACCENT_ON_ICON_BOXES},
	{TR_MARK("Header buttons"), ACCENT_ON_HEADER},
	{TR_MARK("Controls"), ACCENT_ON_CONTROLS},
	{TR_MARK("Control Panel"), ACCENT_ON_CPANEL},
};

static struct {
	nav_screen_t scr;
	lv_obj_t *col; /* the scrolling column */
	lv_obj_t *sw[SW_COUNT];
	lv_obj_t *wheel, *ring, *knob, *swatch, *swatch_name, *def_check;
	uint8_t *px;         /* the ring's RGB565 plane then its A8 plane, made on the first show */
	lv_image_dsc_t dsc;
	int baked_appearance, baked_warmth; /* what px was made under; -1: not made */
	bool dragging;
	int hue;             /* the knob's: the accent's, or where a drag has it */
} s = {.baked_appearance = -1};

/* Makes the ring's pixels for the appearance and night tint now: each pixel the fill of the hue at
 * its angle, its alpha how much of it the ring covers (smooth edges on any background). */
static void bake(void) {
	int appearance = style_appearance(), warmth = nighttint_warmth();
	if (s.px && s.baked_appearance == appearance && s.baked_warmth == warmth) return;
	if (!s.px) s.px = malloc((size_t)RING_D * RING_D * 3);
	if (!s.px) return;
	uint16_t table[ACCENT_HUES];
	for (int h = 0; h < ACCENT_HUES; h++) table[h] = nighttint_px(palette_get(style_appearance(), (accent_t)h)->accent_fill);
	uint16_t *rgb = (uint16_t *)s.px;
	uint8_t *alpha = s.px + (size_t)RING_D * RING_D * 2;
	for (int y = 0; y < RING_D; y++)
		for (int x = 0; x < RING_D; x++) {
			double dx = x + 0.5 - RING_R, dy = y + 0.5 - RING_R, d = sqrt(dx * dx + dy * dy);
			double out = RING_R - d + 0.5, in = d - RING_IN + 0.5;
			double a = out < in ? out : in;
			size_t i = (size_t)y * RING_D + x;
			if (a <= 0) {
				rgb[i] = 0;
				alpha[i] = 0;
				continue;
			}
			int h = (int)lround(atan2(dx, -dy) * 180.0 / M_PI);
			rgb[i] = table[(h + ACCENT_HUES) % ACCENT_HUES];
			alpha[i] = a >= 1 ? 255 : (uint8_t)(a * 255);
		}
	s.dsc = (lv_image_dsc_t){
		.header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565A8, .w = RING_D, .h = RING_D, .stride = RING_D * 2},
		.data_size = (uint32_t)RING_D * RING_D * 3,
		.data = s.px,
	};
	lv_image_set_src(s.ring, &s.dsc);
	lv_obj_invalidate(s.ring);
	s.baked_appearance = appearance;
	s.baked_warmth = warmth;
}

/* The knob at s.hue on the ring's middle, and the knob and the centre in its colours. Local colours:
 * they are the hue being dragged, not a palette role. */
static void show_hue(void) {
	double a = s.hue * M_PI / 180.0, mid = RING_R - RING_W / 2.0;
	int32_t cx = CARD_W / 2, cy = WHEEL_BOX_H / 2;
	lv_obj_set_pos(s.knob, cx + (int32_t)lround(mid * sin(a)) - KNOB_D / 2, cy - (int32_t)lround(mid * cos(a)) - KNOB_D / 2);
	const palette_t *p = palette_get(style_appearance(), (accent_t)s.hue);
	lv_color_t fill = nighttint_color(p->accent_fill);
	lv_obj_set_style_bg_color(s.knob, fill, 0);
	lv_obj_set_style_bg_color(s.swatch, fill, 0);
	lv_obj_set_style_text_color(s.swatch_name, nighttint_color(p->on_accent), 0);
	lv_label_set_text(s.swatch_name, tr(palette_accent_label((accent_t)s.hue)));
}

static void refresh(void) {
	for (int i = 0; i < SW_COUNT; i++) lv_obj_set_state(s.sw[i], LV_STATE_CHECKED, style_accent_on() & groups[i].bit);
	if (!s.dragging) s.hue = style_accent();
	lv_obj_set_style_opa(s.def_check, style_accent() == ACCENT_DEFAULT ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
	show_hue();
}

/* A style_listen callback: an accent, appearance or night tint from anywhere. The ring is made again
 * now only when the page shows, else on its next show. */
static void restyled(void) {
	if (!s.scr.root) return;
	if (nav_current_id() == SCR_ACCENT_ON) bake();
	refresh();
}

/* The hue at screen point x y and its distance from the ring's centre. */
static int hue_at(int32_t x, int32_t y, double *dist) {
	lv_area_t c;
	lv_obj_get_coords(s.ring, &c);
	double dx = x - (c.x1 + RING_R), dy = y - (c.y1 + RING_R);
	*dist = sqrt(dx * dx + dy * dy);
	int h = (int)lround(atan2(dx, -dy) * 180.0 / M_PI);
	return (h + ACCENT_HUES) % ACCENT_HUES;
}

static bool on_ring(double d) {
	return d >= RING_IN - GRAB && d <= RING_R + GRAB;
}

/* The point's hue and distance from the ring's centre. */
static int point_hue(double *dist) {
	lv_point_t pt;
	lv_indev_get_point(lv_indev_active(), &pt);
	return hue_at(pt.x, pt.y, dist);
}

/* A press on the ring is the knob's drag, not a swipe back (nav's owns_touch). */
static bool owns_touch(int32_t x, int32_t y) {
	double d;
	hue_at(x, y, &d);
	return on_ring(d);
}

/* A press on the ring (or near it) takes the knob there and holds the page still while it drags;
 * the hue is applied and saved on the release. A press elsewhere in the box scrolls the page. */
static void on_wheel(lv_event_t *e) {
	lv_event_code_t code = lv_event_get_code(e);
	double d;
	if (code == LV_EVENT_PRESSED) {
		int h = point_hue(&d);
		s.dragging = on_ring(d);
		if (s.dragging) {
			lv_obj_remove_flag(s.wheel, LV_OBJ_FLAG_SCROLL_CHAIN);
			s.hue = h;
			show_hue();
		} else {
			lv_obj_add_flag(s.wheel, LV_OBJ_FLAG_SCROLL_CHAIN);
		}
	} else if (code == LV_EVENT_PRESSING && s.dragging) {
		int h = point_hue(&d);
		if (d >= RING_IN / 3 && h != s.hue) { /* near the centre the angle jumps about */
			s.hue = h;
			show_hue();
		}
	} else if ((code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST || code == LV_EVENT_INDEV_RESET) && s.dragging) {
		s.dragging = false;
		if (s.hue != style_accent()) ui_set_accent((accent_t)s.hue); /* calls restyled */
	}
}

/* The Blue row: back to the default. */
static void on_default(lv_event_t *e) {
	(void)e;
	if (style_accent() != ACCENT_DEFAULT) ui_set_accent(ACCENT_DEFAULT);
	refresh();
}

/* The row's tap: flips the group, which repaints and saves at once. */
static void on_row(lv_event_t *e) {
	sw_id_t id = (sw_id_t)(intptr_t)lv_event_get_user_data(e);
	ui_set_accent_on(style_accent_on() ^ groups[id].bit);
	refresh();
}

static void show(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	bake();
	refresh();
	lv_obj_update_layout(s.col);
	lv_obj_scroll_to_y(s.col, scroll_y, LV_ANIM_OFF);
}

static int32_t scroll_y(void) {
	return lv_obj_get_scroll_y(s.col);
}

static lv_obj_t *spacer(lv_obj_t *col, int32_t h) {
	lv_obj_t *g = lv_obj_create(col);
	lv_obj_remove_style_all(g);
	lv_obj_set_size(g, 480, h);
	lv_obj_remove_flag(g, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	return g;
}

static lv_obj_t *disc(lv_obj_t *parent, int32_t d) {
	lv_obj_t *o = lv_obj_create(parent);
	lv_obj_remove_style_all(o);
	lv_obj_set_size(o, d, d);
	lv_obj_set_style_radius(o, LV_RADIUS_CIRCLE, 0);
	lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
	lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	return o;
}

static void make_wheel(lv_obj_t *card) {
	s.wheel = lv_obj_create(card);
	lv_obj_remove_style_all(s.wheel);
	lv_obj_set_size(s.wheel, CARD_W, WHEEL_BOX_H);
	lv_obj_remove_flag(s.wheel, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(s.wheel, LV_OBJ_FLAG_CLICKABLE | TOUCH_FLAG_DRAGS); /* a drag that scrolls nothing is still the knob's */
	touch_set_read_at_frame(s.wheel);
	lv_obj_add_event_cb(s.wheel, on_wheel, LV_EVENT_ALL, NULL);
	kit_hairline(s.wheel, KIT_MARGIN, WHEEL_BOX_H - 1, CARD_W - KIT_MARGIN, ROLE_SEP_CARD);

	s.ring = lv_image_create(s.wheel);
	lv_obj_set_size(s.ring, RING_D, RING_D);
	lv_obj_center(s.ring);
	lv_obj_remove_flag(s.ring, LV_OBJ_FLAG_CLICKABLE);

	s.swatch = disc(s.wheel, SWATCH_D);
	lv_obj_center(s.swatch);
	s.swatch_name = lv_label_create(s.swatch);
	lv_obj_set_style_text_font(s.swatch_name, type_body, 0);
	lv_obj_center(s.swatch_name);

	s.knob = disc(s.wheel, KNOB_D);
	style_apply(s.knob, PROP_BORDER, ROLE_WHITE, 0);
	lv_obj_set_style_border_width(s.knob, KNOB_BORDER, 0);
	lv_obj_set_style_border_opa(s.knob, LV_OPA_COVER, 0);
	lv_obj_set_style_shadow_width(s.knob, 12, 0);
	lv_obj_set_style_shadow_opa(s.knob, LV_OPA_40, 0);
	lv_obj_set_style_shadow_color(s.knob, lv_color_black(), 0);

	lv_obj_t *r = kit_setting_row(card, tr("Blue (default)"), true);
	lv_obj_add_event_cb(r, on_default, LV_EVENT_CLICKED, NULL);
	lv_obj_set_width(lv_obj_get_child(r, 0), CARD_W - 2 * KIT_MARGIN - 40);
	s.def_check = kit_icon(r, &icons_r24, ICON_CHECK, ROLE_ACCENT);
	lv_obj_align(s.def_check, LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
}

static void make_switch(lv_obj_t *card, sw_id_t id, bool last) {
	lv_obj_t *r = kit_setting_row(card, tr(groups[id].name), last);
	lv_obj_add_event_cb(r, on_row, LV_EVENT_CLICKED, (void *)(intptr_t)id);
	lv_obj_set_width(lv_obj_get_child(r, 0), CARD_W - 2 * KIT_MARGIN - SWITCH_W - VALUE_GAP);
	s.sw[id] = kit_switch(r);
	lv_obj_remove_flag(s.sw[id], LV_OBJ_FLAG_CLICKABLE); /* the row takes the tap */
	lv_obj_align(s.sw[id], LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
}

static void section(lv_obj_t *col, const char *name) {
	lv_obj_t *g = spacer(col, GROUP_H);
	kit_section_label(g, name, LABEL_X, GROUP_H - lv_font_get_line_height(type_caption) - LABEL_GAP);
}

void accent_page_create(void) {
	lv_obj_t *root = nav_make_root();
	s.scr = (nav_screen_t){.root = root, .show = show, .scroll_y = scroll_y, .owns_touch = owns_touch, .grouped = true};
	style_bg(root, ROLE_BG_GROUPED);
	lv_obj_t *header = nav_header(root, tr("Accent"), true);
	lv_obj_t *col = lv_obj_create(root);
	s.col = col;
	lv_obj_remove_style_all(col);
	lv_obj_set_pos(col, 0, KIT_TOPBAR_H);
	lv_obj_set_size(col, 480, ROOT_H - KIT_TOPBAR_H);
	kit_bottom_inset(col); /* the last row scrolls clear of the mini player */
	lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(col, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START);
	lv_obj_add_flag(col, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_scroll_dir(col, LV_DIR_VER);
	nav_header_set_large_title(header, true);
	nav_header_track(header, col);
	kit_large_title(spacer(col, KIT_LARGE_TITLE_H), tr("Accent"), 0);

	section(col, tr("Colour"));
	make_wheel(kit_card_group(col));

	section(col, tr("Use the accent colour on"));
	lv_obj_t *card = kit_card_group(col);
	for (int i = 0; i < SW_COUNT; i++) make_switch(card, (sw_id_t)i, i == SW_COUNT - 1);
	nav_register(SCR_ACCENT_ON, &s.scr);
	style_listen(restyled);
}
