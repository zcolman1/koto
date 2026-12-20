#include "src/ui/scr_loading.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "src/core/lang.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/kit.h"
#include "src/ui/nav.h"
#include "src/ui/nighttint.h"
#include "src/ui/palette.h"
#include "src/ui/scr_dac.h"
#include "src/ui/style.h"
#include "src/ui/theme.h"
#include "src/ui/ui.h"

#define FRAME_MS 40 /* 25 fps: silky motion with minimal CPU load during background scan */
#define SILK_W 420
#define SILK_H 210
#define SILK_SAMPLES 72
#define SILK_STRANDS 8

typedef enum { PH_STARTING, PH_SCANNING, PH_COVERS, PH_READY } phase_t;

static struct {
	nav_screen_t scr;
	lv_obj_t *silk_img;
	lv_obj_t *count_lbl;
	lv_obj_t *detail_lbl;
	lv_obj_t *artist_lbl;
	lv_obj_t *album_lbl;
	lv_font_t digits;
	float next_sample, next_album;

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

	/* Wave buffer allocated on show and freed on hide. */
	uint16_t *silk_px;
	uint16_t last_bg_px;
	int prev_y0, prev_y1;
	float silk_env[SILK_SAMPLES + 1];
	lv_image_dsc_t silk_dsc;
} s;

static inline float clampf(float x, float lo, float hi) {
	return x < lo ? lo : x > hi ? hi : x;
}

static inline float smoothstep(float x) {
	x = clampf(x, 0.0f, 1.0f);
	return x * x * (3.0f - 2.0f * x);
}

static void free_buffers(void) {
	free(s.silk_px);
	s.silk_px = NULL;
}

static bool alloc_overtones(void) {
	if (s.silk_px) return true;
	s.silk_px = calloc(SILK_W * SILK_H, sizeof *s.silk_px);
	if (!s.silk_px) return false;
	s.last_bg_px = 0x1234; /* force full clear on first frame */
	s.prev_y0 = 0;
	s.prev_y1 = SILK_H - 1;
	for (int i = 0; i <= SILK_SAMPLES; i++) {
		float v = (float)i / (float)SILK_SAMPLES * 2.0f - 1.0f;
		s.silk_env[i] = expf(-4.3f * v * v);
	}
	s.silk_dsc = (lv_image_dsc_t){
		.header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565, .w = SILK_W, .h = SILK_H, .stride = SILK_W * 2},
		.data_size = SILK_W * SILK_H * 2,
		.data = (const uint8_t *)s.silk_px,
	};
	lv_image_set_src(s.silk_img, &s.silk_dsc);
	return true;
}

static inline void blend_px(uint16_t *dst, int r, int g, int b, int ia) {
	if (ia <= 1) return;
	if (ia >= 254) {
		*dst = (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
		return;
	}
	uint16_t p = *dst;
	int dr = ((p >> 11) & 0x1F) * 255 / 31;
	int dg = ((p >> 5) & 0x3F) * 255 / 63;
	int db = (p & 0x1F) * 255 / 31;
	int nr = dr + (((r - dr) * ia) >> 8);
	int ng = dg + (((g - dg) * ia) >> 8);
	int nb = db + (((b - db) * ia) >> 8);
	*dst = (uint16_t)(((nr & 0xF8) << 8) | ((ng & 0xFC) << 3) | (nb >> 3));
}

static void mix_rgb(uint32_t a, uint32_t b, float t, int out[3]) {
	int ar = (int)((a >> 16) & 0xFF), ag = (int)((a >> 8) & 0xFF), ab = (int)(a & 0xFF);
	int br = (int)((b >> 16) & 0xFF), bg = (int)((b >> 8) & 0xFF), bb = (int)(b & 0xFF);
	out[0] = ar + (int)((br - ar) * t);
	out[1] = ag + (int)((bg - ag) * t);
	out[2] = ab + (int)((bb - ab) * t);
}

static void fill_rows(int y0, int y1, uint16_t px) {
	if (y0 < 0) y0 = 0;
	if (y1 >= SILK_H) y1 = SILK_H - 1;
	if (y0 > y1) return;
	uint32_t pair = ((uint32_t)px << 16) | px;
	uint32_t *dst = (uint32_t *)&s.silk_px[y0 * SILK_W];
	size_t n = (size_t)(y1 - y0 + 1) * (SILK_W / 2);
	for (size_t i = 0; i < n; i++) dst[i] = pair;
}

static void render_overtones(float t, float wake, float settle, float ratio, bool cover_mode) {
	if (!alloc_overtones()) return;
	const palette_t *pal = palette_get(style_appearance(), style_accent());
	uint32_t bg_hex = pal->bg;
	uint32_t fg_hex = pal->text;
	uint32_t acc_hex = pal->accent;
	uint32_t fill_hex = pal->accent_fill;
	uint16_t bg_px = nighttint_px(bg_hex);

	if (bg_px != s.last_bg_px) {
		fill_rows(0, SILK_H - 1, bg_px);
		s.last_bg_px = bg_px;
	} else {
		fill_rows(s.prev_y0, s.prev_y1, bg_px);
	}

	float energy = (0.44f + 0.56f * wake) * (1.0f - 0.80f * settle);
	float theta = t * 1.18f;
	float ya[SILK_SAMPLES + 1], yb[SILK_SAMPLES + 1];
	const float cy = (float)SILK_H * 0.5f;
	for (int i = 0; i <= SILK_SAMPLES; i++) {
		float v = (float)i / (float)SILK_SAMPLES * 2.0f - 1.0f;
		float env = s.silk_env[i] * energy;
		ya[i] = cy + env * (76.0f * sinf(7.0f * v - theta) + 13.0f * cosf(12.0f * v + theta * 0.7f));
		yb[i] = cy + env * (54.0f * sinf(7.0f * v - theta + 2.3f) + 17.0f * cosf(11.0f * v + theta * 0.7f));
	}

	int split_x = cover_mode ? (int)(ratio * (float)SILK_W + 0.5f) : SILK_W;
	int min_y = SILK_H - 1, max_y = 0;
	const float seg_scale = (float)SILK_SAMPLES / (float)(SILK_W - 1);

	for (int j = 0; j < SILK_STRANDS; j++) {
		float k = (float)j / (float)(SILK_STRANDS - 1);
		bool edge = (j == 0 || j == SILK_STRANDS - 1);
		float half_w = edge ? 1.45f : 0.78f;

		int bright[3], dim[3];
		if (j == 0) mix_rgb(acc_hex, fg_hex, 0.38f, bright);
		else if (j == SILK_STRANDS - 1) mix_rgb(acc_hex, acc_hex, 0.0f, bright);
		else mix_rgb(bg_hex, fill_hex, 0.34f + k * 0.32f, bright);
		mix_rgb(bg_hex, fg_hex, edge ? 0.28f : 0.13f, dim);

		/* Precompute y and thickness per segment (72 segments instead of 420 sqrtf calls). */
		float ys[SILK_SAMPLES + 1], ry_seg[SILK_SAMPLES];
		for (int i = 0; i <= SILK_SAMPLES; i++) ys[i] = ya[i] + (yb[i] - ya[i]) * k;
		for (int i = 0; i < SILK_SAMPLES; i++) {
			float dy = (ys[i + 1] - ys[i]) * seg_scale;
			ry_seg[i] = half_w * sqrtf(1.0f + dy * dy);
		}

		for (int x = 0; x < SILK_W; x++) {
			float fx = (float)x * seg_scale;
			int i0 = (int)fx;
			if (i0 >= SILK_SAMPLES) i0 = SILK_SAMPLES - 1;
			float frac = fx - (float)i0;
			float y = ys[i0] + (ys[i0 + 1] - ys[i0]) * frac;
			float r_y = ry_seg[i0];
			int y0 = (int)floorf(y - r_y - 0.6f);
			int y1 = (int)ceilf(y + r_y + 0.6f);
			if (y0 < 0) y0 = 0;
			if (y1 >= SILK_H) y1 = SILK_H - 1;
			if (y0 < min_y) min_y = y0;
			if (y1 > max_y) max_y = y1;

			const int *col = x <= split_x ? bright : dim;
			float edge_r = r_y + 0.6f;
			for (int py = y0; py <= y1; py++) {
				float cov = edge_r - fabsf((float)py - y);
				if (cov <= 0.0f) continue;
				int ia = cov >= 1.0f ? 255 : (int)(cov * 255.0f);
				blend_px(&s.silk_px[py * SILK_W + x], col[0], col[1], col[2], ia);
			}
		}
	}
	s.prev_y0 = min_y;
	s.prev_y1 = max_y;
	lv_obj_invalidate(s.silk_img);
}

/* ---- typography & lifecycle ------------------------------------------------- */

/* Equal advances keep the leading digits still as the last ones change. */
static bool count_glyph(const lv_font_t *font, lv_font_glyph_dsc_t *glyph, uint32_t ch, uint32_t next) {
	if (!lock_regular_88.get_glyph_dsc(font, glyph, ch, next)) return false;
	if (ch >= '0' && ch <= '9') {
		glyph->ofs_x += (54 - (int)glyph->adv_w) / 2;
		glyph->adv_w = 54;
	}
	return true;
}

/* The clock's Inter digits include a thin space for grouping. */
static void fmt_count(size_t n, char *out, size_t cap) {
	if (n >= 10000000) snprintf(out, cap, "%zu", n);
	else if (n >= 1000000) snprintf(out, cap, "%zu %03zu %03zu", n / 1000000, (n / 1000) % 1000, n % 1000);
	else if (n >= 1000) snprintf(out, cap, "%zu %03zu", n / 1000, n % 1000);
	else snprintf(out, cap, "%zu", n);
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
		kit_label_set(s.artist_lbl, s.phase == PH_READY && ui_library() ? tr("Library ready") : "");
		kit_label_set(s.album_lbl, "");
	}
	/* Use the smaller display font only for numbers wider than the screen. */
	const lv_font_t *font = s.phase != PH_COVERS && s.files_found >= 10000000 ? type_display : &s.digits;
	if (lv_obj_get_style_text_font(s.count_lbl, 0) != font)
		lv_obj_set_style_text_font(s.count_lbl, font, 0);
	kit_label_set(s.count_lbl, num);
	kit_label_set(s.detail_lbl, detail);
	lv_obj_set_y(s.detail_lbl, num[0] ? 502 : 431);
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
	if (!s.running) return;
	/* Stay active until loading_hide, including the slide back to Home. */
	if (s.timer) {
		lv_timer_delete(s.timer);
		s.timer = NULL;
	}
	nav_set_home_stop(SCR_COUNT);
	nav_home();
	dac_bar_sync();
}

static void on_tick(lv_timer_t *tm) {
	(void)tm;
	if (!s.running || s.screen_off) return;
	float dt = (float)FRAME_MS / 1000.0f;
	s.t += dt;
	s.phase_age += dt;
	sample_scan();

	float target_ratio = s.phase == PH_READY ? 1.0f
		: (s.phase == PH_COVERS && s.covers_total > 0) ? clampf((float)s.covers_done / (float)s.covers_total, 0.0f, 1.0f)
		: 0.0f;
	s.ratio_shown += (target_ratio - s.ratio_shown) * 0.24f;

	if (s.phase == PH_READY && !s.preview && s.phase_age >= s.ready_hold) {
		finish_to_home();
		return;
	}

	float wake = s.phase == PH_STARTING ? smoothstep(s.phase_age / 1.2f) : 1.0f;
	float settle = s.phase == PH_READY ? smoothstep(s.phase_age / 0.9f) : 0.0f;
	render_overtones(s.t, wake, settle, s.ratio_shown, s.phase == PH_COVERS);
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
	s.phase_age = 0.0f;
	s.ratio_shown = 0.0f;
	s.ready_hold = 1.35f;

	nav_drop_forward();
	if (!s.preview) nav_set_home_stop(SCR_LOADING);
	dac_bar_sync(); /* hides status bar, Control Panel, mini player, Now Playing */
	refresh_copy();

	if (!s.timer) s.timer = lv_timer_create(on_tick, FRAME_MS, NULL);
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
	if (s.timer) {
		lv_timer_delete(s.timer);
		s.timer = NULL;
	}
	free_buffers();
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
		if (ev->added > 0 && ev->total > 0) {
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
		if (on) lv_timer_resume(s.timer);
		else lv_timer_pause(s.timer);
	}
}

static lv_obj_t *center_label(lv_obj_t *root, const lv_font_t *font, role_t role, int y) {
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

	s.silk_img = lv_image_create(root);
	lv_obj_set_size(s.silk_img, SILK_W, SILK_H);
	lv_obj_set_pos(s.silk_img, (480 - SILK_W) / 2, 168);
	lv_obj_remove_flag(s.silk_img, LV_OBJ_FLAG_CLICKABLE);

	s.digits = lock_regular_88;
	s.digits.get_glyph_dsc = count_glyph;
	s.digits.fallback = type_display; /* percent sign */
	s.count_lbl = center_label(root, &s.digits, ROLE_TEXT, 413);
	s.detail_lbl = center_label(root, type_label, ROLE_TEXT_DIM, 502);
	s.artist_lbl = center_label(root, type_button, ROLE_TEXT, 644);
	s.album_lbl = center_label(root, type_label, ROLE_TEXT_DIM, 681);

	nav_register(SCR_LOADING, &s.scr);
}
