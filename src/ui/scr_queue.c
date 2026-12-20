#include "src/ui/fmt.h"
#include "src/ui/scr_queue.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "src/core/lang.h"
#include "src/ui/bmlist.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/gesture.h"
#include "src/ui/kit.h"
#include "src/ui/nowplaying.h"
#include "src/ui/nplogic.h"
#include "src/ui/overscroll.h"
#include "src/ui/sheet.h"
#include "src/ui/sheetpage.h"
#include "src/ui/style.h"
#include "src/ui/swipe.h"
#include "src/ui/theme.h"
#include "src/ui/touch.h"
#include "src/ui/trackmeta.h"
#include "src/ui/ui.h"
#include "src/ui/vlist.h"

#define W 480
#define H 800
#define STRIP_H SHEETPAGE_STRIP_H
#define LIST_TOP SHEETPAGE_LIST_TOP /* the list fills the sheet under "Up next" (the layer covers the mini player) */
#define HANDLE_W KIT_TOUCH_MIN
#define REMOVE_W 120
#define ROW_SETTLE_MS 150 /* a row sliding open or shut, for the whole Remove width */
#define SUM_PER_TICK 64   /* batched in one read transaction when idle: ~1-2 ms on the R1 */
#define SUM_MS 16
#define AUTOSCROLL_MS 16
#define ROWS_MAX 16 /* the vlist's pool: ceil(632 / 80) + 2 = 10 */
#define NONE ((size_t)-1)
#define PATH_CAP 1024 /* a remembered path; a longer one never compares equal (the row closes) */
#define META_CAP 256  /* power-of-two direct-mapped path cache (~180 KB, allocated on first open) */
#define META_MASK (META_CAP - 1)
#define META_BATCH 16 /* paths fetched together in one read transaction on a sequential miss */
#define META_PATH_MAX 384
#define META_TITLE_MAX 192
#define META_ARTIST_MAX 128

typedef struct {
	uint32_t hash;
	bool valid;
	char path[META_PATH_MAX];
	char title[META_TITLE_MAX];
	char artist[META_ARTIST_MAX];
	uint64_t duration_ms;
} q_meta_t;

typedef struct {
	lv_obj_t *row, *content, *remove, *title, *artist, *handle;
	int32_t content_x;
	bool handle_shown, remove_shown;
	role_t ink; /* the title's */
} q_row_t;

/* What the current touch is. */
enum {
	M_NONE,    /* no touch */
	M_IGNORE,  /* LVGL's alone (a press while the page slides, or on an open row's Remove) */
	M_PENDING, /* fed to the close swipe (from the strip or header), the right swipe and the row swipe */
	M_CLOSE,   /* the close swipe owns it: the sheet follows the finger down */
	M_ROW,     /* the row swipe owns it */
	M_LIFT,    /* a row lifted by its handle */
	M_BACK,    /* a swipe right, Now Playing a swipe away: the layer goes out with the sheet on it */
	M_SWALLOW, /* nobody's until it is released */
};

static struct {
	sheetpage_t pg; /* the page, its strip, its slide and its swipe down (from the strip or the header) */
	lv_obj_t *title, *line, *flt, *flt_title, *flt_artist;
	vlist_t *list;

	/* An episode queue: Queue | Bookmarks tabs in place of "Up next", the playing episode's bookmarks
	 * under the second, and that episode's key (its bookmarks change with it). */
	bool ep;
	bmtabs_t tabs;
	bmlist_t *bm;
	char ep_key[64];
	q_row_t rows[ROWS_MAX];
	size_t nrows;
	q_meta_t *meta; /* path-keyed track title/artist/duration cache */
	size_t last_bind_pos;

	/* The touch. */
	bool down;
	int mode;
	swipe_t side;     /* a right swipe: it does nothing on the sheet, and is no tap either */
	rowswipe_t rs;
	size_t press_pos; /* the row pressed, NONE off the rows */
	char press_path[PATH_CAP]; /* its track, so a swipe never opens beside another */
	bool row_ok;      /* that row may open (not playing) */
	int32_t last_y;

	/* The row open on its Remove (kept by queue position), and the row whose content is
	 * shifted (being swiped, settling, or the open one) with its x (-REMOVE_W..0). */
	size_t open_pos, shift_pos;
	int32_t shift_x;
	/* The open row's track and the count it opened in: a queue that changes under it closes it. */
	char open_path[PATH_CAP];
	size_t open_n;

	/* A drag: the lifted position, the drop slot it is over, the count it began with, where
	 * the finger holds the floating row, and the finger's y. */
	size_t from, slot, lift_n;
	char lift_path[PATH_CAP]; /* the lifted track: another at `from` puts it back, unmoved */
	int32_t grab, finger_y;
	lv_timer_t *scroll_timer;

	/* Up next duration covers [sum_first, sum_count), processed up to sum_next. */
	lv_timer_t *sum_timer;
	size_t sum_first, sum_next, sum_count;
	uint64_t total;
	bool sum_done, sum_stale;
	unsigned self_edits; /* removals/moves already applied to total, awaiting ui_queue_changed */
} q;

/* ---- the queue, through the actions ------------------------------------------ */

static size_t count(void) {
	const ui_actions_t *a = ui_actions();
	return a && a->queue_count ? a->queue_count() : 0;
}

static const char *path_at(size_t pos) {
	const ui_actions_t *a = ui_actions();
	return a && a->queue_path ? a->queue_path(pos) : NULL;
}

static size_t current(void) {
	const ui_actions_t *a = ui_actions();
	return a && a->queue_current ? a->queue_current() : NONE;
}

/* A title's colour at pos: the playing one accent, those before it dim (as the Chapters page's). Stations are a
 * list to choose from, none of them played through, so none is dim. */
static role_t title_role(size_t pos, size_t cur) {
	if (pos == cur) return ROLE_ACCENT;
	return cur < count() && pos < cur && !ui_is_station(path_at(cur)) ? ROLE_TEXT_DIM : ROLE_TEXT;
}

static void ink_row(q_row_t *qr, role_t r) {
	if (qr->ink == r) return;
	qr->ink = r;
	style_apply(qr->title, PROP_TEXT, r, 0);
}

/* Keeps the path at pos in dst ("" for none). */
static void remember(char *dst, size_t pos) {
	const char *p = path_at(pos);
	snprintf(dst, PATH_CAP, "%s", p ? p : "");
}

/* pos still holds the track remembered (an adoption can reorder or insert under it). */
static bool same_track(size_t pos, const char *saved) {
	const char *p = path_at(pos);
	return p && saved[0] && strcmp(p, saved) == 0;
}

static const char *base_name(const char *path) {
	const char *s = strrchr(path, '/');
	return s ? s + 1 : path;
}

static uint32_t path_hash(const char *s) {
	uint32_t h = 2166136261u;
	for (; *s; s++) h = (h ^ (unsigned char)*s) * 16777619u;
	return h;
}

static void meta_clear(void) {
	if (q.meta) memset(q.meta, 0, META_CAP * sizeof *q.meta);
}

static const q_meta_t *meta_find(const char *path, uint32_t h) {
	if (!q.meta || !path) return NULL;
	const q_meta_t *e = &q.meta[h & META_MASK];
	return e->valid && e->hash == h && strcmp(e->path, path) == 0 ? e : NULL;
}

static void copy_str(char *dst, size_t cap, const char *src) {
	if (!cap) return;
	if (!src) {
		dst[0] = '\0';
		return;
	}
	size_t n = strlen(src);
	if (n >= cap) n = cap - 1;
	memcpy(dst, src, n);
	dst[n] = '\0';
}

static void meta_put(const char *path, uint32_t h, const char *title, const char *artist, uint64_t dur) {
	if (!q.meta) q.meta = calloc(META_CAP, sizeof *q.meta);
	if (!q.meta || !path) return;
	size_t plen = strlen(path);
	if (plen >= META_PATH_MAX) return;
	q_meta_t *e = &q.meta[h & META_MASK];
	e->hash = h;
	e->valid = true;
	memcpy(e->path, path, plen + 1);
	copy_str(e->title, sizeof e->title, title);
	copy_str(e->artist, sizeof e->artist, artist);
	e->duration_ms = dur;
}

/* Fetches uncached tracks around pos in one read transaction (no albums JOIN): on a fast-scroll
 * jump only the visible pool rows, on a sequential drag/flick up to META_BATCH ahead. */
static void meta_prefetch(size_t pos) {
	size_t n = count();
	if (pos >= n) return;
	const char *paths[META_BATCH];
	uint32_t hashes[META_BATCH];
	size_t batch = 0;

	bool rev = q.last_bind_pos != NONE && pos < q.last_bind_pos && q.last_bind_pos - pos <= 4;
	bool jump = q.last_bind_pos == NONE || (pos > q.last_bind_pos ? pos - q.last_bind_pos : q.last_bind_pos - pos) > 4;
	size_t want = jump && q.nrows > 0 && q.nrows < META_BATCH ? q.nrows : META_BATCH;
	size_t start = pos;
	if (jump && q.list) {
		int32_t sy = vlist_scroll_y(q.list);
		size_t first = sy > 0 ? (size_t)(sy / KIT_ROW_H) : 0;
		if (first < pos && pos - first < want) start = first;
	}

	for (size_t k = 0; k < want; k++) {
		size_t idx;
		if (rev) {
			if (k > start) break;
			idx = start - k;
		} else {
			idx = start + k;
			if (idx >= n) break;
		}
		const char *p = path_at(idx);
		if (!p) continue;
		uint32_t h = path_hash(p);
		if (meta_find(p, h)) continue;
		paths[batch] = p;
		hashes[batch] = h;
		batch++;
	}
	if (batch == 0) return;

	lib_track_brief_t briefs[META_BATCH];
	bool found[META_BATCH];
	library_tracks_brief(ui_library(), paths, batch, briefs, found);
	for (size_t k = 0; k < batch; k++) {
		const char *p = paths[k];
		char shown[128];
		if (found[k]) {
			const char *t = briefs[k].title[0] ? briefs[k].title : base_name(p);
			const char *a = fmt_shown_name(briefs[k].artist, shown, sizeof shown);
			meta_put(p, hashes[k], t, a, briefs[k].duration_ms);
		} else {
			lib_track_t tr;
			if (ui_track_meta(p, &tr)) {
				const char *t = tr.title[0] ? tr.title : base_name(p);
				const char *a = fmt_shown_name(tr.artist, shown, sizeof shown);
				meta_put(p, hashes[k], t, a, tr.duration_ms);
			} else {
				meta_put(p, hashes[k], base_name(p), "", 0);
			}
		}
	}
}

/* Resolves pos's title, artist and duration into a cached entry (or tmp when path is uncacheable). */
static const q_meta_t *describe_meta(size_t pos, q_meta_t *tmp) {
	const char *p = path_at(pos);
	if (!p) {
		tmp->title[0] = '\0';
		tmp->artist[0] = '\0';
		tmp->duration_ms = 0;
		return tmp;
	}
	uint32_t h = path_hash(p);
	const q_meta_t *e = meta_find(p, h);
	if (!e) {
		meta_prefetch(pos);
		e = meta_find(p, h);
	}
	if (e) return e;
	lib_track_t t;
	char shown[128];
	if (ui_track_meta(p, &t)) {
		copy_str(tmp->title, sizeof tmp->title, t.title[0] ? t.title : base_name(p));
		copy_str(tmp->artist, sizeof tmp->artist, fmt_shown_name(t.artist, shown, sizeof shown));
		tmp->duration_ms = t.duration_ms;
		return tmp;
	}
	copy_str(tmp->title, sizeof tmp->title, base_name(p));
	tmp->artist[0] = '\0';
	tmp->duration_ms = 0;
	return tmp;
}

static uint64_t describe(size_t pos, char *title, size_t tcap, char *artist, size_t acap) {
	q_meta_t tmp;
	const q_meta_t *m = describe_meta(pos, &tmp);
	copy_str(title, tcap, m->title);
	copy_str(artist, acap, m->artist);
	return m->duration_ms;
}

/* The Bookmarks tab is showing (an episode queue's). */
static bool on_bookmarks(void) {
	return q.ep && q.tabs.sel == BMTABS_BOOKMARKS;
}

/* The queue position under a screen y, NONE off the rows (and while the Bookmarks tab shows). */
static size_t pos_at(int32_t y) {
	if (y < LIST_TOP || on_bookmarks()) return NONE;
	size_t i = (size_t)((y - LIST_TOP + vlist_scroll_y(q.list)) / KIT_ROW_H);
	return i < count() ? i : NONE;
}

/* The row showing position pos now (not while a row is lifted), or NULL. */
static q_row_t *row_of(size_t pos) {
	for (size_t i = 0; i < q.nrows; i++)
		if (!lv_obj_has_flag(q.rows[i].row, LV_OBJ_FLAG_HIDDEN) && vlist_index_of(q.rows[i].row) == pos) return &q.rows[i];
	return NULL;
}

/* A row's children, in their fixed order: the Remove button, then the content (title,
 * artist, handle) that slides over it. */
#define ROW_REMOVE(r) lv_obj_get_child(r, 0)
#define ROW_CONTENT(r) lv_obj_get_child(r, 1)

/* The rows are see-through (the sheet's tint shows under them), so Remove slides in beside the
 * content rather than lying under it, at the row's right edge. */
static void place_row(q_row_t *qr, int32_t x) {
	bool show_rm = x < 0;
	if (qr->content_x != x) {
		qr->content_x = x;
		lv_obj_set_x(qr->content, x);
	}
	if (show_rm) lv_obj_set_x(qr->remove, W + x);
	if (qr->remove_shown != show_rm) {
		qr->remove_shown = show_rm;
		sheetpage_show(qr->remove, show_rm);
	}
}

/* ---- the count line and the total duration ----------------------------------------- */

static bool sum_matches(size_t n, size_t cur) {
	return !q.sum_stale && q.sum_count == n && q.sum_first == n - np_queue_remaining(cur, n);
}

static void update_line(void) {
	size_t n = count();
	char text[160];
	if (q.ep) { /* the Queue tab's line: "2 episodes" */
		snprintf(text, sizeof text, trn("%zu episode", "%zu episodes", (long)n), n);
		sheetpage_set_text(q.tabs.line[BMTABS_FIRST], text);
		return;
	}
	/* A queue with nothing in the library sums to 0: the count alone, as while summing. */
	size_t cur = current(), remaining = np_queue_remaining(cur, n);
	if (n > 0 && remaining == 0) { /* the last one plays: what follows it, not "0 tracks" */
		sheetpage_set_text(q.line, np_queue_last_text(nowplaying_repeat(), ui_is_station(path_at(cur))));
		return;
	}
	bool known = q.sum_done && q.sum_count == n && q.sum_first == n - remaining && q.total > 0;
	np_queue_line(text, sizeof text, remaining, q.total, known);
	sheetpage_set_text(q.line, text);
}

static void sum_stop(void) {
	if (q.sum_timer) lv_timer_delete(q.sum_timer);
	q.sum_timer = NULL;
}

static void sum_tick(lv_timer_t *t) {
	(void)t;
	/* Never steal frame budget from the opening slide, a touch/fast-scroll, or a scrolling coast. */
	if (q.pg.sliding || q.down || (q.list && lv_obj_is_scrolling(vlist_scroller(q.list)))) return;
	size_t n = count();
	const char *paths[SUM_PER_TICK];
	size_t batch = 0;
	while (batch < SUM_PER_TICK && q.sum_next < n) {
		paths[batch++] = path_at(q.sum_next++);
	}
	if (batch > 0) {
		uint64_t durs[SUM_PER_TICK];
		bool found[SUM_PER_TICK];
		library_tracks_durations(ui_library(), paths, batch, durs, found);
		for (size_t k = 0; k < batch; k++) {
			if (found[k]) {
				q.total += durs[k];
			} else if (paths[k]) {
				lib_track_t tr;
				if (ui_track_meta(paths[k], &tr)) q.total += tr.duration_ms;
			}
		}
	}
	if (q.sum_next < n) return;
	q.sum_done = true;
	q.sum_stale = false;
	sum_stop();
	update_line();
}

static bool episode_queue(void);

/* Sums the tracks after the playing row; the line shows the count alone until it is done. An episode queue's is not summed:
 * its line is the count alone. */
static void sum_start(void) {
	sum_stop();
	q.total = 0;
	q.sum_count = count();
	q.sum_first = q.sum_next = q.sum_count - np_queue_remaining(current(), q.sum_count);
	q.sum_done = false;
	q.sum_stale = false;
	if (episode_queue()) {
		q.sum_done = true, q.sum_count = NONE;
		return;
	}
	if (q.sum_first == q.sum_count) {
		q.sum_done = true;
		return;
	}
	q.sum_timer = lv_timer_create(sum_tick, SUM_MS, NULL);
	if (!q.sum_timer) q.sum_done = true, q.sum_count = NONE; /* no timer: the count alone */
}

/* ---- rows -------------------------------------------------------------------------- */

static void bind_row(void *ud, lv_obj_t *row, size_t i) {
	(void)ud;
	q_row_t *qr = lv_obj_get_user_data(ROW_CONTENT(row));
	bool lifted = q.mode == M_LIFT;
	if (lifted && i == q.slot) { /* the gap the lifted row would drop into */
		sheetpage_set_text(qr->title, "");
		sheetpage_set_text(qr->artist, "");
		if (qr->handle_shown) {
			qr->handle_shown = false;
			sheetpage_show(qr->handle, false);
		}
		place_row(qr, 0);
		return;
	}
	size_t pos = lifted ? np_drag_map(i, q.from, q.slot) : i;
	q_meta_t tmp;
	const q_meta_t *m = describe_meta(pos, &tmp);
	q.last_bind_pos = pos;
	sheetpage_set_text(qr->title, m->title);
	sheetpage_set_text(qr->artist, m->artist);
	ink_row(qr, title_role(pos, current()));
	if (!qr->handle_shown) {
		qr->handle_shown = true;
		sheetpage_show(qr->handle, true);
	}
	place_row(qr, !lifted && pos == q.shift_pos ? q.shift_x : 0);
}

static void apply_shift(void) {
	q_row_t *qr = q.shift_pos == NONE ? NULL : row_of(q.shift_pos);
	if (qr) place_row(qr, q.shift_x);
}

static void shift_exec(void *var, int32_t v) {
	(void)var;
	q.shift_x = v;
	apply_shift();
}

static void shift_done(lv_anim_t *a) {
	(void)a;
	if (q.shift_x == 0) q.shift_pos = NONE;
}

/* Slides the shifted row's content to x `to` (-REMOVE_W open, 0 shut). */
static void shift_to(int32_t to) {
	lv_anim_delete(&q.shift_x, shift_exec);
	uint32_t ms = (uint32_t)abs(to - q.shift_x) * ROW_SETTLE_MS / REMOVE_W;
	if (ms == 0) {
		shift_exec(NULL, to);
		shift_done(NULL);
		return;
	}
	lv_anim_t an;
	lv_anim_init(&an);
	lv_anim_set_var(&an, &q.shift_x);
	lv_anim_set_exec_cb(&an, shift_exec);
	lv_anim_set_values(&an, q.shift_x, to);
	lv_anim_set_duration(&an, ms);
	lv_anim_set_path_cb(&an, lv_anim_path_ease_out);
	lv_anim_set_completed_cb(&an, shift_done);
	lv_anim_start(&an);
}

/* Ends a row's slide where it was going: the open row open, any other shut. */
static void shift_stop(void) {
	if (q.shift_pos == NONE) return;
	lv_anim_delete(&q.shift_x, shift_exec);
	shift_exec(NULL, q.shift_pos == q.open_pos ? -REMOVE_W : 0);
	shift_done(NULL);
}

static void close_open_row(bool animate) {
	if (q.open_pos == NONE) return;
	q.open_pos = NONE;
	if (animate) {
		shift_to(0);
	} else {
		shift_stop();
	}
}

/* A press on the open row's Remove button (its right REMOVE_W px). */
static bool on_open_remove(int32_t x, int32_t y) {
	int32_t top = LIST_TOP + (int32_t)q.open_pos * KIT_ROW_H - vlist_scroll_y(q.list);
	return x >= W - REMOVE_W && y >= LIST_TOP && y >= top && y < top + KIT_ROW_H;
}

static void on_tap(lv_event_t *e) {
	if (!q.pg.open || q.mode == M_LIFT) return;
	size_t pos = vlist_index_of(lv_obj_get_parent(lv_event_get_current_target(e)));
	if (q.open_pos != NONE) {
		close_open_row(true);
		return;
	}
	const ui_actions_t *a = ui_actions();
	if (pos < count() && a && a->queue_jump) a->queue_jump(pos); /* the highlight follows its EV_TRACK */
}

static void on_remove(lv_event_t *e) {
	size_t pos = vlist_index_of(lv_obj_get_parent(lv_event_get_current_target(e)));
	if (!q.pg.open || pos != q.open_pos) return;
	char t[256], ar[256];
	uint64_t ms = describe(pos, t, sizeof t, ar, sizeof ar); /* its share of the total */
	const ui_actions_t *a = ui_actions();
	q.open_pos = NONE;
	if (!a || !a->queue_remove || !a->queue_remove(pos)) { /* refused ("Busy" shown) */
		shift_to(0);
		return;
	}
	lv_anim_delete(&q.shift_x, shift_exec);
	q.shift_pos = NONE;
	q.shift_x = 0;
	/* The app's copy has the removal now; ui_queue_changed follows once the engine answers. */
	if (q.sum_done && q.sum_count != NONE) {
		if (pos < q.sum_first) q.sum_first--;
		else q.total = q.total > ms ? q.total - ms : 0;
		q.sum_count = count();
		q.self_edits++;
	} else {
		sum_start();
	}
	vlist_set_count(q.list, count());
	update_line();
}

/* ---- dragging by the handle ---------------------------------------------------------- */

static void autoscroll_tick(lv_timer_t *t);

static void bind_float(size_t pos) {
	char t[256], a[256];
	describe(pos, t, sizeof t, a, sizeof a);
	sheetpage_set_text(q.flt_title, t);
	sheetpage_set_text(q.flt_artist, a);
	style_apply(q.flt_title, PROP_TEXT, title_role(pos, current()), 0);
}

/* The floating row follows the finger, inside the list; the slot is the row under its middle. */
static void follow(void) {
	int32_t fy = q.finger_y - q.grab;
	if (fy < LIST_TOP) fy = LIST_TOP;
	if (fy > H - KIT_ROW_H) fy = H - KIT_ROW_H;
	lv_obj_set_y(q.flt, fy);
	size_t slot = np_drop_slot(fy + KIT_ROW_H / 2 - LIST_TOP + vlist_scroll_y(q.list), KIT_ROW_H, q.lift_n);
	if (slot != q.slot) {
		q.slot = slot;
		vlist_rebind(q.list);
	}
}

static void on_handle(lv_event_t *e) {
	if (q.mode != M_PENDING || !q.pg.open) return;
	lv_obj_t *row = lv_obj_get_parent(lv_obj_get_parent(lv_event_get_current_target(e)));
	size_t pos = vlist_index_of(row), n = count();
	if (pos >= n) return;
	sheetpage_lock_touch(); /* LVGL neither scrolls nor clicks for the rest of the touch */
	q.mode = M_LIFT;
	q.from = q.slot = pos;
	q.lift_n = n;
	remember(q.lift_path, pos);
	q.finger_y = q.last_y;
	q.grab = q.last_y - (LIST_TOP + (int32_t)pos * KIT_ROW_H - vlist_scroll_y(q.list));
	lv_obj_remove_flag(vlist_scroller(q.list), LV_OBJ_FLAG_SCROLLABLE);
	bind_float(pos);
	sheetpage_show(q.flt, true);
	vlist_rebind(q.list); /* the lifted row leaves its gap */
	follow();
	q.scroll_timer = lv_timer_create(autoscroll_tick, AUTOSCROLL_MS, NULL);
}

static void autoscroll_tick(lv_timer_t *t) {
	(void)t;
	int32_t d = np_autoscroll(q.finger_y, LIST_TOP, H);
	if (d == 0) return;
	vlist_scroll_to(q.list, vlist_scroll_y(q.list) + d); /* bounded by the list's ends */
	follow();
}

/* Puts the lifted row down: moved to its slot when `move`, else back where it was. */
static void drop(bool move) {
	if (q.scroll_timer) lv_timer_delete(q.scroll_timer);
	q.scroll_timer = NULL;
	sheetpage_show(q.flt, false);
	lv_obj_add_flag(vlist_scroller(q.list), LV_OBJ_FLAG_SCROLLABLE);
	size_t from = q.from, to = q.slot;
	q.mode = M_SWALLOW; /* the rows bind as they are again; the rest of the touch is nobody's */
	const ui_actions_t *a = ui_actions();
	/* After a true return the app's copy has the move: rebind now (ui_queue_changed follows). */
	if (move && from != to && a && a->queue_move && a->queue_move(from, to)) {
		/* Crossing the playing row changes which tracks contribute to the duration. */
		if (q.sum_done && sum_matches(count(), current()))
			q.self_edits++;
		else sum_start();
	}
	vlist_rebind(q.list);
	update_line();
}

/* ---- the sheet ----------------------------------------------------------------------- */

/* The sheet stops being open: no timers, no open row, no lifted row. */
static void stop_open(void) {
	q.pg.open = false;
	sum_stop();
	if (q.mode == M_LIFT) drop(false);
	close_open_row(false);
	shift_stop();
}

void queue_page_close(void) {
	if (!q.pg.ready || !q.pg.open) return;
	stop_open();
	sheetpage_lower(&q.pg);
}

void queue_page_close_now(void) {
	if (!q.pg.ready) return;
	stop_open();
	sheetpage_hide_now(&q.pg);
	/* The layer stops sending readings once it is closing: a touch under way ends here. */
	q.down = false;
	q.mode = M_NONE;
}

/* ---- an episode queue's tabs ---------------------------------------------------------- */

static bool episode_queue(void) {
	const char *key = ui_playing_book();
	return key && strncmp(key, "pod:", 4) == 0;
}

/* A tab becomes the one showing: its list the visible one (a hidden list has no rows in a dump and takes
 * no touches). */
static void select_tab(int which) {
	if (which == BMTABS_BOOKMARKS) close_open_row(false);
	bmtabs_select(&q.tabs, which);
	vlist_set_hidden(q.list, which != BMTABS_FIRST); /* its bar with it */
	bmlist_show(q.bm, which == BMTABS_BOOKMARKS);
}

/* "Up next" for music, the tabs (on Queue) for an episode queue. */
static void set_kind(bool ep) {
	q.ep = ep;
	snprintf(q.ep_key, sizeof q.ep_key, "%s", ep ? ui_playing_book() : "");
	sheetpage_show(q.title, !ep);
	sheetpage_show(q.line, !ep);
	for (int i = 0; i < 2; i++) sheetpage_show(q.tabs.tab[i], ep);
	select_tab(BMTABS_FIRST);
	if (ep) bmlist_refresh(q.bm); /* the Bookmarks tab's line */
}

/* The sheet becomes open, below the screen if it was hidden: the rows, the count, the sum. */
static void begin_open(void) {
	q.open_pos = q.shift_pos = NONE;
	q.shift_x = 0;
	q.last_bind_pos = NONE;
	set_kind(episode_queue());
	size_t n = count(), cur = current();
	vlist_set_count(q.list, n);
	vlist_scroll_to_index(q.list, cur < n ? cur : 0); /* the playing row first, earlier ones above it */
	if (q.ep || !q.sum_done || !sum_matches(n, cur)) sum_start();
	update_line();
	sheetpage_begin_open(&q.pg);
}

void queue_page_open(void) {
	if (!q.pg.ready) return;
	if (!q.pg.open) begin_open();
	sheetpage_rise(&q.pg);
}

void queue_page_pull(int32_t dy) {
	if (!q.pg.ready) return;
	if (!q.pg.open) begin_open();
	sheetpage_pull(&q.pg, dy);
}

bool queue_page_is_open(void) {
	return q.pg.ready && q.pg.open;
}

lv_obj_t *queue_page_root(void) {
	return q.pg.root;
}

void queue_page_changed(void) {
	if (!q.pg.ready) return;
	size_t n = count();
	if (q.self_edits > 0 && q.sum_done && !q.sum_stale && n == q.sum_count) {
		q.self_edits--;
	} else {
		q.self_edits = 0;
		q.sum_stale = true;
	}
	if (!q.pg.open) return;
	bool ep = episode_queue();
	if (ep != q.ep) {
		set_kind(ep);
	} else if (ep && strcmp(q.ep_key, ui_playing_book()) != 0) { /* another episode plays: its bookmarks */
		snprintf(q.ep_key, sizeof q.ep_key, "%s", ui_playing_book());
		bmlist_refresh(q.bm);
	}
	size_t cur = current();
	/* A lifted row's positions are those of the queue it was lifted from: a queue changed
	 * under it (another count, another track at its place) puts it back, sending no move. */
	if (q.mode == M_LIFT && (n != q.lift_n || !same_track(q.from, q.lift_path))) drop(false);
	/* The open row's Remove must stay beside the track it opened on. */
	if (q.open_pos != NONE &&
	    (q.open_pos >= n || q.open_pos == cur || n != q.open_n || !same_track(q.open_pos, q.open_path)))
		close_open_row(true);
	if (q.shift_pos != NONE && q.shift_pos >= n) shift_stop();
	if (!sum_matches(n, cur)) sum_start(); /* a removal refused, or another queue */
	vlist_set_count(q.list, n);
	update_line();
}

void queue_page_current_changed(void) {
	if (!q.pg.ready || !q.pg.open) return;
	bool ep = episode_queue();
	if (ep != q.ep) {
		set_kind(ep);
		size_t n = count();
		sum_start();
		vlist_set_count(q.list, n);
		update_line();
		return;
	}
	if (ep && strcmp(q.ep_key, ui_playing_book()) != 0) {
		snprintf(q.ep_key, sizeof q.ep_key, "%s", ui_playing_book());
		bmlist_refresh(q.bm);
	}
	size_t cur = current();
	if (!ep && !sum_matches(count(), cur)) sum_start();
	update_line(); /* the repeat may have changed alone (the Control Panel's tile) */
	if (q.open_pos != NONE && q.open_pos == cur) close_open_row(true);
	bool lifted = q.mode == M_LIFT;
	for (size_t i = 0; i < q.nrows; i++) {
		q_row_t *qr = &q.rows[i];
		if (lv_obj_has_flag(qr->row, LV_OBJ_FLAG_HIDDEN)) continue;
		size_t idx = vlist_index_of(qr->row);
		if (lifted && idx == q.slot) continue;
		size_t pos = lifted ? np_drag_map(idx, q.from, q.slot) : idx;
		ink_row(qr, title_role(pos, cur));
	}
}

void queue_page_library_changed(void) {
	meta_clear();
	q.sum_stale = true;
	if (!q.pg.ready || !q.pg.open) return;
	sum_start();
	vlist_rebind(q.list);
	update_line();
}

/* ---- the touch --------------------------------------------------------------------- */

static void begin_touch(int32_t x, int32_t y) {
	q.mode = M_IGNORE;
	if (!q.pg.open || q.pg.sliding) return;
	/* The Bookmarks list's bar: its column is its alone, no sheet drag, side swipe or row swipe. */
	if (bmlist_fastscroll_hit(q.bm, x, y)) return;
	if (q.open_pos != NONE) {
		if (on_open_remove(x, y)) return; /* LVGL clicks Remove */
		close_open_row(true);             /* any other touch only closes it */
		sheetpage_lock_touch();
		q.mode = M_SWALLOW;
		return;
	}
	shift_stop();
	/* From the list only while it is at its top: else the swipe scrolls it back. A handle's lift takes the touch first. */
	int32_t scrolled = on_bookmarks() ? bmlist_scroll_y(q.bm) : vlist_scroll_y(q.list);
	sheetpage_touch_begin(&q.pg, scrolled > 0 ? LIST_TOP : INT32_MAX);
	swipe_reset(&q.side, 0, H, W); /* rightward only: allow_forward stays false */
	rowswipe_reset(&q.rs, REMOVE_W);
	q.press_pos = pos_at(y);
	remember(q.press_path, q.press_pos);
	q.row_ok = q.press_pos != NONE && q.press_pos != current();
	q.mode = M_PENDING;
}

/* A gesture began: the rest of the touch is ours. An open sheet is closed instead. */
static bool gesture_begins(void) {
	if (sheetpage_gesture_begins()) return true;
	q.mode = M_SWALLOW;
	return false;
}

static void feed_pending(bool pressed, int32_t x, int32_t y, uint32_t now) {
	int32_t d;
	/* The three lock in different directions: at most one begins, and begin_touch resets them all. */
	sheetpage_close_t c = sheetpage_close_feed(&q.pg, pressed, x, y, now);
	if (c != SHEETPAGE_PENDING) {
		q.mode = c == SHEETPAGE_CLOSING ? M_CLOSE : M_SWALLOW;
		return;
	}
	if (swipe_feed(&q.side, pressed, x, y, now, &d) == SWIPE_BEGIN) { /* else no Back from the sheet */
		if (gesture_begins()) q.mode = nowplaying_back_drag(SWIPE_BEGIN, d) ? M_BACK : M_SWALLOW;
		return;
	}
	if (rowswipe_feed(&q.rs, pressed, x, y, now, &d) == SWIPE_BEGIN) {
		if (!gesture_begins()) return;
		if (!q.row_ok) { /* a left swipe that opens nothing still never turns into a tap */
			q.mode = M_SWALLOW;
			return;
		}
		q.mode = M_ROW;
		touch_set_gesture_active(true);
		q.shift_pos = q.press_pos;
		shift_exec(NULL, d);
	}
}

static void feed_row(bool pressed, int32_t x, int32_t y, uint32_t now) {
	int32_t d;
	switch (rowswipe_feed(&q.rs, pressed, x, y, now, &d)) {
	case SWIPE_MOVE:
		shift_exec(NULL, d);
		break;
	case SWIPE_COMMIT:
		/* The row may have become the playing one while it was swiped. */
		if (q.press_pos == q.shift_pos && q.press_pos < count() && q.press_pos != current() &&
		    same_track(q.press_pos, q.press_path)) {
			q.open_pos = q.press_pos;
			snprintf(q.open_path, sizeof q.open_path, "%s", q.press_path);
			q.open_n = count();
			shift_to(-REMOVE_W);
		} else {
			shift_to(0);
		}
		break;
	case SWIPE_CANCEL:
		shift_to(0);
		break;
	default:
		break;
	}
}

bool queue_page_touch(bool pressed, int32_t x, int32_t y, uint32_t now) {
	if (!q.pg.ready) return false;
	bool shown = sheetpage_shown(&q.pg);
	if (on_bookmarks() && sheet_is_open()) {
		/* A bookmark's Delete sheet: its readings are its own. A touch under way (the hold that opened it) or
		 * begun on its scrim is nobody's until it is released, so it cannot become a swipe that lowers the page. */
		if (!q.down && pressed && shown) q.down = true;
		if (!q.down) return shown;
		q.mode = M_SWALLOW;
		if (!pressed) {
			q.down = false;
			q.mode = M_NONE;
		}
		return true;
	}
	if (!q.down && !pressed) return shown;
	if (!q.down) {
		if (!shown) return false; /* a touch on Now Playing */
		q.down = true;
		begin_touch(x, y);
	}
	q.last_y = y;
	switch (q.mode) {
	case M_PENDING:
		feed_pending(pressed, x, y, now);
		break;
	case M_CLOSE:
		sheetpage_close_follow(&q.pg, pressed, x, y, now);
		break;
	case M_BACK: {
		int32_t dx;
		swipe_action_t act = swipe_feed(&q.side, pressed, x, y, now, &dx);
		nowplaying_back_drag(act, dx);
		break;
	}
	case M_ROW:
		feed_row(pressed, x, y, now);
		break;
	case M_LIFT:
		if (pressed) {
			q.finger_y = y;
			follow();
		} else {
			drop(true);
		}
		break;
	default:
		break;
	}
	if (!pressed) {
		q.down = false;
		q.mode = M_NONE;
	}
	return true;
}

/* ---- construction ------------------------------------------------------------------ */

static lv_obj_t *make_row(void *ud, lv_obj_t *parent) {
	(void)ud;
	lv_obj_t *r = sheetpage_box(parent, 0, 0, W, KIT_ROW_H); /* the sheet's tint shows through */

	lv_obj_t *rm = sheetpage_box(r, W - REMOVE_W, 0, REMOVE_W, KIT_ROW_H);
	style_pressable(rm, ROLE_REMOVE, ROLE_REMOVE_PRESSED);
	lv_obj_add_flag(rm, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(rm, on_remove, LV_EVENT_CLICKED, NULL);
	sheetpage_centred(rm, type_body, ROLE_WHITE, tr("Remove"));
	sheetpage_show(rm, false);

	lv_obj_t *c = sheetpage_box(r, 0, 0, W, KIT_ROW_H); /* transparent, pressed-grey while pressed */
	style_apply(c, PROP_BG, ROLE_PRESSED, LV_STATE_PRESSED);
	lv_obj_add_flag(c, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(c, on_tap, LV_EVENT_SHORT_CLICKED, NULL);
	lv_obj_t *title, *artist;
	sheetpage_two_lines(c, 16, 0, KIT_ROW_H, W - 16 - HANDLE_W - 8, type_body, ROLE_TEXT, type_secondary,
	                    ROLE_TEXT_DIM, &title, &artist);
	/* The content's pressed colour shows through the handle. */
	lv_obj_t *h = sheetpage_box(c, W - HANDLE_W, 0, HANDLE_W, KIT_ROW_H);
	lv_obj_add_flag(h, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(h, on_handle, LV_EVENT_PRESSED, NULL);
	sheetpage_centred(h, &icons_r28, ROLE_TEXT_DIM, ICON_LIST);

	if (q.nrows < ROWS_MAX) {
		q_row_t *qr = &q.rows[q.nrows++];
		*qr = (q_row_t){.row = r, .content = c, .remove = rm, .title = title, .artist = artist, .handle = h,
		                .content_x = 0, .handle_shown = true, .remove_shown = false, .ink = ROLE_TEXT};
		lv_obj_set_user_data(c, qr);
	}
	return r;
}

void queue_page_create(lv_obj_t *layer) {
	free(q.meta);
	memset(&q, 0, sizeof q);
	q.open_pos = q.shift_pos = NONE;
	q.sum_count = NONE;
	q.last_bind_pos = NONE;
	q.sum_stale = true;

	sheetpage_create(&q.pg, layer, queue_page_close); /* the page, its tint and its strip */

	/* "Up next" and the count line, between the strip and the list; an episode queue's tabs in their place. */
	sheetpage_two_lines(q.pg.root, 16, STRIP_H, LIST_TOP - STRIP_H, W - 32, type_headline, ROLE_TEXT, type_secondary,
	                    ROLE_TEXT_DIM, &q.title, &q.line);
	lv_label_set_text(q.title, tr("Up next"));
	bmtabs_create(&q.tabs, q.pg.root, tr("Queue"), select_tab);
	for (int i = 0; i < 2; i++) sheetpage_show(q.tabs.tab[i], false);

	lv_obj_t *body = sheetpage_box(q.pg.root, 0, LIST_TOP, W, H - LIST_TOP);
	q.list = vlist_create(body, KIT_ROW_H, 0, make_row, bind_row, NULL);
	lv_obj_add_flag(vlist_scroller(q.list), OVERSCROLL_FLAG_NO_TOP_PULL); /* the swipe down's */
	if (q.list) vlist_set_bottom_pad(q.list, 0); /* no mini player under the Queue */
	/* No fast-scroll bar: the handles have the right edge to themselves, and the sheet opens at the playing row. */
	/* The list's own background is the theme's bg role: a local opacity keeps it see-through so the
	 * sheet's gradient shows. */
	/* The Bookmarks tab's list, over the queue's (hidden until that tab shows). */
	q.bm = bmlist_create(&q.pg, LIST_TOP, q.tabs.line[BMTABS_BOOKMARKS], queue_page_close);
	/* The lifted row, over the list. */
	q.flt = sheetpage_filled(q.pg.root, 0, LIST_TOP, W, KIT_ROW_H, ROLE_PRESSED);
	sheetpage_two_lines(q.flt, 16, 0, KIT_ROW_H, W - 16 - HANDLE_W - 8, type_body, ROLE_TEXT, type_secondary,
	                    ROLE_TEXT_DIM, &q.flt_title, &q.flt_artist);
	sheetpage_centred(sheetpage_box(q.flt, W - HANDLE_W, 0, HANDLE_W, KIT_ROW_H), &icons_r28, ROLE_TEXT, ICON_LIST);
	sheetpage_show(q.flt, false);

	q.pg.ready = q.pg.ready && q.list != NULL && q.bm != NULL;
}
