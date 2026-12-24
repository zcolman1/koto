#ifndef R1_DEVICE_DISPLAY_H
#define R1_DEVICE_DISPLAY_H

#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"

/* Creates the screen and pointer input. Call after lv_init.
 * Host: an SDL window of 480x800 and the mouse.
 * Target: wakes the panel (unblank, backlight 50 if it is 0), opens /dev/fb0
 * and the touch evdev node ($R1_TOUCH, else /dev/input/event1). When the
 * framebuffer is 480x1600 virtual, LVGL renders into the off-screen page and
 * the last flush of a frame pans to it (FBIOPAN_DISPLAY, optionally followed by
 * FBIO_WAITFORVSYNC); one forced mode-set before the first frame re-arms the
 * scan-out. Otherwise it falls back to LVGL's single-page fbdev driver. NULL
 * on failure. */
lv_display_t *display_create(void);
/* The pointer display_create made (the mouse, or the touch panel: one
 * evdev report per reading, src/device/touchpanel.h); NULL before that or when
 * the mouse could not be made. A touch node that cannot be opened leaves a
 * pointer that reads nothing until a wake opens it. */
lv_indev_t *display_pointer(void);
/* While the finger is down and wants(the object pressed, or NULL when a gesture took the touch from LVGL) says so,
 * the finger is read as each frame begins, as while a drag scrolls. NULL (the default): only scrolls. */
void display_set_frame_read(bool (*wants)(lv_obj_t *pressed));

/* The touch panel read when it has something, instead of every 16 ms. The main loop polls display_touch_fd()
 * for POLLIN and calls display_touch_readable() on it; watch(old, new, ud) tells it that the fd changed (-1: none),
 * before the old one is closed where that is ours to do: the screen going off (nothing is read in the dark) and on,
 * a panel that failed, and while LVGL blocks input. It returns whether the new fd is watched. Called at once for the
 * fd there is now. Without a watch, and on the host (display_touch_fd is -1: SDL's mouse), the pointer's timer polls. */
int display_touch_fd(void);
void display_touch_watch(bool (*watch)(int old_fd, int new_fd, void *ud), void *ud);
/* Reads the pointer now, but for a drag's moves when a frame is about to read them. */
void display_touch_readable(void);
/* Before each poll: stops the pointer's timer when nothing needs it (the finger up and any flick over), or starts it
 * again. next: lv_timer_handler's answer; returns the one to wait by. */
uint32_t display_touch_settle(uint32_t next);

/* Where the panel's refreshes fall, learnt from the pans that waited for one (the pan returns as a refresh begins).
 * Times in ms, CLOCK_MONOTONIC. Zeroed: nothing known. */
typedef struct {
	double edge; /* a refresh's start */
	int n;       /* pans in a row that agreed */
} display_vsync_t;
/* A pan took start to end: takes it in, and returns true when it may have landed on a refresh's start, too late for
 * it, so the old page is still on the panel. Also for any pan that returned at once while the refreshes are not known. */
bool display_vsync_pan(display_vsync_t *v, double start, double end);

/* Screen off: switches invalidation off (LVGL resumes the refresh timer on any
 * invalidation, so a changed label would otherwise render), pauses the display's
 * refresh timer and the pointer's read timer,
 * so nothing is drawn or read until display_wake. Target: backlight 0, then
 * FB_BLANK_POWERDOWN. Host: a black full-screen object on lv_layer_sys, one
 * refresh, then the pause. Does nothing when already asleep. */
void display_sleep(void);
/* Screen on. Target: stock's sequence: FBIOBLANK unblank, the first frame
 * panned, then the backlight (the level read at create, 50 if that was 0)
 * R1_WAKE_BL_MS (60 ms) after that; the unblank runs on a thread while the
 * first frame is drawn, and the frame's pan waits for it; no forced mode-set on a wake (one at
 * start-up only; R1_WAKE_FORCE=1 restores it on wakes); and
 * the touch node reopened so readings from the dark are gone. Host: the black
 * object removed. Both: timers resumed, the active screen invalidated. */
void display_wake(void);
bool display_is_asleep(void);
#define DISPLAY_DARK_ENV "R1_SCREEN_OFF" /* set by a re-execute while the screen is off */
/* display_create found R1_SCREEN_OFF=1 (a re-execute while the screen was off) and started asleep:
 * the panel never lit, display_wake lights it. */
bool display_start_dark(void);
/* After the last LVGL frame, for the seconds a shutdown takes: a thread of its own draws from now until the process ends
 * (or is replaced), so the screen moves while the UI thread closes things. draw gets a whole page, off screen, that
 * already holds the last frame but for what draw itself put there two calls ago, and the ms since the start; the page
 * then goes on the panel. It must not touch LVGL, and nothing may draw with LVGL after this. A wake whose backlight is
 * still to come is lit first, which is all that happens with a NULL draw. false when nothing is drawn (that, the host,
 * a framebuffer that cannot flip, the screen off): the last frame stays. Once per process. */
bool display_run_alone(void (*draw)(uint16_t *px, int32_t stride_px, uint32_t ms));
/* What every LVGL frame gets on its way to the panel (a calibration preview, R1_NIGHT_FLUSH), on n pixels in place: for
 * the colours draw is to use. */
void display_tint(uint16_t *px, int32_t n);
/* The same drawing, handed to a process of its own that goes on after koto has ended, through init's shutdown scripts
 * and unmounts, until init kills everything: for just before the power off or reboot. Its pid (to kill, when that
 * failed), or -1: nothing draws alone, or no process could be made and koto's thread goes on. */
int display_alone_outlive(void);

/* The backlight's range in the Control Panel and the display.brightness pref (sysfs takes 0-101;
 * 0 turns the backlight off, so the lowest step is 1). */
#define DISPLAY_BRIGHTNESS_MIN 1
#define DISPLAY_BRIGHTNESS_MAX 100
/* The pref's value as a level: a whole decimal number in [MIN, MAX] and nothing else; anything
 * else (NULL, "", "abc", "0", "101", "-5", " 40", "40x") is fallback. */
int display_brightness_parse(const char *pref, int fallback);
/* Clamps level to [MIN, MAX] and makes it the level display_wake lights. Written at once, unless
 * the screen is off or a wake's backlight is still to come (that write uses it); an unchanged
 * level writes nothing. Saving it is the caller's (system_set_brightness). */
void display_set_brightness(int level);
/* The panel's colour calibration (src/device/panelcal.h): written at start, after every wake's unblank
 * and at a commit, the last two in the dark: written while lit, the panel flashes. Off until called. available: an LG35583 panel whose pins can be driven
 * (false on the host and on ST7701S panels: the switch does nothing there). */
void display_set_panel_cal(bool on);
/* Red, green and blue strengths: only previewed in the rendered pixels (an approximation) until a commit or a wake. */
void display_set_panel_rgb(const int rgb[3]);
/* Writes what was set to the panel: a short blink of the backlight, and none when the panel has it already.
 * display_set_panel_cal does it itself. */
void display_commit_panel_cal(void);
/* The frames hold the preview: a picture copied from the screen would get it twice. */
bool display_previewing(void);
bool display_panel_cal_available(void);
/* The level now. Before any set: the level read at create (50 if that was 0), within [MIN, MAX]. */
int display_brightness(void);

#endif
