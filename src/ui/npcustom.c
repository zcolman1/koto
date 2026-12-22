#include "src/ui/npcustom.h"

#include <stdio.h>
#include <string.h>

#include "src/core/lang.h"
#include "src/core/prefs.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/kit.h"
#include "src/ui/minibar.h"
#include "src/ui/nowplaying.h"
#include "src/ui/nplogic.h"
#include "src/ui/npprof.h"
#include "src/ui/scr_npset.h"
#include "src/ui/style.h"
#include "src/ui/theme.h"
#include "src/ui/touch.h"

/* In the header's place: Cancel, Background | Reflection, Done. At the foot, a panel of the tabs and the shown tab's
 * control: it begins as low as they allow, for the reflection above it. */
#define W 480
#define H 800
#define HEAD_H KIT_TOUCH_MIN
#define PILL_H 48
#define PILL_PAD 16
#define PILL_MIN 76
#define TABS_H 72
#define CTL_H 76
#define FOOT 4
#define PANEL_H (TABS_H + CTL_H + FOOT)
#define PANEL_Y (H - PANEL_H)
#define SIDE 12
#define GAP 8
#define SEG_PAD 4
#define CHIP_H 48
#define CHIP_PAD 16
#define CHIP_PAD_MIN 10
#define REACH ((KIT_TOUCH_MIN - PILL_H) / 2) /* a pill's or a chip's target, past its edges */
/* The slider: its value, the track (the knob's centre runs from end to end), Reset. */
#define VALUE_W 96 /* "200 %" is 90 */
#define RESET_W 84
#define TRACK_X (KIT_MARGIN + VALUE_W + 12)
#define TRACK_W (W - TRACK_X - RESET_W - SIDE - 24)
#define TRACK_H 8
#define KNOB 28
#define KNOB_HELD 36

/* What a tab holds: the background's tabs, then the reflection's. */
typedef enum { T_BG, T_SET, T_REFL, T_STRENGTH, T_FADE, T_REACH } tab_kind_t;

typedef struct {
	tab_kind_t kind;
	int set; /* T_SET's np_sets index */
} tab_t;

enum { TABS_MAX = NP_SET_COUNT + 1, REFL_CHOICES = 3 };

static const char *const refl_names[REFL_CHOICES] = {TR_MARK("Off"), TR_MARK("Below"), TR_MARK("On the floor")};

static struct {
	lv_obj_t *seg[2], *tabs, *ctl; /* tabs: NULL while closed */
	lv_obj_t *value, *fill, *knob, *reset;
	np_look_t look; /* what the page paints */
	tab_t tab;      /* the tab shown */
	tab_t last;     /* the other group's, as it was left */
	bool held;      /* a finger has the slider */
	bool moved;     /* ... and has moved it: the page shows a draft */
	int v;          /* its value */
} c;

static void build(void);

static void rebuild_cb(void *ud) {
	(void)ud;
	if (c.tabs) build();
}

/* The tabs and the control made again, after the tap on one of their chips that changed them is done with. */
static void rebuild(void) {
	lv_async_call_cancel(rebuild_cb, NULL);
	lv_async_call(rebuild_cb, NULL);
}

/* ---- what a tab's slider holds ---------------------------------------------- */

static void range(int *lo, int *hi, int *def) {
	switch (c.tab.kind) {
	case T_SET:
		*lo = np_sets[c.tab.set].lo, *hi = np_sets[c.tab.set].hi, *def = np_sets[c.tab.set].def;
		break;
	case T_STRENGTH:
		*lo = NP_REFL_STRENGTH_LO, *hi = NP_REFL_STRENGTH_HI, *def = NP_REFL_STRENGTH_DEF;
		break;
	case T_FADE:
		*lo = NP_REFL_FADE_LO, *hi = NP_REFL_FADE_HI, *def = NP_REFL_FADE_DEF;
		break;
	default:
		*lo = NP_REFL_REACH_LO, *hi = 100, *def = NP_REFL_REACH_DEF;
		break;
	}
}

static int *refl_field(void) {
	return c.tab.kind == T_STRENGTH ? &c.look.strength : c.tab.kind == T_FADE ? &c.look.fade : &c.look.reach;
}

static int get_value(void) {
	return c.tab.kind == T_SET ? c.look.set[c.tab.set] : *refl_field();
}

static void put_value(int v) {
	if (c.tab.kind == T_SET) c.look.set[c.tab.set] = (short)v;
	else *refl_field() = v;
}

/* The reflection's Opacity and Length in percent, its Falloff from 0 (linear) to 100 (the square). */
static void value_text(int v, char *buf, size_t n) {
	if (c.tab.kind == T_SET) np_set_text((np_set_t)c.tab.set, v, buf, n);
	else if (c.tab.kind == T_FADE) snprintf(buf, n, "%d", v - NP_REFL_FADE_LO);
	else snprintf(buf, n, "%d %%", v);
}

/* ---- pieces ----------------------------------------------------------------- */

static lv_obj_t *plain(lv_obj_t *parent, int32_t x, int32_t y, int32_t w, int32_t h) {
	lv_obj_t *o = lv_obj_create(parent);
	lv_obj_remove_style_all(o);
	lv_obj_set_pos(o, x, y);
	lv_obj_set_size(o, w, h);
	lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	return o;
}

static int32_t text_w(const char *t, const lv_font_t *font) {
	return lv_text_get_width(t, (uint32_t)strlen(t), font, 0);
}

/* A pill of a text, w wide, its target KIT_TOUCH_MIN tall. */
static lv_obj_t *pill(lv_obj_t *parent, const char *t, const lv_font_t *font, role_t fg, int32_t w, int32_t h, lv_event_cb_t cb, intptr_t ud) {
	lv_obj_t *b = plain(parent, 0, 0, w, h);
	lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
	lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_ext_click_area(b, (KIT_TOUCH_MIN - h) / 2);
	lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, (void *)ud);
	lv_obj_t *l = kit_label(b, font, fg, w);
	lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
	lv_label_set_text(l, t);
	lv_obj_center(l);
	return b;
}

/* Lays n chips out in row, w[i] wide with CHIP_PAD at the sides and GAP apart. Three or more fill its width, with a little
 * less at the sides if that makes them fit; else it scrolls, to `on`. */
static void place_chips(lv_obj_t *row, const int32_t *w, int n, int on) {
	int32_t sum = 0;
	for (int i = 0; i < n; i++) sum += w[i];
	int32_t room = W - 2 * SIDE - sum - (n - 1) * GAP, x = SIDE, more = 0;
	if (n > 2 && room >= -2 * (CHIP_PAD - CHIP_PAD_MIN) * n) {
		more = (room - (room < 0 ? n - 1 : 0)) / n; /* rounded down */
		room = 0;
	}
	for (int i = 0; i < n; i++) {
		lv_obj_t *b = lv_obj_get_child(row, i);
		lv_obj_set_size(b, w[i] + more, CHIP_H);
		lv_obj_set_pos(b, x, (lv_obj_get_style_height(row, 0) - CHIP_H) / 2);
		lv_obj_set_width(lv_obj_get_child(b, 0), w[i] + more);
		x += w[i] + more + GAP;
	}
	lv_obj_set_flag(row, LV_OBJ_FLAG_SCROLLABLE, room < 0);
	if (room >= 0) return;
	plain(row, x - GAP, 0, SIDE, 1); /* the margin past the last one */
	lv_obj_update_layout(row);
	int32_t mid = lv_obj_get_x(lv_obj_get_child(row, on)) + w[on] / 2, max = x - GAP + SIDE - W, to = mid - W / 2;
	lv_obj_scroll_to_x(row, to < 0 ? 0 : to > max ? max : to, LV_ANIM_OFF);
}

/* ---- the slider ------------------------------------------------------------- */

static void paint_slider(void) {
	int lo, hi, def;
	range(&lo, &hi, &def);
	char t[24];
	value_text(c.v, t, sizeof t);
	kit_label_set(c.value, t);
	int32_t x = (c.v - lo) * TRACK_W / (hi - lo), k = c.held ? KNOB_HELD : KNOB;
	lv_obj_set_width(c.fill, x);
	lv_obj_set_size(c.knob, k, k);
	lv_obj_set_pos(c.knob, TRACK_X + x - k / 2, (CTL_H - k) / 2);
	style_text(lv_obj_get_child(c.reset, 0), NULL, c.v == def ? ROLE_TEXT_FAINT : ROLE_CTL);
}

static void set_value(int v) {
	c.v = v;
	put_value(v);
	paint_slider();
}

/* The finger's place on the track is the value; the page paints drafts as it moves, then the whole look. */
static void on_track(lv_event_t *e) {
	lv_event_code_t code = lv_event_get_code(e);
	if (code == LV_EVENT_PRESSED || code == LV_EVENT_PRESSING) {
		lv_point_t p;
		lv_indev_get_point(lv_indev_active(), &p);
		int lo, hi, def;
		range(&lo, &hi, &def);
		int32_t x = LV_CLAMP(0, p.x - TRACK_X, TRACK_W);
		int v = lo + (x * (hi - lo) + TRACK_W / 2) / TRACK_W;
		if (c.held && v == c.v) return;
		bool moved = v != c.v;
		c.held = true;
		set_value(v);
		if (!moved) return;
		c.moved = true;
		nowplaying_preview(&c.look, true);
	} else if ((code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST || code == LV_EVENT_INDEV_RESET) && c.held) {
		c.held = false;
		paint_slider();
		if (c.moved) nowplaying_preview(&c.look, false);
		c.moved = false;
	}
}

static void on_reset(lv_event_t *e) {
	(void)e;
	int lo, hi, def;
	range(&lo, &hi, &def);
	if (c.v == def) return;
	set_value(def);
	nowplaying_preview(&c.look, false);
}

static void build_slider(void) {
	c.v = get_value();
	c.value = kit_label(c.ctl, type_headline, ROLE_TEXT, VALUE_W);
	lv_obj_align(c.value, LV_ALIGN_LEFT_MID, KIT_MARGIN, 0);
	lv_obj_t *bar = plain(c.ctl, TRACK_X, (CTL_H - TRACK_H) / 2, TRACK_W, TRACK_H);
	lv_obj_set_style_radius(bar, LV_RADIUS_CIRCLE, 0);
	style_bg(bar, ROLE_PRESSED);
	c.fill = plain(bar, 0, 0, 0, TRACK_H);
	lv_obj_set_style_radius(c.fill, LV_RADIUS_CIRCLE, 0);
	style_bg(c.fill, ROLE_CTL_FILL);
	c.knob = plain(c.ctl, 0, 0, KNOB, KNOB);
	lv_obj_set_style_radius(c.knob, LV_RADIUS_CIRCLE, 0);
	style_bg(c.knob, ROLE_WHITE);
	lv_obj_set_style_shadow_width(c.knob, 10, 0);
	lv_obj_set_style_shadow_offset_y(c.knob, 2, 0);
	lv_obj_set_style_shadow_opa(c.knob, LV_OPA_40, 0);
	lv_obj_set_style_shadow_color(c.knob, lv_color_black(), 0);
	lv_obj_t *band = plain(c.ctl, TRACK_X - KNOB, 0, TRACK_W + 2 * KNOB, CTL_H);
	lv_obj_add_flag(band, LV_OBJ_FLAG_CLICKABLE | TOUCH_FLAG_DRAGS);
	touch_set_read_at_frame(band);
	lv_obj_add_event_cb(band, on_track, LV_EVENT_ALL, NULL);
	c.reset = pill(c.ctl, tr("Reset"), type_secondary, ROLE_CTL, RESET_W, CHIP_H, on_reset, 0);
	lv_obj_set_pos(c.reset, W - SIDE - RESET_W, (CTL_H - CHIP_H) / 2);
	style_press_only(c.reset, ROLE_PRESSED);
	paint_slider();
}

/* ---- the choices: the background, the reflection ------------------------------ */

static int refl_choice(void) {
	return !c.look.reflection ? 0 : c.look.floor ? 2 : 1;
}

static void on_choice(lv_event_t *e) {
	int i = (int)(intptr_t)lv_event_get_user_data(e);
	if (c.tab.kind == T_BG) {
		if (c.look.bg == (np_bg_t)i) return;
		c.look.bg = (np_bg_t)i;
	} else {
		if (refl_choice() == i) return;
		c.look.reflection = i > 0;
		if (i) c.look.floor = i == 2;
	}
	nowplaying_preview(&c.look, false);
	rebuild(); /* the settings that go with it */
}

static void build_choices(void) {
	bool bg = c.tab.kind == T_BG;
	int n = bg ? NP_BG_COUNT : REFL_CHOICES, cur = bg ? (int)c.look.bg : refl_choice();
	int32_t w[NP_BG_COUNT]; /* the more of the two */
	for (int i = 0; i < n; i++) {
		const char *t = tr(bg ? np_bg_label((np_bg_t)i) : refl_names[i]);
		w[i] = text_w(t, type_secondary) + 2 * CHIP_PAD;
		lv_obj_t *b = pill(c.ctl, t, type_secondary, i == cur ? ROLE_ON_CTL : ROLE_TEXT, w[i], CHIP_H, on_choice, i);
		style_pressable(b, i == cur ? ROLE_CTL_FILL : ROLE_PRESSED, i == cur ? ROLE_CTL_PRESSED : ROLE_KEY_DOWN);
	}
	place_chips(c.ctl, w, n, cur);
}

/* ---- the tabs --------------------------------------------------------------- */

static bool refl_group(void) {
	return c.tab.kind >= T_REFL;
}

static const char *tab_name(const tab_t *t) {
	switch (t->kind) {
	case T_SET: return tr(np_sets[t->set].name);
	case T_STRENGTH: return tr("Opacity");
	case T_FADE: return tr("Falloff");
	case T_REACH: return tr("Length");
	default: return tr("Style");
	}
}

/* The shown group's tabs: the background's style and its settings, or the reflection's and, while it is on, its. */
static int tab_list(tab_t *out) {
	int n = 0;
	if (refl_group()) {
		for (int k = T_REFL; k <= (c.look.reflection ? T_REACH : T_REFL); k++) out[n++] = (tab_t){(tab_kind_t)k, 0};
		return n;
	}
	out[n++] = (tab_t){T_BG, 0};
	for (int i = 0; i < NP_SET_COUNT; i++)
		if (np_sets[i].bg == c.look.bg) out[n++] = (tab_t){T_SET, i};
	return n;
}

static bool is_tab(const tab_t *t) {
	return t->kind == c.tab.kind && t->set == c.tab.set;
}

static void on_tab(lv_event_t *e) {
	int i = (int)(intptr_t)lv_event_get_user_data(e);
	tab_t list[TABS_MAX];
	if (i >= tab_list(list) || is_tab(&list[i])) return;
	c.tab = list[i];
	rebuild();
}

static void build_tabs(void) {
	tab_t list[TABS_MAX];
	int32_t w[TABS_MAX];
	int n = tab_list(list), on = 0;
	for (int i = 0; i < n; i++) {
		if (is_tab(&list[i])) on = i;
		w[i] = text_w(tab_name(&list[i]), type_secondary) + 2 * CHIP_PAD;
	}
	for (int i = 0; i < n; i++) {
		lv_obj_t *b = pill(c.tabs, tab_name(&list[i]), type_secondary, i == on ? ROLE_TEXT : ROLE_TEXT_DIM, w[i], CHIP_H, on_tab, i);
		if (i == on) style_bg(b, ROLE_KEY_DOWN);
		else style_press_only(b, ROLE_PRESSED);
	}
	place_chips(c.tabs, w, n, on);
}

/* ---- Background | Reflection ------------------------------------------------ */

static void on_seg(lv_event_t *e) {
	if ((intptr_t)lv_event_get_user_data(e) == refl_group()) return;
	tab_t t = c.last;
	c.last = c.tab;
	c.tab = t;
	rebuild();
}

static void build_seg(lv_obj_t *head, int32_t x, int32_t w) {
	lv_obj_t *box = plain(head, x, (HEAD_H - PILL_H) / 2, w, PILL_H);
	lv_obj_set_style_radius(box, LV_RADIUS_CIRCLE, 0);
	style_bg(box, ROLE_SURFACE);
	lv_obj_add_flag(box, LV_OBJ_FLAG_OVERFLOW_VISIBLE); /* the halves' targets */
	const char *names[2] = {tr("Background"), tr("Reflection")};
	int32_t half = w / 2 - SEG_PAD;
	bool small = false; /* the caption's size where a half has no room for the other */
	for (int i = 0; i < 2; i++) small |= text_w(names[i], type_secondary) > half - 12;
	for (int i = 0; i < 2; i++) {
		c.seg[i] = pill(box, names[i], small ? type_caption : type_secondary, ROLE_TEXT, half, PILL_H - 2 * SEG_PAD, on_seg, i);
		lv_obj_set_pos(c.seg[i], SEG_PAD + i * half, SEG_PAD);
	}
}

/* The controls as c.tab and c.look are. */
static void build(void) {
	for (int i = 0; i < 2; i++) {
		bool on = i == (int)refl_group();
		if (on) style_bg(c.seg[i], ROLE_KEY_DOWN);
		else style_press_only(c.seg[i], ROLE_PRESSED);
		style_text(lv_obj_get_child(c.seg[i], 0), NULL, on ? ROLE_TEXT : ROLE_TEXT_DIM);
	}
	lv_obj_clean(c.tabs);
	lv_obj_clean(c.ctl);
	lv_obj_scroll_to_x(c.ctl, 0, LV_ANIM_OFF);
	lv_obj_remove_flag(c.ctl, LV_OBJ_FLAG_SCROLLABLE);
	c.held = c.moved = false;
	build_tabs();
	if (c.tab.kind == T_BG || c.tab.kind == T_REFL) build_choices();
	else build_slider();
}

/* ---- open and close --------------------------------------------------------- */

/* Now Playing begins to close and takes these with it: nothing of them acts from here. */
static void closed(void) {
	lv_async_call_cancel(rebuild_cb, NULL);
	c.tabs = NULL;
	c.held = false;
}

static void on_done(lv_event_t *e) {
	(void)e;
	if (!c.tabs) return;
	np_look_t saved;
	np_look_read(&saved);
	if (!np_look_equal(&saved, &c.look)) {
		np_look_write(&c.look);
		if (minibar_style_parse(prefs_get("ui.mini", NULL)) == MINIBAR_SAME) minibar_style_changed();
		npset_page_changed();
	}
	nowplaying_close();
}

static void on_cancel(lv_event_t *e) {
	(void)e;
	if (c.tabs) nowplaying_close();
}

static lv_obj_t *head_pill(lv_obj_t *head, const char *t, bool primary, lv_event_cb_t cb) {
	int32_t w = text_w(t, type_secondary) + 2 * PILL_PAD;
	lv_obj_t *b = pill(head, t, type_secondary, primary ? ROLE_ON_CTL : ROLE_TEXT, w < PILL_MIN ? PILL_MIN : w, PILL_H, cb, 0);
	style_pressable(b, primary ? ROLE_CTL_FILL : ROLE_SURFACE, primary ? ROLE_CTL_PRESSED : ROLE_PRESSED);
	return b;
}

/* A row of the panel that scrolls sideways when its chips are wider. */
static lv_obj_t *chip_row(lv_obj_t *panel, int32_t y, int32_t h) {
	lv_obj_t *r = plain(panel, 0, y, W, h);
	lv_obj_set_scroll_dir(r, LV_DIR_HOR);
	lv_obj_set_scrollbar_mode(r, LV_SCROLLBAR_MODE_OFF);
	return r;
}

void npcustom_open(void) {
	if (c.tabs) return;
	lv_obj_t *head, *page = nowplaying_edit(&head, closed);
	if (!page) return;
	np_look_read(&c.look);
	c.tab = (tab_t){T_BG, 0};
	c.last = (tab_t){T_REFL, 0};

	lv_obj_t *cancel = head_pill(head, tr("Cancel"), false, on_cancel), *done = head_pill(head, tr("Done"), true, on_done);
	int32_t cw = lv_obj_get_style_width(cancel, 0), dw = lv_obj_get_style_width(done, 0);
	lv_obj_set_pos(cancel, SIDE, (HEAD_H - PILL_H) / 2);
	lv_obj_set_pos(done, W - SIDE - dw, (HEAD_H - PILL_H) / 2);
	build_seg(head, SIDE + cw + GAP, W - 2 * SIDE - 2 * GAP - cw - dw);

	/* Taller than what shows by the radius, so its bottom corners are off the screen; edged as a sheet with no shade is. */
	lv_obj_t *p = plain(page, 0, PANEL_Y, W, PANEL_H + KIT_R_SHEET);
	lv_obj_add_flag(p, LV_OBJ_FLAG_CLICKABLE);
	style_bg(p, ROLE_CARD);
	lv_obj_set_style_radius(p, KIT_R_SHEET, 0);
	style_apply(p, PROP_BORDER, ROLE_SEP_CARD, 0);
	lv_obj_set_style_border_width(p, 1, 0);
	lv_obj_set_style_pad_all(p, -1, 0); /* the border counts as padding */
	c.tabs = chip_row(p, 0, TABS_H);
	c.ctl = chip_row(p, TABS_H, CTL_H);
	build();
}
