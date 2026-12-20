#include "src/ui/scr_show.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "src/app/podcasts.h"
#include "src/core/lang.h"
#include "src/ui/fmt.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/kit.h"
#include "src/ui/nav.h"
#include "src/ui/podhold.h"
#include "src/ui/rows.h"
#include "src/ui/spinner.h"
#include "src/ui/theme.h"
#include "src/ui/ui.h"
#include "src/ui/vlist.h"

#define HEAD_H 152      /* the list's header: the cover, the title and the author */
#define COVER 120
#define COVER_THUMB 160 /* the thumbnail the cover is scaled from, once, when bound */
#define COVER_Y 16
#define HEAD_TEXT_X (KIT_MARGIN + COVER + 16)
#define HEAD_TEXT_W (480 - HEAD_TEXT_X - KIT_MARGIN)
#define STATE_W 140     /* the right-hand time ("1 h 12 min left") */
#define ICON_W 32       /* the right-hand icon or ring */
#define RING 28
#define RING_W 3
#define GAP 16          /* between the text and the state */
#define ROWS_MAX 24     /* the vlist's pool, at most (ceil(view / row) + 2) */
#define SUBSCRIBE_W 170 /* Subscribe (a preview) or Subscribed (a show followed), in the bar's right end */

/* An episode as its row shows it. */
typedef struct {
	int64_t id;
	char title[512];
	int64_t published;
	uint64_t duration_ms, pos_ms;
	bool played, downloaded;
	bool loading; /* its download was queued or running when it was last read */
} ep_t;

/* A row's children, in order. */
enum { CH_TITLE, CH_SUB, CH_TIME, CH_ICON, CH_RING };

static struct {
	nav_screen_t scr;
	lv_obj_t *header;
	vlist_t *list;
	lv_obj_t *art, *title, *author;
	lv_obj_t *subscribe, *subscribe_label; /* Subscribe or Subscribed in the bar */
	lv_obj_t *spinner; /* while the preview's feed is read */
	int64_t show;      /* 0: the preview of feed, a show not followed */
	char feed[1024];
	bool subscribed;   /* the show's, as last read (false: kept for its downloads; Subscribe in the bar) */
	char show_feed[1024]; /* the show's feed, for its Subscribe */
	pod_preview_state_t preview; /* as the list was read */
	unsigned version;  /* pod_results_version as the preview last looked for its show (one added changes it) */
	char cover[17];
	char title_text[256], author_text[256]; /* the header's, as last set (a label's own text may hold its dots) */
	ep_t *eps;
	size_t n;
	pod_busy_t busy; /* as the list was read: a check or an import that ends may have changed the episodes */
	lv_obj_t *rows[ROWS_MAX]; /* the vlist's rows, to bind again the ones whose download moves on */
	size_t nrows;
} s;

static bool visible(void) {
	return s.scr.root && !lv_obj_has_flag(s.scr.root, LV_OBJ_FLAG_HIDDEN);
}

static void set_shown(lv_obj_t *o, bool on) {
	if (on) lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
	else lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
}

/* ---- the episodes -------------------------------------------------------------------------------------------- */

static void copy_episode(ep_t *e, const ud_episode_t *v) {
	e->id = v->id;
	snprintf(e->title, sizeof e->title, "%s", v->title);
	e->published = v->published;
	e->duration_ms = v->duration_ms;
	e->pos_ms = v->pos_ms;
	e->played = v->played;
	e->downloaded = v->file[0] != '\0';
	e->loading = pod_downloading(e->id, NULL, NULL);
}

/* The preview's episodes, once its feed is read. */
static void load_preview(void) {
	pod_preview_t v;
	s.preview = pod_preview_get(s.feed, &v);
	if (s.preview != POD_PREVIEW_READY || !v.n || !(s.eps = malloc(v.n * sizeof *s.eps))) return;
	for (size_t i = 0; i < v.n; i++) copy_episode(&s.eps[i], &v.eps[i]);
	s.n = v.n;
}

/* The show's episodes from user.db, newest first, in full (on show, and when a check or an import ends); the
 * download flags and the busy state as of now. The preview's from pod_preview_get. */
static void load(void) {
	free(s.eps);
	s.eps = NULL;
	s.n = 0;
	s.busy = pod_busy(NULL, NULL);
	if (!s.show) {
		load_preview();
		return;
	}
	userdata_t *ud = ui_userdata();
	ud_episode_t *v;
	size_t n = ud ? userdata_episodes(ud, s.show, &v) : 0;
	if (!n) return;
	s.eps = malloc(n * sizeof *s.eps);
	if (s.eps) {
		for (size_t i = 0; i < n; i++) copy_episode(&s.eps[i], &v[i]);
		s.n = n;
	}
	free(v);
}

/* One episode read again (its download ended, it was marked, its place saved); false when it is not in the list or
 * is gone from user.db. */
static bool reload_episode(int64_t id) {
	userdata_t *ud = ui_userdata();
	ud_episode_t v;
	for (size_t i = 0; i < s.n; i++)
		if (s.eps[i].id == id) {
			if (!ud || !userdata_episode_get(ud, id, &v)) return false;
			copy_episode(&s.eps[i], &v);
			return true;
		}
	return false;
}

static void spin(void *ring, int32_t angle) {
	lv_arc_set_rotation(ring, angle);
}

/* The ring: the fraction downloaded when the size is known, else a quarter going round. */
static void bind_ring(lv_obj_t *ring, uint64_t have, uint64_t total) {
	bool spinning = lv_anim_get(ring, spin) != NULL;
	if (total) {
		if (spinning) lv_anim_delete(ring, spin);
		lv_arc_set_rotation(ring, 270);
		lv_arc_set_value(ring, (int32_t)((have < total ? have : total) * 1000 / total));
	} else if (!spinning) {
		lv_arc_set_value(ring, 250);
		lv_anim_t a;
		lv_anim_init(&a);
		lv_anim_set_var(&a, ring);
		lv_anim_set_exec_cb(&a, spin);
		lv_anim_set_values(&a, 0, 360);
		lv_anim_set_duration(&a, 1000);
		lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
		lv_anim_start(&a);
	}
}

/* The title and its line, then the state at the right: the ring while it downloads, a tick once played, the time
 * left (or its length) when downloaded, else the download icon. A preview's episode has no state. */
static void bind_row(void *ud, lv_obj_t *row, size_t index) {
	(void)ud;
	lv_obj_t *title = lv_obj_get_child(row, CH_TITLE), *sub = lv_obj_get_child(row, CH_SUB);
	lv_obj_t *time_l = lv_obj_get_child(row, CH_TIME), *icon = lv_obj_get_child(row, CH_ICON);
	lv_obj_t *ring = lv_obj_get_child(row, CH_RING);
	if (index >= s.n) {
		kit_label_set(title, "");
		kit_label_set(sub, "");
		set_shown(time_l, false);
		set_shown(icon, false);
		lv_anim_delete(ring, spin);
		set_shown(ring, false);
		return;
	}
	const ep_t *e = &s.eps[index];
	char date[64], len[64], line[160], left[192] = "";
	podhold_date(date, sizeof date, e->published, (int64_t)time(NULL));
	podhold_minutes(len, sizeof len, e->duration_ms);
	if (len[0]) snprintf(line, sizeof line, "%s \xc2\xb7 %s", date, len);
	else snprintf(line, sizeof line, "%s", date);
	kit_label_set(title, e->title);
	/* Playing: the accent; not downloaded (a followed show's): grey, so the downloads stand out. */
	role_t role = !s.show ? ROLE_TEXT : podhold_loaded(e->id) ? ROLE_ACCENT : e->downloaded ? ROLE_TEXT : ROLE_TEXT_DIM;
	style_text(title, NULL, role);
	kit_label_set(sub, line);

	uint64_t have = 0, total = 0;
	bool loading = s.show && pod_downloading(e->id, &have, &total);
	const char *glyph = !s.show || loading ? NULL : e->played ? ICON_CHECK : e->downloaded ? NULL : ICON_DOWNLOAD_SIMPLE;
	bool timed = s.show && !loading && !glyph && e->downloaded;
	if (timed && e->pos_ms > 0 && e->duration_ms > e->pos_ms) {
		char mins[96];
		podhold_minutes(mins, sizeof mins, e->duration_ms - e->pos_ms);
		/* TR: %s is a time such as "12 min" or "1 h 5 min": "12 min left". */
		snprintf(left, sizeof left, tr("%s left"), mins);
	} else if (timed) {
		snprintf(left, sizeof left, "%s", len);
	}
	if (glyph) kit_label_set(icon, glyph);
	if (timed) kit_label_set(time_l, left);
	set_shown(icon, glyph != NULL);
	set_shown(time_l, timed);
	set_shown(ring, loading);
	if (loading) bind_ring(ring, have, total);
	else lv_anim_delete(ring, spin);
	int32_t rw = lv_obj_get_width(row); /* less than 480 beside the fast-scroll bar */
	int32_t w = (rw > 0 ? rw : 480) - 2 * KIT_MARGIN - (!s.show ? 0 : GAP + (timed ? STATE_W : ICON_W));
	if (lv_obj_get_style_width(title, 0) != w) {
		lv_obj_set_width(title, w);
		lv_obj_set_width(sub, w);
	}
}

/* The fast-scroll bar's bubble: the top row's episode's published date. */
static void on_label(void *ud, size_t row, char *buf, size_t cap) {
	(void)ud;
	if (row < s.n) fmt_date(buf, cap, s.eps[row].published);
}

static const ep_t *row_episode(lv_event_t *e) {
	size_t i = vlist_index_of(lv_event_get_current_target(e));
	return i < s.n ? &s.eps[i] : NULL;
}

/* Downloading: cancelled; downloaded: played; else its download starts. A preview's: nothing to download yet. */
static void on_tap(lv_event_t *e) {
	const ep_t *ep = row_episode(e);
	if (!ep) return;
	if (!s.show) {
		ui_toast(tr("Subscribe to download"));
		return;
	}
	const ui_actions_t *a = ui_actions();
	if (pod_downloading(ep->id, NULL, NULL)) pod_cancel(ep->id);
	else if (ep->downloaded && a && a->play_episode) a->play_episode(ep->id);
	else if (!ep->downloaded) pod_download(ep->id);
	vlist_rebind(s.list);
}

static void reread(void);
static bool bind_header(void);
static void gone(void);

/* A choice in an episode's sheet: that episode read again (gone, of a show kept for its downloads: all of them), or
 * the page left when the show went with its last download. */
static void held(int64_t id) {
	if (!bind_header()) gone();
	else if (reload_episode(id)) vlist_rebind(s.list);
	else reread();
}

static void on_hold(lv_event_t *e) {
	const ep_t *ep = row_episode(e);
	if (ep && s.show) podhold_episode(ep->id, held);
}

static lv_obj_t *make_row(void *ud, lv_obj_t *parent) {
	(void)ud;
	lv_obj_t *r = lv_obj_create(parent);
	lv_obj_remove_style_all(r);
	style_press_only(r, ROLE_SURFACE);
	lv_obj_remove_flag(r, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(r, LV_OBJ_FLAG_CLICKABLE);
	int32_t body = lv_font_get_line_height(type_body), line = lv_font_get_line_height(type_secondary);
	int32_t y = (KIT_ROW_H - body - line) / 2, w = 480 - 2 * KIT_MARGIN - GAP - ICON_W;
	lv_obj_set_pos(kit_label(r, type_body, ROLE_TEXT, w), KIT_MARGIN, y);
	lv_obj_set_pos(kit_label(r, type_secondary, ROLE_TEXT_DIM, w), KIT_MARGIN, y + body);
	lv_obj_t *t = kit_label(r, type_secondary, ROLE_TEXT_DIM, STATE_W);
	lv_obj_set_style_text_align(t, LV_TEXT_ALIGN_RIGHT, 0);
	lv_obj_align(t, LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
	lv_obj_t *icon = kit_icon(r, &icons_r24, ICON_DOWNLOAD_SIMPLE, ROLE_ACCENT);
	lv_obj_align(icon, LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
	lv_obj_t *ring = lv_arc_create(r);
	lv_obj_remove_style_all(ring);
	lv_obj_remove_flag(ring, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_size(ring, RING, RING);
	lv_obj_align(ring, LV_ALIGN_RIGHT_MID, -KIT_MARGIN - (ICON_W - RING) / 2, 0);
	for (int part = 0; part < 2; part++) {
		lv_style_selector_t sel = part ? LV_PART_INDICATOR : LV_PART_MAIN;
		lv_obj_set_style_arc_width(ring, RING_W, sel);
		lv_obj_set_style_arc_opa(ring, LV_OPA_COVER, sel);
		lv_obj_set_style_arc_rounded(ring, true, sel);
		style_apply(ring, PROP_ARC, part ? ROLE_ACCENT : ROLE_PRESSED, sel);
	}
	lv_arc_set_bg_angles(ring, 0, 360);
	lv_arc_set_range(ring, 0, 1000);
	lv_arc_set_rotation(ring, 270);
	lv_obj_add_flag(ring, LV_OBJ_FLAG_HIDDEN);
	rows_line(r, KIT_MARGIN);
	lv_obj_add_event_cb(r, on_tap, LV_EVENT_SHORT_CLICKED, NULL); /* not after a hold */
	lv_obj_add_event_cb(r, on_hold, LV_EVENT_LONG_PRESSED, NULL);
	if (s.nrows < ROWS_MAX) s.rows[s.nrows++] = r;
	return r;
}

/* ---- the header and the page --------------------------------------------------------------------------------- */

static void bind_art(void) {
	lib_album_t a;
	memset(&a, 0, sizeof a);
	snprintf(a.cover, sizeof a.cover, "%s", s.cover);
	rows_art_bind(s.art, &a);
}

static void set_header(const char *title, const char *author, const char *cover) {
	if (strcmp(nav_header_title(s.header), title) != 0) rows_header_title(s.header, title);
	if (strcmp(s.title_text, title) != 0) { /* (not at each download tick) */
		snprintf(s.title_text, sizeof s.title_text, "%s", title);
		lv_label_set_text(s.title, title);
	}
	if (strcmp(s.author_text, author) != 0) {
		snprintf(s.author_text, sizeof s.author_text, "%s", author);
		lv_label_set_text(s.author, author);
	}
	if (strcmp(s.cover, cover) != 0) {
		snprintf(s.cover, sizeof s.cover, "%s", cover);
		bind_art();
	}
}

/* The preview's title, author and cover: its read's, else (none, or it went on as a subscribe's) the search
 * result's. */
static void bind_preview_header(void) {
	pod_preview_t v;
	if (pod_preview_get(s.feed, &v) != POD_PREVIEW_NONE) {
		set_header(v.title, v.author, v.cover_key);
		return;
	}
	const pod_result_t *r;
	size_t n = pod_results(&r);
	for (size_t i = 0; i < n; i++)
		if (strcmp(r[i].feed, s.feed) == 0) {
			set_header(r[i].title, r[i].author, r[i].cover_key);
			return;
		}
	set_header("", "", "");
}

/* The show's title, author and cover from user.db, and whether it is subscribed (the preview's as it has them); false
 * when it is gone. */
static bool bind_header(void) {
	if (!s.show) {
		bind_preview_header();
		return true;
	}
	userdata_t *ud = ui_userdata();
	ud_show_t sh;
	if (!ud || !userdata_show_get(ud, s.show, &sh)) return false;
	set_header(sh.title, sh.author, sh.cover_key);
	s.subscribed = sh.subscribed;
	snprintf(s.show_feed, sizeof s.show_feed, "%s", sh.feed);
	return true;
}

/* Whether the bar shows Subscribed: a show subscribed to (else a preview, or a show kept for its downloads). */
static bool followed(void) {
	return s.show && s.subscribed;
}

/* Whether the page's Subscribe runs (its feed read to be followed). */
static bool subscribing(void) {
	return !followed() && pod_subscribing(s.show ? s.show_feed : s.feed);
}

/* The bar and the preview's body: Subscribed for a show followed (a tap: the unsubscribe sheet), else Subscribe
 * unless its subscribe runs; a ring while a preview's feed is read. */
static void sync_preview(void) {
	bool on = subscribing();
	lv_label_set_text(s.subscribe_label, followed() ? tr("Subscribed") : tr("Subscribe"));
	set_shown(s.subscribe, followed() || !on);
	spinner_set_page(s.spinner, !s.show && (on || s.preview == POD_PREVIEW_LOADING), HEAD_H);
	nav_header_set_right(s.header, SUBSCRIBE_W);
}

/* Everything read again. */
static void reread(void) {
	bind_header();
	load();
	vlist_set_count(s.list, s.n);
	vlist_rebind(s.list);
	sync_preview();
}

/* The preview's show is followed now: the page is its own (the same place in the history: Back goes to Search). */
static void subscribed(int64_t id) {
	s.show = id;
	pod_preview_drop();
	reread();
}

/* The preview: its show followed (the page becomes its own), its read ended, or its subscribe. user.db is looked in
 * only when a show may have come (not at a download's tick). */
static void preview_changed(void) {
	int64_t id;
	unsigned version = pod_results_version();
	bool looked = version != s.version;
	s.version = version;
	if (looked && pod_show_of(s.feed, &id)) subscribed(id);
	else if (pod_preview_get(s.feed, NULL) != s.preview) reread();
	else sync_preview();
}

static void on_subscribe(lv_event_t *e) {
	if (followed()) { /* Subscribed: the way to unsubscribe in sight (the header's hold too) */
		podhold_show(s.show, gone, lv_event_get_current_target_obj(e));
		return;
	}
	if (s.show) { /* kept for its downloads: followed again (its feed read) */
		pod_subscribe(s.show_feed);
		sync_preview();
		return;
	}
	pod_subscribe(s.feed);
	preview_changed(); /* added at once from what the preview read, or that read goes on as the subscribe's */
}

/* The podcasts changed. When the show is gone (its last download deleted, or unsubscribed with none), the page goes
 * back. When it was subscribed or unsubscribed, or a check or an import (or a subscribe) has ended (episodes may have
 * come or gone), every episode is read again; else an episode whose download began or ended is read again alone, and
 * only the rows of the episodes downloading (their rings) and of those whose download began or ended are bound
 * again. */
static void pod_changed(void) {
	if (!visible()) return;
	if (!s.show) {
		preview_changed();
		return;
	}
	bool was = s.subscribed, was_subscribing = lv_obj_has_flag(s.subscribe, LV_OBJ_FLAG_HIDDEN);
	if (!bind_header()) {
		gone();
		return;
	}
	pod_busy_t b = pod_busy(NULL, NULL);
	bool ended = b != s.busy && (s.busy == POD_CHECKING || s.busy == POD_IMPORTING);
	s.busy = b;
	if (ended || was != s.subscribed) {
		reread();
		return;
	}
	if (subscribing() != was_subscribing) sync_preview();
	bool all = false;
	for (size_t k = 0; k < s.n; k++) {
		bool on = pod_downloading(s.eps[k].id, NULL, NULL);
		if (on == s.eps[k].loading) continue;
		bool was = s.eps[k].loading;
		if (!reload_episode(s.eps[k].id)) all = true;
		s.eps[k].loading = on;
		if (!was) continue; /* begun: its row is bound below, with the ring */
		for (size_t r = 0; r < s.nrows; r++) /* ended: its row once more, without */
			if (!lv_obj_has_flag(s.rows[r], LV_OBJ_FLAG_HIDDEN) && vlist_index_of(s.rows[r]) == k)
				bind_row(NULL, s.rows[r], k);
	}
	if (all) {
		reread();
		return;
	}
	for (size_t r = 0; r < s.nrows; r++) {
		size_t k = vlist_index_of(s.rows[r]);
		if (!lv_obj_has_flag(s.rows[r], LV_OBJ_FLAG_HIDDEN) && k < s.n && s.eps[k].loading) bind_row(NULL, s.rows[r], k);
	}
}

static void gone(void) {
	if (nav_current_id() == SCR_SHOW) nav_back();
}

static void on_head_hold(lv_event_t *e) {
	(void)e;
	if (followed()) podhold_show(s.show, gone, NULL); /* (one kept for its downloads has Subscribe in the bar) */
}

static void show(intptr_t arg, int32_t scroll_y) {
	s.show = (int64_t)arg;
	s.version = pod_results_version();
	int64_t id;
	if (!s.show && pod_show_of(s.feed, &id)) s.show = id; /* the preview's show, subscribed to since */
	else if (!s.show) pod_preview(s.feed);
	snprintf(s.cover, sizeof s.cover, "?"); /* no key: the art is bound for whatever the show has, none too */
	snprintf(s.title_text, sizeof s.title_text, "\x01"); /* the labels set for this show, whatever they held */
	snprintf(s.author_text, sizeof s.author_text, "\x01");
	reread();
	vlist_scroll_to(s.list, scroll_y);
}

static int32_t scroll_y(void) {
	return vlist_scroll_y(s.list);
}

static void hide(void) {
	if (!s.show) pod_preview_drop(); /* read again if the page comes back */
	lv_anim_delete(NULL, spin); /* no ring goes round unseen */
	spinner_set(s.spinner, false, 0);
	free(s.eps); /* read again when shown */
	s.eps = NULL;
	s.n = 0;
	vlist_set_count(s.list, 0);
}

static void now_playing_changed(void) {
	if (visible()) vlist_rebind(s.list);
}

static void art_ready(void) {
	bind_art();
}

/* A place was saved, or an episode marked: the episode loaded is read again (its time, its tick); one marked from
 * its sheet is read again by held(). */
static void book_saved(void) {
	if (!visible() || !s.show) return;
	for (size_t i = 0; i < s.n; i++)
		if (podhold_loaded(s.eps[i].id)) {
			if (reload_episode(s.eps[i].id)) vlist_rebind(s.list);
			return;
		}
}

static void appearance_changed(void) {
	if (s.show || s.feed[0]) bind_art(); /* the cover's corners were blended into the old page colour */
}

static bool available(intptr_t arg, const char *state) {
	(void)state;
	if (!arg) return ui_userdata() && s.feed[0]; /* the preview */
	return ui_userdata() && userdata_show_get(ui_userdata(), (int64_t)arg, NULL);
}

static lv_obj_t *make_head(lv_obj_t *parent) {
	lv_obj_t *h = lv_obj_create(parent);
	lv_obj_remove_style_all(h);
	lv_obj_set_size(h, 480, HEAD_H);
	lv_obj_remove_flag(h, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(h, LV_OBJ_FLAG_CLICKABLE); /* for the hold only: no pressed colour, as a tap does nothing */
	lv_obj_add_event_cb(h, on_head_hold, LV_EVENT_LONG_PRESSED, NULL);
	s.art = rows_art_create(h, COVER_THUMB);
	rows_art_set_shown(s.art, COVER);
	lv_obj_set_pos(s.art, KIT_MARGIN, COVER_Y);
	int32_t head = lv_font_get_line_height(type_headline), line = lv_font_get_line_height(type_secondary);
	int32_t y = COVER_Y + (COVER - head - line) / 2;
	s.title = kit_label(h, type_headline, ROLE_TEXT, HEAD_TEXT_W);
	lv_obj_set_pos(s.title, HEAD_TEXT_X, y);
	s.author = kit_label(h, type_secondary, ROLE_TEXT_DIM, HEAD_TEXT_W);
	lv_obj_set_pos(s.author, HEAD_TEXT_X, y + head);
	return h;
}

void show_page_create(void) {
	lv_obj_t *root = nav_make_root();
	s.scr = (nav_screen_t){
		.root = root,
		.show = show,
		.scroll_y = scroll_y,
		.now_playing_changed = now_playing_changed,
		.art_ready = art_ready,
		.book_saved = book_saved,
		.hide = hide,
		.available = available,
	};
	s.header = nav_header(root, "", true);
	nav_header_set_large_title(s.header, true); /* the header's title stands for it until it scrolls away */
	lv_obj_t *body = rows_body(root);
	s.list = vlist_create(body, KIT_ROW_H, HEAD_H, make_row, bind_row, NULL);
	vlist_set_fastscroll(s.list, on_label, NULL);
	vlist_set_fastscroll_over(s.list, make_head(vlist_header(s.list))); /* no button: under the column, the bar's */
	nav_header_track(s.header, vlist_scroller(s.list));
	s.spinner = spinner_create_page(body);
	/* Subscribe (the preview's): accent text in the bar's right end, as Library's Search. */
	s.subscribe = lv_obj_create(s.header);
	lv_obj_remove_style_all(s.subscribe);
	lv_obj_set_size(s.subscribe, SUBSCRIBE_W, KIT_TOPBAR_H);
	lv_obj_set_pos(s.subscribe, 480 - SUBSCRIBE_W, 0);
	lv_obj_set_style_radius(s.subscribe, KIT_R_BUTTON, 0);
	style_apply(s.subscribe, PROP_BG, ROLE_SURFACE, LV_STATE_PRESSED);
	lv_obj_remove_flag(s.subscribe, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(s.subscribe, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);
	lv_obj_add_event_cb(s.subscribe, on_subscribe, LV_EVENT_CLICKED, NULL);
	lv_obj_t *label = s.subscribe_label = lv_label_create(s.subscribe);
	style_text(label, type_label, ROLE_HEADER); /* as the back label */
	lv_label_set_text(label, tr("Subscribe"));
	lv_obj_align(label, LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0); /* its end in line with the bar's other text */
	pod_listen(pod_changed);
	style_listen(appearance_changed);
	nav_register(SCR_SHOW, &s.scr);
}

void show_page_preview(const char *feed) {
	snprintf(s.feed, sizeof s.feed, "%s", feed ? feed : "");
	nav_go(SCR_SHOW, 0);
}
