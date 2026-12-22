/* The equalizer's response curve: the EQ as designed (before headroom, whatever the master) at 44,100 Hz over
 * 20 Hz-20 kHz on a log axis, with the area between it and 0 dB tinted. The editor's has a dot per band and the one
 * picked emphasised; the Equalizer page has a plain one and a small line per setting (eqcurve_spark). Also the value
 * texts of both pages, which are pure and use U+2212 for a negative value's minus. */
#ifndef R1_UI_EQCURVE_H
#define R1_UI_EQCURVE_H

#include <stdbool.h>
#include <stddef.h>

#include "lvgl.h"
#include "src/engine/dsp.h"

#define EQCURVE_POINTS 128
#define EQCURVE_RATE 44100.0

/* Tenths of a dB: "+3.0 dB", "0 dB", "−1.5 dB" (one decimal unless 0). snprintf's contract. */
void eq_fmt_gain(int gain_tdb, char *buf, size_t n);
/* The same without the unit, for a band's cell: "+3.0", "0", "−1.5". */
void eq_fmt_gain_short(int gain_tdb, char *buf, size_t n);
/* "105 Hz" below 1000; from 1000 in kHz with as few decimals as keep it exact: "1 kHz", "1.25 kHz",
 * "1.001 kHz", "12.5 kHz". */
void eq_fmt_hz(int hz, char *buf, size_t n);
/* In three digits, for a band's cell: "105", "1k", "3.37k", "12.3k". */
void eq_fmt_hz_short(int hz, char *buf, size_t n);
/* Hundredths: "0.70". */
void eq_fmt_q(int q_x100, char *buf, size_t n);

/* A plot w by h with no background of its own (it lies on a card): the grid, the decades named at its foot, the curve,
 * flat until eqcurve_set. ±6 dB, or 6 dB more at a time, to ±24, once the curve needs it. Freed with its parent. */
lv_obj_t *eqcurve_create(lv_obj_t *parent, int32_t w, int32_t h);
void eqcurve_set_height(lv_obj_t *curve, int32_t h);
/* The range as narrow as the next eqcurve_set needs: another setting, or one made flat. */
void eqcurve_refit(lv_obj_t *curve);
/* Draws eq's bands; on false (the EQ is off): in a quiet colour. band: the dots show and this one is picked, with its
 * frequency's line and its own share of the curve; -1: no dots. */
void eqcurve_set(lv_obj_t *curve, const dsp_eq_settings_t *eq, int band, bool on);
/* The engine's headroom for eq as text ("Headroom −3.5 dB"), the master taken as on. */
void eqcurve_headroom(const dsp_eq_settings_t *eq, char *buf, size_t n);

/* A setting's curve as a small line, w by h, for its row. */
lv_obj_t *eqcurve_spark(lv_obj_t *parent, int32_t w, int32_t h, const dsp_eq_settings_t *eq);
void eqcurve_spark_lit(lv_obj_t *spark, bool lit); /* the active setting's, while the EQ is on */

#endif
