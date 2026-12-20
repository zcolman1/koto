#include "src/ui/pickers.h"

#include <string.h>

#include "src/core/lang.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/kit.h"
#include "src/ui/nav.h"
#include "src/ui/style.h"
#include "src/ui/theme.h"
#include "src/ui/ui.h"

#define CARD_W 448

enum {
	PICK_H = 286, HALF_W = CARD_W / 2,
	NP_SCR_W = 114, NP_SCR_H = 166, NP_SCR_R = 16,
	NP_DOT_D = 18, NP_CYCLE_MS = 3200,
	SCR_Y = 20, LBL_Y = 196, DOT_D = 32, DOT_Y = 234,
};

static const char *const appearance_names[] = {TR_MARK("Dark"), TR_MARK("Light")};
static const char *const np_open_names[] = {TR_MARK("Mini player"), TR_MARK("Swipe left")};

/* A small flat rectangle positioned inside a miniature preview screen, styled in ink (Light or Dark). */
static lv_obj_t *mini_box(lv_obj_t *parent, int32_t x, int32_t y, int32_t w, int32_t h, int32_t r, role_t role, style_ink_t ink) {
	lv_obj_t *o = lv_obj_create(parent);
	lv_obj_remove_style_all(o);
	lv_obj_set_pos(o, x, y);
	lv_obj_set_size(o, w, h);
	if (r) lv_obj_set_style_radius(o, r, 0);
	style_apply_ink(o, PROP_BG, role, 0, ink);
	lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	return o;
}

/* ---- Light / Dark Appearance picker ----------------------------------------- */

static void on_appearance_pick(lv_event_t *e) {
	bool light = (intptr_t)lv_event_get_user_data(e) != 0;
	ui_set_appearance(light ? APPEARANCE_LIGHT : APPEARANCE_DARK);
}

void picker_appearance_sync(picker_appearance_t *p) {
	if (!p) return;
	bool light = style_appearance() == APPEARANCE_LIGHT;
	if (p->fill[0]) lv_obj_set_flag(p->fill[0], LV_OBJ_FLAG_HIDDEN, !light);
	if (p->fill[1]) lv_obj_set_flag(p->fill[1], LV_OBJ_FLAG_HIDDEN, light);
}

void picker_appearance_create(picker_appearance_t *p, lv_obj_t *card, bool bottom_hairline) {
	memset(p, 0, sizeof *p);
	lv_obj_t *wrap = lv_obj_create(card);
	lv_obj_remove_style_all(wrap);
	lv_obj_set_size(wrap, CARD_W, PICK_H);
	lv_obj_remove_flag(wrap, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

	for (int i = 0; i < 2; i++) {
		bool light = i == 0;
		style_ink_t ink = light ? INK_DARK : INK_LIGHT; /* INK_DARK = Light palette; INK_LIGHT = Dark palette */

		lv_obj_t *opt = lv_obj_create(wrap);
		lv_obj_remove_style_all(opt);
		lv_obj_set_pos(opt, i * HALF_W, 0);
		lv_obj_set_size(opt, HALF_W, PICK_H);
		lv_obj_remove_flag(opt, LV_OBJ_FLAG_SCROLLABLE);
		lv_obj_add_flag(opt, LV_OBJ_FLAG_CLICKABLE);
		kit_press_fade(opt);
		lv_obj_add_event_cb(opt, on_appearance_pick, LV_EVENT_CLICKED, (void *)(intptr_t)(light ? 1 : 0));

		/* Miniature koto screen frame */
		lv_obj_t *scr = mini_box(opt, (HALF_W - NP_SCR_W) / 2, SCR_Y, NP_SCR_W, NP_SCR_H, NP_SCR_R, ROLE_BG_GROUPED, ink);
		lv_obj_set_style_border_width(scr, 1, 0);
		style_apply(scr, PROP_BORDER, ROLE_SEP, 0);

		/* Status bar hints + large title */
		mini_box(scr, 12, 10, 20, 4, 2, ROLE_TEXT_DIM, ink);
		mini_box(scr, NP_SCR_W - 26, 9, 14, 6, 2, ROLE_TEXT_DIM, ink);
		mini_box(scr, 12, 22, 44, 8, 4, ROLE_TEXT, ink);

		/* Grouped settings card (two rows: icon chips + labels + active toggle) */
		lv_obj_t *mc = mini_box(scr, 8, 38, NP_SCR_W - 16, 72, 10, ROLE_CARD, ink);
		lv_obj_t *c1 = mini_box(mc, 8, 8, 20, 20, 6, ROLE_ICON_CHIP, ink);
		mini_box(c1, 6, 6, 8, 8, 3, ROLE_ICON, ink);
		mini_box(mc, 34, 15, 38, 6, 3, ROLE_TEXT, ink);
		mini_box(mc, 34, 36, NP_SCR_W - 16 - 34, 1, 0, ROLE_SEP_CARD, ink);

		lv_obj_t *c2 = mini_box(mc, 8, 44, 20, 20, 6, ROLE_ICON_CHIP, ink);
		mini_box(c2, 6, 6, 8, 8, 3, ROLE_ICON, ink);
		mini_box(mc, 34, 51, 26, 6, 3, ROLE_TEXT, ink);
		lv_obj_t *msw = mini_box(mc, NP_SCR_W - 16 - 30, 48, 22, 12, LV_RADIUS_CIRCLE, ROLE_CTL_FILL, ink);
		mini_box(msw, 12, 2, 8, 8, LV_RADIUS_CIRCLE, ROLE_WHITE, ink);

		/* Miniature mini player bar at bottom */
		lv_obj_t *mp = mini_box(scr, 8, 120, NP_SCR_W - 16, 36, 10, ROLE_MINI, ink);
		mini_box(mp, 7, 6, 24, 24, 5, ROLE_ACCENT_FILL, ink);
		mini_box(mp, 37, 11, 38, 5, 2, ROLE_TEXT, ink);
		mini_box(mp, 37, 20, 24, 4, 2, ROLE_TEXT_DIM, ink);
		mini_box(mp, NP_SCR_W - 16 - 16, 13, 10, 10, LV_RADIUS_CIRCLE, ROLE_CTL, ink);

		/* Label ("Light" / "Dark") */
		lv_obj_t *lbl = kit_label(opt, type_label, ROLE_TEXT, HALF_W - 16);
		lv_obj_set_style_text_align(lbl, LV_TEXT_ALIGN_CENTER, 0);
		lv_obj_set_pos(lbl, 8, LBL_Y);
		lv_label_set_text(lbl, tr(appearance_names[light ? 1 : 0]));

		/* Circular radio indicator */
		lv_obj_t *ring = lv_obj_create(opt);
		lv_obj_remove_style_all(ring);
		lv_obj_set_pos(ring, (HALF_W - DOT_D) / 2, DOT_Y);
		lv_obj_set_size(ring, DOT_D, DOT_D);
		lv_obj_set_style_radius(ring, LV_RADIUS_CIRCLE, 0);
		lv_obj_set_style_border_width(ring, 2, 0);
		style_apply(ring, PROP_BORDER, ROLE_TEXT_FAINT, 0);
		lv_obj_remove_flag(ring, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

		lv_obj_t *fill = lv_obj_create(opt);
		lv_obj_remove_style_all(fill);
		lv_obj_set_pos(fill, (HALF_W - DOT_D) / 2, DOT_Y);
		lv_obj_set_size(fill, DOT_D, DOT_D);
		lv_obj_set_style_radius(fill, LV_RADIUS_CIRCLE, 0);
		style_bg(fill, ROLE_CTL_FILL);
		lv_obj_remove_flag(fill, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
		lv_obj_center(kit_icon(fill, &icons_r24, ICON_CHECK, ROLE_ON_CTL));
		p->fill[i] = fill;
	}
	if (bottom_hairline) kit_hairline(wrap, KIT_MARGIN, PICK_H - 1, CARD_W - KIT_MARGIN, ROLE_SEP_CARD);
	picker_appearance_sync(p);
}

/* ---- Animated Open Now Playing picker --------------------------------------- */

static int32_t ease_out_q(int32_t p) {
	int32_t u = 1000 - p;
	return 1000 - (u * u * u) / 1000000;
}

static int32_t ease_inout_q(int32_t p) {
	if (p < 500) {
		int32_t q = p * 2;
		return (q * q * q) / 2000000;
	}
	int32_t u = (1000 - p) * 2;
	return 1000 - (u * u * u) / 2000000;
}

static lv_obj_t *make_mini_np(lv_obj_t *scr, bool top_edge) {
	lv_obj_t *np = lv_obj_create(scr);
	lv_obj_remove_style_all(np);
	lv_obj_set_size(np, NP_SCR_W, NP_SCR_H);
	style_bg(np, ROLE_BG);
	lv_obj_remove_flag(np, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

	if (top_edge) mini_box(np, 0, 0, NP_SCR_W, 1, 0, ROLE_SEP, INK_PAGE);
	else mini_box(np, 0, 0, 1, NP_SCR_H, 0, ROLE_SEP, INK_PAGE);

	mini_box(np, (NP_SCR_W - 22) / 2, 8, 22, 3, LV_RADIUS_CIRCLE, ROLE_TEXT_FAINT, INK_PAGE);
	mini_box(np, (NP_SCR_W - 64) / 2, 20, 64, 64, 8, ROLE_ACCENT_FILL, INK_PAGE);
	mini_box(np, (NP_SCR_W - 56) / 2, 94, 56, 6, 3, ROLE_TEXT, INK_PAGE);
	mini_box(np, (NP_SCR_W - 36) / 2, 105, 36, 4, 2, ROLE_TEXT_DIM, INK_PAGE);
	lv_obj_t *tr_bar = mini_box(np, 14, 118, NP_SCR_W - 28, 3, LV_RADIUS_CIRCLE, ROLE_SEP, INK_PAGE);
	mini_box(tr_bar, 0, 0, 34, 3, LV_RADIUS_CIRCLE, ROLE_CTL_FILL, INK_PAGE);
	mini_box(np, 24, 134, 10, 10, LV_RADIUS_CIRCLE, ROLE_TEXT_DIM, INK_PAGE);
	mini_box(np, (NP_SCR_W - 22) / 2, 128, 22, 22, LV_RADIUS_CIRCLE, ROLE_CTL_FILL, INK_PAGE);
	mini_box(np, NP_SCR_W - 34, 134, 10, 10, LV_RADIUS_CIRCLE, ROLE_TEXT_DIM, INK_PAGE);
	return np;
}

static lv_obj_t *make_touch_dot(lv_obj_t *scr, int32_t x, int32_t y) {
	lv_obj_t *d = lv_obj_create(scr);
	lv_obj_remove_style_all(d);
	lv_obj_set_pos(d, x - NP_DOT_D / 2, y - NP_DOT_D / 2);
	lv_obj_set_size(d, NP_DOT_D, NP_DOT_D);
	lv_obj_set_style_radius(d, LV_RADIUS_CIRCLE, 0);
	style_bg(d, ROLE_CTL_FILL);
	lv_obj_set_style_border_width(d, 2, 0);
	style_apply(d, PROP_BORDER, ROLE_WHITE, 0);
	lv_obj_set_style_opa(d, 0, 0);
	lv_obj_add_flag(d, LV_OBJ_FLAG_HIDDEN);
	lv_obj_remove_flag(d, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	return d;
}

static void np_anim_apply(picker_np_open_t *p, int32_t t) {
	/* --- Left preview: tap mini player -> Now Playing rises up --- */
	int32_t my = NP_SCR_H, mopa = 0;
	bool mpress = false;
	if (t >= 550 && t < 850) {
		mopa = t < 700 ? (t - 550) * 230 / 150 : 230;
		mpress = t >= 660;
	} else if (t >= 850 && t < 1450) {
		int32_t q = ease_out_q((t - 850) * 1000 / 600);
		my = NP_SCR_H - (NP_SCR_H * q) / 1000;
		mopa = t < 1050 ? 230 - (t - 850) * 230 / 200 : 0;
	} else if (t >= 1450 && t < 2350) {
		my = 0;
	} else if (t >= 2350 && t < 2850) {
		int32_t q = ease_inout_q((t - 2350) * 1000 / 500);
		my = (NP_SCR_H * q) / 1000;
	}

	if (my != p->last_my) {
		p->last_my = my;
		lv_obj_set_y(p->mini_np, my);
		lv_obj_set_flag(p->mini_np, LV_OBJ_FLAG_HIDDEN, my >= NP_SCR_H);
	}
	if (mopa != p->last_mopa) {
		p->last_mopa = mopa;
		lv_obj_set_style_opa(p->mini_dot, (lv_opa_t)mopa, 0);
		lv_obj_set_flag(p->mini_dot, LV_OBJ_FLAG_HIDDEN, mopa == 0);
	}
	if (mpress != p->last_mpress) {
		p->last_mpress = mpress;
		style_bg(p->mini_bar, mpress ? ROLE_PRESSED : ROLE_MINI);
	}

	/* --- Right preview: swipe left -> Now Playing slides in from the right --- */
	int32_t sx = NP_SCR_W, sbx = 0, sdx = 88, sopa = 0;
	if (t >= 550 && t < 750) {
		sopa = (t - 550) * 230 / 200;
	} else if (t >= 750 && t < 1450) {
		int32_t q = ease_out_q((t - 750) * 1000 / 700);
		sx = NP_SCR_W - (NP_SCR_W * q) / 1000;
		sbx = -(24 * q) / 1000;
		sdx = 88 - (64 * q) / 1000;
		sopa = 230;
	} else if (t >= 1450 && t < 2350) {
		sx = 0;
		sbx = -24;
		sdx = 24;
		sopa = t < 1650 ? 230 - (t - 1450) * 230 / 200 : 0;
	} else if (t >= 2350 && t < 2850) {
		int32_t q = ease_inout_q((t - 2350) * 1000 / 500);
		sx = (NP_SCR_W * q) / 1000;
		sbx = -24 + (24 * q) / 1000;
	}

	if (sx != p->last_sx) {
		p->last_sx = sx;
		lv_obj_set_x(p->swipe_np, sx);
		lv_obj_set_flag(p->swipe_np, LV_OBJ_FLAG_HIDDEN, sx >= NP_SCR_W);
	}
	if (sbx != p->last_sbx) {
		p->last_sbx = sbx;
		lv_obj_set_x(p->swipe_base, sbx);
	}
	if (sdx != p->last_sdx) {
		p->last_sdx = sdx;
		lv_obj_set_x(p->swipe_dot, sdx - NP_DOT_D / 2);
	}
	if (sopa != p->last_sopa) {
		p->last_sopa = sopa;
		lv_obj_set_style_opa(p->swipe_dot, (lv_opa_t)sopa, 0);
		lv_obj_set_flag(p->swipe_dot, LV_OBJ_FLAG_HIDDEN, sopa == 0);
	}
}

static void np_anim_step(void *var, int32_t v) {
	np_anim_apply((picker_np_open_t *)var, v);
}

void picker_np_open_sync(picker_np_open_t *p) {
	if (!p) return;
	bool swipe = nav_np_swipe();
	if (p->fill[0]) lv_obj_set_flag(p->fill[0], LV_OBJ_FLAG_HIDDEN, swipe);
	if (p->fill[1]) lv_obj_set_flag(p->fill[1], LV_OBJ_FLAG_HIDDEN, !swipe);
}

void picker_np_open_stop(picker_np_open_t *p) {
	if (!p) return;
	lv_anim_delete(p, np_anim_step);
	if (p->mini_np) np_anim_apply(p, 0);
}

void picker_np_open_start(picker_np_open_t *p) {
	if (!p || !p->mini_np) return;
	lv_anim_delete(p, np_anim_step);
	np_anim_apply(p, 0);
	lv_anim_t a;
	lv_anim_init(&a);
	lv_anim_set_var(&a, p);
	lv_anim_set_exec_cb(&a, np_anim_step);
	lv_anim_set_values(&a, 0, NP_CYCLE_MS);
	lv_anim_set_duration(&a, NP_CYCLE_MS);
	lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
	lv_anim_start(&a);
}

static void on_np_open_pick_mini(lv_event_t *e) {
	picker_np_open_t *p = lv_event_get_user_data(e);
	ui_set_np_swipe(false);
	picker_np_open_sync(p);
	if (p->on_change) p->on_change(p->ud);
}

static void on_np_open_pick_swipe(lv_event_t *e) {
	picker_np_open_t *p = lv_event_get_user_data(e);
	ui_set_np_swipe(true);
	picker_np_open_sync(p);
	if (p->on_change) p->on_change(p->ud);
}

void picker_np_open_create(picker_np_open_t *p, lv_obj_t *card, bool bottom_hairline, void (*on_change)(void *ud), void *ud) {
	memset(p, 0, sizeof *p);
	p->on_change = on_change;
	p->ud = ud;

	lv_obj_t *wrap = lv_obj_create(card);
	lv_obj_remove_style_all(wrap);
	lv_obj_set_size(wrap, CARD_W, PICK_H);
	lv_obj_remove_flag(wrap, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

	for (int i = 0; i < 2; i++) {
		bool swipe = i == 1;
		lv_obj_t *opt = lv_obj_create(wrap);
		lv_obj_remove_style_all(opt);
		lv_obj_set_pos(opt, i * HALF_W, 0);
		lv_obj_set_size(opt, HALF_W, PICK_H);
		lv_obj_remove_flag(opt, LV_OBJ_FLAG_SCROLLABLE);
		lv_obj_add_flag(opt, LV_OBJ_FLAG_CLICKABLE);
		kit_press_fade(opt);
		lv_obj_add_event_cb(opt, swipe ? on_np_open_pick_swipe : on_np_open_pick_mini, LV_EVENT_CLICKED, p);

		lv_obj_t *scr = mini_box(opt, (HALF_W - NP_SCR_W) / 2, SCR_Y, NP_SCR_W, NP_SCR_H, NP_SCR_R, ROLE_BG_GROUPED, INK_PAGE);
		lv_obj_set_style_clip_corner(scr, true, 0);

		lv_obj_t *base = lv_obj_create(scr);
		lv_obj_remove_style_all(base);
		lv_obj_set_size(base, NP_SCR_W, NP_SCR_H);
		lv_obj_remove_flag(base, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

		mini_box(base, 12, 10, 20, 4, 2, ROLE_TEXT_DIM, INK_PAGE);
		mini_box(base, NP_SCR_W - 26, 9, 14, 6, 2, ROLE_TEXT_DIM, INK_PAGE);
		mini_box(base, 12, 22, 44, 8, 4, ROLE_TEXT, INK_PAGE);

		if (!swipe) {
			lv_obj_t *mc = mini_box(base, 8, 38, NP_SCR_W - 16, 74, 10, ROLE_CARD, INK_PAGE);
			for (int r = 0; r < 2; r++) {
				int32_t ry = r * 37;
				lv_obj_t *ch = mini_box(mc, 8, ry + 8, 20, 20, 6, ROLE_ICON_CHIP, INK_PAGE);
				mini_box(ch, 6, 6, 8, 8, 3, ROLE_ICON, INK_PAGE);
				mini_box(mc, 34, ry + 15, r == 0 ? 44 : 34, 6, 3, ROLE_TEXT, INK_PAGE);
				if (r == 0) mini_box(mc, 34, 36, NP_SCR_W - 16 - 34, 1, 0, ROLE_SEP_CARD, INK_PAGE);
			}
			lv_obj_t *mp = mini_box(base, 8, 120, NP_SCR_W - 16, 36, 10, ROLE_MINI, INK_PAGE);
			mini_box(mp, 7, 6, 24, 24, 5, ROLE_ACCENT_FILL, INK_PAGE);
			mini_box(mp, 37, 11, 38, 5, 2, ROLE_TEXT, INK_PAGE);
			mini_box(mp, 37, 20, 24, 4, 2, ROLE_TEXT_DIM, INK_PAGE);
			mini_box(mp, NP_SCR_W - 16 - 16, 13, 10, 10, LV_RADIUS_CIRCLE, ROLE_CTL, INK_PAGE);
			p->mini_bar = mp;

			p->mini_np = make_mini_np(scr, true);
			p->mini_dot = make_touch_dot(scr, NP_SCR_W / 2, 138);
		} else {
			lv_obj_t *mc = mini_box(base, 8, 38, NP_SCR_W - 16, 118, 10, ROLE_CARD, INK_PAGE);
			for (int r = 0; r < 3; r++) {
				int32_t ry = r * 39;
				lv_obj_t *ch = mini_box(mc, 8, ry + 9, 20, 20, 6, ROLE_ICON_CHIP, INK_PAGE);
				mini_box(ch, 6, 6, 8, 8, 3, ROLE_ICON, INK_PAGE);
				mini_box(mc, 34, ry + 16, r == 0 ? 46 : r == 1 ? 34 : 40, 6, 3, ROLE_TEXT, INK_PAGE);
				if (r < 2) mini_box(mc, 34, ry + 38, NP_SCR_W - 16 - 34, 1, 0, ROLE_SEP_CARD, INK_PAGE);
			}
			p->swipe_base = base;
			p->swipe_np = make_mini_np(scr, false);
			p->swipe_dot = make_touch_dot(scr, 88, 92);
		}

		lv_obj_t *rim = lv_obj_create(opt);
		lv_obj_remove_style_all(rim);
		lv_obj_set_pos(rim, (HALF_W - NP_SCR_W) / 2, SCR_Y);
		lv_obj_set_size(rim, NP_SCR_W, NP_SCR_H);
		lv_obj_set_style_radius(rim, NP_SCR_R, 0);
		lv_obj_set_style_border_width(rim, 1, 0);
		style_apply(rim, PROP_BORDER, ROLE_SEP, 0);
		lv_obj_remove_flag(rim, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

		lv_obj_t *lbl = kit_label(opt, type_label, ROLE_TEXT, HALF_W - 16);
		lv_obj_set_style_text_align(lbl, LV_TEXT_ALIGN_CENTER, 0);
		lv_obj_set_pos(lbl, 8, LBL_Y);
		lv_label_set_text(lbl, tr(np_open_names[swipe ? 1 : 0]));

		lv_obj_t *ring = lv_obj_create(opt);
		lv_obj_remove_style_all(ring);
		lv_obj_set_pos(ring, (HALF_W - DOT_D) / 2, DOT_Y);
		lv_obj_set_size(ring, DOT_D, DOT_D);
		lv_obj_set_style_radius(ring, LV_RADIUS_CIRCLE, 0);
		lv_obj_set_style_border_width(ring, 2, 0);
		style_apply(ring, PROP_BORDER, ROLE_TEXT_FAINT, 0);
		lv_obj_remove_flag(ring, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

		lv_obj_t *fill = lv_obj_create(opt);
		lv_obj_remove_style_all(fill);
		lv_obj_set_pos(fill, (HALF_W - DOT_D) / 2, DOT_Y);
		lv_obj_set_size(fill, DOT_D, DOT_D);
		lv_obj_set_style_radius(fill, LV_RADIUS_CIRCLE, 0);
		style_bg(fill, ROLE_CTL_FILL);
		lv_obj_remove_flag(fill, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
		lv_obj_center(kit_icon(fill, &icons_r24, ICON_CHECK, ROLE_ON_CTL));
		p->fill[i] = fill;
	}
	p->last_my = p->last_mopa = p->last_sx = p->last_sbx = p->last_sdx = p->last_sopa = -999;
	p->last_mpress = true;
	np_anim_apply(p, 0);
	if (bottom_hairline) kit_hairline(wrap, KIT_MARGIN, PICK_H - 1, CARD_W - KIT_MARGIN, ROLE_SEP_CARD);
	picker_np_open_sync(p);
}
