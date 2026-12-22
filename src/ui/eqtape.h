/* The equalizer editor's fine control: a scale that moves under a fixed needle, as a radio's dial. A drag anywhere on it
 * moves the scale with the finger (never at the press, nor for a mostly vertical move), over a travel several times the
 * screen's width, so a step is far wider than a finger's tremble, and stops for a moment at 0 dB; the value shown is the one under the needle.
 * The scales are pure: gain is linear, 50 px a dB, in steps of 0.1 or 0.5 dB; frequency and Q are logarithmic, an octave
 * EQTAPE_OCTAVE px, in steps of 1 to 2 % that end in round numbers. Values are in the settings' units (tenths of a dB,
 * Hz, hundredths). */
#ifndef R1_UI_EQTAPE_H
#define R1_UI_EQTAPE_H

#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"

typedef enum { EQTAPE_HALF_DB, EQTAPE_GAIN, EQTAPE_HZ, EQTAPE_Q } eqtape_scale_t;

#define EQTAPE_OCTAVE 128
#define EQTAPE_DB 50

int eqtape_lo(eqtape_scale_t s);
int eqtape_hi(eqtape_scale_t s);
/* The step around v. */
int eqtape_step(eqtape_scale_t s, int v);
/* v moved n steps up (n > 0) or down, through the round numbers (3370 Hz: 3400 or 3350), within the range. */
int eqtape_move(eqtape_scale_t s, int v, int n);
/* v's place on the scale, in px from the lowest value's; and the value on a step nearest to a place. */
int32_t eqtape_x(eqtape_scale_t s, int v);
int eqtape_at(eqtape_scale_t s, int32_t x);

/* A drag of move px from pos, which stops at 0 dB for EQTAPE_HOLD px of the finger's way (either way) before it goes on:
 * on: it is in that, in px into it; off at a drag's start, so one that begins at 0 dB leaves it at once. The scales
 * without a 0 dB never stop. */
#define EQTAPE_HOLD 24
typedef struct {
	bool on;
	int32_t in;
} eqtape_hold_t;
int32_t eqtape_drag(eqtape_scale_t s, int32_t pos, int32_t move, eqtape_hold_t *hold);

/* One at a time (the editor's). changed(v): a drag took it to v. */
lv_obj_t *eqtape_create(lv_obj_t *parent, int32_t w, int32_t h, void (*changed)(int v));
/* The scale and the value under the needle: at once on another scale or with slide false, else it slides there. Nothing
 * for what a drag has just told. */
void eqtape_set(eqtape_scale_t s, int v, bool slide);
bool eqtape_dragging(void);

#endif
