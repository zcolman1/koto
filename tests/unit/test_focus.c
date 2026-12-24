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
		 * presses' waves fade, and leave the light as it would have been. */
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
	CHECK(m.dsc.data);
	if (m.dsc.data) {
		const uint16_t *px = (const uint16_t *)m.dsc.data;
		size_t last = m.dsc.data_size / 2 - 1;
		CHECK(px[0] != px[last]);
	}
	nighttint_set(0);
	focus_free(&m);
	lv_obj_delete(m.image);
}

/* A light that is not live slows to a stop, then is drawn again only for a new colour, appearance or tint. */
static void test_rest(void) {
	focus_t m;
	lv_obj_t *page = lv_obj_create(lv_screen_active());
	focus_create(&m, page, ROLE_BG, false);
	focus_draw(&m);
	uint8_t *was = malloc(m.dsc.data_size);
	CHECK(was && m.dsc.data);
	if (was && m.dsc.data) {
		for (int t = 0; t < FOCUS_REST_MS; t += 500) {
			memcpy(was, m.dsc.data, m.dsc.data_size);
			lv_tick_inc(500);
			CHECK(!m.at_rest);
			focus_draw(&m);
			CHECK(memcmp(was, m.dsc.data, m.dsc.data_size) != 0);
		}
		CHECK(m.at_rest);
		memcpy(was, m.dsc.data, m.dsc.data_size);
		uint16_t *px = (uint16_t *)m.dsc.data;
		px[0] ^= 0xffff; /* at rest it is not drawn at all: a mark on it stays */
		lv_tick_inc(5000);
		focus_draw(&m);
		CHECK(px[0] == (uint16_t)(((uint16_t *)was)[0] ^ 0xffff));
		nighttint_set(60);
		focus_draw(&m);
		CHECK(m.at_rest && memcmp(was, m.dsc.data, m.dsc.data_size) != 0);
		nighttint_set(0);
		focus_draw(&m);
		CHECK(memcmp(was, m.dsc.data, m.dsc.data_size) == 0); /* where it stood */
	}
	free(was);
	focus_free(&m);
	focus_draw(&m); /* shown again: from the start */
	CHECK(!m.at_rest && m.elapsed == 0);
	focus_free(&m);
	lv_obj_delete(page);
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

/* The light reaches every edge of the screen, in both appearances, and on a dark page the lower half is about as bright
 * as the upper one all the while it drifts. */
static void test_cover(void) {
	for (int light = 0; light <= 1; light++) {
		style_init(light ? APPEARANCE_LIGHT : APPEARANCE_DARK, ACCENT_DEFAULT, ACCENT_ON_ALL);
		focus_t m;
		focus_create(&m, lv_screen_active(), ROLE_BG_GROUPED, true);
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
			for (int i = 0; !light && i < 12; i++) {
				long half[2] = {0, 0};
				for (int k = 0; k < 480 * 800; k++) half[k >= 480 * 400] += (px[k] >> 11) + (px[k] >> 6 & 31) + (px[k] & 31);
				CHECK(half[1] * 4 > half[0] * 3 && half[0] * 4 > half[1] * 3);
				lv_tick_inc(1000);
				focus_draw(&m);
			}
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
	RUN(test_rest);
	RUN(test_accent);
	RUN(test_cover);
}
