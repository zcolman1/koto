#include "src/ui/focus.h"

#include <math.h>
#include <stdlib.h>

#include "src/ui/backdrop.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/nighttint.h"

enum { WIDTH = 480, HEIGHT = 800, ROWS = 54, RIPPLE_MS = 900 };

static float clamp(float x) {
	return x < 0 ? 0 : x > 1 ? 1 : x;
}

static float sq(float x) {
	return x * x;
}

static float ease_out(float x) {
	return 1 - sq(sq(1 - clamp(x)));
}

/* exp(-x) for the colour falloff. Interpolate a short table instead of
 * taking five exponentials at each of the 48 x 54 sample points. */
static float falloff(float x) {
	static float table[257];
	if (table[0] == 0) {
		for (int i = 0; i <= 256; i++) table[i] = expf(-i / 32.0f);
	}
	if (x >= 8) return 0;
	x *= 32;
	int i = (int)x;
	return table[i] + (table[i + 1] - table[i]) * (x - i);
}

/* Keep the relative hues and intensity of the original blue/teal lights.
 * Derive each light once per frame, including for custom accent hues. */
typedef struct {
	float ch[3];
} light_t;

static light_t light(int hue, float low, float high) {
	light_t colour;
	for (int k = 0; k < 3; k++) {
		int d = (hue - 120 * k + ACCENT_HUES) % ACCENT_HUES;
		int distance = d > 180 ? ACCENT_HUES - d : d;
		colour.ch[k] = low + (high - low) * clamp((120 - distance) / 60.0f);
	}
	return colour;
}

/* Short, overlapping waves in screen space. Each crest widens and fades
 * as it travels, leaving the phase of the drifting lights unchanged. */
typedef struct {
	float x, y, radius, width_inv, amplitude;
} wave_t;

static wave_t wave(const focus_touch_t *touch, uint32_t now) {
	float age = (float)(now - touch->start) / RIPPLE_MS;
	return (wave_t){
		.x = touch->point.x - WIDTH / 2, .y = touch->point.y,
		.radius = 330 * age * (1.5f - 0.5f * age),
		.width_inv = 1 / (38 + 56 * age),
		.amplitude = ease_out(6 * age) * sq(1 - age),
	};
}

/* Sample the moving field in its own coordinates, then use the same
 * upscaling and dithering as Now Playing. */
static void field(backdrop_small_t *small, float t, bool light_mode, uint16_t bg,
	const wave_t *waves, unsigned n_waves) {
	int hue = style_accent();
	light_t shadow = light(hue + 12, 4, 18), body = light(hue + 4, 6, 66);
	light_t left = light(hue + 25, 22, 66), right = light(hue - 45, 0, 69);
	light_t edge = light(hue - 17, 18, 44), glow = light(hue - 52, 0, 36);
	light_t highlight = light(hue, 30, 105);
	float angle = 0.19f * sinf(0.39f * t) - 0.14f;
	float c = cosf(angle), s = sinf(angle);
	float dx = 72 * sinf(t * 0.55f - 0.8f), dy = 47 * cosf(t * 0.63f) - 32;
	float strength = 0.32f + 0.68f * ease_out(t / 1.25f);
	float base[3] = {bg >> 11, (bg >> 5) & 63, bg & 31};

	for (int y = 0; y < ROWS; y++) {
		float screen_y = (y + 0.5f) * HEIGHT / ROWS;
		float py = screen_y - 290;
		for (int x = 0; x < BACKDROP_SMALL_W; x++) {
			float px = x * 10 + 5 - 240;
			float u = (c * px + s * py - dx) / 480;
			float v = (c * py - s * px - dy) / 640;
			float pulse = 0;
			for (unsigned i = 0; i < n_waves; i++) {
				const wave_t *w = &waves[i];
				float distance = sqrtf(sq(px - w->x) + sq(screen_y - w->y));
				float crest = (distance - w->radius) * w->width_inv;
				float weight = w->amplitude * falloff(sq(crest));
				v += 0.105f * weight * crest;
				pulse += weight;
			}
			float ridge = v - 0.17f * sinf(3.8f * u + 0.3f) + 0.21f * u + 0.09f;
			float band = falloff(10 * sq(ridge) + 1.8f * sq(u));
			float left_weight = falloff(4 * sq(u + 0.32f) + 7 * sq(v + 0.07f));
			float right_weight = falloff(6 * sq(u - 0.36f) + 8 * sq(v + 0.06f));
			float rim = falloff(130 * sq(ridge - 0.02f) + 2.8f * sq(u - 0.09f));
			float spot = falloff(14 * sq(u - 0.34f) + 15 * sq(v + 0.14f));
			float low = falloff(3.2f * sq(u + 0.42f) + 7 * sq(v - 0.74f));
			float rgb[3];
			for (int k = 0; k < 3; k++) {
				rgb[k] = shadow.ch[k] + left_weight * left.ch[k] + right_weight * right.ch[k]
					+ band * body.ch[k] + rim * edge.ch[k] + spot * glow.ch[k] + low * body.ch[k] * 1.5f + clamp(pulse) * highlight.ch[k];
			}
			float alpha = strength * (0.42f + 0.58f * clamp(1.1f - 1.5f * v));
			float gain = 1;
			if (light_mode) {
				/* Tint the paper with a bright hue. Let the light's intensity
				 * control saturation so shadows fade to paper instead of grey. */
				float peak = fmaxf(rgb[0], fmaxf(rgb[1], rgb[2]));
				gain = 255 / peak;
				float tint = 0.10f + peak * 0.004f;
				if (tint > 0.64f) tint = 0.64f + 0.10f * (tint - 0.64f) / (tint - 0.54f);
				/* Keep a lighter crest as the band and touch waves pass. */
				alpha *= tint * (1 - 0.17f * rim) * (1 - 0.35f * clamp(pulse));
			} else {
				/* Roll off bright greens and yellows to keep white type legible. */
				float luma = 0.213f * rgb[0] + 0.715f * rgb[1] + 0.072f * rgb[2];
				if (luma > 110) {
					float excess = luma - 110;
					gain = (110 + 34 * excess / (34 + excess)) / luma;
				}
				alpha *= 0.94f;
			}
			for (int k = 0; k < 3; k++) {
				float val = clamp(rgb[k] * gain / 255) * (k == 1 ? 63 : 31);
				small->c[k][y * BACKDROP_SMALL_W + x] = (uint16_t)(64 * (base[k] + (val - base[k]) * alpha) + 0.5f);
			}
		}
	}
}

/* The name's letters, Outfit Light at 256 px: where the ink of each starts, set a little closer than the font's own spacing
 * so that they all but join, and when it is written. */
enum { NAME_X = (WIDTH - FOCUS_NAME_W) / 2, NAME_Y = FOCUS_BASELINE - FOCUS_NAME_RISE, SOFT = 14, WRITE_END = 255 + SOFT };
static const struct {
	char ch;
	uint8_t from, to;
	short x;
} letters[] = {{'k', 0, 92, 0}, {'o', 74, 150, 101}, {'t', 136, 194, 227}, {'o', 180, 255, 307}};

static int along(int from, int to, int at, int len) {
	return from + (to - from) * LV_CLAMP(0, at, len) / len;
}

/* When the pen passes pixel x, y of a w x h letter, 0 to 1000 of its own time: k is its stem down, then its arm in and its
 * leg out; t its stem down, then its bar across; o once round from the top, left first. */
static int pen(char ch, int x, int y, int w, int h) {
	if (ch == 'k') {
		int stem = 18, arm = 61, waist = 118;
		if (x < stem) return along(0, 430, y, h);
		return y < waist ? along(430, 700, y - arm, waist - arm) : along(700, 1000, y - waist, h - waist);
	}
	if (ch == 't') {
		bool stem = x >= 30 && x < 49;
		return stem ? along(0, 620, y, h) : along(560, 1000, x, w);
	}
	float turn = atan2f(w * 0.5f - x, h * 0.5f - y) / (2 * (float)M_PI);
	return (int)(1000 * (turn < 0 ? turn + 1 : turn));
}

static void make_name(focus_t *f) {
	enum { N = FOCUS_NAME_W * FOCUS_NAME_H };
	f->ink = calloc(2, N);
	if (!f->ink) return;
	f->when = f->ink + N;
	for (size_t i = 0; i < sizeof letters / sizeof *letters; i++) {
		lv_font_glyph_dsc_t g;
		if (!lv_font_get_glyph_dsc(&koto_light_256, &g, letters[i].ch, 0)) continue;
		lv_draw_buf_t *buf = lv_draw_buf_create(g.box_w, g.box_h, LV_COLOR_FORMAT_A8, LV_STRIDE_AUTO);
		if (!buf) continue;
		if (lv_font_get_glyph_bitmap(&g, buf)) {
			int top = FOCUS_NAME_RISE - g.ofs_y - g.box_h;
			for (int y = 0; y < g.box_h; y++) {
				if (top + y < 0 || top + y >= FOCUS_NAME_H) continue;
				for (int x = 0; x < g.box_w && letters[i].x + x < FOCUS_NAME_W; x++) {
					int a = buf->data[y * buf->header.stride + x], at = (top + y) * FOCUS_NAME_W + letters[i].x + x;
					if (a <= f->ink[at]) continue; /* where two letters touch, the fuller one */
					f->ink[at] = a;
					f->when[at] = along(letters[i].from, letters[i].to, pen(letters[i].ch, x, y, g.box_w, g.box_h), 1000);
				}
			}
		}
		lv_draw_buf_destroy(buf);
	}
}

/* The name as far as it is written at t seconds, into the backdrop's pixels. */
static void draw_name(focus_t *f, uint16_t *px, float t) {
	float p = clamp((t - 0.25f) / 1.9f);
	int pen_at = (int)(WRITE_END * (0.35f * p + 0.65f * p * p * (3 - 2 * p)));
	uint16_t ink = lv_color_to_u16(lv_color_hex(style_rgb(ROLE_TEXT)));
	uint32_t to = (ink | (uint32_t)ink << 16) & 0x07e0f81f;
	for (int y = 0; y < FOCUS_NAME_H; y++) {
		const uint8_t *a = f->ink + y * FOCUS_NAME_W, *when = f->when + y * FOCUS_NAME_W;
		uint16_t *dst = px + (NAME_Y + y) * WIDTH + NAME_X;
		for (int x = 0; x < FOCUS_NAME_W; x++) {
			if (!a[x] || when[x] >= pen_at) continue;
			int behind = pen_at - when[x];
			uint32_t mix = (behind >= SOFT ? a[x] : a[x] * behind / SOFT) + 4;
			mix >>= 3; /* of 32: the three channels at once */
			uint32_t d = (dst[x] | (uint32_t)dst[x] << 16) & 0x07e0f81f;
			d = (d + ((to - d) * mix >> 5)) & 0x07e0f81f;
			dst[x] = (uint16_t)(d | d >> 16);
		}
	}
}

static void backdrop(focus_t *f, float t) {
	wave_t waves[FOCUS_TOUCHES];
	for (unsigned i = 0; i < f->n_touches; i++) waves[i] = wave(&f->touches[i], f->elapsed);
	backdrop_small_t small;
	uint16_t *px = (uint16_t *)f->dsc.data;
	field(&small, t, style_appearance() == APPEARANCE_LIGHT, lv_color_to_u16(lv_color_hex(style_rgb(f->bg))), waves, f->n_touches);
	backdrop_upscale_finish(&small, ROWS, px, HEIGHT, 0, HEIGHT, NULL);
	if (f->ink) draw_name(f, px, t);
	nighttint_buf(px, WIDTH, WIDTH, HEIGHT);
	lv_obj_invalidate(f->image);
}

static void press(lv_event_t *e) {
	focus_t *f = lv_event_get_user_data(e);
	lv_point_t point = {WIDTH / 2, HEIGHT / 3};
	lv_indev_t *in = lv_event_get_indev(e);
	if (in) {
		lv_area_t bounds;
		lv_obj_get_coords(f->image, &bounds);
		lv_indev_get_point(in, &point);
		point.x -= bounds.x1;
		point.y -= bounds.y1;
	}
	if (f->n_touches == FOCUS_TOUCHES) f->n_touches--;
	for (unsigned i = f->n_touches; i > 0; i--) f->touches[i] = f->touches[i - 1];
	f->touches[0] = (focus_touch_t){.point = point, .start = f->elapsed};
	f->n_touches++;
}

void focus_create(focus_t *f, lv_obj_t *parent, role_t bg, bool wordmark) {
	*f = (focus_t){.image = lv_image_create(parent), .bg = bg, .wordmark = wordmark};
	lv_obj_set_width(f->image, WIDTH);
	lv_obj_add_flag(f->image, LV_OBJ_FLAG_HIDDEN);
	if (!wordmark) return;
	lv_obj_add_flag(f->image, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(f->image, press, LV_EVENT_PRESSED, f);
}

void focus_resume(focus_t *f) {
	f->last_tick = lv_tick_get();
}

void focus_draw(focus_t *f) {
	uint32_t now = lv_tick_get();
	if (!f->active) {
		f->active = true;
		f->elapsed = 0;
		f->n_touches = 0;
		f->last_tick = now;
		uint16_t *pixels = malloc(WIDTH * HEIGHT * sizeof *pixels);
		if (pixels) {
			f->dsc = (lv_image_dsc_t){
				.header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565,
					.w = WIDTH, .h = HEIGHT, .stride = WIDTH * 2},
				.data_size = WIDTH * HEIGHT * 2, .data = (const uint8_t *)pixels,
			};
			lv_image_set_src(f->image, &f->dsc);
			lv_obj_remove_flag(f->image, LV_OBJ_FLAG_HIDDEN);
			if (f->wordmark) make_name(f);
		}
	}
	f->elapsed += now - f->last_tick;
	f->last_tick = now;
	while (f->n_touches && f->elapsed - f->touches[f->n_touches - 1].start >= RIPPLE_MS) f->n_touches--;
	float age = f->elapsed * 0.001f;
	if (f->dsc.data) backdrop(f, age);
}

void focus_free(focus_t *f) {
	lv_obj_add_flag(f->image, LV_OBJ_FLAG_HIDDEN);
	free((void *)f->dsc.data);
	f->dsc.data = NULL;
	free(f->ink); /* and when, in it */
	f->ink = f->when = NULL;
	f->active = false;
}
