/* The bottom sheet (spec 6.6): long-press actions, the power sheet, the USB prompt, Settings
 * choices and Now Playing's Info. It sits over the current screen on the top layer, on a 40 %
 * black scrim, with a grabber, a title and rows: section labels, choices (with a tick),
 * values (with a chevron) and steppers (a value between a minus and a plus); or one value on a
 * slider (sheet_open_value). A tap outside it closes it. One sheet exists, made once by sheet_create. */
#ifndef R1_UI_SHEET_H
#define R1_UI_SHEET_H

#include <stdbool.h>
#include <stddef.h>

#include "lvgl.h"

/* choice: the row's index, -1 for cancel (a tap outside), or a step of a stepper row (the sheet stays) */
typedef void (*sheet_fn)(void *ud, int choice);
#define SHEET_STEP_DOWN (-2)
#define SHEET_STEP_UP (-3)

typedef enum {
	SHEET_ROW_LABEL,  /* a section label (44 px); never chosen */
	SHEET_ROW_ACTION, /* a plain row */
	SHEET_ROW_CHECK,  /* a choice: a tick at the right when checked */
	SHEET_ROW_VALUE,  /* a row that opens something: its value (may be NULL) and a chevron (no_caret: none, inert) */
	SHEET_ROW_STEPPER, /* text centred (the value), with a minus and a plus pill at the margins (held, they repeat) */
} sheet_row_kind_t;

typedef struct {
	sheet_row_kind_t kind;
	const char *text;
	const char *value; /* VALUE rows */
	bool checked;      /* CHECK rows */
	uint32_t dot;      /* CHECK rows: 0 none, else 0x1000000 | rgb */
	bool dim;          /* the whole row ROLE_TEXT_DIM and inert (a tap does nothing, the sheet stays) */
	bool red;          /* ACTION rows: the text in ROLE_REMOVE (a destructive choice) */
	bool stack;        /* VALUE rows: a value too wide for the right goes under the text (a taller row) */
	bool no_caret;     /* VALUE rows: no chevron, and inert as dim is (a value shown, nothing to open) */
} sheet_row_t;

#define SHEET_ROW_H 72 /* every row of a sheet; pages' text rows stay KIT_ROW_TEXT_H */
#define SHEET_MAX_ROWS 12
#define SHEET_MAX_OPTIONS SHEET_MAX_ROWS
#define SHEET_SLIDE_MS 200 /* 0: the sheet appears at once (the device check's fallback) */

/* Call once, after the theme and before the toast is made. */
void sheet_create(void);
/* Shows the sheet. title is copied; rows (at most SHEET_MAX_ROWS; the texts are copied too) and ud
 * are as given to fn, whose choice is the row's index in rows. The sheet is closed before fn runs,
 * so fn may open another. An open sheet is replaced (its fn gets -1 first). It slides up over
 * SHEET_SLIDE_MS; closing is at once. */
void sheet_open_rows(const char *title, const sheet_row_t *rows, size_t n, sheet_fn fn, void *ud);
/* Sets the text shown in row (an index in the rows given): a stepper's value. Without a rebuild;
 * nothing if there is no such row or no sheet is open. */
void sheet_set_row_text(size_t row, const char *text);
/* Sets the open sheet's body text, without a rebuild (the rows keep their place, and a press on one stays live): a
 * body of as many lines as the one it replaces. Nothing if no sheet is open or it has no body. */
void sheet_update_body(const char *body);
/* Shows or hides a check row's tick, without a rebuild; nothing for any other row or no sheet. */
void sheet_set_checked(size_t row, bool on);
/* For the next open only: a tap on a check row calls fn with its index and the sheet stays open
 * (fn moves the tick with sheet_set_checked); a tap outside or a swipe still closes it (fn gets -1). */
void sheet_set_keep_open(void);
/* For the next open only: the sheet shows at its place at once, without the slide up (a sheet open already, shown
 * again with new rows). */
void sheet_set_in_place(void);
/* Every pointer reading (nav's touch listener, after the Control Panel): a touch that starts on an
 * open sheet's panel is the sheet's (true), and a swipe down on it closes it. */
bool sheet_touch(bool pressed, int32_t x, int32_t y, uint32_t now);
/* sheet_open_rows with one ACTION row per option. */
void sheet_open(const char *title, const char *const *options, size_t n, sheet_fn fn, void *ud);
/* For the next sheet_open_rows, sheet_open or sheet_open_text only: instead of rising from the bottom, it is a small card
 * that grows out of from (a control at the top of the screen) and shrinks back into it when it closes, so the rows are
 * near the finger. from stays lit inside the card's top band, beside the title in capitals. No grabber and no swipe: a tap
 * on the band or outside the card closes it. A sheet opened from its fn pops out of the same control. Call it right before
 * the open, past any early return: any open takes it. NULL: nothing. */
void sheet_pop_from(lv_obj_t *from);
/* Both apply to the next sheet_open_rows, sheet_open, sheet_open_text or sheet_open_value only; the body is copied.
 * The body is a wrapped paragraph under the title.
 * Dark is the always-dark set, whatever the appearance (nothing asks for it since the player
 * follows the appearance). */
void sheet_set_body(const char *body);
void sheet_set_dark(void);
/* For the next sheet_open_value or sheet_open_value_ex only: a Reset button in the title band that sets the value to
 * v (clamped; changed hears it as any change). It is dimmed while the value is v already. */
void sheet_set_value_reset(int v);
/* A sheet for one value lo..hi: the title, the value large over a thin track with a knob (a drag on either: the value
 * follows the finger, applied live), and a - and a + pill under them, a half each (a tap is one step; held, the first
 * repeat comes 400 ms after the press, then one every 125 ms, until the release or an end). text(v, buf, n) writes the shown value; changed(v) is
 * called on every change (never with an out-of-range value; not called when a step at an end changes nothing).
 * zero: where the fill starts (lo for a plain level; 0 for Preamp and Balance, so the fill runs from centre/0 dB
 * to the value). A tap outside or a swipe down on the sheet's title/grabber closes it. A press on the track that
 * does not slide sets the value where it is released. The sheet takes the pending dark set as others do. */
void sheet_open_value(const char *title, int lo, int hi, int value, int zero,
	void (*text)(int v, char *buf, size_t n), void (*changed)(int v));
/* sheet_open_value with options: log maps log(value) between log(lo) and log(hi) on the track (lo > 0);
 * grow makes a held minus or plus step x10 every 2 s, capped at (hi - lo) / 10; keypad puts the value in a chip
 * with a pencil, and a tap on it swaps the slider for a field over a number pad (the keyboard's
 * KBD_PAGE_PAD): Done takes the typed number (sheet_typed_value with keypad as its scale) and goes back to the
 * slider, or says why not under the field (out of range, not a number). o may be NULL (as sheet_open_value). */
typedef struct {
	bool log;  /* the track maps log(value) between log(lo) and log(hi); lo > 0 */
	bool grow; /* a held minus or plus: the step x10 every 2 s, capped at (hi - lo) / 10 */
	int keypad;       /* typed entry: the value's units per typed unit (10: tenths); 0: none */
	const char *unit; /* typed entry: shown after the number ("dB"); NULL: none */
	bool clear;       /* no shade behind the sheet: what is under it shows as it is (a live preview) */
	bool settle;      /* changed hears the value only once the finger lets go (a drag, a held - or +, a tap) and at
	                   * Reset, not at every step: for a change that takes a while to show */
	bool dock;        /* a swipe down docks it to its title band (the value shown there) and the rest of the screen
	                   * shows; a tap on it or a drag up brings it back, a swipe down from there closes it */
	void (*closed)(void); /* called once when the sheet goes, whichever way (NULL: none) */
} sheet_value_opts_t;
void sheet_open_value_ex(const char *title, int lo, int hi, int value, int zero, const sheet_value_opts_t *o,
	void (*text)(int v, char *buf, size_t n), void (*changed)(int v));
/* A sheet with the caller's own content under the title and one row, `done`, under it: build(panel, y) makes the
 * content in the panel from y down and returns its height (a touch on it never drags the sheet down, so it may
 * scroll: rollers). fn(ud, 0) is called when done is tapped, the content still alive; -1 for a tap outside or a
 * swipe. */
void sheet_open_custom(const char *title, int32_t (*build)(lv_obj_t *panel, int32_t y), const char *done,
	sheet_fn fn, void *ud);
/* A sheet with a title, a wrapped body and no rows; a tap anywhere closes it. The texts are copied. */
void sheet_open_text(const char *title, const char *body);
/* One entry of a table sheet: a label and its value; label NULL makes value a section heading. */
typedef struct {
	const char *label;
	const char *value;
} sheet_pair_t;
/* A read-only sheet of labels and values (Now Playing's Info): each section heading in caption capitals, each
 * pair on a line, the label dim in a column at the left and the value beside it, wrapping when long. A tap
 * anywhere or a swipe down closes it, as for sheet_open_text. The texts are read while it opens, not kept. */
void sheet_open_table(const char *title, const sheet_pair_t *pairs, size_t n);
/* The sheet's root object (for the host check's dump): the scrim, which holds the panel; NULL before
 * sheet_create. */
lv_obj_t *sheet_root(void);
/* Closes it (back, a swipe); an option sheet's fn gets -1, as for a tap
 * outside, so whoever opened it knows it is gone. */
void sheet_close(void);
bool sheet_is_open(void);
/* The first row from which its panel hides all that is under it to the screen's foot (under its rounded top corners),
 * or -1: closed, or a pop-up's card. nav cuts redraws there, so that nothing under it is drawn below. */
int32_t sheet_opaque_top(void);
/* How many times a sheet has closed on a choice (not a cancel): another count, and what a sheet can do may be done. */
uint32_t sheet_choices(void);
/* A sheet with rows too tall for the screen (taller than 800 - KIT_STATUS_H - 24) scrolls them under
 * its title. sheet_scrolls: the open one does; sheet_scrolled: and its rows are scrolled down from
 * their top (a swipe down then scrolls them back rather than closing the sheet). */
bool sheet_scrolls(void);
bool sheet_scrolled(void);

#endif
