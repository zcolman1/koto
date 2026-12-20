#include "src/ui/scr_chapters.h"

#include <stdio.h>
#include <string.h>

#include "src/core/lang.h"
#include "src/ui/bmlist.h"
#include "src/ui/fmt.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/nowplaying.h"
#include "src/ui/nplogic.h"
#include "src/ui/overscroll.h"
#include "src/ui/sheet.h"
#include "src/ui/sheetpage.h"
#include "src/ui/style.h"
#include "src/ui/swipe.h"
#include "src/ui/theme.h"
#include "src/ui/ui.h"
#include "src/ui/vlist.h"

#define W 480
#define H 800
#define LIST_TOP SHEETPAGE_LIST_TOP /* the list fills the sheet under "Chapters" */
#define ROW_H 72
#define NUM_X 16 /* the number (or the level icon), centred in its column */
#define NUM_W 40
#define TITLE_X 64
#define DUR_RIGHT 456 /* the duration's right edge */
#define DUR_W 96

/* What the current touch is. */
enum {
	M_NONE,    /* no touch */
	M_IGNORE,  /* LVGL's alone (a press while the page slides) */
	M_PENDING, /* fed to the close swipe and the side swipe; LVGL scrolls or taps meanwhile */
	M_CLOSE,   /* the close swipe owns it: the sheet follows the finger down */
	M_BACK,    /* a swipe right, Now Playing a swipe away: the layer goes out with the page on it */
	M_SWALLOW, /* nobody's until it is released */
};

static struct {
	sheetpage_t pg; /* the page, its strip, its slide and its swipe down */
	bmtabs_t tabs;  /* Chapters | Bookmarks */
	vlist_t *list;  /* the chapters */
	bmlist_t *bm;   /* the bookmarks */
	size_t cur; /* the chapter playing */

	/* The touch. */
	bool down;
	int mode;
	swipe_t side; /* a sideways swipe: it does nothing, and is no tap either */
} c;

/* ---- the chapters, through the actions ------------------------------------------ */

static size_t count(void) {
	const ui_actions_t *a = ui_actions();
	return a && a->book_chapter_count ? a->book_chapter_count() : 0;
}

static bool chapter_at(size_t i, ui_chapter_t *out) {
	const ui_actions_t *a = ui_actions();
	return a && a->book_chapter_get && a->book_chapter_get(i, out);
}

/* ---- the heading and the rows ----------------------------------------------------- */

/* "24 · 11 h 52 min": the count and the chapters' lengths summed. */
static void update_line(size_t n) {
	uint64_t total = 0;
	ui_chapter_t ch;
	for (size_t i = 0; i < n; i++)
		if (chapter_at(i, &ch)) total += ch.dur_ms;
	char text[64];
	np_chapters_line(text, sizeof text, n, total);
	sheetpage_set_text(c.tabs.line[BMTABS_FIRST], text);
}

/* A tab becomes the one showing: its title bright, its list the visible one. Hidden lists have no rows in a dump
 * and take no touches. */
static void select_tab(int which) {
	bmtabs_select(&c.tabs, which);
	vlist_set_hidden(c.list, which != BMTABS_FIRST); /* its bar with it */
	bmlist_show(c.bm, which == BMTABS_BOOKMARKS);
}

/* A row's children, in their order: the number, the title, the duration. */
static void bind_row(void *ud, lv_obj_t *row, size_t i) {
	(void)ud;
	sheetpage_fit_row(row, 1, TITLE_X, W - DUR_RIGHT + DUR_W);
	lv_obj_t *num = lv_obj_get_child(row, 0), *title = lv_obj_get_child(row, 1), *dur = lv_obj_get_child(row, 2);
	ui_chapter_t ch;
	if (!chapter_at(i, &ch)) ch = (ui_chapter_t){0};
	bool now = i == c.cur;
	char text[24];
	if (now) {
		style_text(num, &icons_f24, ROLE_ACCENT);
		sheetpage_set_text(num, ICON_CHART_BAR);
	} else {
		style_text(num, type_np_secondary, ROLE_TEXT_DIM);
		snprintf(text, sizeof text, "%zu", i + 1);
		sheetpage_set_text(num, text);
	}
	char shown[160];
	sheetpage_set_text(title, fmt_shown_name(ch.title, shown, sizeof shown));
	style_apply(title, PROP_TEXT, now ? ROLE_ACCENT : i < c.cur ? ROLE_TEXT_DIM : ROLE_TEXT, 0);
	fmt_duration(text, sizeof text, ch.dur_ms);
	sheetpage_set_text(dur, text);
}

/* Another chapter: moves to its start. The current one only lowers the sheet, as the Queue's
 * playing row does not jump: the place heard in it stays. */
static void on_tap(lv_event_t *e) {
	if (!c.pg.open) return;
	size_t i = vlist_index_of(lv_event_get_current_target(e));
	const ui_actions_t *a = ui_actions();
	if (i != c.cur && i < count() && a && a->book_goto_chapter) a->book_goto_chapter(i); /* the highlight follows */
	chapters_page_close();
}

static lv_obj_t *make_row(void *ud, lv_obj_t *parent) {
	(void)ud;
	lv_obj_t *r = sheetpage_box(parent, 0, 0, W, ROW_H); /* the sheet's tint shows through, grey while pressed */
	style_apply(r, PROP_BG, ROLE_PRESSED, LV_STATE_PRESSED);
	lv_obj_add_flag(r, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(r, on_tap, LV_EVENT_SHORT_CLICKED, NULL);
	lv_obj_t *num = lv_label_create(r); /* its font changes with the icon: centred, as tall as it is */
	style_text(num, type_np_secondary, ROLE_TEXT_DIM);
	lv_obj_remove_flag(num, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_width(num, NUM_W);
	lv_obj_set_style_text_align(num, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_align(num, LV_ALIGN_LEFT_MID, NUM_X, 0);
	int32_t body_h = lv_font_get_line_height(type_np_body), sec_h = lv_font_get_line_height(type_np_secondary);
	sheetpage_label(r, type_np_body, ROLE_TEXT, TITLE_X, (ROW_H - body_h) / 2, DUR_RIGHT - DUR_W - 8 - TITLE_X);
	lv_obj_t *dur = sheetpage_label(r, type_np_secondary, ROLE_TEXT_DIM, DUR_RIGHT - DUR_W, (ROW_H - sec_h) / 2, DUR_W);
	lv_obj_set_style_text_align(dur, LV_TEXT_ALIGN_RIGHT, 0);
	return r;
}

/* ---- the sheet ----------------------------------------------------------------------- */

void chapters_page_close(void) {
	if (c.pg.ready && c.pg.open) sheetpage_lower(&c.pg);
}

void chapters_page_close_now(void) {
	if (!c.pg.ready) return;
	sheetpage_hide_now(&c.pg);
	/* The layer stops sending readings once it is closing: a touch under way ends here. */
	c.down = false;
	c.mode = M_NONE;
}

/* The sheet becomes open, below the screen if it was hidden: the rows and the line, the current
 * chapter in the middle of the list (or as near as its ends let it be). */
static void begin_open(void) {
	bool has_bm = ui_userdata() != NULL;
	lv_obj_set_flag(c.tabs.tab[BMTABS_BOOKMARKS], LV_OBJ_FLAG_HIDDEN, !has_bm);
	lv_obj_set_width(c.tabs.tab[BMTABS_FIRST], has_bm ? BMTABS_W : W - 32);
	select_tab(BMTABS_FIRST);
	bmlist_refresh(c.bm); /* the Bookmarks tab's line */
	size_t n = count();
	vlist_set_count(c.list, n);
	int32_t y = (int32_t)(c.cur < n ? c.cur : 0) * ROW_H - (H - LIST_TOP - ROW_H) / 2;
	vlist_scroll_to(c.list, y > 0 ? y : 0); /* bounded by the list's end */
	update_line(n);
	sheetpage_begin_open(&c.pg);
}

void chapters_page_open(void) {
	if (!c.pg.ready) return;
	if (!c.pg.open) begin_open();
	sheetpage_rise(&c.pg);
}

void chapters_page_pull(int32_t dy) {
	if (!c.pg.ready) return;
	if (!c.pg.open) begin_open();
	sheetpage_pull(&c.pg, dy);
}

bool chapters_page_is_open(void) {
	return c.pg.ready && c.pg.open;
}

lv_obj_t *chapters_page_root(void) {
	return c.pg.root;
}

void chapters_page_now(size_t chapter) {
	if (!c.pg.ready) return;
	c.cur = chapter;
	if (!c.pg.open) return;
	size_t n = count();
	vlist_set_count(c.list, n); /* rebinds: the highlight moves */
	update_line(n);
}

/* ---- the touch --------------------------------------------------------------------- */

static void begin_touch(int32_t x, int32_t y) {
	c.mode = M_IGNORE;
	if (!c.pg.open || c.pg.sliding) return;
	/* The bar's column: the bar's alone, no sheet drag or side swipe. */
	if (vlist_fastscroll_hit(c.list, x, y) || bmlist_fastscroll_hit(c.bm, x, y)) return;
	/* From the list only while it is at its top: else the swipe scrolls it back. */
	sheetpage_touch_begin(&c.pg, (c.tabs.sel == BMTABS_BOOKMARKS ? bmlist_scroll_y(c.bm) : vlist_scroll_y(c.list)) > 0 ? LIST_TOP : INT32_MAX);
	swipe_reset(&c.side, 0, H, W);
	c.side.allow_forward = true; /* either way */
	c.mode = M_PENDING;
}

static void feed_pending(bool pressed, int32_t x, int32_t y, uint32_t now) {
	int32_t d;
	/* The two lock in different directions: at most one begins. */
	sheetpage_close_t close = sheetpage_close_feed(&c.pg, pressed, x, y, now);
	if (close != SHEETPAGE_PENDING) c.mode = close == SHEETPAGE_CLOSING ? M_CLOSE : M_SWALLOW;
	else if (swipe_feed(&c.side, pressed, x, y, now, &d) == SWIPE_BEGIN) {
		/* A swipe left, or either way with no Back here: the rest of the touch is nobody's. */
		bool back = sheetpage_gesture_begins() && c.side.direction > 0 && nowplaying_back_drag(SWIPE_BEGIN, d);
		c.mode = back ? M_BACK : M_SWALLOW;
	}
}

bool chapters_page_touch(bool pressed, int32_t x, int32_t y, uint32_t now) {
	if (!c.pg.ready) return false;
	bool shown = sheetpage_shown(&c.pg);
	if (sheet_is_open()) {
		/* The sheet's readings are its own. A touch under way (the hold that opened it) or begun on its scrim
		 * is nobody's until it is released, so it cannot become a swipe that lowers the page. */
		if (!c.down && pressed && shown) c.down = true;
		if (!c.down) return shown;
		c.mode = M_SWALLOW;
		if (!pressed) {
			c.down = false;
			c.mode = M_NONE;
		}
		return true;
	}
	if (!c.down && !pressed) return shown;
	if (!c.down) {
		if (!shown) return false; /* a touch on Now Playing */
		c.down = true;
		begin_touch(x, y);
	}
	if (c.mode == M_PENDING) feed_pending(pressed, x, y, now);
	else if (c.mode == M_CLOSE) sheetpage_close_follow(&c.pg, pressed, x, y, now);
	else if (c.mode == M_BACK) {
		int32_t dx;
		swipe_action_t act = swipe_feed(&c.side, pressed, x, y, now, &dx);
		nowplaying_back_drag(act, dx);
	}
	if (!pressed) {
		c.down = false;
		c.mode = M_NONE;
	}
	return true;
}

/* ---- construction ------------------------------------------------------------------ */

void chapters_page_create(lv_obj_t *layer) {
	memset(&c, 0, sizeof c);
	sheetpage_create(&c.pg, layer, chapters_page_close); /* the page, its tint and its strip */

	/* The tabs, between the strip and the list: each a title and a line. */
	bmtabs_create(&c.tabs, c.pg.root, tr("Chapters"), select_tab);

	lv_obj_t *body = sheetpage_box(c.pg.root, 0, LIST_TOP, W, H - LIST_TOP);
	c.list = vlist_create(body, ROW_H, 0, make_row, bind_row, NULL);
	lv_obj_add_flag(vlist_scroller(c.list), OVERSCROLL_FLAG_NO_TOP_PULL); /* the swipe down's */
	if (c.list) vlist_set_bottom_pad(c.list, 0); /* no mini player under the sheet */
	vlist_set_fastscroll(c.list, NULL, NULL);
	vlist_set_fastscroll_to_bottom(c.list, true);
	/* See-through in the light appearance too, as the Queue's list. */

	c.bm = bmlist_create(&c.pg, LIST_TOP, c.tabs.line[BMTABS_BOOKMARKS], chapters_page_close);
	c.pg.ready = c.pg.ready && c.list != NULL && c.bm != NULL;
	if (!c.pg.ready) return;
	select_tab(BMTABS_FIRST);
}
