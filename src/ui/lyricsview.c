#include "src/ui/lyricsview.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "src/core/lang.h"
#include "src/library/lrc.h"
#include "src/ui/kit.h"
#include "src/ui/style.h"
#include "src/ui/theme.h"

#define PAD_L 40        /* the text's margins: the seek bar's at the left; less at the right, where lines end unevenly */
#define PAD_R 24
#define FADE_TOP 56     /* the lines go under these at the edges: none is cut across */
#define FADE_BOTTOM 72
#define PLAIN_GAP 6     /* between plain lines */
#define SYNCED_GAP 16   /* between synced lines; a tap in the gap goes to the nearer line */
#define TICK_MS 100     /* the current line's clock, while shown and playing */
#define FOLLOW_MS 200   /* the scroll to a new current line */
#define HAND_MS 5000    /* a drag by hand stops the following until this long after it ends */
#define OPA_OTHER LV_OPA_50 /* synced lines but the current one; "No lyrics" too */

struct lyricsview {
	lv_obj_t *frame; /* the box and, over it, the fades: nothing of its own, the page's background shows */
	struct {
		lv_obj_t *img;
		uint8_t *px; /* the page's background again, more and more of it toward the edge; NULL while there is none */
		lv_image_dsc_t dsc;
	} fade[2]; /* top, bottom */
	lv_obj_t *box; /* scrolls; its children are the lines (or the one "No lyrics" label) */
	lv_style_t row; /* the lines' width cap: they wrap in the box */
	int32_t w, h;
	void (*seek)(uint64_t ms);
	lrc_t lrc; /* the lines' text lives in its buffer */
	bool synced; /* lrc holds timed lines: they follow the position and seek on a tap */
	long current; /* the synced line at full white, -1 for none */
	uint64_t at_ms; /* the last position given ... */
	uint32_t at_tick; /* ... and when, so the wall clock carries it while playing */
	bool playing, shown;
	bool hand; /* a drag by hand scrolled the box: no following until the back timer */
	bool moving; /* the view scrolls the box itself: its scroll events are not a hand's */
	lv_timer_t *tick, *back;
};

/* ---- the current line ------------------------------------------------------ */

static uint64_t now_ms(const lyricsview_t *v) {
	return v->at_ms + (v->playing ? lv_tick_elaps(v->at_tick) : 0);
}

static void set_scroll(void *var, int32_t y) {
	lyricsview_t *v = var;
	v->moving = true;
	lv_obj_scroll_to_y(v->box, y, LV_ANIM_OFF);
	v->moving = false;
}

/* The scroll that puts the current line a third of the way down (synced lines are padded so that any line can sit
 * there; before the first, the top). */
static int32_t follow_y(const lyricsview_t *v) {
	if (!v->synced || v->current < 0) return 0;
	lv_obj_t *l = lv_obj_get_child(v->box, (int32_t)v->current);
	return l ? lv_obj_get_y(l) + lv_obj_get_style_pad_top(v->box, 0) - v->h / 3 : 0;
}

static void follow(lyricsview_t *v, bool anim) {
	lv_anim_delete(v, set_scroll);
	int32_t from = lv_obj_get_scroll_y(v->box), to = follow_y(v);
	if (from == to) return;
	if (!anim) {
		set_scroll(v, to);
		return;
	}
	lv_anim_t a;
	lv_anim_init(&a);
	lv_anim_set_var(&a, v);
	lv_anim_set_exec_cb(&a, set_scroll);
	lv_anim_set_values(&a, from, to);
	lv_anim_set_duration(&a, FOLLOW_MS);
	lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
	lv_anim_start(&a);
}

static void paint_line(lyricsview_t *v, long i, lv_opa_t opa) {
	lv_obj_t *l = i >= 0 ? lv_obj_get_child(v->box, (int32_t)i) : NULL;
	if (l) lv_obj_set_style_text_opa(l, opa, 0);
}

/* The line at the position now: recoloured, and followed unless a hand holds the box. Only while shown (the show
 * brings it up to date). */
static void update(lyricsview_t *v) {
	if (!v->synced || !v->shown) return;
	long i = lrc_line_at(&v->lrc, (int64_t)now_ms(v));
	if (i == v->current) return;
	paint_line(v, v->current, OPA_OTHER);
	paint_line(v, i, LV_OPA_COVER);
	v->current = i;
	printf("lyrics: line %ld\n", i);
	fflush(stdout);
	if (!v->hand) follow(v, true);
}

/* The clock runs only while the view is on screen and the track plays. */
static void run_tick(lyricsview_t *v) {
	if (v->shown && v->playing && v->synced) lv_timer_resume(v->tick);
	else lv_timer_pause(v->tick);
}

static void on_tick(lv_timer_t *t) {
	update(lv_timer_get_user_data(t));
}

/* ---- the hand ------------------------------------------------------------------ */

static void on_back(lv_timer_t *t) {
	lyricsview_t *v = lv_timer_get_user_data(t);
	lv_timer_pause(t);
	v->hand = false;
	if (v->shown) follow(v, true);
}

/* A scroll the pointer began (not the view's own) holds the following; its end, momentum and all, starts the wait. */
static void on_scroll(lv_event_t *e) {
	lyricsview_t *v = lv_event_get_user_data(e);
	if (v->moving || !v->synced) return;
	if (lv_event_get_code(e) == LV_EVENT_SCROLL_BEGIN) {
		lv_indev_t *in = lv_indev_active();
		if (!in || lv_indev_get_scroll_obj(in) != v->box) return;
		v->hand = true;
		lv_anim_delete(v, set_scroll);
		lv_timer_pause(v->back);
	} else if (v->hand) {
		lv_timer_reset(v->back);
		lv_timer_resume(v->back);
	}
}

/* A tap level with a synced line, beside a short one's text too, seeks to it, and goes no further (Now Playing's tap
 * would close the view); one above the first or below the last does, as a hold anywhere. */
static void on_tap(lv_event_t *e) {
	lyricsview_t *v = lv_event_get_user_data(e);
	lv_indev_t *in = lv_indev_active();
	if (!v->synced || !in) return;
	lv_point_t p;
	lv_indev_get_point(in, &p);
	for (size_t i = 0; i < v->lrc.n; i++) {
		lv_obj_t *l = lv_obj_get_child(v->box, (int32_t)i);
		if (!l) return;
		lv_area_t a;
		lv_obj_get_coords(l, &a);
		if (p.y < a.y1 - SYNCED_GAP / 2) return; /* above the first: the rest are lower still */
		if (p.y >= a.y2 + 1 + SYNCED_GAP / 2) continue;
		lv_event_stop_bubbling(e);
		if (v->seek) v->seek((uint64_t)v->lrc.lines[i].ms);
		return;
	}
}

/* ---- building ------------------------------------------------------------------ */

lyricsview_t *lyricsview_create(lv_obj_t *parent, int32_t x, int32_t y, int32_t w, int32_t h, void (*seek)(uint64_t ms)) {
	lyricsview_t *v = calloc(1, sizeof *v);
	if (!v) return NULL;
	v->w = w;
	v->h = h;
	v->seek = seek;
	v->current = -1;
	lv_style_init(&v->row);
	lv_style_set_max_width(&v->row, w - PAD_L - PAD_R);

	/* The page's own text colour over its background, so the current line stands out from the others by opacity
	 * alone. */
	lv_obj_t *f = v->frame = lv_obj_create(parent);
	lv_obj_remove_style_all(f);
	lv_obj_set_pos(f, x, y);
	lv_obj_set_size(f, w, h);
	lv_obj_remove_flag(f, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(f, LV_OBJ_FLAG_EVENT_BUBBLE | LV_OBJ_FLAG_HIDDEN); /* a tap or hold is the parent's */
	lv_obj_t *b = v->box = lv_obj_create(f);
	lv_obj_remove_style_all(b);
	lv_obj_set_size(b, w, h);
	style_text(b, type_body, ROLE_TEXT); /* the lines inherit it */
	lv_obj_set_style_pad_right(b, PAD_R, 0);
	lv_obj_set_flex_flow(b, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_scroll_dir(b, LV_DIR_VER);
	lv_obj_set_scrollbar_mode(b, LV_SCROLLBAR_MODE_OFF);
	lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLL_ELASTIC);
	lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_EVENT_BUBBLE); /* a tap or hold is the parent's */
	lv_obj_add_event_cb(b, on_tap, LV_EVENT_SHORT_CLICKED, v); /* not after a hold */
	lv_obj_add_event_cb(b, on_scroll, LV_EVENT_SCROLL_BEGIN, v);
	lv_obj_add_event_cb(b, on_scroll, LV_EVENT_SCROLL_END, v);

	for (int i = 0; i < 2; i++) {
		lv_obj_t *o = v->fade[i].img = lv_image_create(f);
		lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
		lv_obj_set_pos(o, 0, i ? h - FADE_BOTTOM : 0);
		lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
	}

	v->tick = lv_timer_create(on_tick, TICK_MS, v);
	lv_timer_pause(v->tick);
	v->back = lv_timer_create(on_back, HAND_MS, v);
	lv_timer_pause(v->back);
	return v;
}

lv_obj_t *lyricsview_obj(const lyricsview_t *v) {
	return v->frame;
}

static lv_obj_t *line(lyricsview_t *v, const char *text, lv_opa_t opa) {
	lv_obj_t *l = lv_label_create(v->box);
	lv_obj_add_style(l, &v->row, 0);
	lv_obj_set_style_text_opa(l, opa, 0);
	lv_label_set_text_static(l, *text ? text : " "); /* an empty line keeps its height */
	return l;
}

void lyricsview_clear(lyricsview_t *v) {
	lv_anim_delete(v, set_scroll);
	lv_obj_clean(v->box);
	lrc_free(&v->lrc);
	v->synced = false;
	v->current = -1;
	v->at_ms = 0; /* the next track's position comes with its lyrics */
	v->playing = v->hand = false;
	lv_timer_pause(v->back);
	lv_timer_pause(v->tick);
	set_scroll(v, 0);
}

void lyricsview_set(lyricsview_t *v, char *text) {
	lyricsview_clear(v);
	bool ok = text && lrc_parse(text, strlen(text), &v->lrc) && v->lrc.n > 0;
	free(text);
	v->synced = ok && v->lrc.synced;

	int32_t lh = lv_font_get_line_height(type_body);
	lv_obj_set_style_pad_left(v->box, ok ? PAD_L : PAD_R, 0); /* the one line of none is centred */
	if (!ok) {
		lv_obj_set_style_pad_top(v->box, (v->h - lh) / 2, 0);
		lv_obj_set_style_pad_bottom(v->box, 0, 0);
		lv_obj_t *l = line(v, tr("No lyrics for this track"), OPA_OTHER);
		lv_obj_set_width(l, lv_pct(100));
		lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
	} else if (v->synced) {
		/* Padded a third above and two below, so that the first and the last line can sit a third of the way down. */
		lv_obj_set_style_pad_top(v->box, v->h / 3, 0);
		lv_obj_set_style_pad_bottom(v->box, v->h - v->h / 3, 0);
		lv_obj_set_style_pad_row(v->box, SYNCED_GAP, 0);
		for (size_t i = 0; i < v->lrc.n; i++)
			line(v, v->lrc.lines[i].text, OPA_OTHER);
	} else {
		lv_obj_set_style_pad_top(v->box, FADE_TOP, 0); /* at either end of the scroll no line is under a fade */
		lv_obj_set_style_pad_bottom(v->box, FADE_BOTTOM, 0);
		lv_obj_set_style_pad_row(v->box, PLAIN_GAP, 0);
		for (size_t i = 0; i < v->lrc.n; i++)
			line(v, v->lrc.lines[i].text, LV_OPA_COVER);
	}
	lv_obj_update_layout(v->box); /* the lines' places, which the following reads */
	set_scroll(v, 0);
	run_tick(v);
	update(v);
}

void lyricsview_position(lyricsview_t *v, uint64_t ms, bool playing) {
	v->at_ms = ms;
	v->at_tick = lv_tick_get();
	v->playing = playing;
	run_tick(v);
	update(v);
}

void lyricsview_show(lyricsview_t *v, bool on) {
	if (on == v->shown) return;
	v->shown = on;
	if (on) {
		lv_obj_remove_flag(v->frame, LV_OBJ_FLAG_HIDDEN);
		lv_obj_update_layout(v->box);
		update(v);
		if (!v->hand) follow(v, false); /* where the clock is now, at once */
	} else {
		lv_obj_add_flag(v->frame, LV_OBJ_FLAG_HIDDEN);
		lv_anim_delete(v, set_scroll);
		lv_timer_pause(v->back);
		v->hand = false;
	}
	run_tick(v);
}

bool lyricsview_owns_touch(const lyricsview_t *v, int32_t x, int32_t y) {
	if (!v || !v->shown) return false;
	lv_area_t a;
	lv_obj_get_coords(v->box, &a);
	return x >= a.x1 && x <= a.x2 && y >= a.y1 && y <= a.y2;
}

void lyricsview_fade(lyricsview_t *v, uint16_t (*behind)(int32_t x, int32_t y)) {
	for (int k = 0; k < 2; k++) {
		int32_t w = v->w, h = k ? FADE_BOTTOM : FADE_TOP, y0 = k ? v->h - FADE_BOTTOM : 0;
		size_t n = (size_t)w * (size_t)h;
		lv_image_dsc_t *d = &v->fade[k].dsc;
		lv_obj_t *img = v->fade[k].img;
		if (behind && !v->fade[k].px) v->fade[k].px = malloc(n * 3);
		if (!behind || !v->fade[k].px) { /* none (no memory: the lines are cut at the edge) */
			lv_obj_add_flag(img, LV_OBJ_FLAG_HIDDEN);
			if (!v->fade[k].px) continue;
			lv_image_cache_drop(d);
			free(v->fade[k].px);
			v->fade[k].px = NULL;
			continue;
		}
		uint16_t *px = (uint16_t *)v->fade[k].px;
		uint8_t *a = v->fade[k].px + n * 2;
		for (int32_t y = 0; y < h; y++) {
			int32_t t = (k ? y + 1 : h - y) * 256 / h; /* 256 at the edge */
			t = t * t * (768 - 2 * t) >> 16;           /* eased at both ends */
			memset(a + (size_t)y * (size_t)w, t > 255 ? 255 : t, (size_t)w);
			for (int32_t x = 0; x < w; x++) px[y * w + x] = behind(x, y0 + y);
		}
		*d = (lv_image_dsc_t){.header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565A8,
			.w = (uint32_t)w, .h = (uint32_t)h, .stride = (uint32_t)w * 2}, .data_size = (uint32_t)n * 3, .data = v->fade[k].px};
		lv_image_cache_drop(d); /* the pixels changed under the same source */
		lv_image_set_src(img, d);
		lv_obj_remove_flag(img, LV_OBJ_FLAG_HIDDEN);
		lv_obj_invalidate(img);
	}
}
