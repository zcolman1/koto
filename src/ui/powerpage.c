#include "src/ui/powerpage.h"

#include <stddef.h>
#include <stdio.h>
#include <unistd.h>

#include "lvgl.h"
#include "src/core/lang.h"
#include "src/device/display.h"
#include "src/ui/closering.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/kit.h"
#include "src/ui/lockscreen.h"
#include "src/ui/nav.h"
#include "src/ui/style.h"
#include "src/ui/theme.h"
#include "src/ui/touch.h"

#define W 480
#define H 800

/* The two buttons side by side: a ring, and inside it, a gap away, a disc with the glyph. */
#define RING 200
#define RING_W 8
#define DISC 168
#define RING_Y 254
#define OFF_X KIT_MARGIN
#define RESTART_X (W - KIT_MARGIN - RING)
#define MIDDLE_X ((W - RING) / 2)
#define HINT_Y 176
#define NAME_Y (RING_Y + RING + 22)
#define NAME_W (RING + 24)
#define CANCEL_W 220
#define CANCEL_H KIT_BUTTON_H
#define CANCEL_Y 688

#define FULL 1000          /* the ring's range */
#define EMPTY_MS 200       /* a whole ring let go; less takes less */
#define STEP_MAX 50u       /* ms of a hold one frame may add (hold_step) */
#define HOLD_SLOP 24       /* a finger may wander this far off the ring */
#define HINT_OPA LV_OPA_70 /* at rest; a press too short lights it for HINT_MS */
#define HINT_MS 900
#define SLIDE_MS 320

typedef struct {
	lv_obj_t *box, *disc, *ring, *name;
	int32_t x;
} button_t;

static struct {
	lv_obj_t *root, *hint, *cancel, *doing;
	button_t b[2]; /* by choice: 0 power off, 1 restart */
	void (*fn)(int choice);
	bool open, done; /* done: a choice is made, the page stays up while the player stops */
	int held;        /* the button under the finger, -1 none */
	uint32_t held_ms, stepped; /* how long, up to the tick hold_step last ran at */
	bool touching;
	bool stale; /* the finger was down as the page opened: not a press here until it lifts */
	bool left;  /* the finger was down as the page closed: not a press on what was under it, either */
	int choice; /* once done */
} pp = {.held = -1};

/* ---- the slide to the middle ---------------------------------------------------------- */

/* t of 256: all but the button held fades out, it goes to the middle, and what koto is doing fades in. */
static void set_slide(void *var, int32_t t) {
	(void)var;
	button_t *pick = &pp.b[pp.choice], *other = &pp.b[!pp.choice];
	lv_opa_t gone = t >= 128 ? 0 : (lv_opa_t)(255 - 2 * t);
	lv_obj_t *fade[] = {other->box, other->name, pick->name, pp.cancel, pp.hint};
	for (size_t i = 0; i < sizeof fade / sizeof fade[0]; i++) lv_obj_set_style_opa(fade[i], gone, 0);
	lv_obj_set_style_opa(pp.doing, t <= 128 ? 0 : (lv_opa_t)LV_MIN(255, 2 * (t - 128)), 0);
	lv_obj_set_x(pick->box, pick->x + (MIDDLE_X - pick->x) * t / 256);
}

/* The choice counts from here; its fn ends the run, and powerpage_closing sees the slide to its end. */
static void choose(int choice) {
	pp.done = true;
	pp.choice = choice;
	pp.held = -1;
	kit_label_set(pp.doing, choice ? tr("Restarting") : tr("Powering off"));
	lv_anim_t a;
	lv_anim_init(&a);
	lv_anim_set_var(&a, &pp);
	lv_anim_set_exec_cb(&a, set_slide);
	lv_anim_set_values(&a, 0, 256);
	lv_anim_set_duration(&a, SLIDE_MS);
	lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
	lv_anim_start(&a);
	void (*fn)(int) = pp.fn;
	pp.fn = NULL;
	if (fn) fn(choice);
}

/* ---- the hold ------------------------------------------------------------------------- */

static void set_ring(void *ring, int32_t v) {
	lv_arc_set_value(ring, v);
}

/* Each frame of a hold, by the time since the last one, but STEP_MAX of it at most: were the UI ever held up, the lift
 * may be waiting to be read, and a tap must not have become a hold meanwhile. */
static void hold_step(void *var, int32_t v) {
	(void)var;
	(void)v;
	pp.held_ms += LV_MIN(lv_tick_elaps(pp.stepped), STEP_MAX);
	pp.stepped = lv_tick_get();
	if (pp.held_ms < POWERPAGE_HOLD_MS) {
		set_ring(pp.b[pp.held].ring, (int32_t)(pp.held_ms * FULL / POWERPAGE_HOLD_MS));
		return;
	}
	set_ring(pp.b[pp.held].ring, FULL);
	lv_anim_delete(&pp, hold_step);
	choose(pp.held);
}

static void hold(int i) {
	pp.held = i;
	pp.held_ms = 0;
	pp.stepped = lv_tick_get();
	lv_anim_delete(pp.b[i].ring, set_ring); /* one still emptying does not count towards this hold */
	set_ring(pp.b[i].ring, 0);
	lv_anim_t a; /* only a clock: hold_step does the timing */
	lv_anim_init(&a);
	lv_anim_set_var(&a, &pp);
	lv_anim_set_exec_cb(&a, hold_step);
	lv_anim_set_values(&a, 0, 1000);
	lv_anim_set_duration(&a, 1000);
	lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
	lv_anim_start(&a);
}

static void set_hint(void *var, int32_t v) {
	(void)var;
	lv_obj_set_style_text_opa(pp.hint, (lv_opa_t)v, 0);
}

/* Let go too soon: the ring empties and the hint says how. */
static void let_go(void) {
	if (pp.held < 0) return;
	lv_anim_delete(&pp, hold_step);
	lv_obj_t *ring = pp.b[pp.held].ring;
	int32_t from = lv_arc_get_value(ring);
	pp.held = -1;
	lv_anim_t a;
	lv_anim_init(&a);
	lv_anim_set_var(&a, ring);
	lv_anim_set_exec_cb(&a, set_ring);
	lv_anim_set_values(&a, from, 0);
	lv_anim_set_duration(&a, (uint32_t)LV_MAX(1, from * EMPTY_MS / FULL));
	lv_anim_start(&a);
	lv_anim_init(&a);
	lv_anim_set_var(&a, pp.hint);
	lv_anim_set_exec_cb(&a, set_hint);
	lv_anim_set_values(&a, LV_OPA_COVER, HINT_OPA);
	lv_anim_set_duration(&a, HINT_MS);
	lv_anim_set_path_cb(&a, lv_anim_path_ease_in);
	lv_anim_start(&a);
}

static bool on_button(const button_t *b, int32_t x, int32_t y, int32_t slop) {
	int32_t dx = x - (b->x + RING / 2), dy = y - (RING_Y + RING / 2), r = RING / 2 + slop;
	return dx * dx + dy * dy <= r * r;
}

/* Every touch is the page's while it shows, and one it closed under until that lifts. */
bool powerpage_touch(bool pressed, int32_t x, int32_t y, uint32_t now) {
	(void)now;
	if (!pp.open) {
		bool ours = pp.left;
		pp.left = pp.left && pressed;
		return ours;
	}
	if (pp.done) {
		pp.touching = pressed;
		return true;
	}
	if (!pressed) {
		pp.touching = pp.stale = false;
		let_go();
	} else if (pp.stale) {
		return true;
	} else if (!pp.touching) {
		pp.touching = true;
		for (int i = 0; i < 2; i++)
			if (on_button(&pp.b[i], x, y, 0)) hold(i);
	} else if (pp.held >= 0 && !on_button(&pp.b[pp.held], x, y, HOLD_SLOP)) {
		let_go(); /* until the next press */
	}
	return true;
}

/* ---- the page ------------------------------------------------------------------------- */

static void on_cancel(lv_event_t *e) {
	(void)e;
	if (!pp.done) powerpage_close();
}

static lv_obj_t *plain(lv_obj_t *parent, int32_t x, int32_t y, int32_t w, int32_t h) {
	lv_obj_t *o = lv_obj_create(parent);
	lv_obj_remove_style_all(o);
	lv_obj_set_pos(o, x, y);
	lv_obj_set_size(o, w, h);
	lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
	return o;
}

/* A line of text w wide at most, centred on the page (dots end one too long). */
static lv_obj_t *line(const lv_font_t *font, const char *text, int32_t y, int32_t w) {
	lv_obj_t *l = lv_label_create(pp.root);
	style_text_dark(l, font, ROLE_WHITE);
	lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
	lv_obj_set_size(l, w, lv_font_get_line_height(font));
	lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
	lv_label_set_text(l, text);
	lv_obj_align(l, LV_ALIGN_TOP_MID, 0, y);
	return l;
}

static void make_button(button_t *b, int32_t x, const char *glyph, const char *name, role_t glyph_role) {
	b->x = x;
	b->box = plain(pp.root, x, RING_Y, RING, RING);
	b->disc = plain(b->box, (RING - DISC) / 2, (RING - DISC) / 2, DISC, DISC);
	style_bg_dark(b->disc, ROLE_SURFACE);
	lv_obj_set_style_radius(b->disc, LV_RADIUS_CIRCLE, 0);
	lv_obj_t *g = lv_label_create(b->disc);
	style_text_dark(g, &icons_r56, glyph_role);
	lv_label_set_text(g, glyph);
	lv_obj_center(g);

	b->ring = lv_arc_create(b->box);
	lv_obj_remove_style_all(b->ring);
	lv_obj_remove_flag(b->ring, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_size(b->ring, RING, RING);
	for (int part = 0; part < 2; part++) {
		lv_style_selector_t sel = part ? LV_PART_INDICATOR : LV_PART_MAIN;
		lv_obj_set_style_arc_width(b->ring, RING_W, sel);
		lv_obj_set_style_arc_opa(b->ring, part ? LV_OPA_COVER : CLOSERING_TRACK, sel);
		style_apply_dark(b->ring, PROP_ARC, ROLE_WHITE, sel);
	}
	lv_arc_set_rotation(b->ring, 270);
	lv_arc_set_bg_angles(b->ring, 0, 360);
	lv_arc_set_range(b->ring, 0, FULL);

	b->name = line(type_body, name, NAME_Y, NAME_W);
	lv_obj_align(b->name, LV_ALIGN_TOP_MID, x + RING / 2 - W / 2, NAME_Y);
}

void powerpage_create(void) {
	/* Full screen and clickable: every press lands here, nothing under it hears one. */
	pp.root = plain(lv_layer_top(), 0, 0, W, H);
	lv_obj_add_flag(pp.root, LV_OBJ_FLAG_CLICKABLE);
	style_bg_dark(pp.root, ROLE_BLACK);

	pp.hint = line(type_label, tr("Press and hold"), HINT_Y, W - 2 * KIT_MARGIN);
	/* The one colour on the page: the glyph that turns it all off. */
	make_button(&pp.b[0], OFF_X, ICON_POWER, tr("Power off"), ROLE_HEART);
	make_button(&pp.b[1], RESTART_X, ICON_ARROW_CLOCKWISE, tr("Restart"), ROLE_WHITE);
	pp.doing = line(type_headline, "", NAME_Y, W - 2 * KIT_MARGIN);

	pp.cancel = plain(pp.root, (W - CANCEL_W) / 2, CANCEL_Y, CANCEL_W, CANCEL_H);
	style_pressable_dark(pp.cancel, ROLE_SURFACE, ROLE_PRESSED);
	lv_obj_add_flag(pp.cancel, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_style_radius(pp.cancel, LV_RADIUS_CIRCLE, 0);
	lv_obj_t *c = lv_label_create(pp.cancel);
	style_text_dark(c, type_button, ROLE_WHITE);
	lv_label_set_text(c, tr("Cancel"));
	lv_obj_center(c);
	lv_obj_add_event_cb(pp.cancel, on_cancel, LV_EVENT_CLICKED, NULL);

	lv_obj_add_flag(pp.root, LV_OBJ_FLAG_HIDDEN);
}

static void stop_anims(void) {
	lv_anim_delete(&pp, set_slide);
	lv_anim_delete(&pp, hold_step);
	lv_anim_delete(pp.hint, set_hint);
	for (int i = 0; i < 2; i++) lv_anim_delete(pp.b[i].ring, set_ring);
}

/* As it opens: both buttons in their places, their rings empty. */
static void reset(void) {
	stop_anims();
	for (int i = 0; i < 2; i++) {
		pp.choice = i;
		set_slide(NULL, 0); /* each back from where it slid */
		lv_arc_set_value(pp.b[i].ring, 0);
	}
	set_hint(NULL, HINT_OPA);
	pp.held = -1;
	pp.done = pp.touching = pp.left = false;
}

static void show(void) {
	lv_obj_move_foreground(pp.root);
	lv_obj_remove_flag(pp.root, LV_OBJ_FLAG_HIDDEN);
}

void powerpage_open(void (*on_choice)(int choice)) {
	powerpage_close(); /* an open page's answer goes to its own on_choice */
	reset();
	/* A finger already down: what it was on hears the touch end here, and gets no tap or drag from its lift. */
	lockscreen_let_go();
	nav_cancel_touch();
	pp.stale = touch_is_down();
	if (pp.stale) touch_drop_press();
	pp.fn = on_choice;
	pp.open = true;
	show();
}

void powerpage_close(void) {
	if (!pp.open) return;
	stop_anims();
	pp.left = pp.touching || pp.stale;
	pp.open = pp.touching = pp.stale = false;
	pp.held = -1;
	lv_obj_add_flag(pp.root, LV_OBJ_FLAG_HIDDEN);
	void (*fn)(int) = pp.fn;
	pp.fn = NULL;
	if (fn) fn(-1);
}

bool powerpage_is_open(void) {
	return pp.open;
}

lv_obj_t *powerpage_root(void) {
	return pp.root;
}

void powerpage_closing(bool restart) {
	if (pp.open && pp.done && pp.choice == restart) { /* held here: its slide first (a try is a frame, or 2 ms) */
		for (int i = 0; i < SLIDE_MS && lv_anim_get(&pp, set_slide); i++) {
			lv_refr_now(NULL);
			usleep(2000);
		}
	}
	reset();
	pp.open = pp.done = true;
	pp.choice = restart;
	pp.fn = NULL;
	kit_label_set(pp.doing, restart ? tr("Restarting") : tr("Powering off"));
	set_slide(NULL, 256);
	lv_arc_set_value(pp.b[restart].ring, FULL);
	show();
	lv_refr_now(NULL);
	printf("ui: %s\n", restart ? "restarting" : "powering off");
	bool ring = closering_init(W / 2, RING_Y + RING / 2, RING / 2, RING_W, style_rgb_dark(ROLE_WHITE));
	display_run_alone(ring ? closering_draw : NULL); /* no memory: the frame above stays */
}
