#include "src/ui/cpwidgets.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "src/core/bgprio.h"
#include "src/core/lang.h"
#include "src/app/listen.h"
#include "src/engine/playqueue.h" /* repeat_t */
#include "src/library/library.h"
#include "src/library/userdata.h"
#include "src/ui/bookload.h"
#include "src/ui/bookprog.h"
#include "src/ui/cpanel.h"
#include "src/ui/cpkit.h"
#include "src/ui/cplogic.h"
#include "src/ui/fmt.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/nav.h"
#include "src/ui/nighttint.h"
#include "src/ui/nowplaying.h"
#include "src/ui/nplogic.h"
#include "src/ui/scr_album.h"
#include "src/ui/scr_history.h"
#include "src/ui/scr_queue.h"
#include "src/ui/theme.h"
#include "src/ui/thumbs.h"
#include "src/ui/trackmeta.h"

#define RW CP_WIDGET_FULL_W
#define RH CP_WIDGET_BLOCK /* a row's block: its caption's top to its content's foot, centred in the row's cell */
#define INK_LIFT 3 /* the block that much over the cell's middle: the caption's letters start 5 px into its line */
#define IN 4            /* the text's x in a row: 28 from the screen's edge, as the bottom row's date */
#define CAP_Y 0         /* the caption's top: the block's */
#define ROW_Y 32        /* the content's band, under the caption, to the row's foot: each row's content centred in it */
#define BAND_H (RH - ROW_Y)
#define TEXT_TOP (ROW_Y - 4)      /* a headline over a bar: its caps from ROW_Y + 4 */
#define NONE_Y (ROW_Y + 18)       /* a row's one line of type_np_secondary, centred in the band */
#define COVER 64        /* up next's, a book's, an episode's: a stored thumbnail size, as RECENT_COVER, so never scaled */
#define COVER_R 10
#define TEXT_X (IN + COVER + 16)
#define LEVEL_W 190     /* a battery's level bar */
#define LEVEL_H 8
#define LEVEL_Y (ROW_Y + 52) /* under a TEXT_TOP headline: the pair centred in the band */
#define BT_X 228        /* the headphones' half */
#define RECENT_N 5
#define RECENT_COVER 64
#define RECENT_PITCH 90 /* five across the row's text width */
#define CHIP_H 48
#define DAYS 7
#define DAY_W 16
#define DAY_PITCH 26
#define DAY_X (RW - IN - DAYS * DAY_PITCH + (DAY_PITCH - DAY_W))
#define DAY_BOTTOM (ROW_Y + 38) /* the letters under, their baseline with the today line's */
#define DAY_MAX 34
#define LETTERS_Y (DAY_BOTTOM + 2)
#define COVERS 18       /* up next, a book, an episode and five in each album strip */
#define SLEEP_TICK_MS 15000

/* The album strips: five covers a row. */
enum { STRIP_RECENT, STRIP_ADDED, STRIP_MOST, STRIPS };

/* A cover: the size px thumb of key copied, or a blank square while there is none (or it is not cached yet:
 * thumbs_copy queues it and cpwidgets_art_ready comes). */
typedef struct {
	lv_obj_t *img, *blank;
	lv_image_dsc_t dsc;
	uint16_t *px;
	int32_t size;
	char key[17];
	bool have;
} cover_t;

typedef struct {
	bool valid;
	library_t *lib;
	int64_t main_ver, user_ver;
	lib_album_t album[RECENT_N];
	size_t n;
} strip_cache_t;

typedef struct {
	pthread_t thread;
	library_t *reader;
	library_t *src_lib;
	int64_t main_ver, user_ver;
	unsigned mask; /* bits for STRIP_RECENT / STRIP_MOST */
	lib_album_t album[STRIPS][RECENT_N];
	size_t n[STRIPS];
	atomic_bool done;
} strip_job_t;

static struct {
	bool visible;
	cover_t cover[COVERS];
	int ncovers;
	lv_timer_t *tick; /* the sleep timer's minutes while its row shows */
	strip_cache_t strip_cache[STRIPS]; /* survives cpwidgets_clear() across look rebuilds */
	strip_job_t *strip_job;
	lv_timer_t *strip_poll;
	struct {
		lv_obj_t *row, *glyph, *pct, *fill, *bt, *bt_pct, *bt_fill;
	} bat;
	struct {
		lv_obj_t *row, *title, *line;
		cover_t *cover;
	} next;
	struct {
		lv_obj_t *row, *total, *today, *bar[DAYS];
	} listen;
	struct {
		lv_obj_t *row, *none, *slot[RECENT_N];
		cover_t *cover[RECENT_N];
		lib_album_t album[RECENT_N]; /* id 0: none */
	} strip[STRIPS];
	struct {
		lv_obj_t *row, *none, *title, *line, *track, *fill;
		cover_t *cover;
		char key[512]; /* the book shown, "" none */
	} book;
	struct {
		lv_obj_t *row, *caption, *off;
	} sleep;
	struct {
		lv_obj_t *row, *glyph, *title, *line;
		bool bt; /* the sound goes over Bluetooth: a tap opens its page */
	} out;
	struct {
		lv_obj_t *row, *caption, *none, *chips;
	} fav;
	struct {
		lv_obj_t *row, *caption, *none, *title, *line;
		cover_t *cover;
		int64_t id; /* the episode shown, 0 none */
	} ep;
	struct {
		lv_obj_t *row, *free, *of, *track, *fill;
	} store;
	/* As the panel last heard. */
	int bat_pct;
	bool bat_charging;
	bool np_loaded, np_playing, np_book;
	bool np_episode; /* the book queue is a podcast show's ("pod:<id>") */
	char np_key[17];    /* the playing one's cover (a book's chapters share it) */
	char book_key[512]; /* the book queue's key, "" music */
	size_t np_chapter, np_chapters;
	int repeat;
	char path[512], codec[8];
	uint32_t rate;
	uint8_t bits;
	bool dsd, dop;
} w = {.bat_pct = -1};

/* ---- pieces ------------------------------------------------------------------- */

/* One line of text, cut with "...". */
static lv_obj_t *line_label(lv_obj_t *parent, const lv_font_t *f, int32_t x, int32_t y, int32_t width, lv_opa_t opa) {
	lv_obj_t *l = kit_label(parent, f, ROLE_TEXT, width);
	lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
	lv_obj_set_height(l, lv_font_get_line_height(f));
	ink(l, ROLE_WHITE, opa);
	lv_obj_set_pos(l, x, y);
	return l;
}

/* A row: a cell h tall, the hairline across its top, and in it the block (returned), centred, with the caption at its
 * top (*caption, when not NULL, to change it). */
static lv_obj_t *row_at(lv_obj_t *parent, int32_t x, int32_t y, int32_t h, const char *text, lv_obj_t **caption) {
	lv_obj_t *cell = box(parent, x, y, RW, h);
	white_bg(box(cell, IN, 0, RW - 2 * IN, 1), OPA_HAIR);
	lv_obj_t *c = box(cell, 0, (h - RH) / 2 - INK_LIFT, RW, RH);
	lv_obj_t *l = line_label(c, type_caption, IN, CAP_Y, RW - 2 * IN, OPA_NAME);
	lv_label_set_text(l, text); /* the caller translates */
	if (caption) *caption = l;
	return c;
}

/* The row (or a part of it) a tap acts on, faintly lit while pressed. */
static void tappable(lv_obj_t *o, lv_event_cb_t cb, void *ud) {
	lv_obj_add_flag(o, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(o, cb, LV_EVENT_CLICKED, ud);
	lv_obj_set_style_radius(o, 16, 0);
	white_bg(o, LV_OPA_TRANSP);
	lv_obj_set_style_bg_opa(o, OPA_PCT(8), LV_STATE_PRESSED);
}

/* A chip: a pill of the toggles' white with its label, its value in the event's user data. */
static lv_obj_t *chip(lv_obj_t *parent, const char *text, lv_event_cb_t cb, intptr_t v) {
	lv_obj_t *c = lv_obj_create(parent);
	lv_obj_remove_style_all(c);
	lv_obj_remove_flag(c, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(c, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_size(c, LV_SIZE_CONTENT, CHIP_H);
	lv_obj_set_style_radius(c, CHIP_H / 2, 0);
	lv_obj_set_style_pad_hor(c, 18, 0);
	white_bg(c, OPA_OFF);
	lv_obj_set_style_bg_opa(c, cp_opa(OPA_OFF_DOWN), LV_STATE_PRESSED);
	lv_obj_add_event_cb(c, cb, LV_EVENT_CLICKED, (void *)v);
	lv_obj_t *l = kit_label(c, type_np_headline, ROLE_TEXT, LV_SIZE_CONTENT);
	ink(l, ROLE_WHITE, LV_OPA_COVER);
	lv_label_set_text(l, text);
	lv_obj_center(l);
	return c;
}

static lv_obj_t *chip_row(lv_obj_t *row) {
	lv_obj_t *r = box(row, IN, ROW_Y + (BAND_H - CHIP_H) / 2, RW - 2 * IN, CHIP_H);
	lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
	lv_obj_set_style_pad_column(r, 10, 0);
	return r;
}

/* A level bar: the track and the fill (pct of it, its narrowest a circle). */
static lv_obj_t *level_bar(lv_obj_t *c, int32_t x, int32_t y, int32_t width, lv_obj_t **fill) {
	lv_obj_t *t = box(c, x, y, width, LEVEL_H);
	lv_obj_set_style_radius(t, LEVEL_H / 2, 0);
	white_bg(t, OPA_OFF);
	*fill = box(t, 0, 0, LEVEL_H, LEVEL_H);
	lv_obj_set_style_radius(*fill, LEVEL_H / 2, 0);
	white_bg(*fill, OPA_ON);
	return t;
}

static void level_set(lv_obj_t *fill, int32_t width, int pct) {
	int32_t fw = pct <= 0 ? 0 : (int32_t)pct * width / 100;
	lv_obj_set_width(fill, fw < LEVEL_H ? LEVEL_H : fw > width ? width : fw);
	lv_obj_set_flag(fill, LV_OBJ_FLAG_HIDDEN, pct < 0);
}

static cover_t *cover_make(lv_obj_t *parent, int32_t x, int32_t y, int32_t size) {
	if (w.ncovers >= COVERS) return NULL;
	cover_t *c = &w.cover[w.ncovers];
	memset(c, 0, sizeof *c);
	c->px = malloc((size_t)size * size * sizeof *c->px);
	if (!c->px) return NULL;
	w.ncovers++;
	c->size = size;
	c->blank = box(parent, x, y, size, size);
	lv_obj_set_style_radius(c->blank, COVER_R, 0);
	white_bg(c->blank, OPA_OFF);
	c->dsc = (lv_image_dsc_t){.header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565, .w = (uint32_t)size,
		.h = (uint32_t)size, .stride = (uint32_t)size * 2}, .data_size = (uint32_t)size * size * 2, .data = (const uint8_t *)c->px};
	c->img = lv_image_create(parent);
	lv_obj_set_pos(c->img, x, y);
	lv_obj_set_style_radius(c->img, COVER_R, 0);
	lv_obj_add_flag(c->img, LV_OBJ_FLAG_HIDDEN);
	lv_obj_remove_flag(c->img, LV_OBJ_FLAG_CLICKABLE);
	return c;
}

static void cover_shown(cover_t *c) {
	if (!c) return;
	if (c->key[0] && !c->have && thumbs_copy(c->key, c->size, c->px)) {
		nighttint_buf(c->px, c->size, c->size, c->size);
		c->have = true;
		lv_image_cache_drop(&c->dsc);
		lv_image_set_src(c->img, &c->dsc);
		lv_obj_invalidate(c->img);
	}
	bool shown = c->key[0] && c->have;
	lv_obj_set_flag(c->img, LV_OBJ_FLAG_HIDDEN, !shown);
	lv_obj_set_flag(c->blank, LV_OBJ_FLAG_HIDDEN, shown);
}

static void cover_want(cover_t *c, const char *key) {
	if (!c) return;
	if (strcmp(key ? key : "", c->key) != 0) {
		snprintf(c->key, sizeof c->key, "%s", key ? key : "");
		c->have = false;
	}
	cover_shown(c);
}

/* A row with nothing to show: its line (none) in place of the cover and the text. */
static void empty_row(cover_t *c, lv_obj_t *title, lv_obj_t *line, lv_obj_t *none, bool empty) {
	if (c) {
		if (empty) {
			lv_obj_add_flag(c->img, LV_OBJ_FLAG_HIDDEN);
			lv_obj_add_flag(c->blank, LV_OBJ_FLAG_HIDDEN);
		} else cover_shown(c);
	}
	lv_obj_set_flag(title, LV_OBJ_FLAG_HIDDEN, empty);
	lv_obj_set_flag(line, LV_OBJ_FLAG_HIDDEN, empty);
	lv_obj_set_flag(none, LV_OBJ_FLAG_HIDDEN, !empty);
}

static const char *base_name(const char *path) {
	const char *s = strrchr(path, '/');
	return s ? s + 1 : path;
}

/* A tap that leaves the panel for a page: the panel closes at once, so the page is not under it. */
static void leave(void) {
	cpanel_close_now();
}

/* A tap that opens a page: as leave, and Now Playing with its Queue closes at once too, so the page shows rather
 * than opening under it (cpanel.c's go_page). */
static void leave_for_page(void) {
	leave();
	if (nowplaying_is_open()) {
		queue_page_close_now();
		nowplaying_close_now();
	}
}

/* ---- Battery ------------------------------------------------------------------ */

static const char *battery_glyph(int pct, bool charging) {
	if (charging) return ICON_BATTERY_CHARGING;
	if (pct < 0) return ICON_BATTERY_MEDIUM; /* not known yet: no level, not an empty one */
	return pct >= 90 ? ICON_BATTERY_FULL : pct >= 60 ? ICON_BATTERY_HIGH : pct >= 35 ? ICON_BATTERY_MEDIUM
		: pct >= 10 ? ICON_BATTERY_LOW : ICON_BATTERY_EMPTY;
}

static void battery_shown(void) {
	if (!w.bat.row) return;
	char t[16];
	kit_label_set(w.bat.glyph, battery_glyph(w.bat_pct, w.bat_charging));
	if (w.bat_pct >= 0) snprintf(t, sizeof t, "%d%%", w.bat_pct > 100 ? 100 : w.bat_pct);
	else snprintf(t, sizeof t, "–");
	kit_label_set(w.bat.pct, t);
	level_set(w.bat.fill, LEVEL_W, w.bat_pct);
	const ui_actions_t *a = ui_actions();
	static ui_bt_device_t devs[8];
	size_t n = a && a->bt_devices ? a->bt_devices(devs, 8) : 0;
	int bt = -1;
	for (size_t i = 0; i < n && bt < 0; i++)
		if (devs[i].connected && devs[i].battery >= 0) bt = devs[i].battery > 100 ? 100 : devs[i].battery;
	lv_obj_set_flag(w.bat.bt, LV_OBJ_FLAG_HIDDEN, bt < 0);
	if (bt >= 0) {
		snprintf(t, sizeof t, "%d%%", bt);
		kit_label_set(w.bat.bt_pct, t);
		level_set(w.bat.bt_fill, RW - IN - BT_X, bt);
	}
}

/* A glyph and a percentage in a row at x (r28 holds the levels and the headphones). */
static void level_text(lv_obj_t *parent, int32_t x, int32_t width, const char *glyph, lv_obj_t **g, lv_obj_t **pct) {
	lv_obj_t *row = box(parent, x - 2, TEXT_TOP, width, lv_font_get_line_height(type_headline));
	lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_column(row, 8, 0);
	*g = kit_icon(row, &icons_r28, glyph, ROLE_TEXT);
	ink(*g, ROLE_WHITE, LV_OPA_COVER);
	*pct = kit_label(row, type_headline, ROLE_TEXT, LV_SIZE_CONTENT);
	ink(*pct, ROLE_WHITE, LV_OPA_COVER);
}

static void make_battery(lv_obj_t *c) {
	w.bat.row = c;
	level_text(c, IN, BT_X - IN - 8, ICON_BATTERY_FULL, &w.bat.glyph, &w.bat.pct);
	level_bar(c, IN, LEVEL_Y, LEVEL_W, &w.bat.fill);
	int32_t bw = RW - IN - BT_X;
	w.bat.bt = box(c, 0, 0, RW, RH); /* the headphones' half, hidden without a report */
	lv_obj_t *g;
	level_text(w.bat.bt, BT_X, bw, ICON_HEADPHONES, &g, &w.bat.bt_pct);
	level_bar(w.bat.bt, BT_X, LEVEL_Y, bw, &w.bat.bt_fill);
}

/* ---- Up next ------------------------------------------------------------------ */

/* What the engine plays after this one (np_up_next, as the lock screen finds it): its cover, title and artist; in a
 * book the next chapter. "End of queue" (or "End of book") when there is none, and under Repeat one. An episode's show
 * queue is music's here: the next episode, its show under it. */
static void upnext_shown(void) {
	if (!w.next.row) return;
	const ui_actions_t *a = ui_actions();
	char title[192] = "", line[192] = "", key[17] = "", shown[192];
	if (w.np_book && !w.np_episode) {
		ui_chapter_t ch;
		if (w.np_chapter + 1 < w.np_chapters && a && a->book_chapter_get && a->book_chapter_get(w.np_chapter + 1, &ch)) {
			snprintf(line, sizeof line, tr("Chapter %zu"), w.np_chapter + 2);
			snprintf(title, sizeof title, "%s", ch.title[0] ? fmt_shown_name(ch.title, shown, sizeof shown) : line);
			if (!ch.title[0]) line[0] = '\0';
			snprintf(key, sizeof key, "%s", w.np_key); /* the book's cover */
		} else {
			snprintf(title, sizeof title, "%s", tr("End of book"));
		}
	} else if (a && a->queue_count && a->queue_current && a->queue_path) {
		size_t pos = w.repeat == REPEAT_ONE ? SIZE_MAX : np_up_next(a->queue_current(), a->queue_count(), w.repeat);
		const char *path = pos == SIZE_MAX ? NULL : a->queue_path(pos);
		lib_track_t t;
		if (!path) snprintf(title, sizeof title, "%s", tr("End of queue"));
		else {
			if (ui_track_meta(path, &t)) {
				snprintf(title, sizeof title, "%s", t.title);
				snprintf(line, sizeof line, "%s", fmt_shown_name(t.artist, shown, sizeof shown));
			} else snprintf(title, sizeof title, "%s", base_name(path));
			ui_cover_key(path, NULL, key, sizeof key);
		}
	} else {
		snprintf(title, sizeof title, "%s", tr("End of queue"));
	}
	kit_label_set(w.next.title, title);
	kit_label_set(w.next.line, line);
	cover_want(w.next.cover, key);
}

/* A tap opens the Queue, over Now Playing. */
static void on_upnext(lv_event_t *e) {
	(void)e;
	if (!w.np_loaded) return;
	leave();
	nowplaying_open();
	queue_page_open();
}

/* A cover at the left, a title and a line beside it (the caret's room at the right when caret). */
static void cover_text(lv_obj_t *c, cover_t **cover, lv_obj_t **title, lv_obj_t **line, bool caret) {
	*cover = cover_make(c, IN, ROW_Y, COVER);
	if (caret) {
		lv_obj_t *g = kit_icon(c, &icons_r24, ICON_CARET_RIGHT, ROLE_TEXT);
		ink(g, ROLE_WHITE, OPA_NAME);
		lv_obj_align(g, LV_ALIGN_TOP_RIGHT, -IN, ROW_Y + (COVER - 24) / 2);
	}
	int32_t tw = RW - TEXT_X - IN - (caret ? 36 : 0);
	int32_t th = lv_font_get_line_height(type_headline), lh = lv_font_get_line_height(type_np_secondary);
	int32_t ty = ROW_Y + (COVER - th - lh) / 2;
	*title = line_label(c, type_headline, TEXT_X, ty, tw, LV_OPA_COVER);
	*line = line_label(c, type_np_secondary, TEXT_X, ty + th, tw, OPA_NAME);
}

static void make_upnext(lv_obj_t *c) {
	w.next.row = c;
	tappable(lv_obj_get_parent(c), on_upnext, NULL); /* the cell: lit from hairline to hairline */
	cover_text(c, &w.next.cover, &w.next.title, &w.next.line, true);
}

/* ---- Listening time ----------------------------------------------------------- */

/* This week (Monday on): the total, today's, and a bar a day, today's lit. Single range query on listening. */
static void listen_shown(void) {
	if (!w.listen.row) return;
	time_t now = time(NULL);
	struct tm tm;
	localtime_r(&now, &tm);
	int today = (tm.tm_wday + 6) % 7; /* Monday 0 */
	char days[DAYS][11];
	for (int i = 0; i < DAYS; i++)
		listen_day((int64_t)now + (int64_t)(i - today) * 86400, days[i]);
	uint64_t day[DAYS] = {0}, week_total = 0, most = 0;
	userdata_t *ud = ui_userdata();
	if (ud) userdata_listen_week(ud, days, day, &week_total);
	for (int i = 0; i < DAYS; i++)
		if (day[i] > most) most = day[i];
	char t[64], u[96];
	fmt_listen(t, sizeof t, week_total);
	kit_label_set(w.listen.total, t);
	fmt_listen(t, sizeof t, day[today]);
	/* TR: %s is a listening duration, "1 h 5 min". */
	if (day[today]) snprintf(u, sizeof u, tr("Today %s"), t);
	else snprintf(u, sizeof u, "%s", tr("Nothing today yet"));
	kit_label_set(w.listen.today, u);
	for (int i = 0; i < DAYS; i++) {
		int32_t h = cp_bar_h(day[i], most, DAY_MAX);
		if (h == 0) h = 4; /* a stub where nothing was heard */
		lv_obj_set_y(w.listen.bar[i], DAY_BOTTOM - h);
		lv_obj_set_height(w.listen.bar[i], h);
		white_bg(w.listen.bar[i], i == today ? OPA_ON : day[i] ? OPA_TRACK : OPA_OFF);
	}
}

static void on_listen(lv_event_t *e) {
	(void)e;
	leave_for_page();
	history_open_listening();
}

static void make_listen(lv_obj_t *c) {
	w.listen.row = c;
	tappable(lv_obj_get_parent(c), on_listen, NULL); /* the cell: lit from hairline to hairline */
	int32_t tw = DAY_X - IN - 12;
	w.listen.total = line_label(c, type_title, IN, TEXT_TOP, tw, LV_OPA_COVER);
	w.listen.today = line_label(c, type_np_secondary, IN, LETTERS_Y - 3, tw, OPA_NAME); /* its baseline the letters' (21 under its top, theirs 18) */
	static const char *const letters[DAYS] = {"M", "T", "W", "T", "F", "S", "S"};
	for (int i = 0; i < DAYS; i++) {
		int32_t x = DAY_X + i * DAY_PITCH;
		w.listen.bar[i] = box(c, x, DAY_BOTTOM - 4, DAY_W, 4);
		lv_obj_set_style_radius(w.listen.bar[i], 4, 0);
		white_bg(w.listen.bar[i], OPA_OFF);
		lv_obj_t *l = kit_label(c, type_np_caption, ROLE_TEXT, DAY_W + 8);
		ink(l, ROLE_WHITE, OPA_NAME);
		lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
		lv_label_set_text(l, letters[i]);
		lv_obj_set_pos(l, x - 4, LETTERS_Y);
	}
}

/* ---- Album strips: recently played, recently added, most played --------------- */

static void strip_apply(int k, const lib_album_t *al, size_t n) {
	if (!w.strip[k].row) return;
	for (int i = 0; i < RECENT_N; i++) {
		bool on = (size_t)i < n;
		lv_obj_set_flag(w.strip[k].slot[i], LV_OBJ_FLAG_HIDDEN, !on);
		if (on) w.strip[k].album[i] = al[i];
		else w.strip[k].album[i].id = 0;
		if (on) cover_want(w.strip[k].cover[i], al[i].cover);
	}
	lv_obj_set_flag(w.strip[k].none, LV_OBJ_FLAG_HIDDEN, n > 0);
}

static bool strip_cache_hit(int k, library_t *lib, int64_t mv, int64_t uv) {
	const strip_cache_t *c = &w.strip_cache[k];
	return c->valid && c->lib == lib && c->main_ver == mv && c->user_ver == uv;
}

static void strip_cache_put(int k, library_t *lib, int64_t mv, int64_t uv, const lib_album_t *al, size_t n) {
	strip_cache_t *c = &w.strip_cache[k];
	c->valid = true;
	c->lib = lib;
	c->main_ver = mv;
	c->user_ver = uv;
	c->n = n > RECENT_N ? RECENT_N : n;
	if (c->n) memcpy(c->album, al, c->n * sizeof *al);
}

static void *strip_worker(void *arg) {
	strip_job_t *j = arg;
	bgprio("cpwidgets");
	if (j->mask & (1u << STRIP_RECENT))
		j->n[STRIP_RECENT] = library_history_albums(j->reader, LIB_HIST_RECENT, 0, RECENT_N, j->album[STRIP_RECENT]);
	if (j->mask & (1u << STRIP_MOST))
		j->n[STRIP_MOST] = library_history_albums(j->reader, LIB_HIST_MOST, 0, RECENT_N, j->album[STRIP_MOST]);
	library_close(j->reader);
	j->reader = NULL;
	atomic_store(&j->done, true);
	return NULL;
}

static void strip_poll_cb(lv_timer_t *t) {
	(void)t;
	strip_job_t *j = w.strip_job;
	if (!j || !atomic_load(&j->done)) return;
	pthread_join(j->thread, NULL);
	if (w.strip_poll) {
		lv_timer_delete(w.strip_poll);
		w.strip_poll = NULL;
	}
	w.strip_job = NULL;
	if (j->src_lib == ui_library()) {
		for (int k = 0; k < STRIPS; k++) {
			if (!(j->mask & (1u << k))) continue;
			strip_cache_put(k, j->src_lib, j->main_ver, j->user_ver, j->album[k], j->n[k]);
			if (w.visible && w.strip[k].row) strip_apply(k, j->album[k], j->n[k]);
		}
	}
	free(j);
}

static void strip_start_async(library_t *lib, int64_t mv, int64_t uv, unsigned mask) {
	if (!mask || w.strip_job) return;
	userdata_t *ud = ui_userdata();
	if (!ud) return;
	library_t *reader = library_reader(lib);
	if (!reader) return;
	if (!library_attach_userdata(reader, ud)) {
		library_close(reader);
		return;
	}
	strip_job_t *j = calloc(1, sizeof *j);
	if (!j) {
		library_close(reader);
		return;
	}
	j->reader = reader;
	j->src_lib = lib;
	j->main_ver = mv;
	j->user_ver = uv;
	j->mask = mask;
	if (pthread_create(&j->thread, NULL, strip_worker, j) != 0) {
		library_close(reader);
		free(j);
		return;
	}
	w.strip_job = j;
	if (!w.strip_poll) w.strip_poll = lv_timer_create(strip_poll_cb, 20, NULL);
}

/* Recently played and Most played as History lists them; Recently added as Albums' Recent sort. */
static size_t strip_albums(int k, lib_album_t *al) {
	library_t *lib = ui_library();
	if (!lib) return 0;
	if (k == STRIP_ADDED) return library_albums(lib, &(lib_album_query_t){.sort = LIB_SORT_RECENT}, 0, RECENT_N, al);
	return library_history_albums(lib, k == STRIP_MOST ? LIB_HIST_MOST : LIB_HIST_RECENT, 0, RECENT_N, al);
}

static void strips_shown(void) {
	library_t *lib = ui_library();
	int64_t mv = 0, uv = 0;
	bool have_ver = lib && library_versions(lib, &mv, &uv);
	unsigned async_mask = 0;
	bool many_plays = have_ver && (w.strip[STRIP_RECENT].row || w.strip[STRIP_MOST].row) &&
		library_history_plays_many(lib);
	for (int k = 0; k < STRIPS; k++) {
		if (!w.strip[k].row) continue;
		if (k != STRIP_ADDED && have_ver && strip_cache_hit(k, lib, mv, uv)) {
			strip_apply(k, w.strip_cache[k].album, w.strip_cache[k].n);
			continue;
		}
		if (k != STRIP_ADDED && many_plays) {
			/* Keep stale cached covers visible (or show blank placeholders) while refreshing off the UI thread. */
			if (w.strip_cache[k].valid && w.strip_cache[k].lib == lib) {
				strip_apply(k, w.strip_cache[k].album, w.strip_cache[k].n);
			} else {
				for (int i = 0; i < RECENT_N; i++) {
					lv_obj_remove_flag(w.strip[k].slot[i], LV_OBJ_FLAG_HIDDEN);
					w.strip[k].album[i].id = 0;
					cover_want(w.strip[k].cover[i], "");
				}
				lv_obj_add_flag(w.strip[k].none, LV_OBJ_FLAG_HIDDEN);
			}
			async_mask |= 1u << k;
			continue;
		}
		lib_album_t al[RECENT_N];
		size_t n = strip_albums(k, al);
		if (k != STRIP_ADDED && have_ver) strip_cache_put(k, lib, mv, uv, al, n);
		strip_apply(k, al, n);
	}
	if (async_mask) strip_start_async(lib, mv, uv, async_mask);
}

/* A tap on a cover opens its album's page, as History does. The user data: strip * RECENT_N + slot. */
static void on_strip(lv_event_t *e) {
	int v = (int)(intptr_t)lv_event_get_user_data(e), k = v / RECENT_N, i = v % RECENT_N;
	if (k < 0 || k >= STRIPS || !w.strip[k].album[i].id) return;
	int64_t id = w.strip[k].album[i].id;
	leave_for_page();
	nav_jump_state(SCR_ALBUM, (intptr_t)id, NULL);
}

/* A press on a cover: its album page's backdrop starts building. */
static void on_strip_press(lv_event_t *e) {
	int v = (int)(intptr_t)lv_event_get_user_data(e), k = v / RECENT_N, i = v % RECENT_N;
	if (k >= 0 && k < STRIPS) album_prepare(&w.strip[k].album[i]);
}

static void make_strip(lv_obj_t *c, int k, const char *none) {
	w.strip[k].row = c;
	for (int i = 0; i < RECENT_N; i++) {
		lv_obj_t *s = box(c, IN + i * RECENT_PITCH - 4, ROW_Y - 4, RECENT_COVER + 8, RECENT_COVER + 8);
		tappable(s, on_strip, (void *)(intptr_t)(k * RECENT_N + i));
		lv_obj_add_event_cb(s, on_strip_press, LV_EVENT_PRESSED, (void *)(intptr_t)(k * RECENT_N + i));
		lv_obj_set_style_radius(s, COVER_R + 4, 0);
		w.strip[k].slot[i] = s;
		w.strip[k].cover[i] = cover_make(s, 4, 4, RECENT_COVER);
	}
	w.strip[k].none = line_label(c, type_np_secondary, IN, NONE_Y, RW - 2 * IN, OPA_NAME);
	lv_label_set_text(w.strip[k].none, none);
}

/* ---- Continue listening ------------------------------------------------------- */

/* The latest unfinished book: its cover, title, the author and what is left, and its progress. */
static void book_shown(void) {
	if (!w.book.row) return;
	library_t *lib = ui_library();
	char key[512];
	lib_book_t b;
	userdata_book_t saved;
	bool have = bookload_latest(lib, key, sizeof key, &saved, &b);
	snprintf(w.book.key, sizeof w.book.key, "%s", have ? key : "");
	lv_obj_set_flag(w.book.track, LV_OBJ_FLAG_HIDDEN, !have);
	if (!have) {
		cover_want(w.book.cover, "");
		empty_row(w.book.cover, w.book.title, w.book.line, w.book.none, true);
		return;
	}
	uint64_t done, total;
	bookload_progress(lib, &b, &saved, &done, &total);
	char left[64], line[192], shown[192];
	bookprog_left_short(left, sizeof left, done, total, saved.finished);
	const char *author = fmt_shown_name(b.author, shown, sizeof shown);
	if (b.author[0] && left[0]) snprintf(line, sizeof line, "%s \xc2\xb7 %s", author, left);
	else snprintf(line, sizeof line, "%s", b.author[0] ? author : left);
	kit_label_set(w.book.title, b.title);
	kit_label_set(w.book.line, line);
	int32_t tw = RW - TEXT_X - IN;
	int32_t fw = total ? (int32_t)(done * (uint64_t)tw / total) : 0;
	lv_obj_set_width(w.book.fill, fw < 6 ? 6 : fw > tw ? tw : fw);
	cover_want(w.book.cover, b.cover);
	empty_row(w.book.cover, w.book.title, w.book.line, w.book.none, false);
}

/* A tap carries on: the book plays from its place, or, playing already, Now Playing opens. */
static void on_book(lv_event_t *e) {
	(void)e;
	if (!w.book.key[0]) return;
	if (w.np_book && strcmp(w.book_key, w.book.key) == 0) {
		leave();
		nowplaying_open();
		return;
	}
	const ui_actions_t *a = ui_actions();
	if (a && a->play_book) a->play_book(w.book.key);
}

static void make_book(lv_obj_t *c) {
	w.book.row = c;
	tappable(lv_obj_get_parent(c), on_book, NULL); /* the cell: lit from hairline to hairline */
	w.book.cover = cover_make(c, IN, ROW_Y, COVER);
	int32_t tw = RW - TEXT_X - IN, th = lv_font_get_line_height(type_headline);
	w.book.title = line_label(c, type_headline, TEXT_X, ROW_Y - 6, tw, LV_OPA_COVER); /* caps level with the cover's top */
	w.book.line = line_label(c, type_np_secondary, TEXT_X, ROW_Y - 6 + th, tw, OPA_NAME);
	w.book.track = box(c, TEXT_X, ROW_Y + COVER - 6, tw, 6); /* its foot the cover's */
	lv_obj_set_style_radius(w.book.track, 3, 0);
	white_bg(w.book.track, OPA_OFF);
	w.book.none = line_label(c, type_np_secondary, IN, NONE_Y, RW - 2 * IN, OPA_NAME);
	lv_label_set_text(w.book.none, tr("No audiobook in progress"));
	w.book.fill = box(w.book.track, 0, 0, 6, 6);
	lv_obj_set_style_radius(w.book.fill, 3, 0);
	white_bg(w.book.fill, OPA_ON);
}

/* ---- Sleep timer -------------------------------------------------------------- */

static void sleep_shown(void) {
	if (!w.sleep.row) return;
	const ui_actions_t *a = ui_actions();
	ui_sleep_t st = {0};
	if (a && a->sleep_state) a->sleep_state(&st);
	char t[96], part[64];
	if (st.kind == 1) {
		uint64_t min = (st.left_ms + 59999) / 60000;
		if (!min) min = 1;
		/* TR: the Sleep timer caption's part after the "·": time left, "1 h 5 min left". */
		if (min >= 60) snprintf(part, sizeof part, tr("%1$llu h %2$llu min left"), (unsigned long long)(min / 60), (unsigned long long)(min % 60));
		/* TR: time left on the sleep timer, "12 min left". */
		else snprintf(part, sizeof part, tr("%llu min left"), (unsigned long long)min);
	} else if (st.kind == 2) snprintf(part, sizeof part, "%s", w.np_episode ? tr("End of episode") : tr("End of chapter"));
	else if (st.kind == 3) snprintf(part, sizeof part, "%s", tr("End of queue"));
	else snprintf(part, sizeof part, "%s", trc("switch", "Off"));
	snprintf(t, sizeof t, "%s \xc2\xb7 %s", tr("Sleep timer"), part);
	kit_label_set(w.sleep.caption, t);
	lv_obj_set_style_opa(w.sleep.off, st.kind ? LV_OPA_COVER : OPA_DIMMED, 0);
}

static void on_sleep(lv_event_t *e) {
	int minutes = (int)(intptr_t)lv_event_get_user_data(e);
	const ui_actions_t *a = ui_actions();
	if (a && a->sleep_choose) a->sleep_choose(minutes);
	sleep_shown();
}

static void make_sleep(lv_obj_t *c) {
	w.sleep.row = c;
	lv_obj_t *r = chip_row(c);
	chip(r, tr("15 min"), on_sleep, 15);
	chip(r, tr("30 min"), on_sleep, 30);
	chip(r, tr("1 h"), on_sleep, 60);
	w.sleep.off = chip(r, trc("switch", "Off"), on_sleep, 0);
}

/* ---- Output ------------------------------------------------------------------- */

/* Where the sound goes, in the lock screen's words: the DACs, the Bluetooth device and its codec, or the headphones
 * and the track's format. */
static void out_shown(void) {
	if (!w.out.row) return;
	const ui_actions_t *a = ui_actions();
	ui_dac_state_t dac = {0};
	ui_btdac_state_t btdac = {0};
	if (a && a->dac_state) a->dac_state(&dac);
	if (a && a->btdac_state) a->btdac_state(&btdac);
	const char *glyph = ICON_HEADPHONES;
	char title[96], line[64] = "";
	snprintf(title, sizeof title, "%s", tr("Headphones"));
	w.out.bt = false;
	if (dac.on || dac.starting) {
		glyph = ICON_USB;
		snprintf(title, sizeof title, "%s", tr("USB DAC"));
	} else if (btdac.on || btdac.starting) {
		glyph = ICON_BLUETOOTH;
		snprintf(title, sizeof title, "%s", tr("Bluetooth DAC"));
	} else if (w.codec[0]) {
		ui_bt_state_t bt = {0};
		if (a && a->bt_state) a->bt_state(&bt);
		glyph = ICON_BLUETOOTH;
		snprintf(title, sizeof title, "%s", bt.audio && bt.name[0] ? bt.name : tr("Bluetooth"));
		snprintf(line, sizeof line, "%s", w.codec);
		w.out.bt = true;
	} else if (w.np_loaded) {
		lib_track_t t;
		np_format_label(line, sizeof line, ui_track_meta(w.path, &t) ? t.format : "", w.rate, w.bits, w.dsd, w.dop);
	}
	kit_label_set(w.out.glyph, glyph);
	kit_label_set(w.out.title, title);
	kit_label_set(w.out.line, line);
}

static void on_out(lv_event_t *e) {
	(void)e;
	bool bt = w.out.bt;
	leave_for_page();
	nav_jump_state(bt ? SCR_BLUETOOTH : SCR_SOUND, 0, NULL);
}

static void make_out(lv_obj_t *c) {
	w.out.row = c;
	tappable(lv_obj_get_parent(c), on_out, NULL); /* the cell: lit from hairline to hairline */
	w.out.glyph = kit_icon(c, &icons_r28, ICON_HEADPHONES, ROLE_TEXT);
	ink(w.out.glyph, ROLE_WHITE, LV_OPA_COVER);
	int32_t th = lv_font_get_line_height(type_headline), lh = lv_font_get_line_height(type_np_secondary);
	int32_t ty = ROW_Y + (COVER - th - lh) / 2;
	lv_obj_set_pos(w.out.glyph, IN + 2, ty + (th + lh - 28) / 2);
	int32_t tx = IN + 48, tw = RW - tx - IN - 36;
	w.out.title = line_label(c, type_headline, tx, ty, tw, LV_OPA_COVER);
	w.out.line = line_label(c, type_np_secondary, tx, ty + th, tw, OPA_NAME);
	lv_obj_t *g = kit_icon(c, &icons_r24, ICON_CARET_RIGHT, ROLE_TEXT);
	ink(g, ROLE_WHITE, OPA_NAME);
	lv_obj_align(g, LV_ALIGN_TOP_RIGHT, -IN, ROW_Y + (COVER - 24) / 2);
}

/* ---- Favourites --------------------------------------------------------------- */

static const lib_track_query_t fav_query = {.scope = LIB_TRACKS_ALL, .favourites = true};

static void fav_shown(void) {
	if (!w.fav.row) return;
	library_t *lib = ui_library();
	size_t n = lib ? library_track_count(lib, &fav_query) : 0;
	char t[128], c[24], cnt[64];
	cp_count_text(n, c, sizeof c);
	snprintf(cnt, sizeof cnt, trn("%s track", "%s tracks", (long)n), c);
	if (n) snprintf(t, sizeof t, "%s \xc2\xb7 %s", tr("Favourites"), cnt);
	else snprintf(t, sizeof t, "%s", tr("Favourites"));
	kit_label_set(w.fav.caption, t);
	lv_obj_set_flag(w.fav.chips, LV_OBJ_FLAG_HIDDEN, n == 0);
	lv_obj_set_flag(w.fav.none, LV_OBJ_FLAG_HIDDEN, n > 0);
}

/* Play (0) or Shuffle (1): the favourite tracks play; the panel stays. */
static void on_fav(lv_event_t *e) {
	int shuffle = (int)(intptr_t)lv_event_get_user_data(e);
	library_t *lib = ui_library();
	const ui_actions_t *a = ui_actions();
	if (!lib || !a || !a->play) return;
	char **paths = NULL;
	size_t n = library_track_paths(lib, &fav_query, &paths);
	if (n) a->play((const char *const *)paths, n, shuffle ? (size_t)rand() % n : 0, shuffle, tr("Favourites"), NULL);
	library_free_paths(paths, n);
}

static void make_fav(lv_obj_t *c) {
	w.fav.row = c;
	w.fav.chips = chip_row(c);
	chip(w.fav.chips, tr("Play"), on_fav, 0);
	chip(w.fav.chips, tr("Shuffle"), on_fav, 1);
	w.fav.none = line_label(c, type_np_secondary, IN, NONE_Y, RW - 2 * IN, OPA_NAME);
	lv_label_set_text(w.fav.none, tr("No favourites yet"));
}

/* ---- New episodes ------------------------------------------------------------- */

/* The newest downloaded, unplayed episode: its show's cover and title, the episode and its length. */
static void ep_shown(void) {
	if (!w.ep.row) return;
	userdata_t *ud = ui_userdata();
	ud_episode_t *e = malloc(sizeof *e);
	ud_show_t *s = malloc(sizeof *s);
	size_t n = 0;
	bool have = ud && e && s && userdata_episode_newest(ud, e, &n);
	bool show = have && userdata_show_get(ud, e->show, s);
	w.ep.id = have ? e->id : 0;
	char t[128], more[64];
	/* TR: new podcast episodes besides the one shown; %zu is how many more. */
	snprintf(more, sizeof more, trn("%zu more", "%zu more", (long)(n - 1)), n - 1);
	if (n > 1) snprintf(t, sizeof t, "%s \xc2\xb7 %s", tr("New episodes"), more);
	else snprintf(t, sizeof t, "%s", tr("New episodes"));
	kit_label_set(w.ep.caption, t);
	if (have) {
		char len[64], line[600];
		fmt_listen(len, sizeof len, e->duration_ms);
		if (e->duration_ms) snprintf(line, sizeof line, "%s \xc2\xb7 %s", e->title, len);
		else snprintf(line, sizeof line, "%s", e->title);
		kit_label_set(w.ep.title, show ? s->title : e->title);
		kit_label_set(w.ep.line, show ? line : "");
		cover_want(w.ep.cover, show ? s->cover_key : "");
	} else cover_want(w.ep.cover, "");
	empty_row(w.ep.cover, w.ep.title, w.ep.line, w.ep.none, !have);
	free(e);
	free(s);
}

static void on_ep(lv_event_t *e) {
	(void)e;
	const ui_actions_t *a = ui_actions();
	if (w.ep.id && a && a->play_episode) a->play_episode(w.ep.id);
}

static void make_ep(lv_obj_t *c) {
	w.ep.row = c;
	tappable(lv_obj_get_parent(c), on_ep, NULL); /* the cell: lit from hairline to hairline */
	cover_text(c, &w.ep.cover, &w.ep.title, &w.ep.line, false);
	w.ep.none = line_label(c, type_np_secondary, IN, NONE_Y, RW - 2 * IN, OPA_NAME);
	lv_label_set_text(w.ep.none, tr("No new episodes"));
}

/* ---- Storage ------------------------------------------------------------------ */

static void store_shown(void) {
	if (!w.store.row) return;
	uint64_t total = 0, avail = 0;
	bool have = ui_card_space(&avail, &total);
	lv_obj_set_flag(w.store.track, LV_OBJ_FLAG_HIDDEN, !have);
	if (!have) {
		kit_label_set(w.store.free, tr("No card"));
		kit_label_set(w.store.of, "");
		return;
	}
	size_t tracks = 0;
	library_music_counts(ui_library(), NULL, &tracks);
	char f[32], t[32], c[24], of[160], cnt[96];
	cp_size_text(avail, f, sizeof f);
	cp_size_text(total, t, sizeof t);
	cp_count_text(tracks, c, sizeof c);
	char freetext[64];
	/* TR: storage free, %s is a size like "12.5 GB". */
	snprintf(freetext, sizeof freetext, tr("%s free"), f);
	snprintf(cnt, sizeof cnt, trn("%s track", "%s tracks", (long)tracks), c);
	/* TR: %1$s is the card's total size ("64 GB"), %2$s the track count ("1,204 tracks"). */
	snprintf(of, sizeof of, tr("of %1$s \xc2\xb7 %2$s"), t, cnt);
	kit_label_set(w.store.free, freetext);
	kit_label_set(w.store.of, of);
	uint64_t used = avail >= total ? 0 : total - avail;
	int32_t bw = RW - 2 * IN;
	int32_t fw = (int32_t)(used * (uint64_t)bw / total);
	lv_obj_set_width(w.store.fill, fw < LEVEL_H ? LEVEL_H : fw > bw ? bw : fw);
}

static void make_store(lv_obj_t *c) {
	w.store.row = c;
	w.store.free = line_label(c, type_title, IN, TEXT_TOP, 200, LV_OPA_COVER);
	lv_obj_set_width(w.store.free, LV_SIZE_CONTENT);
	w.store.of = line_label(c, type_np_secondary, IN, TEXT_TOP + 29 - 21, RW - 2 * IN, OPA_NAME); /* on the free's baseline */
	lv_obj_set_style_text_align(w.store.of, LV_TEXT_ALIGN_RIGHT, 0);
	w.store.track = level_bar(c, IN, LEVEL_Y, RW - 2 * IN, &w.store.fill);
}

/* ---- the rows ----------------------------------------------------------------- */

static void sleep_tick(lv_timer_t *t) {
	(void)t;
	sleep_shown();
}

static void all_shown(void) {
	battery_shown();
	upnext_shown();
	listen_shown();
	strips_shown();
	book_shown();
	sleep_shown();
	out_shown();
	fav_shown();
	ep_shown();
	store_shown();
}

void cpwidgets_clear(void) {
	for (int i = 0; i < w.ncovers; i++) free(w.cover[i].px);
	w.ncovers = 0;
	if (w.tick) lv_timer_delete(w.tick);
	w.tick = NULL;
	w.bat.row = w.next.row = w.listen.row = w.book.row = w.sleep.row = w.out.row = w.fav.row = w.ep.row = w.store.row =
		NULL;
	w.next.cover = w.book.cover = w.ep.cover = NULL;
	memset(w.strip, 0, sizeof w.strip);
}

void cpwidgets_build(lv_obj_t *parent, cpw_id_t id, int32_t x, int32_t y, int32_t h) {
	switch (id) {
	case CPW_UPNEXT: make_upnext(row_at(parent, x, y, h, tr("Up next"), NULL)); break;
	case CPW_BATTERY: make_battery(row_at(parent, x, y, h, tr("Battery"), NULL)); break;
	case CPW_LISTENING: make_listen(row_at(parent, x, y, h, tr("Listening this week"), NULL)); break;
	case CPW_RECENT: make_strip(row_at(parent, x, y, h, tr("Recently played"), NULL), STRIP_RECENT, tr("Nothing played yet")); break;
	case CPW_ADDED: make_strip(row_at(parent, x, y, h, tr("Recently added"), NULL), STRIP_ADDED, tr("No albums yet")); break;
	case CPW_MOST: make_strip(row_at(parent, x, y, h, tr("Most played"), NULL), STRIP_MOST, tr("Nothing played yet")); break;
	case CPW_BOOK: make_book(row_at(parent, x, y, h, tr("Continue listening"), NULL)); break;
	case CPW_SLEEP: make_sleep(row_at(parent, x, y, h, tr("Sleep timer"), &w.sleep.caption)); break;
	case CPW_OUTPUT: make_out(row_at(parent, x, y, h, tr("Playing through"), NULL)); break;
	case CPW_FAVOURITES: make_fav(row_at(parent, x, y, h, tr("Favourites"), &w.fav.caption)); break;
	case CPW_EPISODES: make_ep(row_at(parent, x, y, h, tr("New episodes"), &w.ep.caption)); break;
	case CPW_STORAGE: make_store(row_at(parent, x, y, h, tr("Storage"), NULL)); break;
	default: return;
	}
}

void cpwidgets_visible(bool on) {
	w.visible = on;
	if (on) all_shown();
	if (on && w.sleep.row && !w.tick) w.tick = lv_timer_create(sleep_tick, SLEEP_TICK_MS, NULL);
	if (!on && w.tick) {
		lv_timer_delete(w.tick);
		w.tick = NULL;
	}
}

void cpwidgets_now_playing(const ui_np_t *np) {
	bool loaded = np->path && *np->path;
	bool was_book = w.np_book, was_playing = w.np_playing;
	char was_key[512];
	snprintf(was_key, sizeof was_key, "%s", w.book_key);
	w.np_loaded = loaded;
	w.np_playing = loaded && np->playing;
	w.np_book = loaded && np->book && *np->book;
	w.np_episode = w.np_book && strncmp(np->book, "pod:", 4) == 0;
	snprintf(w.book_key, sizeof w.book_key, "%s", w.np_book ? np->book : "");
	w.np_chapter = np->chapter;
	w.np_chapters = np->chapters;
	w.repeat = np->repeat;
	w.np_key[0] = '\0';
	if (loaded) ui_cover_key(np->path, np->book, w.np_key, sizeof w.np_key);
	snprintf(w.path, sizeof w.path, "%s", loaded ? np->path : "");
	snprintf(w.codec, sizeof w.codec, "%s", np->codec ? np->codec : "");
	w.rate = np->rate;
	w.bits = np->bits;
	w.dsd = np->dsd;
	w.dop = np->dop;
	if (!w.visible) return;
	upnext_shown();
	out_shown();
	/* The book's place is saved as it pauses or moves on: read it again then, not at every event. */
	if (was_book != w.np_book || was_playing != w.np_playing || strcmp(was_key, w.book_key) != 0) book_shown();
}

void cpwidgets_battery(int pct, bool charging) {
	w.bat_pct = pct;
	w.bat_charging = charging;
	if (w.visible) battery_shown();
}

void cpwidgets_bt_changed(void) {
	if (!w.visible) return;
	battery_shown(); /* the headphones' battery */
	out_shown();     /* the device's name */
}

void cpwidgets_queue_changed(void) {
	if (w.visible) upnext_shown();
}

void cpwidgets_art_ready(void) {
	if (!w.visible) return;
	for (int i = 0; i < w.ncovers; i++)
		if (w.cover[i].key[0] && !w.cover[i].have) cover_shown(&w.cover[i]);
}

void cpwidgets_restyle(void) {
	for (int i = 0; i < w.ncovers; i++) w.cover[i].have = false;
	if (!w.visible) return;
	for (int i = 0; i < w.ncovers; i++) cover_shown(&w.cover[i]);
}

void cpwidgets_changed(void) {
	if (w.visible) out_shown();
}

void cpwidgets_sleep_changed(void) {
	if (w.visible) sleep_shown();
}
