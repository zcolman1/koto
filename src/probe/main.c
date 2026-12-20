/* r1probe: a throwaway LVGL app that measures what the R1 can do before the
 * real player is written (spec §10 risks 2-3): framebuffer format, frame rate
 * while scrolling a library-like list, touch report rate, and memory use.
 * The plain timer loop below is fine for a probe; the player uses the poll()
 * loop from spec §3. */

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include "lvgl.h"
#include "src/device/display.h"
#include "src/probe/fbinfo.h"
#include "src/probe/ratemeter.h"

#define LIST_ROWS 300
#define ROW_HEIGHT 80
#define LOOP_MAX_SLEEP_MS 33
#define LOG_PERIOD_MS 5000

static ratemeter_t touch_rate;
static ratemeter_t frame_rate;
static lv_obj_t *touch_label;

static void on_pressing(lv_event_t *e) {
	(void)e;
	ratemeter_add(&touch_rate, lv_tick_get());
}

static void on_refr_ready(lv_event_t *e) {
	(void)e;
	ratemeter_add(&frame_rate, lv_tick_get());
}

static long rss_kb(void) {
	long pages_total, pages_resident;
	FILE *f = fopen("/proc/self/statm", "r");
	if (!f) return -1;
	int n = fscanf(f, "%ld %ld", &pages_total, &pages_resident);
	fclose(f);
	return n == 2 ? pages_resident * (sysconf(_SC_PAGESIZE) / 1024) : -1;
}

static void every_second(lv_timer_t *t) {
	(void)t;
	lv_label_set_text_fmt(touch_label, "touch: %u moves/s", (unsigned)ratemeter_rate(&touch_rate, lv_tick_get()));
}

static void every_log_period(lv_timer_t *t) {
	(void)t;
	uint32_t now = lv_tick_get();
	printf("probe: fps=%u touch=%u/s rss=%ldkB\n", (unsigned)ratemeter_rate(&frame_rate, now),
		   (unsigned)ratemeter_rate(&touch_rate, now), rss_kb());
	fflush(stdout);
}

static void build_ui(void) {
	lv_obj_t *scr = lv_screen_active();
	lv_obj_set_style_bg_color(scr, lv_color_hex(0x121014), 0);
	lv_obj_set_style_text_color(scr, lv_color_hex(0xf3eef0), 0);
	lv_obj_set_flex_flow(scr, LV_FLEX_FLOW_COLUMN);

	char info[128] = "host SDL 480x800";
#if defined(R1_TARGET)
	fbinfo_t fb;
	if (fbinfo_read("/dev/fb0", &fb)) {
		fbinfo_describe(&fb, info, sizeof info);
	} else {
		snprintf(info, sizeof info, "fb0: unreadable");
	}
#endif
	printf("probe: %s\n", info);
	lv_obj_t *info_label = lv_label_create(scr);
	lv_label_set_text(info_label, info);
	lv_obj_set_style_text_font(info_label, &lv_font_montserrat_14, 0);
	lv_obj_set_style_pad_all(info_label, 12, 0);

	touch_label = lv_label_create(scr);
	lv_label_set_text(touch_label, "touch: 0 moves/s");
	lv_obj_set_style_text_font(touch_label, &lv_font_montserrat_14, 0);
	lv_obj_set_style_pad_hor(touch_label, 12, 0);

	lv_obj_t *list = lv_list_create(scr);
	lv_obj_set_width(list, lv_pct(100));
	lv_obj_set_flex_grow(list, 1);
	lv_obj_set_style_bg_color(list, lv_color_hex(0x121014), 0);
	lv_obj_set_style_border_width(list, 0, 0);
	lv_obj_set_style_radius(list, 0, 0);
	lv_obj_set_style_pad_all(list, 0, 0);
	lv_obj_add_event_cb(list, on_pressing, LV_EVENT_PRESSING, NULL);

	static const uint32_t palette[] = {0xe2725b, 0x3a7bd5, 0xd4a017, 0x2bb673, 0x9b59b6, 0x888888};
	for (int i = 0; i < LIST_ROWS; i++) {
		lv_obj_t *row = lv_obj_create(list);
		lv_obj_remove_style_all(row);
		lv_obj_set_size(row, lv_pct(100), ROW_HEIGHT);
		lv_obj_set_style_pad_hor(row, 16, 0);
		lv_obj_set_style_pad_column(row, 16, 0);
		lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
		lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
		lv_obj_add_flag(row, LV_OBJ_FLAG_EVENT_BUBBLE);

		lv_obj_t *cover = lv_obj_create(row);
		lv_obj_remove_style_all(cover);
		lv_obj_set_size(cover, 64, 64);
		lv_obj_set_style_radius(cover, 10, 0);
		lv_obj_set_style_bg_opa(cover, LV_OPA_COVER, 0);
		lv_obj_set_style_bg_color(cover, lv_color_hex(palette[i % 6]), 0);

		lv_obj_t *text = lv_obj_create(row);
		lv_obj_remove_style_all(text);
		lv_obj_set_flex_grow(text, 1);
		lv_obj_set_height(text, LV_SIZE_CONTENT);
		lv_obj_set_flex_flow(text, LV_FLEX_FLOW_COLUMN);
		lv_obj_add_flag(text, LV_OBJ_FLAG_EVENT_BUBBLE);

		lv_obj_t *title = lv_label_create(text);
		lv_label_set_text_fmt(title, "Album title %d", i + 1);
		lv_obj_set_style_text_font(title, &lv_font_montserrat_14, 0);
		lv_obj_t *sub = lv_label_create(text);
		lv_label_set_text_fmt(sub, "Artist %d \xc2\xb7 2024 \xc2\xb7 12 tracks", i % 37 + 1);
		lv_obj_set_style_text_font(sub, &lv_font_montserrat_14, 0);
		lv_obj_set_style_text_opa(sub, LV_OPA_60, 0);
	}
}

int main(void) {
	lv_init();
	lv_display_t *disp = display_create();
	lv_display_add_event_cb(disp, on_refr_ready, LV_EVENT_REFR_READY, NULL);
	build_ui();
	lv_timer_create(every_second, 1000, NULL);
	lv_timer_create(every_log_period, LOG_PERIOD_MS, NULL);

	for (;;) {
		uint32_t next = lv_timer_handler();
		if (next > LOOP_MAX_SLEEP_MS) next = LOOP_MAX_SLEEP_MS;
		usleep(next * 1000);
	}
	return 0;
}
