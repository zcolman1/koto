#include "src/device/display.h"

#include "src/core/panel_rgb.h"
#include "src/core/uigate.h"
#include "src/device/prof.h"

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <math.h>
#include <string.h>
#include <time.h>

#include "lvgl_private.h" /* the display's performance monitor timer */
#include "src/device/panelcal.h"
#include "src/ui/nighttint.h"

#if defined(R1_TARGET)
#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <time.h>
#include <unistd.h>

#include "src/device/touchpanel.h"
#endif

static int backlight_level = 50; /* the level read at create, for display_wake */
/* display_set_panel_cal; written only with no unblank running */
static int panel_rgb[3] = PANEL_RGB_DEFAULT;
static bool panel_cal_on;
static bool panel_cal_set;
static bool panel_cal_pending;

/* UI thread only. While a slider moves, the change from the tables on the panel (applied_rgb) is approximated in the
 * rendered pixels: about 25% per 100 units. display_commit_panel_cal then writes the real tables in the dark. */
static int applied_rgb[3];
static bool preview_active;
static uint16_t preview_r[32], preview_g[64], preview_b[32];

static void wanted_panel_rgb(int rgb[3]) {
	for (int i = 0; i < 3; i++) rgb[i] = panel_cal_on ? panel_rgb[i] : 0;
}

static void remember_panel_rgb(void) {
	wanted_panel_rgb(applied_rgb);
	preview_active = false;
}

static void preview_channel(uint16_t *table, int max, int shift, int delta) {
	if (delta) preview_active = true;
	for (int i = 0; i <= max; i++) {
		int v = (i * (400 + delta) + 200) / 400;
		table[i] = (uint16_t)((v > max ? max : v) << shift);
	}
}

static void redraw_all(void) {
	if (!lv_display_get_default()) return;
	lv_obj_invalidate(lv_screen_active());
	lv_obj_invalidate(lv_layer_top());
}

static void preview_panel_rgb(void) {
	int rgb[3];
	wanted_panel_rgb(rgb);
	preview_active = false;
	preview_channel(preview_r, 31, 11, rgb[0] - applied_rgb[0]);
	preview_channel(preview_g, 63, 5, rgb[1] - applied_rgb[1]);
	preview_channel(preview_b, 31, 0, rgb[2] - applied_rgb[2]);
	redraw_all();
}

bool display_previewing(void) {
	return preview_active;
}

static void apply_panel_cal(void) {
	if (panel_cal_on) panelcal_write_rgb(panel_rgb);
	else panelcal_write(false);
}

/* Whether a wake's power-on leaves the panel with other tables than the ones asked for. The stock driver sets its own
 * each time; one that takes the calibration sets the choice it was last told. */
static bool panel_cal_due(void) {
	if (panel_cal_pending && (panel_cal_on || panelcal_kernel_backed())) return true;
	return panel_cal_on && !panelcal_reapplied_by_kernel();
}

/* The host has no unblank. */
__attribute__((unused)) static void panel_cal_after_unblank(void) {
	if (panel_cal_due()) apply_panel_cal();
	panel_cal_pending = false;
}

/* What koto's own soc_fb.ko says of itself; the stock kernel has neither file.
 * pan_sync: "srd_start": a pan takes effect at a refresh's start and returns then, so the old page is never still shown.
 * wake_ready: "1": the scan-out runs before the panel's display-on, so a wake shows no white. */
#define PAN_SYNC_PATH "/sys/class/graphics/fb0/pan_sync"     /* $R1_PAN_SYNC_PATH */
#define WAKE_READY_PATH "/sys/class/graphics/fb0/wake_ready" /* $R1_WAKE_READY_PATH */

/* The file's first line, without its newline; "" when it cannot be read. */
static void read_line(const char *env, const char *path, char *out, size_t cap) {
	const char *v = getenv(env);
	out[0] = '\0';
	FILE *f = fopen(v && *v ? v : path, "re");
	if (!f) return;
	if (!fgets(out, (int)cap, f)) out[0] = '\0';
	fclose(f);
	out[strcspn(out, "\n")] = '\0';
}

/* Whether a pan that returned early may have left the old page on the panel (display_vsync_pan). R1_PAN_EARLY=1
 * keeps the wait for it on any kernel (an A/B). The host has no pans. */
__attribute__((unused)) static bool pan_early_wait_wanted(void) {
	char sync[32];
	read_line("R1_PAN_SYNC_PATH", PAN_SYNC_PATH, sync, sizeof sync);
	if (strncmp(sync, "srd_start", 9) != 0) return true;
	const char *force = getenv("R1_PAN_EARLY");
	bool on = force && !strcmp(force, "1");
	printf("fb: pan_sync srd_start (early-pan wait %s)\n", on ? "on: R1_PAN_EARLY=1" : "off");
	return on;
}

/* RGB preview and optional R1_NIGHT_FLUSH=1 night mode, in place. */
static void tint(uint16_t *p, int32_t stride, int32_t w, int32_t h) {
	nighttint_apply(nighttint_current(), p, stride, w, h);
	if (!preview_active) return;
	for (int y = 0; y < h; y++, p += stride)
		for (int x = 0; x < w; x++) {
			uint16_t v = p[x];
			p[x] = preview_r[v >> 11] | preview_g[(v >> 5) & 63] | preview_b[v & 31];
		}
}

/* The area LVGL just rendered. Direct and full modes render into the whole page (stride 480); partial mode hands over
 * a packed strip. */
static void tint_area(lv_display_t *disp, const lv_area_t *area, uint8_t *px) {
	if (nighttint_current()->identity && !preview_active) return;
	int32_t w = lv_area_get_width(area), h = lv_area_get_height(area);
	uint16_t *p = (uint16_t *)px;
	int32_t stride = w;
	if (disp->render_mode != LV_DISPLAY_RENDER_MODE_PARTIAL) {
		stride = lv_display_get_horizontal_resolution(disp);
		p += (int64_t)area->y1 * stride + area->x1;
	}
	tint(p, stride, w, h);
}

void display_tint(uint16_t *px, int32_t n) {
	tint(px, n, n, 1);
}

static bool (*frame_read_wants)(lv_obj_t *pressed); /* display_set_frame_read */

void display_set_frame_read(bool (*wants)(lv_obj_t *pressed)) {
	frame_read_wants = wants;
}

/* A pan that comes back within PAN_EARLY_MS either began just before a refresh, and its page is on the panel now, or
 * landed on the refresh's start, too late for it: the panel goes on showing the old page for that refresh. Only where the
 * refreshes fall tells them apart. A pan that waited PAN_CLEAN_MS or more came back as one began, or a little later when
 * the UI's thread was slow to run: so an earlier return moves the estimate at once, a later one slowly. The estimate holds
 * after VSYNC_LOCK pans in a row within VSYNC_OFF_MS of it, and for VSYNC_HOLD_MS after the last (its error grows with the
 * period's). A pan is cleared only when it began PAN_MARGIN_MS or more before the refresh and came back at it. */
#define VSYNC_MS 16.304 /* 61.34 Hz */
#define PAN_EARLY_MS 2.0
#define PAN_CLEAN_MS 4.0
#define PAN_MARGIN_MS 0.5
#define VSYNC_LOCK 4
#define VSYNC_OFF_MS 1.5
#define VSYNC_HOLD_MS 250.0

bool display_vsync_pan(display_vsync_t *v, double start, double end) {
	double near = v->edge + round((end - v->edge) / VSYNC_MS) * VSYNC_MS; /* the refresh nearest the return */
	double off = end - near;
	if (end - start >= PAN_CLEAN_MS) {
		if (v->n > 0 && end - v->edge <= VSYNC_HOLD_MS && fabs(off) <= VSYNC_OFF_MS) {
			v->edge = near + (off < 0 ? off : off / 8);
			if (v->n < VSYNC_LOCK) v->n++;
		} else {
			v->edge = end;
			v->n = 1;
		}
		return false;
	}
	if (end - start >= PAN_EARLY_MS) return false;
	bool known = v->n >= VSYNC_LOCK && end - v->edge <= VSYNC_HOLD_MS;
	return !(known && near - start >= PAN_MARGIN_MS && fabs(off) <= PAN_MARGIN_MS);
}

#if defined(R1_TARGET)
#define FB_BLANK_PATH "/sys/class/graphics/fb0/blank"
#define BACKLIGHT_PATH "/sys/class/backlight/backlight_pwm0/brightness"

static const char *touch_path = "/dev/input/event1";
static touchpanel_t panel; /* the pointer's: one report per reading */

static void frame_on_panel(void);

static void write_sysfs(const char *path, const char *value) {
	FILE *f = fopen(path, "w");
	if (!f) {
		printf("display: cannot open %s\n", path);
		return;
	}
	fputs(value, f);
	fclose(f);
}

/* The stock player blanks the panel and zeroes the backlight when its screen
 * times out, and is stopped in that state as often as not. Undo both. */
static void wake_panel(void) {
	write_sysfs(FB_BLANK_PATH, "0");
	int level = 0;
	FILE *f = fopen(BACKLIGHT_PATH, "r");
	if (f) {
		if (fscanf(f, "%d", &level) != 1) level = 0;
		fclose(f);
	}
	if (level == 0) {
		write_sysfs(BACKLIGHT_PATH, "50");
		level = 50;
	}
	backlight_level = level;
}

/* Fallback only. Stays registered: clearing the flag again each frame is free,
 * and removing a callback from inside its own dispatch is not worth the risk. */
static void on_first_frame(lv_event_t *e) {
	/* One forced mode-set re-arms the scan-out; keeping it on costs a full
	 * FBIOPUT_VSCREENINFO per flushed strip and drops scrolling to 5 fps. */
	lv_display_t *disp = lv_event_get_target(e);
	lv_linux_fbdev_set_force_refresh(disp, false);
}

/* Page flipping. /dev/fb0 is 480x1600 virtual: two 480x800 pages. LVGL
 * renders (direct mode) into the page that is off screen, and the flush of the
 * frame's last area pans to it, so the panel never scans a half-drawn frame. */
static int fb_fd = -1;
static uint8_t *fb_mem;
static size_t fb_page_size;
static struct fb_var_screeninfo fb_var;
static bool fb_force_pending; /* one forced mode-set before the next flush (after a wake) */
static bool fb_wait_vsync; /* pan returns early; wait for vsync ourselves */

static double now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

/* Integer arithmetic that wraps at 2^32 ms (about 49.7 days), as LVGL expects;
 * converting the double above would be undefined past that. */
static uint32_t tick_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint32_t)((uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u);
}

/* A wake's unblank is the panel's power-on (about 350 ms: supplies, a reset, its set-up, mostly sleeps
 * in the driver; up to 300 ms more right after a screen off, which the 2.0 driver holds off that long).
 * It runs on a thread while the first frame is drawn into the page off screen; that frame's pan waits for it. */
static pthread_t unblank_thread;
static bool unblank_running;
static double unblank_done_at;

static void fb_blank(int mode);

static void *unblank_main(void *arg) {
	(void)arg;
	fb_blank(FB_BLANK_UNBLANK);
	panel_cal_after_unblank(); /* before the backlight */
	unblank_done_at = now_ms();
	return NULL;
}

/* A wake's unblank, if one is running, finished: before a pan, a blank or a close of the fb. */
static void unblank_wait(void) {
	if (!unblank_running) return;
	pthread_join(unblank_thread, NULL);
	unblank_running = false;
}

static void fb_close(void) {
	unblank_wait();
	if (fb_mem) munmap(fb_mem, fb_page_size * 2);
	fb_mem = NULL;
	if (fb_fd >= 0) close(fb_fd);
	fb_fd = -1;
}

/* Stock's way: FBIOBLANK on the open fb. The fallback path has no fd of its
 * own and uses the sysfs file. */
static void fb_blank(int mode) {
	if (fb_fd >= 0) {
		if (ioctl(fb_fd, FBIOBLANK, mode) < 0) perror("fb: FBIOBLANK");
	} else {
		write_sysfs(FB_BLANK_PATH, mode == FB_BLANK_UNBLANK ? "0" : "4");
	}
}

static void fb_pan(uint32_t yoffset) {
	prof_phase = 3;
	uigate_busy(false); /* the pan waits for the refresh: a waiting worker runs meanwhile */
	fb_var.yoffset = yoffset;
	if (ioctl(fb_fd, FBIOPAN_DISPLAY, &fb_var) < 0) {
		static bool warned;
		if (!warned) {
			perror("fb: FBIOPAN_DISPLAY");
			warned = true;
		}
	}
	if (fb_wait_vsync) {
		uint32_t arg = 0;
		if (ioctl(fb_fd, FBIO_WAITFORVSYNC, &arg) < 0 && (errno == ENOTTY || errno == EINVAL)) fb_wait_vsync = false;
	}
	uigate_busy(true);
	prof_phase = 1;
}

/* R1_FRAMELOG=1: a line per frame on the panel, for judging scrolling on the R1 (docs/device-notes.md,
 * "Scrolling smoothness"), and the touch panel's reports as T lines. All times in ms:
 * F <t since the first> <since the last frame> <before render> <render, tint included> <pan wait> <P|R>
 *   <scroll y> <dy> <touch reports since the last frame>
 * scroll y and dy are '-' with no scroll under way; dy only against the same object as the frame before.
 * A frame interval of 32.6 rather than 16.3 is a frame that missed the panel's refresh. */
static lv_indev_t *pointer;
static int framelog = -1;
static double fl_t0, fl_refr_start, fl_last_pan;
static uint32_t fl_reports;
static const lv_obj_t *fl_obj; /* compared, never dereferenced */
static int32_t fl_y;

static void fl_flush(lv_timer_t *t) {
	(void)t;
	if (now_ms() - fl_last_pan > 400) fflush(stdout);
}

static void on_refr_start(lv_event_t *e) {
	(void)e;
	fl_refr_start = now_ms();
}

static void framelog_frame(double render_end, double pan_end) {
	if (!fl_t0) {
		fl_t0 = fl_last_pan = pan_end;
		printf("framelog: t0 %.1f\n", fl_t0);
	}
	uint32_t reports = touchpanel_reports - fl_reports;
	fl_reports = touchpanel_reports;
	char st = pointer && lv_indev_get_state(pointer) == LV_INDEV_STATE_PRESSED ? 'P' : 'R';
	lv_obj_t *obj = pointer ? pointer->pointer.scroll_obj : NULL;
	if (obj) {
		int32_t y = lv_obj_get_scroll_y(obj);
		if (obj == fl_obj)
			printf("F %.1f %.1f %.1f %.1f %.1f %c %d %d %u\n", pan_end - fl_t0, pan_end - fl_last_pan,
			       fl_refr_start - fl_last_pan, render_end - fl_refr_start, pan_end - render_end, st, (int)y,
			       (int)(y - fl_y), reports);
		else
			printf("F %.1f %.1f %.1f %.1f %.1f %c %d - %u\n", pan_end - fl_t0, pan_end - fl_last_pan,
			       fl_refr_start - fl_last_pan, render_end - fl_refr_start, pan_end - render_end, st, (int)y, reports);
		fl_y = y;
	} else {
		printf("F %.1f %.1f %.1f %.1f %.1f %c - - %u\n", pan_end - fl_t0, pan_end - fl_last_pan,
		       fl_refr_start - fl_last_pan, render_end - fl_refr_start, pan_end - render_end, st, reports);
	}
	printf("E %.1f %.1f %.1f\n", uigate_overlap(fl_last_pan, fl_refr_start), uigate_overlap(fl_refr_start, render_end),
	       uigate_overlap(render_end, pan_end));
	fl_obj = obj;
	fl_last_pan = pan_end;
}

/* After a pan that landed on a refresh's start (display_vsync_pan) the panel goes on showing the old page for that
 * refresh, and the next frame is drawn into that page, in view. Whatever lies under an opaque layer is drawn first (the
 * page under Now Playing), so it shows through in bands. Drawing waits until the old page has left the panel. A second pan
 * does not do it: on the R1 that flashes on every page (docs/device-notes.md). */
#define PAN_LATE_MS 17.0 /* a refresh is 16.3 */
static display_vsync_t vsync;
static double old_page_free_at;
static bool pan_early_wait = true;

/* A waiting worker runs meanwhile, as during a pan. */
static void old_page_wait(void) {
	double wait = old_page_free_at - now_ms();
	if (wait <= 0) return;
	int phase = prof_phase;
	prof_phase = 3;
	uigate_busy(false);
	while (wait > 0) {
		struct timespec ts = {0, (long)(wait * 1000000.0)};
		nanosleep(&ts, NULL);
		wait = old_page_free_at - now_ms();
	}
	uigate_busy(true);
	prof_phase = phase;
}

static void on_render_start(lv_event_t *e) {
	(void)e;
	/* The wait is over already, at the refresh's start, unless nothing was to be drawn then and the layout changed that. */
	if (old_page_free_at > now_ms()) {
		old_page_wait();
		fl_refr_start = now_ms(); /* the frame log's render leaves the wait out: it counts as before render */
	}
	prof_phase = 2;
}

/* A refresh has just begun, so the next frame has all of it. LVGL's timers count from when they last ran instead: after
 * the first frame of a move they would wait out their period from that frame's start, drawing the next one partway
 * through a refresh with too little of it left, and stay on that phase for the whole move. Not the touch panel's timer:
 * tied to the frames, a tap's lift is read at a fixed time after its press frame, and its slide's first pan then lands
 * at the same place in a refresh every time, which can be just too late for it. (A drag's readings are the frames'
 * own: there the timer only steps in when no frame comes, frame_reads.) */
static void frame_clock_from_now(lv_display_t *disp) {
	lv_timer_ready(lv_display_get_refr_timer(disp));
	lv_timer_ready(lv_anim_get_timer());
}

/* A drag whose finger is read as each frame begins: one that scrolls, or that display_set_frame_read's says so of
 * (the fast-scroll bar, the A-Z strip, a gesture). The pointer's own timer keeps its 16 ms phase, so the reading a
 * frame drew was up to a frame old (8 ms on average). Only then: any other press and lift (the keyboard's keys among
 * them) are read as they come (see frame_clock_from_now). */
static bool frame_reads(void) {
	return pointer && lv_indev_get_state(pointer) == LV_INDEV_STATE_PRESSED &&
	       (pointer->pointer.scroll_obj || (frame_read_wants && frame_read_wants(pointer->pointer.act_obj)));
}

/* The timer's next reading a period from now: one between two frames' own would move the list twice in a frame. */
static void read_timer_from_now(void) {
	lv_timer_t *t = lv_indev_get_read_timer(pointer);
	if (t) lv_timer_reset(t);
}

/* Before the layout and the drawing, so what the read moves is in this frame (the fast-scroll bar applies its finger y
 * from its own refresh-start handler, registered after this one). First the wait for the old page to leave the panel,
 * if one is due and there is something to draw: before the read, so the finger drawn is not 17 ms old, and before LVGL
 * copies the last frame's areas onto that page (refr_sync_areas, between this event and LV_EVENT_RENDER_START). */
static void on_refr_read(lv_event_t *e) {
	lv_display_t *disp = lv_event_get_target(e);
	bool read = frame_reads();
	if (read || disp->inv_p > 0) old_page_wait();
	if (!read) return;
	lv_indev_read(pointer);
	read_timer_from_now();
}

static void flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px) {
	tint_area(disp, area, px);
	if (lv_display_flush_is_last(disp)) {
		uint32_t yoff = px >= fb_mem + fb_page_size ? fb_var.yres : 0;
		unblank_wait(); /* the frame after a wake was drawn meanwhile */
		if (fb_force_pending) {
			/* After a blank the scan-out stays dark until this; once per wake,
			 * since on every flush it drops scrolling to 5 fps. */
			fb_force_pending = false;
			fb_var.yoffset = yoff;
			fb_var.activate = FB_ACTIVATE_NOW | FB_ACTIVATE_FORCE;
			if (ioctl(fb_fd, FBIOPUT_VSCREENINFO, &fb_var) < 0) perror("fb: FBIOPUT_VSCREENINFO");
			fb_var.activate = FB_ACTIVATE_NOW;
		}
		double render_end = framelog > 0 ? now_ms() : 0;
		double pan_start = now_ms();
		fb_pan(yoff);
		double pan_end = now_ms();
		if (pan_early_wait && display_vsync_pan(&vsync, pan_start, pan_end)) old_page_free_at = pan_end + PAN_LATE_MS;
		if (framelog > 0) framelog_frame(render_end, pan_end);
		frame_on_panel(); /* the frame is on the panel */
		frame_clock_from_now(disp);
		if (frame_reads()) read_timer_from_now(); /* the next frame's reading comes first */
	}
	lv_display_flush_ready(disp);
}

/* display_run_alone's drawing, on its thread and then in the process that outlives koto: only system calls and draw. No
 * uigate or profiler here (fb_pan's): those are the UI thread's. */
static struct {
	void (*draw)(uint16_t *px, int32_t stride_px, uint32_t ms);
	double t0;
	pthread_t thread;
	bool running;
	atomic_bool stop;
} alone;

static void alone_loop(void) {
	uint32_t yoff = fb_var.yoffset;
	int failed = 0;
	while (!atomic_load(&alone.stop)) {
		yoff = yoff ? 0 : fb_var.yres;
		alone.draw((uint16_t *)(void *)(fb_mem + (yoff ? fb_page_size : 0)), 480, (uint32_t)(now_ms() - alone.t0));
		fb_var.yoffset = yoff;
		double t = now_ms();
		if (ioctl(fb_fd, FBIOPAN_DISPLAY, &fb_var) == 0) failed = 0;
		else if (++failed == 100) return; /* one or two are passed over; a panel gone is left alone */
		/* The pan waits for the refresh. One that did not may have come too late for it: the page drawn next is still in
		 * view (old_page_wait's case). Nor may this take the CPU from the shutdown, were no pan ever to wait. */
		if (now_ms() - t < 2.0) usleep((useconds_t)(PAN_LATE_MS * 1000));
	}
}

static void *alone_main(void *arg) {
	(void)arg;
	alone_loop();
	return NULL;
}

static bool alone_start(void) {
	/* Every signal stays the UI thread's: its waits are what they interrupt. */
	sigset_t all, was;
	sigfillset(&all);
	pthread_sigmask(SIG_SETMASK, &all, &was);
	atomic_store(&alone.stop, false);
	alone.running = pthread_create(&alone.thread, NULL, alone_main, NULL) == 0;
	pthread_sigmask(SIG_SETMASK, &was, NULL);
	return alone.running;
}

/* The child of display_alone_outlive: nothing of koto's that the shutdown waits for or unmounts. */
static void alone_child(void) {
	signal(SIGTERM, SIG_IGN);
	signal(SIGINT, SIG_IGN);
	signal(SIGHUP, SIG_IGN);
	setsid();
	if (chdir("/") < 0) _exit(0);
	/* The name S92's stop, which waits for koto to be gone, knows this one by (and ps shows). */
	prctl(PR_SET_NAME, "closing", 0, 0, 0);
	long max = sysconf(_SC_OPEN_MAX);
	if (max < 0 || max > 4096) max = 4096;
	for (int fd = 0; fd < max; fd++)
		if (fd != fb_fd) close(fd); /* the log and whatever else is on /data or the card */
	atomic_store(&alone.stop, false);
	alone_loop();
	_exit(0);
}

/* NULL (with everything closed) when the framebuffer cannot flip. */
static lv_display_t *try_page_flip(void) {
	fb_fd = open("/dev/fb0", O_RDWR | O_CLOEXEC); /* a re-execute (step 5b) opens it again */
	if (fb_fd < 0) return NULL;
	struct fb_fix_screeninfo fix;
	if (ioctl(fb_fd, FBIOGET_VSCREENINFO, &fb_var) < 0 || ioctl(fb_fd, FBIOGET_FSCREENINFO, &fix) < 0 ||
		fb_var.xres != 480 || fb_var.yres != 800 || fb_var.yres_virtual < 1600 || fb_var.bits_per_pixel != 16 ||
		fix.line_length != 480 * 2 || fix.smem_len < 768000u * 2) {
		fb_close();
		return NULL;
	}
	fb_page_size = 768000;
	fb_mem = mmap(NULL, fb_page_size * 2, PROT_READ | PROT_WRITE, MAP_SHARED, fb_fd, 0);
	if (fb_mem == MAP_FAILED) {
		fb_mem = NULL;
		fb_close();
		return NULL;
	}

	/* After a blank the jzfb scan-out stays dark until FBIOPUT_VSCREENINFO
	 * with FB_ACTIVATE_FORCE re-arms it. The page on the panel stays: after a
	 * re-execute it holds the last run's last frame, the other page the frame
	 * before (a sheet still open), which a pan to page 0 would flash. */
	bool shown_hi = fb_var.yoffset >= fb_var.yres;
	fb_var.yoffset = shown_hi ? fb_var.yres : 0;
	fb_var.activate = FB_ACTIVATE_NOW | FB_ACTIVATE_FORCE;
	if (ioctl(fb_fd, FBIOPUT_VSCREENINFO, &fb_var) < 0) perror("fb: FBIOPUT_VSCREENINFO");
	fb_var.activate = FB_ACTIVATE_NOW;

	/* Does the pan itself wait for vsync? Panning to the page already shown
	 * is the cheapest way to find out how long it takes. */
	double t0 = now_ms();
	for (int i = 0; i < 3; i++) ioctl(fb_fd, FBIOPAN_DISPLAY, &fb_var);
	double pan_ms = (now_ms() - t0) / 3;
	const char *vs = "no";
	if (pan_ms >= 8.0) {
		fb_wait_vsync = false;
	} else {
		uint32_t arg = 0;
		if (ioctl(fb_fd, FBIO_WAITFORVSYNC, &arg) < 0 && (errno == ENOTTY || errno == EINVAL)) {
			vs = "unsupported";
		} else {
			vs = "yes";
			fb_wait_vsync = true;
		}
	}
	printf("fb: page flip, pan %.1f ms, waitforvsync %s\n", pan_ms, vs);
	pan_early_wait = pan_early_wait_wanted();

	lv_display_t *disp = lv_display_create(480, 800);
	if (!disp) {
		fb_close();
		return NULL;
	}
	lv_display_set_color_format(disp, LV_COLOR_FORMAT_RGB565);
	/* The first frame is drawn off screen, into the page not shown. */
	uint8_t *shown = shown_hi ? fb_mem + fb_page_size : fb_mem, *hidden = shown_hi ? fb_mem : fb_mem + fb_page_size;
	lv_display_set_buffers(disp, hidden, shown, fb_page_size, LV_DISPLAY_RENDER_MODE_DIRECT);
	lv_display_set_flush_cb(disp, flush_cb);
	lv_display_add_event_cb(disp, on_render_start, LV_EVENT_RENDER_START, NULL);
	lv_display_add_event_cb(disp, on_refr_read, LV_EVENT_REFR_START, NULL);
	const char *fl = getenv("R1_FRAMELOG");
	framelog = fl && !strcmp(fl, "1");
	if (framelog > 0) {
		lv_display_add_event_cb(disp, on_refr_start, LV_EVENT_REFR_START, NULL);
		touchpanel_log = true;
		uigate_logging = true;
		/* Written per line, the log's own writes to flash took frames: it is kept in memory and
		 * written once the panel has been still a moment (fl_flush). */
		static char fl_buf[1 << 20];
		setvbuf(stdout, fl_buf, _IOFBF, sizeof fl_buf);
		lv_timer_create(fl_flush, 300, NULL);
		printf("framelog: on, t0 at the first frame line\n");
	}
	return disp;
}
#endif

/* The backlight comes back only once the first frame after a wake is on the
 * panel: lit before that, the scan-out shows white for a moment. */
static bool backlight_pending;
/* Stock does no forced mode-set on a wake (the reprogramming of the LCD
 * controller is the suspect of the white frame); R1_WAKE_FORCE=1 asks for it. */
static bool wake_force_requested;
#if defined(R1_TARGET)
static double wake_t0, wake_pan_at; /* for the log line */
#endif

/* Stock writes the backlight about 100 ms after its pan: lit the moment the
 * frame is panned, the panel still shows white. R1_WAKE_BL_MS (default 60,
 * read once; 0 is at once) is the wait after the first frame's pan, which
 * comes a refresh (16 ms) after the unblank: by eye on the R1, 30 and 45 ms
 * flashed (45 slightly), 60 was clean (7 wakes). With wake_ready there is no
 * white to hide: one refresh. */
#define WAKE_BL_MS_DEFAULT 60
#define WAKE_BL_MS_READY 16
static int wake_bl_ms = -1; /* -1: not read yet */
static lv_timer_t *bl_timer;

/* display_commit_panel_cal's dark: the light comes back one refresh after its frame's pan, when the panel has scanned
 * that frame out. The panel was on all along, so there is no white to hide. */
#define CAL_BL_MS 17
static bool cal_relight;

#if defined(R1_HOST)
static int host_backlight_writes; /* what the unit test observes */
static int host_backlight_last = -1;
#endif

static void backlight_apply(int level) {
#if defined(R1_HOST)
	host_backlight_writes++;
	host_backlight_last = level;
#else
	char text[16];
	snprintf(text, sizeof text, "%d", level);
	write_sysfs(BACKLIGHT_PATH, text);
#endif
}

static void light_panel(void) {
#if defined(R1_TARGET)
	if (cal_relight) {
		printf("display: panel tables written, dark %.0f ms\n", now_ms() - wake_t0);
		backlight_apply(backlight_level);
		return;
	}
	double t = now_ms();
	/* The first frame is drawn during the unblank: "first frame" is its pan after the unblank, "lit" the whole wake. */
	printf("display: wake (unblank %.0f ms, first frame %.0f ms, backlight +%.0f ms, lit %.0f ms)\n",
	       unblank_done_at - wake_t0, wake_pan_at - unblank_done_at, t - wake_pan_at, t - wake_t0);
#endif
	backlight_apply(backlight_level);
}

static int wake_bl_ms_wanted(void) {
	const char *v = getenv("R1_WAKE_BL_MS");
	if (v && *v) {
		int ms = atoi(v);
		return ms < 0 ? 0 : ms;
	}
	char ready[8];
	read_line("R1_WAKE_READY_PATH", WAKE_READY_PATH, ready, sizeof ready);
	if (strcmp(ready, "1") != 0) return WAKE_BL_MS_DEFAULT;
	printf("fb: wake_ready 1 (wake backlight after %d ms, not %d)\n", WAKE_BL_MS_READY, WAKE_BL_MS_DEFAULT);
	return WAKE_BL_MS_READY;
}

static void on_bl_timer(lv_timer_t *t) {
	(void)t; /* one-shot: LVGL deletes it after this */
	bl_timer = NULL;
	light_panel();
}

/* The frame after a wake has been flushed (the last flush's pan done, or the
 * fallback's refresh ready): light the panel, after the wait. */
static void frame_on_panel(void) {
	if (!backlight_pending) return;
	backlight_pending = false;
	if (wake_bl_ms < 0) wake_bl_ms = wake_bl_ms_wanted();
#if defined(R1_TARGET)
	wake_pan_at = now_ms();
#endif
	int ms = cal_relight && wake_bl_ms > CAL_BL_MS ? CAL_BL_MS : wake_bl_ms;
	if (ms == 0) {
		light_panel();
		return;
	}
	if (bl_timer) lv_timer_delete(bl_timer);
	bl_timer = lv_timer_create(on_bl_timer, (uint32_t)ms, NULL);
	lv_timer_set_repeat_count(bl_timer, 1);
}

/* Fallback and host: LVGL's frame-ready is the frame being on the panel. */
static void on_refr_ready(lv_event_t *e) {
	(void)e;
	frame_on_panel();
}

/* Lights the panel once the next frame is on it. Page flip does so from the flush; the fallback and the host from the
 * frame-ready. */
static void light_after_frame(void) {
	backlight_pending = true;
	lv_display_t *disp = lv_display_get_default();
	if (!disp) return;
	lv_display_remove_event_cb_with_user_data(disp, on_refr_ready, NULL);
	lv_display_add_event_cb(disp, on_refr_ready, LV_EVENT_REFR_READY, NULL);
}

#if defined(R1_HOST)
static lv_display_flush_cb_t sdl_flush;

static void host_flush(lv_display_t *disp, const lv_area_t *area, uint8_t *px) {
	tint_area(disp, area, px);
	sdl_flush(disp, area, px);
}
#endif

#if !defined(R1_TARGET)
static lv_indev_t *pointer;
#endif
static bool asleep;
#if defined(R1_HOST)
static lv_obj_t *dark;
#endif

lv_indev_t *display_pointer(void) {
	return pointer;
}

static bool start_dark;

bool display_start_dark(void) {
	return start_dark;
}

lv_display_t *display_create(void) {
	/* A re-execute with the screen off (system.c): read once, so a later one with it on does not inherit it. */
	const char *off = getenv(DISPLAY_DARK_ENV);
	start_dark = off && !strcmp(off, "1");
	unsetenv(DISPLAY_DARK_ENV);
#if defined(R1_HOST)
	lv_display_t *disp = lv_sdl_window_create(480, 800);
	pointer = lv_sdl_mouse_create();
	/* The SDL driver copies from the buffer inside its flush; tint that area first. */
	if (lv_display_get_color_format(disp) == LV_COLOR_FORMAT_RGB565) {
		sdl_flush = disp->flush_cb;
		lv_display_set_flush_cb(disp, host_flush);
	}
	if (start_dark) display_sleep();
	return disp;
#else
	if (!start_dark) wake_panel(); /* dark: the backlight stays 0, the level is the default or the pref */
	/* lv_linux_fbdev sets this itself; the page-flip display does not. */
	lv_tick_set_cb(tick_ms);
	lv_display_t *disp = try_page_flip();
	if (!disp) {
		printf("fb: single page\n");
		disp = lv_linux_fbdev_create();
		if (!disp) return NULL;
		lv_linux_fbdev_set_file(disp, "/dev/fb0");
		/* The first frame does the forced mode-set, as above; pages cannot
		 * flip here, so it is turned off again after that frame. */
		lv_linux_fbdev_set_force_refresh(disp, true);
		lv_display_add_event_cb(disp, on_first_frame, LV_EVENT_REFR_READY, NULL);
	}
	const char *touch = getenv("R1_TOUCH");
	if (touch) touch_path = touch;
	if (!touchpanel_open(&panel, touch_path)) printf("display: cannot open %s\n", touch_path);
	pointer = touchpanel_indev_create(&panel);
	if (start_dark) display_sleep(); /* the display's callbacks and timers are set; blank, no light */
	return disp;
#endif
}

bool display_is_asleep(void) {
	return asleep;
}

int display_brightness_parse(const char *pref, int fallback) {
	if (!pref || *pref < '0' || *pref > '9') return fallback; /* strtol would take a sign or a space */
	char *end;
	long v = strtol(pref, &end, 10);
	if (*end || v < DISPLAY_BRIGHTNESS_MIN || v > DISPLAY_BRIGHTNESS_MAX) return fallback;
	return (int)v;
}

void display_set_brightness(int level) {
	if (level < DISPLAY_BRIGHTNESS_MIN) level = DISPLAY_BRIGHTNESS_MIN;
	if (level > DISPLAY_BRIGHTNESS_MAX) level = DISPLAY_BRIGHTNESS_MAX;
	if (level == backlight_level) return;
	backlight_level = level;
	/* Dark, or a wake's backlight still to come (light_panel reads the level then). */
	if (asleep || backlight_pending || bl_timer) return;
	backlight_apply(level);
}

int display_brightness(void) {
	int v = backlight_level;
	return v < DISPLAY_BRIGHTNESS_MIN ? DISPLAY_BRIGHTNESS_MIN : v > DISPLAY_BRIGHTNESS_MAX ? DISPLAY_BRIGHTNESS_MAX : v;
}

/* What polls: the refresh, the pointer's reads and the (hidden) performance
 * monitor's 300 ms update. */
static void set_timers(bool run) {
	lv_display_t *disp = lv_display_get_default();
	lv_timer_t *refr = disp ? lv_display_get_refr_timer(disp) : NULL;
	lv_timer_t *read = pointer ? lv_indev_get_read_timer(pointer) : NULL;
	if (refr) run ? lv_timer_resume(refr) : lv_timer_pause(refr);
	if (read) run ? lv_timer_resume(read) : lv_timer_pause(read);
#if LV_USE_PERF_MONITOR
	lv_timer_t *perf = disp ? disp->perf_sysmon_backend.timer : NULL;
	if (perf) run ? lv_timer_resume(perf) : lv_timer_pause(perf);
#endif
}

/* ---- the touch panel read on POLLIN ------------------------------------------------- */

#if defined(R1_TARGET)
/* Once the finger is up the timer goes on this long: listeners see a few readings of it up, as they always have. */
#define TOUCH_SETTLE_MS 100

static bool (*touch_watch)(int old_fd, int new_fd, void *ud);
static void *touch_watch_ud;
static int watched_fd = -1;    /* what the main loop polls */
static uint32_t blocked_reads; /* panel.reads when LVGL would not read */
static bool touch_blocked;     /* since then: the fd would stay readable, and the loop would spin */
static uint32_t touch_used_at; /* the tick the timer was last needed */

int display_touch_fd(void) {
	return asleep || touch_blocked ? -1 : touchpanel_fd(&panel);
}

/* The main loop told of the fd to poll, if it is not the one it polls. */
static void touch_watch_fd(int fd) {
	if (!touch_watch || fd == watched_fd) return;
	int old = watched_fd;
	watched_fd = -1;
	if (touch_watch(old, fd, touch_watch_ud) && fd >= 0) watched_fd = fd;
}

void display_touch_watch(bool (*watch)(int old_fd, int new_fd, void *ud), void *ud) {
	touch_watch = watch;
	touch_watch_ud = ud;
	touch_watch_fd(display_touch_fd());
}

void display_touch_readable(void) {
	if (!pointer || asleep) return;
	lv_timer_t *refr = lv_display_get_refr_timer(lv_indev_get_display(pointer));
	/* A frame is on its way and will read the finger itself: its moves wait there, out of the node's queue. A lift
	 * does not wait, nor a move with no frame to come. */
	if (frame_reads() && refr && !lv_timer_get_paused(refr) && touchpanel_only_moves(&panel)) return;
	uint32_t reads = panel.reads;
	lv_indev_read(pointer);
	if (panel.reads == reads) { /* LVGL takes no input now: the timer tries on */
		touch_blocked = true;
		blocked_reads = reads;
	}
	touch_used_at = lv_tick_get();
	lv_timer_resume(lv_indev_get_read_timer(pointer));
	read_timer_from_now();
	touch_watch_fd(display_touch_fd());
}

uint32_t display_touch_settle(uint32_t next) {
	if (!pointer || asleep) return next;
	if (touch_blocked && panel.reads != blocked_reads) touch_blocked = false;
	touch_watch_fd(display_touch_fd()); /* also one that closed under the timer's reading */
	/* A reset or a wait for the release asked for while the finger is up is done at the next reading: left for the next
	 * press, it would take that press. */
	bool busy = watched_fd < 0 || panel.down || pointer->state == LV_INDEV_STATE_PRESSED || pointer->scroll_throw_anim ||
	            pointer->reset_query || pointer->wait_until_release;
	if (busy) touch_used_at = lv_tick_get();
	lv_timer_t *read = lv_indev_get_read_timer(pointer);
	if (!read) return next;
	if (!busy && lv_tick_elaps(touch_used_at) >= TOUCH_SETTLE_MS) {
		lv_timer_pause(read);
	} else if (lv_timer_get_paused(read)) {
		lv_timer_resume(read);
		return 0;
	}
	return next;
}
#else
int display_touch_fd(void) {
	return -1;
}

void display_touch_watch(bool (*watch)(int old_fd, int new_fd, void *ud), void *ud) {
	(void)watch;
	(void)ud;
}

void display_touch_readable(void) {
}

uint32_t display_touch_settle(uint32_t next) {
	return next;
}
#endif

#if defined(R1_TARGET)
/* Drops the readings queued in the dark: the kernel's queue goes with the old
 * fd. Same indev (touch_install's wrapper stays); a press it was tracking
 * when the screen went off is forgotten rather than released into a click.
 * A node that failed to open (at start or on an earlier wake) is tried again. */
static void reopen_touch(void) {
	if (!pointer) return;
	touch_watch_fd(-1); /* before the close: the new fd is likely the same number */
	touchpanel_close(&panel);
	if (!touchpanel_open(&panel, touch_path)) printf("display: cannot reopen %s\n", touch_path);
	lv_indev_reset(pointer, NULL);
	touch_blocked = false;
	touch_watch_fd(display_touch_fd());
}
#endif

/* Registered after LVGL's own REFR_REQUEST handler, so it runs after that has
 * resumed the refresh timer (a layout change sends the request even with
 * invalidation off). Registered only while asleep. */
static void on_refr_request(lv_event_t *e) {
	lv_timer_t *refr = lv_display_get_refr_timer(lv_event_get_target(e));
	if (refr) lv_timer_pause(refr);
}

void display_sleep(void) {
	if (asleep) return;
	asleep = true;
	backlight_pending = false; /* a wake whose frame never came */
	if (bl_timer) lv_timer_delete(bl_timer); /* a screen off before the backlight came on */
	bl_timer = NULL;
#if defined(R1_HOST)
	dark = lv_obj_create(lv_layer_sys());
	lv_obj_remove_style_all(dark);
	lv_obj_set_size(dark, 480, 800);
	lv_obj_set_style_bg_color(dark, lv_color_black(), 0);
	lv_obj_set_style_bg_opa(dark, LV_OPA_COVER, 0);
	lv_refr_now(NULL);
#else
	touch_watch_fd(-1); /* a finger on the dark panel wakes nothing; what it queues goes with the fd (reopen_touch) */
	write_sysfs(BACKLIGHT_PATH, "0");
	unblank_wait(); /* a screen off before the wake's frame */
	fb_blank(FB_BLANK_POWERDOWN);
#endif
	if (lv_display_get_default())
		lv_display_add_event_cb(lv_display_get_default(), on_refr_request, LV_EVENT_REFR_REQUEST, NULL);
	/* LVGL resumes the refresh timer on any invalidation, so switch that off. */
	if (lv_display_get_default()) lv_display_enable_invalidation(lv_display_get_default(), false);
	set_timers(false);
}

bool display_run_alone(void (*draw)(uint16_t *px, int32_t stride_px, uint32_t ms)) {
	if (asleep) return false;
	if (bl_timer) { /* a wake's light still to come: no LVGL timer runs any more */
		lv_timer_delete(bl_timer);
		bl_timer = NULL;
#if defined(R1_TARGET)
		usleep((useconds_t)wake_bl_ms * 1000);
#endif
		light_panel();
	}
#if defined(R1_TARGET)
	if (!draw || alone.draw || fb_fd < 0) return false;
	old_page_wait();
	memcpy(fb_mem + (fb_var.yoffset ? 0 : fb_page_size), fb_mem + (fb_var.yoffset ? fb_page_size : 0), fb_page_size);
	alone.draw = draw;
	alone.t0 = now_ms();
	return alone_start();
#else
	(void)draw;
	return false;
#endif
}

int display_alone_outlive(void) {
#if defined(R1_TARGET)
	if (!alone.running) return -1;
	atomic_store(&alone.stop, true);
	pthread_join(alone.thread, NULL);
	alone.running = false;
	pid_t pid = fork();
	if (pid == 0) alone_child();
	if (pid < 0) alone_start(); /* until koto ends, then */
	return pid;
#else
	return -1;
#endif
}

void display_wake(void) {
	if (!asleep) return;
	asleep = false;
	/* The first frame is drawn concurrently with unblank. It must not get the preview too. */
	remember_panel_rgb();
	const char *force = getenv("R1_WAKE_FORCE");
	wake_force_requested = force && !strcmp(force, "1");
#if defined(R1_HOST)
	if (dark) lv_obj_delete(dark);
	dark = NULL;
#else
	wake_t0 = now_ms();
	if (fb_fd >= 0 && pthread_create(&unblank_thread, NULL, unblank_main, NULL) == 0) {
		unblank_running = true;
	} else { /* the fallback has no pan to wait in */
		fb_blank(FB_BLANK_UNBLANK);
		panel_cal_after_unblank();
		unblank_done_at = now_ms();
	}
	if (wake_force_requested) {
		if (fb_fd >= 0) {
			fb_force_pending = true;
		} else {
			lv_display_t *disp = lv_display_get_default();
			if (disp) lv_linux_fbdev_set_force_refresh(disp, true); /* on_first_frame clears it */
		}
	}
	reopen_touch();
#endif
	cal_relight = false;
	light_after_frame(); /* written after the first frame, not before */
	if (lv_display_get_default()) {
		lv_display_remove_event_cb_with_user_data(lv_display_get_default(), on_refr_request, NULL);
		lv_display_enable_invalidation(lv_display_get_default(), true);
	}
	set_timers(true);
	lv_obj_invalidate(lv_screen_active());
}

bool display_panel_cal_available(void) {
	return panelcal_supported();
}

void display_set_panel_cal(bool on) {
#if defined(R1_TARGET)
	unblank_wait(); /* the wake's thread reads panel_cal_on and writes the panel */
#endif
	if (panel_cal_set && panel_cal_on == on) return;
	panel_cal_on = on;
	if (!panel_cal_set && !asleep) { /* at start */
		if (on || panelcal_kernel_backed()) apply_panel_cal();
		remember_panel_rgb();
	} else {
		panel_cal_pending = true;
	}
	panel_cal_set = true;
	display_commit_panel_cal();
}

void display_set_panel_rgb(const int rgb[3]) {
#if defined(R1_TARGET)
	unblank_wait();
#endif
	memcpy(panel_rgb, rgb, sizeof panel_rgb);
	if (!panel_cal_on) return;
	panel_cal_pending = true;
	if (!asleep) preview_panel_rgb();
}

void display_commit_panel_cal(void) {
	if (asleep || !panel_cal_pending) return; /* asleep: the wake writes them */
	int rgb[3];
	wanted_panel_rgb(rgb);
	/* Back at what the panel shows: no dark for nothing. Still pending, as the panel's driver may hold another choice. */
	if (!memcmp(rgb, applied_rgb, sizeof rgb)) return;
#if defined(R1_TARGET)
	unblank_wait();
#endif
	if (!backlight_pending && !bl_timer) { /* else dark already, for a wake or the last commit */
		cal_relight = true;
#if defined(R1_TARGET)
		wake_t0 = now_ms();
#endif
		backlight_apply(0);
	}
	if (bl_timer) lv_timer_delete(bl_timer);
	bl_timer = NULL;
	apply_panel_cal();
	panel_cal_pending = false;
	remember_panel_rgb();
	redraw_all();
	light_after_frame();
}
