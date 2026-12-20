#include "src/ui/bmlist.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "src/core/lang.h"
#include "src/ui/fmt.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/overscroll.h"
#include "src/ui/podhold.h"
#include "src/ui/sheet.h"
#include "src/ui/style.h"
#include "src/ui/theme.h"
#include "src/ui/ui.h"
#include "src/ui/vlist.h"

#define W 480
#define H 800
#define ROW_H 72
#define TEXT_X 16
#define AT_RIGHT 456 /* the place's right edge */
#define AT_W 96
#define TAB_H (SHEETPAGE_LIST_TOP - SHEETPAGE_STRIP_H)
#define DATE_MIN 1577836800 /* 2020-01-01: an earlier date means the R1's clock was not set */

struct bmlist {
	const sheetpage_t *pg;
	lv_obj_t *body, *line;
	vlist_t *list;
	lv_obj_t *empty[2]; /* shown while there are none */
	size_t hold_i;      /* the bookmark whose Delete sheet is open */
	char hold_key[512]; /* the book playing then (an episode queue's key follows the episode playing) */
	void (*closed)(void);
};

/* ---- the bookmarks, through the actions ------------------------------------------ */

size_t bmlist_count(void) {
	const ui_actions_t *a = ui_actions();
	return a && a->book_bookmark_count ? a->book_bookmark_count() : 0;
}

static bool bm_at(size_t i, ui_bookmark_t *out) {
	const ui_actions_t *a = ui_actions();
	return a && a->book_bookmark_get && a->book_bookmark_get(i, out);
}

/* An episode's bookmarks: its one "chapter" is the episode, never named. */
static bool episode(void) {
	const char *key = ui_playing_book();
	return key && strncmp(key, "pod:", 4) == 0;
}

/* "Ch. 3 · The Harbour", or "Ch. 3" when the chapter has no name of its own (the list calls it "Chapter 3"). */
static void book_first_line(char *out, size_t cap, const ui_bookmark_t *b) {
	char plain[24];
	snprintf(plain, sizeof plain, "Chapter %zu", b->chapter + 1);
	if (!b->title[0] || strcmp(b->title, plain) == 0) snprintf(out, cap, tr("Ch. %zu"), b->chapter + 1);
	/* TR: %2$s is the chapter's own title (data). */
	else snprintf(out, cap, tr("Ch. %1$zu \xC2\xB7 %2$s"), b->chapter + 1, b->title);
}

/* ---- the list ---------------------------------------------------------------------- */

void bmlist_refresh(bmlist_t *bl) {
	if (!bl) return;
	size_t n = bmlist_count();
	vlist_set_count(bl->list, n);
	/* A delete at the foot: back in range. LVGL bounds a scroll by its move, and to the place it is at is no move. */
	int32_t y = vlist_scroll_y(bl->list);
	vlist_scroll_to(bl->list, 0);
	vlist_scroll_to(bl->list, y);
	if (bl->line) {
		char text[96];
		if (n) snprintf(text, sizeof text, trn("%zu saved", "%zu saved", (long)n), n);
		else snprintf(text, sizeof text, "%s", tr("None yet"));
		sheetpage_set_text(bl->line, text);
	}
	for (int i = 0; i < 2; i++) lv_obj_set_flag(bl->empty[i], LV_OBJ_FLAG_HIDDEN, n != 0);
}

void bmlist_show(bmlist_t *bl, bool on) {
	if (!bl) return;
	lv_obj_set_flag(bl->body, LV_OBJ_FLAG_HIDDEN, !on);
	if (!on) return;
	bmlist_refresh(bl);
	vlist_scroll_to(bl->list, 0);
}

int32_t bmlist_scroll_y(bmlist_t *bl) {
	return bl ? vlist_scroll_y(bl->list) : 0;
}

bool bmlist_fastscroll_hit(bmlist_t *bl, int32_t x, int32_t y) {
	return bl && vlist_fastscroll_hit(bl->list, x, y);
}

/* A row's children, in their order: the first line, the date, the place in the chapter (a book's only). */
static void bind_row(void *ud, lv_obj_t *row, size_t i) {
	(void)ud;
	sheetpage_fit_row(row, 0, TEXT_X, W - AT_RIGHT + AT_W);
	lv_obj_t *first = lv_obj_get_child(row, 0), *date = lv_obj_get_child(row, 1), *at = lv_obj_get_child(row, 2);
	ui_bookmark_t b;
	if (!bm_at(i, &b)) b = (ui_bookmark_t){0};
	bool ep = episode();
	char text[224];
	if (ep) fmt_duration(text, sizeof text, b.chapter_ms);
	else book_first_line(text, sizeof text, &b);
	sheetpage_set_text(first, text);
	int32_t body_h = lv_font_get_line_height(type_np_body), sec_h = lv_font_get_line_height(type_np_secondary);
	bool dated = b.added >= DATE_MIN;
	lv_obj_set_flag(date, LV_OBJ_FLAG_HIDDEN, !dated);
	if (dated) {
		podhold_date(text, sizeof text, b.added, (int64_t)time(NULL));
		sheetpage_set_text(date, text);
	}
	lv_obj_set_y(first, dated ? (ROW_H - body_h - sec_h) / 2 : (ROW_H - body_h) / 2);
	lv_obj_set_y(date, (ROW_H - body_h - sec_h) / 2 + body_h);
	lv_obj_set_flag(at, LV_OBJ_FLAG_HIDDEN, ep);
	if (!ep) {
		fmt_duration(text, sizeof text, b.chapter_ms);
		sheetpage_set_text(at, text);
	}
}

static void on_tap(lv_event_t *e) {
	bmlist_t *bl = lv_event_get_user_data(e);
	if (!bl->pg->open) return;
	size_t i = vlist_index_of(lv_event_get_current_target(e));
	const ui_actions_t *a = ui_actions();
	if (i < bmlist_count() && a && a->book_bookmark_goto) a->book_bookmark_goto(i);
	if (bl->closed) bl->closed();
}

/* The Delete sheet closed: choice 0 deletes, anything else leaves it. The count is checked again, as the
 * bookmarks may have changed under the sheet; another book (another episode) playing now has others: none goes. */
static void on_delete(void *ud, int choice) {
	bmlist_t *bl = ud;
	const ui_actions_t *a = ui_actions();
	const char *key = ui_playing_book();
	if (choice != 0 || bl->hold_i >= bmlist_count() || !a || !a->book_bookmark_delete) return;
	if (strcmp(bl->hold_key, key ? key : "") != 0) return;
	a->book_bookmark_delete(bl->hold_i);
	bmlist_refresh(bl);
}

/* The sheet's title is the place: "Ch. 3 · 4:05" in a book, "4:05" in an episode. */
static void on_hold(lv_event_t *e) {
	bmlist_t *bl = lv_event_get_user_data(e);
	if (!bl->pg->open) return;
	size_t i = vlist_index_of(lv_event_get_current_target(e));
	ui_bookmark_t b;
	if (!bm_at(i, &b)) return;
	char title[96], time_text[24];
	fmt_duration(time_text, sizeof time_text, b.chapter_ms);
	if (episode()) snprintf(title, sizeof title, "%s", time_text);
	/* TR: %2$s is a time such as 4:05 (not a chapter title). */
	else snprintf(title, sizeof title, tr("Ch. %1$zu \xC2\xB7 %2$s"), b.chapter + 1, time_text);
	const char *const options[] = {tr("Delete bookmark")};
	bl->hold_i = i;
	const char *key = ui_playing_book();
	snprintf(bl->hold_key, sizeof bl->hold_key, "%s", key ? key : "");
	sheet_open(title, options, 1, on_delete, bl);
}

static lv_obj_t *make_row(void *ud, lv_obj_t *parent) {
	lv_obj_t *r = sheetpage_box(parent, 0, 0, W, ROW_H); /* the sheet's tint shows through, grey while pressed */
	style_apply(r, PROP_BG, ROLE_PRESSED, LV_STATE_PRESSED);
	lv_obj_add_flag(r, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(r, on_tap, LV_EVENT_SHORT_CLICKED, ud);
	lv_obj_add_event_cb(r, on_hold, LV_EVENT_LONG_PRESSED, ud);
	int32_t body_h = lv_font_get_line_height(type_np_body), sec_h = lv_font_get_line_height(type_np_secondary);
	sheetpage_label(r, type_np_body, ROLE_TEXT, TEXT_X, (ROW_H - body_h) / 2, AT_RIGHT - AT_W - 8 - TEXT_X);
	sheetpage_label(r, type_np_secondary, ROLE_TEXT_DIM, TEXT_X, (ROW_H - body_h - sec_h) / 2 + body_h,
	                AT_RIGHT - AT_W - 8 - TEXT_X);
	lv_obj_t *at = sheetpage_label(r, type_np_secondary, ROLE_TEXT_DIM, AT_RIGHT - AT_W, (ROW_H - sec_h) / 2, AT_W);
	lv_obj_set_style_text_align(at, LV_TEXT_ALIGN_RIGHT, 0);
	return r;
}

bmlist_t *bmlist_create(const sheetpage_t *pg, int32_t top, lv_obj_t *line, void (*closed)(void)) {
	bmlist_t *bl = calloc(1, sizeof *bl);
	if (!bl) return NULL;
	bl->pg = pg;
	bl->line = line;
	bl->closed = closed;
	bl->body = sheetpage_box(pg->root, 0, top, W, H - top);
	bl->list = vlist_create(bl->body, ROW_H, 0, make_row, bind_row, bl);
	lv_obj_add_flag(vlist_scroller(bl->list), OVERSCROLL_FLAG_NO_TOP_PULL); /* the sheet page's swipe down */
	if (!bl->list) {
		lv_obj_delete(bl->body);
		free(bl);
		return NULL;
	}
	vlist_set_bottom_pad(bl->list, 0); /* no mini player under the sheet */
	vlist_set_fastscroll(bl->list, NULL, NULL);
	vlist_set_fastscroll_to_bottom(bl->list, true);
	/* Two lines in the middle of the body, shown while there are none. */
	bl->empty[0] = sheetpage_centred(bl->body, type_np_headline, ROLE_TEXT, tr("No bookmarks yet"));
	lv_obj_align(bl->empty[0], LV_ALIGN_CENTER, 0, -24);
	bl->empty[1] = sheetpage_centred(bl->body, type_np_secondary, ROLE_TEXT_DIM,
	                                 tr("Tap the bookmark on Now Playing to save your place."));
	lv_obj_set_width(bl->empty[1], W - 64);
	lv_obj_set_style_text_align(bl->empty[1], LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_align(bl->empty[1], LV_ALIGN_CENTER, 0, 16);
	lv_obj_add_flag(bl->body, LV_OBJ_FLAG_HIDDEN);
	return bl;
}

/* ---- the tab band ------------------------------------------------------------------ */

static void on_tab(lv_event_t *e) {
	bmtabs_t *t = lv_event_get_user_data(e);
	int which = lv_event_get_current_target(e) == t->tab[BMTABS_BOOKMARKS] ? BMTABS_BOOKMARKS : BMTABS_FIRST;
	if (which != t->sel && t->picked) t->picked(which);
}

void bmtabs_create(bmtabs_t *t, lv_obj_t *root, const char *first, void (*picked)(int which)) {
	const char *const names[2] = {first, tr("Bookmarks")};
	t->picked = picked;
	for (int i = 0; i < 2; i++) {
		t->tab[i] = sheetpage_box(root, 16 + i * BMTABS_W, SHEETPAGE_STRIP_H, BMTABS_W, TAB_H);
		lv_obj_add_flag(t->tab[i], LV_OBJ_FLAG_CLICKABLE);
		lv_obj_add_event_cb(t->tab[i], on_tab, LV_EVENT_SHORT_CLICKED, t);
		sheetpage_two_lines(t->tab[i], 0, 0, TAB_H, BMTABS_W - 16, type_np_headline, ROLE_TEXT_DIM, type_np_secondary,
		                    ROLE_TEXT_DIM, &t->title[i], &t->line[i]);
		lv_label_set_text(t->title[i], names[i]);
	}
	bmtabs_select(t, BMTABS_FIRST);
}

void bmtabs_select(bmtabs_t *t, int which) {
	t->sel = which;
	for (int i = 0; i < 2; i++) style_apply(t->title[i], PROP_TEXT, i == which ? ROLE_TEXT : ROLE_TEXT_DIM, 0);
}
