#include "src/ui/eqtape.h"

#include <math.h>
#include <stdio.h>

#include "src/ui/style.h"
#include "src/ui/theme.h"
#include "src/ui/touch.h"

#define SLOP 8     /* across: a drag; as much down or up first: not one, until the lift */
#define SLIDE_MS 140
#define LABEL_Y 6
#define TICK_Y 34
#define TICK_MINOR 10
#define TICK_MID 16
#define TICK_MAJOR 24
#define NEEDLE_W 4
#define NEEDLE_OVER 4 /* past the longest tick, above and below */
#define BAR_H 4       /* from 0 dB to the needle, under the ticks */
#define BAR_GAP 8
#define BAR_SIDE 20   /* it stops this far from the sides */
#define EDGE 90       /* the ticks fade out over this at the sides */

/* ---- the scales -------------------------------------------------------------- */

static bool is_log(eqtape_scale_t s) {
	return s == EQTAPE_HZ || s == EQTAPE_Q;
}

int eqtape_lo(eqtape_scale_t s) {
	return s == EQTAPE_HZ ? 20 : s == EQTAPE_Q ? 10 : -120;
}

int eqtape_hi(eqtape_scale_t s) {
	return s == EQTAPE_HZ ? 20000 : s == EQTAPE_Q ? 1000 : 120;
}

/* A log scale's step is 1 below 100, then 2, 5 and 10 from 100, 200 and 500, and ten times as much each decade up. */
int eqtape_step(eqtape_scale_t s, int v) {
	if (s == EQTAPE_HALF_DB) return 5;
	if (!is_log(s)) return 1;
	int decade = 100, step = 1;
	while (v >= 10 * decade) {
		decade *= 10;
		step *= 10;
	}
	return v < decade ? 1 : v < 2 * decade ? 2 * step : v < 5 * decade ? 5 * step : 10 * step;
}

static int clampi(int v, int lo, int hi) {
	return v < lo ? lo : v > hi ? hi : v;
}

/* a / b rounded down. */
static int floor_div(int a, int b) {
	return a / b - (a % b < 0);
}

int eqtape_move(eqtape_scale_t s, int v, int n) {
	for (; n > 0; n--) {
		int step = eqtape_step(s, v);
		v = (floor_div(v, step) + 1) * step;
	}
	for (; n < 0; n++) {
		int step = eqtape_step(s, v - 1); /* the step below a boundary */
		v = -(floor_div(-v, step) + 1) * step;
	}
	return clampi(v, eqtape_lo(s), eqtape_hi(s));
}

int32_t eqtape_x(eqtape_scale_t s, int v) {
	if (!is_log(s)) return (v - eqtape_lo(s)) * EQTAPE_DB / 10;
	return (int32_t)lround(log2((double)v / eqtape_lo(s)) * EQTAPE_OCTAVE);
}

int eqtape_at(eqtape_scale_t s, int32_t x) {
	double v = is_log(s) ? eqtape_lo(s) * exp2((double)x / EQTAPE_OCTAVE) : eqtape_lo(s) + x * 10.0 / EQTAPE_DB;
	int step = eqtape_step(s, (int)v);
	return clampi((int)lround(v / step) * step, eqtape_lo(s), eqtape_hi(s));
}

int32_t eqtape_drag(eqtape_scale_t s, int32_t pos, int32_t move, eqtape_hold_t *hold) {
	int32_t zero = is_log(s) ? -1 : eqtape_x(s, 0), to = pos + move;
	if (!hold->on && zero >= 0 && ((pos < zero && to >= zero) || (pos > zero && to <= zero))) {
		*hold = (eqtape_hold_t){.on = true};
		pos = zero;
		move = to - zero;
	}
	if (hold->on) {
		hold->in += move;
		if (LV_ABS(hold->in) < EQTAPE_HOLD) return pos;
		hold->on = false;
		move = hold->in - (hold->in > 0 ? EQTAPE_HOLD : -EQTAPE_HOLD);
	}
	return LV_CLAMP(0, pos + move, eqtape_x(s, eqtape_hi(s)));
}

/* ---- the tape ----------------------------------------------------------------- */

static struct {
	lv_obj_t *box;
	eqtape_scale_t scale;
	int v;
	int32_t pos; /* the place under the needle */
	enum { UP, PRESSED, SLIDING, DEAD } touch;
	int32_t x0, y0, last; /* the press; the reading before */
	eqtape_hold_t hold;
	int from;             /* what the place the drag began at reads as: a value between two steps holds until the needle is on one */
	void (*changed)(int v);
} t;

static void set_pos(void *var, int32_t pos) {
	(void)var;
	t.pos = pos;
	lv_obj_invalidate(t.box);
}

static void slide_to(int32_t pos) {
	lv_anim_delete(&t, set_pos);
	if (pos == t.pos) return;
	lv_anim_t a;
	lv_anim_init(&a);
	lv_anim_set_var(&a, &t);
	lv_anim_set_exec_cb(&a, set_pos);
	lv_anim_set_values(&a, t.pos, pos);
	lv_anim_set_duration(&a, SLIDE_MS);
	lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
	lv_anim_start(&a);
}

typedef struct {
	lv_layer_t *layer;
	lv_area_t at;
	int32_t w, mid; /* the needle's x */
	lv_draw_rect_dsc_t tick;
	lv_draw_label_dsc_t label;
} draw_t;

/* A mark at place x, faded towards the sides; name: a major one's. */
static void mark(draw_t *d, int32_t x, int32_t h, const char *name) {
	int32_t dx = x - t.pos, edge = d->w / 2 - LV_ABS(dx);
	if (edge <= 0) return;
	lv_opa_t opa = edge >= EDGE ? LV_OPA_COVER : (lv_opa_t)(edge * 255 / EDGE);
	d->tick.bg_opa = name ? opa : opa / 2;
	int32_t left = d->mid + dx - 1, y = d->at.y1 + TICK_Y + TICK_MAJOR - h;
	lv_area_t a = {left, y, left + 1, y + h - 1};
	lv_draw_rect(d->layer, &d->tick, &a);
	if (!name) return;
	d->label.opa = opa;
	d->label.text = name;
	lv_area_t l = {left - 40, d->at.y1 + LABEL_Y, left + 41, d->at.y1 + LABEL_Y + lv_font_get_line_height(type_caption) - 1};
	lv_draw_label(d->layer, &d->label, &l);
}

/* A mark each half dB, or each 0.2 dB with the halves left out, a dB's named. */
static void draw_gain(draw_t *d) {
	int by = t.scale == EQTAPE_HALF_DB ? 5 : 2, reach = d->w * 10 / (2 * EQTAPE_DB), v0 = eqtape_lo(t.scale) + t.pos * 10 / EQTAPE_DB;
	for (int v = floor_div(v0 - reach, by) * by; v <= v0 + reach; v += by) {
		if (v < eqtape_lo(t.scale) || v > eqtape_hi(t.scale)) continue;
		char name[16];
		snprintf(name, sizeof name, "%s%d", v < 0 ? "\xe2\x88\x92" : v ? "+" : "", LV_ABS(v) / 10);
		mark(d, eqtape_x(t.scale, v), v % 10 ? by == 5 ? TICK_MID : TICK_MINOR : TICK_MAJOR, v % 10 ? NULL : name);
	}
}

/* A decade's marks: 1, 2 and 5 named, the other whole ones taller, and between them tenths, fifths and halves. */
static void draw_log(draw_t *d) {
	int lo = eqtape_lo(t.scale), hi = eqtape_hi(t.scale);
	for (int unit = 10; unit <= hi; unit *= 10)
		for (int m = 10; m < 100; m += m < 20 ? 1 : m < 50 ? 2 : 5) {
			int v = unit * m / 10;
			if (v * 10 != unit * m || v < lo || v > hi) continue;
			bool major = m == 10 || m == 20 || m == 50;
			char name[16];
			if (t.scale == EQTAPE_Q) snprintf(name, sizeof name, v < 100 ? "0.%d" : "%d", v < 100 ? v / 10 : v / 100);
			else snprintf(name, sizeof name, v < 1000 ? "%d" : "%dk", v < 1000 ? v : v / 1000);
			mark(d, eqtape_x(t.scale, v), major ? TICK_MAJOR : m % 10 ? TICK_MINOR : TICK_MID, major ? name : NULL);
		}
}

static void on_draw(lv_event_t *e) {
	draw_t d = {.layer = lv_event_get_layer(e)};
	lv_obj_get_coords(t.box, &d.at);
	d.w = lv_area_get_width(&d.at);
	d.mid = d.at.x1 + d.w / 2;
	lv_draw_rect_dsc_init(&d.tick);
	d.tick.bg_color = lv_obj_get_style_text_color(t.box, 0);
	lv_draw_label_dsc_init(&d.label);
	d.label.font = type_caption;
	d.label.color = d.tick.bg_color;
	d.label.align = LV_TEXT_ALIGN_CENTER;
	d.label.text_local = 1;
	if (is_log(t.scale)) draw_log(&d);
	else draw_gain(&d);

	d.tick.bg_color = lv_obj_get_style_line_color(t.box, 0);
	d.tick.bg_opa = LV_OPA_COVER;
	d.tick.radius = LV_RADIUS_CIRCLE;
	int32_t foot = d.at.y1 + TICK_Y + TICK_MAJOR, x = d.mid - NEEDLE_W / 2;
	if (!is_log(t.scale)) {
		int32_t zero = d.mid + LV_CLAMP(BAR_SIDE - d.w / 2, eqtape_x(t.scale, 0) - t.pos, d.w / 2 - BAR_SIDE);
		lv_area_t bar = {LV_MIN(zero, d.mid), foot + BAR_GAP, LV_MAX(zero, d.mid), foot + BAR_GAP + BAR_H - 1};
		if (zero != d.mid) lv_draw_rect(d.layer, &d.tick, &bar);
	}
	lv_area_t needle = {x, d.at.y1 + TICK_Y - NEEDLE_OVER, x + NEEDLE_W - 1, foot + BAR_GAP + BAR_H - 1};
	lv_draw_rect(d.layer, &d.tick, &needle);
}

/* The needle has come from the value to v's mark. */
static bool reached(int32_t pos, int v) {
	int32_t at = eqtape_x(t.scale, t.v), to = eqtape_x(t.scale, v);
	return to > at ? pos >= to : pos <= to;
}

static void on_touch(lv_event_t *e) {
	lv_event_code_t code = lv_event_get_code(e);
	lv_point_t p = {0};
	lv_indev_t *in = lv_indev_active();
	if (in) lv_indev_get_point(in, &p);
	if (code == LV_EVENT_PRESSED) {
		lv_anim_delete(&t, set_pos);
		set_pos(NULL, eqtape_x(t.scale, t.v));
		t.touch = PRESSED;
		t.x0 = p.x;
		t.y0 = p.y;
	} else if (code == LV_EVENT_PRESSING) {
		int32_t dx = p.x - t.x0, dy = LV_ABS(p.y - t.y0);
		if (t.touch == PRESSED && dy > SLOP && dy >= LV_ABS(dx)) t.touch = DEAD;
		if (t.touch == PRESSED && LV_ABS(dx) > SLOP) {
			t.touch = SLIDING;
			t.last = t.x0 + (dx > 0 ? SLOP : -SLOP); /* the slop is not part of the move */
			t.from = eqtape_at(t.scale, t.pos);
			t.hold.on = false;
		}
		if (t.touch != SLIDING || p.x == t.last) return;
		int32_t pos = eqtape_drag(t.scale, t.pos, t.last - p.x, &t.hold);
		t.last = p.x;
		if (pos == t.pos) return;
		set_pos(NULL, pos);
		int v = eqtape_at(t.scale, pos);
		if (v == t.v || (v == t.from && !reached(pos, v))) return;
		t.from = t.v = v;
		t.changed(v);
	} else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST || code == LV_EVENT_INDEV_RESET) {
		if (t.touch == SLIDING) slide_to(eqtape_x(t.scale, t.v)); /* the needle on the value's mark */
		t.touch = UP;
	}
}

bool eqtape_dragging(void) {
	return t.touch == SLIDING;
}

void eqtape_set(eqtape_scale_t s, int v, bool slide) {
	bool same = s == t.scale;
	if (same && v == t.v) return;
	t.scale = s;
	t.v = v;
	t.touch = t.touch == UP ? UP : DEAD;
	lv_anim_delete(&t, set_pos);
	if (same && slide) slide_to(eqtape_x(s, v));
	else set_pos(NULL, eqtape_x(s, v));
}

lv_obj_t *eqtape_create(lv_obj_t *parent, int32_t w, int32_t h, void (*changed)(int v)) {
	t.changed = changed;
	t.box = lv_obj_create(parent);
	lv_obj_remove_style_all(t.box);
	lv_obj_set_size(t.box, w, h);
	lv_obj_remove_flag(t.box, LV_OBJ_FLAG_SCROLLABLE);
	style_apply(t.box, PROP_TEXT, ROLE_TEXT_DIM, 0);
	style_apply(t.box, PROP_LINE, ROLE_CTL_FILL, 0);
	t.pos = eqtape_x(t.scale, t.v);
	lv_obj_add_flag(t.box, LV_OBJ_FLAG_CLICKABLE | TOUCH_FLAG_DRAGS);
	touch_set_read_at_frame(t.box);
	lv_obj_add_event_cb(t.box, on_touch, LV_EVENT_ALL, NULL);
	lv_obj_add_event_cb(t.box, on_draw, LV_EVENT_DRAW_MAIN, NULL);
	return t.box;
}
