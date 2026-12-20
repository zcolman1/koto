/* The Control Panel's drawing pieces, shared by the panel (cpanel.c) and its widgets (cpwidgets.c): its opacities
 * over the dark set's white, and a plain box, a white fill and ink. */
#ifndef R1_UI_CPKIT_H
#define R1_UI_CPKIT_H

#include "src/ui/kit.h"
#include "src/ui/style.h"

#define OPA_PCT(p) ((lv_opa_t)((p) * 255 / 100))
#define OPA_OFF OPA_PCT(14)    /* a toggle's circle, off */
#define OPA_OFF_DOWN OPA_PCT(24)
#define OPA_ON OPA_PCT(92)     /* lit */
#define OPA_ON_DOWN LV_OPA_COVER
#define OPA_NAME OPA_PCT(70)   /* a label showing the tile's name */
#define OPA_DIMMED OPA_PCT(30) /* a tile that cannot act now */
#define OPA_TRACK OPA_PCT(25)
#define OPA_HAIR OPA_PCT(15)
#define OPA_DATE OPA_PCT(80)
#define OPA_GRAB OPA_PCT(45)
#define OPA_GLYPH_DOWN OPA_PCT(60) /* a bottom-row glyph while pressed */

/* An object with no style of its own, neither scrollable nor clickable. */
static inline lv_obj_t *box(lv_obj_t *parent, int32_t x, int32_t y, int32_t w, int32_t h) {
	lv_obj_t *o = lv_obj_create(parent);
	lv_obj_remove_style_all(o);
	lv_obj_set_pos(o, x, y);
	lv_obj_set_size(o, w, h);
	lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	return o;
}

/* The panel's look, CP_LIGHT and CP_ACCENT bits (cpanel.c sets cp_look before it builds, and builds again when it
 * changes). Dark (0): white over a darkened backdrop, from the dark set. Light: over a lightened backdrop, from the
 * theme set, its ink black and its fills np_dim's warm brown. With the accent (the Accent page's Control Panel
 * switch): lit fills in the accent's fill with on_accent glyphs, and in light the unlit discs white. */
typedef unsigned cp_look_t;
#define CP_LIGHT 1u
#define CP_ACCENT 2u
extern cp_look_t cp_look;

#define OPA_LIGHT_NAME OPA_PCT(85) /* light: a name label, black, strong enough for a coloured backdrop */
#define OPA_LIGHT_DATE OPA_PCT(90)
#define OPA_WHITE_OFF OPA_PCT(60) /* light with the accent: an unlit disc, white over the light backdrop */
#define OPA_WHITE_OFF_DOWN OPA_PCT(85)
#define OPA_ACCENT_ON_DOWN OPA_PCT(80) /* the accent's fill is solid: pressed, a little of the backdrop shows */

static inline bool cp_dark(void) {
	return !(cp_look & CP_LIGHT);
}

/* An opacity of the dark look as this look shows it. */
static inline lv_opa_t cp_opa(lv_opa_t opa) {
	bool light = cp_look & CP_LIGHT, accent = cp_look & CP_ACCENT;
	if (light && opa == OPA_NAME) return OPA_LIGHT_NAME;
	if (light && opa == OPA_DATE) return OPA_LIGHT_DATE;
	if (light && accent && opa == OPA_OFF) return OPA_WHITE_OFF;
	if (light && accent && opa == OPA_OFF_DOWN) return OPA_WHITE_OFF_DOWN;
	if (accent && opa == OPA_ON) return LV_OPA_COVER;
	if (accent && opa == OPA_ON_DOWN) return OPA_ACCENT_ON_DOWN;
	return opa;
}

/* The role for a dark look's white (the ink: ROLE_WHITE) or black (the glyph on a lit fill: ROLE_BLACK). */
static inline role_t cp_role(role_t r) {
	if (r == ROLE_BLACK && (cp_look & CP_ACCENT)) return ROLE_ON_ACCENT;
	if (cp_dark()) return r;
	if (r == ROLE_WHITE) return ROLE_BLACK;
	if (r == ROLE_BLACK) return ROLE_WHITE;
	return r;
}

/* A fill at a dark look's opacity: OPA_ON or more is lit, OPA_OFF a disc or track, less a line (hairline, the
 * pressed tint). Dark: the dark set's white at opa (night mode tints it); light: np_dim's brown; lit with the accent,
 * the accent's fill; unlit in light with the accent, white. */
static inline void white_bg(lv_obj_t *o, lv_opa_t opa) {
	bool light = cp_look & CP_LIGHT, accent = cp_look & CP_ACCENT;
	role_t r = light ? ROLE_NP_DIM : ROLE_WHITE;
	if (accent && opa >= OPA_ON) r = ROLE_ACCENT_FILL;
	else if (light && accent && (opa == OPA_OFF || opa == OPA_OFF_DOWN)) r = ROLE_WHITE;
	style_apply_in(o, PROP_BG, r, 0, !light);
	lv_obj_set_style_bg_opa(o, cp_opa(opa), 0);
}

/* A label or glyph's colour only (its opacity inherited: a button's pressed one): the dark look's white or black. */
static inline void ink_role(lv_obj_t *l, role_t r) {
	style_apply_in(l, PROP_TEXT, cp_role(r), 0, cp_dark());
}

/* A label or glyph in the dark look's white or black at opa, as this look shows them. */
static inline void ink(lv_obj_t *l, role_t r, lv_opa_t opa) {
	ink_role(l, r);
	lv_obj_set_style_text_opa(l, cp_opa(opa), 0);
}

/* An arc's colour: white or a fixed role (the low battery's red) in the dark look. */
static inline void cp_arc(lv_obj_t *o, role_t r, lv_style_selector_t sel) {
	style_apply_in(o, PROP_ARC, cp_role(r), sel, cp_dark());
}

#endif
