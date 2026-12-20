#include "src/ui/eqcurve.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "src/core/lang.h"
#include "src/ui/kit.h"
#include "src/ui/style.h"
#include "src/ui/theme.h"

#define MINUS "\xe2\x88\x92" /* U+2212 */
#define RANGE_DB 12.0
#define PAD 2           /* the line's half width: the edges stay inside the plot */
#define LINE_W 3
#define RADIUS 12
#define CORNER_PAD 8    /* "44.1 kHz" from the plot's top right */
#define HEADROOM_GAP 8  /* from the plot to the headroom line */
#define TICK_H 8        /* a decade's tick at the plot's bottom edge */

void eq_fmt_gain(int gain_tdb, char *buf, size_t n) {
	if (gain_tdb == 0) {
		snprintf(buf, n, "0 dB");
		return;
	}
	int m = gain_tdb < 0 ? -gain_tdb : gain_tdb;
	snprintf(buf, n, "%s%d.%d dB", gain_tdb < 0 ? MINUS : "+", m / 10, m % 10);
}

void eq_fmt_hz(int hz, char *buf, size_t n) {
	if (hz < 1000) {
		snprintf(buf, n, "%d Hz", hz);
		return;
	}
	int rem = hz % 1000, digits = 3;
	if (rem == 0) {
		snprintf(buf, n, "%d kHz", hz / 1000);
		return;
	}
	while (rem % 10 == 0) { /* as few decimals as keep it exact */
		rem /= 10;
		digits--;
	}
	snprintf(buf, n, "%d.%0*d kHz", hz / 1000, digits, rem);
}

void eq_fmt_q(int q_x100, char *buf, size_t n) {
	snprintf(buf, n, "%d.%02d", q_x100 / 100, q_x100 % 100);
}

/* ---- the curve ------------------------------------------------------------- */

typedef struct {
	lv_obj_t *line, *headroom;
	double hz[EQCURVE_POINTS];
	lv_point_precise_t pts[EQCURVE_POINTS];
} curve_t;

static int32_t x_of(double hz) {
	return (int32_t)lround(log10(hz / 20.0) / 3.0 * (EQCURVE_W - 1));
}

/* +12 dB at the top, -12 at the bottom; beyond them, at the edge. */
static int32_t y_of(double db) {
	if (!(db < RANGE_DB)) db = RANGE_DB; /* NaN too */
	if (db < -RANGE_DB) db = -RANGE_DB;
	return PAD + (int32_t)lround((RANGE_DB - db) / (2 * RANGE_DB) * (EQCURVE_H - 1 - 2 * PAD));
}

static void on_delete(lv_event_t *e) {
	lv_free(lv_event_get_user_data(e));
}

lv_obj_t *eqcurve_create(lv_obj_t *parent) {
	curve_t *c = lv_malloc(sizeof *c);
	LV_ASSERT_MALLOC(c);
	lv_obj_t *box = lv_obj_create(parent);
	lv_obj_remove_style_all(box);
	lv_obj_remove_flag(box, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	int32_t caption_h = lv_font_get_line_height(type_caption);
	lv_obj_set_size(box, EQCURVE_W, EQCURVE_H + HEADROOM_GAP + caption_h);
	lv_obj_set_user_data(box, c);
	lv_obj_add_event_cb(box, on_delete, LV_EVENT_DELETE, c);

	lv_obj_t *plot = lv_obj_create(box);
	lv_obj_remove_style_all(plot);
	lv_obj_remove_flag(plot, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_size(plot, EQCURVE_W, EQCURVE_H);
	lv_obj_set_style_radius(plot, RADIUS, 0);
	lv_obj_set_style_clip_corner(plot, true, 0);
	style_bg(plot, ROLE_CARD);

	/* The grid: ±6 dB, then the 0 dB line over it; a full-height line and a tick at each decade. */
	kit_hairline(plot, 0, y_of(6), EQCURVE_W, ROLE_SEP_CARD);
	kit_hairline(plot, 0, y_of(-6), EQCURVE_W, ROLE_SEP_CARD);
	static const double decades[] = {100, 1000, 10000};
	for (size_t i = 0; i < sizeof decades / sizeof decades[0]; i++) {
		lv_obj_t *v = kit_hairline(plot, x_of(decades[i]), 0, 1, ROLE_SEP_CARD);
		lv_obj_set_height(v, EQCURVE_H);
		lv_obj_t *t = kit_hairline(plot, x_of(decades[i]), EQCURVE_H - TICK_H, 1, ROLE_TEXT_FAINT);
		lv_obj_set_height(t, TICK_H);
	}
	kit_hairline(plot, 0, y_of(0), EQCURVE_W, ROLE_TEXT_FAINT);

	lv_obj_t *rate = lv_label_create(plot);
	style_text(rate, type_caption, ROLE_TEXT_FAINT);
	lv_label_set_text(rate, "44.1 kHz");
	lv_obj_align(rate, LV_ALIGN_TOP_RIGHT, -CORNER_PAD, CORNER_PAD / 2);

	for (int i = 0; i < EQCURVE_POINTS; i++) {
		c->hz[i] = 20.0 * pow(1000.0, (double)i / (EQCURVE_POINTS - 1));
		c->pts[i].x = x_of(c->hz[i]);
		c->pts[i].y = y_of(0);
	}
	c->line = lv_line_create(plot);
	lv_obj_remove_flag(c->line, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_pos(c->line, 0, 0);
	lv_obj_set_size(c->line, EQCURVE_W, EQCURVE_H);
	style_apply(c->line, PROP_LINE, ROLE_ACCENT, 0);
	lv_obj_set_style_line_width(c->line, LINE_W, 0);
	lv_obj_set_style_line_rounded(c->line, true, 0);
	lv_line_set_points(c->line, c->pts, EQCURVE_POINTS);

	c->headroom = kit_label(box, type_caption, ROLE_TEXT_DIM, EQCURVE_W);
	lv_obj_set_pos(c->headroom, 0, EQCURVE_H + HEADROOM_GAP);
	char text[96];
	/* TR: the EQ curve's headroom: how far the preamp must be cut to avoid clipping; %s is a level in dB, e.g. "-3.1 dB" */
	snprintf(text, sizeof text, tr("Headroom %s"), "0 dB");
	lv_label_set_text(c->headroom, text);
	return box;
}

void eqcurve_set(lv_obj_t *curve, const dsp_eq_settings_t *eq) {
	curve_t *c = curve ? lv_obj_get_user_data(curve) : NULL;
	if (!c || !eq) return;
	dsp_eq_settings_t on = *eq;
	on.enabled = true; /* the setting as designed, whatever the master (Ruling R2) */
	double db[EQCURVE_POINTS];
	dsp_eq_response(&on, EQCURVE_RATE, c->hz, db, EQCURVE_POINTS);
	for (int i = 0; i < EQCURVE_POINTS; i++) c->pts[i].y = y_of(db[i]);
	lv_line_set_points(c->line, c->pts, EQCURVE_POINTS); /* invalidates it */
	char g[24], text[96];
	eq_fmt_gain((int)lround(dsp_eq_headroom_db(&on, EQCURVE_RATE) * 10.0), g, sizeof g);
	snprintf(text, sizeof text, tr("Headroom %s"), g);
	lv_label_set_text(c->headroom, text);
}
