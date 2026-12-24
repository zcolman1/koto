/* display_sleep / display_wake on the host side: while asleep nothing is
 * rendered even when the UI changes, and wake renders again. display.c is
 * included to get the host branch; the SDL entry points it names are stubbed. */
#define R1_HOST 1
#include <stdlib.h>
#include <unistd.h>

#include "lvgl.h"

lv_display_t *lv_sdl_window_create(int32_t w, int32_t h) {
	(void)w;
	(void)h;
	return NULL;
}
lv_indev_t *lv_sdl_mouse_create(void) {
	return NULL;
}

#include "src/device/display.c"
#include "tests/unit/test.h"

static uint8_t dbuf[480 * 40 * 2];
static int ready_count;

static int flushes, writes_at_flush; /* the backlight writes seen when a flush ran */

static void flush_cb(lv_display_t *d, const lv_area_t *a, uint8_t *px) {
	(void)a;
	(void)px;
	flushes++;
	if (writes_at_flush < 0) writes_at_flush = host_backlight_writes; /* the first flush after the reset */
	lv_display_flush_ready(d);
}

static void on_ready(lv_event_t *e) {
	(void)e;
	ready_count++;
}

static void run_periods(int n) {
	for (int i = 0; i < n; i++) {
		lv_tick_inc(20);
		lv_timer_handler();
	}
}

static void test_sleep_holds_until_wake(void) {
	if (!lv_is_initialized()) lv_init();
	lv_display_t *prev = lv_display_get_default();
	lv_display_t *d = lv_display_create(480, 800);
	lv_display_set_default(d);
	lv_display_set_flush_cb(d, flush_cb);
	lv_display_set_buffers(d, dbuf, NULL, sizeof dbuf, LV_DISPLAY_RENDER_MODE_PARTIAL);
	lv_display_add_event_cb(d, on_ready, LV_EVENT_REFR_READY, NULL);
	lv_obj_t *label = lv_label_create(lv_screen_active());
	lv_label_set_text(label, "a");
	run_periods(5);

	display_sleep();
	CHECK(display_is_asleep());
	run_periods(5);
	lv_timer_t *refr = lv_display_get_refr_timer(d);
	CHECK(lv_timer_get_paused(refr));
#if LV_USE_PERF_MONITOR
	/* The hidden performance monitor's 300 ms update would wake the loop. */
	lv_timer_t *perf = d->perf_sysmon_backend.timer;
	CHECK(perf && lv_timer_get_paused(perf));
#endif
	ready_count = 0;
	lv_label_set_text(label, "changed while dark");
	run_periods(10);
	CHECK(ready_count == 0);
	CHECK(lv_timer_get_paused(refr));

	display_wake();
	CHECK(!display_is_asleep());
#if LV_USE_PERF_MONITOR
	CHECK(!lv_timer_get_paused(perf));
#endif
	run_periods(5);
	CHECK(ready_count > 0);

	lv_obj_delete(label);
	lv_display_delete(d);
	if (prev) lv_display_set_default(prev);
}

/* The backlight is written after the first frame after a wake has been
 * flushed, never before: lit earlier, the panel shows white. */
static void test_wake_lights_after_first_frame(void) {
	if (!lv_is_initialized()) lv_init();
	lv_display_t *prev = lv_display_get_default();
	lv_display_t *d = lv_display_create(480, 800);
	lv_display_set_default(d);
	lv_display_set_flush_cb(d, flush_cb);
	lv_display_set_buffers(d, dbuf, NULL, sizeof dbuf, LV_DISPLAY_RENDER_MODE_PARTIAL);
	lv_obj_t *label = lv_label_create(lv_screen_active());
	lv_label_set_text(label, "a");
	run_periods(5);

	wake_bl_ms = 0; /* the order test: at once after the frame */
	display_sleep();
	run_periods(5);
	int base = host_backlight_writes;
	flushes = 0;
	writes_at_flush = -1;
	backlight_level = 42;
	display_wake();
	CHECK(host_backlight_writes == base); /* not at the unblank */
	run_periods(5);
	CHECK(flushes > 0);
	CHECK(writes_at_flush == base); /* nor during the first frame's flush */
	CHECK(host_backlight_writes == base + 1); /* once, after it */
	CHECK(host_backlight_last == 42);
	lv_obj_invalidate(lv_screen_active());
	run_periods(5);
	CHECK(host_backlight_writes == base + 1); /* later frames do not write it */

	/* Asleep again before the frame came: nothing is written for that wake. */
	display_sleep();
	display_wake();
	display_sleep();
	display_wake();
	run_periods(5);
	CHECK(host_backlight_writes == base + 2);

	/* No forced mode-set on a wake (stock does none); R1_WAKE_FORCE=1 brings it back. */
	unsetenv("R1_WAKE_FORCE");
	display_sleep();
	display_wake();
	CHECK(!wake_force_requested);
	run_periods(5);
	setenv("R1_WAKE_FORCE", "1", 1);
	display_sleep();
	display_wake();
	CHECK(wake_force_requested);
	run_periods(5);
	setenv("R1_WAKE_FORCE", "0", 1);
	display_sleep();
	display_wake();
	CHECK(!wake_force_requested);
	run_periods(5);
	unsetenv("R1_WAKE_FORCE");

	lv_obj_delete(label);
	lv_display_delete(d);
	if (prev) lv_display_set_default(prev);
}

/* The backlight waits wake_bl_ms after the first frame (a one-shot timer), and a
 * screen off before it fires cancels it. */
static void test_wake_backlight_waits_for_the_timer(void) {
	if (!lv_is_initialized()) lv_init();
	lv_display_t *prev = lv_display_get_default();
	lv_display_t *d = lv_display_create(480, 800);
	lv_display_set_default(d);
	lv_display_set_flush_cb(d, flush_cb);
	lv_display_set_buffers(d, dbuf, NULL, sizeof dbuf, LV_DISPLAY_RENDER_MODE_PARTIAL);
	lv_obj_t *label = lv_label_create(lv_screen_active());
	lv_label_set_text(label, "a");
	run_periods(5);

	wake_bl_ms = 100;
	display_sleep();
	run_periods(2);
	int base = host_backlight_writes;
	flushes = 0;
	display_wake();
	run_periods(1);
	CHECK(flushes > 0); /* the first frame is out ... */
	CHECK(host_backlight_writes == base); /* ... the backlight is not */
	run_periods(2);
	CHECK(host_backlight_writes == base);
	run_periods(5);
	CHECK(host_backlight_writes == base + 1);

	/* A screen off before the timer fires: the backlight stays 0. */
	display_sleep();
	display_wake();
	run_periods(2);
	display_sleep();
	run_periods(10);
	CHECK(host_backlight_writes == base + 1);

	/* The run ends before it fires: lit at once, and only then (no timer runs any more). */
	display_wake();
	run_periods(2);
	CHECK(host_backlight_writes == base + 1);
	CHECK(!display_run_alone(NULL)); /* the host cannot */
	CHECK(host_backlight_writes == base + 2);
	run_periods(10);
	CHECK(host_backlight_writes == base + 2);

	wake_bl_ms = 0;
	lv_obj_delete(label);
	lv_display_delete(d);
	if (prev) lv_display_set_default(prev);
}

/* Pans that waited for the refresh teach where it is; then one that returned at once is told apart: it began before the
 * refresh and came back at it (shown), or on its start (the old page still on the panel). */
static void test_vsync_pan(void) {
	const double P = 16.304;
	display_vsync_t v = {0};
	double e = 1000;
	CHECK(display_vsync_pan(&v, e - 1.5, e)); /* nothing known: the safe answer */
	for (int i = 0; i < 4; i++, e += P) CHECK(!display_vsync_pan(&v, e - 10, e + 0.1));
	CHECK(!display_vsync_pan(&v, e - 1.5, e + 0.1)); /* a long render, just in time */
	e += P;
	CHECK(display_vsync_pan(&v, e + 0.1, e + 0.4));  /* too late for this refresh */
	CHECK(display_vsync_pan(&v, e - 0.2, e + 0.1));  /* too near to say */
	CHECK(display_vsync_pan(&v, e - 1.8, e - 1.4));  /* did not wait for it */
	CHECK(!display_vsync_pan(&v, e - 3, e + 0.1));   /* waited */
	/* Returns seen late (a busy core) hardly move the estimate; an earlier one does at once. */
	for (int i = 0; i < 3; i++) {
		e += P;
		CHECK(!display_vsync_pan(&v, e - 8, e + 1.2));
	}
	e += P;
	CHECK(display_vsync_pan(&v, e + 0.05, e + 0.3));
	CHECK(!display_vsync_pan(&v, e - 8, e));
	e += P;
	CHECK(!display_vsync_pan(&v, e - 1.5, e + 0.1));
	/* A panel at 61.2 Hz is followed. */
	for (int i = 0; i < 200; i++) e += 16.34, display_vsync_pan(&v, e - 10, e + 0.1);
	e += 16.34;
	CHECK(!display_vsync_pan(&v, e - 1.5, e + 0.1) && display_vsync_pan(&v, e + 0.1, e + 0.3));
	/* Not known any more: a while with no pan, or a refresh that has moved (a screen off and on). */
	CHECK(display_vsync_pan(&v, e + 40 * P - 1.5, e + 40 * P));
	e += 6;
	CHECK(!display_vsync_pan(&v, e + P - 10, e + P));
	e += 2 * P;
	CHECK(display_vsync_pan(&v, e - 1.5, e));
}

/* The host has no evdev node: nothing to poll, and the loop's wait is LVGL's. */
static void test_host_touch_is_lvgl_timers(void) {
	CHECK(display_touch_fd() == -1);
	display_touch_readable();
	CHECK(display_touch_settle(7) == 7 && display_touch_settle(LV_NO_TIMER_READY) == LV_NO_TIMER_READY);
}

static void test_brightness_parse(void) {
	CHECK(display_brightness_parse("40", 50) == 40);
	CHECK(display_brightness_parse("1", 50) == 1);
	CHECK(display_brightness_parse("100", 50) == 100);
	const char *bad[] = {NULL, "", "abc", "0", "101", "-5", " 40", "40x"};
	for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) CHECK(display_brightness_parse(bad[i], 50) == 50);
}

/* The level display_wake lights; written at once only while the panel is lit. */
static void test_brightness_set(void) {
	if (!lv_is_initialized()) lv_init();
	lv_display_t *prev = lv_display_get_default();
	lv_display_t *d = lv_display_create(480, 800);
	lv_display_set_default(d);
	lv_display_set_flush_cb(d, flush_cb);
	lv_display_set_buffers(d, dbuf, NULL, sizeof dbuf, LV_DISPLAY_RENDER_MODE_PARTIAL);
	lv_obj_t *label = lv_label_create(lv_screen_active());
	lv_label_set_text(label, "a");
	run_periods(5);
	wake_bl_ms = 0;
	asleep = false; /* the test before left its display, and its dark object, deleted while asleep */
	dark = NULL;

	/* Awake. */
	backlight_level = 50;
	int base = host_backlight_writes;
	display_set_brightness(30);
	CHECK(host_backlight_writes == base + 1);
	CHECK(host_backlight_last == 30);
	CHECK(display_brightness() == 30);
	display_set_brightness(30);
	CHECK(host_backlight_writes == base + 1); /* unchanged: nothing */
	display_set_brightness(0);
	CHECK(host_backlight_writes == base + 2);
	CHECK(host_backlight_last == DISPLAY_BRIGHTNESS_MIN);
	display_set_brightness(200);
	CHECK(host_backlight_writes == base + 3);
	CHECK(host_backlight_last == DISPLAY_BRIGHTNESS_MAX);
	CHECK(display_brightness() == DISPLAY_BRIGHTNESS_MAX);

	/* Asleep: the wake lights it. */
	display_sleep();
	run_periods(2);
	base = host_backlight_writes;
	display_set_brightness(70);
	CHECK(host_backlight_writes == base);
	CHECK(display_brightness() == 70);
	display_wake();
	CHECK(host_backlight_writes == base);
	run_periods(5);
	CHECK(host_backlight_writes == base + 1);
	CHECK(host_backlight_last == 70);

	/* A wake whose frame has not run: the pending write takes it. */
	display_sleep();
	run_periods(2);
	display_wake();
	base = host_backlight_writes;
	display_set_brightness(60);
	CHECK(host_backlight_writes == base);
	run_periods(5);
	CHECK(host_backlight_writes == base + 1);
	CHECK(host_backlight_last == 60);

	/* Whatever the panel read at start is shown within the range. */
	backlight_level = 101;
	CHECK(display_brightness() == DISPLAY_BRIGHTNESS_MAX);
	backlight_level = 0;
	CHECK(display_brightness() == DISPLAY_BRIGHTNESS_MIN);
	backlight_level = 50;

	lv_obj_delete(label);
	lv_display_delete(d);
	if (prev) lv_display_set_default(prev);
}

static char kfile[64];

static void kput(const char *text) {
	FILE *f = fopen(kfile, "w");
	CHECK(f != NULL);
	if (!f) return;
	fputs(text, f);
	fclose(f);
}

/* The file's text since the last call (it is emptied). */
static const char *ktake(void) {
	static char got[32];
	FILE *f = fopen(kfile, "r");
	size_t n = f ? fread(got, 1, sizeof got - 1, f) : 0;
	got[n] = '\0';
	if (f) fclose(f);
	kput("");
	return got;
}

static void ktemp(void) {
	strcpy(kfile, "/tmp/r1display_XXXXXX");
	int fd = mkstemp(kfile);
	CHECK(fd >= 0);
	if (fd >= 0) close(fd);
}

/* Only "srd_start" turns the early-pan wait off; R1_PAN_EARLY=1 keeps it. */
static void test_pan_sync(void) {
	ktemp();
	unsetenv("R1_PAN_EARLY");
	setenv("R1_PAN_SYNC_PATH", kfile, 1);
	kput("srd_start\n");
	CHECK(!pan_early_wait_wanted());
	setenv("R1_PAN_EARLY", "1", 1);
	CHECK(pan_early_wait_wanted());
	setenv("R1_PAN_EARLY", "0", 1);
	CHECK(!pan_early_wait_wanted());
	unsetenv("R1_PAN_EARLY");
	const char *other[] = {"", "\n", "none\n", "srd\n", " srd_start\n"};
	for (size_t i = 0; i < sizeof other / sizeof other[0]; i++) {
		kput(other[i]);
		CHECK(pan_early_wait_wanted());
	}
	unlink(kfile); /* the stock kernel */
	CHECK(pan_early_wait_wanted());
	unsetenv("R1_PAN_SYNC_PATH");
}

/* "1" shortens the wake's wait for the backlight; R1_WAKE_BL_MS wins over it. */
static void test_wake_ready(void) {
	ktemp();
	unsetenv("R1_WAKE_BL_MS");
	setenv("R1_WAKE_READY_PATH", kfile, 1);
	kput("1\n");
	CHECK(wake_bl_ms_wanted() == 16);
	setenv("R1_WAKE_BL_MS", "60", 1);
	CHECK(wake_bl_ms_wanted() == 60);
	setenv("R1_WAKE_BL_MS", "0", 1);
	CHECK(wake_bl_ms_wanted() == 0);
	setenv("R1_WAKE_BL_MS", "-5", 1);
	CHECK(wake_bl_ms_wanted() == 0);
	unsetenv("R1_WAKE_BL_MS");
	const char *other[] = {"", "0\n", "10\n", "yes\n"};
	for (size_t i = 0; i < sizeof other / sizeof other[0]; i++) {
		kput(other[i]);
		CHECK(wake_bl_ms_wanted() == 60);
	}
	unlink(kfile);
	CHECK(wake_bl_ms_wanted() == 60);
	setenv("R1_WAKE_BL_MS", "45", 1);
	CHECK(wake_bl_ms_wanted() == 45);
	unsetenv("R1_WAKE_BL_MS");
	unsetenv("R1_WAKE_READY_PATH");
}

static void test_panel_rgb(void) {
	uint8_t tables[PANELCAL_TABLES][PANELCAL_PARAMS];
	const int defaults[] = PANEL_RGB_DEFAULT;
	panelcal_build_rgb(defaults, tables);
	CHECK(memcmp(tables, panelcal_calibrated, sizeof tables) == 0);
	panelcal_build_rgb((int[]){0, 0, 0}, tables);
	CHECK(memcmp(tables, panelcal_stock, sizeof tables) == 0);
	for (int channel = 0; channel < 3; channel++) {
		int rgb[3] = {0};
		rgb[channel] = -100;
		panelcal_build_rgb(rgb, tables);
		for (int i = 0; i < PANELCAL_TABLES; i++) {
			CHECK((memcmp(tables[i], panelcal_stock[i], PANELCAL_PARAMS) != 0) == (i / 2 == 2 - channel));
			CHECK(tables[i][0] <= 0x7f);
		}
	}
}

/* Sliders only affect the preview; a commit, the switch and a wake write the tables. */
static void test_panel_cal_in_the_driver(void) {
	bool was_asleep = asleep;
	int was_bl_ms = wake_bl_ms;
	wake_bl_ms = 0;
	backlight_pending = false;
	ktemp();
	setenv("R1_LCD_GAMMA_PATH", kfile, 1);
	panel_cal_on = panel_cal_set = panel_cal_pending = asleep = false;

	display_set_panel_cal(false); /* at start: the driver may hold an earlier run's */
	CHECK(strcmp(ktake(), "0\n") == 0);
	CHECK(panelcal_reapplied_by_kernel());
	display_set_panel_cal(false);
	CHECK(strcmp(ktake(), "") == 0);
	int lights = host_backlight_writes;
	display_set_panel_cal(true); /* the switch: at once, in the dark */
	CHECK(strcmp(ktake(), "1\n") == 0);
	CHECK(!display_previewing());
	CHECK(host_backlight_writes == lights + 1 && host_backlight_last == 0 && backlight_pending);
	frame_on_panel();
	CHECK(host_backlight_writes == lights + 2 && host_backlight_last == backlight_level);
	CHECK(!backlight_pending);

	int custom[] = {15, -5, -50};
	display_set_panel_rgb(custom);
	CHECK(display_previewing() && preview_b[31] == 31 && preview_b[16] == 18 && preview_r[31] == 31 << 11);
	display_set_panel_rgb((int[])PANEL_RGB_DEFAULT); /* and back: nothing to write, no blink */
	CHECK(!display_previewing());
	display_commit_panel_cal();
	CHECK(strcmp(ktake(), "") == 0);
	CHECK(host_backlight_writes == lights + 2);

	display_set_panel_rgb(custom);
	CHECK(host_backlight_writes == lights + 2);
	display_commit_panel_cal();
	CHECK(!display_previewing() && applied_rgb[2] == -50);
	CHECK(host_backlight_writes == lights + 3 && host_backlight_last == 0);
	display_set_panel_rgb((int[])PANEL_RGB_DEFAULT);
	display_commit_panel_cal(); /* before the light is back: the one dark covers both */
	CHECK(host_backlight_writes == lights + 3);
	frame_on_panel();
	CHECK(host_backlight_writes == lights + 4 && host_backlight_last == backlight_level);
	ktake();
	panel_cal_after_unblank(); /* its power-on did it */
	CHECK(strcmp(ktake(), "") == 0);

	asleep = true;
	display_set_panel_cal(false);
	CHECK(strcmp(ktake(), "") == 0);
	asleep = false;
	remember_panel_rgb(); /* display_wake's, before the unblank */
	panel_cal_after_unblank();
	CHECK(strcmp(ktake(), "0\n") == 0);
	panel_cal_after_unblank();
	CHECK(strcmp(ktake(), "") == 0);

	/* The stock driver: every wake writes the calibration while it is on, and nothing while it is off. */
	unlink(kfile);
	CHECK(!panelcal_kernel_backed());
	display_set_panel_cal(true);
	CHECK(!panelcal_reapplied_by_kernel());
	CHECK(panel_cal_due());
	panel_cal_after_unblank();
	CHECK(panel_cal_due());
	asleep = true;
	display_set_panel_cal(false);
	CHECK(!panel_cal_due());

	unsetenv("R1_LCD_GAMMA_PATH");
	panel_cal_on = panel_cal_set = panel_cal_pending = backlight_pending = cal_relight = false;
	wake_bl_ms = was_bl_ms;
	asleep = was_asleep;
}

void run_display_tests(void) {
	RUN(test_pan_sync);
	RUN(test_wake_ready);
	RUN(test_panel_rgb);
	RUN(test_panel_cal_in_the_driver);
	RUN(test_sleep_holds_until_wake);
	RUN(test_wake_lights_after_first_frame);
	RUN(test_wake_backlight_waits_for_the_timer);
	RUN(test_vsync_pan);
	RUN(test_host_touch_is_lvgl_timers);
	RUN(test_brightness_parse);
	RUN(test_brightness_set);
}
