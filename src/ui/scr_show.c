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
#include "src/ui/mosaic.h"
#include "src/ui/nav.h"
#include "src/ui/pagebg.h"
#include "src/ui/podhold.h"
#include "src/ui/rows.h"
#include "src/ui/spinner.h"
#include "src/ui/style.h"
#include "src/ui/theme.h"
#include "src/ui/thumbs.h"
#include "src/ui/ui.h"
#include "src/ui/vlist.h"

/* The list's header is the other detail pages' (mosaic.h's lined one): the cover, beside it the title, the author and
 * the counts, then the buttons and the hairline. */
#define HEAD_H MOSAIC_LINED_H
#define COVER MOSAIC_SIZE
#define FADE_Y (PAGEBG_LIST_Y + MOSAIC_LINED_LINE_Y) /* the header reach's backdrop fades out at the header's hairline */
#define WIDE_W (480 - 2 * KIT_MARGIN) /* the main button alone: a preview's Subscribe */
#define BUTTON_GAP (MOSAIC_BUTTON2_X - KIT_MARGIN - MOSAIC_BUTTON_W)
/* The main button beside the subscription's circle, as a Spotify album's Play beside its save circle. */
#define SUBSCRIBE_X (480 - KIT_MARGIN - KIT_BUTTON_H)
#define PLAY_W (SUBSCRIBE_X - BUTTON_GAP - KIT_MARGIN)
#define ICON_W 32       /* the right-hand icon or ring */
#define RING 28
#define RING_W 3
#define GAP 16          /* between the text and the state */
#define BAR_H 4         /* an episode begun: how far, under its line */
#define BAR_GAP 2
#define STATUS_PAD 20   /* above and below the status line, for the finger */
#define ROWS_MAX 24     /* the vlist's pool, at most (ceil(view / row) + 2) */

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
enum { CH_TITLE, CH_SUB, CH_ICON, CH_RING, CH_LINE, CH_BAR };

static struct {
	nav_screen_t scr;
	lv_obj_t *header;
	vlist_t *list;
	lv_obj_t *art, *title, *author, *summary, *line;
	lv_obj_t *play;      /* the header's main button: the newest episode, or Subscribe where there is none to play */
	lv_obj_t *subscribe; /* the subscription's circle beside it: a plus, or a tick once subscribed */
	int64_t play_when_ready; /* the newest episode, downloading after a tap on Play: played when it is down; 0 none */
	lv_obj_t *status;  /* in the episodes' place: there are none, or the feed could not be read (a tap: again) */
	lv_obj_t *spinner; /* while the feed is read and there is nothing to show yet */
	lv_obj_t *turning; /* the ring going round, in the row of a download whose size is not known (one: downloads run one
	                    * at a time) */
	int64_t turn_id;   /* its episode; 0 none */
	pagebg_view_t bg;  /* the backdrop, from the cover */
	uint32_t behind;   /* the rows' backdrop colour (rows_set_over_backdrop): the whole page's average, else 0 */
	char bg_key[17];   /* the cover bg_color is of */
	uint32_t bg_color; /* its colour, 0 until it has been read */
	int64_t show;      /* 0: the preview of feed, a show not followed */
	char feed[1024];
	bool subscribed;   /* the show's, as last read (false: kept for its downloads, and the button is Subscribe) */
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
	if (on == lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) lv_obj_set_flag(o, LV_OBJ_FLAG_HIDDEN, !on);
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

/* The download whose ring goes round: the one that runs, while its size is not known; before any has begun, the
 * newest asked for. The others wait with an empty ring. */
static void find_turning(void) {
	int64_t first = 0;
	s.turn_id = 0;
	for (size_t i = 0; s.show && i < s.n; i++) {
		uint64_t have, total;
		if (!pod_downloading(s.eps[i].id, &have, &total)) continue;
		if (have || total) {
			s.turn_id = total ? 0 : s.eps[i].id;
			first = 0;
			break;
		}
		if (!first) first = s.eps[i].id;
	}
	if (first) s.turn_id = first;
	if (!s.turn_id) spinner_set(s.turning, false, 0);
}

/* The row's ring: the fraction downloaded when the size is known, the one going round, or an empty one. */
static void bind_ring(lv_obj_t *row, int64_t id, bool loading, uint64_t have, uint64_t total) {
	bool turns = loading && !total && id == s.turn_id;
	lv_obj_t *ring = lv_obj_get_child(row, CH_RING);
	set_shown(ring, loading && !turns);
	if (loading && !turns) lv_arc_set_value(ring, total ? (int32_t)((have < total ? have : total) * 1000 / total) : 0);
	if (turns) {
		if (lv_obj_get_parent(s.turning) != row) lv_obj_set_parent(s.turning, row);
		spinner_set(s.turning, true, 0);
	} else if (lv_obj_get_parent(s.turning) == row) {
		spinner_set(s.turning, false, 0);
	}
}

static void set_width(lv_obj_t *o, int32_t w) {
	if (lv_obj_get_style_width(o, 0) != w) lv_obj_set_width(o, w);
}

static void set_y(lv_obj_t *o, int32_t y) {
	if (lv_obj_get_style_y(o, 0) != y) lv_obj_set_y(o, y);
}

/* What the right end says of an episode that is not downloading: loaded, played, there to play, or to download. */
static void bind_icon(lv_obj_t *icon, const ep_t *e) {
	bool loaded = podhold_loaded(e->id), play = !loaded && !e->played && e->downloaded;
	/* One stroke for all of them (the play outlined, as the download is): only the one loaded is filled, in the
	 * accent. Ready to play is the text colour; to download and played are dim. */
	const lv_font_t *font = loaded ? &icons_f24 : &icons_r24;
	if (lv_obj_get_style_text_font(icon, 0) != font) lv_obj_set_style_text_font(icon, font, 0);
	kit_label_set(icon, loaded ? ICON_CHART_BAR : e->played ? ICON_CHECK : play ? ICON_PLAY : ICON_DOWNLOAD_SIMPLE);
	style_apply(icon, PROP_TEXT, loaded ? ROLE_ACCENT : play ? ROLE_TEXT : ROLE_TEXT_DIM, 0);
}

/* The title and its line ("12 Oct · 54 min", or "12 Oct · 23 min left" over a bar once begun), then the state at the
 * right: the ring while it downloads, else bind_icon's. A preview's episode has no state. */
static void bind_row(void *ud, lv_obj_t *row, size_t index) {
	(void)ud;
	rows_set_over_backdrop(row, s.behind);
	lv_obj_t *title = lv_obj_get_child(row, CH_TITLE), *sub = lv_obj_get_child(row, CH_SUB);
	lv_obj_t *icon = lv_obj_get_child(row, CH_ICON), *bar = lv_obj_get_child(row, CH_BAR);
	if (index >= s.n) {
		kit_label_set(title, "");
		kit_label_set(sub, "");
		set_shown(icon, false);
		set_shown(bar, false);
		bind_ring(row, 0, false, 0, 0);
		return;
	}
	const ep_t *e = &s.eps[index];
	bool begun = s.show && !e->played && e->pos_ms > 0 && e->duration_ms > e->pos_ms;
	char date[64], len[96], left[128], line[256];
	podhold_date(date, sizeof date, e->published, (int64_t)time(NULL));
	podhold_minutes(len, sizeof len, begun ? e->duration_ms - e->pos_ms : e->duration_ms);
	/* TR: %s is a time such as "12 min" or "1 h 5 min": "12 min left". */
	if (begun) snprintf(left, sizeof left, tr("%s left"), len);
	else snprintf(left, sizeof left, "%s", len);
	snprintf(line, sizeof line, left[0] ? "%s \xc2\xb7 %s" : "%s", date, left);
	kit_label_set(title, e->title);
	/* Playing: the accent. Not downloaded is not greyed: it plays too, once down; the icon at the right says so. */
	role_t role = s.show && podhold_loaded(e->id) ? ROLE_ACCENT : ROLE_TEXT;
	style_text(title, NULL, role);
	kit_label_set(sub, line);

	uint64_t have = 0, total = 0;
	bool loading = s.show && pod_downloading(e->id, &have, &total);
	bind_ring(row, e->id, loading, have, total);
	set_shown(icon, s.show && !loading);
	if (s.show && !loading) bind_icon(icon, e);
	set_shown(bar, begun);
	if (begun) rows_bar_set(bar, e->pos_ms, e->duration_ms);
	int32_t body = lv_font_get_line_height(type_body), cap = lv_font_get_line_height(type_secondary);
	int32_t y = (KIT_ROW_H - body - cap - (begun ? BAR_GAP + BAR_H : 0)) / 2;
	set_y(title, y);
	set_y(sub, y + body);
	set_y(bar, y + body + cap + BAR_GAP);
	int32_t rw = lv_obj_get_width(row); /* less than 480 beside the fast-scroll bar */
	int32_t w = (rw > 0 ? rw : 480) - 2 * KIT_MARGIN - (s.show ? GAP + ICON_W : 0);
	set_width(title, w);
	set_width(sub, w);
	set_width(bar, w);
}

/* The fast-scroll bar's bubble: the top row's episode's published date. */
static void on_label(void *ud, size_t row, char *buf, size_t cap) {
	(void)ud;
	if (row < s.n) fmt_date(buf, cap, s.eps[row].published);
}

static void sync_page(void);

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
	s.play_when_ready = 0; /* a row's tap is the person's say now, over the header's Play */
	if (pod_downloading(ep->id, NULL, NULL)) pod_cancel(ep->id);
	else if (ep->downloaded && a && a->play_episode) a->play_episode(ep->id);
	else if (!ep->downloaded) pod_download(ep->id);
	find_turning();
	vlist_rebind(s.list);
	sync_page();
}

static void reread(void);
static bool bind_header(void);
static void gone(void);

/* A choice in an episode's sheet: that episode read again (gone, of a show kept for its downloads: all of them), or
 * the page left when the show went with its last download. */
static void held(int64_t id) {
	if (!bind_header()) gone();
	else if (!reload_episode(id)) reread();
	else {
		vlist_rebind(s.list);
		sync_page();
	}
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
	int32_t w = 480 - 2 * KIT_MARGIN - GAP - ICON_W;
	lv_obj_set_x(kit_label(r, type_body, ROLE_TEXT, w), KIT_MARGIN); /* a bind sets the rest */
	lv_obj_set_x(kit_label(r, type_secondary, ROLE_TEXT_DIM, w), KIT_MARGIN);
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
	lv_obj_set_height(rows_bar_create(r, KIT_MARGIN, 0, w), BAR_H);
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

/* The colour of the cover, which comes with its pixels: they are read now if the file is there, so that the page has
 * its backdrop in its first frame. False while the cover is not known (on its way, or there is none). */
static bool cover_known(void) {
	if (strcmp(s.bg_key, s.cover) != 0) {
		snprintf(s.bg_key, sizeof s.bg_key, "%s", s.cover);
		s.bg_color = 0;
	}
	if (!s.cover[0]) return false;
	if (!s.bg_color) s.bg_color = thumbs_color(s.cover);
	if (!s.bg_color && !thumbs_cached(s.cover, COVER) && !thumbs_failed(s.cover, COVER)) {
		uint16_t *px = malloc(COVER * COVER * sizeof *px);
		if (px && thumbs_load_now(s.cover, COVER, px)) s.bg_color = thumbs_color(s.cover);
		free(px);
	}
	return s.bg_color || thumbs_cached(s.cover, COVER);
}

/* The cover and the backdrop from it, with what changes over it, as on the album and artist pages: the clear bar, the
 * cover's corners and, over the whole page, the rows and the header's hairline. Cheap when nothing changed. */
static void refresh_bg(void) {
	const char *key = cover_known() ? s.cover : ""; /* first: it reads bg_color */
	bool over = pagebg_view_bind(&s.bg, key, s.bg_color, FADE_Y, vlist_scroll_y(s.list));
	uint32_t behind = pagebg_view_behind(&s.bg);
	nav_header_set_clear(s.header, over);
	rows_art_set_bg_rgb(s.art, s.bg.mean);
	bind_art();
	rows_art_round_over(s.art, s.bg.px, PAGEBG_W, PAGEBG_H, KIT_MARGIN, PAGEBG_LIST_Y + MOSAIC_TOP);
	rows_line_over(s.line, behind != 0);
	set_shown(s.line, !pagebg_view_edge(&s.bg)); /* the colour's edge is the header's end */
	if (behind != s.behind) {
		s.behind = behind;
		vlist_rebind(s.list);
	}
}

static void on_scroll(lv_event_t *e) {
	(void)e;
	pagebg_view_scroll(&s.bg, vlist_scroll_y(s.list));
}

static void swipe_cancelled(void) {
	if (visible()) refresh_bg();
}

static void set_header(const char *title, const char *author, const char *cover) {
	if (strcmp(nav_header_title(s.header), title) != 0) rows_header_title(s.header, title);
	if (strcmp(s.title_text, title) != 0 || strcmp(s.author_text, author) != 0) { /* (not at each download tick) */
		snprintf(s.title_text, sizeof s.title_text, "%s", title);
		snprintf(s.author_text, sizeof s.author_text, "%s", author);
		int32_t y = mosaic_header_name(s.title, s.author, title);
		nav_header_set_large_title_at(s.header, MOSAIC_TOP + lv_obj_get_style_height(s.title, 0)); /* scrolled away */
		lv_label_set_text(s.author, author);
		lv_obj_set_y(s.summary, author[0] ? y + lv_font_get_line_height(type_secondary) + 4 : y);
	}
	snprintf(s.cover, sizeof s.cover, "%s", cover); /* refresh_bg shows it */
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

/* Whether the button is Subscribed: a show subscribed to (else a preview, or a show kept for its downloads). */
static bool followed(void) {
	return s.show && s.subscribed;
}

/* Whether the page's Subscribe runs (its feed read to be followed). */
static bool subscribing(void) {
	return !followed() && pod_subscribing(s.show ? s.show_feed : s.feed);
}

/* Whether a header button takes a tap: one that does not is at half strength. */
static void set_enabled(lv_obj_t *b, bool on) {
	if (on == lv_obj_has_flag(b, LV_OBJ_FLAG_CLICKABLE)) return; /* (not drawn again at each download tick) */
	lv_obj_set_flag(b, LV_OBJ_FLAG_CLICKABLE, on);
	lv_obj_set_style_opa(b, on ? LV_OPA_COVER : LV_OPA_50, 0);
}

/* The main button's look: filled (the accent) or plain (surface), its icon (NULL: none) and its text. */
static void set_main(bool filled, const char *glyph, const char *text) {
	lv_obj_t *icon = lv_obj_get_child(s.play, 0);
	style_pressable(s.play, filled ? ROLE_CTL_FILL : ROLE_SURFACE, filled ? ROLE_CTL_PRESSED : ROLE_PRESSED);
	for (int i = 0; i < 2; i++)
		style_apply(lv_obj_get_child(s.play, i), PROP_TEXT, filled ? ROLE_ON_CTL : ROLE_TEXT, 0);
	set_shown(icon, glyph != NULL);
	if (glyph) {
		const lv_font_t *font = strcmp(glyph, ICON_PLAY) == 0 ? &icons_f24 : &icons_r24; /* as kit_button picks */
		if (lv_obj_get_style_text_font(icon, 0) != font) lv_obj_set_style_text_font(icon, font, 0);
		kit_label_set(icon, glyph);
	}
	kit_label_set(kit_button_label(s.play), text);
}

/* Whether the main button is Subscribe (a preview, or a show with no episode to play), not Play. */
static bool main_subscribes(void) {
	return !s.show || !s.n;
}

/* The header. With an episode to play, the main button plays the newest one (the first row), whatever older
 * downloads there are: not downloaded, a tap downloads it and plays it when it is down, and meanwhile the button
 * counts the download. The circle beside it is the subscription. With none, the main button is the subscription. */
static void sync_buttons(void) {
	bool on = followed(), busy = subscribing();
	bool sub = main_subscribes();
	set_shown(s.subscribe, !sub);
	lv_obj_set_x(s.play, KIT_MARGIN);
	set_width(s.play, sub ? WIDE_W : PLAY_W);
	if (sub) {
		set_main(!on, on ? ICON_CHECK : ICON_PLUS, on ? tr("Subscribed") : tr("Subscribe"));
		set_enabled(s.play, !busy);
	} else {
		const ep_t *ep = &s.eps[0];
		uint64_t have = 0, total = 0;
		char text[96];
		if (pod_downloading(ep->id, &have, &total)) {
			/* TR: The newest episode of a podcast, coming down before it plays; %d is how far, 0 to 100. */
			if (total) snprintf(text, sizeof text, tr("Downloading %d%%"), (int)((have < total ? have : total) * 100 / total));
			else snprintf(text, sizeof text, "%s", tr("Downloading"));
			set_main(true, NULL, text);
		} else {
			/* TR: Short actions for the newest episode of a podcast (downloaded first when it is not). */
			set_main(true, ICON_PLAY, ep->played ? tr("Replay latest") : ep->downloaded && ep->pos_ms > 0 ?
				tr("Resume latest") : tr("Play latest"));
		}
		set_enabled(s.play, true);
		lv_obj_t *icon = lv_obj_get_child(s.subscribe, 0);
		const lv_font_t *font = on ? &icons_f44 : &icons_r44;
		if (lv_obj_get_style_text_font(icon, 0) != font) lv_obj_set_style_text_font(icon, font, 0);
		kit_label_set(icon, on ? ICON_CHECK_CIRCLE : ICON_PLUS_CIRCLE);
		style_apply(icon, PROP_TEXT, on ? ROLE_ACCENT : ROLE_TEXT, 0);
		set_enabled(s.subscribe, !busy);
	}
}

/* "12 episodes · 3 downloaded" (a preview's: the episodes alone); empty until there are any. */
static void sync_summary(void) {
	char text[128] = "";
	size_t dl = 0;
	for (size_t i = 0; i < s.n; i++) dl += s.eps[i].downloaded;
	if (s.n) snprintf(text, sizeof text, trn("%zu episode", "%zu episodes", (long)s.n), s.n);
	if (dl) {
		size_t k = strlen(text);
		k += (size_t)snprintf(text + k, sizeof text - k, " \xc2\xb7 ");
		snprintf(text + k, sizeof text - k, trn("%zu downloaded", "%zu downloaded", (long)dl), dl);
	}
	kit_label_set(s.summary, text);
}

/* In the episodes' place while there are none: a ring while the feed is read, else why, and a tap reads it again. */
static void sync_status(void) {
	bool reading = subscribing() || (s.show ? !s.n && s.busy == POD_CHECKING : s.preview == POD_PREVIEW_LOADING);
	spinner_set_page(s.spinner, reading && (!s.show || !s.n), HEAD_H);
	const char *text = NULL;
	if (reading || s.n) text = NULL;
	else if (!s.show && s.preview == POD_PREVIEW_FAILED) text = tr("Couldn't load. Tap to retry");
	/* TR: A podcast whose feed lists no episodes. */
	else if (s.show || s.preview == POD_PREVIEW_READY) text = tr("No episodes yet. Tap to check again");
	set_shown(s.status, text != NULL);
	if (!text) return;
	kit_label_set(s.status, text);
	lv_obj_update_layout(s.status);
	int32_t bottom = kit_content_bottom() - KIT_STATUS_H - KIT_TOPBAR_H;
	lv_obj_set_pos(s.status, KIT_MARGIN, HEAD_H + (bottom - HEAD_H - lv_obj_get_height(s.status)) / 2);
}

/* What the page says besides its rows, after the episodes or what runs changed. */
static void sync_page(void) {
	sync_buttons();
	sync_summary();
	sync_status();
}

/* The status line's tap: the preview's feed read again, or the shows checked. */
static void on_status(lv_event_t *e) {
	(void)e;
	if (s.show) {
		if (followed()) pod_refresh();
		else pod_subscribe(s.show_feed);
		s.busy = pod_busy(NULL, NULL);
	} else {
		if (s.preview == POD_PREVIEW_READY) pod_preview_drop(); /* read, and empty: else it is kept */
		pod_preview(s.feed);
		s.preview = pod_preview_get(s.feed, NULL);
	}
	sync_page();
}

/* Everything read again. */
static void reread(void) {
	bind_header();
	load();
	find_turning();
	vlist_set_count(s.list, s.n);
	vlist_rebind(s.list);
	sync_page();
	refresh_bg();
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
	else {
		bind_header();
		sync_page();
		refresh_bg(); /* its cover may have come */
	}
}

static void on_subscribe(lv_event_t *e) {
	(void)e;
	if (followed()) { /* Subscribed: the way to unsubscribe in sight (the header's hold too) */
		podhold_show(s.show, gone, NULL);
		return;
	}
	if (s.show) { /* kept for its downloads: followed again (its feed read) */
		pod_subscribe(s.show_feed);
		sync_page();
		return;
	}
	pod_subscribe(s.feed);
	preview_changed(); /* added at once from what the preview read, or that read goes on as the subscribe's */
}

/* Play: the newest episode played, or, not downloaded, downloaded and then played (pod_changed); a tap while it
 * downloads (begun from its row) plays it when it is down too. Subscribe: on_subscribe's. */
static void on_play(lv_event_t *e) {
	if (main_subscribes()) {
		on_subscribe(e);
		return;
	}
	const ui_actions_t *a = ui_actions();
	const ep_t *ep = &s.eps[0];
	if (pod_downloading(ep->id, NULL, NULL)) s.play_when_ready = ep->id;
	else if (!ep->downloaded) s.play_when_ready = pod_download(ep->id) ? ep->id : 0;
	else if (a && a->play_episode) {
		s.play_when_ready = 0;
		a->play_episode(ep->id);
	}
	find_turning();
	vlist_rebind(s.list);
	sync_page();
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
	bool was = s.subscribed;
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
	find_turning();
	bool all = false;
	int64_t start = 0; /* the episode Play waited for, down now */
	for (size_t k = 0; k < s.n; k++) {
		bool on = pod_downloading(s.eps[k].id, NULL, NULL);
		if (on == s.eps[k].loading) continue;
		bool was = s.eps[k].loading;
		if (!reload_episode(s.eps[k].id)) all = true;
		s.eps[k].loading = on;
		if (!was) continue; /* begun: its row is bound below, with the ring */
		if (s.eps[k].id == s.play_when_ready) { /* ended: down (played below), or failed or cancelled (forgotten) */
			if (s.eps[k].downloaded) start = s.play_when_ready;
			s.play_when_ready = 0;
		}
		for (size_t r = 0; r < s.nrows; r++) /* ended: its row once more, without */
			if (!lv_obj_has_flag(s.rows[r], LV_OBJ_FLAG_HIDDEN) && vlist_index_of(s.rows[r]) == k)
				bind_row(NULL, s.rows[r], k);
	}
	if (all) reread();
	else {
		for (size_t r = 0; r < s.nrows; r++) {
			size_t k = vlist_index_of(s.rows[r]);
			if (!lv_obj_has_flag(s.rows[r], LV_OBJ_FLAG_HIDDEN) && k < s.n && s.eps[k].loading)
				bind_row(NULL, s.rows[r], k);
		}
		sync_page();
		refresh_bg(); /* the show's cover may have come */
	}
	const ui_actions_t *a = ui_actions();
	if (start && a && a->play_episode) a->play_episode(start); /* last: it may open Now Playing */
}

static void gone(void) {
	if (nav_current_id() == SCR_SHOW) nav_back();
}

static void on_head_hold(lv_event_t *e) {
	(void)e;
	if (followed()) podhold_show(s.show, gone, NULL); /* (one kept for its downloads has Subscribe) */
}

static void show(intptr_t arg, int32_t scroll_y) {
	s.show = (int64_t)arg;
	s.version = pod_results_version();
	int64_t id;
	if (!s.show && pod_show_of(s.feed, &id)) s.show = id; /* the preview's show, subscribed to since */
	else if (!s.show) pod_preview(s.feed);
	snprintf(s.title_text, sizeof s.title_text, "\x01"); /* the labels set for this show, whatever they held */
	snprintf(s.author_text, sizeof s.author_text, "\x01");
	reread();
	vlist_scroll_to(s.list, scroll_y);
	refresh_bg();
}

static int32_t scroll_y(void) {
	return vlist_scroll_y(s.list);
}

static void hide(void) {
	if (!s.show) pod_preview_drop(); /* read again if the page comes back */
	s.play_when_ready = 0; /* left: the download goes on, but nothing starts playing out of sight */
	spinner_set(s.turning, false, 0); /* no ring goes round unseen */
	spinner_set(s.spinner, false, 0);
	pagebg_view_hide(&s.bg);
	free(s.eps); /* read again when shown */
	s.eps = NULL;
	s.n = 0;
	vlist_set_count(s.list, 0);
}

static void now_playing_changed(void) {
	if (visible()) vlist_rebind(s.list);
}

static void art_ready(void) {
	if (visible()) refresh_bg(); /* and the cover */
}

/* A place was saved, or an episode marked: the episode loaded is read again (its time, its tick); one marked from
 * its sheet is read again by held(). */
static void book_saved(void) {
	if (!visible() || !s.show) return;
	for (size_t i = 0; i < s.n; i++)
		if (podhold_loaded(s.eps[i].id)) {
			if (reload_episode(s.eps[i].id)) vlist_rebind(s.list);
			sync_page(); /* the latest episode may now resume or replay */
			return;
		}
}

/* The backdrop is painted again, and the cover's corners into it. */
static void appearance_changed(void) {
	if (visible()) refresh_bg();
}

static bool available(intptr_t arg, const char *state) {
	(void)state;
	if (!arg) return ui_userdata() && s.feed[0]; /* the preview */
	return ui_userdata() && userdata_show_get(ui_userdata(), (int64_t)arg, NULL);
}

/* The cover and the text beside it, a part that takes the hold; the buttons and the hairline are the header's own. */
static lv_obj_t *make_head(lv_obj_t *parent) {
	lv_obj_t *h = lv_obj_create(parent);
	lv_obj_remove_style_all(h);
	lv_obj_set_size(h, 480, MOSAIC_TOP + COVER);
	lv_obj_remove_flag(h, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(h, LV_OBJ_FLAG_CLICKABLE); /* for the hold only: no pressed colour, as a tap does nothing */
	lv_obj_add_event_cb(h, on_head_hold, LV_EVENT_LONG_PRESSED, NULL);
	s.art = rows_art_create(h, COVER);
	lv_obj_set_pos(s.art, KIT_MARGIN, MOSAIC_TOP);
	s.title = mosaic_header_label(h, type_title, ROLE_TEXT, MOSAIC_TOP, 2);
	s.author = mosaic_header_label(h, type_secondary, ROLE_TEXT_DIM, MOSAIC_TOP, 1);
	s.summary = mosaic_header_label(h, type_caption, ROLE_TEXT_DIM, MOSAIC_TOP, 1);
	return h;
}

/* The main button (sync_buttons sets its look and text), its text cut where a language's is too long for it. */
static lv_obj_t *make_main(lv_obj_t *parent) {
	lv_obj_t *b = kit_button(parent, KIT_BUTTON_PRIMARY, ICON_PLAY, "", KIT_MARGIN, MOSAIC_LINED_BUTTONS_Y, PLAY_W,
		on_play, NULL);
	lv_obj_t *l = kit_button_label(b);
	lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
	lv_obj_set_style_max_width(l, PLAY_W - 24 - 34, 0); /* the padding, and the icon with its gap */
	lv_obj_set_height(l, lv_font_get_line_height(type_button));
	return b;
}

/* The subscription's circle: a bare icon, as a Spotify album's save; a press dims it. */
static lv_obj_t *make_circle(lv_obj_t *parent) {
	lv_obj_t *b = kit_icon_button_sized(parent, ICON_PLUS_CIRCLE, SUBSCRIBE_X, MOSAIC_LINED_BUTTONS_Y, KIT_BUTTON_H,
		on_subscribe, NULL);
	lv_obj_set_style_bg_opa(b, LV_OPA_TRANSP, LV_STATE_PRESSED);
	lv_obj_set_style_opa(b, LV_OPA_60, LV_STATE_PRESSED);
	style_text(lv_obj_get_child(b, 0), &icons_r44, ROLE_TEXT);
	return b;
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
		.swipe_cancelled = swipe_cancelled,
		.backdrop = true,
	};
	s.header = nav_header(root, "", true);
	nav_header_set_large_title(s.header, true); /* the header's title stands for it until it scrolls away */
	lv_obj_t *body = rows_body(root);
	s.list = vlist_create(body, KIT_ROW_H, HEAD_H, make_row, bind_row, NULL);
	vlist_set_fastscroll(s.list, on_label, NULL);
	lv_obj_t *h = vlist_header(s.list);
	vlist_set_fastscroll_over(s.list, make_head(h)); /* no button: under the column, the bar's */
	s.play = make_main(h);
	s.subscribe = make_circle(h);
	s.line = kit_hairline(h, KIT_MARGIN, MOSAIC_LINED_LINE_Y, 480 - 2 * KIT_MARGIN, ROLE_SEP);
	nav_header_track(s.header, vlist_scroller(s.list));
	lv_obj_add_event_cb(vlist_scroller(s.list), on_scroll, LV_EVENT_SCROLL, NULL);
	s.spinner = spinner_create_page(body);
	s.turning = spinner_create(body, RING, RING_W, ROLE_ACCENT); /* a row takes it (bind_ring) */
	lv_obj_align(s.turning, LV_ALIGN_RIGHT_MID, -KIT_MARGIN - (ICON_W - RING) / 2, 0);
	lv_obj_t *l = s.status = lv_label_create(body);
	style_text(l, type_body, ROLE_TEXT_DIM);
	lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
	lv_obj_set_width(l, 480 - 2 * KIT_MARGIN);
	lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_set_style_pad_ver(l, STATUS_PAD, 0);
	lv_obj_add_flag(l, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);
	lv_obj_add_event_cb(l, on_status, LV_EVENT_CLICKED, NULL);
	pagebg_view_create(&s.bg, root); /* behind the bar and the list */
	pod_listen(pod_changed);
	style_listen(appearance_changed);
	nav_register(SCR_SHOW, &s.scr);
}

void show_page_preview(const char *feed) {
	snprintf(s.feed, sizeof s.feed, "%s", feed ? feed : "");
	nav_go(SCR_SHOW, 0);
}
