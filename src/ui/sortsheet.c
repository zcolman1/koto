#include "src/ui/sortsheet.h"

#include "src/ui/fonts/icons.h"
#include "src/ui/kit.h"
#include "src/ui/theme.h"

#define DOT_INSET 4 /* the dot's centre, in from the glyph's top-right corner */

lv_obj_t *sortsheet_button(lv_obj_t *header, int32_t x, lv_event_cb_t cb, void *ud) {
	lv_obj_t *b = kit_icon_button(header, ICON_FUNNEL_SIMPLE, x, 0, cb, ud);
	/* The glyph is centred in the button; its box is where the layout puts it. */
	lv_obj_t *g = lv_obj_get_child(b, 0);
	lv_obj_update_layout(b);
	lv_obj_t *dot = lv_obj_create(b);
	lv_obj_remove_style_all(dot);
	/* A ring in the page background around the accent disc keeps it apart from the glyph's stroke
	 * (the border lies inside the box, so the box is the disc plus two rings). */
	int32_t box = SORTSHEET_DOT + 2 * SORTSHEET_RING;
	lv_obj_set_size(dot, box, box);
	lv_obj_set_pos(dot, lv_obj_get_x(g) + lv_obj_get_width(g) - DOT_INSET - box / 2,
		lv_obj_get_y(g) + DOT_INSET - box / 2);
	lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
	lv_obj_set_style_border_width(dot, SORTSHEET_RING, 0);
	lv_obj_set_style_border_opa(dot, LV_OPA_COVER, 0);
	style_apply(dot, PROP_BORDER, ROLE_BG, 0);
	style_bg(dot, ROLE_HEADER);
	lv_obj_remove_flag(dot, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_flag(dot, LV_OBJ_FLAG_HIDDEN);
	return b;
}

void sortsheet_set_dot(lv_obj_t *button, bool on) {
	lv_obj_t *dot = lv_obj_get_child(button, 1);
	if (!dot) return;
	if (on) lv_obj_remove_flag(dot, LV_OBJ_FLAG_HIDDEN);
	else lv_obj_add_flag(dot, LV_OBJ_FLAG_HIDDEN);
}
