#include "src/ui/scr_queue.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "src/core/lang.h"
#include "src/ui/bmlist.h"
#include "src/ui/fmt.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/gesture.h"
#include "src/ui/kit.h"
#include "src/ui/nowplaying.h"
#include "src/ui/nplogic.h"
#include "src/ui/overscroll.h"
#include "src/ui/rowact.h"
#include "src/ui/rows.h"
#include "src/ui/scr_plname.h"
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
#define ART_X 16
#define ART 64
#define TEXT_X (ART_X + ART + 12) /* as the strip's */
#define TEXT_W (W - TEXT_X - HANDLE_W - 8)
#define LIFT_PX 8 /* a handle's press lifts the row at this much up or down ... */
#define LIFT_MS 120 /* ... or held this long */
#define CLOSE_MS 200 /* the rows closing up over one that went */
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
	char cover[17];
	uint32_t color;
} q_meta_t;

typedef struct {
	lv_obj_t *row, *content, *art, *title, *artist, *handle;
	int32_t content_x, shift_y;
	bool shown; /* false: the gap under a lifted row */
	role_t ink; /* the title's */
} q_row_t;

/* What the current touch is. */
enum {
	M_NONE,    /* no touch */
	M_IGNORE,  /* LVGL's alone (a press while the page slides) */
	M_PENDING, /* fed to the close swipe (from the strip or header), the right swipe and the row swipe */
	M_CLOSE,   /* the close swipe owns it: the sheet follows the finger down */
	M_ROW,     /* the row swipe owns it */
	M_LIFT,    /* a row lifted by its handle */
	M_BACK,    /* a swipe right, Now Playing a swipe away: the layer goes out with the sheet on it */
	M_SWALLOW, /* nobody's until it is released */
};

static struct {
	sheetpage_t pg; /* the page, its strip, its slide and its swipe down (from the strip or the header) */
	lv_obj_t *title, *line, *more, *flt, *flt_art, *flt_title, *flt_artist;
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

	/* The queue the rows show: its count and the playing position (NONE for none). The playing track has no row, as
	 * the strip above shows it: the rows are the played ones, then those to come. */
	size_t n, cur;

	/* The touch. */
	bool down;
	int mode;
	swipe_t side;     /* a right swipe: it does nothing on the sheet, and is no tap either */
	rowswipe_t rs;
	int32_t press_x, press_y;
	uint32_t press_at;
	bool on_handle;   /* pressed by its handle */
	size_t press_row; /* the row pressed, NONE off the rows */
	char press_path[PATH_CAP]; /* its track, so a swipe never removes another */
	int32_t last_y;

	/* The row swiped, or on its way back or off (NONE: none), and whether its track has gone from the queue: the
	 * list keeps its rows until it is off. */
	rowact_t act;
	size_t act_row;
	bool gone;
	bool go_home; /* a row was tapped: its EV_TRACK brings what follows it to the top */

	/* The rows closing up: from gap_row on they start gap_below px lower than their places, those before it
	 * gap_above px higher (the list scrolled back at its end), and gap_k (256 to 0) brings them in. */
	size_t gap_row;
	int32_t gap_above, gap_below, gap_k;
	bool gap_band; /* the removed row's band shows in the gap */

	/* A drag: the lifted row, the drop slot it is over, the rows it began with, where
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

/* The queue as it is now; the rows follow at the next sync_rows. */
static void sync_queue(void) {
	q.n = count();
	q.cur = current();
	if (q.cur >= q.n) q.cur = NONE;
}

static size_t played(void) {
	return q.cur == NONE ? 0 : q.cur;
}

static size_t rows_n(void) {
	return q.cur == NONE ? q.n : q.n - 1;
}

static size_t row_pos(size_t row) {
	return np_queue_pos(row, q.cur);
}

/* The scroll that has the first track to come at the top. */
static int32_t home_y(void) {
	return (int32_t)played() * KIT_ROW_H;
}

/* A played track's title is dim, the ones to come are text. */
static role_t title_role(size_t pos) {
	return q.cur != NONE && pos < q.cur ? ROLE_TEXT_DIM : ROLE_TEXT;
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

static void meta_put(const char *path, uint32_t h, const char *title, const char *artist, uint64_t dur, const char *cover,
		uint32_t color) {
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
	copy_str(e->cover, sizeof e->cover, cover);
	e->color = color;
}

/* Fetches uncached tracks around pos in one read transaction: on a fast-scroll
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
		size_t first = row_pos(sy > 0 ? (size_t)(sy / KIT_ROW_H) : 0);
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
			meta_put(p, hashes[k], t, a, briefs[k].duration_ms, briefs[k].cover, briefs[k].color);
		} else {
			lib_track_t tr;
			if (ui_track_meta(p, &tr)) {
				const char *t = tr.title[0] ? tr.title : base_name(p);
				const char *a = fmt_shown_name(tr.artist, shown, sizeof shown);
				meta_put(p, hashes[k], t, a, tr.duration_ms, tr.cover, tr.color);
			} else {
				meta_put(p, hashes[k], base_name(p), "", 0, "", 0);
			}
		}
	}
}

/* Resolves pos's title, artist, duration and cover into a cached entry (or tmp when path is uncacheable). */
static const q_meta_t *describe_meta(size_t pos, q_meta_t *tmp) {
	const char *p = path_at(pos);
	tmp->title[0] = tmp->artist[0] = tmp->cover[0] = '\0';
	tmp->duration_ms = 0;
	tmp->color = 0;
	if (!p) return tmp;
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
		copy_str(tmp->cover, sizeof tmp->cover, t.cover);
		tmp->color = t.color;
		return tmp;
	}
	copy_str(tmp->title, sizeof tmp->title, base_name(p));
	return tmp;
}

/* m's cover (the track's at pos) into art, its corners over the page's tint at screen y. A streamed song's is asked
 * for here, and comes with queue_page_art_ready. */
static void bind_art(lv_obj_t *art, size_t pos, const q_meta_t *m, int32_t y) {
	lib_album_t al = {.color = m->color};
	snprintf(al.cover, sizeof al.cover, "%s", m->cover);
	const char *p = path_at(pos);
	lib_track_t t;
	if (!al.cover[0] && p && ui_is_stream(p) && ui_track_meta_art(p, &t)) {
		al.color = t.color;
		snprintf(al.cover, sizeof al.cover, "%s", t.cover);
	}
	rows_art_set_bg_rgb(art, sheetpage_rgb(&q.pg, y));
	rows_art_bind(art, &al);
}

/* The Bookmarks tab is showing (an episode queue's). */
static bool on_bookmarks(void) {
	return q.ep && q.tabs.sel == BMTABS_BOOKMARKS;
}

/* The row under a screen y, NONE off the rows (and while the Bookmarks tab shows). */
static size_t row_at(int32_t y) {
	if (y < LIST_TOP || on_bookmarks()) return NONE;
	size_t i = (size_t)((y - LIST_TOP + vlist_scroll_y(q.list)) / KIT_ROW_H);
	return i < rows_n() ? i : NONE;
}

static void place_row(q_row_t *qr, int32_t x) {
	if (qr->content_x == x) return;
	qr->content_x = x;
	lv_obj_set_x(qr->content, x);
}

/* Row i's distance from its place while the rows close up. */
static void shift_row(q_row_t *qr, size_t i) {
	int32_t y = (i < q.gap_row ? -q.gap_above : q.gap_below) * q.gap_k / 256;
	if (qr->shift_y == y) return;
	qr->shift_y = y;
	lv_obj_set_style_translate_y(qr->row, y, 0);
}

/* ---- the count line and the total duration ----------------------------------------- */

static bool sum_matches(size_t n, size_t cur) {
	return !q.sum_stale && q.sum_count == n && q.sum_first == n - np_queue_remaining(cur, n);
}

static void update_line(void) {
	size_t n = count();
	char text[160];
	if (q.ep) { /* the Queue tab's line: "2 episodes" */
		fmt_episodes(text, sizeof text, n);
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
	q_row_t *qr = lv_obj_get_user_data(lv_obj_get_child(row, 0));
	shift_row(qr, i);
	place_row(qr, i == q.act_row ? q.act.x : 0);
	bool lifted = q.mode == M_LIFT, shown = !(lifted && i == q.slot); /* the gap the lifted row would drop into */
	if (qr->shown != shown) {
		qr->shown = shown;
		sheetpage_show(qr->content, shown);
	}
	if (!shown) return;
	size_t pos = row_pos(lifted ? np_drag_map(i, q.from, q.slot) : i);
	q_meta_t tmp;
	const q_meta_t *m = describe_meta(pos, &tmp);
	q.last_bind_pos = pos;
	sheetpage_set_text(qr->title, m->title);
	sheetpage_set_text(qr->artist, m->artist);
	ink_row(qr, title_role(pos));
	bind_art(qr->art, pos, m, LIST_TOP + (int32_t)i * KIT_ROW_H - vlist_scroll_y(q.list) + KIT_ROW_H / 2);
}

/* The rows show q.n and q.cur, scrolled to y (within what there is). The first to come can be at the top however few
 * they are: the played ones wait above it. */
static void set_rows(int32_t y) {
	int32_t view = H - LIST_TOP, rest = (int32_t)(rows_n() - played()) * KIT_ROW_H;
	vlist_set_bottom_pad(q.list, played() && rest < view ? view - rest : 0);
	vlist_set_count(q.list, rows_n());
	vlist_rebind(q.list);
	vlist_scroll_to(q.list, y);
}

/* ---- rows closing up ----------------------------------------------------------------- */

static void gap_exec(void *var, int32_t k) {
	(void)var;
	q.gap_k = k;
	for (size_t i = 0; i < q.nrows; i++)
		if (!lv_obj_has_flag(q.rows[i].row, LV_OBJ_FLAG_HIDDEN)) shift_row(&q.rows[i], vlist_index_of(q.rows[i].row));
	if (!q.gap_band) return;
	int32_t top = (int32_t)q.gap_row * KIT_ROW_H - vlist_scroll_y(q.list) - q.gap_above * k / 256;
	rowact_shrink(&q.act, top, (q.gap_above + q.gap_below) * k / 256);
	if (k == 0) {
		q.gap_band = false;
		rowact_hide(&q.act);
	}
}

static void gap_stop(void) {
	if (q.gap_k == 0) return;
	lv_anim_delete(&q.gap_k, gap_exec);
	gap_exec(NULL, 0);
}

/* A row went from before `row`, the list then scrolled back `above` px of its height: the rest closes up. */
static void gap_start(size_t row, int32_t above, bool band) {
	gap_stop();
	q.gap_row = row;
	q.gap_above = above;
	q.gap_below = KIT_ROW_H - above;
	q.gap_band = band;
	gap_exec(NULL, 256);
	lv_anim_t a;
	lv_anim_init(&a);
	lv_anim_set_var(&a, &q.gap_k);
	lv_anim_set_exec_cb(&a, gap_exec);
	lv_anim_set_values(&a, 256, 0);
	lv_anim_set_duration(&a, CLOSE_MS);
	lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
	lv_anim_start(&a);
}

/* The rows follow the queue. A list with the first to come at its top keeps it there: the next track plays and its row
 * goes up out of the list. go_home puts it there wherever the list was. */
static void sync_rows(bool go_home) {
	size_t was = played(), n = q.n, cur = q.cur;
	int32_t y = vlist_scroll_y(q.list);
	bool home = y == home_y();
	sync_queue();
	if (q.n == n && q.cur == cur && !go_home) { /* the order alone: a scroll under way goes on */
		vlist_rebind(q.list);
		return;
	}
	set_rows(home || go_home ? home_y() : y);
	if (home && q.pg.open && !q.pg.sliding && q.n == n && played() == was + 1) gap_start(played(), 0, false);
}

/* ---- the swipe that removes ------------------------------------------------------------ */

static void act_place(int32_t x) {
	(void)x;
	for (size_t i = 0; i < q.nrows; i++)
		if (!lv_obj_has_flag(q.rows[i].row, LV_OBJ_FLAG_HIDDEN) && vlist_index_of(q.rows[i].row) == q.act_row) place_row(&q.rows[i], x);
}

/* The swiped row is back, or off the left edge with its track gone: the rows close up over it. */
static void act_settled(bool left) {
	size_t row = q.act_row;
	q.act_row = NONE;
	if (!left) return;
	q.gone = false;
	int32_t y = vlist_scroll_y(q.list);
	sync_rows(false);
	int32_t above = y - vlist_scroll_y(q.list); /* the list was at its end */
	gap_start(row, above < 0 ? 0 : above > KIT_ROW_H ? KIT_ROW_H : above, true);
}

/* Ends what moves, so a touch, a close or a drag meets the rows in their places. */
static void motion_stop(void) {
	rowact_finish(&q.act);
	gap_stop();
}

/* The row under the swipe's press goes from the queue; false (the row stays): another track is there now, it plays,
 * or it was refused ("Busy" shown). */
static bool remove_pressed(void) {
	size_t pos = row_pos(q.press_row);
	const ui_actions_t *a = ui_actions();
	if (pos >= count() || pos == current() || !same_track(pos, q.press_path) || !a || !a->queue_remove) return false;
	q_meta_t tmp;
	uint64_t ms = describe_meta(pos, &tmp)->duration_ms; /* its share of the total */
	if (!a->queue_remove(pos)) return false;
	/* The app's copy has the removal now; ui_queue_changed follows once the engine answers. */
	if (q.sum_done && q.sum_count != NONE) {
		if (pos < q.sum_first) q.sum_first--;
		else q.total = q.total > ms ? q.total - ms : 0;
		q.sum_count = count();
		q.self_edits++;
	} else {
		sum_start();
	}
	update_line();
	return true;
}

static void on_tap(lv_event_t *e) {
	if (!q.pg.open || q.mode == M_LIFT || q.gone) return;
	size_t pos = row_pos(vlist_index_of(lv_obj_get_parent(lv_event_get_current_target(e))));
	const ui_actions_t *a = ui_actions();
	if (pos < count() && a && a->queue_jump && a->queue_jump(pos)) q.go_home = true; /* the rows follow its EV_TRACK */
}

/* ---- dragging by the handle ---------------------------------------------------------- */

static void autoscroll_tick(lv_timer_t *t);

static void bind_float(size_t pos) {
	q_meta_t tmp;
	const q_meta_t *m = describe_meta(pos, &tmp);
	sheetpage_set_text(q.flt_title, m->title);
	sheetpage_set_text(q.flt_artist, m->artist);
	style_apply(q.flt_title, PROP_TEXT, title_role(pos), 0);
	lib_album_t al = {.color = m->color};
	snprintf(al.cover, sizeof al.cover, "%s", m->cover);
	rows_art_bind(q.flt_art, &al);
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

/* A press on a handle: a hold or a move up or down lifts the row, a move left is still its swipe (feed_pending). */
static void on_handle(lv_event_t *e) {
	(void)e;
	if (q.mode == M_PENDING) q.on_handle = true;
}

static void lift(void) {
	size_t i = q.press_row, n = rows_n();
	if (i >= n) return;
	sheetpage_lock_touch(); /* LVGL neither scrolls nor clicks for the rest of the touch */
	q.mode = M_LIFT;
	q.from = q.slot = i;
	q.lift_n = n;
	remember(q.lift_path, row_pos(i));
	q.finger_y = q.last_y;
	q.grab = q.last_y - (LIST_TOP + (int32_t)i * KIT_ROW_H - vlist_scroll_y(q.list));
	lv_obj_remove_flag(vlist_scroller(q.list), LV_OBJ_FLAG_SCROLLABLE);
	bind_float(row_pos(i));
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
	if (move && from != to && a && a->queue_move && a->queue_move(row_pos(from), np_queue_drop(from, to, q.cur))) {
		/* Crossing the playing row changes which tracks contribute to the duration. */
		if (q.sum_done && sum_matches(count(), current()))
			q.self_edits++;
		else sum_start();
		sync_queue(); /* a played one moved to come, or the other way */
	}
	set_rows(vlist_scroll_y(q.list));
	update_line();
}

/* ---- the sheet ----------------------------------------------------------------------- */

/* The sheet stops being open: no timers, no row on its way, no lifted row. */
static void stop_open(void) {
	q.pg.open = false;
	sum_stop();
	if (q.mode == M_LIFT) drop(false);
	motion_stop();
	q.go_home = false;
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
	rows_art_release_under(q.pg.root); /* the next open binds them again */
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
	motion_stop();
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
	sheetpage_show(q.more, !ep);
	for (int i = 0; i < 2; i++) sheetpage_show(q.tabs.tab[i], ep);
	select_tab(BMTABS_FIRST);
	if (ep) bmlist_refresh(q.bm); /* the Bookmarks tab's line */
}

/* The sheet becomes open, below the screen if it was hidden: the rows, the count, the sum. */
static void begin_open(void) {
	q.last_bind_pos = NONE;
	sync_queue();
	set_kind(episode_queue());
	set_rows(home_y()); /* what comes next first, the played ones above it */
	if (q.ep || !q.sum_done || !sum_matches(count(), current())) sum_start();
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
	queue_page_current_changed();
}

void queue_page_current_changed(void) {
	if (!q.pg.ready || !q.pg.open) return;
	/* A lifted row's places are those of the queue it was lifted from: a queue changed under it (another count,
	 * another playing track or another at its place) puts it back, sending no move. */
	if (q.mode == M_LIFT && (count() != q.n || (q.cur != NONE && current() != q.cur) || !same_track(row_pos(q.from), q.lift_path)))
		drop(false);
	bool ep = episode_queue();
	if (ep != q.ep) {
		set_kind(ep);
		sum_start();
	} else if (ep && strcmp(q.ep_key, ui_playing_book()) != 0) { /* another episode plays: its bookmarks */
		snprintf(q.ep_key, sizeof q.ep_key, "%s", ui_playing_book());
		bmlist_refresh(q.bm);
	}
	if (!sum_matches(count(), current())) sum_start(); /* a removal refused, or another queue */
	update_line(); /* the repeat may have changed alone (the Control Panel's tile) */
	if (q.gone || q.mode == M_LIFT) return; /* the row on its way off brings the rest up to date */
	size_t cur = current(), n = count();
	bool same = n == q.n && (cur >= n ? NONE : cur) == q.cur;
	if (q.act_row != NONE && !same) { /* the rows change under a swipe: it ends where it began */
		if (q.mode == M_ROW) q.mode = M_SWALLOW;
		rowact_back(&q.act);
		rowact_finish(&q.act);
	}
	sync_rows(q.go_home && !same);
	if (!same) q.go_home = false;
}

void queue_page_art_ready(void) {
	if (q.pg.ready && q.pg.open && !q.gone) vlist_rebind(q.list);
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

static void begin_touch(int32_t x, int32_t y, uint32_t now) {
	q.mode = M_IGNORE;
	if (!q.pg.open || q.pg.sliding) return;
	/* The Bookmarks list's bar: its column is its alone, no sheet drag, side swipe or row swipe. */
	if (bmlist_fastscroll_hit(q.bm, x, y)) return;
	motion_stop();
	/* From the list only while it is at its top: else the swipe scrolls it back. A handle's lift takes the touch first. */
	int32_t scrolled = on_bookmarks() ? bmlist_scroll_y(q.bm) : vlist_scroll_y(q.list);
	sheetpage_touch_begin(&q.pg, scrolled > 0 ? LIST_TOP : INT32_MAX);
	swipe_reset(&q.side, 0, H, W); /* rightward only: allow_forward stays false */
	rowswipe_reset(&q.rs, W, ROWACT_COMMIT);
	q.press_row = row_at(y);
	q.press_x = x;
	q.press_y = y;
	q.press_at = now;
	q.on_handle = false;
	remember(q.press_path, q.press_row == NONE ? NONE : row_pos(q.press_row));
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
	if (q.on_handle && pressed && (abs(y - q.press_y) >= LIFT_PX || now - q.press_at >= LIFT_MS) &&
	    abs(x - q.press_x) < 2 * abs(y - q.press_y) + LIFT_PX) {
		lift();
		return;
	}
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
		if (q.press_row == NONE) { /* a left swipe off the rows still never turns into a tap */
			q.mode = M_SWALLOW;
			return;
		}
		q.mode = M_ROW;
		touch_set_gesture_active(true);
		q.act_row = q.press_row;
		rowact_begin(&q.act, (int32_t)q.press_row * KIT_ROW_H - vlist_scroll_y(q.list));
	}
}

static void feed_row(bool pressed, int32_t x, int32_t y, uint32_t now) {
	int32_t d;
	switch (rowswipe_feed(&q.rs, pressed, x, y, now, &d)) {
	case SWIPE_MOVE:
		rowact_follow(&q.act, d, q.rs.armed);
		break;
	case SWIPE_COMMIT:
		if (remove_pressed()) {
			q.gone = true;
			rowact_leave(&q.act);
			break;
		}
		rowact_back(&q.act);
		break;
	case SWIPE_CANCEL:
		rowact_back(&q.act);
		break;
	default:
		break;
	}
}

bool queue_page_touch(bool pressed, int32_t x, int32_t y, uint32_t now) {
	if (!q.pg.ready) return false;
	bool shown = sheetpage_shown(&q.pg);
	if (sheet_is_open()) {
		/* The menu, or a bookmark's Delete sheet: its readings are its own. A touch under way (the hold that opened it) or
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
		begin_touch(x, y, now);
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

/* ---- the menu ------------------------------------------------------------------------- */

enum { MENU_SAVE, MENU_CLEAR };

/* A file on the card, which a playlist can hold; a streamed song and a station are not. */
static bool on_card(const char *p) {
	return p && p[0] == '/';
}

/* The whole queue in play order, the playing track in it, as a new playlist. */
static void save_as_playlist(void) {
	size_t n = count(), k = 0;
	const char **paths = n ? malloc(n * sizeof *paths) : NULL;
	if (!paths) return;
	for (size_t i = 0; i < n; i++) {
		const char *p = path_at(i);
		if (on_card(p)) paths[k++] = p;
	}
	if (k) {
		nowplaying_close();
		plname_open_create(paths, k); /* copies them */
	}
	free(paths);
}

static void on_clear_chosen(void *ud, int choice) {
	(void)ud;
	const ui_actions_t *a = ui_actions();
	if (choice == 0 && a && a->queue_clear) a->queue_clear();
}

static void on_menu(void *ud, int choice) {
	(void)ud;
	if (choice == MENU_SAVE) {
		save_as_playlist();
	} else if (choice == MENU_CLEAR) {
		const sheet_row_t rows[] = {{.kind = SHEET_ROW_ACTION, .text = tr("Clear queue"), .red = true},
			{.kind = SHEET_ROW_ACTION, .text = tr("Cancel")}};
		sheet_set_body(tr("Only the song playing stays."));
		sheet_open_rows(tr("Clear the queue?"), rows, 2, on_clear_chosen, NULL);
	}
}

static void on_more(lv_event_t *e) {
	(void)e;
	if (!q.pg.open) return;
	size_t n = count(), files = 0;
	for (size_t i = 0; i < n; i++) files += on_card(path_at(i));
	const sheet_row_t rows[] = {
		[MENU_SAVE] = {.kind = SHEET_ROW_ACTION, .text = tr("Save as playlist\xe2\x80\xa6"), .dim = files == 0},
		[MENU_CLEAR] = {.kind = SHEET_ROW_ACTION, .text = tr("Clear queue"), .red = true, .dim = n < 2},
	};
	if (files && files < n) sheet_set_body(tr("Streamed songs can't go in a playlist on the card: they are left out."));
	sheet_open_rows(tr("Queue"), rows, 2, on_menu, NULL);
}

/* ---- construction ------------------------------------------------------------------ */

static lv_obj_t *make_row(void *ud, lv_obj_t *parent) {
	(void)ud;
	lv_obj_t *r = sheetpage_box(parent, 0, 0, W, KIT_ROW_H); /* the sheet's tint shows through */

	lv_obj_t *c = sheetpage_box(r, 0, 0, W, KIT_ROW_H); /* transparent, pressed-grey while pressed */
	style_apply(c, PROP_BG, ROLE_PRESSED, LV_STATE_PRESSED);
	lv_obj_add_flag(c, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(c, on_tap, LV_EVENT_SHORT_CLICKED, NULL);
	lv_obj_t *title, *artist;
	lv_obj_t *art = rows_art_create(c, ART);
	lv_obj_set_pos(art, ART_X, (KIT_ROW_H - ART) / 2);
	sheetpage_two_lines(c, TEXT_X, 0, KIT_ROW_H, TEXT_W, type_body, ROLE_TEXT, type_secondary, ROLE_TEXT_DIM, &title,
	                    &artist);
	/* The content's pressed colour shows through the handle. */
	lv_obj_t *h = sheetpage_box(c, W - HANDLE_W, 0, HANDLE_W, KIT_ROW_H);
	lv_obj_add_flag(h, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_remove_flag(h, LV_OBJ_FLAG_SCROLL_CHAIN); /* a move on it lifts the row, never scrolls */
	lv_obj_add_event_cb(h, on_handle, LV_EVENT_PRESSED, NULL);
	sheetpage_centred(h, &icons_r28, ROLE_TEXT_DIM, ICON_LIST);

	if (q.nrows < ROWS_MAX) {
		q_row_t *qr = &q.rows[q.nrows++];
		*qr = (q_row_t){.row = r, .content = c, .art = art, .title = title, .artist = artist, .handle = h,
		                .shown = true, .ink = ROLE_TEXT};
		lv_obj_set_user_data(c, qr);
	}
	return r;
}

void queue_page_create(lv_obj_t *layer) {
	free(q.meta);
	memset(&q, 0, sizeof q);
	q.act_row = q.cur = NONE;
	q.sum_count = NONE;
	q.last_bind_pos = NONE;
	q.sum_stale = true;

	sheetpage_create(&q.pg, layer, queue_page_close); /* the page, its tint and its strip */

	/* "Up next" and the count line, between the strip and the list; an episode queue's tabs in their place. */
	sheetpage_two_lines(q.pg.root, 16, STRIP_H, LIST_TOP - STRIP_H, W - 16 - KIT_BAR_TARGET, type_headline, ROLE_TEXT, type_secondary,
	                    ROLE_TEXT_DIM, &q.title, &q.line);
	lv_label_set_text(q.title, tr("Up next"));
	q.more = kit_icon_button_sized(q.pg.root, ICON_DOTS_THREE, W - KIT_BAR_TARGET, STRIP_H, KIT_BAR_TARGET, on_more, NULL);
	bmtabs_create(&q.tabs, q.pg.root, tr("Queue"), select_tab);
	for (int i = 0; i < 2; i++) sheetpage_show(q.tabs.tab[i], false);

	lv_obj_t *body = sheetpage_box(q.pg.root, 0, LIST_TOP, W, H - LIST_TOP);
	q.list = vlist_create(body, KIT_ROW_H, 0, make_row, bind_row, NULL);
	lv_obj_add_flag(vlist_scroller(q.list), OVERSCROLL_FLAG_NO_TOP_PULL); /* the swipe down's */
	if (q.list) vlist_set_bottom_pad(q.list, 0); /* no mini player under the Queue */
	rowact_create(&q.act, body, W, KIT_ROW_H, ICON_TRASH, tr("Remove"), ROLE_REMOVE, act_place, act_settled);
	/* No fast-scroll bar: the handles have the right edge to themselves, and the sheet opens at what comes next. */
	/* The list's own background is the theme's bg role: a local opacity keeps it see-through so the
	 * sheet's gradient shows. */
	/* The Bookmarks tab's list, over the queue's (hidden until that tab shows). */
	q.bm = bmlist_create(&q.pg, LIST_TOP, q.tabs.line[BMTABS_BOOKMARKS], queue_page_close);
	/* The lifted row, over the list. */
	q.flt = sheetpage_filled(q.pg.root, 0, LIST_TOP, W, KIT_ROW_H, ROLE_PRESSED);
	q.flt_art = rows_art_create(q.flt, ART);
	rows_art_set_bg(q.flt_art, ROLE_PRESSED);
	lv_obj_set_pos(q.flt_art, ART_X, (KIT_ROW_H - ART) / 2);
	sheetpage_two_lines(q.flt, TEXT_X, 0, KIT_ROW_H, TEXT_W, type_body, ROLE_TEXT, type_secondary, ROLE_TEXT_DIM, &q.flt_title,
	                    &q.flt_artist);
	sheetpage_centred(sheetpage_box(q.flt, W - HANDLE_W, 0, HANDLE_W, KIT_ROW_H), &icons_r28, ROLE_TEXT, ICON_LIST);
	sheetpage_show(q.flt, false);

	q.pg.ready = q.pg.ready && q.list != NULL && q.bm != NULL;
}
