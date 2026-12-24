#include "src/ui/scr_loading.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "src/core/lang.h"
#include "src/ui/focus.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/kit.h"
#include "src/ui/nav.h"
#include "src/ui/scr_dac.h"
#include "src/ui/style.h"
#include "src/ui/theme.h"
#include "src/ui/ui.h"

/* As the welcome: the count standing where the greeting stood, a line over it and one under; then the track. */
enum { BASELINE = 412, TRACK_W = 292, TRACK_X = (480 - TRACK_W) / 2, TRACK_Y = BASELINE + 88, TRACK_H = 5, DIGIT_W = 68, DIGIT_H = 75, SPACE_W = 20,
	LEAVE_W = 312, LEAVE_H = 52 };
#define LEAVE_AFTER 5.0f /* s of covers before the way out shows: a small library is ready by then */

typedef enum { PH_STARTING, PH_SCANNING, PH_COVERS, PH_READY } phase_t;

static struct {
	nav_screen_t scr;
	focus_t focus;
	lv_obj_t *track, *fill;
	lv_obj_t *count_lbl;
	lv_obj_t *detail_lbl, *ready_lbl;
	lv_obj_t *artist_lbl;
	lv_obj_t *album_lbl;
	lv_obj_t *leave_btn; /* while the covers are made: everything else is in the library by then */
	lv_font_t digits, total; /* the count as it runs, and once it is done */
	float next_sample, next_album;
	uint32_t last_tick; /* lv_tick's, at the last frame */

	lv_timer_t *timer;
	phase_t phase;
	bool running;
	bool preview;
	bool screen_off;
	bool covers_seen;

	size_t files_found;
	size_t covers_done;
	size_t covers_total;

	float t;
	float phase_age;
	float ready_hold;
	float ratio_shown;
} s;

static inline float clampf(float x, float lo, float hi) {
	return x < lo ? lo : x > hi ? hi : x;
}

/* ---- typography & lifecycle ------------------------------------------------- */

/* The thin space between thousands is the font's own space, narrower. */
static bool total_glyph(const lv_font_t *font, lv_font_glyph_dsc_t *glyph, uint32_t ch, uint32_t next) {
	bool thin = ch == 0x2009;
	if (!scan_semibold_104.get_glyph_dsc(font, glyph, thin ? ' ' : ch, next)) return false;
	if (thin) glyph->adv_w = SPACE_W;
	return true;
}

/* Equal advances keep the leading digits still as the last ones change. */
static bool count_glyph(const lv_font_t *font, lv_font_glyph_dsc_t *glyph, uint32_t ch, uint32_t next) {
	if (!total_glyph(font, glyph, ch, next)) return false;
	if (ch >= '0' && ch <= '9') {
		glyph->ofs_x += (DIGIT_W - (int)glyph->adv_w) / 2;
		glyph->adv_w = DIGIT_W;
	}
	return true;
}

/* The count font has a thin space for grouping. */
static void fmt_count(size_t n, char *out, size_t cap) {
	if (n >= 10000000) snprintf(out, cap, "%zu", n);
	else if (n >= 1000000) snprintf(out, cap, "%zu %03zu %03zu", n / 1000000, (n / 1000) % 1000, n % 1000);
	else if (n >= 1000) snprintf(out, cap, "%zu %03zu", n / 1000, n % 1000);
	else snprintf(out, cap, "%zu", n);
}

static void show_leave(void) {
	bool on = s.phase == PH_COVERS && !s.preview && s.phase_age >= LEAVE_AFTER;
	if (on == !lv_obj_has_flag(s.leave_btn, LV_OBJ_FLAG_HIDDEN)) return;
	if (on) lv_obj_fade_in(s.leave_btn, 600, 0);
	lv_obj_set_flag(s.leave_btn, LV_OBJ_FLAG_HIDDEN, !on);
}

static void refresh_copy(void) {
	char num[32] = "";
	const char *detail;
	if (s.phase == PH_COVERS) {
		unsigned percent = (unsigned)((uint64_t)s.covers_done * 100 / s.covers_total);
		snprintf(num, sizeof num, "%u%%", percent);
		detail = tr("Preparing album covers");
	} else if (s.files_found) {
		fmt_count(s.files_found, num, sizeof num);
		detail = s.phase == PH_READY ? trn("file scanned", "files scanned", (long)s.files_found)
									: trn("file found", "files found", (long)s.files_found);
	} else if (s.phase == PH_READY) {
		detail = ui_library() ? tr("No files found") : tr("No SD card inserted");
	} else {
		detail = tr("Preparing your library");
	}
	if (!num[0] || s.phase == PH_READY) {
		kit_label_set(s.artist_lbl, "");
		kit_label_set(s.album_lbl, "");
	}
	bool ready = s.phase == PH_READY && ui_library();
	lv_obj_set_flag(s.ready_lbl, LV_OBJ_FLAG_HIDDEN, !ready);
	/* Use the smaller fonts only for numbers wider than the screen. */
	const lv_font_t *font = s.phase == PH_READY ? &s.total : &s.digits;
	if (s.phase != PH_COVERS && s.files_found >= 1000000)
		font = s.files_found >= 10000000 ? type_display : &count_regular_88;
	if (lv_obj_get_style_text_font(s.count_lbl, 0) != font)
		lv_obj_set_style_text_font(s.count_lbl, font, 0);
	kit_label_set(s.count_lbl, num);
	kit_label_set(s.detail_lbl, detail);
	lv_obj_set_y(s.count_lbl, BASELINE - (font->line_height - font->base_line));
	/* Over the digits, or straight over the line that has none. */
	lv_obj_set_y(s.ready_lbl, BASELINE - (num[0] ? DIGIT_H + 26 : 0) - lv_font_get_line_height(type_body));
	lv_obj_set_flag(s.track, LV_OBJ_FLAG_HIDDEN, !num[0]);
	lv_obj_set_flag(s.fill, LV_OBJ_FLAG_HIDDEN, !num[0]);
	show_leave();
}

/* Read actual progress between commits. Give each discovery time to be read,
 * even when many albums are processed in a single frame. */
static void sample_scan(void) {
	if (s.t < s.next_sample || (s.phase != PH_SCANNING && s.phase != PH_COVERS)) return;
	s.next_sample = s.t + 0.12f;
	lib_scan_preview_t latest = library_scan_preview(ui_library());
	if (s.phase == PH_SCANNING && latest.files > s.files_found) {
		s.files_found = latest.files;
		refresh_copy();
	}
	if (!latest.files || s.t < s.next_album || (!latest.artist[0] && !latest.album[0])) return;
	if (kit_label_is(s.artist_lbl, latest.artist) && kit_label_is(s.album_lbl, latest.album)) return;
	kit_label_set(s.artist_lbl, latest.artist);
	kit_label_set(s.album_lbl, latest.album);
	s.next_album = s.t + 2.5f;
}

static void finish_to_home(void) {
	if (!s.running || !s.timer) return; /* already on the way: a tap as the scan ends, a second tap */
	/* Stay active until loading_hide, including the slide back to Home. */
	lv_timer_delete(s.timer);
	s.timer = NULL;
	nav_set_home_stop(SCR_COUNT);
	nav_home();
	dac_bar_sync();
}

/* The scan goes on: Home shows its covers' count (ui.c's pill), and a later scan makes any that a restart left out. */
static void on_leave(lv_event_t *e) {
	(void)e;
	finish_to_home();
}

static void on_tick(lv_timer_t *tm) {
	(void)tm;
	if (!s.running || s.screen_off) return;
	uint32_t now = lv_tick_get(), ms = LV_MIN(now - s.last_tick, 100u);
	float dt = (float)ms / 1000.0f;
	s.last_tick = now;
	s.t += dt;
	s.phase_age += dt;
	sample_scan();
	show_leave();

	float target_ratio = s.phase == PH_READY ? 1.0f
		: (s.phase == PH_COVERS && s.covers_total > 0) ? clampf((float)s.covers_done / (float)s.covers_total, 0.0f, 1.0f)
		: 0.0f;
	s.ratio_shown += (target_ratio - s.ratio_shown) * 0.2f;

	if (s.phase == PH_READY && !s.preview && s.phase_age >= s.ready_hold) {
		finish_to_home();
		return;
	}

	focus_draw(&s.focus);
	/* Discovery has no total. Only the cover pass can fill the track by percentage. */
	int w = TRACK_W, x = TRACK_X;
	if (s.phase == PH_SCANNING) {
		w = TRACK_W / 4;
		x += (int)((TRACK_W - w) * (0.5f - 0.5f * cosf(s.t * 3.6f)));
	} else if (s.phase == PH_COVERS) {
		w = TRACK_H + (int)((TRACK_W - TRACK_H) * s.ratio_shown);
	}
	lv_obj_set_width(s.fill, w);
	lv_obj_set_x(s.fill, x);
}

/* ---- nav hooks & public API ------------------------------------------------- */

static void loading_show(intptr_t arg, int32_t scroll_y) {
	(void)scroll_y;
	s.preview = arg != 0;
	s.running = true;
	s.phase = PH_STARTING;
	s.covers_seen = false;
	s.next_sample = s.next_album = 0;
	s.files_found = 0;
	s.covers_done = 0;
	s.covers_total = 0;
	s.t = 0.0f;
	s.last_tick = lv_tick_get();
	s.phase_age = 0.0f;
	s.ratio_shown = 0.0f;
	s.ready_hold = 1.35f;

	nav_drop_forward();
	if (!s.preview) nav_set_home_stop(SCR_LOADING);
	dac_bar_sync(); /* hides status bar, Control Panel, mini player, Now Playing */
	refresh_copy();

	if (!s.timer) s.timer = lv_timer_create(on_tick, FOCUS_FRAME_MS, NULL);
	on_tick(NULL);

	if (!s.preview) {
		const ui_actions_t *a = ui_actions();
		if (a && a->setup_loading) a->setup_loading(true);
		if (!ui_library()) {
			s.phase = PH_READY;
			s.phase_age = 0.0f;
			s.ready_hold = 0.9f;
			refresh_copy();
		} else if (!ui_scanning()) {
			if (!a || !a->rescan || !a->rescan()) {
				s.phase = PH_READY;
				s.phase_age = 0.0f;
				s.ready_hold = 1.35f;
				kit_label_set(s.detail_lbl, tr("Cannot start the library scan"));
			}
		} else {
			s.phase = PH_SCANNING;
			s.phase_age = 0.0f;
			refresh_copy();
		}
	}
}

static void loading_hide(void) {
	s.running = false;
	if (!s.preview && s.phase == PH_COVERS && ui_scanning()) ui_cover_progress(s.covers_done, s.covers_total);
	if (s.timer) {
		lv_timer_delete(s.timer);
		s.timer = NULL;
	}
	focus_free(&s.focus);
	dac_bar_sync();
	const ui_actions_t *a = ui_actions();
	if (!s.preview && a && a->setup_loading) a->setup_loading(false);
}

static bool loading_up(void) {
	return !s.preview; /* locked during first-run setup; back works when opened for preview */
}

static int32_t loading_scroll_y(void) {
	return 0;
}

bool loading_running(void) {
	return s.running;
}

void loading_library_event(const lib_event_t *ev) {
	if (!s.running || !ev) return;
	switch (ev->type) {
	case LIB_SCAN_STARTED:
		s.phase = PH_SCANNING;
		s.phase_age = 0.0f;
		s.covers_seen = false;
		s.next_sample = s.next_album = 0;
		s.files_found = 0;
		s.covers_done = 0;
		s.covers_total = 0;
		refresh_copy();
		break;
	case LIB_SCAN_PROGRESS:
		if (s.phase != PH_SCANNING) {
			s.phase = PH_SCANNING;
			s.phase_age = 0.0f;
		}
		if (ev->files > s.files_found) s.files_found = ev->files;
		refresh_copy();
		break;
	case LIB_COVERS_PROGRESS:
	case LIB_COVERS_DONE:
		/* The library is usable from the start of this pass, even if no cover is made. */
		if (ev->total > 0) {
			if (!s.covers_seen) {
				s.covers_seen = true;
				s.phase = PH_COVERS;
				s.phase_age = 0.0f;
			}
			s.covers_done = ev->files;
			s.covers_total = ev->total;
			refresh_copy();
		}
		break;
	case LIB_SCAN_DONE:
		s.files_found = ev->files;
		s.phase = PH_READY;
		s.phase_age = 0.0f;
		s.ready_hold = ev->files > 0 ? 1.35f : 0.75f;
		refresh_copy();
		break;
	case LIB_SCAN_FAILED:
		if (!s.preview) finish_to_home();
		break;
	}
}

void loading_screen(bool on) {
	s.screen_off = !on;
	if (s.timer) {
		if (on) {
			focus_resume(&s.focus);
			lv_timer_resume(s.timer);
		} else lv_timer_pause(s.timer);
	}
}

static lv_obj_t *line_label(lv_obj_t *root, const lv_font_t *font, role_t role, int y) {
	lv_obj_t *label = kit_label(root, font, role, 480 - 2 * KIT_MARGIN);
	lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_set_pos(label, KIT_MARGIN, y);
	return label;
}

void loading_create(void) {
	lv_obj_t *root = nav_make_root();
	lv_obj_set_pos(root, 0, 0);
	lv_obj_set_size(root, 480, 800);
	s.scr = (nav_screen_t){
		.root = root,
		.show = loading_show,
		.scroll_y = loading_scroll_y,
		.up = loading_up,
		.hide = loading_hide,
		.no_swipe_back = true,
		.fullscreen = true,
	};
	style_bg(root, ROLE_BG);

	focus_create(&s.focus, root, ROLE_BG, false);
	s.track = lv_obj_create(root);
	s.fill = lv_obj_create(root);
	for (int i = 0; i < 2; i++) {
		lv_obj_t *bar = i ? s.fill : s.track;
		lv_obj_remove_style_all(bar);
		lv_obj_remove_flag(bar, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
		lv_obj_set_size(bar, TRACK_W, TRACK_H);
		lv_obj_set_pos(bar, TRACK_X, TRACK_Y);
		lv_obj_set_style_radius(bar, LV_RADIUS_CIRCLE, 0);
		style_bg(bar, ROLE_TEXT);
	}
	lv_obj_set_style_bg_opa(s.track, 56, 0);

	s.digits = scan_semibold_104;
	s.digits.get_glyph_dsc = count_glyph;
	s.total = scan_semibold_104;
	s.total.get_glyph_dsc = total_glyph;
	s.count_lbl = line_label(root, &s.digits, ROLE_TEXT, 0);
	s.detail_lbl = line_label(root, type_body, ROLE_TEXT, BASELINE + 24);
	s.ready_lbl = line_label(root, type_body, ROLE_TEXT, 0);
	lv_label_set_text(s.ready_lbl, tr("Library ready"));
	s.artist_lbl = line_label(root, type_button, ROLE_TEXT, TRACK_Y + 34);
	s.album_lbl = line_label(root, type_label, ROLE_TEXT, TRACK_Y + 70);
	lv_obj_set_style_text_opa(s.album_lbl, FOCUS_SOFT_OPA, 0);

	s.leave_btn = kit_button(root, KIT_BUTTON_SECONDARY, NULL, tr("Continue in background"), (480 - LEAVE_W) / 2,
		800 - KIT_MARGIN - (KIT_BUTTON_H + LEAVE_H) / 2, LEAVE_W, on_leave, NULL);
	/* A small pill, its middle where the setup's buttons have theirs; it takes a finger as they do. */
	lv_obj_set_height(s.leave_btn, LEAVE_H);
	lv_obj_set_style_radius(s.leave_btn, LV_RADIUS_CIRCLE, 0);
	lv_obj_set_ext_click_area(s.leave_btn, (KIT_BUTTON_H - LEAVE_H) / 2);
	lv_obj_set_style_text_font(kit_button_label(s.leave_btn), type_label, 0);
	/* Clear, as the track is: the light shows through, and waiting stays the page's first offer. */
	style_pressable(s.leave_btn, ROLE_TEXT, ROLE_TEXT);
	lv_obj_set_style_bg_opa(s.leave_btn, 30, 0);
	lv_obj_set_style_bg_opa(s.leave_btn, 64, LV_STATE_PRESSED);
	lv_obj_add_flag(s.leave_btn, LV_OBJ_FLAG_HIDDEN);

	nav_register(SCR_LOADING, &s.scr);
}
