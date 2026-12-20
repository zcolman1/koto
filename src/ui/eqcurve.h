/* The equalizer pages' response curve (spec 3) and their value texts. The curve is a 440 x 160 plot
 * of 20 Hz-20 kHz on a log axis and -12..+12 dB (a grid at 6 dB steps, the 0 dB line, a tick at each
 * decade), the EQ as designed (before headroom) at 44,100 Hz, with "44.1 kHz" in its corner and, dim
 * under it, the engine's headroom ("Headroom −3.5 dB"). The formatters are pure and use U+2212 for a
 * negative value's minus. */
#ifndef R1_UI_EQCURVE_H
#define R1_UI_EQCURVE_H

#include <stddef.h>

#include "lvgl.h"
#include "src/engine/dsp.h"

#define EQCURVE_W 440
#define EQCURVE_H 160 /* the plot; the headroom line is under it */
#define EQCURVE_POINTS 128
#define EQCURVE_RATE 44100.0

/* Tenths of a dB: "+3.0 dB", "0 dB", "−1.5 dB" (one decimal unless 0). snprintf's contract. */
void eq_fmt_gain(int gain_tdb, char *buf, size_t n);
/* "105 Hz" below 1000; from 1000 in kHz with as few decimals as keep it exact: "1 kHz", "1.25 kHz",
 * "1.001 kHz", "12.5 kHz". */
void eq_fmt_hz(int hz, char *buf, size_t n);
/* Hundredths: "0.70". */
void eq_fmt_q(int q_x100, char *buf, size_t n);

/* The plot and the headroom line under it, flat until eqcurve_set. Freed with its parent. */
lv_obj_t *eqcurve_create(lv_obj_t *parent);
/* Redraws the curve for eq (its bands; the master is taken as on) over EQCURVE_POINTS log-spaced
 * frequencies at EQCURVE_RATE, values beyond ±12 dB drawn at the edge, and the headroom line. */
void eqcurve_set(lv_obj_t *curve, const dsp_eq_settings_t *eq);

#endif
