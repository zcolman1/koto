#include "src/app/clock.h"
#include "src/ui/cpanel.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h> /* strcasecmp */
#include <time.h>

#include "lvgl_private.h" /* lv_cover_check_info_t, the display's invalidated areas, the running transitions */
#include "src/core/lang.h"
#include "src/core/prefs.h"
#include "src/core/utf8.h"
#include "src/device/display.h" /* DISPLAY_BRIGHTNESS_MIN/MAX only: the panel never calls the display */
#include "src/ui/backdrop.h"
#include "src/ui/cpkit.h"
#include "src/ui/cplogic.h"
#include "src/ui/cptiles.h"
#include "src/ui/cpwidgets.h"
#include "src/ui/fbsnap.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/gesture.h"
#include "src/ui/kit.h"
#include "src/ui/locklogic.h"
#include "src/ui/lockscreen.h"
#include "src/ui/minibar.h"
#include "src/ui/nav.h"
#include "src/ui/nighttint.h"
#include "src/ui/nplogic.h"
#include "src/ui/nowplaying.h"
#include "src/ui/scr_dac_usb.h"
#include "src/ui/scr_queue.h"
#include "src/ui/scr_settings.h"
#include "src/ui/sheet.h"
#include "src/ui/sleepsheet.h"
#include "src/ui/statusbar.h"
#include "src/ui/style.h"
#include "src/ui/theme.h"
#include "src/ui/thumbs.h"
#include "src/ui/touch.h"
#include "src/ui/uiidle.h"
#include "src/ui/trackmeta.h"
#include "src/ui/ui.h"

#define W 480
#define H 800 /* the screen: the scrim's height, and the slide's speed (SLIDE_MS for H px) */
#define SLIDE_MS 200 /* the whole height; shorter distances take less */
#define PULL_LOCK 16 /* px before a drag is the panel's: past a tap's wobble, and no more lost to the finger than that */
#define SLIDE_SLOP 8 /* a slider moves once the finger is this far across from the press */
#define PUSH_FLICK_MIN 48 /* or a flick of this many px ... */
#define PUSH_FLICK_SPEED 600 /* ... at 0.6 px/ms, as swipe back */
#define TAP_SLOP 24 /* a press on the scrim that moves this far is a drag, not the tap that closes */

/* The drop: its top PANEL_R px are above the screen, so only its bottom corners show rounded. */
#define PANEL_R 28
#define CP_SCRIM_OPA 102 /* 40 % black over what is under the panel, the whole time it shows */

/* The colours are the dark set's white and black (night mode tints them) at these alphas, in both appearances. */

/* The brightness line, centred at SLIDER_CY: the sun, then the track. Its target is the whole row. */
#define SLIDER_CY 88
#define SLIDER_ROW_H 64
#define SUN_X 28
#define TRACK_X 74
#define TRACK_W (W - 28 - TRACK_X)
#define TRACK_H 6
#define KNOB 26

/* The toggles: rows of four circles, centred across the width, the labels under them. */
#define TOG 80
#define TOG_PITCH 108
#define TOG_X0 ((W - 3 * TOG_PITCH - TOG) / 2)
#define TOG_Y0 136
#define TOG_ROW 130
#define LABEL_GAP 8
#define LABEL_W 104

/* The bottom row, from the panel's bottom edge (h): the hairline, the date and the three glyphs. */
#define HAIR_UP 108
#define BTN 64 /* a glyph's square: the date stops short of the three */
#define BTN_PITCH 80 /* glyph centre to centre: the targets meet, no gap between them */
#define BTN_CX (W - 16 - BTN / 2) /* Power's glyph centre; Settings and USB BTN_PITCH and 2 x BTN_PITCH left */
#define BTN_CY 64 /* the glyphs' centres, up from the bottom edge */
#define BTN_TOP (HAIR_UP - 1) /* the targets: from under the hairline ... */
#define BTN_FOOT 16 /* ... to this far over the bottom edge (the grabber's target overlaps it, over USB's) */
#define BTN_H (BTN_TOP - BTN_FOOT)
#define DATE_X 28
#define USB_LIT 56 /* the circle behind the USB glyph while the card is the computer's */
#define HP_RING 48  /* the headphones' battery ring, between the date and USB */
#define HP_RING_W 4
#define HP_LOW 10   /* the ring's arc goes red at this percent or less */
#define HP_TAP 8    /* the ring's target reaches this far past it */

/* The cover's blur, built for the tallest panel (full screen) and its corners' rows, and cut to the one shown. Its brightest is held to this WCAG
 * luminance, so a label at OPA_NAME (white at 70 % over black, 0xB3B3B3, luminance 0.451) reads at 4.9:1 over all of
 * it, as the lock screen holds its dim text: (0.451 + 0.05) / 4.9 - 0.05. */
#define BD_ROWS (H + PANEL_R)
#define BD_MAX_LUM 0.052
#define BD_STILL_MS 300 /* built while the panel is closed, once the UI has been still this long */
/* Light: its darkest held to this, so a label black at OPA_LIGHT_NAME (over white 0x262626, luminance 0.019, and
 * darker over anything darker) reads at 4.9:1 over all of it: 4.9 x (0.019 + 0.05) - 0.05. A grey is held lighter,
 * to BD_LIGHT_GREY_LUM (backdrop_tune_t.grey_floor), so a grey cover's panel stays light; colours go between. */
#define BD_LIGHT_MIN_LUM 0.29
#define BD_LIGHT_GREY_LUM 0.56

/* Full screen (cpanel.full): the screen's height, square corners. Its volume slider (cpanel.volume) sits under
 * brightness, and the tiles move down VOL_SHIFT for it. */
#define VOL_SHIFT 76
#define BAR_VOL_GAP 12 /* the bars' more: 24 px between them, where the lines' 76 left 12 */

/* The bar style (cpanel.slider bar): a pill across the panel, white at OPA_OFF, the fill at OPA_ON, its narrowest a
 * circle; the glyph at its left, white on the track and black where the fill covers it. */
#define BAR_X 24
#define BAR_W (W - 2 * BAR_X)
#define BAR_H 64
#define BAR_ICON_X 22
#define NUDGE_UNITS 5 /* One volume: a step to the host for each of these the drag moves */

/* The widgets: full-width rows, no cards, each under a hairline, between the last tile row's labels' foot (LABELS_FOOT
 * under the row's top) and the bottom row's hairline, the same space over, between and under them (cp_widgets_spread). */
#define LABELS_FOOT (TOG + LABEL_GAP + 18) /* the labels' baseline: type_caption's 23 px line, 5 under it */

#define GRAB_W 44
#define GRAB_H 5
#define GRAB_UP 22 /* the bar's top, from the bottom edge */
#define GRAB_TARGET_W 160
#define GRAB_TARGET_UP 32

/* A slider, brightness or volume: its target (the row in the line style, the pill itself in the bar style), the
 * track, the fill and the line's knob (NULL for a bar). */
typedef enum { SLIDER_BRIGHTNESS, SLIDER_VOLUME } slider_kind_t;
typedef struct {
	lv_obj_t *row, *track, *fill, *knob;
	slider_kind_t kind;
	int lo, hi, value;
	int v0;     /* the value at the press */
	int32_t x0; /* the press's x */
	bool pressing;
	bool sliding; /* the finger went SLIDE_SLOP across: the drag is the slider's */
	int nudged;   /* One volume: the steps sent to the host this press */
	int32_t drag_w; /* the fill under the finger while sliding: smooth, where the value steps */
} slider_t;

/* A tile: the circle, its icon and the label under it; lit, dimmed and the state as last shown. */
typedef struct {
	lv_obj_t *obj, *glyph, *name;
	bool on, dim;
	bool plain_on; /* the state is the plain "On" (the tile is lit and the name stays) */
	char state[100]; /* a Wi-Fi network's name is the longest; the label cuts it with "..." */
} tile_t;

static struct {
	lv_obj_t *root;  /* the scrim: the whole screen, its black's alpha following the drop */
	lv_obj_t *drop;  /* the panel: PANEL_R px taller than h, its top above the screen */
	lv_obj_t *body;  /* in the drop, PANEL_R down: everything shown, in panel coordinates */
	lv_obj_t *grid, *hair, *date, *settings, *power, *grab;
	lv_obj_t *usb, *usb_glyph; /* the USB button: lit while the card is the computer's */
	lv_obj_t *hp, *hp_arc; /* the headphones' battery: a ring round their glyph (the target holds both), hidden while none reports */
	bool usb_open;             /* the USB sheet is the sheet open */
	ui_system_t usb_as;        /* what it shows: usb_storage, usb_connectable and usb */
	bool ready, shown, disabled; /* shown: from show() until a slide ends closed; disabled: blocked during setup/loading */
	int32_t y;         /* the panel's top, -h (closed) ... 0 */
	int rows;          /* cpanel.rows */
	int32_t h;         /* cp_panel_h(rows) */
	slider_t brightness, volume;
	bool full, bar, vol_on; /* cpanel.full, cpanel.slider == bar, cpanel.volume */
	int32_t r;              /* the drop's corners: PANEL_R, 0 in full screen */
	int vol_step;           /* as ui_status_volume last said */
	bool vol_host;          /* the USB DAC's One volume: the host has the level */
	tile_t tile[CPT_COUNT];
	bool shuffle;        /* as ui_now_playing last said, for the Shuffle and Repeat tiles */
	int repeat;          /* a repeat_t: 0 off, 1 one, 2 all */
	edgepull_t down, up; /* the drag down from the status bar's band, the swipe up on the panel */
	bool touching;       /* the last reading was pressed */
	bool claim;          /* this touch began in the band, so its readings are ours */
	bool blocked;        /* a sheet was open during this touch: the drag down is not for it */
	bool pulling;        /* the drag down has the panel */
	bool swallow;        /* this touch met a slide: the rest of it is nobody's */
	/* The backdrop: bd_img shows bd_px, the blur of bd_key's cover at bd_warmth, while bd_key is want_key; or with
	 * no picture to show (bd_grad), the fallback gradient for a panel bd_h tall from bd_top. */
	lv_obj_t *bd_img;
	uint16_t *bd_px; /* 480 x BD_ROWS, made at the first build and kept */
	lv_image_dsc_t bd_dsc;
	char bd_key[17], want_key[17];
	int bd_warmth;
	cp_bg_t bg, bd_bg;   /* cpanel.bg; what bd_px holds (the blur or the colour) */
	uint32_t want_color; /* the playing track's colour from the library, 0 unknown (the thumb's mean then) */
	bool bd_grad;   /* bd_px holds the fallback gradient, not a cover's picture */
	int32_t bd_h;   /* ... for a panel this tall */
	uint32_t bd_top; /* ... from this colour (the look's accent chip, untinted) */
	cp_look_t bd_look; /* the look bd_px was built for */
	/* Full screen slides a picture of the drop: snap shows snap_buf, taken as a slide begins (frozen), and the live
	 * drop comes back when the panel rests. */
	lv_obj_t *snap;
	lv_draw_buf_t snap_buf;
	uint8_t *snap_px;
	bool frozen;
	bool primed; /* closed, a finger on the band: the panel is read and its picture taken for the pull that may come */
	bool dirty_while_frozen; /* something in the drop changed since the picture was taken (touched) */
	bool thaw_due;           /* at rest, the last frame of the picture not out yet: on_refr_ready thaws */
	bool outside;        /* this touch began on the scrim: a tap there closes the panel */
	bool out_moved;      /* ... and went TAP_SLOP from where it began: a drag, which does nothing */
	int32_t out_x, out_y; /* where it began */
	lv_obj_t *widgets; /* cpanel.widgets' rows (cpwidgets.c), built again with the tiles */
} cp = {.y = -H, .h = H, .r = PANEL_R};

cp_look_t cp_look = 0;

/* Whatever changes how the drop looks says so: the picture a slide moves is behind it then, and the thaw must draw the
 * panel again (thaw_rest). */
static void touched(void) {
	if (cp.frozen || cp.primed) cp.dirty_while_frozen = true;
}

/* The look the appearance and the Accent page's Control Panel switch ask for. */
static cp_look_t look_wanted(void) {
	return (style_appearance() == APPEARANCE_LIGHT ? CP_LIGHT : 0) | (style_accent_on() & ACCENT_ON_CPANEL ? CP_ACCENT : 0);
}

static bool look_dark(void) {
	return cp_dark();
}

/* The panel's own colour: dark's panel grey, light's page bg (the card's cream). */
static role_t drop_role(void) {
	return look_dark() ? ROLE_PANEL : ROLE_BG;
}

/* A role of the look's own set: the dark set in dark, the theme set (light) in light. */
static uint32_t look_rgb(role_t r) {
	return look_dark() ? style_rgb_dark(r) : style_rgb(r);
}

/* ---- the sliders ---------------------------------------------------------- */

static int32_t slider_w(void) {
	return cp.bar ? BAR_W : TRACK_W;
}

static int32_t slider_min(void) {
	return cp.bar ? BAR_H : 0;
}

/* The fill at the value's step, or under the finger while it drags (s->drag_w). */
static void paint_slider(slider_t *s) {
	if (!s->row) return;
	touched();
	int32_t w = s->sliding && s->pressing ? s->drag_w : cp_fill_w(s->value, s->lo, s->hi, slider_w(), slider_min());
	lv_obj_set_width(s->fill, w);
	lv_obj_set_flag(s->fill, LV_OBJ_FLAG_HIDDEN, w == 0);
	if (s->knob) lv_obj_set_x(s->knob, TRACK_X + w - KNOB / 2);
}

/* The volume slider's range and place: up to Sound's max volume at the step the keys last set, or in One volume
 * 0-100 at the centre, where it rests. */
static void volume_read(void) {
	slider_t *s = &cp.volume;
	if (s->pressing) return; /* the finger has it */
	if (cp.vol_host) {
		s->lo = 0;
		s->hi = 100;
		s->value = 50;
	} else {
		const ui_actions_t *a = ui_actions();
		ui_sound_t snd = {0};
		if (a && a->sound_get) a->sound_get(&snd);
		s->lo = 0;
		s->hi = snd.max_volume > 0 ? snd.max_volume : 100;
		s->value = cp.vol_step < s->lo ? s->lo : cp.vol_step > s->hi ? s->hi : cp.vol_step;
	}
	paint_slider(s);
}

/* The press ends: a brightness that moved is saved; the volume (its save is the keys' own, delayed) goes back to
 * what the keys last said, or in One volume to the centre. */
static void slider_release(slider_t *s) {
	if (!s->pressing) return;
	s->pressing = false;
	paint_slider(s); /* the fill settles on the value's step */
	if (s->kind == SLIDER_VOLUME) {
		volume_read();
		return;
	}
	const ui_actions_t *a = ui_actions();
	if (s->value != s->v0 && a && a->set_brightness) a->set_brightness(s->value, true);
}

/* A drag's new value: the brightness, or the volume step; in One volume, a step up or down to the host for each
 * NUDGE_UNITS from the centre not sent yet. */
static void slider_moved(slider_t *s, int v) {
	const ui_actions_t *a = ui_actions();
	if (!a) return;
	if (s->kind == SLIDER_BRIGHTNESS) {
		if (a->set_brightness) a->set_brightness(v, false);
	} else if (cp.vol_host) {
		int want = (v - (s->lo + s->hi) / 2) / NUDGE_UNITS;
		while (a->volume_nudge && s->nudged != want) {
			int d = want > s->nudged ? 1 : -1;
			a->volume_nudge(d);
			s->nudged += d;
		}
	} else if (a->set_volume) {
		a->set_volume(v);
	}
}

/* Relative to the finger (D2): a drag adds dx in steps to the value at the press, once it has gone
 * SLIDE_SLOP across (a swipe up that starts on the slider drifts a little sideways before the panel's
 * lock takes it); a tap changes nothing. */
static void on_slider(lv_event_t *e) {
	slider_t *s = lv_event_get_user_data(e);
	lv_event_code_t code = lv_event_get_code(e);
	lv_indev_t *pointer = lv_indev_active();
	lv_point_t p = {0};
	if (pointer) lv_indev_get_point(pointer, &p);
	if (code == LV_EVENT_PRESSED) {
		s->pressing = true;
		s->sliding = false;
		s->v0 = s->value;
		s->x0 = p.x;
		s->nudged = 0;
		s->drag_w = -1;
	} else if (code == LV_EVENT_PRESSING && s->pressing) {
		if (!s->sliding && LV_ABS(p.x - s->x0) <= SLIDE_SLOP) return;
		s->sliding = true;
		int32_t dx = p.x - s->x0;
		int32_t w = cp_drag_fill_w(s->v0, dx, s->lo, s->hi, slider_w(), slider_min());
		if (w != s->drag_w) {
			s->drag_w = w;
			paint_slider(s);
		}
		int v = cp_drag_value(s->v0, dx, s->lo, s->hi, slider_w(), slider_min());
		if (v == s->value) return;
		s->value = v;
		slider_moved(s, v);
	} else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
		slider_release(s);
	}
}

/* The slider's row at top in the style chosen (cp.bar): the line (the glyph, the track, the fill and the knob, the
 * whole row the target) or the bar (the pill the target). The sun or the speaker: r24 holds both. */
static void make_slider(slider_t *s, int32_t top) {
	const char *glyph = s->kind == SLIDER_BRIGHTNESS ? ICON_SUN : ICON_SPEAKER_HIGH;
	int32_t gy = (SLIDER_ROW_H - lv_font_get_line_height(&icons_r24)) / 2;
	s->knob = NULL;
	s->pressing = false;
	if (cp.bar) {
		s->row = s->track = box(cp.body, BAR_X, top, BAR_W, BAR_H);
		lv_obj_set_style_radius(s->track, LV_RADIUS_CIRCLE, 0);
		white_bg(s->track, OPA_OFF);
		lv_obj_t *g = kit_icon(s->track, &icons_r24, glyph, ROLE_TEXT);
		ink(g, ROLE_WHITE, LV_OPA_COVER);
		lv_obj_set_pos(g, BAR_ICON_X, gy);
		/* The fill clips its children: the glyph is black wherever the fill covers it. */
		s->fill = box(s->track, 0, 0, 0, BAR_H);
		lv_obj_set_style_radius(s->fill, LV_RADIUS_CIRCLE, 0);
		white_bg(s->fill, OPA_ON);
		g = kit_icon(s->fill, &icons_r24, glyph, ROLE_TEXT);
		ink(g, ROLE_BLACK, LV_OPA_COVER);
		lv_obj_set_pos(g, BAR_ICON_X, gy);
	} else {
		s->row = box(cp.body, 0, top, W, SLIDER_ROW_H);
		lv_obj_t *g = kit_icon(s->row, &icons_r24, glyph, ROLE_TEXT);
		ink(g, ROLE_WHITE, LV_OPA_COVER);
		lv_obj_set_pos(g, SUN_X, gy);
		s->track = box(s->row, TRACK_X, (SLIDER_ROW_H - TRACK_H) / 2, TRACK_W, TRACK_H);
		lv_obj_set_style_radius(s->track, TRACK_H / 2, 0);
		white_bg(s->track, OPA_TRACK);
		s->fill = box(s->row, TRACK_X, (SLIDER_ROW_H - TRACK_H) / 2, 0, TRACK_H);
		lv_obj_set_style_radius(s->fill, TRACK_H / 2, 0);
		white_bg(s->fill, LV_OPA_COVER);
		s->knob = box(s->row, TRACK_X, (SLIDER_ROW_H - KNOB) / 2, KNOB, KNOB);
		lv_obj_set_style_radius(s->knob, LV_RADIUS_CIRCLE, 0);
		white_bg(s->knob, LV_OPA_COVER);
	}
	lv_obj_add_flag(s->row, LV_OBJ_FLAG_CLICKABLE | TOUCH_FLAG_DRAGS);
	touch_set_read_at_frame(s->row);
	lv_obj_add_event_cb(s->row, on_slider, LV_EVENT_ALL, s);
	paint_slider(s);
}

static void drop_slider(slider_t *s) {
	if (s->row) lv_obj_delete(s->row);
	s->row = s->track = s->fill = s->knob = NULL;
	s->pressing = false;
}

/* ---- the tiles ------------------------------------------------------------- */

/* The label: the state when the tile is lit and the state says more than "On", else the name; white for a state,
 * OPA_NAME for the name, OPA_DIMMED dimmed. */
static void label_shown(cpt_id_t k);

/* Lit: the circle white at OPA_ON and the glyph black; unlit: the circle at OPA_OFF and the glyph white. */
static void paint_tile(cpt_id_t k, bool on) {
	tile_t *t = &cp.tile[k];
	if (!t->obj) return;
	touched();
	t->on = on;
	t->dim = false;
	white_bg(t->obj, on ? OPA_ON : OPA_OFF);
	lv_obj_set_style_bg_opa(t->obj, cp_opa(on ? OPA_ON_DOWN : OPA_OFF_DOWN), LV_STATE_PRESSED);
	ink(t->glyph, on ? ROLE_BLACK : ROLE_WHITE, LV_OPA_COVER);
	label_shown(k);
}

/* Dimmed: the glyph and the label at OPA_DIMMED, for a tile that cannot act now (Ambient in a DAC mode). After
 * paint_tile and tile_state. */
static void dim_tile(cpt_id_t k) {
	tile_t *t = &cp.tile[k];
	if (!t->obj) return;
	t->dim = true;
	ink(t->glyph, ROLE_WHITE, OPA_DIMMED);
	label_shown(k);
}

static void label_shown(cpt_id_t k) {
	if ((unsigned)k >= CPT_COUNT) return;
	tile_t *t = &cp.tile[k];
	if (!t->name) return;
	touched();
	bool state = t->on && !t->dim && t->state[0] && !t->plain_on;
	kit_label_set(t->name, state ? t->state : tr(cpanel_tile_name(k)));
	ink(t->name, ROLE_WHITE, t->dim ? OPA_DIMMED : state ? LV_OPA_COVER : OPA_NAME);
}

static void tile_state_ex(cpt_id_t k, const char *text, bool plain_on) {
	tile_t *t = &cp.tile[k];
	if (!t->obj) return;
	snprintf(t->state, sizeof t->state, "%s", text);
	t->plain_on = plain_on;
	label_shown(k);
}

static void tile_state(cpt_id_t k, const char *text) {
	tile_state_ex(k, text, false);
}

/* A plain switch: the state "On" (the name stays) or "Off". */
static void tile_switch(cpt_id_t k, bool on) {
	tile_state_ex(k, on ? trc("switch", "On") : trc("switch", "Off"), on);
}

/* Dark mode: a switch, lit while dark, the state "On" / "Off". A style_listen callback, so it follows
 * a switch from anywhere. */
static void dark_shown(void) {
	bool dark = style_appearance() != APPEARANCE_LIGHT;
	paint_tile(CPT_DARK, dark);
	tile_switch(CPT_DARK, dark);
}

static void on_dark(lv_event_t *e) {
	(void)e;
	ui_set_appearance(style_appearance() == APPEARANCE_LIGHT ? APPEARANCE_DARK : APPEARANCE_LIGHT);
}

/* The Bluetooth tile: lit while on, the state "Off", "On" or the device's name. */
static void bluetooth_shown(void) {
	const ui_actions_t *a = ui_actions();
	ui_bt_state_t st = {0};
	if (a && a->bt_state) a->bt_state(&st);
	paint_tile(CPT_BT, st.on);
	if (st.on && st.audio) tile_state(CPT_BT, st.name);
	else tile_switch(CPT_BT, st.on);
}

static void on_bluetooth(lv_event_t *e) {
	(void)e;
	const ui_actions_t *a = ui_actions();
	ui_bt_state_t st = {0};
	if (!a || !a->bt_state || !a->bt_set_on) return;
	a->bt_state(&st);
	a->bt_set_on(!st.on); /* ui_bt_changed repaints the tile */
}

/* A page from the panel: the panel, and Now Playing with its Queue, close at once; the page is
 * pushed unless it is the one showing already. */
static void go_page(screen_id_t id) {
	cpanel_close_now();
	if (nowplaying_is_open()) {
		queue_page_close_now();
		nowplaying_close_now();
	}
	if (nav_current_id() != id) {
		nav_jump_next(); /* the panel was over the page: nothing to slide from */
		nav_jump_state(id, 0, NULL);
	} else ui_eq_changed(); /* the page is under the panel already: it may be stale */
}

static void on_bluetooth_long(lv_event_t *e) {
	(void)e;
	go_page(SCR_BLUETOOTH);
}

/* The Wi-Fi tile: lit while on, the state "Off", "On" or the network connected to. */
static void wifi_shown(void) {
	const ui_actions_t *a = ui_actions();
	ui_wifi_state_t st = {0};
	if (a && a->wifi_state) a->wifi_state(&st);
	paint_tile(CPT_WIFI, st.on);
	char shown[UI_SSID_SHOWN_MAX];
	utf8_sanitize(st.ssid, strlen(st.ssid), shown, sizeof shown);
	if (st.on && st.conn == UI_WIFI_CONN_CONNECTED) tile_state(CPT_WIFI, shown);
	else tile_switch(CPT_WIFI, st.on);
}

static void on_wifi(lv_event_t *e) {
	(void)e;
	const ui_actions_t *a = ui_actions();
	ui_wifi_state_t st = {0};
	if (!a || !a->wifi_state || !a->wifi_set_on) return;
	a->wifi_state(&st);
	a->wifi_set_on(!st.on); /* ui_wifi_changed repaints the tile */
}

static void on_wifi_long(lv_event_t *e) {
	(void)e;
	go_page(SCR_WIFI);
}

/* The Sleep tile: lit while a timer runs, the state "Off", "<n> min" (minutes left,
 * rounded up, at least 1), "End of chapter" ("End of episode" in a show queue) or "End of queue". */
static void sleep_shown(void) {
	const ui_actions_t *a = ui_actions();
	ui_sleep_t st = {0};
	if (a && a->sleep_state) a->sleep_state(&st);
	paint_tile(CPT_SLEEP, st.kind != 0);
	char text[64];
	if (st.kind == 1) {
		uint64_t min = (st.left_ms + 59999) / 60000;
		snprintf(text, sizeof text, tr("%llu min"), (unsigned long long)(min ? min : 1));
	} else {
		bool episode = strncmp(ui_playing_book(), "pod:", 4) == 0;
		snprintf(text, sizeof text, "%s",
			st.kind == 2 ? (episode ? tr("End of episode") : tr("End of chapter")) : st.kind == 3 ? tr("End of queue") : trc("switch", "Off"));
	}
	tile_state(CPT_SLEEP, text);
}

static void on_sleep(lv_event_t *e) {
	(void)e;
	sleepsheet_open(false);
}

/* The Equalizer tile: lit while the EQ is heard, the state the active setting's name or "Off". */
static void eq_shown(void) {
	const ui_actions_t *a = ui_actions();
	ui_eq_state_t st = {.active = -1};
	if (a && a->eq_state) a->eq_state(&st);
	paint_tile(CPT_EQ, st.on);
	tile_state(CPT_EQ, st.on ? st.name : trc("switch", "Off"));
}

/* A setting is active: the tile turns the EQ on or off; none: the page, to make one. */
static void on_eq(lv_event_t *e) {
	(void)e;
	const ui_actions_t *a = ui_actions();
	ui_eq_state_t st = {.active = -1};
	if (!a || !a->eq_state || !a->eq_set) return;
	a->eq_state(&st);
	if (st.active < 0) {
		go_page(SCR_EQ);
		return;
	}
	a->eq_set(!st.on, -1);
	eq_shown();
	ui_eq_changed();
}

static void on_eq_long(lv_event_t *e) {
	(void)e;
	go_page(SCR_EQ);
}

/* minutes after midnight as the clock shows them: "07:00", or "7:00 AM" with a 12-hour clock */
static void night_time(int min, bool h24, char *out, size_t n) {
	int h = min / 60 % 24, m = min % 60;
	if (h24) snprintf(out, n, "%02d:%02d", h, m);
	else clock_format_hm12(h, m, out, n);
}

/* The Night mode tile: lit while the tint is on; the state "On" or "Off", and while the schedule decides
 * "Until <to>" (on) or "From <from>" (off, waiting for its start). */
static void night_shown(void) {
	const ui_actions_t *a = ui_actions();
	ui_night_t n = {0};
	if (a && a->night_get) a->night_get(&n);
	paint_tile(CPT_NIGHT, n.on);
	char text[64];
	if (n.schedule && n.scheduled_now) {
		ui_clock_t c = {.h24 = true};
		if (a && a->get_clock) a->get_clock(&c);
		char t[64];
		night_time(n.on ? n.to_min : n.from_min, c.h24, t, sizeof t);
		/* TR: Night mode tile; %s is a clock time, "07:00" or "7:00 AM". */
		snprintf(text, sizeof text, n.on ? tr("Until %s") : tr("From %s"), t);
	} else {
		tile_switch(CPT_NIGHT, n.on);
		return;
	}
	tile_state(CPT_NIGHT, text);
}

static void on_night(lv_event_t *e) {
	(void)e;
	const ui_actions_t *a = ui_actions();
	ui_night_t n = {0};
	if (!a || !a->night_get || !a->night_set_on) return;
	a->night_get(&n);
	a->night_set_on(!n.on); /* ui_night_changed repaints the tile */
}

static void on_night_long(lv_event_t *e) {
	(void)e;
	if (nav_registered(SCR_NIGHT)) go_page(SCR_NIGHT);
}

/* ---- the other tiles (spec 6e A2) ------------------------------------------ */

/* A page of settings from a long press: the panel closes, the page opens if it is built. */
static void go_page_if(screen_id_t id) {
	if (nav_registered(id)) go_page(id);
}

/* Shuffle: lit while on, the state "On" or "Off". The tile follows ui_now_playing. */
static void shuffle_shown(void) {
	paint_tile(CPT_SHUFFLE, cp.shuffle);
	tile_switch(CPT_SHUFFLE, cp.shuffle);
}

static void on_shuffle(lv_event_t *e) {
	(void)e;
	const ui_actions_t *a = ui_actions();
	if (a && a->set_shuffle) a->set_shuffle(!cp.shuffle); /* ui_now_playing repaints the tile */
}

/* Repeat: lit unless off, the state "Off", "Repeat all" or "Repeat one" (the icon with the 1 for One). */
static void repeat_shown(void) {
	touched();
	paint_tile(CPT_REPEAT, cp.repeat != 0);
	if (cp.tile[CPT_REPEAT].glyph) lv_label_set_text(cp.tile[CPT_REPEAT].glyph, cp.repeat == 1 ? ICON_REPEAT_ONCE : ICON_REPEAT);
	tile_state(CPT_REPEAT, cp.repeat == 1 ? tr("Repeat one") : cp.repeat == 2 ? tr("Repeat all") : trc("switch", "Off"));
}

static void on_repeat(lv_event_t *e) {
	(void)e;
	const ui_actions_t *a = ui_actions();
	if (a && a->cycle_repeat) a->cycle_repeat(); /* ui_now_playing repaints the tile */
}

/* Lock: raises the lock screen now (the screen stays on); an action, never lit. */
static void locknow_shown(void) {
	paint_tile(CPT_LOCKNOW, false);
	tile_state(CPT_LOCKNOW, "");
}

static void on_locknow(lv_event_t *e) {
	(void)e;
	lockscreen_lock_now(); /* ruling R20: also with lock.on off */
}

static void on_lock_long(lv_event_t *e) {
	(void)e;
	go_page_if(SCR_LOCKSET);
}

/* Lock screen: lit while lock.on, the state "On" or "Off". */
static void lockon_shown(void) {
	lock_prefs_t p;
	lock_prefs_read(&p);
	paint_tile(CPT_LOCKON, p.on);
	tile_switch(CPT_LOCKON, p.on);
}

static void on_lockon(lv_event_t *e) {
	(void)e;
	lock_prefs_t p;
	lock_prefs_read(&p);
	p.on = !p.on;
	lock_prefs_write(&p);
	lockscreen_refresh();
	lockon_shown();
}

static void system_read(ui_system_t *sys) {
	const ui_actions_t *a = ui_actions();
	if (a && a->get_system) a->get_system(sys);
}

/* Side keys: lit while the keys wake the screen, the state "On" or "Off". */
static void keys_shown(void) {
	ui_system_t sys = {0};
	system_read(&sys);
	paint_tile(CPT_KEYS, sys.keys_screen_off);
	tile_switch(CPT_KEYS, sys.keys_screen_off);
}

static void on_keys(lv_event_t *e) {
	(void)e;
	const ui_actions_t *a = ui_actions();
	ui_system_t sys = {0};
	system_read(&sys);
	if (a && a->set_keys_screen_off) a->set_keys_screen_off(!sys.keys_screen_off);
	keys_shown();
}

static void on_display_long(lv_event_t *e) {
	(void)e;
	go_page(SCR_SET_DISPLAY);
}

static void on_controls_long(lv_event_t *e) {
	(void)e;
	go_page(SCR_SET_CONTROLS);
}

static void on_power_long(lv_event_t *e) {
	(void)e;
	go_page(SCR_SET_POWER);
}

static void on_library_long(lv_event_t *e) {
	(void)e;
	go_page(SCR_SET_LIBRARY);
}

/* Screen timeout: the state is the time ("30 s", "1 min", "5 min", "Never"); an action, never lit. */
static void timeout_text(int s, char *out, size_t n) {
	if (s == 0) snprintf(out, n, "%s", tr("Never"));
	else if (s % 60 == 0) snprintf(out, n, tr("%d min"), s / 60);
	else snprintf(out, n, tr("%d s"), s);
}

static void timeout_shown(void) {
	ui_system_t sys = {0};
	char text[64];
	system_read(&sys);
	timeout_text(sys.screen_timeout_s, text, sizeof text);
	paint_tile(CPT_TIMEOUT, false);
	tile_state(CPT_TIMEOUT, text);
}

/* The next of 30 s, 1 min, 5 min, Never after secs (Never is 0, the longest); a value between them goes to the next longer. */
static int timeout_next(int secs) {
	static const int cycle[] = {30, 60, 300};
	if (secs == 0) return cycle[0];
	for (size_t i = 0; i < sizeof cycle / sizeof cycle[0]; i++)
		if (secs < cycle[i]) return cycle[i];
	return 0;
}

static void on_timeout(lv_event_t *e) {
	(void)e;
	const ui_actions_t *a = ui_actions();
	ui_system_t sys = {0};
	system_read(&sys);
	if (a && a->set_screen_timeout) a->set_screen_timeout(timeout_next(sys.screen_timeout_s));
	timeout_shown();
	settings_power_changed();
}

/* Sleep when idle: lit while on, the state "On" or "Off"; "Unavailable" where the device cannot suspend. */
static void standby_shown(void) {
	ui_system_t sys = {0};
	system_read(&sys);
	bool on = sys.suspend_available && sys.standby_on;
	paint_tile(CPT_STANDBY, on);
	if (!sys.suspend_available) tile_state(CPT_STANDBY, tr("Unavailable"));
	else tile_switch(CPT_STANDBY, on);
}

static void on_standby(lv_event_t *e) {
	(void)e;
	const ui_actions_t *a = ui_actions();
	ui_system_t sys = {0};
	system_read(&sys);
	if (a && a->set_standby && sys.suspend_available) a->set_standby(!sys.standby_on, sys.standby_after_s);
	standby_shown();
	settings_power_changed();
}

/* Charge limit: lit while one holds, the state its % or "Off"; a tap switches it off, and on again at the last one. */
static void chargelimit_shown(void) {
	ui_system_t sys = {0};
	char text[64];
	system_read(&sys);
	if (sys.charge_limit > 0) snprintf(text, sizeof text, "%d %%", sys.charge_limit);
	else snprintf(text, sizeof text, "%s", trc("switch", "Off"));
	paint_tile(CPT_CHARGELIMIT, sys.charge_limit > 0);
	tile_state(CPT_CHARGELIMIT, text);
}

static void on_chargelimit(lv_event_t *e) {
	(void)e;
	const ui_actions_t *a = ui_actions();
	ui_system_t sys = {0};
	system_read(&sys);
	if (a && a->set_charge_limit) a->set_charge_limit(sys.charge_limit > 0 ? 0 : sys.charge_limit_last);
	chargelimit_shown();
	settings_power_changed();
}

static void on_sound_long(lv_event_t *e) {
	(void)e;
	go_page_if(SCR_SOUND);
}

/* ReplayGain: lit unless off, the state "Off", "Track" or "Album". */
static void rg_shown(void) {
	const ui_actions_t *a = ui_actions();
	ui_sound_t snd = {0};
	if (a && a->sound_get) a->sound_get(&snd);
	paint_tile(CPT_RG, snd.replaygain != 0);
	tile_state(CPT_RG, snd.replaygain == 1 ? tr("Track gain") : snd.replaygain == 2 ? tr("Album gain") : trc("switch", "Off"));
}

static void on_rg(lv_event_t *e) {
	(void)e;
	const ui_actions_t *a = ui_actions();
	ui_sound_t snd = {0};
	if (!a || !a->sound_get || !a->sound_set) return;
	a->sound_get(&snd);
	snd.replaygain = (snd.replaygain + 1) % 3;
	a->sound_set(&snd);
	rg_shown();
}

/* High gain: lit while on, the state "On" or "Off". */
static void highgain_shown(void) {
	const ui_actions_t *a = ui_actions();
	ui_sound_t snd = {0};
	if (a && a->sound_get) a->sound_get(&snd);
	paint_tile(CPT_HIGHGAIN, snd.high_gain);
	tile_switch(CPT_HIGHGAIN, snd.high_gain);
}

static void on_highgain(lv_event_t *e) {
	(void)e;
	const ui_actions_t *a = ui_actions();
	ui_sound_t snd = {0};
	if (!a || !a->sound_get || !a->sound_set) return;
	a->sound_get(&snd);
	snd.high_gain = !snd.high_gain;
	a->sound_set(&snd);
	highgain_shown();
}

/* A DAC page from a long press: the DAC mode list under it, as the cable's start opens it. */
static void go_dac_page(screen_id_t id) {
	if (!nav_registered(id) || !nav_registered(SCR_DAC)) return;
	cpanel_close_now();
	if (nowplaying_is_open()) {
		queue_page_close_now();
		nowplaying_close_now();
	}
	if (nav_current_id() == id) return;
	nav_jump_next(); /* the panel was over the page: nothing to slide from */
	if (nav_current_id() != SCR_DAC) nav_jump_state(SCR_DAC, 0, NULL);
	nav_jump_next();
	nav_jump_state(id, 0, NULL);
}

/* USB DAC: lit while the mode is up or starting, the state "On" or "Off". */
static void usbdac_shown(void) {
	const ui_actions_t *a = ui_actions();
	ui_dac_state_t st = {0};
	if (a && a->dac_state) a->dac_state(&st);
	paint_tile(CPT_USBDAC, st.on || st.starting);
	tile_switch(CPT_USBDAC, st.on || st.starting);
}

static void on_usbdac(lv_event_t *e) {
	(void)e;
	const ui_actions_t *a = ui_actions();
	ui_dac_state_t st = {0};
	if (!a || !a->dac_state) return;
	a->dac_state(&st);
	if (st.on || st.starting) {
		if (a->dac_stop) a->dac_stop();
	} else {
		dac_usb_start(NULL); /* asks first while the computer has the card */
	}
	/* ui_dac_changed repaints the tile */
}

static void on_usbdac_long(lv_event_t *e) {
	(void)e;
	go_dac_page(SCR_DAC_USB);
}

/* Bluetooth DAC: as USB DAC. */
static void btdac_shown(void) {
	const ui_actions_t *a = ui_actions();
	ui_btdac_state_t st = {0};
	if (a && a->btdac_state) a->btdac_state(&st);
	paint_tile(CPT_BTDAC, st.on || st.starting);
	tile_switch(CPT_BTDAC, st.on || st.starting);
}

static void on_btdac(lv_event_t *e) {
	(void)e;
	const ui_actions_t *a = ui_actions();
	ui_btdac_state_t st = {0};
	if (!a || !a->btdac_state) return;
	a->btdac_state(&st);
	if (st.on || st.starting) {
		if (a->btdac_stop) a->btdac_stop();
	} else if (a->btdac_start) {
		a->btdac_start();
	}
}

static void on_btdac_long(lv_event_t *e) {
	(void)e;
	go_dac_page(SCR_DAC_BT);
}

/* LocalSend: opens its page; lit, the state "Visible", while it waits for a sender or receives. */
static void localsend_shown(void) {
	const ui_actions_t *a = ui_actions();
	ui_ls_state_t st = {0};
	if (a && a->ls_state) a->ls_state(&st);
	bool visible = st.phase == UI_LS_WAITING || st.phase == UI_LS_OFFER || st.phase == UI_LS_RECEIVING;
	paint_tile(CPT_LOCALSEND, visible);
	tile_state(CPT_LOCALSEND, visible ? tr("Visible") : "");
}

static void on_localsend(lv_event_t *e) {
	(void)e;
	go_page_if(SCR_LOCALSEND);
}

/* Rescan: starts a scan (a toast when none can start); lit, "Scanning...", while one runs. */
static void rescan_shown(void) {
	bool scanning = ui_scanning();
	paint_tile(CPT_RESCAN, scanning);
	tile_state(CPT_RESCAN, scanning ? tr("Scanning\xe2\x80\xa6") : "");
}

static void on_rescan(lv_event_t *e) {
	(void)e;
	const ui_actions_t *a = ui_actions();
	if (!a || !a->rescan) return;
	if (!a->rescan()) ui_toast("%s", ui_scanning() ? tr("Already scanning") : tr("Can't scan right now"));
	rescan_shown();
}

/* Ambient: on or off with the last sound; lit while it plays, the state the sound's name or "Off"; dimmed, "Not in
 * DAC mode", in a DAC mode. A hold opens its page. */
static void ambient_shown(void) {
	const ui_actions_t *a = ui_actions();
	ui_amb_state_t st = {.current = -1};
	if (a && a->amb_state) a->amb_state(&st);
	paint_tile(CPT_AMBIENT, st.on && st.available);
	if (!st.available) tile_state(CPT_AMBIENT, tr("Not in DAC mode"));
	else if (st.on && st.name[0]) tile_state(CPT_AMBIENT, st.name);
	else tile_switch(CPT_AMBIENT, st.on);
	if (!st.available) dim_tile(CPT_AMBIENT);
}

static void on_ambient(lv_event_t *e) {
	(void)e;
	const ui_actions_t *a = ui_actions();
	ui_amb_state_t st = {.current = -1};
	if (!a || !a->amb_state || !a->amb_set_on) return;
	a->amb_state(&st);
	a->amb_set_on(!st.on); /* ui_ambient_changed repaints the tile */
}

static void on_ambient_long(lv_event_t *e) {
	(void)e;
	go_page_if(SCR_AMBIENT);
}

static const struct {
	const char *glyph, *name;
	lv_event_cb_t tap, hold; /* hold: a long press too (the tap is then a short click) */
	void (*shown)(void);
} tile_def[CPT_COUNT] = {
	[CPT_DARK] = {ICON_CIRCLE_HALF, TR_MARK("Dark mode"), on_dark, on_display_long, dark_shown},
	[CPT_BT] = {ICON_BLUETOOTH, TR_MARK("Bluetooth"), on_bluetooth, on_bluetooth_long, bluetooth_shown},
	[CPT_WIFI] = {ICON_WIFI_HIGH, TR_MARK("Wi-Fi"), on_wifi, on_wifi_long, wifi_shown},
	[CPT_SLEEP] = {ICON_TIMER, TR_MARK("Sleep"), on_sleep, NULL, sleep_shown},
	[CPT_EQ] = {ICON_SLIDERS_HORIZONTAL, TR_MARK("Equalizer"), on_eq, on_eq_long, eq_shown},
	[CPT_NIGHT] = {ICON_MOON, TR_MARK("Night mode"), on_night, on_night_long, night_shown},
	[CPT_SHUFFLE] = {ICON_SHUFFLE, TR_MARK("Shuffle"), on_shuffle, NULL, shuffle_shown},
	[CPT_REPEAT] = {ICON_REPEAT, TR_MARK("Repeat"), on_repeat, NULL, repeat_shown},
	/* TR: tile name: lock the screen now (a verb). */
	[CPT_LOCKNOW] = {ICON_LOCK_SIMPLE, TR_MARK("Lock"), on_locknow, on_lock_long, locknow_shown},
	[CPT_LOCKON] = {ICON_LOCK_KEY, TR_MARK("Lock screen"), on_lockon, on_lock_long, lockon_shown},
	[CPT_KEYS] = {ICON_HAND_TAP, TR_MARK("Side keys"), on_keys, on_controls_long, keys_shown},
	[CPT_TIMEOUT] = {ICON_HOURGLASS_MEDIUM, TR_MARK("Screen timeout"), on_timeout, on_power_long, timeout_shown},
	[CPT_STANDBY] = {ICON_MOON_STARS, TR_MARK("Sleep when idle"), on_standby, on_power_long, standby_shown},
	[CPT_RG] = {ICON_WAVEFORM, TR_MARK("ReplayGain"), on_rg, on_sound_long, rg_shown},
	[CPT_HIGHGAIN] = {ICON_HEADPHONES, TR_MARK("High gain"), on_highgain, on_sound_long, highgain_shown},
	[CPT_USBDAC] = {ICON_USB, TR_MARK("USB DAC"), on_usbdac, on_usbdac_long, usbdac_shown},
	[CPT_BTDAC] = {ICON_BLUETOOTH, TR_MARK("Bluetooth DAC"), on_btdac, on_btdac_long, btdac_shown},
	[CPT_LOCALSEND] = {ICON_BROADCAST, TR_MARK("LocalSend"), on_localsend, NULL, localsend_shown},
	[CPT_RESCAN] = {ICON_ARROWS_CLOCKWISE, TR_MARK("Rescan"), on_rescan, on_library_long, rescan_shown},
	[CPT_AMBIENT] = {ICON_CLOUD_RAIN, TR_MARK("Ambient"), on_ambient, on_ambient_long, ambient_shown},
	[CPT_CHARGELIMIT] = {ICON_BATTERY_HIGH, TR_MARK("Charge limit"), on_chargelimit, on_power_long, chargelimit_shown},
};

static void tiles_shown(void) {
	for (int k = 0; k < CPT_COUNT; k++)
		if (cp.tile[k].obj) tile_def[k].shown();
}

/* A round toggle at the slot's (x, y): the circle with its glyph, and the label under it (in the grid, not part of
 * the button). */
static void make_tile(cpt_id_t k, int32_t x, int32_t y) {
	tile_t *t = &cp.tile[k];
	t->obj = box(cp.grid, x, y, TOG, TOG);
	lv_obj_set_style_radius(t->obj, LV_RADIUS_CIRCLE, 0);
	white_bg(t->obj, OPA_OFF); /* paint_tile's, as it is lit or not */
	lv_obj_add_flag(t->obj, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(t->obj, tile_def[k].tap, tile_def[k].hold ? LV_EVENT_SHORT_CLICKED : LV_EVENT_CLICKED, NULL);
	if (tile_def[k].hold) lv_obj_add_event_cb(t->obj, tile_def[k].hold, LV_EVENT_LONG_PRESSED, NULL);
	t->glyph = kit_icon(t->obj, &icons_r28, tile_def[k].glyph, ROLE_TEXT); /* r28 holds every tile's glyph */
	lv_obj_center(t->glyph);
	t->name = kit_label(cp.grid, type_caption, ROLE_TEXT, LABEL_W);
	lv_label_set_long_mode(t->name, LV_LABEL_LONG_MODE_DOTS);
	lv_obj_set_height(t->name, lv_font_get_line_height(type_caption));
	lv_obj_set_style_text_align(t->name, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_set_pos(t->name, x + (TOG - LABEL_W) / 2, y + TOG + LABEL_GAP);
	paint_tile(k, false);
}

static void reset_up(void) {
	edgepull_reset(&cp.up, INT32_MAX, PULL_LOCK, cp.h / 4);
	edgepull_set_flick(&cp.up, PUSH_FLICK_MIN, PUSH_FLICK_SPEED);
}

/* The bottom row, the grabber and the drop follow the height. */
static void bd_show(bool on);
static void grad_build(void);
static void bd_build(void);
static void bd_build_idle(void *ud);
static void bd_refresh(void);
static void drop_bg(lv_obj_t *o);
static int32_t snap_r(void);

static void place_bottom(void) {
	lv_obj_set_height(cp.drop, cp.h + PANEL_R);
	lv_obj_set_style_radius(cp.drop, cp.r, 0); /* the gradient's corners */
	lv_obj_set_style_radius(cp.bd_img, cp.r, 0); /* the blur's: lv_image clips to them (bd_show) */
	if (cp.bd_img && cp.bd_grad && cp.bd_h != cp.h && cp.bg != CP_BG_PLAIN) grad_build(); /* drawn for the height */
	else if (cp.bd_img && !lv_obj_has_flag(cp.bd_img, LV_OBJ_FLAG_HIDDEN)) bd_show(true); /* cut to the new height */
	lv_obj_set_height(cp.body, cp.h);
	lv_obj_set_height(cp.grid, cp.h);
	lv_obj_set_y(cp.hair, cp.h - HAIR_UP);
	lv_obj_set_y(cp.date, cp.h - BTN_CY - lv_font_get_line_height(type_label) / 2);
	lv_obj_set_y(cp.usb, cp.h - BTN_TOP);
	lv_obj_set_y(cp.hp, cp.h - BTN_CY - HP_RING / 2);
	lv_obj_set_y(cp.settings, cp.h - BTN_TOP);
	lv_obj_set_y(cp.power, cp.h - BTN_TOP);
	lv_obj_set_y(cp.grab, cp.h - GRAB_TARGET_UP);
}

static void build_widgets(void);

/* The volume slider shows: full screen, with cpanel.volume on. */
static bool vol_shown(void) {
	return cp.full && cp.vol_on;
}

/* The sliders in the style chosen, then the first cpt_cap_rows(rows) tiles of cpanel.tiles_order in rows of four
 * (the rest of the last row blank) and, in full screen, the widgets. Built again when the rows, the order or a layout
 * pref change; the height follows (the screen's in full screen). */
/* How far the tiles (and the widgets) sit under where they would with the brightness line alone: the volume slider's
 * row, and the bars' extra height over the line's knob. */
static int32_t below_sliders(void) {
	return (vol_shown() ? VOL_SHIFT + (cp.bar ? BAR_VOL_GAP : 0) : 0) + (cp.bar ? CP_BAR_SHIFT : 0);
}

static void build_tiles(void) {
	touched();
	cp.full = strcmp(prefs_get("cpanel.full", "0"), "1") == 0;
	cp.bar = strcmp(prefs_get("cpanel.slider", "line"), "bar") == 0;
	cp.vol_on = strcmp(prefs_get("cpanel.volume", "1"), "0") != 0;
	cp_bg_t bg = cp_bg_parse(prefs_get("cpanel.bg", NULL));
	if (bg != cp.bg) {
		cp.bg = bg;
		drop_bg(cp.drop); /* at the create too: it is built before the first build_tiles reads the pref */
		if (cp.ready) {
			bd_show(false);
			if (cp.shown) bd_build();
		}
	}
	cp.r = cp.full ? 0 : PANEL_R;
	drop_slider(&cp.brightness);
	drop_slider(&cp.volume);
	make_slider(&cp.brightness, SLIDER_CY - SLIDER_ROW_H / 2);
	if (vol_shown()) {
		make_slider(&cp.volume, SLIDER_CY - SLIDER_ROW_H / 2 + VOL_SHIFT + (cp.bar ? BAR_VOL_GAP : 0));
		volume_read();
	}
	int32_t y0 = TOG_Y0 + below_sliders();
	lv_obj_clean(cp.grid);
	memset(cp.tile, 0, sizeof cp.tile);
	cpt_order_t order;
	cpt_parse(prefs_get("cpanel.tiles_order", ""), cpt_cap_rows(cp.rows), &order);
	for (int i = 0; i < order.n; i++)
		make_tile(order.ids[i], TOG_X0 + i % 4 * TOG_PITCH, y0 + i / 4 * TOG_ROW);
	tiles_shown();
	build_widgets(); /* and the height */
	place_bottom();
	edgepull_reset(&cp.down, KIT_STATUS_H, PULL_LOCK, cp.h / 3);
	reset_up();
}

static void set_y(void *var, int32_t v);

int cpanel_rows(void) {
	if (!cp.ready) return cpt_rows_parse(prefs_get("cpanel.rows", NULL), prefs_get("cpanel.tiles", NULL));
	return cp.rows;
}

/* Built again at once: a press in flight is dropped first, so it cannot land on a freed tile. */
void cpanel_set_rows(int rows) {
	rows = rows < 1 ? 1 : rows > 3 ? 3 : rows;
	if (rows == cp.rows) return;
	cp.rows = rows;
	if (!cp.ready) return;
	if (cp.touching) {
		lv_indev_t *pointer = lv_indev_active();
		if (pointer) lv_indev_reset(pointer, NULL);
	}
	build_tiles();
	if (cp.shown) set_y(&cp, cp.y < -cp.h ? -cp.h : cp.y);
}

void cpanel_tiles_changed(void) {
	if (cp.ready) build_tiles();
}

const char *cpanel_tile_name(int id) {
	return id >= 0 && id < CPT_COUNT ? tile_def[id].name : "";
}

const char *cpanel_tile_glyph(int id) {
	return id >= 0 && id < CPT_COUNT ? tile_def[id].glyph : "";
}

static bool bd_current(void);
static void bd_build(void);
static void bd_want(const ui_np_t *np);

void cpanel_now_playing(const ui_np_t *np) {
	touched();
	cp.shuffle = np->shuffle;
	cp.repeat = np->repeat;
	cpwidgets_now_playing(np);
	if (cp.ready) bd_want(np);
	cpanel_changed();
}

void cpanel_changed(void) {
	if (!cp.ready || !cp.shown) return;
	touched();
	tiles_shown();
	cpwidgets_changed(); /* the Output row: a DAC tile's tap comes here, not through now playing */
	if (!bd_current()) bd_build(); /* a DAC or a late thumb */
}

/* The date at the bottom left, as the lock screen's long form; empty until the clock is set. */
static void date_shown(void) {
	touched();
	const ui_actions_t *a = ui_actions();
	ui_clock_t c = {0};
	char text[128] = "";
	if (a && a->get_clock) a->get_clock(&c);
	if (c.year > 0) {
		struct tm tm = {.tm_year = c.year - 1900, .tm_mon = c.month - 1, .tm_mday = c.day, .tm_hour = 12};
		mktime(&tm); /* fills tm_wday (0 = Sunday) */
		lock_date_text(LOCK_DATE_SHORT, c.month, c.day, tm.tm_wday, text, sizeof text);
	}
	lv_label_set_text(cp.date, text);
}

/* ---- the bottom row -------------------------------------------------------- */

/* The headphones' battery: the device connected for audio, its level as the ring's arc (no number), red when low;
 * hidden with no device or no level. Centred between the date's text and the USB glyph; a tap opens Bluetooth. */
static void hp_shown(void) {
	if (!cp.hp) return;
	touched();
	const ui_actions_t *a = ui_actions();
	ui_bt_state_t st = {0};
	if (a && a->bt_state) a->bt_state(&st);
	static ui_bt_device_t devs[8];
	size_t n = st.audio && a && a->bt_devices ? a->bt_devices(devs, 8) : 0;
	int pct = -1;
	for (size_t i = 0; i < n; i++)
		if (strcasecmp(devs[i].addr, st.addr) == 0) pct = devs[i].battery > 100 ? 100 : devs[i].battery;
	lv_obj_set_flag(cp.hp, LV_OBJ_FLAG_HIDDEN, pct < 0);
	if (pct < 0) return;
	lv_arc_set_value(cp.hp_arc, pct);
	cp_arc(cp.hp_arc, pct <= HP_LOW ? ROLE_BAT_LOW : ROLE_WHITE, LV_PART_INDICATOR);
	const char *t = lv_label_get_text(cp.date);
	int32_t date_end = DATE_X + lv_text_get_width(t, (uint32_t)strlen(t), type_label, 0);
	int32_t usb_left = BTN_CX - 2 * BTN_PITCH - 16; /* the r32 glyph's left edge */
	lv_obj_set_x(cp.hp, (date_end + usb_left) / 2 - HP_RING / 2);
}

/* USB: the choice sheet Settings' "USB on connect" opens, over the panel, which stays open under it.
 * While the card is the computer's, Eject (the card back to the library) and a label come first;
 * with a cable in and the card online, Connect (the card shared with the computer). */
#define USB_ACTION_ROWS 2

static void usb_shown(void) {
	touched();
	ui_system_t sys = {0};
	system_read(&sys);
	lv_obj_t *lit = lv_obj_get_child(cp.usb, 0); /* the circle behind the glyph */
	lv_obj_set_flag(lit, LV_OBJ_FLAG_HIDDEN, !sys.usb_storage);
	ink_role(cp.usb_glyph, sys.usb_storage ? ROLE_BLACK : ROLE_WHITE);
}

static void usb_chosen(void *ud, int choice) {
	cp.usb_open = false;
	const ui_actions_t *a = ui_actions();
	int first = (int)(intptr_t)ud; /* the first choice's row */
	if (first && choice == 0) {
		ui_system_t sys = {0};
		system_read(&sys);
		/* Either restarts the app: the toast is drawn now, and stays on the panel until the next run's first frame. */
		if (sys.usb_storage && a && a->usb_stop) {
			ui_toast(tr("Ejecting…"));
			lv_refr_now(NULL);
			a->usb_stop();
		} else if (sys.usb_connectable && a && a->usb_connect) {
			ui_toast(tr("Connecting…"));
			lv_refr_now(NULL);
			a->usb_connect();
		}
		return;
	}
	choice -= first;
	if (choice < 0 || choice > UI_USB_DAC) return;
	if (a && a->set_usb_mode) a->set_usb_mode((ui_usb_mode_t)choice);
}

static void usb_sheet(const ui_system_t *s) {
	static const char *const names[] = {TR_MARK("Ask"), TR_MARK("Mass storage"), TR_MARK("Charge only"), TR_MARK("USB DAC")}; /* as scr_settings.c */
	ui_system_t sys = *s;
	sheet_row_t rows[USB_ACTION_ROWS + 4];
	int n = 0;
	if (sys.usb_storage || sys.usb_connectable) {
		rows[n++] = (sheet_row_t){.kind = SHEET_ROW_ACTION, .text = sys.usb_storage ? tr("Eject") : tr("Start mass storage")};
		rows[n++] = (sheet_row_t){.kind = SHEET_ROW_LABEL, .text = tr("On connect")};
	}
	int first = n;
	for (int i = 0; i < 4; i++)
		rows[n++] = (sheet_row_t){.kind = SHEET_ROW_CHECK, .text = tr(names[i]), .checked = i == (int)sys.usb};
	sheet_open_rows(sys.usb_storage ? tr("Mass storage on") : tr("USB on connect"), rows, (size_t)n, usb_chosen,
		(void *)(intptr_t)first);
	cp.usb_open = true; /* after the open: the sheet it replaced (this one, shown again) cleared it */
	cp.usb_as = sys;
}

static void on_usb(lv_event_t *e) {
	(void)e;
	ui_system_t sys = {0};
	system_read(&sys);
	usb_sheet(&sys);
}

void cpanel_usb_changed(void) {
	if (!cp.ready) return;
	usb_shown();
	if (!cp.usb_open || !sheet_is_open()) return;
	ui_system_t sys = {0};
	system_read(&sys);
	if (sys.usb_storage == cp.usb_as.usb_storage && sys.usb_connectable == cp.usb_as.usb_connectable &&
		sys.usb == cp.usb_as.usb)
		return;
	sheet_set_in_place(); /* the rows change under the finger's sheet: no new slide up */
	usb_sheet(&sys);
}

static void on_settings(lv_event_t *e) {
	(void)e;
	go_page(SCR_SETTINGS);
}

/* The power page opens over the panel, which stays open under it. */
static void on_power(lv_event_t *e) {
	(void)e;
	const ui_actions_t *a = ui_actions();
	if (a && a->power_sheet) a->power_sheet();
}

static void on_grabber(lv_event_t *e) {
	(void)e;
	cpanel_close();
}

/* ---- the backdrop: the playing cover's blur ------------------------------------ */

/* Nothing of ours plays in a DAC mode: the gradient, as the lock screen shows its plain backdrop. */
static bool dac_holds(void) {
	const ui_actions_t *a = ui_actions();
	ui_dac_state_t dac = {0};
	ui_btdac_state_t bt = {0};
	if (a && a->dac_state) a->dac_state(&dac);
	if (a && a->btdac_state) a->btdac_state(&bt);
	return dac.on || dac.starting || bt.on || bt.starting;
}

/* The fallback gradient (no cover, a DAC, a thumb not cached yet) is in bd_px for this height, accent and warmth. */
static bool grad_current(void) {
	return cp.bd_grad && cp.bd_h == cp.h && cp.bd_top == look_rgb(ROLE_ACCENT_CHIP) && cp.bd_look == cp_look &&
		cp.bd_warmth == nighttint_warmth();
}

static bool bd_current(void) {
	if (cp.bg == CP_BG_PLAIN) return true; /* flat: nothing to build */
	if (!cp.want_key[0]) return grad_current();
	return !cp.bd_grad && strcmp(cp.bd_key, cp.want_key) == 0 && cp.bd_warmth == nighttint_warmth() && cp.bd_bg == cp.bg &&
		cp.bd_look == cp_look;
}

/* bd_px as the image's pixels. */
static void bd_dsc_set(void) {
	memset(&cp.bd_dsc, 0, sizeof cp.bd_dsc);
	cp.bd_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
	cp.bd_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
	cp.bd_dsc.header.w = W;
	cp.bd_dsc.header.h = BD_ROWS;
	cp.bd_dsc.header.stride = W * 2;
	cp.bd_dsc.data = (const uint8_t *)cp.bd_px;
}

/* The blur over the drop's whole height, its own bottom corners rounded (its top ones are above the screen), so
 * nothing clips the drop: a clip_corner layer cost every frame of a slide. The drop's own gradient is not drawn under
 * it. */
static void bd_show(bool on) {
	touched();
	if (on) {
		cp.bd_dsc.header.h = (uint32_t)(cp.h + PANEL_R);
		cp.bd_dsc.data_size = (uint32_t)W * 2 * cp.bd_dsc.header.h;
		lv_image_set_src(cp.bd_img, &cp.bd_dsc);
		lv_image_cache_drop(&cp.bd_dsc); /* the same descriptor, new pixels or a new height */
		lv_obj_invalidate(cp.bd_img);
	}
	lv_obj_set_flag(cp.bd_img, LV_OBJ_FLAG_HIDDEN, !on);
	lv_obj_set_style_bg_opa(cp.drop, on ? LV_OPA_TRANSP : LV_OPA_COVER, 0);
}

/* The thumb's mean colour, for a cover the library has no colour for (Spotify's), as the mini player's. */
static uint32_t thumb_mean(const uint16_t *px, int n) {
	uint32_t r = 0, g = 0, b = 0;
	for (int i = 0; i < n; i++) {
		r += px[i] >> 11;
		g += px[i] >> 5 & 63;
		b += px[i] & 31;
	}
	return (r * 255 / 31 / (uint32_t)n) << 16 | (g * 255 / 63 / (uint32_t)n) << 8 | (b * 255 / 31 / (uint32_t)n);
}

/* No picture to show: the look's accent chip at the drop's top to its panel colour at its foot, as drop_bg's, but
 * dithered into bd_px: LVGL's gradient is not, and bands in RGB565 (the R1's screen). Kept while current. */
static void grad_build(void) {
	if (grad_current()) {
		if (lv_obj_has_flag(cp.bd_img, LV_OBJ_FLAG_HIDDEN)) bd_show(true);
		return;
	}
	if (!cp.bd_px) cp.bd_px = malloc((size_t)W * BD_ROWS * sizeof *cp.bd_px);
	if (!cp.bd_px) { /* drop_bg's gradient, banded */
		bd_show(false);
		return;
	}
	uint32_t top = look_rgb(ROLE_ACCENT_CHIP);
	np_gradient(cp.bd_px, W, BD_ROWS, top, look_rgb(drop_role()), 0, cp.h + PANEL_R - 1);
	nighttint_buf(cp.bd_px, W, W, BD_ROWS);
	cp.bd_grad = true;
	cp.bd_h = cp.h;
	cp.bd_top = top;
	cp.bd_look = cp_look;
	cp.bd_warmth = nighttint_warmth();
	cp.bd_key[0] = 0;
	bd_dsc_set();
	bd_show(true);
}

/* cpanel.bg's picture of want_key's cover into bd_px, then shown: its 160 px thumb blurred, or the cover's colour flat
 * (np_mini_tint for the look's appearance, as the mini player's). Plain: the image hides and the
 * flat grey shows. No key, or a thumb not cached yet (thumbs_copy queues it: the next show or cpanel_changed tries
 * again): the fallback gradient (grad_build). */
static void bd_build(void) {
	uiidle_cancel(bd_build_idle, NULL);
	if (!cp.bd_img) return;
	if (cp.bg == CP_BG_PLAIN) {
		bd_show(false);
		return;
	}
	if (bd_current()) {
		if (lv_obj_has_flag(cp.bd_img, LV_OBJ_FLAG_HIDDEN)) bd_show(true);
		return;
	}
	if (!cp.want_key[0]) {
		grad_build();
		return;
	}
	if (!cp.bd_px) cp.bd_px = malloc((size_t)W * BD_ROWS * sizeof *cp.bd_px);
	uint16_t *thumb = malloc((size_t)160 * 160 * sizeof *thumb);
	bool colour = cp.bg == CP_BG_COLOUR, known = colour && cp.want_color;
	bool ok = cp.bd_px && thumb && (known || thumbs_copy(cp.want_key, 160, thumb));
	if (ok) {
		if (colour) {
			uint32_t tint = np_mini_tint(known ? cp.want_color : thumb_mean(thumb, 160 * 160),
				look_dark() ? APPEARANCE_DARK : APPEARANCE_LIGHT);
			np_gradient(cp.bd_px, W, BD_ROWS, tint, tint, 0, BD_ROWS); /* both ends the same, for its dither */
		} else if (look_dark()) {
			backdrop_page_kind(thumb, 160, cp.bd_px, BD_ROWS, 100, 0x0000, 0.0, BD_MAX_LUM, BACKDROP_BLUR, NULL);
		} else {
			backdrop_tune_t tune = BACKDROP_TUNE_NORMAL;
			tune.grey_floor = (int)(BD_LIGHT_GREY_LUM * 10000);
			backdrop_page_kind(thumb, 160, cp.bd_px, BD_ROWS, 100, 0x0000, BD_LIGHT_MIN_LUM, 1.0, BACKDROP_BLUR, &tune);
		}
		nighttint_buf(cp.bd_px, W, W, BD_ROWS); /* the ceiling decided untinted, as backdrop.c's */
		cp.bd_bg = cp.bg;
		cp.bd_look = cp_look;
		cp.bd_grad = false;
		snprintf(cp.bd_key, sizeof cp.bd_key, "%s", cp.want_key);
		cp.bd_warmth = nighttint_warmth();
		bd_dsc_set();
		bd_show(true);
	}
	free(thumb);
	if (!ok) grad_build(); /* the thumb comes later (cpanel_art_ready) */
}

static void bd_build_idle(void *ud) {
	(void)ud;
	bd_build();
}

/* The backdrop is behind: built now while the panel shows, else once the UI is still, so a pull finds it ready. */
static void bd_refresh(void) {
	if (cp.shown) bd_build();
	else if (!bd_current()) uiidle_when_still(bd_build_idle, NULL, BD_STILL_MS, 0);
}

/* What plays changed: a new key hides the old blur at once (it never shows for another cover); the new one
 * follows (bd_refresh). It is kept while the panel is closed (776 KB): the blur made at a pull took its first frames. */
static void bd_want(const ui_np_t *np) {
	char key[17] = "";
	if (np->path && !dac_holds()) ui_cover_key(np->path, np->book, key, sizeof key);
	if (strcmp(key, cp.want_key) == 0) return;
	snprintf(cp.want_key, sizeof cp.want_key, "%s", key);
	lib_track_t t;
	cp.want_color = key[0] && ui_track_meta_art(np->path, &t) ? t.color : 0;
	if (cp.bd_img && !bd_current()) bd_show(false);
	bd_refresh();
}

/* A thumb came in: the blur waiting for it is built. */
void cpanel_art_ready(void) {
	touched();
	if (cp.ready) cpwidgets_art_ready();
	if (!cp.ready || !cp.want_key[0] || bd_current()) return;
	bd_refresh();
}

/* A plain glyph centred at cx (BTN_CY up from the bottom edge), the glyph at OPA_GLYPH_DOWN while pressed. Its target
 * is BTN_PITCH wide around cx (to the screen's edge for the last), from the hairline to BTN_FOOT over the bottom edge,
 * so the three meet and a tap a little off a glyph still lands. Returns the target. */
static lv_obj_t *make_button(int32_t cx, const char *glyph, lv_event_cb_t cb) {
	int32_t x = cx - BTN_PITCH / 2, w = cx >= BTN_CX ? W - x : BTN_PITCH;
	lv_obj_t *b = box(cp.body, x, 0, w, BTN_H);
	lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
	lv_obj_set_style_text_opa(b, OPA_GLYPH_DOWN, LV_STATE_PRESSED);
	lv_obj_t *g = kit_icon(b, &icons_r32, glyph, ROLE_TEXT); /* r32 holds USB, the gear and power */
	ink_role(g, ROLE_WHITE);
	lv_obj_align(g, LV_ALIGN_CENTER, cx - (x + w / 2), BTN_TOP - BTN_CY - BTN_H / 2);
	return b;
}

/* What is behind everything while no picture is (cpanel.bg plain, or no cover): plain, the look's panel colour
 * (dark's panel grey, light's bg), flat; else the look's accent_chip at the top to that colour, so the panel's edge
 * still shows over the dimmed page. The roles come from the look's shared styles, so an accent change repaints
 * them. */
static void drop_bg(lv_obj_t *o) {
	touched();
	if (cp.bg == CP_BG_PLAIN) {
		style_apply_in(o, PROP_BG, drop_role(), 0, look_dark());
		lv_obj_set_style_bg_grad_dir(o, LV_GRAD_DIR_NONE, 0);
		return;
	}
	style_apply_in(o, PROP_BG, ROLE_ACCENT_CHIP, 0, look_dark());
	lv_obj_set_style_bg_grad_color(o, lv_color_hex(nighttint_rgb(look_rgb(drop_role()))), 0);
	lv_obj_set_style_bg_grad_dir(o, LV_GRAD_DIR_VER, 0);
}

/* The parts built once (the bottom row, the grabber) in the look. */
static void paint_fixed(void) {
	touched();
	white_bg(cp.hair, OPA_HAIR);
	ink(cp.date, ROLE_WHITE, OPA_DATE);
	lv_obj_t *btn[] = {cp.power, cp.settings};
	for (size_t i = 0; i < sizeof btn / sizeof btn[0]; i++) ink_role(lv_obj_get_child(btn[i], 0), ROLE_WHITE);
	white_bg(lv_obj_get_child(cp.usb, 0), OPA_ON); /* the circle behind the glyph; usb_shown the glyph */
	for (int part = 0; part < 2; part++) {
		lv_style_selector_t sel = part ? LV_PART_INDICATOR : LV_PART_MAIN;
		cp_arc(cp.hp_arc, ROLE_WHITE, sel);
		lv_obj_set_style_arc_opa(cp.hp_arc, cp_opa(part ? OPA_ON : OPA_TRACK), sel);
	}
	ink_role(lv_obj_get_child(cp.hp, 1), ROLE_WHITE);
	white_bg(lv_obj_get_child(cp.grab, 0), OPA_GRAB);
}

/* The appearance or the accent switch asks for another look: everything in it again (the tiles, sliders and widgets built again, as a
 * layout change builds them), the backdrop too, and the status bar over it. Returns true when the look changed. */
static bool look_check(void) {
	cp_look_t want = look_wanted();
	if (want == cp_look) return false;
	cp_look = want;
	if (cp.touching) { /* a press in flight cannot land on a freed tile */
		lv_indev_t *pointer = lv_indev_active();
		if (pointer) lv_indev_reset(pointer, NULL);
	}
	drop_bg(cp.drop);
	paint_fixed();
	build_tiles();
	usb_shown();
	hp_shown();
	if (cp.shown) {
		bd_show(false);
		bd_build();
		set_y(&cp, cp.y < -cp.h ? -cp.h : cp.y);
		statusbar_over_panel(true, look_dark());
	} else if (cp.bd_px) {
		bd_refresh();
	}
	return true;
}

/* An accent or a night tint change: the gradient's end again, and the blur and the widgets' covers at the new warmth
 * when they show. An appearance change: the look (look_check already rebuilt the widgets, covers and backdrop). */
static void restyle(void) {
	touched();
	if (look_check()) return;
	drop_bg(cp.drop);
	cpwidgets_restyle();
	if (cp.shown || cp.bd_px) bd_refresh();
}

/* The scrim: black from the drop's bottom corners down (in full screen, only while it slides), at one strength the whole time the panel shows. Not faded
 * with the slide: each change of its alpha redrew the whole screen, and on the R1 half of a pull's frames missed a
 * refresh (docs/device-notes.md, "Control Panel drop-down"). Not behind the drop either, which covers it. */
static void on_scrim_draw(lv_event_t *e) {
	lv_area_t a = {0, cp.y + cp.h - (cp.frozen ? snap_r() : cp.r), W - 1, H - 1}; /* the drop's bottom corners down */
	if (a.y1 < 0) a.y1 = 0;
	lv_draw_rect_dsc_t d;
	lv_draw_rect_dsc_init(&d);
	d.bg_color = lv_color_black();
	d.bg_opa = CP_SCRIM_OPA;
	lv_draw_rect(lv_event_get_layer(e), &d, &a);
}

static void on_drop_cover(lv_event_t *e);
static void on_refr_ready(lv_event_t *e);

void cpanel_create(lv_obj_t *parent) {
	cp_look = look_wanted();
	cp.rows = cpanel_rows(); /* before ready: from the prefs */
	cp.h = cp_panel_h(cp.rows, strcmp(prefs_get("cpanel.slider", "line"), "bar") == 0);
	cp.root = lv_obj_create(parent);
	lv_obj_remove_style_all(cp.root);
	lv_obj_set_size(cp.root, W, H);
	lv_obj_remove_flag(cp.root, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(cp.root, LV_OBJ_FLAG_CLICKABLE); /* a press on the scrim reaches nothing under it */
	lv_obj_add_flag(cp.root, LV_OBJ_FLAG_HIDDEN);

	lv_obj_add_event_cb(cp.root, on_scrim_draw, LV_EVENT_DRAW_MAIN, NULL);

	cp.drop = box(cp.root, 0, -cp.h - PANEL_R, W, cp.h + PANEL_R);
	drop_bg(cp.drop);
	lv_obj_add_flag(cp.drop, LV_OBJ_FLAG_CLICKABLE); /* a press between the controls stays on the panel */
	cp.bd_img = lv_image_create(cp.drop); /* first: under everything */
	lv_obj_set_pos(cp.bd_img, 0, 0);
	lv_obj_add_flag(cp.bd_img, LV_OBJ_FLAG_HIDDEN);
	cp.body = box(cp.drop, 0, PANEL_R, W, cp.h);
	cp.snap = lv_image_create(cp.root); /* over the drop, shown in its place while frozen */
	lv_obj_set_pos(cp.snap, 0, 0);
	lv_obj_add_flag(cp.snap, LV_OBJ_FLAG_HIDDEN);
	lv_obj_add_event_cb(cp.drop, on_drop_cover, LV_EVENT_COVER_CHECK, NULL);
	lv_obj_add_event_cb(cp.snap, on_drop_cover, LV_EVENT_COVER_CHECK, NULL);
	lv_display_t *d = lv_obj_get_display(parent);
	lv_display_remove_event_cb_with_user_data(d, on_refr_ready, NULL);
	lv_display_add_event_cb(d, on_refr_ready, LV_EVENT_REFR_READY, NULL);

	cp.brightness.kind = SLIDER_BRIGHTNESS;
	cp.brightness.lo = DISPLAY_BRIGHTNESS_MIN;
	cp.brightness.hi = DISPLAY_BRIGHTNESS_MAX;
	if (cp.brightness.value < DISPLAY_BRIGHTNESS_MIN) cp.brightness.value = DISPLAY_BRIGHTNESS_MIN;
	cp.volume.kind = SLIDER_VOLUME;

	cp.grid = box(cp.body, 0, 0, W, cp.h);
	cp.widgets = box(cp.body, 0, 0, W, H);

	/* The bottom row: the hairline, the date, then USB, Settings and Power at the right (y set by place_bottom). */
	cp.hair = box(cp.body, 0, 0, W, 1);
	white_bg(cp.hair, OPA_HAIR);
	cp.date = kit_label(cp.body, type_label, ROLE_TEXT, W - 3 * BTN - 16 - 16 - DATE_X); /* as wide as before the targets grew */
	ink(cp.date, ROLE_WHITE, OPA_DATE);
	lv_obj_set_x(cp.date, DATE_X);
	date_shown();
	cp.power = make_button(BTN_CX, ICON_POWER, on_power);
	cp.settings = make_button(BTN_CX - BTN_PITCH, ICON_GEAR_SIX, on_settings);
	cp.usb = make_button(BTN_CX - 2 * BTN_PITCH, ICON_USB, on_usb);
	lv_obj_t *lit = box(cp.usb, (BTN_PITCH - USB_LIT) / 2, BTN_TOP - BTN_CY - USB_LIT / 2, USB_LIT, USB_LIT);
	lv_obj_set_style_radius(lit, LV_RADIUS_CIRCLE, 0);
	white_bg(lit, OPA_ON);
	lv_obj_move_to_index(lit, 0); /* under the glyph */
	cp.usb_glyph = lv_obj_get_child(cp.usb, 1);
	cp.hp = box(cp.body, 0, 0, HP_RING, HP_RING);
	lv_obj_add_flag(cp.hp, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_ext_click_area(cp.hp, HP_TAP);
	lv_obj_add_event_cb(cp.hp, on_bluetooth_long, LV_EVENT_CLICKED, NULL);
	lv_obj_set_style_opa(cp.hp, OPA_GLYPH_DOWN, LV_STATE_PRESSED); /* as the bottom row's glyphs */
	cp.hp_arc = lv_arc_create(cp.hp); /* not clickable: an arc takes a press as a drag of its knob */
	lv_obj_remove_style_all(cp.hp_arc);
	lv_obj_remove_flag(cp.hp_arc, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_size(cp.hp_arc, HP_RING, HP_RING);
	for (int part = 0; part < 2; part++) {
		lv_style_selector_t sel = part ? LV_PART_INDICATOR : LV_PART_MAIN;
		lv_obj_set_style_arc_width(cp.hp_arc, HP_RING_W, sel);
		lv_obj_set_style_arc_rounded(cp.hp_arc, true, sel);
		cp_arc(cp.hp_arc, ROLE_WHITE, sel);
		lv_obj_set_style_arc_opa(cp.hp_arc, cp_opa(part ? OPA_ON : OPA_TRACK), sel);
	}
	lv_arc_set_bg_angles(cp.hp_arc, 0, 360);
	lv_arc_set_range(cp.hp_arc, 0, 100);
	lv_arc_set_rotation(cp.hp_arc, 270);
	lv_obj_t *hg = kit_icon(cp.hp, &icons_r28, ICON_HEADPHONES, ROLE_TEXT); /* r28 holds the headphones */
	ink_role(hg, ROLE_WHITE);
	lv_obj_center(hg);
	lv_obj_add_flag(cp.hp, LV_OBJ_FLAG_HIDDEN);

	cp.grab = box(cp.body, (W - GRAB_TARGET_W) / 2, 0, GRAB_TARGET_W, GRAB_TARGET_UP);
	lv_obj_add_flag(cp.grab, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(cp.grab, on_grabber, LV_EVENT_CLICKED, NULL);
	lv_obj_t *bar = box(cp.grab, (GRAB_TARGET_W - GRAB_W) / 2, GRAB_TARGET_UP - GRAB_UP, GRAB_W, GRAB_H);
	lv_obj_set_style_radius(bar, 3, 0);
	white_bg(bar, OPA_GRAB);

	build_tiles(); /* the sliders, the tiles, the widgets, the height and the bottom row's places */
	style_listen(dark_shown);
	style_listen(restyle);
	usb_shown();
	cp.ready = true;
}

/* ---- the widgets ---------------------------------------------------------------- */

/* Of wanted widgets, how many have room under the last tile row, and where; *h: the panel's height with them. */
static int place_widgets(int wanted, int32_t *h, int32_t *y, int32_t *cell) {
	if (cp.full) *h = H;
	else cp_drop_fit(cp.rows, cp.bar, wanted, h);
	int32_t from = TOG_Y0 + below_sliders() + (cp.rows - 1) * TOG_ROW + LABELS_FOOT;
	return cp_widgets_spread(wanted, from, *h - HAIR_UP, y, cell);
}

int cpanel_widgets_fit(int wanted) {
	int32_t h, y[CPW_COUNT], cell;
	return place_widgets(wanted, &h, y, &cell);
}

/* cpanel.widgets in order under the last tile row, as many as fit: each a cell from its hairline to the next, its
 * content centred (cp_widgets_spread). Full screen: the screen's height, the cells sharing the room. The drop-down:
 * CP_WIDGET_ROW_H cells, at most CP_DROP_MAX. Sets the height. */
static void build_widgets(void) {
	cpwidgets_clear();
	lv_obj_clean(cp.widgets);
	cpw_order_t o;
	cpw_parse(prefs_get("cpanel.widgets", NULL), &o);
	int32_t y[CPW_COUNT], cell;
	int n = place_widgets(o.n, &cp.h, y, &cell);
	for (int i = 0; i < n; i++) cpwidgets_build(cp.widgets, o.ids[i], CP_WIDGET_X, y[i], cell);
	if (cp.shown) cpwidgets_visible(true); /* read now, the sleep timer's tick again */
}

void cpanel_volume(int step) {
	cp.vol_step = step;
	if (cp.ready && cp.volume.row) volume_read();
}

void cpanel_volume_host(bool on) {
	cp.vol_host = on;
	if (cp.ready && cp.volume.row) volume_read();
}

void cpanel_battery(int pct, bool charging) {
	touched();
	cpwidgets_battery(pct, charging);
}

void cpanel_queue_changed(void) {
	touched();
	if (cp.ready) cpwidgets_queue_changed();
}

bool cpanel_full(void) {
	return cp.ready ? cp.full : strcmp(prefs_get("cpanel.full", "0"), "1") == 0;
}

/* ---- open, close, the slides ----------------------------------------------- */

/* The picture's bottom corners while it slides: the drop's, and in full screen PANEL_R too once it has left the
 * screen's foot, growing over its first PANEL_R px so the square panel at rest does not jump to them (nor back). */
static int32_t snap_r(void) {
	if (!cp.full) return cp.r;
	int32_t off = -cp.y;
	return off < 0 ? 0 : off > PANEL_R ? PANEL_R : off;
}

int32_t cpanel_opaque_bottom(void) {
	return cp.shown ? cp.y + cp.h - (cp.frozen ? snap_r() : cp.r) : -1;
}

/* The drop, or its picture, hides all that is under it from the screen's top to its bottom corners. LVGL asks, to start
 * a redraw there and not at the page, and cannot tell by itself: an image (the picture, the blur) it takes for one
 * that may have holes. */
static void on_drop_cover(lv_event_t *e) {
	lv_cover_check_info_t *info = lv_event_get_param(e);
	lv_obj_t *o = lv_event_get_target_obj(e);
	if (info->res == LV_COVER_RES_MASKED) return;
	if (o == cp.drop && lv_obj_has_flag(cp.bd_img, LV_OBJ_FLAG_HIDDEN)) return; /* its own background: LVGL knows */
	lv_area_t solid = o->coords;
	solid.y1 += PANEL_R; /* the top corners, above the screen */
	solid.y2 -= o == cp.snap ? snap_r() : cp.r;
	if (lv_area_is_in(info->area, &solid, 0)) info->res = LV_COVER_RES_COVER;
}

/* The drop's top at v (-h ... 0). Only the drop moves (or its picture): what changes is its area, the scrim's edge. */
static void set_y(void *var, int32_t v) {
	(void)var;
	cp.y = v;
	if (cp.frozen) {
		int32_t r = snap_r();
		if (lv_obj_get_style_radius(cp.snap, 0) != r) lv_obj_set_style_radius(cp.snap, r, 0);
	}
	lv_obj_set_y(cp.frozen ? cp.snap : cp.drop, v - PANEL_R);
}

static void thaw(void);

/* The picture no longer shows the panel as it is. The sleep timer's row counts down on a timer of its own (cpwidgets.c),
 * which says nothing here: while one runs, the picture is taken for behind. */
static bool snap_stale(void) {
	if (cp.dirty_while_frozen) return true;
	const ui_actions_t *a = ui_actions();
	ui_sleep_t st = {0};
	if (a && a->sleep_state) a->sleep_state(&st);
	return st.kind != 0;
}

/* The picture of a panel at rest (a push up begins), copied from the screen, where it is drawn already: the drop's
 * hundred objects drawn again took the push's first frames. Its rows above the screen and under the status bar, which
 * lies over it there, are drawn, and the bottom corners, which the screen has over the page. */
static bool snap_from_screen(void) {
	if (cp.y != 0) return false;
	int32_t bottom = cp.h - 1;
	lv_area_t map = {0, -PANEL_R, W - 1, bottom}, area = {0, KIT_STATUS_H, W - 1, bottom};
	lv_area_t redraw[3] = {{0, -PANEL_R, W - 1, KIT_STATUS_H - 1},
		{0, bottom - cp.r + 1, cp.r - 1, bottom}, {W - cp.r, bottom - cp.r + 1, W - 1, bottom}};
	return fbsnap_take(cp.drop, (uint16_t *)(void *)cp.snap_px, W, &map, &area, redraw, cp.r > 0 ? 3 : 1);
}

/* The drop as it is now, into snap_px. */
static bool snap_take(void) {
	uint32_t rows = (uint32_t)(cp.h + PANEL_R);
	if (!cp.snap_px) cp.snap_px = malloc((size_t)W * 2 * (H + PANEL_R));
	if (!cp.snap_px) return false;
	lv_draw_buf_init(&cp.snap_buf, W, rows, LV_COLOR_FORMAT_RGB565, W * 2, cp.snap_px, (uint32_t)W * 2 * rows);
	lv_obj_set_y(cp.drop, cp.y - PANEL_R);
	if (!snap_from_screen() &&
		lv_snapshot_take_to_draw_buf(cp.drop, LV_COLOR_FORMAT_RGB565, &cp.snap_buf) != LV_RESULT_OK)
		return false;
	/* A control still fading from a press is caught part way. */
	cp.dirty_while_frozen = !lv_ll_is_empty(&LV_GLOBAL_DEFAULT()->style_trans_ll);
	return true;
}

static void snap_free(void) {
	if (!cp.snap_px) return;
	lv_image_set_src(cp.snap, NULL);
	lv_image_cache_drop(&cp.snap_buf);
	free(cp.snap_px);
	cp.snap_px = NULL;
}

/* The slide moves one picture of the drop, taken as it begins, in place of its hundred objects (the drop-down too:
 * with widgets it drew in 15-16 ms near its full height). Each
 * frame of a full-screen slide redrew all of them (the tiles' translucent circles, the labels, the cards) and on
 * the R1 a fifth of its frames missed a refresh (docs/device-notes.md, "Control Panel full screen"). What changes
 * under the picture (the volume, the track) shows when the panel rests. */
static void freeze(void) {
	if (cp.frozen) {
		if (!cp.thaw_due) return;
		cp.thaw_due = false; /* moved again before its thaw: the same picture goes on, if it is still right */
		if (!snap_stale()) return;
		thaw();
	}
	bool primed = cp.primed; /* taken at the press, and still right (show) */
	cp.primed = false;
	if (!primed && !snap_take()) return;
	lv_image_cache_drop(&cp.snap_buf);
	lv_image_set_src(cp.snap, &cp.snap_buf);
	lv_obj_set_style_radius(cp.snap, snap_r(), 0); /* the drop-down's bottom corners, as the blur's (bd_show) */
	lv_obj_set_y(cp.snap, cp.y - PANEL_R);
	lv_obj_remove_flag(cp.snap, LV_OBJ_FLAG_HIDDEN);
	lv_obj_add_flag(cp.drop, LV_OBJ_FLAG_HIDDEN);
	cp.frozen = true;
}

static void thaw(void) {
	if (!cp.frozen) return;
	cp.frozen = cp.thaw_due = false;
	lv_obj_set_y(cp.drop, cp.y - PANEL_R);
	lv_obj_remove_flag(cp.drop, LV_OBJ_FLAG_HIDDEN);
	lv_obj_add_flag(cp.snap, LV_OBJ_FLAG_HIDDEN);
}

/* The live drop back in the place of its picture, at rest and on the screen: the pixels are the same, so nothing is
 * redrawn (the whole drop, its hundred objects, in one late frame at the end of every slide). Only the bottom corners
 * are: rounded twice in the picture, as it was taken and as it was drawn. */
static void thaw_rest(void) {
	if (!cp.thaw_due) return;
	cp.thaw_due = false;
	if (snap_stale()) {
		thaw();
		return;
	}
	lv_display_t *d = lv_obj_get_display(cp.root);
	lv_obj_update_layout(cp.root); /* anything else that was due redraws as usual */
	lv_display_enable_invalidation(d, false);
	thaw();
	lv_obj_update_layout(cp.root);
	lv_display_enable_invalidation(d, true);
	if (cp.r <= 0) return;
	lv_area_t left = {0, cp.h - cp.r, cp.r - 1, cp.h - 1}, right = {W - cp.r, cp.h - cp.r, W - 1, cp.h - 1};
	lv_obj_invalidate_area(cp.root, &left);
	lv_obj_invalidate_area(cp.root, &right);
}

/* The slide's last frame is out. */
static void on_refr_ready(lv_event_t *e) {
	(void)e;
	thaw_rest();
}

/* Everything on the panel read again, and its backdrop. */
static void read_all(void) {
	const ui_actions_t *a = ui_actions();
	if (a && a->get_brightness) {
		int b = a->get_brightness();
		cp.brightness.value = b < DISPLAY_BRIGHTNESS_MIN ? DISPLAY_BRIGHTNESS_MIN : b > DISPLAY_BRIGHTNESS_MAX ? DISPLAY_BRIGHTNESS_MAX : b;
		paint_slider(&cp.brightness);
	}
	tiles_shown();
	date_shown();
	usb_shown();
	hp_shown();
	if (cp.volume.row) volume_read(); /* the max volume may have changed in Sound */
	cpwidgets_visible(true);
	bd_build(); /* a cover that changed while closed, a thumb that came late, the first open */
}

/* A finger landed on the band, which a pull may follow: what its first frame waits for (the readings, the picture) is
 * done now, while the finger is still on its way to PULL_LOCK. Nothing shows yet. */
static void prime(void) {
	if (cp.shown || cp.primed || look_wanted() != cp_look) return;
	read_all();
	cp.primed = snap_take();
	if (!cp.primed) cpwidgets_visible(false);
}

/* No pull came of it. */
static void unprime(void) {
	if (!cp.primed) return;
	cp.primed = false;
	cpwidgets_visible(false);
	snap_free();
}

/* Shown over everything but the status bar. */
static void show(void) {
	if (cp.shown) return;
	look_check();
	cp.shown = true;
	if (cp.dirty_while_frozen) cp.primed = false; /* changed since the press */
	if (!cp.primed) read_all();
	lv_obj_remove_flag(cp.root, LV_OBJ_FLAG_HIDDEN);
	lv_obj_move_foreground(cp.root); /* over Now Playing, which moves itself to the front when it opens */
	statusbar_over_panel(true, look_dark());
}

static void hide(void) {
	lv_anim_delete(&cp, set_y);
	set_y(&cp, -cp.h);
	thaw();
	snap_free();
	cp.shown = false;
	/* A press still on a slider ends here, so a brightness it changed is saved. Only the screen
	 * off closes the panel under a held press, which the host checks cannot script. */
	slider_release(&cp.brightness);
	slider_release(&cp.volume);
	cpwidgets_visible(false);
	lv_obj_add_flag(cp.root, LV_OBJ_FLAG_HIDDEN);
	statusbar_over_panel(false, look_dark());
}

static void slide_done(lv_anim_t *a) {
	(void)a;
	if (cp.y <= -cp.h) hide();
	else if (cp.y >= 0 && cp.frozen) {
		cp.thaw_due = true; /* once the screen shows the picture at rest (on_refr_ready): now, if it does already */
		if (lv_obj_get_display(cp.root)->inv_p == 0) thaw_rest();
	}
}

/* Ease-out, in proportion to the distance: SLIDE_MS for the whole height. */
static void slide(int32_t to) {
	int32_t from = cp.y;
	lv_anim_delete(&cp, set_y);
	if (to != from) freeze();
	uint32_t ms = (uint32_t)abs(to - from) * SLIDE_MS / H;
	if (ms == 0) {
		set_y(&cp, to);
		slide_done(NULL);
		return;
	}
	lv_anim_t a;
	lv_anim_init(&a);
	lv_anim_set_var(&a, &cp);
	lv_anim_set_exec_cb(&a, set_y);
	lv_anim_set_values(&a, from, to);
	lv_anim_set_duration(&a, ms);
	lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
	lv_anim_set_completed_cb(&a, slide_done);
	a.act_time = 16; /* a refresh: the next frame already moves, rather than showing the start again */
	lv_anim_start(&a);
}

void cpanel_open(void) {
	if (!cp.ready || cp.disabled) return;
	show();
	slide(0);
}

void cpanel_close(void) {
	if (!cp.ready || !cp.shown) return;
	slide(-cp.h);
}

/* The gestures forget the touch: both recognisers start again with the next press. */
static void forget(void) {
	unprime();
	edgepull_reset(&cp.down, KIT_STATUS_H, PULL_LOCK, cp.h / 3);
	reset_up();
	cp.claim = cp.pulling = cp.blocked = cp.outside = false;
	cp.swallow = cp.touching; /* a touch held through this is nobody's, to its release */
}

void cpanel_close_now(void) {
	if (!cp.ready) return;
	forget();
	if (cp.shown) hide();
}

void cpanel_set_blocked(bool on) {
	cp.disabled = on;
	if (on) cpanel_close_now();
}

bool cpanel_is_open(void) {
	return cp.ready && cp.shown;
}

lv_obj_t *cpanel_root(void) {
	return cp.root;
}

void cpanel_bt_changed(void) {
	touched();
	if (cp.ready && cp.tile[CPT_BT].obj) bluetooth_shown();
	if (cp.ready) cpwidgets_bt_changed(); /* the headphones' battery, the device's name */
	if (cp.ready) hp_shown();
}

void cpanel_wifi_changed(void) {
	if (cp.ready && cp.tile[CPT_WIFI].obj) wifi_shown();
}

void cpanel_sleep_changed(void) {
	touched();
	if (cp.ready && cp.tile[CPT_SLEEP].obj) sleep_shown();
	if (cp.ready) cpwidgets_sleep_changed();
}

void cpanel_night_changed(void) {
	if (cp.ready && cp.tile[CPT_NIGHT].obj) night_shown();
}

void cpanel_place(int32_t y) {
	if (!cp.ready || cp.disabled) return;
	lv_anim_delete(&cp, set_y);
	show();
	freeze();
	set_y(&cp, y < -cp.h ? -cp.h : y > 0 ? 0 : y);
}

void cpanel_settle(bool open) {
	if (!cp.ready || !cp.shown) return;
	slide(open ? 0 : -cp.h);
}

/* As nowplaying.c's: LVGL drops the press under the finger, so nothing under it clicks. */
static void lock_touch(void) {
	lv_indev_t *pointer = lv_indev_active();
	if (pointer) {
		lv_indev_reset(pointer, NULL);
		lv_indev_wait_release(pointer);
	}
}

/* Closed: a drag down that begins in the status bar's band pulls the panel down with the finger
 * and settles open past a third of its height (D6). A touch that begins in the band is ours to
 * its release, though LVGL still has its press until the drag locks (a tap there still clicks).
 * A touch that meets an open sheet is its scrim's, to the release (D7): on Now Playing the same
 * drag closes the sheet, and must not then open the panel. */
static bool pull_down(bool pressed, int32_t x, int32_t y, uint32_t now, bool fresh) {
	if (fresh) cp.blocked = false;
	if (!cp.pulling && sheet_is_open()) cp.blocked = true;
	if (cp.blocked) {
		unprime();
		edgepull_reset(&cp.down, KIT_STATUS_H, PULL_LOCK, cp.h / 3);
		cp.claim = false;
		if (!pressed) cp.blocked = false;
		return false;
	}
	if (fresh) {
		cp.claim = y < KIT_STATUS_H;
		if (cp.claim) prime();
	}
	int32_t dy;
	switch (edgepull_feed(&cp.down, pressed, x, y, now, &dy)) {
	case SWIPE_BEGIN:
		lock_touch();
		touch_set_gesture_active(true);
		cp.pulling = true;
		cpanel_place(dy - cp.h);
		break;
	case SWIPE_MOVE:
		if (cp.pulling) cpanel_place((dy > cp.h ? cp.h : dy) - cp.h);
		break;
	case SWIPE_COMMIT:
	case SWIPE_CANCEL:
		if (cp.pulling) {
			cp.pulling = false;
			cpanel_settle(cp_settle_open(dy, cp.h));
		}
		break;
	default:
		break;
	}
	bool claimed = cp.claim;
	if (!pressed) {
		cp.claim = false;
		unprime();
	}
	return claimed;
}

/* Open: a swipe up anywhere on it (y mirrored) lifts it with the finger and settles closed past
 * a quarter of its height or on a quick flick. A slider under the finger stops.
 * A sheet over it (Power) has the touch. */
static void push_up(bool pressed, int32_t x, int32_t y, uint32_t now) {
	if (sheet_is_open()) {
		reset_up();
		touch_set_gesture_active(false);
		if (cp.y != 0 || cp.frozen) cpanel_settle(true); /* a sheet that opened mid-drag: the panel rests, live */
		return;
	}
	int32_t dy;
	switch (edgepull_feed(&cp.up, pressed, x, H - y, now, &dy)) {
	case SWIPE_BEGIN:
		slider_release(&cp.brightness);
		slider_release(&cp.volume);
		lock_touch();
		touch_set_gesture_active(true);
		cpanel_place(-dy);
		break;
	case SWIPE_MOVE:
		cpanel_place(-(dy > cp.h ? cp.h : dy));
		break;
	case SWIPE_COMMIT: /* the distance, or a flick */
		cpanel_settle(false);
		break;
	case SWIPE_CANCEL:
		cpanel_settle(true);
		break;
	default:
		break;
	}
}

bool cpanel_touch(bool pressed, int32_t x, int32_t y, uint32_t now) {
	if (!cp.ready || cp.disabled) return false;
	bool fresh = pressed && !cp.touching;
	cp.touching = pressed;
	if (fresh) thaw_rest(); /* a press lands on the controls, not on their picture */
	if (cp.swallow || lv_anim_get(&cp, set_y)) { /* a slide finishes on its own */
		forget();
		cp.swallow = pressed;
		return true;
	}
	if (cp.pulling || !cp.shown) return pull_down(pressed, x, y, now, fresh);
	/* A sheet over the panel (USB) has the touch: a swipe down on it closes it, as anywhere else. The panel
	 * still owns it, so nothing under the panel moves (nav does not reach the sheet past us). */
	if (sheet_is_open()) {
		push_up(pressed, x, y, now); /* rests the panel */
		cp.outside = false;
		sheet_touch(pressed, x, y, now);
		return true;
	}
	/* A swipe up anywhere, on the panel or the scrim below it, lifts it (push_up). A touch that begins on the scrim
	 * and stays put is a tap that closes it; any other drag there does nothing. */
	if (fresh) {
		cp.outside = !sheet_is_open() && y >= cp.y + cp.h;
		cp.out_x = x;
		cp.out_y = y;
		cp.out_moved = false;
	}
	push_up(pressed, x, y, now);
	if (cp.outside) {
		if (LV_ABS(x - cp.out_x) > TAP_SLOP || LV_ABS(y - cp.out_y) > TAP_SLOP) cp.out_moved = true;
		if (!pressed) {
			cp.outside = false;
			if (!cp.out_moved && cp.shown && !lv_anim_get(&cp, set_y)) cpanel_close();
		}
	}
	return true; /* nothing moves under it */
}
