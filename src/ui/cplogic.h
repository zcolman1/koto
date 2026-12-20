/* Pure Control Panel logic: slider fill and drag arithmetic, the open/close settle. No LVGL. */
#ifndef R1_UI_CPLOGIC_H
#define R1_UI_CPLOGIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define CP_TRACK_W 448 /* the slider's width */
#define CP_FILL_MIN 40 /* twice the radius: the narrowest fill above the minimum */

/* The fill's width for value v in [lo, hi]: 0 at or below lo, track_w at or above hi, else
 * min_w plus the rounded share of (track_w - min_w). */
int32_t cp_fill_w(int v, int lo, int hi, int32_t track_w, int32_t min_w);
/* v0 moved by a drag of dx px, rounded half away from zero, clamped to [lo, hi]. */
int cp_drag_value(int v0, int32_t dx, int lo, int hi, int32_t track_w, int32_t min_w);
/* The fill's width under a finger that pressed at v0 and moved dx px: it follows the finger, not the
 * steps (cp_drag_value's), clamped to [min_w, track_w]; 0 once a fill with a narrowest (min_w > 0)
 * has dragged down to lo. */
int32_t cp_drag_fill_w(int v0, int32_t dx, int lo, int hi, int32_t track_w, int32_t min_w);
/* A value slider (the Sound sheet's): value v sits at its place, min_w / 2 in from the ends (the
 * middle of the fill's rounded end) plus its rounded share of (track_w - min_w). */
/* The value whose place is nearest x, clamped to [lo, hi]. */
int cp_value_at(int32_t x, int lo, int hi, int32_t track_w, int32_t min_w);
/* The fill from zero to v: its left *x and width *w (0 when v is zero). From zero at lo it starts
 * at the track's left (as cp_fill_w); from a zero inside it runs from zero's place to past v's by
 * min_w / 2, at least min_w wide. */
void cp_span(int v, int zero, int lo, int hi, int32_t track_w, int32_t min_w, int32_t *x, int32_t *w);
/* A log slider (lo > 0): the value whose place is nearest x, where log(v) runs linearly from lo's place to
 * hi's (the places of cp_value_at); clamped to [lo, hi]. */
int cp_value_at_log(int32_t x, int lo, int hi, int32_t track_w, int32_t fill_min);
/* v's place on a log slider (the inverse of cp_value_at_log); the fill's right edge is this plus fill_min / 2. */
int32_t cp_pos_log(int v, int lo, int hi, int32_t track_w, int32_t fill_min);
/* The fill's width on a log slider: 0 at lo, else v's place plus fill_min / 2. */
int32_t cp_fill_w_log(int v, int lo, int hi, int32_t track_w, int32_t fill_min);
/* The step of a held minus or plus after held_ms: 1 until 2000 ms, then x10 every 2000 ms; at most
 * (hi - lo) / 10, at least 1. */
int sheet_grow_step(uint32_t held_ms, int lo, int hi);
/* A value sheet's typed entry. scale is the value's units per typed unit (10: tenths, 2: halves).
 * sheet_typed_value reads s (spaces around it allowed): an optional - or +, digits, at most one '.',
 * at least one digit; times scale, rounded half away from zero to a whole unit (digits past six
 * decimals are dropped). BAD for anything else; RANGE when the value is outside [lo, hi] (*out is
 * written only for OK). */
typedef enum { SHEET_TYPED_OK, SHEET_TYPED_BAD, SHEET_TYPED_RANGE } sheet_typed_t;
sheet_typed_t sheet_typed_value(const char *s, int scale, int lo, int hi, int *out);
/* v as it would be typed: v / scale with the decimals scale needs, trailing zeros dropped ("5.5",
 * "-1", "0.7"). snprintf's contract. */
void sheet_typed_text(int v, int scale, char *buf, size_t n);
/* Whether a released panel settles open: at least a third of its height h is on screen. */
bool cp_settle_open(int32_t shown, int32_t h);

/* The drop-down's height for rows (1-3, clamped) of four toggles: 250 + 130 x rows, and CP_BAR_SHIFT more with the
 * bar sliders, which push the tiles down: 24 px from a bar's foot to them, as between the two bars. */
#define CP_BAR_SHIFT 8
int32_t cp_panel_h(int rows, bool bar);
/* A widget: a cell from its hairline to the next (or the bottom row's), its caption and content (CP_WIDGET_BLOCK)
 * centred in it with at least CP_WIDGET_PAD over and under; CP_WIDGET_ROW_H at the least. The drop-down has
 * CP_WIDGET_SPACE from the tiles' labels to the first hairline. */
#define CP_WIDGET_BLOCK 96
#define CP_WIDGET_PAD 13
#define CP_WIDGET_ROW_H (CP_WIDGET_BLOCK + 2 * CP_WIDGET_PAD)
#define CP_WIDGET_SPACE 16
#define CP_TILES_SPACE 30 /* the drop-down without widgets: its tiles' labels' foot to the bottom hairline */
#define CP_DROP_MAX 716 /* the drop-down's tallest with widgets: the mini player's band (84) clear below */
/* The drop-down's widgets: of wanted, how many fit under the tiles with the drop-down at most CP_DROP_MAX; *h its
 * height with them (CP_WIDGET_SPACE under the tiles' labels, where there are 30 without, and CP_WIDGET_ROW_H each). */
int cp_drop_fit(int rows, bool bar, int wanted, int32_t *h);
/* The panel's background (cpanel.bg), as the mini player's: the playing cover blurred, its colour flat, or plain (the
 * dark set's panel grey, flat). */
typedef enum { CP_BG_BLUR, CP_BG_COLOUR, CP_BG_PLAIN, CP_BG_COUNT } cp_bg_t;
cp_bg_t cp_bg_parse(const char *s);  /* "colour", "plain", else (unset too) the blur */
const char *cp_bg_name(cp_bg_t t);   /* "blur", "colour" or "plain": what parse reads back */
/* Free space as the Storage widget says it (decimal units, rounded down): "186 GB", "9.5 GB" under 10 GB, "512 MB"
 * under 1 GB. snprintf's contract. */
void cp_size_text(uint64_t bytes, char *out, size_t cap);
/* A count with thousands separators: "9,412". snprintf's contract. */
void cp_count_text(size_t n, char *out, size_t cap);
/* A listening bar's height: v of max in full, at least 4 for anything over 0; 0 for 0 or a max of 0. */
int32_t cp_bar_h(uint64_t v, uint64_t max, int32_t full);

/* Widgets between from (the tiles' labels' foot) and to (the bottom hairline): of wanted, as many as fit with a pad
 * of CP_WIDGET_PAD at least; each a cell (*cell tall, from its hairline y[i] to the next) with its block centred, the
 * pad over and under it; the space over the first hairline as the pad, and the odd pixels. Returns how many. */
#define CP_WIDGET_X 24
#define CP_WIDGET_FULL_W 432
int cp_widgets_spread(int wanted, int32_t from, int32_t to, int32_t *y, int32_t *cell);

#endif
