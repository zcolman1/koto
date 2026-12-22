#include "src/ui/vlist.h"

#include <stdio.h>
#include <stdlib.h>

#include "lvgl_private.h" /* lv_hit_test_info_t, for the bar's column's hit test */
#include "src/ui/azstrip.h"
#include "src/ui/fastscroll.h"
#include "src/ui/fmt.h"
#include "src/ui/fsmath.h"
#include "src/ui/nowplaying.h"
#include "src/ui/recapview.h"
#include "src/ui/style.h"
#include "src/ui/vwindow.h"

#define UNBOUND ((size_t)-1)
#define MAX_LIVE 64 /* the screens and the sheet pages make 33 at the start, the recap's See all one more */
#define FS_MIN_THUMB 48
#define FS_BUBBLE_CAP 48

struct vlist {
	lv_obj_t *scroller, *spacer, *header;
	lv_obj_t **rows; /* slot i % pool */
	size_t *bound; /* index each slot shows, or UNBOUND */
	size_t pool, n;
	int32_t row_h, header_h, view_h, right_inset, bottom_pad;
	int32_t bottom_extra; /* bottom_pad is this past VLIST_BOTTOM_PAD ... */
	bool bottom_own;      /* ... unless the page set it (vlist_set_bottom_pad) */
	vshorts_t shorts;     /* the shorter rows now; delta stays once set (vlist_set_short_h), at most shorts_max of them */
	size_t shorts_max;
	lv_obj_t *(*make_row)(void *ud, lv_obj_t *parent);
	void (*bind_row)(void *ud, lv_obj_t *row, size_t index);
	void *ud;
	/* The fast-scroll bar (vlist_set_fastscroll), made the first time it shows. */
	fastscroll_t *fs;
	void (*fs_label)(void *ud, size_t index, char *buf, size_t cap);
	void *fs_ud;
	int32_t fs_y; /* the finger's y in the track, when fs_pending; applied as the next frame begins */
	fs_thumb_t fs_thumb; /* as last set */
	bool fs_on; /* vlist_set_fastscroll was called */
	bool fs_disallowed; /* vlist_set_fastscroll_allowed(false): the page's A-Z strip shows */
	bool fs_overlay, fs_autohide; /* as the page asked (vlist_set_fastscroll_overlay); fs_ovl/fs_auto add the pref */
	bool fs_clear; /* vlist_set_fastscroll_clear: the bar leaves the rows' handles their touches */
	bool fs_long; /* the rows' hysteresis (fs_shown), whatever else holds the bar back */
	bool fs_visible; /* the bar is shown (for an autohiding overlay: may show) */
	bool fs_pending;
	bool fs_applied; /* this press has moved the list, to fs_applied_y */
	int32_t fs_applied_y;
	bool fs_down; /* a press is on: the fields below hold its start */
	bool fs_grab; /* it began on the thumb: the list moves with the finger from fs_scroll0, no jump */
	int32_t fs_y0, fs_scroll0;
	bool fs_to_bottom; /* vlist_set_fastscroll_to_bottom */
	lv_obj_t *fs_over; /* vlist_set_fastscroll_over: only compared, never read */
	bool hidden; /* vlist_set_hidden */
	bool rebind_pending; /* deferred vlist_rebind_all while hidden: flushed before next draw/show */
	bool fs_widget_on; /* as last given to fastscroll_set_shown */
	char fs_bubble[FS_BUBBLE_CAP]; /* its text as last set; "" while hidden */
};

/* The live lists, for vlist_rebind_all; a freed slot is NULL. */
static vlist_t *live[MAX_LIVE];
static size_t rebind_pending_n;

static void clear_rebind_pending(vlist_t *v) {
	if (v->rebind_pending) {
		v->rebind_pending = false;
		if (rebind_pending_n > 0) rebind_pending_n--;
	}
}

static void live_add(vlist_t *v) {
	for (size_t i = 0; i < MAX_LIVE; i++) {
		if (!live[i]) {
			live[i] = v;
			return;
		}
	}
	static bool logged;
	if (!logged) fprintf(stderr, "vlist: more than %d lists, vlist_rebind_all misses the rest\n", MAX_LIVE);
	logged = true;
}

static void live_remove(vlist_t *v) {
	clear_rebind_pending(v);
	for (size_t i = 0; i < MAX_LIVE; i++)
		if (live[i] == v) live[i] = NULL;
}

/* The scroller went with its parent without a vlist_destroy: the list leaves the registry so
 * vlist_rebind_all never touches its rows. The caller's vlist_destroy still frees the struct. */
static void on_scroller_delete(lv_event_t *e) {
	vlist_t *v = lv_event_get_user_data(e);
	live_remove(v);
	v->scroller = NULL;
	v->fs_pending = false;
}

/* Row i's y in the scroller; for i the count, where the rows end. */
static int64_t row_y(const vlist_t *v, size_t i) {
	return v->header_h + vshorts_y(&v->shorts, v->row_h, i);
}

static int32_t content_h(const vlist_t *v) {
	int64_t h = row_y(v, v->n) + v->bottom_pad;
	return h > INT32_MAX ? INT32_MAX : (int32_t)h;
}

/* The view's height now, for the bar: the parent can change size after create (Search's keyboard). */
static int32_t fs_view_h(const vlist_t *v) {
	int32_t h = lv_obj_get_height(v->scroller);
	return h > 0 ? h : v->view_h;
}

static void fs_update_thumb(vlist_t *v) {
	if (!v->fs || !v->fs_visible || !v->scroller) return;
	v->fs_thumb = fs_thumb(fs_view_h(v), content_h(v), lv_obj_get_scroll_y(v->scroller), fastscroll_track_h(v->fs), FS_MIN_THUMB);
	fastscroll_set_thumb(v->fs, v->fs_thumb.y, v->fs_thumb.len);
}

static void fs_set_bubble(vlist_t *v, const char *text) {
	snprintf(v->fs_bubble, sizeof v->fs_bubble, "%s", text ? text : "");
	if (v->fs) fastscroll_set_bubble(v->fs, text);
}

/* The press is over or dropped: nothing more to apply, the bubble goes. */
static void fs_cancel(vlist_t *v) {
	v->fs_pending = false;
	v->fs_applied = false;
	v->fs_down = false;
	fs_set_bubble(v, NULL);
}

size_t vlist_index_of(lv_obj_t *row) {
	return (size_t)(uintptr_t)lv_obj_get_user_data(row);
}

/* Binds the window's rows; unless force, only the slots whose index changed. */
static void refresh(vlist_t *v, bool force) {
	if (v->rebind_pending) {
		force = true;
		clear_rebind_pending(v);
	}
	int32_t scroll_y = lv_obj_get_scroll_y(v->scroller);
	/* With short rows the window starts at the row in view, as if each above it were row_h tall. */
	if (v->shorts.n) scroll_y = v->header_h + (int32_t)vshorts_row(&v->shorts, v->row_h, scroll_y - v->header_h) * v->row_h;
	vwindow_t w = vwindow_of(scroll_y, v->view_h, v->header_h, v->row_h, v->n, v->pool);
	for (size_t s = 0; s < v->pool; s++) {
		/* the row now in slot s is index first + ((s - first) mod pool) */
		size_t i = w.first + (s + v->pool - w.first % v->pool) % v->pool;
		lv_obj_t *row = v->rows[s];
		if (i >= w.first + w.count) {
			if (v->bound[s] != UNBOUND) {
				lv_obj_add_flag(row, LV_OBJ_FLAG_HIDDEN);
				v->bound[s] = UNBOUND;
			}
			continue;
		}
		if (v->bound[s] == i && !force)
			continue;
		if (v->bound[s] == UNBOUND)
			lv_obj_remove_flag(row, LV_OBJ_FLAG_HIDDEN);
		lv_obj_set_y(row, (int32_t)row_y(v, i));
		if (v->shorts_max) {
			int32_t h = v->row_h - (vshorts_has(&v->shorts, i) ? v->shorts.delta : 0);
			if (lv_obj_get_style_height(row, 0) != h) lv_obj_set_height(row, h);
		}
		lv_obj_set_user_data(row, (void *)(uintptr_t)i);
		v->bound[s] = i;
		v->bind_row(v->ud, row, i);
	}
}

/* An overlay when the page asks (the covers) or the pref is Fading; a Fading list's overlay always fades. */
static bool fs_ovl(const vlist_t *v) {
	return v->fs_overlay || fastscroll_mode() == FASTSCROLL_FADING;
}

static bool fs_auto(const vlist_t *v) {
	return v->fs_overlay ? v->fs_autohide : true;
}

static fastscroll_look_t fs_look(const vlist_t *v) {
	if (v->fs_overlay) return FASTSCROLL_LOOK_PILL; /* the covers' */
	return fastscroll_mode() == FASTSCROLL_FADING ? FASTSCROLL_LOOK_THIN : FASTSCROLL_LOOK_RAIL;
}

static void fs_style(vlist_t *v) {
	if (!v->fs) return;
	fastscroll_set_overlay(v->fs, fs_ovl(v), v->fs_overlay, fs_auto(v));
	fastscroll_set_look(v->fs, fs_look(v));
}

static void on_scroll(lv_event_t *e) {
	vlist_t *v = lv_event_get_user_data(e);
	refresh(v, false);
	if (!v->fs_visible) return;
	fs_update_thumb(v);
	if (fs_ovl(v)) fastscroll_reveal(v->fs);
}

/* The parent changed size (Search's keyboard came up or went): the bar's column is placed for it again, and the
 * thumb follows the view's new height (its column's own size change places it). */
static void on_scroller_size(lv_event_t *e) {
	vlist_t *v = lv_event_get_user_data(e);
	if (v->fs && v->fs_widget_on) fastscroll_layout(v->fs, v->fs_to_bottom);
	fs_update_thumb(v);
}

static void fs_on_refr_start(lv_event_t *e);

static void add_row(vlist_t *v, size_t s) {
	lv_obj_t *row = v->make_row(v->ud, v->scroller);
	lv_obj_set_pos(row, 0, 0);
	lv_obj_set_size(row, lv_pct(100), v->row_h);
	lv_obj_add_flag(row, LV_OBJ_FLAG_HIDDEN);
	v->rows[s] = row;
	v->bound[s] = UNBOUND;
}

vlist_t *vlist_create(lv_obj_t *parent, int32_t row_h, int32_t header_h, lv_obj_t *(*make_row)(void *ud, lv_obj_t *parent),
		void (*bind_row)(void *ud, lv_obj_t *row, size_t index), void *ud) {
	vlist_t *v = calloc(1, sizeof *v);
	if (!v)
		return NULL;
	v->row_h = row_h;
	v->header_h = header_h;
	v->bottom_pad = VLIST_BOTTOM_PAD;
	v->make_row = make_row;
	v->bind_row = bind_row;
	v->ud = ud;

	lv_obj_update_layout(parent);
	v->view_h = lv_obj_get_height(parent);
	v->pool = (size_t)((v->view_h + row_h - 1) / row_h) + 2;
	v->rows = calloc(v->pool, sizeof *v->rows);
	v->bound = malloc(v->pool * sizeof *v->bound);
	if (!v->rows || !v->bound) {
		free(v->rows);
		free(v->bound);
		free(v);
		return NULL;
	}

	/* A plain container: nothing to paint, as the page under it has the background. */
	v->scroller = lv_obj_create(parent);
	lv_obj_remove_style_all(v->scroller);
	lv_obj_set_size(v->scroller, lv_pct(100), lv_pct(100));
	lv_obj_add_flag(v->scroller, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_scroll_dir(v->scroller, LV_DIR_VER);
	lv_obj_set_scrollbar_mode(v->scroller, LV_SCROLLBAR_MODE_OFF);

	/* The rows are absolute and only a pool of them, so this gives the scroll
	 * container its full content height, the bottom pad included. */
	v->spacer = lv_obj_create(v->scroller);
	lv_obj_remove_style_all(v->spacer);
	lv_obj_remove_flag(v->spacer, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_pos(v->spacer, 0, 0);
	lv_obj_set_size(v->spacer, 1, header_h + v->bottom_pad);

	if (header_h > 0) {
		v->header = lv_obj_create(v->scroller);
		lv_obj_remove_style_all(v->header);
		lv_obj_remove_flag(v->header, LV_OBJ_FLAG_SCROLLABLE);
		lv_obj_set_pos(v->header, 0, 0);
		lv_obj_set_size(v->header, lv_pct(100), header_h);
	}

	for (size_t s = 0; s < v->pool; s++) add_row(v, s);
	lv_obj_add_event_cb(v->scroller, on_scroll, LV_EVENT_SCROLL, v);
	lv_obj_add_event_cb(v->scroller, on_scroller_size, LV_EVENT_SIZE_CHANGED, v);
	lv_obj_add_event_cb(v->scroller, on_scroller_delete, LV_EVENT_DELETE, v);
	live_add(v);
	/* Hook once per display so deferred rebinds and fast-scroll drags apply before layout and draw. */
	static lv_display_t *refr_hooked;
	lv_display_t *disp = lv_obj_get_display(v->scroller);
	if (disp && disp != refr_hooked) {
		lv_display_add_event_cb(disp, fs_on_refr_start, LV_EVENT_REFR_START, NULL);
		refr_hooked = disp;
	}
	return v;
}

lv_obj_t *vlist_scroller(vlist_t *v) {
	return v->scroller;
}

lv_obj_t *vlist_header(vlist_t *v) {
	return v->header;
}

static void resize_spacer(vlist_t *v) {
	lv_obj_set_height(v->spacer, (int32_t)row_y(v, v->n) + v->bottom_pad);
	lv_obj_update_layout(v->scroller);
}

void vlist_set_header_h(vlist_t *v, int32_t header_h) {
	if (!v->header || v->header_h == header_h) return;
	v->header_h = header_h;
	lv_obj_set_height(v->header, header_h);
	resize_spacer(v);
	for (size_t i = 0; i < v->pool; i++)
		if (v->bound[i] != UNBOUND) lv_obj_set_y(v->rows[i], (int32_t)row_y(v, v->bound[i]));
	refresh(v, false);
	fs_update_thumb(v);
}

/* The rows' width: the scroller's less the page's inset or the bar's column, whichever is wider (an overlay
 * takes none, but for rows with controls at their right edge). True when it changed. */
static bool apply_width(vlist_t *v) {
	int32_t col = !v->fs_visible || (fs_ovl(v) && !v->fs_clear) ? 0 : AZSTRIP_ROWS_W;
	int32_t inset = v->right_inset > col ? v->right_inset : col;
	lv_obj_update_layout(v->scroller);
	int32_t w = lv_obj_get_width(v->scroller) - inset;
	bool changed = lv_obj_get_width(v->rows[0]) != w;
	for (size_t i = 0; i < v->pool; i++)
		lv_obj_set_width(v->rows[i], w);
	lv_obj_update_layout(v->scroller);
	return changed;
}

static void fs_drag(void *ud, int32_t y, fastscroll_phase_t phase);

/* The bar's column went (with the parent, or in vlist_destroy): vlist forgets it and its drag. */
static void on_fs_delete(lv_event_t *e) {
	vlist_t *v = lv_event_get_user_data(e);
	v->fs = NULL;
	v->fs_visible = false;
	v->fs_widget_on = false;
	v->fs_pending = false;
	v->fs_down = false;
	v->fs_bubble[0] = 0;
}

/* A press on a header's button (Shuffle, the heart, Continue) is the button's, though the column reaches over
 * it: the header scrolls with the rows, its buttons can lie under the column's top. The rest of the column, the
 * header's plain parts included, stays the bar's. */
static bool fs_on_header_button(const vlist_t *v, int32_t x, int32_t y) {
	if (!v->header || !v->scroller) return false;
	lv_point_t p = {x, y};
	lv_obj_t *hit = lv_indev_search_obj(v->header, &p);
	for (lv_obj_t *o = hit; o && o != v->header; o = lv_obj_get_parent(o))
		if (o == v->fs_over) return false;
	return hit && hit != v->header;
}

void vlist_set_fastscroll_over(vlist_t *v, lv_obj_t *part) {
	if (v) v->fs_over = part;
}

/* Left of the part of the column that is the bar's beside rows with handles (vlist_set_fastscroll_clear). */
static bool fs_on_handle(const vlist_t *v, int32_t x) {
	if (!v->fs_clear) return false;
	lv_area_t a;
	lv_obj_get_coords(fastscroll_obj(v->fs), &a);
	return x <= a.x2 - FS_CLEAR_W;
}

static void on_fs_hit_test(lv_event_t *e) {
	vlist_t *v = lv_event_get_user_data(e);
	lv_hit_test_info_t *info = lv_event_get_param(e);
	if (info->res && (fs_on_handle(v, info->point->x) || fs_on_header_button(v, info->point->x, info->point->y))) info->res = false;
}

/* The column changed size (placed again for its parent's): the thumb's track with it. */
static void on_fs_size(lv_event_t *e) {
	fs_update_thumb(lv_event_get_user_data(e));
}

static bool fs_make(vlist_t *v) {
	v->fs = fastscroll_create(lv_obj_get_parent(v->scroller), fs_drag, v);
	if (!v->fs) return false;
	lv_obj_t *col = fastscroll_obj(v->fs);
	lv_obj_add_event_cb(col, on_fs_delete, LV_EVENT_DELETE, v);
	lv_obj_add_flag(col, LV_OBJ_FLAG_ADV_HITTEST);
	lv_obj_add_event_cb(col, on_fs_hit_test, LV_EVENT_HIT_TEST, v);
	lv_obj_add_event_cb(col, on_fs_size, LV_EVENT_SIZE_CHANGED, v);
	fs_style(v);
	return true;
}

/* The widget shows the bar while vlist does and the list is not hidden; placed again each time it appears. */
static void fs_show_widget(vlist_t *v) {
	if (!v->fs) return;
	bool on = v->fs_visible && !v->hidden;
	if (on == v->fs_widget_on) return;
	v->fs_widget_on = on;
	if (on) fastscroll_layout(v->fs, v->fs_to_bottom);
	fastscroll_set_shown(v->fs, on);
}

/* Shows or hides the bar for the count and the page's say; true when the rows' width changed (the
 * caller rebinds them). */
static bool fs_update(vlist_t *v) {
	if (!v->fs_on || !v->scroller) return false;
	v->fs_long = fs_shown(v->fs_long, v->view_h, row_y(v, v->n) - v->header_h);
	bool shown = v->fs_long && !v->fs_disallowed;
	if (shown && !v->fs && !fs_make(v)) shown = false;
	if (shown == v->fs_visible) {
		fs_update_thumb(v);
		return false;
	}
	v->fs_visible = shown;
	if (!shown) fs_cancel(v); /* hidden while pressed: the press is dropped */
	fs_show_widget(v);
	fs_update_thumb(v);
	return apply_width(v);
}

void vlist_set_count_short(vlist_t *v, size_t n, const size_t *at, size_t k) {
	v->n = n;
	v->shorts.n = k < v->shorts_max ? k : v->shorts_max;
	for (size_t i = 0; i < v->shorts.n; i++) v->shorts.at[i] = at[i];
	resize_spacer(v);
	fs_update(v);
	refresh(v, true);
}

void vlist_set_count(vlist_t *v, size_t n) {
	vlist_set_count_short(v, n, NULL, 0);
}

bool vlist_set_short_h(vlist_t *v, int32_t short_h, size_t max) {
	if (max > VSHORTS_MAX) max = VSHORTS_MAX;
	int32_t delta = v->row_h - short_h;
	size_t pool = v->pool + ((size_t)delta * max + (size_t)v->row_h - 1) / (size_t)v->row_h; /* all of them in view */
	lv_obj_t **rows = realloc(v->rows, pool * sizeof *rows);
	if (rows) v->rows = rows;
	size_t *bound = realloc(v->bound, pool * sizeof *bound);
	if (bound) v->bound = bound;
	if (!rows || !bound) return false;
	while (v->pool < pool) add_row(v, v->pool++);
	v->shorts.delta = delta;
	v->shorts_max = max;
	return true;
}

static void set_bottom(vlist_t *v, int32_t pad) {
	v->bottom_pad = pad;
	resize_spacer(v);
	fs_update_thumb(v);
}

void vlist_set_bottom_pad(vlist_t *v, int32_t pad) {
	v->bottom_own = true;
	set_bottom(v, pad);
}

void vlist_set_bottom_extra(vlist_t *v, int32_t extra) {
	v->bottom_own = false;
	v->bottom_extra = extra;
	set_bottom(v, VLIST_BOTTOM_PAD + extra);
}

void vlist_bottom_changed(void) {
	for (size_t i = 0; i < MAX_LIVE; i++) {
		vlist_t *v = live[i];
		if (!v || !v->scroller || v->bottom_own) continue;
		if (v->fs && v->fs_widget_on) fastscroll_layout(v->fs, v->fs_to_bottom);
		set_bottom(v, VLIST_BOTTOM_PAD + v->bottom_extra);
	}
}

void vlist_rebind(vlist_t *v) {
	refresh(v, true);
}

void vlist_rebind_if(vlist_t *v, bool (*match)(void *ud, size_t index)) {
	for (size_t s = 0; s < v->pool; s++)
		if (v->bound[s] != UNBOUND && match(v->ud, v->bound[s])) v->bind_row(v->ud, v->rows[s], v->bound[s]);
}

void vlist_rebind_all(void) {
	for (size_t i = 0; i < MAX_LIVE; i++) {
		vlist_t *v = live[i];
		if (!v || !v->scroller) continue;
		if (lv_obj_is_visible(v->scroller)) {
			refresh(v, true);
		} else if (!v->rebind_pending) {
			v->rebind_pending = true;
			rebind_pending_n++;
		}
	}
}

void vlist_set_right_inset(vlist_t *v, int32_t inset) {
	if (v->right_inset == inset) return;
	v->right_inset = inset;
	apply_width(v);
}

int32_t vlist_scroll_y(vlist_t *v) {
	return lv_obj_get_scroll_y(v->scroller);
}

void vlist_scroll_to(vlist_t *v, int32_t y) {
	/* Layout only when the scroller, its spacer or its parent is dirty: during fast-scroll or
	 * autoscroll only a sibling (the bubble) or a row moved, and a full layer_top layout walk
	 * would run twice in the same frame. */
	lv_obj_t *p = lv_obj_get_parent(v->scroller);
	if (v->scroller->layout_inv || v->spacer->layout_inv || (p && p->layout_inv) || lv_obj_get_height(v->scroller) == 0)
		lv_obj_update_layout(v->scroller);
	int32_t before = lv_obj_get_scroll_y(v->scroller);
	lv_obj_scroll_to_y(v->scroller, y, LV_ANIM_OFF);
	if (lv_obj_get_scroll_y(v->scroller) == before) refresh(v, false); /* a move already ran on_scroll -> refresh */
}

void vlist_scroll_to_index(vlist_t *v, size_t index) {
	int64_t max = row_y(v, v->n) + v->bottom_pad - v->view_h;
	int64_t y = index == 0 ? 0 : row_y(v, index);
	if (max < 0) max = 0;
	vlist_scroll_to(v, (int32_t)(y > max ? max : y));
}

void vlist_scroll_to_item(vlist_t *v, size_t item, size_t columns) {
	vlist_scroll_to_index(v, item / (columns ? columns : 1));
}

void vlist_destroy(vlist_t *v) {
	if (!v)
		return;
	live_remove(v);
	if (v->fs) lv_obj_delete(fastscroll_obj(v->fs)); /* a sibling of the scroller */
	if (v->scroller) lv_obj_delete(v->scroller);
	free(v->rows);
	free(v->bound);
	free(v);
}

/* The row at the top of the view. */
static size_t top_index(const vlist_t *v) {
	size_t i = vshorts_row(&v->shorts, v->row_h, lv_obj_get_scroll_y(v->scroller) - v->header_h);
	return i < v->n ? i : v->n - 1;
}

/* Scrolls to the pending finger y (from the press's start for a grabbed thumb, else the thumb centred under the
 * finger); with bubble, the bubble then names the row at the top. */
static void fs_apply(vlist_t *v, bool bubble) {
	v->fs_pending = false;
	int32_t view = fs_view_h(v), content = content_h(v), track = fastscroll_track_h(v->fs);
	int32_t len = fs_thumb(view, content, 0, track, FS_MIN_THUMB).len;
	vlist_scroll_to(v, v->fs_grab ? fs_scroll_moved(v->fs_scroll0, v->fs_y - v->fs_y0, track, len, view, content)
	                              : fs_scroll_for(v->fs_y, track, len, view, content));
	v->fs_applied = true;
	v->fs_applied_y = v->fs_y;
	if (!bubble || v->n == 0) return;
	char text[FS_BUBBLE_CAP];
	size_t top = top_index(v);
	if (v->fs_label) {
		text[0] = 0;
		v->fs_label(v->fs_ud, top, text, sizeof text);
	} else {
		fmt_place(text, sizeof text, top + 1, v->n);
	}
	fs_set_bubble(v, text[0] ? text : NULL); /* a label with nothing to say: no empty pill */
}

static bool inside(lv_obj_t *obj, const lv_obj_t *root) {
	for (; obj; obj = lv_obj_get_parent(obj))
		if (obj == root) return true;
	return false;
}

/* Under the recap, or under Now Playing (opened by a key mid-drag), a list stays visible to LVGL, sliding out of
 * sight: covered. The lists of the layer on top (the Queue, Chapters; the recap's See all) are not. */
static bool fs_covered(const vlist_t *v) {
	if (recapview_is_open()) return !inside(v->scroller, recapview_root());
	return nowplaying_is_open() && !inside(v->scroller, nowplaying_layer());
}

/* The bar can move this list now: it shows, and so does the list (a page hidden under a press is not). */
static bool fs_live(vlist_t *v) {
	return v->fs && v->fs_visible && v->scroller && lv_obj_is_visible(v->scroller) && !fs_covered(v);
}

static void fs_drag(void *ud, int32_t y, fastscroll_phase_t phase) {
	vlist_t *v = ud;
	if (phase == FASTSCROLL_CANCEL || !fs_live(v)) {
		fs_cancel(v);
		return;
	}
	if (phase == FASTSCROLL_PRESS) fs_cancel(v); /* a new press: nothing of an old one carries over */
	bool pressed = phase != FASTSCROLL_RELEASE;
	if (!v->fs_down) { /* the press's first reading: on the thumb, the thumb is held where the finger took it */
		v->fs_down = true;
		v->fs_grab = y >= v->fs_thumb.y && y < v->fs_thumb.y + v->fs_thumb.len;
		v->fs_y0 = y;
		v->fs_scroll0 = lv_obj_get_scroll_y(v->scroller);
	}
	/* A finger held still: nothing new. */
	if (pressed && (v->fs_pending ? y == v->fs_y : v->fs_applied && y == v->fs_applied_y)) return;
	v->fs_y = y;
	if (pressed) {
		/* Applied as the next frame begins (fs_on_refr_start), the latest y only: one list move a frame. */
		v->fs_pending = true;
		fastscroll_request_frame(v->fs);
		return;
	}
	/* Released: where the finger left it (a last move may come with the release itself), then rest (no fling). */
	if (v->fs_pending || !v->fs_applied || y != v->fs_applied_y) fs_apply(v, false);
	fs_cancel(v);
}

/* A frame begins: flush any deferred rebind for newly visible lists, and apply a fast-scroll drag's latest finger y
 * before layout so this frame draws the list and the bubble where the finger is. */
static void fs_on_refr_start(lv_event_t *e) {
	(void)e;
	for (size_t i = 0; i < MAX_LIVE; i++) {
		vlist_t *v = live[i];
		if (!v) continue;
		if (v->rebind_pending && v->scroller && lv_obj_is_visible(v->scroller))
			refresh(v, true);
		if (!v->fs_pending) continue;
		if (fs_live(v)) fs_apply(v, true);
		else fs_cancel(v);
	}
}

void vlist_set_fastscroll(vlist_t *v, void (*label)(void *ud, size_t index, char *buf, size_t cap), void *ud) {
	if (!v) return;
	v->fs_on = true;
	v->fs_label = label;
	v->fs_ud = ud;
	if (fs_update(v)) refresh(v, true);
}

void vlist_set_fastscroll_clear(vlist_t *v, bool clear) {
	if (!v || v->fs_clear == clear) return;
	v->fs_clear = clear;
	if (v->scroller && apply_width(v)) refresh(v, true);
}

void vlist_set_fastscroll_to_bottom(vlist_t *v, bool to_bottom) {
	if (!v || v->fs_to_bottom == to_bottom) return;
	v->fs_to_bottom = to_bottom;
	if (v->fs && v->fs_widget_on) fastscroll_layout(v->fs, to_bottom);
}

void vlist_set_fastscroll_allowed(vlist_t *v, bool allowed) {
	if (!v || v->fs_disallowed == !allowed) return;
	v->fs_disallowed = !allowed;
	if (fs_update(v)) refresh(v, true);
}

void vlist_set_fastscroll_overlay(vlist_t *v, bool overlay, bool autohide) {
	if (!v) return;
	bool was = fs_ovl(v);
	v->fs_overlay = overlay;
	v->fs_autohide = autohide;
	fs_style(v);
	if (was != fs_ovl(v) && v->scroller && apply_width(v)) refresh(v, true);
}

void vlist_fastscroll_refresh_all(void) {
	for (size_t i = 0; i < MAX_LIVE; i++) {
		vlist_t *v = live[i];
		if (!v) continue;
		fs_style(v); /* Fading <-> Column */
		bool changed = fs_update(v);
		if (v->scroller && apply_width(v)) changed = true;
		if (changed) refresh(v, true);
	}
}

void vlist_fastscroll_hide_now_all(void) {
	for (size_t i = 0; i < MAX_LIVE; i++)
		if (live[i] && live[i]->fs) fastscroll_hide_now(live[i]->fs);
}

bool vlist_fastscroll_hit(vlist_t *v, int32_t x, int32_t y) {
	if (!v || !v->fs || !v->fs_visible || !v->scroller) return false;
	lv_obj_t *col = fastscroll_obj(v->fs);
	lv_area_t a;
	lv_obj_get_coords(col, &a);
	if (x < a.x1 || x > a.x2 || y < a.y1 || y > a.y2) return false;
	return !lv_obj_has_flag(col, LV_OBJ_FLAG_HIDDEN) && lv_obj_is_visible(v->scroller) && lv_obj_is_visible(col) &&
	       !fs_on_handle(v, x) && !fs_on_header_button(v, x, y);
}

bool vlist_fastscroll_at(int32_t x, int32_t y) {
	for (size_t i = 0; i < MAX_LIVE; i++)
		if (vlist_fastscroll_hit(live[i], x, y)) return true;
	return false;
}

void vlist_fastscroll_dump(void) {
	for (size_t i = 0; i < MAX_LIVE; i++) {
		vlist_t *v = live[i];
		if (!v || !v->scroller || !lv_obj_is_visible(v->scroller)) continue;
		lv_area_t a = {0, 0, -1, -1};
		int shown = 0, thumb_y = 0;
		if (v->fs) {
			lv_obj_t *col = fastscroll_obj(v->fs);
			lv_obj_get_coords(col, &a);
			shown = !lv_obj_has_flag(col, LV_OBJ_FLAG_HIDDEN);
			thumb_y = a.y1 + (lv_area_get_height(&a) - fastscroll_track_h(v->fs)) / 2 + v->fs_thumb.y;
		}
		int32_t max = content_h(v) - v->view_h;
		printf("fsbar: shown %d overlay %d x %d y %d w %d h %d thumb %d %d scroll %d max %d rows_w %d bubble \"%s\"\n",
		       shown, fs_ovl(v) ? 1 : 0, (int)a.x1, (int)a.y1, (int)lv_area_get_width(&a), (int)lv_area_get_height(&a),
		       thumb_y, v->fs ? (int)v->fs_thumb.len : 0, (int)lv_obj_get_scroll_y(v->scroller), (int)(max > 0 ? max : 0),
		       (int)lv_obj_get_width(v->rows[0]), v->fs_bubble);
	}
}

void vlist_set_hidden(vlist_t *v, bool hidden) {
	if (!v || !v->scroller) return;
	v->hidden = hidden;
	lv_obj_set_flag(v->scroller, LV_OBJ_FLAG_HIDDEN, hidden);
	if (hidden) fs_cancel(v); /* hidden while pressed: the press is dropped */
	else if (v->rebind_pending) refresh(v, true);
	fs_show_widget(v);
	fs_update_thumb(v);
}
