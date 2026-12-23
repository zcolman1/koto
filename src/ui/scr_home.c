#include "src/ui/scr_home.h"

#include <stdio.h>
#include <string.h>

#include "src/core/lang.h"
#include "src/ui/bookload.h"
#include "src/ui/bookprog.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/hub.h"
#include "src/ui/kit.h"
#include "src/ui/minibar.h"
#include "src/ui/nav.h"
#include "src/ui/scr_more.h"
#include "src/ui/theme.h"
#include "src/ui/ui.h"

/* The hub (spec 6.3): six rows under the large title. */
enum { ROW_LIBRARY, ROW_BOOKS, ROW_STREAMING, ROW_MORE, ROW_DAC, ROW_SETTINGS, N_ROWS };
/* With a mini player's place under it Home's title takes 14 px less than the bar's, so the six rows end at
 * KIT_CONTENT_BOTTOM. */
#define MINI_TITLE_H (KIT_TOPBAR_H - 14)
#define LINE_CAP 256

static struct {
	nav_screen_t scr;
	lv_obj_t *title;
	lv_obj_t *row[N_ROWS];
	char line[N_ROWS][LINE_CAP]; /* what each row shows, so a refresh that changes nothing sets nothing */
	bool line_set[N_ROWS];
	bool dim[N_ROWS]; /* needs the card, and there is no library */
} home;

/* The rows, top to bottom: the same with a library or without (the card's rows are dimmed then). */
static const int row_order[N_ROWS] = {ROW_LIBRARY, ROW_BOOKS, ROW_STREAMING, ROW_DAC, ROW_MORE, ROW_SETTINGS};

/* The card message (no library): under the last row, the card state's text and button side by side
 * (its title is the dimmed rows' line); the mini player, with nothing to play, gives it the room
 * (minibar_set). With Now Playing a swipe away there is none: the rows fill the page, and the dimmed ones say it all. */
#define CARD_GAP 16
#define CARD_GUTTER 32
#define CARD_BUTTON_W 160

static struct {
	lv_obj_t *box, *text, *button, *button_label; /* box NULL: a library is open */
	ui_card_t page;
	const char *title; /* the state, as the dimmed rows' line */
	bool says; /* a text or a button to show (home_card) */
} card;

static void on_row(lv_event_t *e) {
	screen_id_t id = (screen_id_t)(intptr_t)lv_event_get_user_data(e);
	const ui_actions_t *a = ui_actions();
	if (!ui_library() && (id == SCR_LIBRARY || id == SCR_BOOKS)) {
		/* A dimmed row takes a tap only on the error page: Retry, as the message's button (home_card). */
		if (card.page == UI_CARD_ERROR && a && a->card_retry) a->card_retry();
		return;
	}
	nav_go(id, 0);
}

/* Setting a row's line lays the page out, so it is set only when the text is new. */
static void set_line_role(int i, const char *line, role_t role) {
	if (!home.row[i] || (home.line_set[i] && strcmp(home.line[i], line) == 0)) return;
	snprintf(home.line[i], LINE_CAP, "%s", line);
	home.line_set[i] = true;
	kit_hub_row_set(home.row[i], line, role, NULL);
}

static void set_line(int i, const char *line) {
	set_line_role(i, line, ROLE_TEXT_DIM);
}

/* Audiobooks: the book played last and what is left of it, else how many books there are. */
static void refresh_books(library_t *lib) {
	char line[LINE_CAP], key[512], left[64];
	lib_book_t book;
	userdata_book_t saved;
	if (bookload_latest(lib, key, sizeof key, &saved, &book)) {
		uint64_t done, total;
		bookload_progress(lib, &book, &saved, &done, &total);
		bookprog_left_short(left, sizeof left, done, total, saved.finished);
		hub_books_line(line, sizeof line, book.title, left, 0);
	} else {
		hub_books_line(line, sizeof line, NULL, NULL, library_book_count(lib));
	}
	set_line(ROW_BOOKS, line);
}

static void refresh_lines(void) {
	library_t *lib = ui_library();
	if (!lib) return; /* the card state sets the lines (home_card) */
	char line[LINE_CAP];
	size_t albums, tracks;
	library_music_counts(lib, &albums, &tracks); /* not library_counts: the artists and books are not shown */
	hub_library_line(line, sizeof line, albums, tracks);
	set_line(ROW_LIBRARY, line);
	refresh_books(lib);
}

/* More: "Receiving 3 of 12" while LocalSend runs a session, else the ambient sound playing, else no line. */
void home_more_changed(void) {
	char line[LINE_CAP];
	more_ls_line(line, sizeof line);
	if (!line[0]) more_amb_line(line, sizeof line);
	set_line(ROW_MORE, line);
}

/* DAC mode: "USB" or "Bluetooth" while that mode is on, else no line. It works without a card. */
void home_dac_changed(void) {
	const ui_actions_t *a = ui_actions();
	ui_dac_state_t st = {0};
	ui_btdac_state_t bt = {0};
	if (a && a->dac_state) a->dac_state(&st);
	if (a && a->btdac_state) a->btdac_state(&bt);
	set_line(ROW_DAC, st.on || st.starting ? "USB" : bt.on || bt.starting ? tr("Bluetooth") : "");
}

static void home_show(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	(void)scroll_y;
	refresh_lines();
	home_dac_changed();
	home_more_changed();
}

static bool home_visible(void) {
	return !lv_obj_has_flag(home.scr.root, LV_OBJ_FLAG_HIDDEN);
}

static void home_changed(void) {
	if (home_visible()) refresh_lines();
}

/* A book's place was saved (every 30 s while one plays): only the Audiobooks line can say something new; the music's
 * counts are COUNT queries over the whole library. */
static void home_book_saved(void) {
	library_t *lib = ui_library();
	if (lib && home_visible()) refresh_books(lib);
}

static int32_t home_scroll_y(void) {
	return 0;
}

/* ---- the card message: under the rows, without a library ----------------------- */

static void on_card_button(lv_event_t *e) {
	(void)e;
	const ui_actions_t *a = ui_actions();
	if (!a) return;
	if (card.page == UI_CARD_ERROR && a->card_retry) a->card_retry();
}

/* A line and a button beside it, under the rows; empty until ui_card. */
static void make_card_page(lv_obj_t *root) {
	card.box = lv_obj_create(root);
	lv_obj_remove_style_all(card.box);
	lv_obj_set_size(card.box, 480 - 2 * CARD_GUTTER, LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(card.box, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(card.box, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_column(card.box, 16, 0);
	lv_obj_remove_flag(card.box, LV_OBJ_FLAG_SCROLLABLE);

	card.text = lv_label_create(card.box);
	style_text(card.text, type_secondary, ROLE_TEXT_DIM);
	lv_obj_set_flex_grow(card.text, 1);
	lv_obj_set_style_max_height(card.text, lv_font_get_line_height(type_secondary), 0);
	/* One line (an error's detail can be long), so the six rows and the button fit above the bottom. */
	lv_label_set_long_mode(card.text, LV_LABEL_LONG_MODE_DOTS);
	lv_obj_set_style_text_align(card.text, LV_TEXT_ALIGN_CENTER, 0);

	card.button = kit_button(card.box, KIT_BUTTON_SECONDARY, NULL, "", 0, 0, CARD_BUTTON_W, on_card_button, NULL);
	card.button_label = kit_button_label(card.button);
	home_card(UI_CARD_WAIT, NULL);
}

static char card_text[160]; /* the message as last set, for the LocalSend page's detail line */

const char *home_card_text(void) {
	return card_text;
}

void home_mini_shown(bool shown) {
	if (card.box) lv_obj_set_flag(card.box, LV_OBJ_FLAG_HIDDEN, !card.says || shown || nav_np_swipe());
}

/* The dimmed rows (those that need the card) give the state as their line, and on the error page they are Retry: the
 * message's button is under the mini player while Spotify's track shows (home_mini_shown), and with Now Playing a swipe
 * away there is no message, so there the line says Retry too. */
static void card_rows(void) {
	char line[LINE_CAP];
	bool error = card.page == UI_CARD_ERROR;
	if (error && nav_np_swipe()) snprintf(line, sizeof line, "%s \xc2\xb7 %s", card.title, tr("Retry"));
	else snprintf(line, sizeof line, "%s", card.title);
	for (int i = 0; i < N_ROWS; i++) {
		if (!home.dim[i]) continue;
		lv_obj_remove_flag(home.row[i], LV_OBJ_FLAG_CLICKABLE); /* a line set on a row that takes taps is painted as an enabled one's */
		set_line(i, line);
		lv_obj_set_flag(home.row[i], LV_OBJ_FLAG_CLICKABLE, error);
	}
}

void home_card(ui_card_t page, const char *detail) {
	card.page = page;
	const char *title = "", *text = "", *button = NULL;
	switch (page) {
	case UI_CARD_NONE: title = tr("No card"); text = tr("Insert a card"); break;
	case UI_CARD_ERROR: title = tr("Card can't be read"); text = detail ? detail : ""; button = tr("Retry"); break;
	case UI_CARD_COMPUTER: title = tr("Connected to computer"); break; /* ejected from the Control Panel */
	case UI_CARD_ONLINE:
	case UI_CARD_WAIT: break;
	}
	snprintf(card_text, sizeof card_text, "%s", text[0] ? text : title);
	if (!card.box) return; /* a library is open: the rows stay on */
	card.title = title;
	card_rows();
	lv_label_set_text(card.text, text);
	if (text[0]) lv_obj_remove_flag(card.text, LV_OBJ_FLAG_HIDDEN);
	else lv_obj_add_flag(card.text, LV_OBJ_FLAG_HIDDEN);
	if (button) {
		lv_label_set_text(card.button_label, button);
		lv_obj_remove_flag(card.button, LV_OBJ_FLAG_HIDDEN);
	} else {
		lv_obj_add_flag(card.button, LV_OBJ_FLAG_HIDDEN);
	}
	card.says = text[0] || button;
	home_mini_shown(minibar_shown());
}

/* The title, centred in its place at the top, then the rows and the card message under it. With no mini player the rows
 * share out the page to its end, and there is no message. */
void home_place(void) {
	int32_t y = nav_np_swipe() ? KIT_TOPBAR_H : MINI_TITLE_H;
	int32_t row_h = kit_hub_row_h();
	lv_obj_set_y(home.title, (y - lv_font_get_line_height(type_display)) / 2);
	for (int k = 0; k < N_ROWS; k++, y += row_h) {
		lv_obj_set_y(home.row[row_order[k]], y);
		kit_hub_row_set_height(home.row[row_order[k]], row_h);
	}
	if (!card.box) return;
	lv_obj_align(card.box, LV_ALIGN_TOP_MID, 0, y + CARD_GAP);
	card_rows();
	home_mini_shown(minibar_shown());
}

void home_create(void) {
	lv_obj_t *root = nav_make_root();
	home.scr = (nav_screen_t){
		.root = root,
		.show = home_show,
		.scroll_y = home_scroll_y,
		.library_changed = home_changed,
		.book_saved = home_book_saved,
	};
	lv_obj_t *header = nav_header(root, tr("Home"), false);
	/* The title is large, in the bar's place; the bar keeps it only as the next page's back label. */
	nav_header_set_large_title(header, true);
	home.title = kit_large_title(root, tr("Home"), 0);

	/* card: the row needs the card (the library); without one it is dimmed. */
	static const struct {
		const char *glyph, *name;
		screen_id_t target;
		bool card;
	} defs[N_ROWS] = {
		[ROW_LIBRARY] = {ICON_MUSIC_NOTES, TR_MARK("Library"), SCR_LIBRARY, true},
		[ROW_BOOKS] = {ICON_BOOKS, TR_MARK("Audiobooks"), SCR_BOOKS, true},
		[ROW_STREAMING] = {ICON_GLOBE, TR_MARK("Online"), SCR_STREAMING, false},
		[ROW_MORE] = {ICON_DOTS_THREE, TR_MARK("More"), SCR_MORE, false},
		[ROW_DAC] = {ICON_USB, TR_MARK("DAC"), SCR_DAC, false},
		[ROW_SETTINGS] = {ICON_GEAR_SIX, TR_MARK("Settings"), SCR_SETTINGS, false},
	};
	bool library = ui_library() != NULL;
	for (int k = 0; k < N_ROWS; k++) {
		int i = row_order[k];
		home.row[i] = kit_hub_row(root, defs[i].glyph, tr(defs[i].name), 0, k == N_ROWS - 1, on_row,
			(void *)(intptr_t)defs[i].target);
		home.dim[i] = !library && defs[i].card;
		if (home.dim[i]) kit_hub_row_set_enabled(home.row[i], false);
	}
	if (!library) make_card_page(root);
	home_place();
	nav_register(SCR_HOME, &home.scr);
	home_dac_changed();
}
