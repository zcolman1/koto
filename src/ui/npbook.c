#include "src/ui/npbook.h"

#include <stdio.h>
#include <string.h>

#include "src/app/bookspeed.h"
#include "src/ui/bookprog.h"
#include "src/ui/fonts/fonts.h"
#include "src/core/lang.h"
#include "src/core/prefs.h"
#include "src/ui/fmt.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/kit.h"
#include "src/ui/sheet.h"
#include "src/ui/sleepsheet.h"
#include "src/ui/style.h"
#include "src/ui/theme.h"

#define W 480
#define TRANSPORT_Y 644 /* the rings' centre, on the transport row */
#define RING 72         /* the rings' targets */
#define ROW_Y 718       /* the bottom row: y 718-782 */
#define ROW_H 64
#define BAR_X 16        /* the Chapters bar: x 16-312 */
#define BAR_W 296
#define SPEED_X 320     /* the speed button: x 320-388 */
#define SLEEP_X 396     /* the sleep button: x 396-464 */
#define BUTTON_W 68
#define INK_OPA 23      /* 9 %: the Up next bar's look */

static const int speeds[] = {100, 125, 150, 200}; /* the Speed sheet's presets: with the stepper, it fits without scrolling */
#define N_SPEEDS (sizeof speeds / sizeof speeds[0])

static struct {
	bool ready;
	struct {
		lv_obj_t *obj;
		unsigned kinds; /* the kinds it shows for: bits 1 << NPBOOK_BOOK, 1 << NPBOOK_EPISODE */
	} widgets[9]; /* what npbook_show shows or hides */
	size_t n_widgets;
	lv_obj_t *bookmark; /* the bookmark button: shown with a user.db, so not in widgets */
	lv_obj_t *kind, *left, *line, *bar, *bar_count, *bar_next, *speed, *speed_label, *sleep, *moon;
	lv_obj_t *rings[2];
	lv_obj_t *upnext, *upnext_text; /* an episode's Up next bar, in the Chapters bar's place */

	/* As of the last update: the place in the chapter then and the book's time left then (by
	 * the speed), so a position moves the time left on without a call to the app. */
	uint64_t base_ms, base_left_ms;
	int speed_x100;
	int speed_open; /* the speed when the Speed sheet opened */
} nb;

static void set_text(lv_obj_t *l, const char *t) {
	const char *old = lv_label_get_text(l);
	if (!old || strcmp(old, t) != 0) lv_label_set_text(l, t);
}

static lv_obj_t *box(lv_obj_t *parent, int x, int y, int w, int h) {
	lv_obj_t *o = lv_obj_create(parent);
	lv_obj_remove_style_all(o);
	lv_obj_set_pos(o, x, y);
	lv_obj_set_size(o, w, h);
	lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	return o;
}

static lv_obj_t *target(lv_obj_t *parent, int x, int y, int w, int h, lv_event_cb_t cb) {
	lv_obj_t *o = box(parent, x, y, w, h);
	lv_obj_add_flag(o, LV_OBJ_FLAG_CLICKABLE);
	if (cb) lv_obj_add_event_cb(o, cb, LV_EVENT_CLICKED, NULL);
	return o;
}

/* A one-line label, its top at y. */
static lv_obj_t *label_at(lv_obj_t *parent, const lv_font_t *font, role_t role, int x, int y, int w) {
	lv_obj_t *l = lv_label_create(parent);
	style_text(l, font, role);
	lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
	lv_obj_set_size(l, w, lv_font_get_line_height(font));
	lv_obj_set_pos(l, x, y);
	lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);
	return l;
}

static lv_obj_t *label_mid(lv_obj_t *parent, const lv_font_t *font, role_t role, int cy) {
	lv_obj_t *l = label_at(parent, font, role, 80, cy - lv_font_get_line_height(font) / 2, 320);
	lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
	return l;
}

static lv_obj_t *icon(lv_obj_t *parent, const lv_font_t *font, const char *glyph, role_t role) {
	lv_obj_t *l = lv_label_create(parent);
	style_text(l, font, role);
	lv_label_set_text(l, glyph);
	lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);
	return l;
}

/* The bottom row's look: the text colour at 9 % over the gradient, as the Up next bar. */
static lv_obj_t *row_button(lv_obj_t *page, int x, int w, lv_event_cb_t cb) {
	lv_obj_t *o = target(page, x, ROW_Y, w, ROW_H, cb);
	lv_obj_set_style_radius(o, KIT_R_BUTTON, 0);
	style_bg(o, ROLE_TEXT);
	lv_obj_set_style_bg_opa(o, INK_OPA, 0);
	kit_press_ink(o, KIT_INK_PRESSED);
	return o;
}

#define BOOK (1u << NPBOOK_BOOK)
#define EPISODE (1u << NPBOOK_EPISODE)

static void keep(lv_obj_t *o, unsigned kinds) {
	if (nb.n_widgets < sizeof nb.widgets / sizeof nb.widgets[0]) {
		nb.widgets[nb.n_widgets].obj = o;
		nb.widgets[nb.n_widgets++].kinds = kinds;
	}
	lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
}

/* ---- the rings ------------------------------------------------------------- */

static void skip(int ms) {
	const ui_actions_t *a = ui_actions();
	if (a && a->book_skip) a->book_skip(ms);
}

static int skip_s(bool forward) {
	return bookspeed_skip_s(prefs_get(forward ? "book.forward_s" : "book.back_s", NULL), forward);
}

static void on_back(lv_event_t *e) {
	(void)e;
	skip(-skip_s(false) * 1000);
}

static void on_ahead(lv_event_t *e) {
	(void)e;
	skip(skip_s(true) * 1000);
}

/* A ring arrow with room for its seconds in the middle (npbook_skips_changed), on a 72 px target centred at x cx. */
static lv_obj_t *ring(lv_obj_t *page, int cx, const char *glyph, lv_event_cb_t cb) {
	lv_obj_t *t = target(page, cx - RING / 2, TRANSPORT_Y - RING / 2, RING, RING, cb);
	kit_press_fade(t);
	lv_obj_center(icon(t, &icons_r56, glyph, ROLE_TEXT));
	icon(t, type_np_caption, "", ROLE_TEXT);
	return t;
}

/* ---- the Speed sheet ------------------------------------------------------- */

static int current_speed(void) {
	const ui_actions_t *a = ui_actions();
	return a && a->book_speed ? a->book_speed() : 100;
}

static void set_speed(int x100, bool save) {
	const ui_actions_t *a = ui_actions();
	if (a && a->book_set_speed) a->book_set_speed(x100, save);
}

/* The stepper's value and the presets' ticks follow the speed while the sheet stays open. */
static void show_speed(int v) {
	char text[16];
	bookspeed_format(text, sizeof text, v);
	sheet_set_row_text(0, text);
	for (size_t i = 0; i < N_SPEEDS; i++) sheet_set_checked(1 + i, speeds[i] == v);
}

/* A step or a preset applies at once (the app merges steps) and the sheet stays open; the close
 * keeps what was reached and saves it (nothing to send when it is where it began). */
static void on_speed_choice(void *ud, int choice) {
	(void)ud;
	if (choice == SHEET_STEP_DOWN || choice == SHEET_STEP_UP) {
		int v = bookspeed_step(current_speed(), choice == SHEET_STEP_UP ? 1 : -1);
		set_speed(v, false);
		show_speed(v);
	} else if (choice >= 1 && (size_t)choice <= N_SPEEDS) {
		set_speed(speeds[choice - 1], false);
		show_speed(speeds[choice - 1]);
	} else if (current_speed() != nb.speed_open) {
		set_speed(current_speed(), true);
	}
}

static void on_speed(lv_event_t *e) {
	(void)e;
	int cur = nb.speed_open = current_speed();
	char value[16], names[N_SPEEDS][16];
	sheet_row_t rows[1 + N_SPEEDS];
	bookspeed_format(value, sizeof value, cur);
	rows[0] = (sheet_row_t){.kind = SHEET_ROW_STEPPER, .text = value};
	for (size_t i = 0; i < N_SPEEDS; i++) {
		bookspeed_format(names[i], sizeof names[i], speeds[i]);
		rows[1 + i] = (sheet_row_t){.kind = SHEET_ROW_CHECK, .text = names[i], .checked = speeds[i] == cur};
	}
	sheet_set_keep_open();
	sheet_open_rows(tr("Speed"), rows, 1 + N_SPEEDS, on_speed_choice, NULL);
}

/* ---- the Sleep timer sheet ------------------------------------------------- */

static void on_sleep(lv_event_t *e) {
	(void)e;
	sleepsheet_open(false);
}

/* ---- the bookmark button --------------------------------------------------- */

void npbook_bookmark(void) {
	const ui_actions_t *a = ui_actions();
	if (!a || !a->book_bookmark_add) return;
	uint64_t chapter_ms = 0;
	switch (a->book_bookmark_add(&chapter_ms)) {
	case UI_BOOKMARK_SAVED: {
		char at[16];
		fmt_duration(at, sizeof at, chapter_ms);
		/* TR: toast; %s is the position in the chapter, "12:03". */
		ui_toast(tr("Bookmark saved \xC2\xB7 %s"), at);
		break;
	}
	case UI_BOOKMARK_NEAR: ui_toast(tr("Already bookmarked")); break;
	case UI_BOOKMARK_FAILED: ui_toast(tr("Could not save the bookmark")); break;
	}
}

static void on_bookmark(lv_event_t *e) {
	(void)e;
	npbook_bookmark();
}

/* ---- building and binding -------------------------------------------------- */

void npbook_create(lv_obj_t *page) {
	/* The top line, in place of "PLAYING FROM" and the source. */
	nb.kind = label_mid(page, type_np_caption, ROLE_NP_DIM, 18);
	lv_obj_set_style_text_letter_space(nb.kind, 1, 0);
	lv_label_set_text(nb.kind, tr("AUDIOBOOK"));
	keep(nb.kind, BOOK);
	nb.left = label_mid(page, type_np_headline, ROLE_TEXT, 44);
	keep(nb.left, BOOK);

	/* Under the title, in place of the artist. */
	nb.line = label_at(page, type_np_body, ROLE_NP_DIM, 40, 516, 344);
	keep(nb.line, BOOK);

	/* The rings, in place of shuffle and repeat. */
	keep(nb.rings[0] = ring(page, 56, ICON_ARROW_COUNTER_CLOCKWISE, on_back), BOOK | EPISODE);
	keep(nb.rings[1] = ring(page, 424, ICON_ARROW_CLOCKWISE, on_ahead), BOOK | EPISODE);

	/* The bottom row, in place of Up next. The Chapters bar's tap is the Chapters sheet's. */
	nb.bar = row_button(page, BAR_X, BAR_W, NULL);
	nb.bar_count = label_at(nb.bar, type_np_caption, ROLE_NP_DIM, 16, 8, BAR_W - 32);
	lv_obj_set_style_text_letter_space(nb.bar_count, 1, 0);
	nb.bar_next = label_at(nb.bar, type_np_secondary, ROLE_TEXT, 16, 31, BAR_W - 32);
	keep(nb.bar, BOOK);
	/* An episode's Up next bar, in its place: music's bar narrowed. Its tap is the Queue's. */
	nb.upnext = row_button(page, BAR_X, BAR_W, NULL);
	lv_obj_t *un = label_at(nb.upnext, type_np_caption, ROLE_NP_DIM, 16, 8, BAR_W - 76);
	lv_obj_set_style_text_letter_space(un, 1, 0);
	lv_label_set_text(un, tr("UP NEXT"));
	nb.upnext_text = label_at(nb.upnext, type_np_secondary, ROLE_TEXT, 16, 31, BAR_W - 76); /* clear of the glyph */
	lv_obj_align(icon(nb.upnext, &icons_r28, ICON_QUEUE, ROLE_NP_DIM), LV_ALIGN_RIGHT_MID, -16, 0);
	keep(nb.upnext, EPISODE);
	nb.speed = row_button(page, SPEED_X, BUTTON_W, on_speed);
	nb.speed_label = icon(nb.speed, type_np_headline, "1\xC3\x97", ROLE_TEXT);
	lv_obj_center(nb.speed_label);
	keep(nb.speed, BOOK | EPISODE);
	nb.sleep = row_button(page, SLEEP_X, BUTTON_W, on_sleep);
	nb.moon = icon(nb.sleep, &icons_r28, ICON_MOON, ROLE_NP_DIM);
	lv_obj_center(nb.moon);
	keep(nb.sleep, BOOK | EPISODE);

	/* The bookmark button, on the heart's spot (a book or an episode hides the heart). */
	nb.bookmark = target(page, 392, 481, 64, 64, on_bookmark);
	kit_press_fade(nb.bookmark);
	lv_obj_center(icon(nb.bookmark, &icons_r32, ICON_BOOKMARK_SIMPLE, ROLE_NP_DIM));
	lv_obj_add_flag(nb.bookmark, LV_OBJ_FLAG_HIDDEN);
	nb.speed_x100 = 100;
	nb.ready = true;
	npbook_skips_changed();
}

void npbook_skips_changed(void) {
	if (!nb.ready) return;
	for (int i = 0; i < 2; i++) {
		char secs[16];
		snprintf(secs, sizeof secs, "%d", skip_s(i == 1));
		lv_obj_t *n = lv_obj_get_child(nb.rings[i], 1); /* over the arrow (ring) */
		lv_label_set_text(n, secs);
		lv_obj_center(n);
	}
}

void npbook_show(int kind) {
	if (!nb.ready) return;
	for (size_t i = 0; i < nb.n_widgets; i++)
		lv_obj_set_flag(nb.widgets[i].obj, LV_OBJ_FLAG_HIDDEN, !(nb.widgets[i].kinds & (1u << kind)));
	lv_obj_set_flag(nb.bookmark, LV_OBJ_FLAG_HIDDEN, !(kind != NPBOOK_MUSIC && ui_userdata()));
}

/* "7 h 40 min left": what was left at the update, less what has been heard since, by the speed. */
static void paint_left(uint64_t chapter_ms) {
	uint64_t left = nb.base_left_ms;
	if (chapter_ms > nb.base_ms) {
		uint64_t heard = (chapter_ms - nb.base_ms) * 100 / (uint64_t)nb.speed_x100;
		left = heard < left ? left - heard : 0;
	} else {
		left += (nb.base_ms - chapter_ms) * 100 / (uint64_t)nb.speed_x100; /* a seek back */
	}
	char text[64];
	bookprog_left_short(text, sizeof text, 0, left, false);
	set_text(nb.left, text);
}

void npbook_update(const ui_np_t *n) {
	if (!nb.ready) return;
	nb.base_ms = n->chapter_ms;
	nb.base_left_ms = n->book_left_ms;
	nb.speed_x100 = n->speed_x100 > 0 ? n->speed_x100 : 100;
	paint_left(n->chapter_ms);

	char text[192], shown[160], ch[64];
	const char *title = n->chapter_title ? fmt_shown_name(n->chapter_title, shown, sizeof shown) : "";
	/* TR: the short chapter label on Now Playing, "Ch. 3". */
	snprintf(ch, sizeof ch, tr("Ch. %zu"), n->chapter + 1);
	if (!n->chapters) text[0] = '\0';
	else if (title[0]) snprintf(text, sizeof text, "%s \xC2\xB7 %s", ch, title);
	else snprintf(text, sizeof text, "%s", ch);
	set_text(nb.line, text);

	if (n->chapters) snprintf(text, sizeof text, tr("CHAPTER %1$zu OF %2$zu"), n->chapter + 1, n->chapters);
	else text[0] = '\0';
	set_text(nb.bar_count, text);
	const ui_actions_t *a = ui_actions();
	ui_chapter_t next;
	if (n->chapter + 1 < n->chapters && a && a->book_chapter_get && a->book_chapter_get(n->chapter + 1, &next))
		snprintf(text, sizeof text, tr("Next: %s"), fmt_shown_name(next.title, shown, sizeof shown));
	else snprintf(text, sizeof text, "%s", n->chapters ? tr("Last chapter") : "");
	set_text(nb.bar_next, text);

	bookspeed_format(text, sizeof text, nb.speed_x100);
	set_text(nb.speed_label, text);
	lv_obj_center(nb.speed_label);
	style_apply(nb.speed_label, PROP_TEXT, nb.speed_x100 != 100 ? ROLE_ACCENT : ROLE_TEXT, 0);
	style_apply(nb.moon, PROP_TEXT, n->sleeping ? ROLE_ACCENT : ROLE_NP_DIM, 0);
}

void npbook_position(uint64_t chapter_ms) {
	if (nb.ready) paint_left(chapter_ms);
}

lv_obj_t *npbook_chapters_bar(void) {
	return nb.bar;
}

lv_obj_t *npbook_upnext_bar(void) {
	return nb.upnext;
}

void npbook_upnext(const char *text) {
	if (nb.ready) set_text(nb.upnext_text, text);
}

void npbook_set_header_opa(lv_opa_t opa) {
	if (!nb.ready) return;
	lv_obj_set_style_opa(nb.kind, opa, 0);
	lv_obj_set_style_opa(nb.left, opa, 0);
}

void npbook_set_rings_opa(lv_opa_t opa) {
	if (!nb.ready) return;
	for (int i = 0; i < 2; i++) lv_obj_set_style_opa(nb.rings[i], opa, 0);
}
