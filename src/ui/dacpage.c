#include "src/ui/dacpage.h"

#include <stdio.h>
#include <string.h>

#include "src/core/lang.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/nighttint.h"
#include "src/ui/theme.h"
#include "src/ui/touch.h"

#define ROOT_H (800 - KIT_STATUS_H)
#define EDGE 24       /* the button's distance from the bottom edge */
#define BTN_Y (ROOT_H - EDGE - KIT_BUTTON_H)           /* Try again: pinned to the bottom edge */
#define ERR_Y (BTN_Y - 8 - 28)                         /* the error line above it (secondary's line is under 28) */
#define RING 150      /* the ring's outer circle */
#define RING_W 6      /* its width: the disc inside is RING - 2 RING_W */
#define PILL_H 36    /* the rate badge, over the ring's bottom edge */
#define PILL_EDGE 4  /* its rim in the page's colour, parting it from the ring */
#define GLOW 60      /* the glow's width round the ring */
#define HIT_PAD 8     /* a slider takes a press this far outside its track */
#define SLOP 8        /* a slider moves once the finger is this far across from the press */
#define KNOB 28
#define SOUND_W 112   /* Sound, in the bar's right end */

void dacpage_set_text(lv_obj_t *l, const char *text) {
	if (strcmp(lv_label_get_text(l), text) != 0) lv_label_set_text(l, text);
}

void dacpage_number(lv_obj_t *l, int v) {
	char t[16];
	snprintf(t, sizeof t, "%d", v);
	dacpage_set_text(l, t);
}

void dacpage_khz(char *out, size_t cap, uint32_t rate) {
	/* TR: a sample rate in kilohertz: "96 kHz". */
	if (rate % 1000 == 0) snprintf(out, cap, tr("%u kHz"), (unsigned)(rate / 1000));
	/* TR: a sample rate with one decimal: "44.1 kHz". Keep the dot or use your decimal mark. */
	else if (rate % 100 == 0) snprintf(out, cap, tr("%u.%u kHz"), (unsigned)(rate / 1000), (unsigned)(rate % 1000 / 100));
	/* TR: a sample rate with two decimals: "88.20 kHz". */
	else snprintf(out, cap, tr("%u.%02u kHz"), (unsigned)(rate / 1000), (unsigned)(rate % 1000 / 10));
}

/* ---- the sliders ------------------------------------------------------------ */

void dacslider_paint(dacslider_t *sl, int v) {
	v = v < 0 ? 0 : v > 100 ? 100 : v;
	sl->value = v;
	int32_t x = v * (sl->track_w - KNOB) / 100;
	lv_obj_set_x(sl->knob, sl->track_x + x);
	lv_obj_set_width(sl->fill, x + KNOB / 2);
}

bool dacslider_hit(const dacslider_t *sl, int32_t x, int32_t y) {
	if (sl->off || !sl->row || !lv_obj_is_visible(sl->row)) return false;
	lv_area_t a;
	lv_obj_get_coords(sl->row, &a);
	return y >= a.y1 && y <= a.y2 && x >= a.x1 + sl->track_x - HIT_PAD && x <= a.x1 + sl->track_x + sl->track_w + HIT_PAD;
}

void dacslider_end(dacslider_t *sl) {
	sl->pressing = sl->sliding = false;
}

bool dacslider_sliding(const dacslider_t *sl) {
	return sl->sliding;
}

static void on_slider(lv_event_t *e) {
	dacslider_t *sl = lv_event_get_user_data(e);
	lv_event_code_t code = lv_event_get_code(e);
	lv_indev_t *pointer = lv_indev_active();
	lv_point_t p = {0};
	if (pointer) lv_indev_get_point(pointer, &p);
	if (code == LV_EVENT_PRESSED) {
		sl->pressing = dacslider_hit(sl, p.x, p.y);
		if (!sl->pressing) return;
		sl->sliding = false;
		sl->x0 = p.x;
		sl->y0 = p.y;
	} else if (code == LV_EVENT_PRESSING && sl->pressing) {
		if (!sl->sliding) {
			if (pointer && lv_indev_get_scroll_obj(pointer)) { /* something scrolls: not a slide */
				sl->pressing = false;
				return;
			}
			int32_t dx = p.x - sl->x0, dy = p.y - sl->y0;
			if (LV_ABS(dx) <= SLOP || LV_ABS(dy) > LV_ABS(dx)) return;
			sl->sliding = true;
		}
		lv_area_t a;
		lv_obj_get_coords(sl->row, &a);
		int32_t span = sl->track_w - KNOB;
		int v = (int)(((p.x - a.x1 - sl->track_x - KNOB / 2) * 100 + span / 2) / span);
		v = v < 0 ? 0 : v > 100 ? 100 : v;
		if (v == sl->value) return;
		dacslider_paint(sl, v);
		if (sl->moved) sl->moved(v);
	} else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
		bool slid = sl->sliding;
		dacslider_end(sl);
		if (slid && sl->done) sl->done(sl->value);
	}
}

void dacslider_make(dacslider_t *sl, lv_obj_t *row, int32_t x, int32_t y, int32_t w, void (*moved)(int),
	void (*done)(int)) {
	sl->row = row;
	sl->track_x = x;
	sl->track_w = w;
	sl->moved = moved;
	sl->done = done;
	lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE | TOUCH_FLAG_DRAGS);
	touch_set_read_at_frame(row);
	lv_obj_add_event_cb(row, on_slider, LV_EVENT_ALL, sl);
	lv_obj_t *track = lv_obj_create(row);
	lv_obj_remove_style_all(track);
	lv_obj_set_size(track, w, DACSLIDER_TRACK_H);
	lv_obj_set_pos(track, x, y);
	lv_obj_set_style_radius(track, DACSLIDER_TRACK_H / 2, 0);
	style_bg(track, ROLE_PRESSED);
	lv_obj_remove_flag(track, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	sl->fill = lv_obj_create(track);
	lv_obj_remove_style_all(sl->fill);
	lv_obj_set_size(sl->fill, 0, DACSLIDER_TRACK_H);
	lv_obj_set_style_radius(sl->fill, DACSLIDER_TRACK_H / 2, 0);
	style_bg(sl->fill, ROLE_CTL_FILL);
	lv_obj_remove_flag(sl->fill, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	sl->knob = lv_obj_create(row); /* the row's, not the track's: it is taller than the track */
	lv_obj_remove_style_all(sl->knob);
	lv_obj_set_size(sl->knob, KNOB, KNOB);
	lv_obj_set_y(sl->knob, y + (DACSLIDER_TRACK_H - KNOB) / 2);
	lv_obj_set_style_radius(sl->knob, LV_RADIUS_CIRCLE, 0);
	style_bg(sl->knob, ROLE_CTL_FILL);
	lv_obj_remove_flag(sl->knob, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	dacslider_paint(sl, 0);
}

/* ---- the ring --------------------------------------------------------------- */

lv_obj_t *dacpage_plain(lv_obj_t *parent, int32_t w, int32_t h) {
	lv_obj_t *o = lv_obj_create(parent);
	lv_obj_remove_style_all(o);
	lv_obj_set_size(o, w, h);
	lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	return o;
}

/* The glow is a baked colour: every ring made refreshes it when the accent or appearance changes. */
#define MAX_RINGS 4
static dacring_t *rings[MAX_RINGS];
static int n_rings;

static void rings_refresh(void) {
	lv_color_t glow = nighttint_color(style_rgb(ROLE_ACCENT_FILL));
	for (int i = 0; i < n_rings; i++) lv_obj_set_style_shadow_color(rings[i]->ring, glow, 0);
}

void dacring_make(dacring_t *r, lv_obj_t *col, const char *glyph) {
	if (n_rings < MAX_RINGS) {
		if (n_rings == 0) style_listen(rings_refresh);
		rings[n_rings++] = r;
	}
	r->ring = dacpage_plain(col, RING, RING);
	lv_obj_add_flag(r->ring, LV_OBJ_FLAG_OVERFLOW_VISIBLE); /* the badge hangs below it */
	lv_obj_set_style_margin_bottom(r->ring, PILL_H / 2, 0);
	lv_obj_set_style_radius(r->ring, LV_RADIUS_CIRCLE, 0);
	lv_obj_set_style_shadow_width(r->ring, GLOW, 0); /* drawn once: no animation */
	lv_obj_set_style_shadow_spread(r->ring, 10, 0);
	lv_obj_set_style_shadow_color(r->ring, nighttint_color(style_rgb(ROLE_ACCENT_FILL)), 0); /* dacring_set follows the appearance */
	lv_obj_set_style_shadow_opa(r->ring, LV_OPA_TRANSP, 0);
	style_bg(r->ring, ROLE_SEP);
	lv_obj_t *disc = dacpage_plain(r->ring, RING - 2 * RING_W, RING - 2 * RING_W);
	lv_obj_center(disc);
	lv_obj_set_style_radius(disc, LV_RADIUS_CIRCLE, 0);
	style_bg(disc, ROLE_ACCENT_CHIP);
	lv_obj_center(kit_icon(disc, &icons_r64, glyph, ROLE_ACCENT));

	r->pill = dacpage_plain(r->ring, LV_SIZE_CONTENT, PILL_H);
	lv_obj_align(r->pill, LV_ALIGN_BOTTOM_MID, 0, PILL_H / 2);
	lv_obj_set_style_radius(r->pill, PILL_H / 2, 0);
	lv_obj_set_style_pad_hor(r->pill, 16, 0);
	lv_obj_set_style_border_width(r->pill, PILL_EDGE, 0);
	style_apply(r->pill, PROP_BORDER, ROLE_BG_GROUPED, 0);
	style_bg(r->pill, ROLE_ACCENT_CHIP);
	r->pill_text = lv_label_create(r->pill);
	style_text(r->pill_text, type_caption, ROLE_ACCENT);
	lv_obj_center(r->pill_text);
	lv_obj_add_flag(r->pill, LV_OBJ_FLAG_HIDDEN);
}

void dacring_set(dacring_t *r, bool connected, const char *badge, bool badge_error) {
	style_bg(r->ring, connected ? ROLE_ACCENT_FILL : ROLE_SEP); /* a static ring: no animation while audio runs */
	lv_color_t glow = nighttint_color(style_rgb(ROLE_ACCENT_FILL)); /* the appearance's accent, as it is now */
	if (!lv_color_eq(lv_obj_get_style_shadow_color(r->ring, 0), glow)) lv_obj_set_style_shadow_color(r->ring, glow, 0);
	lv_obj_set_style_shadow_opa(r->ring, connected ? LV_OPA_40 : LV_OPA_TRANSP, 0); /* a soft glow while connected */
	if (badge) {
		dacpage_set_text(r->pill_text, badge);
		style_text(r->pill_text, NULL, badge_error ? ROLE_BAT_LOW : ROLE_ACCENT);
	}
	lv_obj_set_flag(r->pill, LV_OBJ_FLAG_HIDDEN, !badge);
}

/* ---- the page --------------------------------------------------------------- */

lv_obj_t *dacpage_line(lv_obj_t *parent, const lv_font_t *font, role_t role) {
	lv_obj_t *l = lv_label_create(parent);
	style_text(l, font, role);
	lv_obj_set_width(l, DACPAGE_TEXT_W);
	lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
	lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
	lv_label_set_text(l, "");
	return l;
}

static void on_sound(lv_event_t *e) {
	(void)e;
	nav_go(SCR_SOUND, 0); /* going on: the mode keeps running (the pages' hide) */
}

/* Sound: accent text in the bar's right end, as Library's Search. */
static void make_sound_button(lv_obj_t *header) {
	lv_obj_t *b = lv_obj_create(header);
	lv_obj_remove_style_all(b);
	lv_obj_set_size(b, SOUND_W, KIT_TOPBAR_H);
	lv_obj_set_pos(b, 480 - SOUND_W, 0);
	lv_obj_set_style_radius(b, KIT_R_BUTTON, 0);
	style_apply(b, PROP_BG, ROLE_SURFACE, LV_STATE_PRESSED);
	lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(b, on_sound, LV_EVENT_CLICKED, NULL);
	lv_obj_t *label = lv_label_create(b);
	style_text(label, type_label, ROLE_HEADER); /* as the back label */
	lv_label_set_text(label, tr("Sound"));
	lv_obj_center(label);
	nav_header_set_right(header, SOUND_W);
}

lv_obj_t *dacpage_make(nav_screen_t *scr, const char *title, bool to_bottom) {
	lv_obj_t *root = nav_make_root();
	scr->root = root;
	scr->grouped = true;
	style_bg(root, ROLE_BG_GROUPED);
	lv_obj_t *header = nav_header(root, title, true);
	nav_header_set_labels(header, false, true);
	make_sound_button(header);
	lv_obj_t *col = lv_obj_create(root);
	lv_obj_remove_style_all(col);
	lv_obj_set_pos(col, 0, KIT_TOPBAR_H);
	lv_obj_set_size(col, 480, (to_bottom ? ROOT_H : ERR_Y) - KIT_TOPBAR_H); /* above the error line and the button */
	lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(col, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_row(col, 12, 0);
	lv_obj_set_style_pad_top(col, GLOW / 2, 0);
	/* The glow reaches GLOW / 2 + its spread above the ring, past the column's top: drawn over the
	 * top bar's edge (the same colour) rather than cut. */
	lv_obj_add_flag(col, LV_OBJ_FLAG_OVERFLOW_VISIBLE);
	lv_obj_set_style_pad_bottom(col, 16, 0);
	/* Every layout fits, and nothing moves: plugged in, the USB audio driver's interrupts leave the
	 * UI about half the CPU (device-notes), and an elastic drag would redraw the page each frame. */
	lv_obj_remove_flag(col, LV_OBJ_FLAG_SCROLLABLE);
	nav_header_track(header, col);
	return col;
}

void dacpage_pinned(lv_obj_t *root, lv_obj_t **error, lv_obj_t **retry, lv_event_cb_t cb) {
	lv_obj_t *l = lv_label_create(root);
	style_text(l, type_secondary, ROLE_BAT_LOW);
	lv_obj_set_width(l, DACPAGE_CARD_W);
	lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
	lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
	lv_label_set_text(l, "");
	lv_obj_set_pos(l, 16, ERR_Y);
	*error = l;
	*retry = kit_button(root, KIT_BUTTON_PRIMARY, NULL, tr("Try again"), 16, BTN_Y, DACPAGE_CARD_W, cb, NULL);
}
