#include "src/ui/eqcurve.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "src/core/lang.h"
#include "src/ui/kit.h"
#include "src/ui/style.h"
#include "src/ui/theme.h"

#define MINUS "\xe2\x88\x92" /* U+2212 */
#define SIDE 16         /* from the plot's sides to 20 Hz and 20 kHz: a dot at either stays inside */
#define PAD 14          /* from its top and the foot to the range's ends */
#define FOOT 22         /* the decades' names */
#define LINE_W 3
#define OWN_W 1         /* the picked band's own response */
#define OWN_POINTS 64
#define FILL_OPA 41     /* 16 % */
#define TOP_DB 24       /* the widest range; the narrowest is 6 */
#define SCALE_W 44      /* the range's ends named, at the right */
#define MOST_HZ 21900.0 /* under half of EQCURVE_RATE */
#define DOT 8
#define DOT_PICKED 24
#define DOT_EDGE 3
#define SPARK_POINTS 32
#define SPARK_DB 8

void eq_fmt_gain_short(int gain_tdb, char *buf, size_t n) {
	int m = gain_tdb < 0 ? -gain_tdb : gain_tdb;
	if (m) snprintf(buf, n, "%s%d.%d", gain_tdb < 0 ? MINUS : "+", m / 10, m % 10);
	else snprintf(buf, n, "0");
}

void eq_fmt_gain(int gain_tdb, char *buf, size_t n) {
	char g[16];
	eq_fmt_gain_short(gain_tdb, g, sizeof g);
	snprintf(buf, n, "%s dB", g);
}

/* hz in thousands with as few decimals as keep it exact. */
static void kilo(int hz, char *buf, size_t n) {
	int rem = hz % 1000, digits = 3;
	if (rem == 0) {
		snprintf(buf, n, "%d", hz / 1000);
		return;
	}
	while (rem % 10 == 0) {
		rem /= 10;
		digits--;
	}
	snprintf(buf, n, "%d.%0*d", hz / 1000, digits, rem);
}

void eq_fmt_hz(int hz, char *buf, size_t n) {
	char k[24];
	if (hz < 1000) {
		snprintf(buf, n, "%d Hz", hz);
		return;
	}
	kilo(hz, k, sizeof k);
	snprintf(buf, n, "%s kHz", k);
}

void eq_fmt_hz_short(int hz, char *buf, size_t n) {
	char k[24];
	if (hz < 1000) {
		snprintf(buf, n, "%d", hz);
		return;
	}
	int unit = hz < 9995 ? 10 : 100;
	kilo((hz + unit / 2) / unit * unit, k, sizeof k);
	snprintf(buf, n, "%sk", k);
}

void eq_fmt_q(int q_x100, char *buf, size_t n) {
	snprintf(buf, n, "%d.%02d", q_x100 / 100, q_x100 % 100);
}

void eqcurve_headroom(const dsp_eq_settings_t *eq, char *buf, size_t n) {
	char g[24];
	dsp_eq_settings_t on = *eq;
	on.enabled = true;
	eq_fmt_gain((int)lround(dsp_eq_headroom_db(&on, EQCURVE_RATE) * 10.0), g, sizeof g);
	/* TR: the EQ curve's headroom: how far the preamp must be cut to avoid clipping; %s is a level in dB, e.g. "-3.1 dB" */
	snprintf(buf, n, tr("Headroom %s"), g);
}

/* ---- the curve ------------------------------------------------------------- */

static const struct {
	int hz;
	const char *name;
} decades[] = {{100, "100"}, {1000, "1k"}, {10000, "10k"}};
enum { DECADES = sizeof decades / sizeof decades[0], LEVELS = 5 /* the range's ends, halves and 0 dB */ };

typedef struct {
	lv_obj_t *line, *own, *stem;
	lv_obj_t *level[LEVELS], *mark[DECADES], *name[DECADES]; /* the grid */
	lv_obj_t *end[2]; /* "+6" and "−6" */
	lv_obj_t *dot[DSP_EQ_BANDS];
	int32_t w, h;
	int range; /* dB from 0 to the ends: 6, 12, 18 or 24 */
	double hz[EQCURVE_POINTS];
	lv_point_precise_t pts[EQCURVE_POINTS], own_pts[OWN_POINTS];
} curve_t;

static int32_t x_of(const curve_t *c, double hz) {
	return SIDE + (int32_t)lround(log10(hz / 20.0) / 3.0 * (c->w - 1 - 2 * SIDE));
}

static int32_t y_of(const curve_t *c, double db) {
	if (!(db < c->range)) db = c->range; /* NaN too */
	if (db < -c->range) db = -c->range;
	return PAD + (int32_t)lround((c->range - db) / (2 * c->range) * (c->h - FOOT - 1 - 2 * PAD));
}

static void on_delete(lv_event_t *e) {
	lv_free(lv_event_get_user_data(e));
}

/* The area between the curve and 0 dB, in columns: one for a run of points at about the same level. */
static void on_draw(lv_event_t *e) {
	curve_t *c = lv_event_get_user_data(e);
	lv_area_t at;
	lv_obj_get_coords(lv_event_get_current_target_obj(e), &at);
	lv_draw_rect_dsc_t d;
	lv_draw_rect_dsc_init(&d);
	d.bg_color = lv_obj_get_style_line_color(c->line, 0);
	d.bg_opa = FILL_OPA;
	int32_t zero = y_of(c, 0);
	for (int i = 0, k; i + 1 < EQCURVE_POINTS; i = k) {
		int32_t y = (int32_t)(c->pts[i].y + c->pts[i + 1].y) / 2;
		for (k = i + 1; k + 1 < EQCURVE_POINTS && LV_ABS((int32_t)c->pts[k + 1].y - y) < 2; k++) {}
		if (LV_ABS(y - zero) < 2) continue;
		lv_area_t a = {at.x1 + (int32_t)c->pts[i].x, at.y1 + LV_MIN(y, zero), at.x1 + (int32_t)c->pts[k].x - 1, at.y1 + LV_MAX(y, zero)};
		lv_draw_rect(lv_event_get_layer(e), &d, &a);
	}
}

static lv_obj_t *add_line(lv_obj_t *box, const lv_point_precise_t *pts, uint32_t n, int32_t w, role_t r) {
	lv_obj_t *l = lv_line_create(box);
	lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);
	style_apply(l, PROP_LINE, r, 0);
	lv_obj_set_style_line_width(l, w, 0);
	lv_obj_set_style_line_rounded(l, true, 0);
	lv_line_set_points(l, pts, n);
	return l;
}

/* The grid, and the curve flat, for the height as it is. */
static void place(lv_obj_t *box, curve_t *c) {
	lv_obj_set_size(box, c->w, c->h);
	for (int i = 0; i < LEVELS; i++) lv_obj_set_y(c->level[i], y_of(c, c->range - c->range * i / 2.0));
	for (int i = 0; i < 2; i++) {
		char t[8];
		snprintf(t, sizeof t, "%s%d", i ? MINUS : "+", c->range);
		kit_label_set(c->end[i], t);
		lv_obj_set_y(c->end[i], i ? c->h - FOOT - PAD - lv_font_get_line_height(type_caption) : PAD);
	}
	for (int i = 0; i < DECADES; i++) {
		lv_obj_set_height(c->mark[i], c->h - FOOT - 2 * PAD);
		lv_obj_set_y(c->name[i], c->h - FOOT - 4);
	}
	lv_obj_set_size(c->line, c->w, c->h - FOOT);
	lv_obj_set_size(c->own, c->w, c->h - FOOT);
	lv_obj_set_height(c->stem, c->h - FOOT - 2 * PAD);
	for (int i = 0; i < EQCURVE_POINTS; i++) c->pts[i].y = y_of(c, 0);
	lv_line_set_points(c->line, c->pts, EQCURVE_POINTS);
}

lv_obj_t *eqcurve_create(lv_obj_t *parent, int32_t w, int32_t h) {
	curve_t *c = lv_malloc_zeroed(sizeof *c);
	LV_ASSERT_MALLOC(c);
	c->w = w;
	c->h = h;
	c->range = 6;
	lv_obj_t *box = lv_obj_create(parent);
	lv_obj_remove_style_all(box);
	lv_obj_remove_flag(box, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_user_data(box, c);
	lv_obj_add_event_cb(box, on_draw, LV_EVENT_DRAW_MAIN, c);
	lv_obj_add_event_cb(box, on_delete, LV_EVENT_DELETE, c);

	for (int i = 0; i < DECADES; i++) {
		int32_t x = x_of(c, decades[i].hz);
		c->mark[i] = kit_hairline(box, x, PAD, 1, ROLE_SEP_CARD);
		c->name[i] = kit_label(box, type_caption, ROLE_TEXT_DIM, 60);
		lv_obj_set_style_text_align(c->name[i], LV_TEXT_ALIGN_CENTER, 0);
		lv_label_set_text(c->name[i], decades[i].name);
		lv_obj_set_x(c->name[i], x - 30);
	}
	for (int i = 0; i < LEVELS; i++) c->level[i] = kit_hairline(box, SIDE, 0, w - 2 * SIDE, i == LEVELS / 2 ? ROLE_TEXT_FAINT : ROLE_SEP_CARD);
	for (int i = 0; i < 2; i++) {
		c->end[i] = kit_label(box, type_caption, ROLE_TEXT_FAINT, SCALE_W);
		lv_obj_set_style_text_align(c->end[i], LV_TEXT_ALIGN_RIGHT, 0);
		lv_obj_set_x(c->end[i], w - SIDE - SCALE_W);
	}
	for (int i = 0; i < EQCURVE_POINTS; i++) {
		c->hz[i] = 20.0 * pow(1000.0, (double)i / (EQCURVE_POINTS - 1));
		c->pts[i].x = x_of(c, c->hz[i]);
	}
	for (int i = 0; i < OWN_POINTS; i++) c->own_pts[i].x = c->pts[i * (EQCURVE_POINTS - 1) / (OWN_POINTS - 1)].x;
	c->stem = kit_hairline(box, 0, PAD, 1, ROLE_TEXT_DIM);
	c->own = add_line(box, c->own_pts, OWN_POINTS, OWN_W, ROLE_TEXT_DIM);
	c->line = add_line(box, c->pts, EQCURVE_POINTS, LINE_W, ROLE_CTL);
	for (int i = 0; i < DSP_EQ_BANDS; i++) {
		lv_obj_t *d = c->dot[i] = lv_obj_create(box);
		lv_obj_remove_style_all(d);
		lv_obj_remove_flag(d, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
		lv_obj_set_style_radius(d, LV_RADIUS_CIRCLE, 0);
		style_apply(d, PROP_BORDER, ROLE_CARD, 0);
	}
	place(box, c);
	eqcurve_set(box, &(dsp_eq_settings_t){0}, -1, true);
	return box;
}

void eqcurve_set_height(lv_obj_t *curve, int32_t h) {
	curve_t *c = lv_obj_get_user_data(curve);
	if (c->h == h) return;
	c->h = h;
	place(curve, c);
}

/* A band's dot on the curve at its frequency. */
static void place_dot(curve_t *c, int i, double hz, double db, bool picked, bool lit) {
	int32_t d = picked ? DOT_PICKED : DOT, x = x_of(c, hz);
	lv_obj_t *o = c->dot[i];
	lv_obj_set_size(o, d, d);
	lv_obj_set_pos(o, x - d / 2, y_of(c, db) - d / 2);
	int32_t edge = picked ? DOT_EDGE : 0;
	if (lv_obj_get_style_border_width(o, 0) != edge) lv_obj_set_style_border_width(o, edge, 0);
	style_bg(o, !lit ? ROLE_TEXT_FAINT : picked ? ROLE_CTL_FILL : ROLE_CTL);
	if (!picked) return;
	if (lv_obj_get_index(o) != (int32_t)lv_obj_get_child_count(lv_obj_get_parent(o)) - 1) lv_obj_move_foreground(o);
	lv_obj_set_x(c->stem, x);
}

void eqcurve_refit(lv_obj_t *curve) {
	curve_t *c = lv_obj_get_user_data(curve);
	c->range = 6;
	place(curve, c);
}

/* The range widens as soon as the curve is past it; it narrows only at eqcurve_refit. */
static void fit(lv_obj_t *curve, curve_t *c, const double *db) {
	int range = c->range;
	for (int i = 0; i < EQCURVE_POINTS; i++)
		while (fabs(db[i]) > range && range < TOP_DB) range += 6;
	if (range == c->range) return;
	c->range = range;
	place(curve, c);
}

void eqcurve_set(lv_obj_t *curve, const dsp_eq_settings_t *eq, int band, bool lit) {
	curve_t *c = lv_obj_get_user_data(curve);
	dsp_eq_settings_t on = *eq;
	on.enabled = true; /* the setting as designed, whatever the master */
	double db[EQCURVE_POINTS], at[DSP_EQ_BANDS];
	dsp_eq_response(&on, EQCURVE_RATE, c->hz, db, EQCURVE_POINTS);
	fit(curve, c, db);
	for (int i = 0; i < EQCURVE_POINTS; i++) c->pts[i].y = y_of(c, db[i]);
	style_apply(c->line, PROP_LINE, lit ? ROLE_CTL : ROLE_TEXT_FAINT, 0);
	lv_line_set_points(c->line, c->pts, EQCURVE_POINTS);
	lv_obj_invalidate(curve); /* the area under it */

	for (int i = 0; i < DSP_EQ_BANDS; i++) lv_obj_set_flag(c->dot[i], LV_OBJ_FLAG_HIDDEN, band < 0 || !(eq->bands[i].enabled || i == band));
	lv_obj_set_flag(c->stem, LV_OBJ_FLAG_HIDDEN, band < 0);
	lv_obj_set_flag(c->own, LV_OBJ_FLAG_HIDDEN, band < 0 || !eq->bands[band].enabled || !eq->bands[band].gain_tdb);
	if (band < 0) return;
	double hz[DSP_EQ_BANDS];
	for (int i = 0; i < DSP_EQ_BANDS; i++) hz[i] = LV_MIN(eq->bands[i].hz, MOST_HZ);
	dsp_eq_response(&on, EQCURVE_RATE, hz, at, DSP_EQ_BANDS);
	for (int i = 0; i < DSP_EQ_BANDS; i++) place_dot(c, i, hz[i], at[i], i == band, lit && eq->bands[i].enabled);
	if (lv_obj_has_flag(c->own, LV_OBJ_FLAG_HIDDEN)) return;
	for (int i = 0; i < DSP_EQ_BANDS; i++) on.bands[i].enabled = i == band;
	double own_hz[OWN_POINTS];
	for (int i = 0; i < OWN_POINTS; i++) own_hz[i] = c->hz[i * (EQCURVE_POINTS - 1) / (OWN_POINTS - 1)];
	dsp_eq_response(&on, EQCURVE_RATE, own_hz, db, OWN_POINTS);
	for (int i = 0; i < OWN_POINTS; i++) c->own_pts[i].y = y_of(c, db[i]);
	lv_line_set_points(c->own, c->own_pts, OWN_POINTS);
}

/* ---- a setting's small line -------------------------------------------------- */

lv_obj_t *eqcurve_spark(lv_obj_t *parent, int32_t w, int32_t h, const dsp_eq_settings_t *eq) {
	lv_point_precise_t *pts = lv_malloc(SPARK_POINTS * sizeof *pts);
	LV_ASSERT_MALLOC(pts);
	dsp_eq_settings_t on = *eq;
	on.enabled = true;
	double hz[SPARK_POINTS], db[SPARK_POINTS];
	for (int i = 0; i < SPARK_POINTS; i++) hz[i] = 20.0 * pow(1000.0, (double)i / (SPARK_POINTS - 1));
	dsp_eq_response(&on, EQCURVE_RATE, hz, db, SPARK_POINTS);
	for (int i = 0; i < SPARK_POINTS; i++) {
		double v = !(db[i] < SPARK_DB) ? SPARK_DB : db[i] < -SPARK_DB ? -SPARK_DB : db[i];
		pts[i].x = 2 + i * (w - 5) / (SPARK_POINTS - 1);
		pts[i].y = 2 + (int32_t)lround((SPARK_DB - v) / (2 * SPARK_DB) * (h - 5));
	}
	lv_obj_t *box = lv_obj_create(parent);
	lv_obj_remove_style_all(box);
	lv_obj_remove_flag(box, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_size(box, w, h);
	kit_hairline(box, 0, h / 2, w, ROLE_SEP_CARD);
	lv_obj_t *l = add_line(box, pts, SPARK_POINTS, LINE_W, ROLE_TEXT_DIM);
	lv_obj_add_event_cb(l, on_delete, LV_EVENT_DELETE, pts);
	return box;
}

void eqcurve_spark_lit(lv_obj_t *spark, bool lit) {
	style_apply(lv_obj_get_child(spark, 1), PROP_LINE, lit ? ROLE_CTL : ROLE_TEXT_DIM, 0);
}
