/* The first-run illustration, at fixed times so changes due to taps and
 * screen power can be distinguished from the idle motion. */
#include <stdlib.h>
#include <string.h>

#include "src/ui/focus.h"
#include "src/ui/nighttint.h"
#include "test.h"

static void test_welcome(void) {
	focus_t m;
	lv_obj_t *page = lv_obj_create(lv_screen_active());
	focus_create(&m, page, ROLE_BG_GROUPED, true);
	CHECK(lv_obj_has_flag(m.image, LV_OBJ_FLAG_HIDDEN));
	focus_draw(&m);
	CHECK(m.dsc.data && !lv_obj_has_flag(m.image, LV_OBJ_FLAG_HIDDEN));
	uint8_t *before = malloc(m.dsc.data_size);
	CHECK(before != NULL);
	if (before && m.dsc.data) {
		memcpy(before, m.dsc.data, m.dsc.data_size);
		for (int i = 0; i < 50; i++) {
			lv_tick_inc(FOCUS_FRAME_MS);
			focus_draw(&m);
		}
		CHECK(memcmp(before, m.dsc.data, m.dsc.data_size) != 0);
		memcpy(before, m.dsc.data, m.dsc.data_size);
		lv_tick_inc(60000); /* screen off */
		focus_resume(&m);
		focus_draw(&m);
		CHECK(memcmp(before, m.dsc.data, m.dsc.data_size) == 0);
		/* Compare with the untouched backdrop at the same instant. The
		 * lettering stays put even on repeated presses, and the light fades. */
		focus_t idle;
		focus_create(&idle, page, ROLE_BG_GROUPED, true);
		focus_draw(&idle);
		idle.elapsed = m.elapsed;
		for (int i = 0; i < FOCUS_TOUCHES + 2; i++) {
			lv_obj_send_event(m.image, LV_EVENT_PRESSED, NULL);
			lv_tick_inc(120);
			lv_obj_send_event(m.image, LV_EVENT_CLICKED, NULL);
			focus_draw(&m);
			focus_draw(&idle);
			CHECK(idle.dsc.data && memcmp(idle.dsc.data, m.dsc.data, m.dsc.data_size) != 0);
		}
		lv_tick_inc(1200);
		focus_draw(&m);
		focus_draw(&idle);
		CHECK(idle.dsc.data && memcmp(idle.dsc.data, m.dsc.data, m.dsc.data_size) == 0);
		focus_free(&idle);
	}
	free(before);
	focus_free(&m);
	CHECK(!m.dsc.data && lv_obj_has_flag(m.image, LV_OBJ_FLAG_HIDDEN));
	focus_draw(&m); /* Back from Appearance */
	CHECK(m.dsc.data && !lv_obj_has_flag(m.image, LV_OBJ_FLAG_HIDDEN));
	focus_free(&m);
	lv_obj_delete(page);
}

static void test_loading(void) {
	focus_t m;
	focus_create(&m, lv_screen_active(), ROLE_BG, false);
	nighttint_set(80);
	focus_draw(&m);
	CHECK(m.dsc.data && !m.ink);
	if (m.dsc.data) {
		const uint16_t *px = (const uint16_t *)m.dsc.data;
		size_t last = m.dsc.data_size / 2 - 1;
		CHECK(px[0] != px[last]);
	}
	nighttint_set(0);
	focus_free(&m);
	lv_obj_delete(m.image);
}

/* Changing just the accent re-colours both backdrops, even for a
 * custom hue. Switching back must reproduce the original frame. */
static void test_accent(void) {
	for (int light = 0; light <= 1; light++) {
		style_init(light ? APPEARANCE_LIGHT : APPEARANCE_DARK, ACCENT_DEFAULT, ACCENT_ON_ALL);
		for (int welcome = 0; welcome <= 1; welcome++) {
			lv_obj_t *page = lv_obj_create(lv_screen_active());
			focus_t m;
			focus_create(&m, page, welcome ? ROLE_BG_GROUPED : ROLE_BG, welcome);
			focus_draw(&m);
			lv_tick_inc(2000);
			focus_draw(&m);
			uint8_t *blue = malloc(m.dsc.data_size);
			CHECK(blue && m.dsc.data);
			if (blue && m.dsc.data) {
				memcpy(blue, m.dsc.data, m.dsc.data_size);
				const accent_t hues[] = {261, 333, 4, 33, 139, 174, 359};
				for (size_t i = 0; i < sizeof hues / sizeof *hues; i++) {
					style_set_accent(hues[i]);
					focus_draw(&m);
					CHECK(memcmp(blue, m.dsc.data, m.dsc.data_size) != 0);
				}
				style_set_accent(ACCENT_DEFAULT);
				focus_draw(&m);
				CHECK(memcmp(blue, m.dsc.data, m.dsc.data_size) == 0);
			}
			free(blue);
			focus_free(&m);
			lv_obj_delete(page);
		}
	}
}

/* Pixels of the name that differ between two frames. */
static int name_diff(const uint16_t *a, const uint16_t *b, int x0, int x1) {
	int n = 0;
	for (int y = FOCUS_BASELINE - FOCUS_NAME_RISE; y < FOCUS_BASELINE; y++) {
		for (int x = x0; x < x1; x++) n += a[y * 480 + x] != b[y * 480 + x];
	}
	return n;
}

/* The same light with and without the name: nothing at first, then k before the last o, then all of it, k's stem solid
 * from its top to the baseline. */
static void test_name(void) {
	focus_t named, bare;
	lv_obj_t *page = lv_obj_create(lv_screen_active());
	focus_create(&named, page, ROLE_BG_GROUPED, true);
	focus_create(&bare, page, ROLE_BG_GROUPED, false);
	focus_draw(&named);
	focus_draw(&bare);
	CHECK(named.ink && !bare.ink && named.dsc.data && bare.dsc.data);
	if (named.ink && named.dsc.data && bare.dsc.data) {
		const uint16_t *a = (const uint16_t *)named.dsc.data, *b = (const uint16_t *)bare.dsc.data;
		CHECK(name_diff(a, b, 0, 480) == 0);
		lv_tick_inc(900);
		focus_draw(&named);
		focus_draw(&bare);
		CHECK(name_diff(a, b, 24, 126) > 1000 && name_diff(a, b, 335, 456) == 0);
		lv_tick_inc(1500);
		focus_draw(&named);
		focus_draw(&bare);
		int whole = name_diff(a, b, 24, 456);
		CHECK(name_diff(a, b, 335, 456) > 4000 && whole == name_diff(a, b, 0, 480));
		uint16_t text = lv_color_to_u16(lv_color_hex(style_rgb(ROLE_TEXT)));
		for (int y = FOCUS_BASELINE - FOCUS_NAME_RISE + 3; y < FOCUS_BASELINE - 1; y++) CHECK(a[y * 480 + 32] == text);
		lv_tick_inc(5000);
		focus_draw(&named);
		focus_draw(&bare);
		CHECK(name_diff(a, b, 0, 480) >= whole - 200); /* it stays (a pixel of the light can be the text's own) */
	}
	focus_free(&named);
	focus_free(&bare);
	CHECK(!named.ink);
	lv_obj_delete(page);
}

/* The light reaches every edge of the screen, in both appearances. */
static void test_cover(void) {
	for (int light = 0; light <= 1; light++) {
		style_init(light ? APPEARANCE_LIGHT : APPEARANCE_DARK, ACCENT_DEFAULT, ACCENT_ON_ALL);
		focus_t m;
		focus_create(&m, lv_screen_active(), ROLE_BG_GROUPED, false);
		focus_draw(&m);
		lv_tick_inc(2000);
		focus_draw(&m);
		CHECK(m.dsc.data && m.dsc.header.w == 480 && m.dsc.header.h == 800);
		if (m.dsc.data) {
			const uint16_t *px = (const uint16_t *)m.dsc.data, bg = lv_color_to_u16(lv_color_hex(style_rgb(ROLE_BG_GROUPED)));
			int same = 0;
			for (int y = 700; y < 800; y++) {
				for (int x = 0; x < 240; x++) same += px[y * 480 + x] == bg;
			}
			CHECK(same == 0);
		}
		focus_free(&m);
		lv_obj_delete(m.image);
	}
}

void run_focus_tests(void) {
	if (!lv_is_initialized()) lv_init();
	if (!lv_display_get_default()) lv_display_create(480, 800);
	style_init(APPEARANCE_DARK, ACCENT_DEFAULT, ACCENT_ON_ALL);
	RUN(test_welcome);
	style_init(APPEARANCE_LIGHT, 333, ACCENT_ON_ALL);
	RUN(test_loading);
	RUN(test_accent);
	RUN(test_name);
	RUN(test_cover);
}
