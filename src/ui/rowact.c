#include "src/ui/rowact.h"

#include <stdlib.h>

#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/kit.h"
#include "src/ui/theme.h"

/* The band stands clear of the row's edges, its corners round, as the covers beside it. */
#define INSET_X 8
#define INSET_Y 4
#define CELL_W 88 /* the icon over the word */
#define CELL_LEAD 16 /* a wide band keeps them this far from the content's edge */
#define ICON_FROM 12 /* the band's width at which the icon starts to show, and is whole */
#define ICON_FULL 40
#define TEXT_FROM 56 /* the word, once it fits */
#define TEXT_FULL 80
#define TINT LV_OPA_40 /* the colour's strength just short of arming */
#define BACK_MS 220 /* a slide back over ROWACT_COMMIT; less from nearer */
#define LEAVE_MS 180
#define ARM_MS 120
#define POP_MS 240
#define POP_PEAK 330 /* the icon's scale at its largest, 256 its own size */

static void fill_opa(void *var, int32_t v) {
	lv_obj_set_style_bg_opa(var, (lv_opa_t)v, 0);
}

/* Up and back down in v 0 to 512, the way down slower. */
static void icon_scale(void *var, int32_t v) {
	int32_t k = v < 160 ? v * 256 / 160 : (512 - v) * 256 / 352;
	lv_obj_set_style_transform_scale(var, 256 + (POP_PEAK - 256) * k / 256, 0);
}

static void anim(void *var, lv_anim_exec_xcb_t exec, int32_t from, int32_t to, uint32_t ms, lv_anim_completed_cb_t done, void *ud) {
	lv_anim_t a;
	lv_anim_init(&a);
	lv_anim_set_var(&a, var);
	lv_anim_set_exec_cb(&a, exec);
	lv_anim_set_values(&a, from, to);
	lv_anim_set_duration(&a, ms);
	lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
	lv_anim_set_completed_cb(&a, done);
	lv_anim_set_user_data(&a, ud);
	lv_anim_start(&a);
}

static void ink(rowact_t *a, bool armed) {
	style_apply(a->icon, PROP_TEXT, armed ? a->on : ROLE_TEXT, 0);
	style_apply(a->text, PROP_TEXT, armed ? a->on : ROLE_TEXT, 0);
}

/* 0 at `from` to max at `to`. */
static lv_opa_t ramp(int32_t v, int32_t from, int32_t to, lv_opa_t max) {
	return v <= from ? 0 : v >= to ? max : (lv_opa_t)((v - from) * max / (to - from));
}

static lv_opa_t tint(const rowact_t *a) {
	return ramp(abs(a->x), 0, ROWACT_COMMIT, TINT);
}

static void arm(rowact_t *a, bool on) {
	if (a->armed == on) return;
	a->armed = on;
	ink(a, on);
	lv_anim_delete(a->fill, fill_opa);
	anim(a->fill, fill_opa, lv_obj_get_style_bg_opa(a->fill, 0), on ? LV_OPA_COVER : tint(a), ARM_MS, NULL, NULL);
	lv_anim_delete(a->icon, icon_scale);
	icon_scale(a->icon, 0);
	if (on) anim(a->icon, icon_scale, 0, 512, POP_MS, NULL, NULL);
}

static void show(rowact_t *a, bool on) {
	if (on) lv_obj_remove_flag(a->box, LV_OBJ_FLAG_HIDDEN);
	else lv_obj_add_flag(a->box, LV_OBJ_FLAG_HIDDEN);
}

/* The band fills what the content has left, less its insets. The icon shows first, in its middle, then the word under
 * it; in a wide band both stay by the content's edge. */
static void put_x(rowact_t *a, int32_t x) {
	a->x = x;
	int32_t bw = abs(x) - 2 * INSET_X;
	if (bw > 0) {
		lv_obj_set_pos(a->box, (x < 0 ? a->w + x : 0) + INSET_X, a->y + INSET_Y);
		lv_obj_set_size(a->box, bw, a->h - 2 * INSET_Y);
		lv_obj_set_size(a->fill, bw, a->h - 2 * INSET_Y);
		int32_t cx = LV_MIN((bw - CELL_W) / 2, CELL_LEAD);
		lv_obj_set_x(a->cell, x < 0 ? cx : bw - CELL_W - cx);
		lv_obj_set_style_text_opa(a->icon, ramp(bw, ICON_FROM, ICON_FULL, LV_OPA_COVER), 0);
		lv_obj_set_style_text_opa(a->text, ramp(bw, TEXT_FROM, TEXT_FULL, LV_OPA_COVER), 0);
		if (!a->armed && !lv_anim_get(a->fill, fill_opa)) fill_opa(a->fill, tint(a));
	}
	show(a, bw > 0);
	a->place(x);
}

static void slide(void *var, int32_t v) {
	put_x(var, v);
}

static void settle(rowact_t *a) {
	bool left = a->leaving;
	a->leaving = false;
	if (!left) rowact_hide(a);
	a->settled(left);
}

static void slid(lv_anim_t *an) {
	settle(an->var);
}

void rowact_look(rowact_t *a, const char *icon, const char *text, role_t role, role_t on) {
	rowact_finish(a);
	a->role = role;
	a->on = on;
	style_apply(a->fill, PROP_BG, role, 0);
	lv_label_set_text(a->icon, icon);
	lv_label_set_text(a->text, text);
	rowact_hide(a); /* the fill clear again, the ink the new action's */
}

void rowact_begin(rowact_t *a, int32_t y) {
	rowact_finish(a);
	rowact_hide(a);
	a->y = y;
	put_x(a, 0);
}

void rowact_follow(rowact_t *a, int32_t x, bool armed) {
	put_x(a, x);
	arm(a, armed);
}

void rowact_back(rowact_t *a) {
	arm(a, false);
	uint32_t ms = (uint32_t)abs(a->x) * BACK_MS / ROWACT_COMMIT;
	if (ms == 0) {
		settle(a);
		return;
	}
	anim(a, slide, a->x, 0, ms > BACK_MS ? BACK_MS : ms, slid, NULL);
}

void rowact_leave(rowact_t *a) {
	arm(a, true); /* a flick too, which let go short of it */
	a->leaving = true;
	anim(a, slide, a->x, -a->w, LEAVE_MS, slid, NULL);
}

void rowact_finish(rowact_t *a) {
	if (!lv_anim_get(a, slide)) return;
	lv_anim_delete(a, slide);
	put_x(a, a->leaving ? -a->w : 0);
	settle(a);
}

void rowact_shrink(rowact_t *a, int32_t y, int32_t h) {
	h -= 2 * INSET_Y;
	show(a, h > 0);
	if (h <= 0) return;
	lv_obj_set_y(a->box, y + INSET_Y);
	lv_obj_set_height(a->box, h);
	lv_obj_set_height(a->fill, h);
	lv_obj_set_y(a->cell, (h - (a->h - 2 * INSET_Y)) / 2);
}

void rowact_hide(rowact_t *a) {
	show(a, false);
	lv_anim_delete(a->fill, fill_opa);
	lv_anim_delete(a->icon, icon_scale);
	fill_opa(a->fill, LV_OPA_TRANSP);
	icon_scale(a->icon, 0);
	lv_obj_set_y(a->cell, 0);
	a->armed = false;
	ink(a, false);
}

static lv_obj_t *box(lv_obj_t *parent, int32_t w, int32_t h) {
	lv_obj_t *o = lv_obj_create(parent);
	lv_obj_remove_style_all(o);
	lv_obj_set_size(o, w, h);
	lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	return o;
}

static lv_obj_t *label(lv_obj_t *parent, const lv_font_t *font, role_t role, const char *text, int32_t y) {
	lv_obj_t *l = lv_label_create(parent);
	style_text(l, font, role);
	lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);
	lv_label_set_text(l, text);
	lv_obj_align(l, LV_ALIGN_TOP_MID, 0, y);
	return l;
}

void rowact_create(rowact_t *a, lv_obj_t *parent, int32_t w, int32_t h, const char *icon, const char *text, role_t role,
		void (*place)(int32_t x), void (*settled)(bool left)) {
	*a = (rowact_t){.role = role, .on = ROLE_WHITE, .w = w, .h = h, .place = place, .settled = settled};
	int32_t bh = h - 2 * INSET_Y;
	a->box = box(parent, 0, bh);
	style_bg(a->box, ROLE_PRESSED);
	lv_obj_set_style_radius(a->box, KIT_R_BUTTON, 0);
	a->fill = box(a->box, 0, bh);
	style_bg(a->fill, role);
	lv_obj_set_style_radius(a->fill, KIT_R_BUTTON, 0);
	a->cell = box(a->box, CELL_W, bh);
	int32_t ih = lv_font_get_line_height(&icons_r28), th = lv_font_get_line_height(type_caption), top = (bh - ih - th - 2) / 2;
	a->icon = label(a->cell, &icons_r28, role, icon, top);
	lv_obj_set_style_transform_pivot_x(a->icon, LV_PCT(50), 0);
	lv_obj_set_style_transform_pivot_y(a->icon, LV_PCT(50), 0);
	a->text = label(a->cell, type_caption, role, text, top + ih + 2);
	rowact_hide(a);
}
