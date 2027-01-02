#include "src/ui/scr_accent.h"

#include "src/core/lang.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/huewheel.h"
#include "src/ui/kit.h"
#include "src/ui/nav.h"
#include "src/ui/setfind.h"
#include "src/ui/style.h"
#include "src/ui/theme.h"
#include "src/ui/ui.h"

/* The grouped look of Settings (scr_settings.c, scr_lists.c). */
#define ROOT_H (800 - KIT_STATUS_H)
#define GROUP_H 48  /* a section label's band: the label sits at its bottom */
#define LABEL_GAP 8 /* from the section label to the row below */
#define LABEL_X 40  /* a section label: the card's x 16 and the row's inset 24 */
#define CARD_W 448
#define VALUE_GAP 10
#define SWITCH_W 64

/* The wheel's box in the card, and the wheel. */
#define WHEEL_BOX_H 352
#define RING_D 320
#define RING_W 52
#define SWATCH_D 168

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
	lv_obj_t *def_check;
	huewheel_t wheel;
} s;

/* A hue as the accent: its fill, and the text on it. */
static void colours(int hue, uint32_t *fill, uint32_t *on) {
	const palette_t *p = palette_get(style_appearance(), (accent_t)hue);
	*fill = p->accent_fill;
	*on = p->on_accent;
}

/* Applied and saved on the release. */
static void moved(int hue, bool done) {
	if (done && hue != style_accent()) ui_set_accent((accent_t)hue); /* calls restyled */
}

static const huewheel_ops_t wheel_ops = {.ring_d = RING_D, .ring_w = RING_W, .swatch_d = SWATCH_D, .colours = colours, .moved = moved};

static void refresh(void) {
	for (int i = 0; i < SW_COUNT; i++) lv_obj_set_state(s.sw[i], LV_STATE_CHECKED, style_accent_on() & groups[i].bit);
	lv_obj_set_style_opa(s.def_check, style_accent() == ACCENT_DEFAULT ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
	huewheel_set(&s.wheel, style_accent());
}

/* A style_listen callback: an accent, appearance or night tint from anywhere. The ring is made again
 * now only when the page shows, else on its next show. */
static void restyled(void) {
	if (!s.scr.root) return;
	if (nav_current_id() == SCR_ACCENT_ON) huewheel_bake(&s.wheel, (int)style_appearance());
	refresh();
}

/* A press on the ring is the knob's drag, not a swipe back (nav's owns_touch). */
static bool owns_touch(int32_t x, int32_t y) {
	return huewheel_owns(&s.wheel, x, y);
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
	huewheel_bake(&s.wheel, (int)style_appearance());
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

static void make_wheel(lv_obj_t *card) {
	huewheel_create(&s.wheel, card, CARD_W, WHEEL_BOX_H, &wheel_ops);
	kit_hairline(s.wheel.box, KIT_MARGIN, WHEEL_BOX_H - 1, CARD_W - KIT_MARGIN, ROLE_SEP_CARD);

	lv_obj_t *r = kit_setting_row(card, tr("Blue (default)"), true);
	lv_obj_add_event_cb(r, on_default, LV_EVENT_CLICKED, NULL);
	lv_obj_set_width(lv_obj_get_child(r, 0), CARD_W - 2 * KIT_MARGIN - 40);
	s.def_check = kit_icon(r, &icons_r24, ICON_CHECK, ROLE_ACCENT);
	lv_obj_align(s.def_check, LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
}

static void make_switch(lv_obj_t *card, sw_id_t id, bool last) {
	lv_obj_t *r = kit_setting_row(card, tr(groups[id].name), last);
	setfind_add(&(setfind_row_t){.page = SCR_ACCENT_ON, .id = id, .name = tr(groups[id].name), .section = tr("Use the accent colour on"), .row = r});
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
	setfind_page(&(setfind_page_t){.page = SCR_ACCENT_ON, .title = tr("Accent")});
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
