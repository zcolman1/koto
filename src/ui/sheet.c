#include "src/ui/sheet.h"

#include <stdio.h>
#include <string.h>

#include "src/core/lang.h"
#include "lvgl.h"
#include "lvgl_private.h" /* lv_cover_check_info_t */
#include "src/core/utf8.h"
#include "src/ui/cplogic.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/gesture.h"
#include "src/ui/keyboard.h"
#include "src/ui/kit.h"
#include "src/ui/nighttint.h"
#include "src/ui/overscroll.h"
#include "src/ui/style.h"
#include "src/ui/theme.h"
#include "src/ui/touch.h"
#include "src/ui/ui.h"

#define SCREEN_W 480
#define SCREEN_H 800
#define SCRIM_OPA 102     /* 40 % black */
#define GRABBER_W 44
#define GRABBER_H 5
#define GRABBER_R 3
#define GRABBER_Y 8       /* its top: it is centred at y 10.5 */
#define TITLE_Y 20        /* the title band's top, clear of the grabber */
#define TITLE_BAND_H 56   /* the title is centred in it */
#define HEAD_H (TITLE_Y + TITLE_BAND_H) /* the grabber and the title band; the content starts here */
#define LABEL_ROW_H 44    /* a section label */
#define BODY_GAP 16       /* under a body paragraph */
#define TEXT_W (SCREEN_W - 2 * KIT_MARGIN)
#define DOT_D 24          /* a CHECK row's colour dot, left of its text */
#define TICK_D 36         /* a checked row's tick: the check in an accent disc */
#define SLOT_GAP 16       /* between a row's text and the icon or value at its right */
#define VALUE_GAP 8       /* between a value and the chevron */
#define VALUE_MAX_W 200
#define STACK_ROW_H 108   /* a VALUE row with its value under the text */
#define STEPPER_PILL_W 136 /* a stepper row's minus and plus: pills like the value sheet's */
#define STEPPER_PILL_H 80
#define STEPPER_H (STEPPER_PILL_H + 2 * 12)
#define PANEL_MAX_H (SCREEN_H - KIT_STATUS_H - 24) /* a sheet with rows: taller content scrolls its rows */
/* A pop-up (sheet_pop_from): a card that grows out of its button. */
#define POP_W_MIN 260
#define POP_W_MAX 456   /* the card is as wide as its widest row, up to this; a longer row wraps */
#define POP_EDGE 12     /* the least from the card to the screen's edges */
#define POP_PAD 8       /* above the first row and below the last */
#define POP_SEED 48     /* around the button (its text and some room, if wider): what the card grows from and shrinks to */
#define POP_TEXT_PAD 14 /* around a button's text (Subscribed) */
#define POP_BAND 56     /* the top band that holds the button, centred on it, and a small title: not a row */
#define POP_TITLE_GAP 8 /* from the title to the button */
#define POP_CORNER 8    /* from the button to the card's right edge, when the card ends there */
#define POP_IN_MS 192
#define POP_OUT_MS 120
#define POP_SCRIM 102   /* 40 % black, as a sheet */
#define ROW_TEXT_W (sh.w - 2 * KIT_MARGIN)
/* A value sheet: the value large, a thin track with a knob under it (the number and the track both take the drag),
 * and the minus and plus as wide pills under them. */
#define SLIDER_X KIT_MARGIN /* the drag area */
#define SLIDER_W (SCREEN_W - 2 * KIT_MARGIN)
#define SLIDER_GAP 0   /* from the title band to the number */
#define VAL_NUM_H 56   /* the number's band */
#define VAL_BAND_H 52  /* the track's band, under the number */
#define SLIDER_H (VAL_NUM_H + VAL_BAND_H) /* the drag area's height */
#define VAL_TRACK_X 40 /* the track in the panel: the knob's centre runs from end to end */
#define VAL_TRACK_W (SCREEN_W - 2 * VAL_TRACK_X)
#define VAL_TRACK_H 10
#define VAL_KNOB 32
#define VAL_KNOB_HELD 40 /* the knob while a finger has the slider */
#define VAL_STEP_GAP 12  /* from the drag area to the pills */
#define VAL_STEP_H 80
#define VAL_PILL_GAP 12  /* between the pills */
#define VAL_ROW_H (VAL_STEP_GAP + VAL_STEP_H + 8) /* the pills' row */
#define VAL_DOCK_H HEAD_H /* a docked value sheet (sheet_value_opts_t.dock): the grabber and the title band show */
#define VAL_DOCK_UP 24    /* a docked sheet comes back up once the finger has gone this far up */
#define VAL_DOCK_CLOSE 32 /* and closes for a swipe down this far: the screen's edge is under it */
#define FIELD_H 72       /* typed entry's field, centred in the drag area */
#define SLIDER_R 20
#define SLIDE_SLOP 8   /* a drag is the slider's once the finger is this far across (cpanel.c) */
#define TAP_SLOP 16    /* a release this near its press, without a slide, is a tap on the track */
/* A held minus or plus: the volume keys' timing (src/app/keyrepeat.h, which the UI does not include). */
#define REPEAT_DELAY_MS 400
#define REPEAT_EVERY_MS 125
/* Typed entry (sheet_value_opts_t's keypad): the number sits in a chip with a pencil, and a tap on it opens the
 * field in the slider's place, its unit at its right, the hint in the minus and plus row's. */
#define RESET_H 44   /* Reset's pill in the title band */
#define RESET_PAD 14
#define CHIP_H 52
#define CHIP_PAD 18
#define CHIP_GAP 8
#define FIELD_PAD 18
#define FIELD_MAX 10
#define UNIT_GAP 8

static struct {
	lv_obj_t *scrim, *panel, *list;
	lv_obj_t *cover; /* on the screen, draws nothing: the panel's word there (on_cover) */
	bool slide_wait; /* the panel slides in after the frame that shows the scrim */
	lv_obj_t *body; /* the body paragraph, or NULL */
	lv_obj_t *row_text[SHEET_MAX_ROWS]; /* each row's text label (a stepper's value), or NULL */
	lv_obj_t *row_tick[SHEET_MAX_ROWS]; /* each check row's tick, shown when checked; NULL otherwise */
	role_t row_role[SHEET_MAX_ROWS];    /* each check row's text role while unchecked (checked: the accent) */
	lv_obj_t *row_dot[SHEET_MAX_ROWS];  /* each check row's colour dot, or NULL; row_dot_rgb its colour untinted */
	uint32_t row_dot_rgb[SHEET_MAX_ROWS];
	bool keep_open, pend_keep; /* check rows report their tap and the sheet stays (sheet_set_keep_open) */
	bool in_place, pend_in_place; /* this open shows at its place at once, no slide (sheet_set_in_place) */
	bool text;      /* a text sheet: a tap anywhere closes it */
	bool dark;      /* this sheet is the always-dark set */
	bool pend_dark; /* for the next open */
	char pend_body[640]; /* for the next open */
	int32_t place; /* the panel's y once it has slid in */
	bool pop;        /* this sheet is a pop-up: a card grown out of a button */
	int32_t w;       /* the rows' width: the screen's, or the card's */
	lv_obj_t *content; /* a pop-up's: holds still while the panel, which clips it, grows around it */
	lv_area_t from, to; /* a pop-up's seed and its card */
	lv_obj_t *btn; /* the button, drawn again on the card while it is up; NULL once it has gone */
	lv_area_t pend_vis, chain_vis; /* what shows of the button: its children, not its target */
	lv_obj_t *pend_obj, *chain_obj;
	lv_area_t pend_btn, chain_btn; /* the button, for the next open; for one opened by a pop-up's fn */
	bool pend_pop, chain_pop;
	lv_obj_t *ghost; /* the shape of a closed pop-up, shrinking back into its button */
	lv_area_t ghost_at;
	int32_t h;     /* its content's height */
	sheet_fn fn;
	void *ud;
	uint32_t choices;
} sh;

/* The value sheet (sheet_open_value): one value on a slider, with a minus and a plus. */
static struct {
	bool on, pend; /* this sheet is one; the next open is one */
	int lo, hi, value, zero;
	void (*text)(int v, char *buf, size_t n);
	void (*changed)(int v);
	lv_obj_t *track, *fill, *num[2]; /* the drag area (the number and the track), the fill; num[0] the number */
	lv_obj_t *bar, *knob;            /* the track and its knob, in the drag area */
	lv_obj_t *chip;                  /* the number's row: with typed entry a chip with a pencil */
	bool reset, pend_reset;          /* a Reset button (sheet_set_value_reset), for this sheet and the next */
	int reset_to, pend_reset_to;
	lv_obj_t *reset_btn, *reset_l;
	int reset_dim;                   /* the button's look: -1 not set yet, 1 dimmed (at reset_to), 0 lit */
	int32_t track_y;                 /* the drag area's top in the panel */
	int32_t x0, y0;                  /* the press on the track */
	bool pressing, sliding;
	lv_timer_t *repeat;              /* a held minus or plus */
	int dir;                         /* its step */
	bool log, grow;                  /* sheet_value_opts_t */
	uint32_t t0;                     /* the press on the minus or plus */
	int keypad;                      /* sheet_value_opts_t: typed entry's scale; 0: none */
	char unit[8];
	lv_obj_t *steps;                 /* the minus and plus row */
	lv_obj_t *field, *unit_l, *hint; /* typed entry: the field, its unit, the line under it */
	keyboard_t *kb;                  /* the number pad, made (in the panel) at the first entry */
	bool typing;                     /* the field and the pad show in the slider's place */
	bool clear;                      /* sheet_value_opts_t: no shade behind it */
	bool dock, docked;               /* sheet_value_opts_t: a swipe down docks it; it is docked */
	lv_obj_t *dock_num;              /* the value in the title band, while docked */
	void (*closed)(void);            /* sheet_value_opts_t: told when it goes */
	bool settle;                     /* sheet_value_opts_t: changed hears the value once the finger lets go */
	int told;                        /* settle: the value changed heard last */
} val;

/* The custom sheet (sheet_open_custom): the caller's content under the title, then one Done row. */
static struct {
	bool on, pend;
	int32_t (*build)(lv_obj_t *panel, int32_t y);
	int32_t y, h; /* the content's top in the panel, and its height */
} cus;

/* The table sheet (sheet_open_table): labels and values under the title. Read while the sheet is built. */
static struct {
	bool pend;
	const sheet_pair_t *pairs;
	size_t n;
} tab;
#define TAB_LABEL_W 136 /* the label column at its narrowest; the values start after it */
#define TAB_PAD 6       /* above and below a pair */

static void stop_repeat(void) {
	if (val.repeat) lv_timer_delete(val.repeat);
	val.repeat = NULL;
}

bool sheet_is_open(void) {
	return sh.scrim && !lv_obj_has_flag(sh.scrim, LV_OBJ_FLAG_HIDDEN);
}

uint32_t sheet_choices(void) {
	return sh.choices;
}

int32_t sheet_opaque_top(void) {
	if (!sheet_is_open() || sh.pop || !sh.panel || lv_obj_has_flag(sh.panel, LV_OBJ_FLAG_HIDDEN)) return -1;
	return sh.panel->coords.y1 + KIT_R_SHEET;
}

/* LVGL draws the top layer, where the sheet is, over a screen it has drawn whole: it looks for what hides an area among
 * the screen's own objects only. So the page, all of it but the rows in sight, was drawn under the panel in each frame
 * of its slide. This object stands in front of the screen's others while a sheet is open and says it hides what the
 * panel does: the page is drawn down to there, and nothing under the panel. */
static void on_cover(lv_event_t *e) {
	lv_cover_check_info_t *info = lv_event_get_param(e);
	int32_t top = sheet_opaque_top();
	if (info->res == LV_COVER_RES_MASKED) return;
	info->res = top >= 0 && info->area->y1 >= top ? LV_COVER_RES_COVER : LV_COVER_RES_NOT_COVER;
}

static void cover_show(bool on) {
	if (!sh.cover) return;
	lv_display_t *d = lv_obj_get_display(sh.cover);
	lv_display_enable_invalidation(d, false); /* it draws nothing */
	lv_obj_set_flag(sh.cover, LV_OBJ_FLAG_HIDDEN, !on);
	if (on) lv_obj_move_foreground(sh.cover);
	lv_display_enable_invalidation(d, true);
}

/* Takes the panel off the screen and deletes it once the event or callback that may be running on
 * one of its rows is over. Each open builds its own panel, so the dark and the theme set never
 * meet on one object. */
static void on_btn_gone(lv_event_t *e) {
	(void)e;
	sh.btn = NULL;
}

static void retire(void) {
	if (sh.btn) {
		lv_obj_remove_event_cb(sh.btn, on_btn_gone);
		sh.btn = NULL;
	}
	if (!sh.panel) return;
	lv_anim_delete(sh.panel, NULL);
	sh.slide_wait = false;
	stop_repeat();
	val.on = val.pressing = val.sliding = false;
	cus.on = false;
	val.track = val.fill = val.num[0] = val.num[1] = val.bar = val.knob = val.chip = val.reset_btn = val.reset_l = NULL;
	val.dock_num = NULL;
	val.docked = false;
	val.steps = val.field = val.unit_l = val.hint = NULL;
	val.kb = NULL; /* goes with the panel */
	val.typing = false;
	lv_obj_add_flag(sh.panel, LV_OBJ_FLAG_HIDDEN);
	lv_obj_delete_async(sh.panel);
	sh.panel = sh.content = sh.list = sh.body = NULL;
	memset(sh.row_text, 0, sizeof sh.row_text);
	memset(sh.row_tick, 0, sizeof sh.row_tick);
	memset(sh.row_dot, 0, sizeof sh.row_dot);
}

static void ghost_start(const lv_area_t *at);

/* Hides it and gives fn the choice; fn is forgotten first, so it runs once
 * and may open another sheet. */
static void finish(int choice) {
	sheet_fn fn = sh.fn;
	void *ud = sh.ud;
	bool pop = sh.panel && sh.pop;
	lv_area_t at = {0};
	if (pop) lv_obj_get_coords(sh.panel, &at);
	lv_area_t btn = sh.chain_btn;
	sh.fn = NULL;
	sh.ud = NULL;
	if (sh.scrim) lv_obj_add_flag(sh.scrim, LV_OBJ_FLAG_HIDDEN);
	cover_show(false);
	retire();
	if (pop) ghost_start(&at); /* fn runs now, not after it: the choice takes effect at once */
	bool was_chain = sh.chain_pop;
	if (pop) {
		sh.chain_btn = btn;
		sh.chain_pop = true; /* a sheet fn opens pops out of the same button */
	}
	if (choice >= 0) sh.choices++;
	if (fn) fn(ud, choice);
	sh.chain_pop = was_chain;
}

void sheet_close(void) {
	if (sheet_is_open()) finish(-1);
}

static void on_outside(lv_event_t *e) {
	(void)e;
	finish(-1);
}

static void dock_set(bool on);

static void on_panel(lv_event_t *e) {
	(void)e;
	if (val.on && val.docked) { /* a tap on the docked bar: back up */
		dock_set(false);
		return;
	}
	if (sh.text) {
		finish(-1);
		return;
	}
	if (!sh.pop) return;
	lv_point_t pt = {0}; /* the top band holds the button, and a tap on the button closes it */
	lv_indev_t *in = lv_indev_active();
	if (in) lv_indev_get_point(in, &pt);
	if (pt.y < sh.to.y1 + POP_BAND) finish(-1);
}

static void on_option(lv_event_t *e) {
	int choice = (int)(intptr_t)lv_event_get_user_data(e);
	if (sh.keep_open && choice >= 0 && choice < SHEET_MAX_ROWS && sh.row_tick[choice]) {
		if (sh.fn) sh.fn(sh.ud, choice); /* a check row of a sheet that stays: fn re-ticks with sheet_set_checked */
		return;
	}
	finish(choice);
}

/* A step: fn hears it and the sheet stays, so a step can follow a step. */
/* The shared styles come in two sets (style.h). What this file makes itself takes the sheet's set
 * directly. The kit's builders take the theme set; for a dark sheet the dark set's style is put on
 * top of that (a style added later wins), so one builder serves both. */
static void set_bg(lv_obj_t *o, role_t r) {
	if (sh.dark) style_bg_dark(o, r);
	else style_bg(o, r);
}

static void set_pressed(lv_obj_t *o, role_t r) {
	if (sh.dark) style_apply_dark(o, PROP_BG, r, LV_STATE_PRESSED);
	else style_apply(o, PROP_BG, r, LV_STATE_PRESSED);
}

static void set_border(lv_obj_t *o, role_t r) {
	if (sh.dark) style_apply_dark(o, PROP_BORDER, r, 0);
	else style_apply(o, PROP_BORDER, r, 0);
}

static void set_text(lv_obj_t *l, const lv_font_t *font, role_t r) {
	if (sh.dark) style_text_dark(l, font, r);
	else style_text(l, font, r);
}

static void over_text(lv_obj_t *l, role_t r) {
	if (sh.dark) style_text_dark(l, NULL, r);
}

static void over_bg(lv_obj_t *o, role_t r) {
	if (sh.dark) style_bg_dark(o, r);
}

/* One line of text in the panel's coordinates; vertically centred in a band of height band. */
static lv_obj_t *line(lv_obj_t *parent, const lv_font_t *font, role_t role, int32_t x, int32_t y, int32_t band,
	int32_t w, const char *text) {
	lv_obj_t *l = kit_label(parent, font, role, w);
	over_text(l, role);
	lv_obj_set_pos(l, x, y + (band - lv_font_get_line_height(font)) / 2);
	lv_label_set_text(l, text ? text : "");
	return l;
}

static lv_obj_t *icon(lv_obj_t *parent, const lv_font_t *font, const char *glyph, role_t role) {
	lv_obj_t *l = kit_icon(parent, font, glyph, role);
	over_text(l, role);
	return l;
}

static int32_t glyph_w(const lv_font_t *font, const char *glyph) {
	return lv_text_get_width(glyph, (uint32_t)strlen(glyph), font, 0);
}

/* A bare child: no style of its own, not scrollable, not clickable. */
static lv_obj_t *plain(lv_obj_t *parent, int32_t x, int32_t y, int32_t w, int32_t h) {
	lv_obj_t *o = lv_obj_create(parent);
	lv_obj_remove_style_all(o);
	lv_obj_set_pos(o, x, y);
	lv_obj_set_size(o, w, h);
	lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	return o;
}

/* A row that takes a press: pressed colour while down, calls cb on a click. */
static lv_obj_t *pressable_row(lv_obj_t *parent, int32_t y, lv_event_cb_t cb, void *ud) {
	lv_obj_t *r = plain(parent, 0, y, sh.w, SHEET_ROW_H);
	lv_obj_add_flag(r, LV_OBJ_FLAG_CLICKABLE);
	set_pressed(r, ROLE_PRESSED);
	if (sh.pop) lv_obj_set_style_radius(r, KIT_R_SHEET, 0); /* the press follows the card's corners */
	lv_obj_add_event_cb(r, cb, LV_EVENT_CLICKED, ud);
	return r;
}

/* A stepper's minus or plus held: steps again every REPEAT_EVERY_MS after REPEAT_DELAY_MS (the
 * value sheet's timer and direction; a rows sheet has no value sheet). */
static void stepper_tick(lv_timer_t *t) {
	if (sh.fn) sh.fn(sh.ud, val.dir);
	lv_timer_set_period(t, REPEAT_EVERY_MS);
}

/* The press steps once and arms the repeat; the release, or the press lost, stops it. */
static void on_step(lv_event_t *e) {
	lv_event_code_t code = lv_event_get_code(e);
	if (code == LV_EVENT_PRESSED) {
		stop_repeat();
		val.dir = (int)(intptr_t)lv_event_get_user_data(e);
		if (sh.fn) sh.fn(sh.ud, val.dir);
		if (sheet_is_open()) val.repeat = lv_timer_create(stepper_tick, REPEAT_DELAY_MS, NULL);
	} else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST || code == LV_EVENT_INDEV_RESET) {
		stop_repeat();
	}
}

/* A stepper's minus or plus: a filled pill, a glyph centred, darker while down. */
static void step_target(lv_obj_t *row, const char *glyph, int32_t x, int choice) {
	lv_obj_t *t = plain(row, x, (STEPPER_H - STEPPER_PILL_H) / 2, STEPPER_PILL_W, STEPPER_PILL_H);
	lv_obj_set_style_radius(t, LV_RADIUS_CIRCLE, 0);
	lv_obj_add_flag(t, LV_OBJ_FLAG_CLICKABLE);
	set_bg(t, ROLE_PRESSED);
	set_pressed(t, ROLE_KEY_DOWN);
	lv_obj_add_event_cb(t, on_step, LV_EVENT_ALL, (void *)(intptr_t)choice);
	lv_obj_center(icon(t, &icons_r28, glyph, ROLE_TEXT));
}

/* The line under a row, inset 24 from the left. */
static void hairline(lv_obj_t *row, int32_t row_h) {
	if (sh.pop) return;
	over_bg(kit_hairline(row, KIT_MARGIN, row_h - 1, sh.w - KIT_MARGIN, ROLE_SEP_CARD), ROLE_SEP_CARD);
}

/* One entry of rows, at y in the list. A hairline closes it when the next entry is a row too. */
static int32_t build_row(lv_obj_t *list, int32_t y, const sheet_row_t *rows, size_t i, size_t n) {
	const sheet_row_t *r = &rows[i];
	if (r->kind == SHEET_ROW_LABEL) {
		lv_obj_t *row = plain(list, 0, y, sh.w, LABEL_ROW_H);
		/* Close to the rows it names. */
		over_text(kit_section_label(row, r->text ? r->text : "", KIT_MARGIN,
			LABEL_ROW_H - lv_font_get_line_height(type_caption) - 6), ROLE_TEXT_DIM);
		return LABEL_ROW_H;
	}
	if (r->kind == SHEET_ROW_STEPPER) {
		/* Not pressable itself: the minus, the value and the plus, in that order. */
		lv_obj_t *row = plain(list, 0, y, sh.w, STEPPER_H);
		step_target(row, ICON_MINUS, KIT_MARGIN, SHEET_STEP_DOWN);
		int32_t vx = KIT_MARGIN + STEPPER_PILL_W;
		lv_obj_t *v = line(row, type_display, ROLE_TEXT, vx, 0, STEPPER_H, sh.w - 2 * vx, r->text);
		lv_obj_set_style_text_align(v, LV_TEXT_ALIGN_CENTER, 0);
		step_target(row, ICON_PLUS, sh.w - KIT_MARGIN - STEPPER_PILL_W, SHEET_STEP_UP);
		sh.row_text[i] = v;
		if (i + 1 < n && rows[i + 1].kind != SHEET_ROW_LABEL) hairline(row, STEPPER_H);
		return STEPPER_H;
	}
	lv_obj_t *row = pressable_row(list, y, on_option, (void *)(intptr_t)i);
	int32_t reserved = 0; /* at the right of the text: the icon or the value */
	int32_t text_x = KIT_MARGIN;
	int32_t row_h = SHEET_ROW_H;
	int32_t text_band = SHEET_ROW_H;
	if (r->kind == SHEET_ROW_CHECK) {
		reserved = TICK_D + SLOT_GAP;
		lv_obj_t *t = plain(row, sh.w - KIT_MARGIN - TICK_D, (SHEET_ROW_H - TICK_D) / 2, TICK_D, TICK_D);
		lv_obj_set_style_radius(t, LV_RADIUS_CIRCLE, 0);
		set_bg(t, ROLE_ACCENT_FILL);
		lv_obj_center(icon(t, &icons_r24, ICON_CHECK, ROLE_ON_ACCENT));
		if (!r->checked) lv_obj_add_flag(t, LV_OBJ_FLAG_HIDDEN);
		sh.row_tick[i] = t;
		if (r->dot) { /* a local colour: night mode's tint follows it while it shows (dots_retint) */
			lv_obj_t *d = plain(row, KIT_MARGIN, (SHEET_ROW_H - DOT_D) / 2, DOT_D, DOT_D);
			lv_obj_set_style_radius(d, LV_RADIUS_CIRCLE, 0);
			sh.row_dot[i] = d;
			sh.row_dot_rgb[i] = r->dot & 0xFFFFFF;
			lv_obj_set_style_bg_color(d, nighttint_color(sh.row_dot_rgb[i]), 0);
			lv_obj_set_style_bg_opa(d, LV_OPA_COVER, 0);
			text_x += DOT_D + SLOT_GAP;
			reserved += DOT_D + SLOT_GAP;
		}
	} else if (r->kind == SHEET_ROW_VALUE) {
		int32_t cw = 0, gap = 0; /* no_caret: the value ends at the margin */
		bool has = r->value && r->value[0];
		int32_t vw = has ? glyph_w(type_secondary, r->value) + 2 : 0; /* a little over, so it does not dot */
		bool stacked = r->stack && vw > VALUE_MAX_W;
		int32_t extra = 0; /* a stacked value too wide for one line wraps onto a second */
		if (stacked) {
			int32_t avail = ROW_TEXT_W - (r->no_caret ? 0 : glyph_w(&icons_r24, ICON_CARET_RIGHT) + SLOT_GAP);
			if (vw > avail) extra = lv_font_get_line_height(type_secondary);
			row_h = STACK_ROW_H + extra;
			text_band = SHEET_ROW_H - 8;
			lv_obj_set_height(row, row_h);
		}
		if (!r->no_caret) {
			cw = glyph_w(&icons_r24, ICON_CARET_RIGHT);
			gap = VALUE_GAP;
			lv_obj_align(icon(row, &icons_r24, ICON_CARET_RIGHT, ROLE_TEXT_FAINT), LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
			reserved = cw + SLOT_GAP;
		}
		if (stacked) {
			lv_obj_t *v = line(row, type_secondary, ROLE_TEXT_DIM, KIT_MARGIN, SHEET_ROW_H - 24,
				STACK_ROW_H - (SHEET_ROW_H - 24) - 8, ROW_TEXT_W - reserved, r->value);
			if (extra) {
				lv_label_set_long_mode(v, LV_LABEL_LONG_MODE_WRAP);
				lv_obj_set_height(v, LV_SIZE_CONTENT);
			}
		} else if (has) {
			if (vw > VALUE_MAX_W) vw = VALUE_MAX_W;
			int32_t x = sh.w - KIT_MARGIN - cw - gap - vw;
			line(row, type_secondary, ROLE_TEXT_DIM, x, 0, SHEET_ROW_H, vw, r->value);
			reserved = sh.w - x + SLOT_GAP - KIT_MARGIN;
		}
	}
	/* An action too long for the line ("Unsubscribe and delete downloads") wraps onto a second, the row taller. */
	bool wrap = r->kind == SHEET_ROW_ACTION && r->text && glyph_w(type_body, r->text) > ROW_TEXT_W - reserved;
	if (wrap) {
		row_h = text_band = SHEET_ROW_H + lv_font_get_line_height(type_body);
		lv_obj_set_height(row, row_h);
	}
	role_t text_role = r->dim ? ROLE_TEXT_DIM : r->red ? ROLE_REMOVE : ROLE_TEXT;
	sh.row_role[i] = text_role;
	if (r->kind == SHEET_ROW_CHECK && r->checked) text_role = ROLE_ACCENT; /* the choice in force reads at a glance */
	sh.row_text[i] = line(row, type_body, text_role, text_x, 0, text_band, ROW_TEXT_W - reserved, r->text);
	if (wrap) {
		lv_label_set_long_mode(sh.row_text[i], LV_LABEL_LONG_MODE_WRAP);
		lv_obj_set_height(sh.row_text[i], LV_SIZE_CONTENT);
		lv_obj_set_y(sh.row_text[i], (SHEET_ROW_H - lv_font_get_line_height(type_body)) / 2);
	}
	if (r->dim || (r->kind == SHEET_ROW_VALUE && r->no_caret)) { /* inert: no press, no feedback */
		lv_obj_remove_flag(row, LV_OBJ_FLAG_CLICKABLE);
	}
	if (i + 1 < n && rows[i + 1].kind != SHEET_ROW_LABEL) hairline(row, row_h);
	return row_h;
}

/* ---- the table sheet ------------------------------------------------------- */

/* The table's pairs at y in the panel; their height. */
static int32_t build_table(lv_obj_t *p, int32_t y) {
	int32_t top = y, col = TAB_LABEL_W; /* wide enough for the widest label, the values keeping half the width */
	for (size_t i = 0; i < tab.n; i++) {
		if (!tab.pairs[i].label) continue;
		lv_point_t size;
		lv_text_get_size(&size, tab.pairs[i].label, type_secondary, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
		if (size.x + SLOT_GAP > col) col = size.x + SLOT_GAP;
	}
	if (col > TEXT_W / 2) col = TEXT_W / 2;
	for (size_t i = 0; i < tab.n; i++) {
		const sheet_pair_t *e = &tab.pairs[i];
		if (!e->label) { /* a heading: close to the pairs it names, as a section label row is */
			over_text(kit_section_label(p, e->value ? e->value : "", KIT_MARGIN,
				y + LABEL_ROW_H - lv_font_get_line_height(type_caption) - 6), ROLE_TEXT_DIM);
			y += LABEL_ROW_H;
			continue;
		}
		lv_obj_t *k = lv_label_create(p);
		set_text(k, type_secondary, ROLE_TEXT_DIM);
		lv_label_set_long_mode(k, LV_LABEL_LONG_MODE_DOTS);
		lv_obj_set_size(k, col - SLOT_GAP, lv_font_get_line_height(type_secondary)); /* one line: dots, not a wrap */
		lv_obj_set_pos(k, KIT_MARGIN, y + TAB_PAD);
		lv_obj_remove_flag(k, LV_OBJ_FLAG_CLICKABLE);
		lv_label_set_text(k, e->label);
		lv_obj_t *v = lv_label_create(p);
		set_text(v, type_secondary, ROLE_TEXT);
		lv_label_set_long_mode(v, LV_LABEL_LONG_MODE_WRAP);
		lv_obj_set_width(v, TEXT_W - col);
		lv_obj_set_pos(v, KIT_MARGIN + col, y + TAB_PAD);
		lv_obj_remove_flag(v, LV_OBJ_FLAG_CLICKABLE);
		lv_label_set_text(v, e->value ? e->value : "");
		lv_obj_update_layout(v);
		y += (int32_t)lv_obj_get_height(v) + 2 * TAB_PAD;
	}
	return y - top;
}

/* ---- the value sheet ------------------------------------------------------- */

static void paint_value(void) {
	if (!val.track) return;
	int32_t x, w, k; /* the fill's left and width, and the knob's centre, on the track */
	if (val.log) { /* zero == lo: the fill runs from the left end to the value's place */
		x = 0;
		w = k = val.value <= val.lo ? 0 : cp_pos_log(val.value, val.lo, val.hi, VAL_TRACK_W, 0);
	} else {
		cp_span(val.value, val.zero, val.lo, val.hi, VAL_TRACK_W, 0, &x, &w);
		k = cp_fill_w(val.value, val.lo, val.hi, VAL_TRACK_W, 0);
	}
	lv_obj_set_pos(val.fill, x, 0);
	lv_obj_set_width(val.fill, w);
	lv_obj_set_flag(val.fill, LV_OBJ_FLAG_HIDDEN, w == 0);
	int32_t d = val.pressing && val.sliding ? VAL_KNOB_HELD : VAL_KNOB;
	lv_obj_set_size(val.knob, d, d);
	lv_obj_set_pos(val.knob, VAL_TRACK_X - SLIDER_X + k - d / 2, VAL_NUM_H + (VAL_BAND_H - d) / 2);
	char t[32];
	val.text(val.value, t, sizeof t);
	lv_label_set_text(val.num[0], t);
	if (val.dock_num) lv_label_set_text(val.dock_num, t);
	int dim = val.value == val.reset_to;
	if (val.reset_l && dim != val.reset_dim) {
		val.reset_dim = dim;
		set_text(val.reset_l, NULL, dim ? ROLE_TEXT_FAINT : ROLE_ACCENT);
		lv_obj_set_state(val.reset_btn, LV_STATE_DISABLED, dim);
	}
}

/* The value becomes v (clamped): shown, and changed hears it. False when it was v already. */
static bool set_value(int v) {
	v = v < val.lo ? val.lo : v > val.hi ? val.hi : v;
	if (v == val.value) return false;
	val.value = v;
	paint_value();
	if (val.changed && !val.settle) val.changed(v);
	return true;
}

/* settle: the finger has let go (or the value was set at once): changed hears the value, if it is new to it. */
static void settled(void) {
	if (!val.settle || val.value == val.told) return;
	val.told = val.value;
	if (val.changed) val.changed(val.value);
}

/* A step of the held target; the repeat ends at an end. */
static void repeat_tick(lv_timer_t *t) {
	int step = val.grow ? sheet_grow_step(lv_tick_elaps(val.t0), val.lo, val.hi) : 1;
	if (!set_value(val.value + val.dir * step)) {
		stop_repeat();
		return;
	}
	lv_timer_set_period(t, REPEAT_EVERY_MS);
}

/* The minus or plus: the press steps once and arms the repeat; the release, or the press lost (a
 * move off it, the swipe down taking the touch), stops it. */
static void on_value_step(lv_event_t *e) {
	lv_event_code_t code = lv_event_get_code(e);
	if (code == LV_EVENT_PRESSED) {
		stop_repeat();
		val.dir = (int)(intptr_t)lv_event_get_user_data(e);
		val.t0 = lv_tick_get();
		if (set_value(val.value + val.dir)) val.repeat = lv_timer_create(repeat_tick, REPEAT_DELAY_MS, NULL);
	} else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST || code == LV_EVENT_INDEV_RESET) {
		stop_repeat();
		settled();
	}
}

/* The value under x (the screen's), on the track. */
static int value_at(int32_t x) {
	if (val.log) return cp_value_at_log(x - VAL_TRACK_X, val.lo, val.hi, VAL_TRACK_W, 0);
	return cp_value_at(x - VAL_TRACK_X, val.lo, val.hi, VAL_TRACK_W, 0);
}

static void typing(bool on);

/* The track: once the finger has gone SLIDE_SLOP across, the value follows it (sheet_touch gives the
 * swipe down no part of a touch that starts here); a press released near where it began, without
 * a slide, sets the value there. */
static void on_track(lv_event_t *e) {
	lv_event_code_t code = lv_event_get_code(e);
	lv_indev_t *pointer = lv_indev_active();
	lv_point_t p = {0};
	if (pointer) lv_indev_get_point(pointer, &p);
	bool on_chip = val.keypad && val.chip && p.y < sh.place + val.track_y + VAL_NUM_H;
	if (code == LV_EVENT_PRESSED) {
		val.pressing = true;
		val.sliding = false;
		val.x0 = p.x;
		val.y0 = p.y;
		if (on_chip) lv_obj_add_state(val.chip, LV_STATE_PRESSED);
	} else if (code == LV_EVENT_PRESSING && val.pressing) {
		if (!val.sliding && LV_ABS(p.x - val.x0) <= SLIDE_SLOP) return;
		bool was = val.sliding;
		val.sliding = true;
		if (val.chip) lv_obj_remove_state(val.chip, LV_STATE_PRESSED);
		if (!set_value(value_at(p.x)) && !was) paint_value(); /* the knob grows */
	} else if (code == LV_EVENT_RELEASED && val.pressing) {
		val.pressing = false;
		bool tap = !val.sliding && LV_ABS(p.x - val.x0) <= TAP_SLOP && LV_ABS(p.y - val.y0) <= TAP_SLOP;
		bool chip_tap = tap && val.keypad && val.chip && val.y0 < sh.place + val.track_y + VAL_NUM_H;
		if (val.chip) lv_obj_remove_state(val.chip, LV_STATE_PRESSED);
		if (chip_tap) typing(true); /* a tap on the number types one */
		else if (tap) set_value(value_at(p.x));
		paint_value();
		settled();
	} else if (code == LV_EVENT_PRESS_LOST || code == LV_EVENT_INDEV_RESET) {
		val.pressing = false;
		if (val.chip) lv_obj_remove_state(val.chip, LV_STATE_PRESSED);
		paint_value();
		settled();
	}
}

/* The value's number, large, centred over the track; with typed entry in a chip, a pencil after it. */
static lv_obj_t *value_num(lv_obj_t *parent) {
	lv_obj_t *c = val.chip = plain(parent, 0, (VAL_NUM_H - CHIP_H) / 2, LV_SIZE_CONTENT, CHIP_H);
	lv_obj_set_align(c, LV_ALIGN_TOP_MID);
	lv_obj_set_flex_flow(c, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(c, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_t *l = lv_label_create(c);
	set_text(l, type_display, ROLE_TEXT);
	lv_label_set_text(l, "");
	if (val.keypad) {
		lv_obj_set_style_radius(c, LV_RADIUS_CIRCLE, 0);
		lv_obj_set_style_pad_hor(c, CHIP_PAD, 0);
		lv_obj_set_style_pad_column(c, CHIP_GAP, 0);
		set_bg(c, ROLE_PRESSED);
		set_pressed(c, ROLE_KEY_DOWN);
		icon(c, &icons_r24, ICON_PENCIL_SIMPLE, ROLE_TEXT_DIM);
	}
	return l;
}

static void on_reset(lv_event_t *e) {
	(void)e;
	typing(false);
	set_value(val.reset_to);
	settled();
}

/* Reset, at the title band's right. */
static void build_reset(lv_obj_t *p) {
	lv_obj_t *b = val.reset_btn = plain(p, 0, TITLE_Y + (TITLE_BAND_H - RESET_H) / 2, LV_SIZE_CONTENT, RESET_H);
	lv_obj_set_align(b, LV_ALIGN_TOP_RIGHT);
	lv_obj_set_x(b, -(KIT_MARGIN - RESET_PAD));
	lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
	lv_obj_set_style_pad_hor(b, RESET_PAD, 0);
	lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
	set_pressed(b, ROLE_PRESSED);
	lv_obj_add_event_cb(b, on_reset, LV_EVENT_CLICKED, NULL);
	lv_obj_t *l = val.reset_l = lv_label_create(b);
	set_text(l, type_secondary, ROLE_ACCENT);
	lv_label_set_text(l, tr("Reset"));
	lv_obj_center(l);
	val.reset_dim = -1;
}

/* A pill in the steps row: the minus or the plus. */
static lv_obj_t *step_pill(lv_obj_t *row, int32_t x, int32_t w) {
	lv_obj_t *t = plain(row, x, VAL_STEP_GAP, w, VAL_STEP_H);
	lv_obj_set_style_radius(t, LV_RADIUS_CIRCLE, 0);
	lv_obj_add_flag(t, LV_OBJ_FLAG_CLICKABLE);
	set_bg(t, ROLE_PRESSED);
	set_pressed(t, ROLE_KEY_DOWN);
	return t;
}

/* ---- typed entry ----------------------------------------------------------- */

static void hint_set(const char *text, bool warn) {
	lv_label_set_text(val.hint, text);
	set_text(val.hint, NULL, warn ? ROLE_REMOVE : ROLE_TEXT_DIM);
}

/* "From 20 Hz to 20 kHz", in the value's own words. */
static void hint_range(bool warn) {
	char lo[32], hi[32], t[160];
	val.text(val.lo, lo, sizeof lo);
	val.text(val.hi, hi, sizeof hi);
	snprintf(t, sizeof t, tr("From %1$s to %2$s"), lo, hi);
	hint_set(t, warn);
}

static void on_typed(void *ud);

/* Done only with something typed; the hint plain again once the text changes. */
static void field_sync(void) {
	if (val.kb) keyboard_set_action_enabled(val.kb, lv_textarea_get_text(val.field)[0] != '\0');
	hint_range(false);
}

/* The field and the pad in the slider's place (on), or back. The panel grows by the pad, which sits
 * under the content, and rises so the pad's bottom is the screen's. */
static void typing(bool on) {
	if (!val.field || on == val.typing) return;
	val.typing = on;
	lv_obj_set_flag(val.track, LV_OBJ_FLAG_HIDDEN, on);
	lv_obj_set_flag(val.steps, LV_OBJ_FLAG_HIDDEN, on);
	lv_obj_set_flag(val.field, LV_OBJ_FLAG_HIDDEN, !on);
	if (val.unit_l) lv_obj_set_flag(val.unit_l, LV_OBJ_FLAG_HIDDEN, !on);
	lv_obj_set_flag(val.hint, LV_OBJ_FLAG_HIDDEN, !on);
	if (on) {
		if (!val.kb) {
			val.kb = keyboard_create(sh.panel, val.field, tr("Done"), on_typed, NULL);
			if (val.kb) {
				lv_obj_align(keyboard_obj(val.kb), LV_ALIGN_TOP_LEFT, 0, sh.h);
				keyboard_set_page(val.kb, KBD_PAGE_PAD);
			}
		}
		char t[32];
		sheet_typed_text(val.value, val.keypad, t, sizeof t);
		lv_textarea_set_placeholder_text(val.field, t);
		lv_textarea_set_text(val.field, "");
		field_sync();
		lv_obj_add_state(val.field, LV_STATE_FOCUSED);
		lv_obj_set_height(sh.panel, sh.h + KBD_H);
		sh.place = SCREEN_H - KBD_H - sh.h;
	} else {
		lv_obj_remove_state(val.field, LV_STATE_FOCUSED);
		lv_obj_set_height(sh.panel, sh.h + KIT_R_SHEET);
		sh.place = SCREEN_H - sh.h;
	}
	if (val.kb) keyboard_show(val.kb, on);
	lv_obj_set_y(sh.panel, sh.place);
}

/* Done: the typed number becomes the value and the slider comes back, or the hint says why not. */
static void on_typed(void *ud) {
	(void)ud;
	int v;
	switch (sheet_typed_value(lv_textarea_get_text(val.field), val.keypad, val.lo, val.hi, &v)) {
	case SHEET_TYPED_OK:
		typing(false);
		set_value(v);
		settled();
		break;
	case SHEET_TYPED_RANGE:
		hint_range(true);
		break;
	default:
		hint_set(tr("Not a number"), true);
		break;
	}
}

static void on_field(lv_event_t *e) {
	(void)e;
	field_sync();
}

/* The field, its unit and the hint, hidden. */
static void build_entry(lv_obj_t *p) {

	int32_t uw = val.unit[0] ? glyph_w(type_headline, val.unit) + 2 : 0;
	int32_t pad = FIELD_PAD + (uw ? uw + UNIT_GAP : 0); /* both sides: the number stays centred */
	lv_obj_t *f = val.field = lv_textarea_create(p);
	lv_obj_set_pos(f, SLIDER_X, val.track_y + (SLIDER_H - FIELD_H) / 2);
	lv_obj_set_size(f, SLIDER_W, FIELD_H);
	lv_textarea_set_one_line(f, true);
	lv_textarea_set_max_length(f, FIELD_MAX);
	lv_textarea_set_accepted_chars(f, "0123456789.-");
	set_text(f, type_headline, ROLE_TEXT);
	if (sh.dark) style_apply_dark(f, PROP_TEXT, ROLE_TEXT_FAINT, LV_PART_TEXTAREA_PLACEHOLDER);
	else style_apply(f, PROP_TEXT, ROLE_TEXT_FAINT, LV_PART_TEXTAREA_PLACEHOLDER);
	set_bg(f, ROLE_PRESSED);
	lv_obj_set_style_text_align(f, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_set_style_radius(f, SLIDER_R, 0);
	lv_obj_set_style_border_width(f, 0, 0);
	lv_obj_set_style_border_width(f, 0, LV_STATE_FOCUSED);
	lv_obj_set_style_outline_width(f, 0, LV_STATE_FOCUS_KEY);
	lv_obj_set_style_pad_hor(f, pad, 0);
	lv_obj_set_style_pad_ver(f, (FIELD_H - lv_font_get_line_height(type_headline)) / 2, 0);
	lv_obj_set_scrollbar_mode(f, LV_SCROLLBAR_MODE_OFF);
	if (sh.dark) style_apply_dark(f, PROP_BORDER, ROLE_ACCENT, LV_PART_CURSOR | LV_STATE_FOCUSED);
	else style_apply(f, PROP_BORDER, ROLE_ACCENT, LV_PART_CURSOR | LV_STATE_FOCUSED);
	lv_obj_set_style_border_width(f, 2, LV_PART_CURSOR | LV_STATE_FOCUSED);
	/* A steady cursor: a blinking one is an endless animation, which keeps the main loop waking. */
	lv_obj_set_style_anim_duration(f, 0, LV_PART_CURSOR | LV_STATE_FOCUSED);
	lv_obj_remove_flag(f, LV_OBJ_FLAG_SCROLL_ON_FOCUS);
	lv_obj_add_event_cb(f, on_field, LV_EVENT_VALUE_CHANGED, NULL);
	lv_obj_add_flag(f, LV_OBJ_FLAG_HIDDEN);
	if (uw) {
		val.unit_l = line(p, type_headline, ROLE_TEXT_DIM, SLIDER_X + SLIDER_W - FIELD_PAD - uw, val.track_y, SLIDER_H,
			uw, val.unit);
		lv_obj_add_flag(val.unit_l, LV_OBJ_FLAG_HIDDEN);
	}
	val.hint = line(p, type_secondary, ROLE_TEXT_DIM, KIT_MARGIN, val.track_y + SLIDER_H, VAL_ROW_H, TEXT_W, "");
	lv_obj_set_style_text_align(val.hint, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_add_flag(val.hint, LV_OBJ_FLAG_HIDDEN);
}

/* The number and the slider and, under them, the minus and the plus, from y in the panel; their height. */
static int32_t build_value(lv_obj_t *p, int32_t y) {
	val.track_y = y + SLIDER_GAP;
	val.track = plain(p, SLIDER_X, val.track_y, SLIDER_W, SLIDER_H);
	lv_obj_add_flag(val.track, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_OVERFLOW_VISIBLE | TOUCH_FLAG_DRAGS); /* the knob's ends */
	touch_set_read_at_frame(val.track);
	lv_obj_add_event_cb(val.track, on_track, LV_EVENT_ALL, NULL);
	if (val.dock) { /* the value in the title band, centred, while docked (before Reset, which is over the band) */
		lv_obj_t *band = plain(p, 0, TITLE_Y, SCREEN_W, TITLE_BAND_H);
		val.dock_num = lv_label_create(band);
		set_text(val.dock_num, type_headline, ROLE_TEXT);
		lv_label_set_text(val.dock_num, "");
		lv_obj_center(val.dock_num);
		lv_obj_add_flag(val.dock_num, LV_OBJ_FLAG_HIDDEN);
	}
	if (val.reset) build_reset(p);
	val.num[0] = value_num(val.track);
	val.bar = plain(val.track, VAL_TRACK_X - SLIDER_X, VAL_NUM_H + (VAL_BAND_H - VAL_TRACK_H) / 2, VAL_TRACK_W, VAL_TRACK_H);
	lv_obj_set_style_radius(val.bar, LV_RADIUS_CIRCLE, 0);
	set_bg(val.bar, ROLE_PRESSED);
	val.fill = plain(val.bar, 0, 0, 0, VAL_TRACK_H);
	lv_obj_set_style_radius(val.fill, LV_RADIUS_CIRCLE, 0);
	set_bg(val.fill, ROLE_CTL_FILL);
	val.knob = plain(val.track, 0, 0, VAL_KNOB, VAL_KNOB);
	lv_obj_set_style_radius(val.knob, LV_RADIUS_CIRCLE, 0);
	set_bg(val.knob, ROLE_WHITE);
	lv_obj_set_style_shadow_width(val.knob, 10, 0);
	lv_obj_set_style_shadow_offset_y(val.knob, 2, 0);
	lv_obj_set_style_shadow_opa(val.knob, LV_OPA_40, 0);
	lv_obj_set_style_shadow_color(val.knob, lv_color_black(), 0);
	paint_value();

	/* The minus and the plus, a half each. */
	lv_obj_t *row = val.steps = plain(p, 0, val.track_y + SLIDER_H, SCREEN_W, VAL_ROW_H);
	int32_t w = (SCREEN_W - 2 * KIT_MARGIN - VAL_PILL_GAP) / 2;
	for (int i = 0; i < 2; i++) {
		int32_t x = i ? SCREEN_W - KIT_MARGIN - w : KIT_MARGIN;
		lv_obj_t *t = step_pill(row, x, w);
		lv_obj_add_event_cb(t, on_value_step, LV_EVENT_ALL, (void *)(intptr_t)(i ? 1 : -1));
		lv_obj_center(icon(t, &icons_r28, i ? ICON_PLUS : ICON_MINUS, ROLE_TEXT));
	}
	if (val.keypad) build_entry(p);
	return SLIDER_GAP + SLIDER_H + VAL_ROW_H;
}

static void slide_y(void *panel, int32_t y) {
	lv_obj_set_y(panel, y);
}

static int32_t lerp(int32_t a, int32_t b, int32_t v) {
	return a + (b - a) * v / 1024;
}

/* A spring: there in two thirds of the time, a little past, and back on its place at the last step. It ends where
 * its moves on a card do: a tail of steps under a pixel would redraw the whole card, frame after frame, the same. */
#define POP_STEPS 11
static const int16_t POP_SPRING[POP_STEPS + 1] = {0, 140, 395, 629, 802, 914, 978, 1011, 1025, 1030, 1028, 1024};

static int32_t pop_path(const lv_anim_t *a) {
	int32_t t = lv_map(a->act_time, 0, a->duration, 0, POP_STEPS * 64);
	int32_t i = t >> 6, f = t & 63;
	int32_t v = i >= POP_STEPS ? POP_SPRING[POP_STEPS] : POP_SPRING[i] + (POP_SPRING[i + 1] - POP_SPRING[i]) * f / 64;
	return a->start_value + (a->end_value - a->start_value) * v / 1024;
}

/* The card at v of the way from its seed (0) to its place (1024). The rows hold still and it uncovers them; they come
 * up as it does. Opacity on the content, not a layer: a layer would cost a full redraw of the card per frame. */
static void pop_set(int32_t v) {
	int32_t x1 = lerp(sh.from.x1, sh.to.x1, v), y1 = lerp(sh.from.y1, sh.to.y1, v);
	int32_t x2 = lerp(sh.from.x2, sh.to.x2, v), y2 = lerp(sh.from.y2, sh.to.y2, v);
	lv_obj_set_pos(sh.panel, x1, y1);
	lv_obj_set_size(sh.panel, x2 - x1 + 1, y2 - y1 + 1);
	lv_obj_set_pos(sh.content, sh.to.x1 - x1, sh.to.y1 - y1);
	int32_t o = (v - 256) * 255 / 512;
	lv_obj_set_style_opa(sh.content, o < 0 ? 0 : o > 255 ? 255 : (lv_opa_t)o, 0);
}

static void pop_step(void *panel, int32_t v) {
	(void)panel;
	pop_set(v);
}

/* The panel from y 800 to its place, easing out. Its clock starts one refresh in and it runs at once: the next
 * frame moves the panel, as any later one does. */
static void slide_start(void) {
	lv_anim_t a;
	lv_anim_init(&a);
	lv_anim_set_var(&a, sh.panel);
	lv_anim_set_exec_cb(&a, sh.pop ? pop_step : slide_y);
	lv_anim_set_values(&a, sh.pop ? 0 : SCREEN_H, sh.pop ? 1024 : sh.place);
	lv_anim_set_duration(&a, sh.pop ? POP_IN_MS : SHEET_SLIDE_MS);
	lv_anim_set_path_cb(&a, sh.pop ? pop_path : lv_anim_path_ease_out);
	lv_anim_t *run = lv_anim_start(&a);
	if (run) run->act_time = LV_DEF_REFR_PERIOD;
	lv_timer_ready(lv_anim_get_timer());
}

/* The frame that first shows the scrim is the whole screen, 21 ms on the R1. The slide waits for it to be on the
 * panel: on the clock, that frame would throw the panel up by 150 px. */
static void on_refr_ready(lv_event_t *e) {
	(void)e;
	if (!sh.slide_wait) return;
	sh.slide_wait = false;
	if (sh.panel) slide_start();
}

/* The sheet's panel comes in once the frame under way is out; at once when SHEET_SLIDE_MS is 0. */
static void slide_in(void) {
	if (sh.pop) {
		pop_set(SHEET_SLIDE_MS <= 0 ? 1024 : 0);
		sh.slide_wait = SHEET_SLIDE_MS > 0;
		return;
	}
	if (SHEET_SLIDE_MS <= 0 || sh.in_place) {
		lv_obj_set_y(sh.panel, sh.place);
		return;
	}
	lv_obj_set_y(sh.panel, SCREEN_H);
	sh.slide_wait = true;
}

/* A docked value sheet down to its title band, or back up to its place, sliding from where it is. */
static void dock_set(bool on) {
	val.docked = on;
	sh.place = on ? SCREEN_H - VAL_DOCK_H : SCREEN_H - sh.h;
	if (val.dock_num) lv_obj_set_flag(val.dock_num, LV_OBJ_FLAG_HIDDEN, !on);
	lv_anim_delete(sh.panel, NULL);
	if (SHEET_SLIDE_MS <= 0) {
		lv_obj_set_y(sh.panel, sh.place);
		return;
	}
	lv_anim_t a;
	lv_anim_init(&a);
	lv_anim_set_var(&a, sh.panel);
	lv_anim_set_exec_cb(&a, slide_y);
	lv_anim_set_values(&a, lv_obj_get_y(sh.panel), sh.place);
	lv_anim_set_duration(&a, SHEET_SLIDE_MS);
	lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
	a.act_time = 16; /* a refresh: the next frame already moves, rather than showing the start again */
	lv_anim_start(&a);
}

/* A swipe down on the panel: it follows the finger and closes past the pull-down's threshold (a
 * flick, or 200 px), else goes back; a value sheet that docks docks instead, and closes from there. A docked one comes
 * back up for a tap on it or a drag up. A list scrolled down scrolls back first. */
static struct {
	pulldown_t pd;
	bool touching, mine, pulling;
	int32_t y0; /* the press, for a docked sheet's drag up */
} pull;

bool sheet_touch(bool pressed, int32_t x, int32_t y, uint32_t now) {
	if (!sheet_is_open() || !sh.panel) {
		pull.touching = pressed;
		pull.mine = pull.pulling = false;
		return false;
	}
	if (pressed && !pull.touching) { /* a fresh press: the sheet's if it is on the panel, once it is in place */
		pull.y0 = y;
		pull.mine = sh.pop ? x >= sh.to.x1 && x <= sh.to.x2 && y >= sh.to.y1 && y <= sh.to.y2 /* no swipe: its rows only */
			: y >= sh.place && !lv_anim_get(sh.panel, NULL) && !sh.slide_wait;
		bool scrolled = sh.list && lv_obj_get_scroll_y(sh.list) > 0 && y >= sh.place + lv_obj_get_y(sh.list);
		bool on_slider = val.on && x >= SLIDER_X && x < SLIDER_X + SLIDER_W && y >= sh.place + val.track_y &&
			y < sh.place + val.track_y + SLIDER_H; /* the slider's, the whole touch */
		bool on_custom = cus.on && y >= sh.place + cus.y && y < sh.place + cus.y + cus.h; /* rollers drag */
		bool on_pad = val.typing && val.kb && keyboard_owns_touch(val.kb, x, y); /* a slide across the keys */
		if (!sh.pop && pull.mine && !scrolled && !on_slider && !on_pad && !on_custom) pulldown_reset(&pull.pd, 0, sh.place); /* only a press on the panel begins one */
		else pulldown_reset(&pull.pd, INT32_MIN, INT32_MAX); /* none for this touch */
	}
	pull.touching = pressed;
	if (!pull.mine) return false;
	if (val.on && val.docked && pressed && !pull.pulling && pull.y0 - y > VAL_DOCK_UP) {
		lv_indev_t *p = lv_indev_active(); /* no tap on the panel at the release */
		if (p) {
			lv_indev_reset(p, NULL);
			lv_indev_wait_release(p);
		}
		pulldown_reset(&pull.pd, INT32_MIN, INT32_MAX);
		dock_set(false);
		return true;
	}
	int32_t dy;
	switch (pulldown_feed(&pull.pd, pressed, x, y, now, &dy)) {
	case SWIPE_BEGIN: {
		lv_indev_t *p = lv_indev_active(); /* the row under the finger does not click */
		if (p) {
			lv_indev_reset(p, NULL);
			lv_indev_wait_release(p);
		}
		pull.pulling = true;
		touch_set_gesture_active(true);
		lv_obj_set_y(sh.panel, sh.place + dy);
		break;
	}
	case SWIPE_MOVE:
		if (pull.pulling) lv_obj_set_y(sh.panel, sh.place + dy);
		break;
	case SWIPE_COMMIT:
		pull.pulling = false;
		if (val.on && val.dock && !val.docked) dock_set(true);
		else sheet_close();
		break;
	case SWIPE_CANCEL:
		pull.pulling = false;
		if (val.on && val.docked && dy >= VAL_DOCK_CLOSE) sheet_close(); /* the bar has no room for the 200 px */
		else lv_obj_set_y(sh.panel, sh.place);
		break;
	default:
		break;
	}
	return true; /* a touch on the panel is the sheet's: nothing under it moves */
}

static int32_t row_need(const sheet_row_t *r) {
	if (!r->text || r->kind == SHEET_ROW_LABEL) return 0;
	int32_t need = 2 * KIT_MARGIN + glyph_w(type_body, r->text) + 2;
	if (r->kind == SHEET_ROW_CHECK) need += TICK_D + SLOT_GAP + (r->dot ? DOT_D + SLOT_GAP : 0);
	if (r->kind == SHEET_ROW_VALUE) {
		if (!r->no_caret) need += glyph_w(&icons_r24, ICON_CARET_RIGHT) + SLOT_GAP;
		if (r->value && r->value[0]) need += glyph_w(type_secondary, r->value) + 2 + VALUE_GAP;
	}
	return need;
}

/* A pop-up's header: capitals, as a section label is. */
static void pop_caps(const char *title, char *out, size_t n) {
	utf8_copy(out, n, title); /* cut between characters */
	for (char *c = out; *c; c++)
		if (*c >= 'a' && *c <= 'z') *c = (char)(*c - 'a' + 'A');
}

/* Where the card goes: around what shows of the button, which stays where it is. Sets the width (its widest row, or
 * what the button's line needs), the seed and the card. */
static int32_t pop_shape(const lv_area_t *vis, const char *title, const sheet_row_t *rows, size_t n, bool body) {
	int32_t cx = (vis->x1 + vis->x2) / 2, cy = (vis->y1 + vis->y2) / 2;
	int32_t vw = vis->x2 - vis->x1 + 1 + 2 * POP_TEXT_PAD, hw = vw > POP_SEED ? vw : POP_SEED;
	int32_t hx1 = cx - hw / 2, hx2 = hx1 + hw - 1;
	int32_t edge = SCREEN_W - POP_EDGE - 1;
	if (hx2 > edge) {
		hx1 -= hx2 - edge;
		hx2 = edge;
	}
	int32_t x2 = hx2 + POP_CORNER;
	if (x2 > edge) x2 = edge;
	int32_t room = x2 - hx1 + 1; /* of the card's width, from the button's left to the right edge */

	int32_t w = body ? POP_W_MAX : POP_W_MIN;
	char caps[96];
	pop_caps(title, caps, sizeof caps);
	int32_t head = KIT_MARGIN + glyph_w(type_caption, caps) + 2 + POP_TITLE_GAP + room;
	if (head > w) w = head;
	for (size_t i = 0; i < n; i++)
		if (row_need(&rows[i]) > w) w = row_need(&rows[i]);
	if (w > POP_W_MAX) w = POP_W_MAX;
	sh.w = w;

	int32_t x1 = x2 - w + 1;
	if (x1 < POP_EDGE) x1 = POP_EDGE; /* wider than fits to its left: it runs on past the button */
	int32_t top = cy - POP_BAND / 2;
	sh.to = (lv_area_t){x1, top, x1 + w - 1, top};
	sh.from = (lv_area_t){hx1, cy - POP_SEED / 2, hx2, cy + POP_SEED / 2 - 1};
	return top;
}

/* The one way a sheet opens. text is a text sheet's body (NULL for a sheet with rows); a sheet
 * with rows takes the pending body. The pending values are for this open only. */
static void present(const char *title, const char *text, const sheet_row_t *rows, size_t n, sheet_fn fn, void *ud) {
	/* Read first: a sheet this replaces hears of it below, and that must not change where this one opens. */
	bool pop = sh.pend_pop || sh.chain_pop;
	lv_area_t btn = sh.pend_pop ? sh.pend_btn : sh.chain_btn;
	lv_obj_t *btn_obj = sh.pend_pop ? sh.pend_obj : sh.chain_obj;
	lv_area_t vis = sh.pend_pop ? sh.pend_vis : sh.chain_vis;
	sh.pend_pop = false;
	sheet_close(); /* the one it replaces hears of it */
	retire();      /* ... and goes, with its slide, if it was only closing */
	if (sh.ghost) {
		lv_anim_delete(sh.ghost, NULL);
		lv_obj_delete(sh.ghost);
		sh.ghost = NULL;
	}
	sh.dark = sh.pend_dark;
	sh.pend_dark = false;
	sh.keep_open = sh.pend_keep;
	sh.pend_keep = false;
	sh.in_place = sh.pend_in_place;
	sh.pend_in_place = false;
	val.on = val.pend;
	val.pend = false;
	cus.on = cus.pend;
	cus.pend = false;
	bool table = tab.pend;
	tab.pend = false;
	sh.pop = pop && !val.on && !cus.on && !table; /* the pad, the rollers and Info keep their sheets */
	sh.w = SCREEN_W;
	int32_t top = sh.pop ? pop_shape(&vis, title, rows, n, text || sh.pend_body[0]) : 0;
	sh.text = text != NULL || table; /* a tap on the panel closes it too */
	sh.fn = fn;
	sh.ud = ud;
	const char *body = text ? text : (sh.pend_body[0] ? sh.pend_body : NULL);
	ui_toast_hide(); /* a toast would sit over a row */
	lv_obj_remove_flag(sh.scrim, LV_OBJ_FLAG_HIDDEN);
	cover_show(true);

	/* Taller than its content by the radius, so its bottom corners are off the screen. */
	lv_obj_t *p = sh.panel = plain(sh.scrim, 0, SCREEN_H, SCREEN_W, SCREEN_H);
	lv_obj_set_style_radius(p, KIT_R_SHEET, 0);
	if (val.on && val.clear) { /* no shade parts it from the page: a card, with a hairline round it */
		set_bg(p, ROLE_CARD);
		set_border(p, ROLE_SEP_CARD);
		lv_obj_set_style_border_width(p, 1, 0);
		lv_obj_set_style_pad_all(p, -1, 0); /* the border counts as padding: its content stays where any sheet's is */
	} else {
		set_bg(p, ROLE_SURFACE);
	}
	lv_obj_add_flag(p, LV_OBJ_FLAG_CLICKABLE); /* a tap on the title is not a tap outside */
	lv_obj_add_event_cb(p, on_panel, LV_EVENT_CLICKED, NULL);
	int32_t title_w = sh.pop ? sh.from.x1 - POP_TITLE_GAP - sh.to.x1 - KIT_MARGIN : ROW_TEXT_W;
	if (sh.pop) {
		sh.chain_btn = btn;
		sh.chain_obj = btn_obj;
		sh.chain_vis = vis;
		if (btn_obj && lv_obj_is_valid(btn_obj)) {
			sh.btn = btn_obj;
			lv_obj_add_event_cb(sh.btn, on_btn_gone, LV_EVENT_DELETE, NULL);
		}
		p = sh.content = plain(p, 0, 0, sh.w, 0);
		lv_obj_set_style_opa(p, 0, 0);
	}

	lv_obj_t *g = plain(p, (SCREEN_W - GRABBER_W) / 2, GRABBER_Y, GRABBER_W, GRABBER_H);
	lv_obj_set_style_radius(g, GRABBER_R, 0);
	set_bg(g, ROLE_TEXT_FAINT);
	if (sh.pop) lv_obj_add_flag(g, LV_OBJ_FLAG_HIDDEN);
	char caps[96];
	pop_caps(title, caps, sizeof caps);
	lv_obj_t *tl = sh.pop ? line(p, type_caption, ROLE_TEXT_DIM, KIT_MARGIN, 0, POP_BAND, title_w, caps)
		: line(p, type_headline, ROLE_TEXT, KIT_MARGIN, TITLE_Y, TITLE_BAND_H, title_w, title);

	int32_t y = HEAD_H; /* below the title band: the body, then the rows */
	if (sh.pop) {
		y = POP_BAND;
	}
	if (table) { /* the whole title (Info names the track): wrapped, the band growing by its extra lines */
		lv_label_set_long_mode(tl, LV_LABEL_LONG_MODE_WRAP);
		lv_obj_set_height(tl, LV_SIZE_CONTENT);
		lv_obj_update_layout(tl);
		y += (int32_t)lv_obj_get_height(tl) - lv_font_get_line_height(type_headline);
	}
	if (body) {
		lv_obj_t *b = lv_label_create(p);
		set_text(b, type_secondary, ROLE_TEXT);
		lv_label_set_long_mode(b, LV_LABEL_LONG_MODE_WRAP);
		lv_obj_set_width(b, ROW_TEXT_W);
		lv_obj_set_pos(b, KIT_MARGIN, y);
		lv_obj_remove_flag(b, LV_OBJ_FLAG_CLICKABLE);
		lv_label_set_text(b, body);
		lv_obj_update_layout(b);
		sh.body = b;
		y += (int32_t)lv_obj_get_height(b) + (text ? KIT_MARGIN : BODY_GAP);
	}
	if (val.on) y += build_value(p, y) + KIT_MARGIN / 2;
	if (table) y += build_table(p, y) + KIT_MARGIN;
	if (cus.on) {
		cus.y = y;
		cus.h = cus.build(p, y);
		y += cus.h + KIT_MARGIN / 2;
	}
	/* The rows are the panel's last child, in the order given. */
	lv_obj_t *list = sh.list = plain(p, 0, y, sh.w, 0);
	int32_t ry = 0;
	for (size_t i = 0; i < n; i++) ry += build_row(list, ry, rows, i, n);
	int32_t max_y = sh.pop ? SCREEN_H - POP_EDGE - POP_PAD - top : PANEL_MAX_H;
	if (n > 0 && y + ry > max_y) {
		/* Too tall to show whole: the grabber, the title and the body stay, the rows scroll under
		 * them (a drag on a row scrolls; the list takes a press between the rows' targets too). */
		int32_t lh = max_y - y < SHEET_ROW_H ? SHEET_ROW_H : max_y - y;
		lv_obj_set_height(list, lh);
		lv_obj_add_flag(list, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE | OVERSCROLL_FLAG_NO_TOP_PULL); /* the swipe down's */
		lv_obj_set_scroll_dir(list, LV_DIR_VER);
		lv_obj_set_scrollbar_mode(list, LV_SCROLLBAR_MODE_OFF);
		y += lh;
	} else {
		lv_obj_set_height(list, ry);
		y += ry;
	}

	if (sh.pop) {
		sh.h = y + POP_PAD;
		lv_obj_set_height(sh.content, sh.h);
		sh.to.y2 = top + sh.h - 1;
		sh.place = top;
		slide_in();
		return;
	}
	int32_t h = y; /* a text sheet's body already left KIT_MARGIN under it */
	if (h > SCREEN_H) h = SCREEN_H;
	lv_obj_set_height(p, h + KIT_R_SHEET);
	sh.h = h;
	sh.place = SCREEN_H - h;
	slide_in();
}

/* A style change (the warmth's among them) with the sheet open: its dots take the new tint. */
static void dots_retint(void) {
	for (int i = 0; i < SHEET_MAX_ROWS; i++)
		if (sh.row_dot[i]) lv_obj_set_style_bg_color(sh.row_dot[i], nighttint_color(sh.row_dot_rgb[i]), 0);
}

/* The scrim's black, down to the panel's rounded corners. Blending it behind the panel, which covers it, was most of
 * a tall sheet's frame (18 -> 9 ms on the R1). Drawn here, not as an object that follows the panel: resizing one would
 * redraw its whole area, the page above the panel too, every frame of the slide. */
static void on_scrim_draw(lv_event_t *e) {
	lv_area_t a = {0, 0, SCREEN_W - 1, SCREEN_H - 1};
	if (sh.panel) {
		lv_area_t c;
		lv_obj_get_coords(sh.panel, &c);
		if (!sh.pop && c.y1 + KIT_R_SHEET - 1 < a.y2) a.y2 = c.y1 + KIT_R_SHEET - 1;
	}
	lv_draw_rect_dsc_t d;
	lv_draw_rect_dsc_init(&d);
	d.bg_color = lv_color_black();
	d.bg_opa = sh.pop ? POP_SCRIM : SCRIM_OPA;
	if (val.on && val.clear) return; /* a live preview under it */
	lv_draw_rect(lv_event_get_layer(e), &d, &a);
}

/* A pop-up's button, on the card, undimmed. Not a copy: the real button, whatever it shows. */
static void on_scrim_post(lv_event_t *e) {
	if (sh.pop && sh.panel && sh.btn && lv_obj_is_visible(sh.btn)) lv_obj_redraw(lv_event_get_layer(e), sh.btn);
}

void sheet_create(void) {
	/* A full-screen layer over everything, black at 40 %: it takes every press while the sheet
	 * shows, so a tap outside the panel closes the sheet and reaches nothing under it. It appears
	 * at once; only the panel slides. */
	sh.scrim = lv_obj_create(lv_layer_top());
	lv_obj_remove_style_all(sh.scrim);
	lv_obj_set_size(sh.scrim, SCREEN_W, SCREEN_H);
	lv_obj_add_event_cb(sh.scrim, on_scrim_draw, LV_EVENT_DRAW_MAIN, NULL);
	lv_obj_add_event_cb(sh.scrim, on_scrim_post, LV_EVENT_DRAW_POST, NULL);
	lv_display_add_event_cb(lv_obj_get_display(sh.scrim), on_refr_ready, LV_EVENT_REFR_READY, NULL);
	lv_obj_remove_flag(sh.scrim, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(sh.scrim, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(sh.scrim, on_outside, LV_EVENT_CLICKED, NULL);
	lv_obj_add_flag(sh.scrim, LV_OBJ_FLAG_HIDDEN);
	sh.cover = plain(lv_screen_active(), 0, 0, SCREEN_W, SCREEN_H);
	lv_obj_add_flag(sh.cover, LV_OBJ_FLAG_HIDDEN);
	lv_obj_add_event_cb(sh.cover, on_cover, LV_EVENT_COVER_CHECK, NULL);
	style_listen(dots_retint);
}

/* ---- a closed pop-up shrinks back ---------------------------------------- */

static void ghost_step(void *g, int32_t v) {
	int32_t x1 = lerp(sh.ghost_at.x1, sh.from.x1, v), y1 = lerp(sh.ghost_at.y1, sh.from.y1, v);
	int32_t x2 = lerp(sh.ghost_at.x2, sh.from.x2, v), y2 = lerp(sh.ghost_at.y2, sh.from.y2, v);
	lv_obj_set_pos(g, x1, y1);
	lv_obj_set_size(g, x2 - x1 + 1, y2 - y1 + 1);
	int32_t o = (1024 - v) * 255 / 512;
	lv_obj_set_style_opa(g, o > 255 ? 255 : (lv_opa_t)o, 0);
}

static void ghost_done(lv_anim_t *a) {
	lv_obj_delete(a->var);
	sh.ghost = NULL;
}

/* Just the card's shape, without its rows: nothing to press in it, nothing to keep alive past fn. */
static void ghost_start(const lv_area_t *at) {
	if (SHEET_SLIDE_MS <= 0) return;
	if (sh.ghost) {
		lv_anim_delete(sh.ghost, NULL);
		lv_obj_delete(sh.ghost);
	}
	sh.ghost_at = *at;
	lv_obj_t *g = sh.ghost = plain(lv_layer_top(), at->x1, at->y1, at->x2 - at->x1 + 1, at->y2 - at->y1 + 1);
	lv_obj_set_style_radius(g, KIT_R_SHEET, 0);
	set_bg(g, ROLE_SURFACE);
	lv_anim_t a;
	lv_anim_init(&a);
	lv_anim_set_var(&a, g);
	lv_anim_set_exec_cb(&a, ghost_step);
	lv_anim_set_values(&a, 0, 1024);
	lv_anim_set_duration(&a, POP_OUT_MS);
	lv_anim_set_path_cb(&a, lv_anim_path_ease_in);
	lv_anim_set_completed_cb(&a, ghost_done);
	a.act_time = 16; /* a refresh: the next frame already moves, rather than showing the start again */
	lv_anim_start(&a);
}

void sheet_pop_from(lv_obj_t *from) {
	if (!from) return;
	lv_obj_get_coords(from, &sh.pend_btn);
	sh.pend_obj = from;
	sh.pend_vis = sh.pend_btn;
	if (lv_obj_get_child_count(from) > 0) { /* what shows: an icon or a text inside a larger target */
		lv_obj_get_coords(lv_obj_get_child(from, 0), &sh.pend_vis);
		for (uint32_t i = 1; i < lv_obj_get_child_count(from); i++) {
			lv_area_t c;
			lv_obj_get_coords(lv_obj_get_child(from, (int32_t)i), &c);
			if (c.x1 < sh.pend_vis.x1) sh.pend_vis.x1 = c.x1;
			if (c.y1 < sh.pend_vis.y1) sh.pend_vis.y1 = c.y1;
			if (c.x2 > sh.pend_vis.x2) sh.pend_vis.x2 = c.x2;
			if (c.y2 > sh.pend_vis.y2) sh.pend_vis.y2 = c.y2;
		}
	}
	sh.pend_pop = true;
}

lv_obj_t *sheet_root(void) {
	return sh.scrim;
}

void sheet_set_body(const char *body) {
	snprintf(sh.pend_body, sizeof sh.pend_body, "%s", body ? body : "");
}

void sheet_set_value_reset(int v) {
	val.pend_reset = true;
	val.pend_reset_to = v;
}

void sheet_set_dark(void) {
	sh.pend_dark = true;
}

bool sheet_scrolls(void) {
	return sheet_is_open() && sh.list && lv_obj_has_flag(sh.list, LV_OBJ_FLAG_SCROLLABLE);
}

bool sheet_scrolled(void) {
	return sheet_scrolls() && lv_obj_get_scroll_y(sh.list) > 0;
}

void sheet_open_rows(const char *title, const sheet_row_t *rows, size_t n, sheet_fn fn, void *ud) {
	if (!sh.scrim || !rows || n == 0) return;
	if (n > SHEET_MAX_ROWS) n = SHEET_MAX_ROWS;
	present(title, NULL, rows, n, fn, ud);
	sh.pend_body[0] = '\0'; /* for this sheet only */
}

void sheet_set_keep_open(void) {
	sh.pend_keep = true;
}

void sheet_set_in_place(void) {
	sh.pend_in_place = true;
}

void sheet_set_checked(size_t row, bool on) {
	if (!sheet_is_open() || row >= SHEET_MAX_ROWS || !sh.row_tick[row]) return;
	if (on) lv_obj_remove_flag(sh.row_tick[row], LV_OBJ_FLAG_HIDDEN);
	else lv_obj_add_flag(sh.row_tick[row], LV_OBJ_FLAG_HIDDEN);
	if (sh.row_text[row]) set_text(sh.row_text[row], NULL, on ? ROLE_ACCENT : sh.row_role[row]);
}

void sheet_set_row_text(size_t row, const char *text) {
	if (!sheet_is_open() || row >= SHEET_MAX_ROWS || !sh.row_text[row]) return;
	lv_label_set_text(sh.row_text[row], text ? text : "");
}

void sheet_update_body(const char *body) {
	if (!sheet_is_open() || !sh.body) return;
	lv_label_set_text(sh.body, body ? body : "");
}

void sheet_open(const char *title, const char *const *options, size_t n, sheet_fn fn, void *ud) {
	if (!options || n == 0) return;
	if (n > SHEET_MAX_ROWS) n = SHEET_MAX_ROWS;
	sheet_row_t rows[SHEET_MAX_ROWS];
	for (size_t i = 0; i < n; i++) rows[i] = (sheet_row_t){.kind = SHEET_ROW_ACTION, .text = options[i]};
	sheet_open_rows(title, rows, n, fn, ud);
}

/* The value sheet's fn: its closed, once. */
static void value_closed(void *ud, int choice) {
	(void)ud;
	(void)choice;
	settled(); /* a value it had not heard yet (the sheet went with a finger still down) */
	val.settle = false;
	void (*closed)(void) = val.closed;
	val.closed = NULL;
	if (closed) closed();
}

static void open_value(const char *title, int lo, int hi, int value, int zero, const sheet_value_opts_t *o,
	void (*text)(int v, char *buf, size_t n), void (*changed)(int v)) {
	if (!sh.scrim || !text || lo >= hi) return;
	if (val.on) settled(); /* a value sheet this replaces, while its fields are still its own */
	val.settle = false;
	val.lo = lo;
	val.hi = hi;
	val.value = value < lo ? lo : value > hi ? hi : value;
	val.zero = zero < lo ? lo : zero > hi ? hi : zero;
	val.text = text;
	val.changed = changed;
	val.log = o && o->log && lo > 0; /* before present(): the first paint */
	val.grow = o && o->grow;
	val.dock = o && o->dock; /* before present(): build_value reads it */
	val.clear = o && o->clear; /* ... and the panel is made for it */

	val.keypad = o && o->keypad > 0 ? o->keypad : 0;
	snprintf(val.unit, sizeof val.unit, "%s", o && o->unit ? o->unit : "");
	if (val.log) val.zero = lo;
	val.reset = val.pend_reset;
	val.reset_to = val.pend_reset_to < lo ? lo : val.pend_reset_to > hi ? hi : val.pend_reset_to;
	val.pend_reset = false;
	val.pend = true;
	present(title, NULL, NULL, 0, value_closed, NULL); /* (the sheet it replaces hears first: then these) */
	val.closed = o ? o->closed : NULL;
	val.settle = o && o->settle;
	val.told = val.value;
	sh.pend_body[0] = '\0'; /* as for a sheet with rows */
}

void sheet_open_value(const char *title, int lo, int hi, int value, int zero,
	void (*text)(int v, char *buf, size_t n), void (*changed)(int v)) {
	open_value(title, lo, hi, value, zero, NULL, text, changed);
}

void sheet_open_value_ex(const char *title, int lo, int hi, int value, int zero, const sheet_value_opts_t *o,
	void (*text)(int v, char *buf, size_t n), void (*changed)(int v)) {
	open_value(title, lo, hi, value, zero, o, text, changed);
}

void sheet_open_text(const char *title, const char *body) {
	if (!sh.scrim) return;
	present(title, body ? body : "", NULL, 0, NULL, NULL);
}

void sheet_open_table(const char *title, const sheet_pair_t *pairs, size_t n) {
	if (!sh.scrim) return;
	tab.pairs = pairs;
	tab.n = pairs ? n : 0;
	tab.pend = true;
	present(title, NULL, NULL, 0, NULL, NULL);
	tab.pairs = NULL; /* built: not kept */
	tab.n = 0;
	sh.pend_body[0] = '\0'; /* as for a sheet with rows */
}

void sheet_open_custom(const char *title, int32_t (*build)(lv_obj_t *panel, int32_t y), const char *done,
	sheet_fn fn, void *ud) {
	if (!sh.scrim || !build) return;
	cus.build = build;
	cus.pend = true; /* before present(): it builds the content */
	sheet_row_t row = {.kind = SHEET_ROW_ACTION, .text = done};
	present(title, NULL, &row, 1, fn, ud);
	sh.pend_body[0] = '\0';
}
