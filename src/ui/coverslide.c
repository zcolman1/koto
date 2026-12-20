#include "src/ui/coverslide.h"

#include <stdlib.h>
#include <string.h>

#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/nighttint.h"
#include "src/ui/style.h"
#include "src/ui/thumbs.h"

#define GLIDE_MS 120 /* the release's glide: this, and as much again for a whole cover's way */
#define GLIDE_MORE_MS 150
#define GIVE 72      /* with nothing that way the cover never goes further than this */
#define CORNER_MAX 16

typedef struct {
	uint16_t px[4][CORNER_MAX * CORNER_MAX]; /* tinted, not rounded */
} corners_t;

static struct {
	coverslide_cfg_t c;
	lv_obj_t *box, *img, *radio; /* the neighbour's */
	lv_image_dsc_t dsc;
	uint16_t *px;
	bool ok;   /* px holds key's cover */
	char key[17];
	corners_t main_c, next_c;
	enum { REST, DRAG, GLIDE, DONE } state; /* DONE: over, the owner has not settled it yet */
	bool has;     /* there is a neighbour */
	bool skipped; /* the glide, or the place, is the neighbour's at the centre */
	int dir;
	int32_t off;  /* the page's cover's offset now */
	int32_t from; /* where the drag took it */
} cs;

static int32_t pitch(void) {
	return cs.c.size + COVERSLIDE_GAP;
}

/* The corner's square (0 top left, 1 top right, 2 bottom left, 3 bottom right) in px. */
static uint16_t *corner_at(uint16_t *px, int i) {
	int s = cs.c.size, r = cs.c.radius;
	return px + (size_t)(i & 2 ? s - r : 0) * (size_t)s + (i & 1 ? s - r : 0);
}

static void corners_copy(uint16_t *px, corners_t *c, bool save) {
	int r = cs.c.radius;
	for (int i = 0; i < 4; i++) {
		uint16_t *p = corner_at(px, i);
		for (int y = 0; y < r; y++, p += cs.c.size) {
			uint16_t *k = c->px[i] + y * r;
			if (save) memcpy(k, p, (size_t)r * sizeof *k);
			else memcpy(p, k, (size_t)r * sizeof *k);
		}
	}
}

static uint16_t behind_at(int x, int y, void *ud) {
	return cs.c.behind(x + *(const int32_t *)ud, y, NULL);
}

/* The cover's corners rounded into what is behind them off px from the cover's place: a background made from the cover
 * differs along the way. */
static void round_at(uint16_t *px, corners_t *c, int32_t off) {
	corners_copy(px, c, false);
	pxscale_round_565_over(px, cs.c.size, cs.c.radius, behind_at, &off);
}

static void place(int32_t off) {
	cs.off = off;
	if (*cs.c.ok) round_at(*cs.c.px, &cs.main_c, off);
	lv_obj_set_x(cs.c.box, cs.c.x + off);
	if (cs.has) {
		int32_t n = off - cs.dir * pitch();
		if (cs.ok) round_at(cs.px, &cs.next_c, n);
		lv_obj_set_x(cs.box, cs.c.x + n);
	}
	cs.c.moved(abs(off));
}

static void show_px(lv_obj_t *box, lv_obj_t *img, lv_image_dsc_t *d, bool on) {
	lv_obj_set_style_bg_opa(box, on ? LV_OPA_TRANSP : LV_OPA_COVER, 0); /* the image is opaque and fills it */
	lv_obj_set_flag(img, LV_OBJ_FLAG_HIDDEN, !on);
	if (!on) return;
	lv_image_cache_drop(d);
	lv_image_set_src(img, d);
	lv_obj_invalidate(img);
}

/* The neighbour's cover, once there is one to show. */
static void load_next(const uint16_t *raw) {
	if (cs.ok || !cs.has || !cs.key[0]) return;
	size_t n = (size_t)cs.c.size * (size_t)cs.c.size;
	if (!cs.px) cs.px = malloc(n * sizeof *cs.px);
	if (!cs.px) return;
	if (raw) memcpy(cs.px, raw, n * sizeof *cs.px);
	else if (!thumbs_copy(cs.key, cs.c.size, cs.px)) return;
	nighttint_buf(cs.px, cs.c.size, cs.c.size, cs.c.size);
	corners_copy(cs.px, &cs.next_c, true);
	cs.dsc = *cs.c.dsc;
	cs.dsc.data = (const uint8_t *)cs.px;
	cs.ok = true;
	round_at(cs.px, &cs.next_c, cs.off - cs.dir * pitch());
	show_px(cs.box, cs.img, &cs.dsc, true);
}

static void glide_cb(void *var, int32_t v) {
	(void)var;
	place(v);
}

static void glide_done(lv_anim_t *a) {
	(void)a;
	cs.state = DONE;
	cs.c.settle();
}

void coverslide_init(const coverslide_cfg_t *c) {
	memset(&cs, 0, sizeof cs);
	cs.c = *c;
	lv_obj_t *page = lv_obj_get_parent(c->box);
	cs.box = lv_obj_create(page);
	lv_obj_remove_style_all(cs.box);
	lv_obj_remove_flag(cs.box, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_size(cs.box, c->size, c->size);
	lv_obj_set_pos(cs.box, c->x, lv_obj_get_style_y(c->box, 0));
	lv_obj_set_style_radius(cs.box, c->radius, 0);
	lv_obj_add_flag(cs.box, LV_OBJ_FLAG_HIDDEN);
	lv_obj_move_to_index(cs.box, lv_obj_get_index(c->box)); /* beside it: under what is over the cover */
	cs.img = lv_image_create(cs.box);
	lv_obj_remove_flag(cs.img, LV_OBJ_FLAG_CLICKABLE);
	cs.radio = lv_label_create(cs.box);
	style_text(cs.radio, &icons_r64, ROLE_ON_ACCENT);
	lv_label_set_text(cs.radio, ICON_RADIO);
	lv_obj_center(cs.radio);
}

/* The skip's cover becomes the page's, in its place: the pixels change hands. */
static void take(void) {
	uint16_t *px = *cs.c.px;
	if (cs.ok) {
		*cs.c.px = cs.px;
		cs.px = px;
		cs.main_c = cs.next_c;
		cs.c.dsc->data = (const uint8_t *)*cs.c.px;
	}
	*cs.c.ok = cs.ok;
	show_px(cs.c.box, cs.c.img, cs.c.dsc, cs.ok);
}

bool coverslide_begin(int dir, const coverslide_next_t *next) {
	lv_anim_delete(&cs, glide_cb);
	bool taken = cs.state != REST && cs.skipped && cs.has;
	if (taken) {
		take();
	} else if (cs.state == REST && *cs.c.ok) {
		int r = cs.c.radius;
		corners_copy((uint16_t *)cs.c.raw, &cs.main_c, true);
		for (int i = 0; i < 4; i++) nighttint_buf(cs.main_c.px[i], r, r, r);
	}
	cs.from = taken || dir != cs.dir || cs.state == REST ? 0 : cs.off; /* caught on its way back: on from there */
	cs.off = cs.from;
	cs.skipped = false;
	cs.state = DRAG;
	cs.dir = dir;
	cs.has = next != NULL;
	cs.ok = false;
	lv_obj_set_flag(cs.box, LV_OBJ_FLAG_HIDDEN, !next);
	if (next) {
		memcpy(cs.key, next->key, sizeof cs.key);
		bool icon = next->station && !next->key[0];
		style_bg(cs.box, icon ? ROLE_ACCENT_FILL : ROLE_PRESSED);
		lv_obj_set_flag(cs.radio, LV_OBJ_FLAG_HIDDEN, !icon);
		show_px(cs.box, cs.img, &cs.dsc, false);
		load_next(next->raw);
	}
	return taken;
}

void coverslide_drag(int32_t dx) {
	if (cs.state != DRAG) return;
	/* A drag is read as each frame begins, and a reading that asks for no redraw would end the frames until the
	 * panel's next report. */
	lv_timer_resume(lv_display_get_refr_timer(lv_obj_get_display(cs.c.box)));
	int32_t d = abs(cs.from) + dx;
	if (!cs.has) d = GIVE * d / (d + 2 * GIVE); /* less and less */
	else if (d > pitch()) d = pitch();
	if (cs.dir * d != cs.off) place(cs.dir * d);
}

void coverslide_release(bool skipped) {
	if (cs.state != DRAG) return;
	cs.skipped = skipped && cs.has;
	int32_t to = cs.skipped ? cs.dir * pitch() : 0;
	cs.state = GLIDE;
	if (to == cs.off) {
		glide_done(NULL);
		return;
	}
	lv_anim_t a;
	lv_anim_init(&a);
	lv_anim_set_var(&a, &cs);
	lv_anim_set_exec_cb(&a, glide_cb);
	lv_anim_set_values(&a, cs.off, to);
	lv_anim_set_duration(&a, GLIDE_MS + (uint32_t)abs(to - cs.off) * GLIDE_MORE_MS / (uint32_t)pitch());
	lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
	lv_anim_set_completed_cb(&a, glide_done);
	a.act_time = 16; /* a refresh: the next frame already moves */
	lv_anim_start(&a);
}

bool coverslide_busy(void) {
	return cs.state != REST;
}

bool coverslide_moving(void) {
	return cs.state == DRAG || cs.state == GLIDE;
}

void coverslide_art_ready(void) {
	if (cs.state != REST) load_next(NULL);
}

void coverslide_rest(bool corners) {
	if (cs.state == REST) return;
	lv_anim_delete(&cs, glide_cb);
	cs.state = REST;
	cs.has = cs.ok = cs.skipped = false;
	cs.off = 0;
	if (corners && *cs.c.ok) round_at(*cs.c.px, &cs.main_c, 0);
	lv_obj_set_x(cs.c.box, cs.c.x);
	lv_obj_add_flag(cs.box, LV_OBJ_FLAG_HIDDEN);
	cs.c.moved(0);
}

void coverslide_free(void) {
	coverslide_rest(true);
	free(cs.px);
	cs.px = NULL;
}
