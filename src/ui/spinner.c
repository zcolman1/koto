#include "src/ui/spinner.h"

#include "src/ui/kit.h"

#define TURN_MS 1000
#define SPINNERS_MAX 24

typedef struct {
	lv_obj_t *ring;
	bool on;
	uint32_t since, after; /* asked for at that tick; shown that much later */
} spinner_t;

static struct {
	spinner_t s[SPINNERS_MAX];
	size_t n;
	bool dark;
} sp;

/* Those whose wait is over come up; only those in sight are drawn again. */
static void spin(void *var, int32_t angle) {
	(void)var;
	for (spinner_t *s = sp.s; s < sp.s + sp.n; s++) {
		if (!s->on) continue;
		if (lv_obj_has_flag(s->ring, LV_OBJ_FLAG_HIDDEN) && lv_tick_elaps(s->since) >= s->after)
			lv_obj_remove_flag(s->ring, LV_OBJ_FLAG_HIDDEN);
		if (lv_obj_is_visible(s->ring)) lv_arc_set_rotation(s->ring, angle);
	}
}

static void run(void) {
	bool want = false;
	for (size_t i = 0; i < sp.n && !sp.dark; i++) want |= sp.s[i].on;
	bool running = lv_anim_get(&sp, spin) != NULL;
	if (want == running) return;
	if (!want) {
		lv_anim_delete(&sp, spin);
		return;
	}
	lv_anim_t a;
	lv_anim_init(&a);
	lv_anim_set_var(&a, &sp);
	lv_anim_set_exec_cb(&a, spin);
	lv_anim_set_values(&a, 0, 360);
	lv_anim_set_duration(&a, TURN_MS);
	lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
	lv_anim_start(&a);
}

lv_obj_t *spinner_create(lv_obj_t *parent, int32_t size, int32_t w, role_t role) {
	LV_ASSERT(sp.n < SPINNERS_MAX);
	lv_obj_t *r = lv_arc_create(parent);
	lv_obj_remove_style_all(r);
	lv_obj_remove_flag(r, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_size(r, size, size);
	for (int part = 0; part < 2; part++) {
		lv_style_selector_t sel = part ? LV_PART_INDICATOR : LV_PART_MAIN;
		lv_obj_set_style_arc_width(r, w, sel);
		lv_obj_set_style_arc_opa(r, part ? LV_OPA_COVER : LV_OPA_20, sel);
		lv_obj_set_style_arc_rounded(r, part == 1, sel);
		style_apply(r, PROP_ARC, role, sel);
	}
	lv_arc_set_bg_angles(r, 0, 360);
	lv_arc_set_range(r, 0, 1000);
	lv_arc_set_value(r, 280);
	lv_obj_add_flag(r, LV_OBJ_FLAG_HIDDEN);
	sp.s[sp.n++].ring = r;
	return r;
}

void spinner_set(lv_obj_t *spinner, bool on, uint32_t after_ms) {
	spinner_t *s = sp.s;
	while (s < sp.s + sp.n && s->ring != spinner) s++;
	if (s == sp.s + sp.n || s->on == on) return;
	s->on = on;
	s->since = lv_tick_get();
	s->after = after_ms;
	lv_obj_set_flag(spinner, LV_OBJ_FLAG_HIDDEN, !on || after_ms);
	run();
}

lv_obj_t *spinner_create_page(lv_obj_t *body) {
	return spinner_create(body, SPINNER_PAGE, 6, ROLE_ACCENT);
}

void spinner_set_page(lv_obj_t *spinner, bool on, int32_t top) {
	int32_t bottom = kit_content_bottom() - KIT_STATUS_H - KIT_TOPBAR_H;
	if (on) lv_obj_align(spinner, LV_ALIGN_TOP_MID, 0, top + (bottom - top - SPINNER_PAGE) / 2);
	spinner_set(spinner, on, SPINNER_PAGE_AFTER_MS);
}

void spinner_screen(bool on) {
	sp.dark = !on;
	run();
}
