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
#include "src/ui/pagehdr.h"
#include "src/ui/podhold.h"
#include "src/ui/rows.h"
#include "src/ui/spinner.h"
#include "src/ui/style.h"
#include "src/ui/theme.h"
#include "src/ui/thumbs.h"
#include "src/ui/ui.h"
#include "src/ui/vlist.h"

/* The list's header is the other detail pages' (pagehdr.h): the cover, beside it the title, the author and the counts,
 * then the buttons and the hairline. */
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
	pagehdr_t hdr;     /* the cover (a one-cover mosaic), the title and the hairline */
	lv_obj_t *author, *summary;
	lv_obj_t *play;      /* the header's main button: Resume, the newest episode's, or Subscribe */
	lv_obj_t *subscribe; /* the subscription in the bar: a tick, or a plus beside a Resume (else Subscribe is play) */
	int64_t play_when_ready; /* the newest episode, downloading after a tap on Play latest: played once down; 0 none */
	ep_t resume;         /* the episode Resume plays, the show's begun last (id 0: none) */
	lv_obj_t *status;  /* in the episodes' place: there are none, or the feed could not be read (a tap: again) */
	lv_obj_t *spinner; /* while the feed is read and there is nothing to show yet */
	lv_obj_t *turning; /* the ring going round, in the row of a download whose size is not known (one: downloads run one
	                    * at a time) */
	int64_t turn_id;   /* its episode; 0 none */
	pagebg_view_t bg;  /* the backdrop, from the cover */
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

/* The episode to resume: downloaded, begun and not played, the one of the show heard last. */
static void find_resume(void) {
	userdata_t *ud = ui_userdata();
	ud_episode_t v;
	s.resume.id = 0;
	if (s.show && ud && userdata_show_continue(ud, s.show, &v)) copy_episode(&s.resume, &v);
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
	find_resume();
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
	find_resume(); /* it may be this one now, or no longer */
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
	/* Ready to play is the text colour; to download and played are dim; the one loaded is the accent. (The play is
	 * filled: the regular icon font has none.) */
	const lv_font_t *font = loaded || play ? &icons_f24 : &icons_r24;
	if (lv_obj_get_style_text_font(icon, 0) != font) lv_obj_set_style_text_font(icon, font, 0);
	kit_label_set(icon, loaded ? ICON_CHART_BAR : e->played ? ICON_CHECK : play ? ICON_PLAY : ICON_DOWNLOAD_SIMPLE);
	style_apply(icon, PROP_TEXT, loaded ? ROLE_ACCENT : play ? ROLE_TEXT : ROLE_TEXT_DIM, 0);
}

/* "23 min left" of an episode begun; "" when its length is not known. */
static void time_left(char *out, size_t cap, const ep_t *e) {
	fmt_left(out, cap, e->duration_ms > e->pos_ms ? e->duration_ms - e->pos_ms : 0);
}

/* The title and its line ("12 Oct · 54 min", or "12 Oct · 23 min left" over a bar once begun), then the state at the
 * right: the ring while it downloads, else bind_icon's. A preview's episode has no state. */
static void bind_row(void *ud, lv_obj_t *row, size_t index) {
	(void)ud;
	rows_set_over_backdrop(row, s.hdr.behind);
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
	char date[64], left[128], line[256];
	podhold_date(date, sizeof date, e->published, (int64_t)time(NULL));
	if (begun) time_left(left, sizeof left, e);
	else fmt_minutes(left, sizeof left, e->duration_ms);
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
	s.play_when_ready = 0; /* a row's tap is the person's say now, over the header's Play latest */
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

/* The cover alone, as a one-album mosaic (none: the flat square). */
static void bind_art(void) {
	lib_album_t a;
	memset(&a, 0, sizeof a);
	snprintf(a.cover, sizeof a.cover, "%s", s.cover);
	mosaic_bind(s.hdr.art, &a, s.cover[0] ? 1 : 0);
}

/* The cover and the backdrop from it, with what changes over it (pagehdr_over_*). Without the cover's file (on its
 * way, or there is none) the page is plain. Cheap when nothing changed. */
static void refresh_bg(void) {
	const char *key = pagehdr_cover_known(&s.hdr, s.cover) ? s.cover : ""; /* first: it reads the colour */
	bool over = pagebg_view_bind(&s.bg, key, s.hdr.color, PAGEHDR_FADE_Y, vlist_scroll_y(s.list));
	pagehdr_over_begin(&s.hdr, &s.bg, over);
	bind_art();
	pagehdr_over_end(&s.hdr, &s.bg, true);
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
		int32_t y = pagehdr_set_name(&s.hdr, title, s.author);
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

/* The main button's icon (NULL: none) and its text. */
static void set_main(const char *glyph, const char *text) {
	lv_obj_t *icon = lv_obj_get_child(s.play, 0);
	set_shown(icon, glyph != NULL);
	if (glyph) {
		bool solid = strcmp(glyph, ICON_PLAY) == 0 || strcmp(glyph, ICON_PAUSE) == 0; /* in the filled font alone */
		const lv_font_t *font = solid ? &icons_f24 : &icons_r24;
		if (lv_obj_get_style_text_font(icon, 0) != font) lv_obj_set_style_text_font(icon, font, 0);
		kit_label_set(icon, glyph);
	}
	kit_label_set(kit_button_label(s.play), text);
}

/* The episode the main button plays: the one begun last, wherever it is in the list, else a subscribed show's newest
 * (the first row); NULL where the button is Subscribe. */
static const ep_t *main_episode(void) {
	if (s.resume.id) return &s.resume;
	return followed() && s.n ? &s.eps[0] : NULL;
}

/* The main button for ep: Pause while it plays, as the Continue card's; Resume; or the newest, which counts its
 * download while that runs. */
static void sync_main(const ep_t *ep) {
	uint64_t have = 0, total = 0;
	char text[256];
	if (podhold_loaded(ep->id) && ui_is_playing()) {
		set_main(ICON_PAUSE, tr("Pause"));
	} else if (ep == &s.resume) {
		char left[128];
		time_left(left, sizeof left, ep);
		/* TR: A podcast show's button for the episode begun, the time left after it: "Resume · 23 min left". */
		snprintf(text, sizeof text, left[0] ? "%s \xc2\xb7 %s" : "%s", tr("Resume"), left);
		set_main(ICON_PLAY, text);
	} else if (pod_downloading(ep->id, &have, &total)) {
		/* TR: The newest episode of a podcast, coming down before it plays; %d is how far, 0 to 100. */
		if (total) snprintf(text, sizeof text, tr("Downloading %d%%"), (int)((have < total ? have : total) * 100 / total));
		else snprintf(text, sizeof text, "%s", tr("Downloading"));
		set_main(NULL, text);
	} else {
		/* TR: Short actions for the newest episode of a podcast (downloaded first when it is not). */
		set_main(ICON_PLAY, ep->played ? tr("Replay latest") : tr("Play latest"));
	}
}

/* The header: the main button (main_episode's, else Subscribe), and the subscription in the bar wherever that button
 * is not Subscribe. A subscribed show with no episodes has no main button. */
static void sync_buttons(void) {
	bool on = followed(), busy = subscribing();
	const ep_t *ep = main_episode();
	bool bar = on || ep;
	set_shown(s.subscribe, bar);
	if (bar) {
		lv_obj_t *icon = lv_obj_get_child(s.subscribe, 0);
		const lv_font_t *font = on ? &icons_f32 : &icons_r32;
		if (lv_obj_get_style_text_font(icon, 0) != font) lv_obj_set_style_text_font(icon, font, 0);
		kit_label_set(icon, on ? ICON_CHECK_CIRCLE : ICON_PLUS_CIRCLE);
		set_enabled(s.subscribe, !busy);
	}
	set_shown(s.play, ep || !on);
	if (ep) sync_main(ep);
	else set_main(ICON_PLUS, tr("Subscribe"));
	set_enabled(s.play, ep || !busy);
	pagehdr_place_buttons(s.play, NULL);
}

/* "12 episodes · 3 downloaded" (a preview's: the episodes alone); empty until there are any. */
static void sync_summary(void) {
	char text[128] = "";
	size_t dl = 0;
	for (size_t i = 0; i < s.n; i++) dl += s.eps[i].downloaded;
	if (s.n) fmt_episodes(text, sizeof text, s.n);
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
	spinner_set_page(s.spinner, reading && (!s.show || !s.n), PAGEHDR_H);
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
	lv_obj_set_pos(s.status, KIT_MARGIN, PAGEHDR_H + (bottom - PAGEHDR_H - lv_obj_get_height(s.status)) / 2);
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
	if (followed()) { /* the tick: the way to unsubscribe in sight (the header's hold too) */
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

/* The main button. Its episode loaded already plays or pauses; downloaded, it plays from its place; else (the newest)
 * it is downloaded and then played (play_ready), as is one that a row's tap began to download. Else Subscribe. */
static void on_play(lv_event_t *e) {
	const ui_actions_t *a = ui_actions();
	const ep_t *ep = main_episode();
	if (!ep) {
		on_subscribe(e);
		return;
	}
	int64_t id = ep->id;
	s.play_when_ready = 0;
	if (podhold_loaded(id)) {
		if (a && a->playpause) a->playpause();
	} else if (ep->downloaded) {
		if (a && a->play_episode) a->play_episode(id);
	} else {
		if (pod_downloading(id, NULL, NULL) || pod_download(id)) s.play_when_ready = id;
		find_turning();
		vlist_rebind(s.list);
		sync_page();
	}
}

/* The episode that Play latest waited for has ended its download: down, it plays; failed or cancelled, it is
 * forgotten. */
static void play_ready(void) {
	int64_t id = s.play_when_ready;
	if (!id || pod_downloading(id, NULL, NULL)) return;
	s.play_when_ready = 0;
	userdata_t *ud = ui_userdata();
	const ui_actions_t *a = ui_actions();
	ud_episode_t v;
	if (ud && a && a->play_episode && userdata_episode_get(ud, id, &v) && v.file[0]) a->play_episode(id);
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
		play_ready();
		return;
	}
	find_turning();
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
	play_ready(); /* last: it may open Now Playing */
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
	if (!visible()) return;
	vlist_rebind(s.list);
	sync_buttons(); /* Play or Pause */
}

static void art_ready(void) {
	if (visible()) refresh_bg(); /* and the cover */
}

/* A place was saved, or an episode marked: the episode loaded is read again (its time, its tick), and which one Resume
 * plays; one marked from its sheet is read again by held(). */
static void book_saved(void) {
	if (!visible() || !s.show) return;
	find_resume();
	for (size_t i = 0; i < s.n; i++)
		if (podhold_loaded(s.eps[i].id)) {
			if (reload_episode(s.eps[i].id)) vlist_rebind(s.list);
			break;
		}
	sync_page();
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

/* Under the cover and the text beside it (which take no press), the part that takes the header's hold: no pressed
 * colour, as a tap does nothing. Also where the fast-scroll bar stays out of. */
static lv_obj_t *make_hold_area(lv_obj_t *box) {
	lv_obj_t *a = lv_obj_create(box);
	lv_obj_remove_style_all(a);
	lv_obj_set_size(a, 480, MOSAIC_TOP + PAGEHDR_ART);
	lv_obj_remove_flag(a, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(a, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(a, on_head_hold, LV_EVENT_LONG_PRESSED, NULL);
	lv_obj_move_to_index(a, 0); /* behind the cover and the text */
	return a;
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
		.play_state_changed = now_playing_changed, /* the main button is Pause while its episode plays */
		.backdrop = true,
	};
	s.header = nav_header(root, "", true);
	lv_obj_t *body = rows_body(root);
	s.list = vlist_create(body, KIT_ROW_H, PAGEHDR_H, make_row, bind_row, NULL);
	vlist_set_fastscroll(s.list, on_label, NULL);
	pagehdr_create(&s.hdr, s.header, s.list);
	s.author = pagehdr_label(&s.hdr, type_secondary, ROLE_TEXT_DIM, 1);
	s.summary = pagehdr_label(&s.hdr, type_caption, ROLE_TEXT_DIM, 2); /* "12 episodes · 3 downloaded" may wrap */
	lv_label_set_long_mode(s.summary, LV_LABEL_LONG_MODE_WRAP);
	vlist_set_fastscroll_over(s.list, make_hold_area(s.hdr.box)); /* no button: under the column, the bar's */
	s.play = pagehdr_button(&s.hdr, KIT_BUTTON_PRIMARY, ICON_PLAY, "", on_play, NULL);
	s.subscribe = kit_icon_button(s.header, ICON_PLUS_CIRCLE, 480 - KIT_BAR_TARGET, (KIT_TOPBAR_H - KIT_BAR_TARGET) / 2,
		on_subscribe, NULL);
	nav_header_set_right(s.header, KIT_BAR_TARGET);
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
