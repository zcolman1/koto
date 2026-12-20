/* style.c's shared colour styles over the palette, headless: LVGL and a 480 x 800 display as
 * test_nav.c makes them. */
#include <string.h>

#include "lvgl.h"
#include "lvgl_private.h" /* an object's list of styles */
#include "src/ui/palette.h"
#include "src/ui/style.h"
#include "src/ui/theme.h"
#include "test.h"

static uint8_t draw_buf[480 * 40 * 2];

static void flush_cb(lv_display_t *d, const lv_area_t *a, uint8_t *px) {
	(void)a;
	(void)px;
	lv_display_flush_ready(d);
}

static void setup(void) {
	if (!lv_is_initialized()) lv_init();
	if (!lv_display_get_default()) {
		lv_display_t *d = lv_display_create(480, 800);
		lv_display_set_flush_cb(d, flush_cb);
		lv_display_set_buffers(d, draw_buf, NULL, sizeof draw_buf, LV_DISPLAY_RENDER_MODE_PARTIAL);
	}
}

/* A bare object (no theme styles) on the active screen. */
static lv_obj_t *bare(void) {
	lv_obj_t *o = lv_obj_create(lv_screen_active());
	lv_obj_remove_style_all(o);
	return o;
}

static uint32_t rgb(lv_color_t c) {
	return lv_color_to_u32(c) & 0xFFFFFF;
}

static uint32_t bg_of(lv_obj_t *o) {
	return rgb(lv_obj_get_style_bg_color(o, LV_PART_MAIN));
}

static uint32_t text_of(lv_obj_t *o) {
	return rgb(lv_obj_get_style_text_color(o, LV_PART_MAIN));
}

/* LV_EVENT_STYLE_CHANGED on an object: one per style refresh. */
static void count_changed(lv_event_t *e) {
	(*(int *)lv_event_get_user_data(e))++;
}

/* The shared styles on o at selector 0 that set the text colour. */
static int text_styles(lv_obj_t *o) {
	int n = 0;
	for (uint32_t i = 0; i < o->style_cnt; i++) {
		lv_style_value_t v;
		if (o->styles[i].is_local || o->styles[i].is_trans || o->styles[i].selector != 0) continue;
		if (lv_style_get_prop(o->styles[i].style, LV_STYLE_TEXT_COLOR, &v) == LV_STYLE_RES_FOUND) n++;
	}
	return n;
}

static void test_style_reapply(void) {
	setup();
	style_init(APPEARANCE_DARK, ACCENT_DEFAULT, ACCENT_ON_ALL);
	lv_obj_t *o = bare();
	style_apply(o, PROP_TEXT, ROLE_TEXT, 0);
	style_apply(o, PROP_TEXT, ROLE_ACCENT, 0);
	CHECK(text_of(o) == palette_get(APPEARANCE_DARK, ACCENT_DEFAULT)->accent);
	CHECK(text_styles(o) == 1);
	style_apply(o, PROP_TEXT, ROLE_ACCENT, 0); /* the same again: still one */
	CHECK(text_styles(o) == 1);
	style_apply(o, PROP_TEXT, ROLE_TEXT_DIM, LV_STATE_PRESSED); /* another selector: kept apart */
	CHECK(text_styles(o) == 1 && text_of(o) == palette_get(APPEARANCE_DARK, ACCENT_DEFAULT)->accent);
	style_set_appearance(APPEARANCE_LIGHT);
	CHECK(text_of(o) == palette_get(APPEARANCE_LIGHT, ACCENT_DEFAULT)->accent);
	style_set_appearance(APPEARANCE_DARK);

	/* The cost, as list rows rebind on scroll: the role already there refreshes nothing; another
	 * role swaps in place with one refresh. */
	int changed = 0;
	lv_obj_add_event_cb(o, count_changed, LV_EVENT_STYLE_CHANGED, &changed);
	style_apply(o, PROP_TEXT, ROLE_ACCENT, 0);
	CHECK(changed == 0);
	style_apply(o, PROP_TEXT, ROLE_TEXT_FAINT, 0);
	CHECK(changed == 1);
	CHECK(text_styles(o) == 1 && text_of(o) == 0x5A595A);
	changed = 0;
	style_bg(o, ROLE_CARD); /* none of that prop yet: added, one refresh */
	CHECK(changed == 1 && bg_of(o) == 0x212021);
	lv_obj_delete(o);
}

/* The sheets, Info and the toast live on the top layer: a switch reaches them too. */
static void test_style_layers(void) {
	setup();
	style_set_appearance(APPEARANCE_DARK);
	lv_obj_t *top = lv_obj_create(lv_layer_top()), *sys = lv_obj_create(lv_layer_sys());
	int top_changed = 0, sys_changed = 0;
	lv_obj_remove_style_all(top);
	lv_obj_remove_style_all(sys);
	style_bg(top, ROLE_SURFACE);
	style_bg(sys, ROLE_SURFACE);
	lv_obj_set_size(top, 40, 40);
	lv_obj_set_size(sys, 40, 40);
	lv_refr_now(NULL); /* first paint done: what follows is the switch's */
	lv_obj_add_event_cb(top, count_changed, LV_EVENT_DRAW_MAIN, &top_changed);
	lv_obj_add_event_cb(sys, count_changed, LV_EVENT_DRAW_MAIN, &sys_changed);
	style_set_appearance(APPEARANCE_LIGHT);
	CHECK(bg_of(top) == 0xEFEFEF && bg_of(sys) == 0xEFEFEF);
	lv_refr_now(NULL);
	CHECK(top_changed >= 1 && sys_changed >= 1); /* redrawn, not only re-read */
	style_set_appearance(APPEARANCE_DARK);
	lv_obj_delete(top);
	lv_obj_delete(sys);
}

/* Nothing scrolls a label or an image: under the hook they are made without the flag (a plain object
 * keeps it; a label made without the hook keeps it too). The hook is taken off again at the end, so the
 * tests after this one make their objects under the display's own theme. */
static void test_no_scroll_labels(void) {
	setup();
	lv_display_t *d = lv_display_get_default();
	lv_theme_t *before = lv_display_get_theme(d);
	lv_obj_t *scr = lv_obj_create(NULL);
	lv_obj_t *unhooked = lv_label_create(scr);
	CHECK(lv_obj_has_flag(unhooked, LV_OBJ_FLAG_SCROLLABLE)); /* LVGL's default */

	theme_no_scroll_install();
	theme_no_scroll_install();
	CHECK(lv_display_get_theme(d) != before);
	lv_obj_t *plain = lv_obj_create(scr), *label = lv_label_create(scr), *image = lv_image_create(scr);
	CHECK(lv_obj_has_flag(plain, LV_OBJ_FLAG_SCROLLABLE));
	CHECK(!lv_obj_has_flag(label, LV_OBJ_FLAG_SCROLLABLE));
	CHECK(!lv_obj_has_flag(image, LV_OBJ_FLAG_SCROLLABLE));
	CHECK(lv_obj_has_flag(unhooked, LV_OBJ_FLAG_SCROLLABLE)); /* made before: untouched */

	/* Teardown: the display's own theme again (scr is a fifth screen, so the bottom layer is not re-themed). */
	lv_display_set_theme(d, before);
	lv_obj_t *after = lv_label_create(scr);
	CHECK(lv_obj_has_flag(after, LV_OBJ_FLAG_SCROLLABLE));
	lv_obj_delete(scr);
}

/* Installed on a display with nothing on it yet (as at start-up), the hook leaves the bottom layer as
 * lv_display_create made it: no styles, so it draws nothing (LVGL re-themes it on a theme change then). */
static void test_no_scroll_bottom_bare(void) {
	setup();
	static uint8_t buf2[480 * 8 * 2];
	lv_display_t *def = lv_display_get_default();
	lv_display_t *d = lv_display_create(480, 800);
	lv_display_set_flush_cb(d, flush_cb);
	lv_display_set_buffers(d, buf2, NULL, sizeof buf2, LV_DISPLAY_RENDER_MODE_PARTIAL);
	lv_display_set_default(d);
	lv_obj_t *bottom = lv_display_get_layer_bottom(d);
	CHECK(bottom->style_cnt == 0);
	theme_no_scroll_install();
	CHECK(bottom->style_cnt == 0);
	CHECK(lv_obj_get_style_bg_opa(bottom, LV_PART_MAIN) == LV_OPA_TRANSP);
	lv_display_set_default(def);
	lv_display_delete(d);
}

static char order[16];
static size_t order_n;
static appearance_t seen; /* the appearance listener_a saw */

static void listener_a(void) {
	seen = style_appearance();
	if (order_n < sizeof order - 1) order[order_n++] = 'a';
}

static void listener_b(void) {
	if (order_n < sizeof order - 1) order[order_n++] = 'b';
}

static void listener_nop(void) {
}

/* An accent chosen after the objects took their styles: the dark set refills too (Now Playing is
 * always dark), the listeners run once, and the dark set stays dark in the other roles. */
static int accent_calls;
static void accent_listener(void) {
	accent_calls++;
}

static void test_style_accent_dark_set(void) {
	setup();
	style_init(APPEARANCE_DARK, ACCENT_DEFAULT, ACCENT_ON_ALL);
	lv_obj_t *d = bare(), *t = bare();
	style_bg_dark(d, ROLE_ACCENT);
	style_bg(t, ROLE_ACCENT);
	CHECK(style_listen(accent_listener));
	accent_calls = 0;
	const uint32_t amber_dark = palette_get(APPEARANCE_DARK, 33)->accent, amber_light = palette_get(APPEARANCE_LIGHT, 33)->accent;
	const uint32_t blue_dark = palette_get(APPEARANCE_DARK, ACCENT_DEFAULT)->accent;
	CHECK(amber_dark != blue_dark && amber_light != amber_dark);
	style_set_accent(33);
	CHECK(style_accent() == 33);
	CHECK(bg_of(d) == amber_dark && bg_of(t) == amber_dark);
	CHECK(style_rgb_dark(ROLE_ACCENT) == amber_dark && style_rgb(ROLE_ON_ACCENT) == 0x000000);
	CHECK(accent_calls == 1);
	style_set_appearance(APPEARANCE_LIGHT); /* keeps the accent */
	CHECK(bg_of(t) == amber_light && bg_of(d) == amber_dark);
	style_set_appearance(APPEARANCE_DARK);
	style_set_accent(ACCENT_DEFAULT);
	CHECK(bg_of(d) == blue_dark && bg_of(t) == blue_dark);
	lv_obj_delete(d);
	lv_obj_delete(t);
}

/* A group without the accent: its roles go neutral in both sets, the others keep the accent. */
static void test_style_accent_on(void) {
	setup();
	style_init(APPEARANCE_DARK, ACCENT_DEFAULT, ACCENT_ON_ALL);
	const palette_t *d = palette_get(APPEARANCE_DARK, ACCENT_DEFAULT);
	lv_obj_t *o = bare();
	style_bg(o, ROLE_CTL_FILL);
	style_set_accent_on(ACCENT_ON_ALL & ~ACCENT_ON_CONTROLS);
	CHECK(style_accent_on() == (ACCENT_ON_ICONS | ACCENT_ON_ICON_BOXES | ACCENT_ON_HEADER | ACCENT_ON_CPANEL));
	CHECK(bg_of(o) == d->plain_fill);
	CHECK(style_rgb_dark(ROLE_ON_CTL) == d->on_plain && style_rgb(ROLE_CTL) == d->text);
	CHECK(style_rgb(ROLE_ICON) == d->accent && style_rgb(ROLE_HEADER) == d->accent);
	style_set_accent_on(ACCENT_ON_ICONS); /* the icon and its box each have their own switch */
	CHECK(style_rgb(ROLE_ICON) == d->accent && style_rgb(ROLE_ICON_CHIP) == d->surface);
	style_set_accent_on(ACCENT_ON_ICON_BOXES);
	CHECK(style_rgb(ROLE_ICON) == d->text && style_rgb(ROLE_ICON_CHIP) == d->accent_chip);
	style_set_accent_on(0);
	CHECK(style_rgb(ROLE_ICON) == d->text && style_rgb(ROLE_ICON_CHIP) == d->surface);
	CHECK(style_rgb(ROLE_HEADER) == d->text);
	CHECK(style_rgb(ROLE_ACCENT) == d->accent); /* the highlights keep it */
	style_set_appearance(APPEARANCE_LIGHT);
	CHECK(bg_of(o) == palette_get(APPEARANCE_LIGHT, ACCENT_DEFAULT)->plain_fill);
	style_set_appearance(APPEARANCE_DARK);
	style_set_accent_on(ACCENT_ON_ALL);
	CHECK(bg_of(o) == d->accent_fill);
	lv_obj_delete(o);
}

/* An ink is that palette's colour in either appearance, and going from one to another leaves one style behind. */
static void test_style_ink(void) {
	setup();
	lv_obj_t *o = bare();
	uint32_t light = palette_get(APPEARANCE_DARK, ACCENT_DEFAULT)->text, dark = palette_get(APPEARANCE_LIGHT, ACCENT_DEFAULT)->text;
	for (int a = 0; a < 2; a++) {
		style_set_appearance(a ? APPEARANCE_LIGHT : APPEARANCE_DARK);
		style_apply_ink(o, PROP_TEXT, ROLE_TEXT, 0, INK_LIGHT);
		CHECK(text_of(o) == light && text_styles(o) == 1);
		style_apply_ink(o, PROP_TEXT, ROLE_TEXT, 0, INK_DARK);
		CHECK(text_of(o) == dark && text_styles(o) == 1);
		style_apply_ink(o, PROP_TEXT, ROLE_TEXT, 0, INK_PAGE);
		CHECK(text_of(o) == (a ? dark : light) && text_styles(o) == 1);
	}
	style_set_appearance(APPEARANCE_DARK);
	lv_obj_delete(o);
}

/* Runs last: it fills every slot. */
static void test_style_listeners(void) {
	setup();
	CHECK(style_listen(listener_a));
	CHECK(style_listen(listener_b));
	memset(order, 0, sizeof order);
	order_n = 0;
	style_set_appearance(APPEARANCE_LIGHT);
	CHECK(strcmp(order, "ab") == 0);
	CHECK(seen == APPEARANCE_LIGHT); /* the listeners run after the switch */
	style_set_appearance(APPEARANCE_DARK);
	CHECK(strcmp(order, "abab") == 0);
	CHECK(seen == APPEARANCE_DARK);
	for (int i = 3; i < 32; i++) CHECK(style_listen(listener_nop)); /* a, b and the accent test's */
	CHECK(!style_listen(listener_nop)); /* the 33rd */
	style_set_appearance(APPEARANCE_DARK);
	CHECK(strcmp(order, "ababab") == 0);
}

void run_style_tests(void) {
	RUN(test_style_reapply);
	RUN(test_style_layers);
	RUN(test_no_scroll_labels);
	RUN(test_no_scroll_bottom_bare);
	RUN(test_style_accent_dark_set);
	RUN(test_style_accent_on);
	RUN(test_style_ink);
	RUN(test_style_listeners);
}
