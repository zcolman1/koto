#include "src/ui/statusbar.h"

#include "lvgl_private.h" /* lv_cover_check_info_t */

#include <stdio.h>
#include <string.h>

#include "src/core/prefs.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/kit.h"
#include "src/ui/theme.h"

#define LEFT_X 12
#define RIGHT_X 468 /* the right group ends here */
#define SHELL_W 38
#define SHELL_H 19
#define BORDER 2
#define FILL_MAX_W 32
#define FILL_H 13
#define FILL_INSET 3 /* from the shell's outer left edge: the border and a 1 px gap */
#define FILL_RADIUS 2
#define GAP_PCT_SHELL 6
#define GAP_NUM_PCT 1 /* the percentage number, then the % glyph */
#define GAP_VOL_PCT 16
#define GAP_VOL_NUM 3
#define GAP_TIME_GLYPH 14 /* the time, then the first connection glyph */
#define GAP_GLYPH 10      /* between the connection glyphs */
#define GAP_SLEEP_NUM 3   /* the sleep timer glyph, then its minutes */
#define LOW_PCT 10
#define SCREEN_W_BAR 480

static struct {
	lv_obj_t *bar, *content, *time, *vol_icon, *vol_num, *pct, *pct_icon, *bt_icon, *amb, *wifi_icon, *sleep_icon, *sleep_num;
	lv_obj_t *body, *fill;
	bool suppressed;
	bool hidden;
	lv_obj_t *page_img; /* statusbar_set_page_image's, made at its first use; hidden while none */
	const lv_image_dsc_t *page_dsc; /* the backdrop's slice shown, or NULL */
	/* statusbar_split's: the two pages' backgrounds, left and right of the seam, while split */
	struct {
		lv_obj_t *box, *img;
		role_t role;
	} part[2];
	bool split;
	int32_t seam; /* ... where they meet, and their inks */
	style_ink_t side[2][2]; /* each page's, for the bar's left end and its right */
	bool clear; /* statusbar_set_clear: transparent background over a full-height transition card */
	int volume_step, battery;
	bool charging;
	int bt;     /* statusbar_set_bt's state: 0 hidden, 1 faint, 2 connected */
	bool amb_on; /* ambient plays */
	int sleep;   /* statusbar_set_sleep's minutes: -2 off, -1 on with no minutes, else the minutes left */
	int wifi;   /* statusbar_set_wifi's state: 0 hidden, 1 faint, 2 connected */
	bool volume_host; /* the USB DAC's One volume: the host holds the level */
	role_t bg; /* the background role, from statusbar_set_page_bg */
	style_ink_t ink[2]; /* statusbar_set_ink's: the left end's and the right's */
	bool over_panel;
	bool panel_dark; /* ... a dark one: the dark set's text */
	int32_t index; /* the bar's child index before it moved over the panel */
} sb = {.volume_step = -1, .battery = -1, .sleep = -2, .bg = ROLE_BG};

/* Placed at x, centred in the bar's height by the font's line (layout() sets x again). */
static lv_obj_t *place(lv_obj_t *l, int x, const lv_font_t *font) {
	lv_obj_set_pos(l, x, (KIT_STATUS_H - lv_font_get_line_height(font)) / 2);
	return l;
}

static lv_obj_t *make_label(lv_obj_t *parent, int x, const lv_font_t *font, role_t role) {
	lv_obj_t *l = lv_label_create(parent);
	style_text(l, font, role);
	lv_label_set_text(l, "");
	return place(l, x, font);
}

static lv_obj_t *make_icon(lv_obj_t *parent, const lv_font_t *font, const char *glyph, role_t role) {
	return place(kit_icon(parent, font, glyph, role), 0, font);
}

static lv_obj_t *make_box(lv_obj_t *parent, int x, int y, int w, int h, role_t role) {
	lv_obj_t *o = lv_obj_create(parent);
	lv_obj_remove_style_all(o);
	lv_obj_set_pos(o, x, y);
	lv_obj_set_size(o, w, h);
	style_bg(o, role);
	lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
	return o;
}

/* A colour role from the dark set while the bar is over the Control Panel (dark in both appearances), else in the
 * page's ink for its end of the bar (while two pages show, the page's its middle is over). */
static void paint(lv_obj_t *o, style_prop_t p, role_t r) {
	int32_t mid = lv_obj_get_x(o) + lv_obj_get_width(o) / 2;
	bool right = mid >= SCREEN_W_BAR / 2;
	style_ink_t ink = sb.ink[right];
	if (sb.over_panel) ink = sb.panel_dark ? INK_LIGHT : INK_PAGE;
	else if (sb.split) ink = sb.side[mid >= sb.seam][right];
	style_apply_ink(o, p, r, 0, ink);
}

bool statusbar_pref(const char *key) {
	return strcmp(prefs_get(key, "1"), "0") != 0;
}

static bool shown(lv_obj_t *o) {
	return !lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN);
}

/* Left: the time, then [Wi-Fi], [Bluetooth], [ambient], [sleep timer [minutes]] (the glyphs from the left edge with
 * no time). Right, from the right: the shell, the % glyph, the percentage (or not: statusbar_pref), the volume icon,
 * the volume number. */
static void layout(void) {
	int x = LEFT_X;
	if (shown(sb.time)) x += lv_obj_get_width(sb.time) + GAP_TIME_GLYPH;
	lv_obj_t *glyphs[] = {sb.wifi_icon, sb.bt_icon, sb.amb, sb.sleep_icon};
	for (size_t i = 0; i < sizeof glyphs / sizeof *glyphs; i++) {
		if (!shown(glyphs[i])) continue;
		lv_obj_set_x(glyphs[i], x);
		x += lv_obj_get_width(glyphs[i]) + GAP_GLYPH;
	}
	if (shown(sb.sleep_num)) lv_obj_set_x(sb.sleep_num, x - GAP_GLYPH + GAP_SLEEP_NUM);

	x = RIGHT_X;
	if (sb.battery >= 0) {
		x -= SHELL_W;
		lv_obj_set_x(sb.body, x);
		lv_obj_set_x(sb.fill, x + FILL_INSET);
		if (shown(sb.pct)) {
			x -= GAP_PCT_SHELL;
			lv_obj_set_x(sb.pct_icon, x - lv_obj_get_width(sb.pct_icon));
			x -= lv_obj_get_width(sb.pct_icon) + GAP_NUM_PCT;
			lv_obj_set_x(sb.pct, x - lv_obj_get_width(sb.pct));
			x -= lv_obj_get_width(sb.pct);
		}
		x -= GAP_VOL_PCT;
	}
	lv_obj_set_x(sb.vol_icon, x - lv_obj_get_width(sb.vol_icon));
	x -= lv_obj_get_width(sb.vol_icon) + GAP_VOL_NUM;
	lv_obj_set_x(sb.vol_num, x - lv_obj_get_width(sb.vol_num));
}

static void paint_fill(void) {
	bool low = !sb.charging && sb.battery <= LOW_PCT;
	paint(sb.fill, PROP_BG, sb.charging ? ROLE_BAT_OK : low ? ROLE_BAT_LOW : ROLE_TEXT);
}

/* The shell and the percentage stay in the text colour; the fill carries the state: text normally, green while
 * charging, red when low. */
static void apply_battery(void) {
	bool shell = sb.battery >= 0;
	bool pct = shell && statusbar_pref(STATUSBAR_PREF_PCT);
	lv_obj_set_flag(sb.body, LV_OBJ_FLAG_HIDDEN, !shell);
	lv_obj_set_flag(sb.pct, LV_OBJ_FLAG_HIDDEN, !pct);
	lv_obj_set_flag(sb.pct_icon, LV_OBJ_FLAG_HIDDEN, !pct);
	bool fill = shell && sb.battery > 0;
	lv_obj_set_flag(sb.fill, LV_OBJ_FLAG_HIDDEN, !fill);
	if (shell) {
		char t[16];
		snprintf(t, sizeof t, "%d", sb.battery);
		lv_label_set_text(sb.pct, t);
	}
	if (fill) {
		int w = (FILL_MAX_W * sb.battery + 50) / 100;
		if (w < 2) w = 2;
		lv_obj_set_width(sb.fill, w);
		paint_fill();
	}
	lv_obj_update_layout(sb.bar); /* the labels' widths, for the right-aligned group */
	layout();
}

/* Every part in its colour: the set they come from changed. */
static void repaint(void) {
	lv_obj_t *text[] = {sb.time, sb.vol_icon, sb.vol_num, sb.pct, sb.pct_icon, sb.amb, sb.sleep_icon, sb.sleep_num};
	for (size_t i = 0; i < sizeof text / sizeof text[0]; i++) paint(text[i], PROP_TEXT, ROLE_TEXT);
	paint(sb.body, PROP_BORDER, ROLE_TEXT);
	paint(sb.bt_icon, PROP_TEXT, sb.bt == 2 ? ROLE_TEXT : ROLE_TEXT_FAINT);
	paint(sb.wifi_icon, PROP_TEXT, sb.wifi == 2 ? ROLE_TEXT : ROLE_TEXT_FAINT);
	paint_fill();
}

void statusbar_create(lv_obj_t *parent) {
	sb.bar = lv_obj_create(parent);
	lv_obj_remove_style_all(sb.bar);
	lv_obj_set_pos(sb.bar, 0, 0);
	lv_obj_set_size(sb.bar, 480, KIT_STATUS_H);
	style_bg(sb.bar, sb.bg);
	lv_obj_remove_flag(sb.bar, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
	if (sb.hidden) lv_obj_add_flag(sb.bar, LV_OBJ_FLAG_HIDDEN);

	sb.content = lv_obj_create(sb.bar);
	lv_obj_remove_style_all(sb.content);
	lv_obj_set_pos(sb.content, 0, 0);
	lv_obj_set_size(sb.content, 480, KIT_STATUS_H);
	lv_obj_remove_flag(sb.content, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
	if (sb.suppressed) lv_obj_add_flag(sb.content, LV_OBJ_FLAG_HIDDEN);

	sb.time = make_label(sb.content, LEFT_X, type_status, ROLE_TEXT);
	lv_obj_add_flag(sb.time, LV_OBJ_FLAG_HIDDEN); /* until ui_status_time */
	sb.vol_icon = make_icon(sb.content, &icons_b26, ICON_SPEAKER_SIMPLE_HIGH, ROLE_TEXT);
	sb.vol_num = make_label(sb.content, 0, type_status, ROLE_TEXT);
	sb.pct = make_label(sb.content, 0, type_status, ROLE_TEXT);
	sb.pct_icon = make_icon(sb.content, &icons_b22, ICON_PERCENT, ROLE_TEXT);

	int y = (KIT_STATUS_H - SHELL_H) / 2;
	sb.body = lv_obj_create(sb.content);
	lv_obj_remove_style_all(sb.body);
	lv_obj_set_pos(sb.body, 0, y);
	lv_obj_set_size(sb.body, SHELL_W, SHELL_H);
	lv_obj_set_style_border_width(sb.body, BORDER, 0);
	style_apply(sb.body, PROP_BORDER, ROLE_TEXT, 0);
	lv_obj_set_style_border_opa(sb.body, LV_OPA_COVER, 0);
	lv_obj_set_style_radius(sb.body, 4, 0);
	lv_obj_remove_flag(sb.body, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
	sb.fill = make_box(sb.content, 0, y + (SHELL_H - FILL_H) / 2, FILL_MAX_W, FILL_H, ROLE_TEXT);
	lv_obj_set_style_radius(sb.fill, FILL_RADIUS, 0);
	sb.bt_icon = make_icon(sb.content, &icons_b26, ICON_BLUETOOTH, ROLE_TEXT_DIM);
	sb.amb = make_icon(sb.content, &icons_b26, ICON_CLOUD_RAIN, ROLE_TEXT);
	lv_obj_set_flag(sb.amb, LV_OBJ_FLAG_HIDDEN, !sb.amb_on);
	sb.wifi_icon = make_icon(sb.content, &icons_b26, ICON_WIFI_HIGH, ROLE_TEXT_DIM);
	sb.sleep_icon = make_icon(sb.content, &icons_b26, ICON_TIMER, ROLE_TEXT);
	sb.sleep_num = make_label(sb.content, 0, type_status, ROLE_TEXT);
	statusbar_set_sleep(sb.sleep);
	statusbar_set_wifi(sb.wifi);
	statusbar_set_bt(sb.bt);

	statusbar_set_volume(sb.volume_step);
	apply_battery();
}

/* The image is opaque and fills the bar: a redraw inside it starts there (the screen under the bar is not painted). */
static void on_page_img_cover(lv_event_t *e) {
	lv_cover_check_info_t *info = lv_event_get_param(e);
	lv_obj_t *img = lv_event_get_target_obj(e);
	if (info->res != LV_COVER_RES_MASKED && lv_area_is_in(info->area, &img->coords, 0)) info->res = LV_COVER_RES_COVER;
}

/* The backdrop's slice under the text, with no fill under it, while one is set and the bar is on the page (over the
 * panel the bar is clear and the image waits); else the bar's own colour. */
static void apply_page_image(void) {
	if (!sb.bar) return;
	bool on = sb.page_dsc && !sb.over_panel && !sb.split && !sb.clear;
	if (on && !sb.page_img) {
		sb.page_img = lv_image_create(sb.bar);
		lv_obj_remove_flag(sb.page_img, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
		lv_obj_set_pos(sb.page_img, 0, 0);
		lv_obj_move_to_index(sb.page_img, 0); /* under the text */
		lv_obj_add_event_cb(sb.page_img, on_page_img_cover, LV_EVENT_COVER_CHECK, NULL);
	}
	if (on) {
		lv_image_cache_drop(sb.page_dsc); /* the pixels or the rows changed under the same source */
		lv_image_set_src(sb.page_img, sb.page_dsc);
		lv_obj_remove_flag(sb.page_img, LV_OBJ_FLAG_HIDDEN);
		lv_obj_invalidate(sb.page_img);
		lv_obj_set_style_bg_opa(sb.bar, LV_OPA_TRANSP, 0);
	} else {
		if (sb.page_img) lv_obj_add_flag(sb.page_img, LV_OBJ_FLAG_HIDDEN);
		if (!sb.over_panel && !sb.split && !sb.clear) lv_obj_remove_local_style_prop(sb.bar, LV_STYLE_BG_OPA, 0);
	}
}

/* Part i of a split bar: x0 .. x0 + w - 1 of the bar, showing page pg's background (pg->x its page's x). */
static void part_set(int i, int32_t x0, int32_t w, const statusbar_page_t *pg) {
	lv_obj_t *b = sb.part[i].box;
	if (!b) {
		b = sb.part[i].box = lv_obj_create(sb.bar);
		lv_obj_remove_style_all(b);
		lv_obj_remove_flag(b, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
		lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
		lv_obj_set_height(b, KIT_STATUS_H);
		lv_obj_move_to_index(b, 0); /* under the text */
		sb.part[i].img = lv_image_create(b);
		lv_obj_remove_flag(sb.part[i].img, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
		sb.part[i].role = (role_t)-1;
	}
	lv_obj_set_flag(b, LV_OBJ_FLAG_HIDDEN, w <= 0);
	if (w <= 0) return;
	lv_obj_set_pos(b, x0, 0);
	lv_obj_set_width(b, w);
	if (sb.part[i].role != pg->role) {
		sb.part[i].role = pg->role;
		style_bg(b, pg->role);
	}
	lv_obj_t *img = sb.part[i].img;
	lv_obj_set_flag(img, LV_OBJ_FLAG_HIDDEN, !pg->img);
	if (!pg->img) return;
	if (lv_image_get_src(img) != pg->img) {
		lv_image_cache_drop(pg->img);
		lv_image_set_src(img, pg->img);
	}
	lv_obj_set_pos(img, pg->x - x0, 0);
}

void statusbar_split(int32_t seam, const statusbar_page_t *left, const statusbar_page_t *right) {
	if (!sb.bar || sb.over_panel) return;
	if (left->fullscreen && right->fullscreen) return;
	if (!sb.split) {
		sb.split = true;
		lv_obj_remove_flag(sb.bar, LV_OBJ_FLAG_HIDDEN);
		apply_page_image(); /* the slice hides */
		lv_obj_set_style_bg_opa(sb.bar, LV_OPA_TRANSP, 0);
	}
	part_set(0, 0, left->fullscreen ? 0 : seam, left);
	part_set(1, seam, right->fullscreen ? 0 : SCREEN_W_BAR - seam, right);
	sb.seam = seam;
	const statusbar_page_t *pages[2] = {left, right};
	bool differ = false; /* else every part has its colour */
	for (int i = 0; i < 2; i++) {
		sb.side[i][0] = pages[i]->ink;
		sb.side[i][1] = pages[i]->ink_right;
		differ |= sb.side[i][0] != sb.ink[0] || sb.side[i][1] != sb.ink[1];
	}
	if (differ) repaint();
}

void statusbar_unsplit(void) {
	if (!sb.split) return;
	sb.split = false;
	for (int i = 0; i < 2; i++) {
		lv_obj_add_flag(sb.part[i].box, LV_OBJ_FLAG_HIDDEN);
		lv_image_set_src(sb.part[i].img, NULL); /* never a slice of a buffer that goes */
	}
	if (!sb.over_panel && !sb.clear) lv_obj_remove_local_style_prop(sb.bar, LV_STYLE_BG_OPA, 0);
	if (!sb.over_panel) lv_obj_set_flag(sb.bar, LV_OBJ_FLAG_HIDDEN, sb.hidden);
	apply_page_image();
	if (memcmp(sb.side[0], sb.ink, sizeof sb.ink) != 0 || memcmp(sb.side[1], sb.ink, sizeof sb.ink) != 0) repaint();
}

void statusbar_set_clear(bool clear) {
	if (!sb.bar || sb.clear == clear) return;
	sb.clear = clear;
	if (clear && !sb.over_panel) lv_obj_set_style_bg_opa(sb.bar, LV_OPA_TRANSP, 0);
	apply_page_image();
}

role_t statusbar_page_bg(void) {
	return sb.bg;
}

void statusbar_set_page_bg(role_t r) {
	sb.bg = r;
	statusbar_set_ink(INK_PAGE, INK_PAGE); /* as the image: a page over a cover sets its own in its show */
	if (sb.page_dsc) {
		sb.page_dsc = NULL; /* every page change: a backdrop page sets it again in its show */
		apply_page_image();
	}
	if (sb.bar && !sb.over_panel) style_bg(sb.bar, r); /* over the panel: kept for the close */
}

void statusbar_set_page_image(const lv_image_dsc_t *dsc) {
	if (!dsc && !sb.page_dsc) return;
	sb.page_dsc = dsc;
	apply_page_image();
}

const lv_image_dsc_t *statusbar_page_image(void) {
	return sb.page_dsc;
}

/* Over the panel the bar has no background (the panel's tint shows through) and its colours are the dark set's, as
 * the panel is dark in both appearances; back on the page, the page's background and the theme's colours. */
void statusbar_over_panel(bool on, bool dark) {
	if (!sb.bar || (on == sb.over_panel && (!on || dark == sb.panel_dark))) return;
	bool moved = on != sb.over_panel;
	if (on && moved) statusbar_unsplit(); /* a slide's parts would stay over the panel's top until it ends */
	sb.over_panel = on;
	sb.panel_dark = dark;
	if (moved && on) {
		sb.index = lv_obj_get_index(sb.bar);
		lv_obj_move_foreground(sb.bar);
		lv_obj_remove_flag(sb.bar, LV_OBJ_FLAG_HIDDEN);
		lv_obj_set_style_bg_opa(sb.bar, LV_OPA_TRANSP, 0);
	} else if (moved) {
		lv_obj_move_to_index(sb.bar, sb.index);
		lv_obj_remove_local_style_prop(sb.bar, LV_STYLE_BG_OPA, 0);
		style_bg(sb.bar, sb.bg);
		lv_obj_set_flag(sb.bar, LV_OBJ_FLAG_HIDDEN, sb.hidden);
	}
	apply_page_image(); /* hidden over the panel, back on the page */
	repaint();
}

void statusbar_set_ink(style_ink_t left, style_ink_t right) {
	if (left == sb.ink[0] && right == sb.ink[1]) return;
	sb.ink[0] = left;
	sb.ink[1] = right;
	if (sb.bar && !sb.over_panel) repaint(); /* over the panel: kept for the close */
}

style_ink_t statusbar_ink(void) {
	return sb.ink[0];
}

style_ink_t statusbar_ink_right(void) {
	return sb.ink[1];
}

/* The speaker and its number; in the USB DAC's One volume the speaker stays, without a number. */
static void apply_volume(void) {
	bool known = sb.volume_step >= 0, on = statusbar_pref(STATUSBAR_PREF_VOLUME);
	lv_obj_set_flag(sb.vol_icon, LV_OBJ_FLAG_HIDDEN, !on || (!known && !sb.volume_host));
	lv_obj_set_flag(sb.vol_num, LV_OBJ_FLAG_HIDDEN, !on || !known || sb.volume_host);
	if (known) {
		char t[16];
		snprintf(t, sizeof t, "%d", sb.volume_step);
		lv_label_set_text(sb.vol_num, t);
	}
	lv_obj_update_layout(sb.bar);
	layout();
}

void statusbar_prefs_changed(void) {
	if (!sb.bar) return;
	apply_volume();
	apply_battery();
}

void statusbar_set_volume(int step) {
	sb.volume_step = step;
	if (sb.bar) apply_volume();
}

/* Hidden while off, text_faint while on with nothing connected, text while a device is connected. */
void statusbar_set_bt(int state) {
	sb.bt = state < 0 ? 0 : state > 2 ? 2 : state;
	if (!sb.bar) return;
	lv_obj_set_flag(sb.bt_icon, LV_OBJ_FLAG_HIDDEN, sb.bt == 0);
	paint(sb.bt_icon, PROP_TEXT, sb.bt == 2 ? ROLE_TEXT : ROLE_TEXT_FAINT);
	lv_obj_update_layout(sb.bar);
	layout();
}

int statusbar_bt(void) {
	return sb.bt;
}

void statusbar_set_ambient(bool on) {
	sb.amb_on = on;
	if (!sb.bar) return;
	lv_obj_set_flag(sb.amb, LV_OBJ_FLAG_HIDDEN, !on);
	lv_obj_update_layout(sb.bar);
	layout();
}

/* Hidden while off, text_faint while on and not connected, text while connected. */
void statusbar_set_wifi(int state) {
	sb.wifi = state < 0 ? 0 : state > 2 ? 2 : state;
	if (!sb.bar) return;
	lv_obj_set_flag(sb.wifi_icon, LV_OBJ_FLAG_HIDDEN, sb.wifi == 0);
	paint(sb.wifi_icon, PROP_TEXT, sb.wifi == 2 ? ROLE_TEXT : ROLE_TEXT_FAINT);
	lv_obj_update_layout(sb.bar);
	layout();
}

void statusbar_set_sleep(int minutes) {
	sb.sleep = minutes < -2 ? -2 : minutes;
	if (!sb.bar) return;
	lv_obj_set_flag(sb.sleep_icon, LV_OBJ_FLAG_HIDDEN, sb.sleep == -2);
	lv_obj_set_flag(sb.sleep_num, LV_OBJ_FLAG_HIDDEN, sb.sleep < 0);
	if (sb.sleep >= 0) {
		char t[16];
		snprintf(t, sizeof t, "%d", sb.sleep);
		lv_label_set_text(sb.sleep_num, t);
	}
	lv_obj_update_layout(sb.bar);
	layout();
}

int statusbar_sleep(void) {
	return sb.sleep;
}

int statusbar_wifi(void) {
	return sb.wifi;
}

void statusbar_set_volume_host(bool on) {
	if (on == sb.volume_host) return;
	sb.volume_host = on;
	if (sb.bar) apply_volume();
}

bool statusbar_volume_host(void) {
	return sb.volume_host;
}

int statusbar_volume(void) {
	return sb.volume_step;
}

void statusbar_set_battery(int pct, bool charging) {
	sb.battery = pct < 0 ? -1 : pct > 100 ? 100 : pct;
	sb.charging = charging;
	if (sb.bar) apply_battery();
}

void statusbar_set_time(const char *text) {
	if (!sb.bar) return;
	if (!text || !*text) {
		lv_obj_add_flag(sb.time, LV_OBJ_FLAG_HIDDEN);
	} else {
		lv_label_set_text(sb.time, text);
		lv_obj_remove_flag(sb.time, LV_OBJ_FLAG_HIDDEN);
	}
	lv_obj_update_layout(sb.bar); /* the time's width, for the glyphs after it */
	layout();
}

lv_obj_t *statusbar_root(void) {
	return sb.bar;
}

void statusbar_set_suppressed(bool on) {
	sb.suppressed = on;
	if (sb.content) lv_obj_set_flag(sb.content, LV_OBJ_FLAG_HIDDEN, on);
}

void statusbar_set_hidden(bool on) {
	sb.hidden = on;
	if (sb.bar && !sb.split && !sb.over_panel) lv_obj_set_flag(sb.bar, LV_OBJ_FLAG_HIDDEN, on);
}

bool statusbar_is_hidden(void) {
	return sb.hidden && !sb.split && !sb.over_panel;
}
