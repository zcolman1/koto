#include "src/ui/scr_sp_lists.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lvgl_private.h" /* lv_text_encoded_next */
#include "src/core/lang.h"
#include "src/core/prefs.h"
#include "src/core/spproto.h"
#include "src/ui/albumhdr.h"
#include "src/ui/azstrip.h"
#include "src/ui/fmt.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/kit.h"
#include "src/ui/mosaic.h"
#include "src/ui/nav.h"
#include "src/ui/nowplaying.h"
#include "src/ui/origin.h"
#include "src/ui/pagebg.h"
#include "src/ui/pagehdr.h"
#include "src/ui/playbtn.h"
#include "src/ui/rows.h"
#include "src/ui/scr_pladd.h"
#include "src/ui/scr_spotify.h"
#include "src/ui/scr_spsearch.h"
#include "src/ui/sheet.h"
#include "src/ui/spinner.h"
#include "src/ui/style.h"
#include "src/ui/theme.h"
#include "src/ui/thumbs.h"
#include "src/ui/trackswipe.h"
#include "src/ui/ui.h"
#include "src/ui/vlist.h"
#include "src/ui/wallhdr.h"

/* Items from sp_list stay valid only until the next ui_spotify_changed: no screen here keeps a pointer past the
 * call that got it (a bind or a tap asks again and copies what it needs). */

#define KEY_CAP 96 /* "tidal:search:" and its text (LIB_SEARCH_MAX_BYTES), with room */
#define STATE_SEP '\x1f' /* between the key, the cover and the title in a SCR_SP_LIST route's state */
#define STATUS_PAD 20

/* One of the three screens' parts: the list, what stands in its place (a ring while it loads, or a line), and what it
 * last showed. */
typedef struct {
	nav_screen_t scr;
	lv_obj_t *header, *status, *spinner;
	int32_t top; /* the status and the ring are centred under this y of the body (the list's header, if it has one) */
	vlist_t *list;
	bool grid;
	size_t shown; /* the count the list was last given */
	size_t items; /* the items it shows (in the grid, two to a row) */
	ui_sp_list_t state;
	void (*retry)(void);
	sp_service_t svc; /* whose list it shows */
} view_t;

static view_t pl, al;

/* Albums' two views, the cover grid [0] and the list [1]; al.list is the one shown. The view is the library
 * Albums page's preference (albums.view), so both pages look alike. */
static struct {
	vlist_t *list[2];
	lv_obj_t *toggle_label;
} alv;

static bool visible(const view_t *v) {
	return v->scr.root && !lv_obj_has_flag(v->scr.root, LV_OBJ_FLAG_HIDDEN);
}

/* An album's cover flies between its page and the one under it, both hidden meanwhile (nav's hero): what comes then (late:
 * songs, covers, another track playing) is shown once it has landed. */
static bool flying, late;

static bool landed(void) {
	if (flying) late = true;
	return !flying;
}

/* A cover key as the art binds it; the picture is asked for when it is not there yet. */
static lib_album_t album_of(const ui_sp_item_t *it) {
	lib_album_t a = {0};
	snprintf(a.title, sizeof a.title, "%.*s", (int)sizeof a.title - 1, it->title);
	snprintf(a.artist, sizeof a.artist, "%.*s", (int)sizeof a.artist - 1, it->sub);
	snprintf(a.cover, sizeof a.cover, "%s", it->cover);
	return a;
}

static void want_cover(const char *key) {
	const ui_actions_t *a = ui_actions();
	if (key[0] && a && a->sp_cover) a->sp_cover(key);
}

static ui_sp_list_t read_list(const char *key, const ui_sp_item_t **items, size_t *n) {
	const ui_actions_t *a = ui_actions();
	*items = NULL;
	*n = 0;
	return a && a->sp_list ? a->sp_list(key, items, n) : UI_SP_FAILED;
}

bool sp_list_failed(const char *key, const char **line) {
	const ui_actions_t *a = ui_actions();
	ui_sp_fail_t why = UI_SP_FAIL_OTHER;
	bool failed = !a || !a->sp_list_failed || a->sp_list_failed(key, &why);
	*line = why == UI_SP_FAIL_WIFI_OFF ? tr("Wi-Fi is off")
			/* TR: A streaming service's list could not be loaded: Wi-Fi is not connected, or the service cannot be reached. */
			: why == UI_SP_FAIL_NETWORK ? tr("No connection. Tap to retry")
										: tr("Couldn't load. Tap to retry");
	return failed;
}

/* The service's own key for a list: "albums", "tidal:albums". One text at a time. */
static const char *svc_key(sp_service_t svc, const char *key) {
	static char k[KEY_CAP];
	snprintf(k, sizeof k, "%s%s", svc == SVC_TIDAL ? "tidal:" : "", key);
	return k;
}

/* ---- the status line and the ring --------------------------------------------------------- */

static void on_status(lv_event_t *e) {
	view_t *v = lv_event_get_user_data(e);
	if (v->retry) v->retry();
}

static void make_status(view_t *v, int32_t top) {
	lv_obj_t *body = lv_obj_get_parent(vlist_scroller(v->list));
	lv_obj_t *l = v->status = lv_label_create(body);
	style_text(l, type_body, ROLE_TEXT_DIM);
	lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
	lv_obj_set_width(l, 480 - 2 * KIT_MARGIN);
	lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_set_style_pad_ver(l, STATUS_PAD, 0);
	lv_obj_add_event_cb(l, on_status, LV_EVENT_CLICKED, v);
	lv_obj_add_flag(l, LV_OBJ_FLAG_HIDDEN);
	v->spinner = spinner_create_page(body);
	v->top = top;
}

/* A line in the list's place; with retry, a tap asks for the list again. */
static void show_line(view_t *v, const char *text, bool retry) {
	int32_t bottom = kit_content_bottom() - KIT_STATUS_H - KIT_TOPBAR_H;
	lv_label_set_text(v->status, text);
	lv_obj_set_flag(v->status, LV_OBJ_FLAG_CLICKABLE, retry);
	lv_obj_remove_flag(v->status, LV_OBJ_FLAG_HIDDEN);
	lv_obj_update_layout(v->status);
	lv_obj_set_pos(v->status, KIT_MARGIN, v->top + (bottom - v->top - lv_obj_get_height(v->status)) / 2);
}

static void set_status(view_t *v, ui_sp_list_t st, const char *key) {
	const char *line;
	v->state = st;
	spinner_set_page(v->spinner, st == UI_SP_LOADING, v->top);
	if (st == UI_SP_FAILED) {
		sp_list_failed(key, &line);
		show_line(v, line, true);
	} else {
		lv_obj_add_flag(v->status, LV_OBJ_FLAG_HIDDEN);
	}
}

/* A screen showing the failure does not ask again by itself (sp_list would), only its tap does, or the connection's
 * return: true while the failure stands, its line brought up to date (Wi-Fi turned off or on meanwhile). */
static bool still_failed(view_t *v, const char *key) {
	const char *line;
	if (v->state != UI_SP_FAILED || !sp_list_failed(key, &line)) return false;
	if (strcmp(lv_label_get_text(v->status), line) != 0) show_line(v, line, true);
	return true;
}

/* The list's count (rows, or pairs of cells in the grid) follows the items; unchanged, the rows are bound again. */
static void set_count(view_t *v, size_t items) {
	size_t rows = v->grid ? (items + 1) / 2 : items;
	v->items = items;
	if (rows != v->shown) {
		v->shown = rows;
		vlist_set_count(v->list, rows);
	} else {
		vlist_rebind(v->list);
	}
}

static void rebind(view_t *v) {
	if (landed() && visible(v)) vlist_rebind(v->list);
}

/* ---- Playlists --------------------------------------------------------------------------------- */

static enum { PL_PLAYLISTS, PL_MIXES, PL_RECENT, PL_ARTISTS } pl_kind;

static const char *pl_list(void) {
	if (pl_kind == PL_ARTISTS) return "artists";
	return pl_kind == PL_RECENT ? "recent" : pl_kind == PL_MIXES ? "mixes" : "playlists";
}

static const char *pl_key(void) {
	return svc_key(pl.svc, pl_list());
}

static void pl_refresh(void) {
	const ui_sp_item_t *it;
	size_t n;
	ui_sp_list_t st = read_list(pl_key(), &it, &n);
	set_status(&pl, st, pl_key());
	/* TR: Empty followed artists list. */
	if (pl_kind == PL_ARTISTS && st == UI_SP_READY && !n) show_line(&pl, tr("No artists yet"), false);
	if (pl_kind == PL_RECENT && st == UI_SP_READY && !n) show_line(&pl, tr("No recent music"), false);
	/* TR: The account's playlists on the streaming service: it has none. */
	if (pl_kind == PL_PLAYLISTS && st == UI_SP_READY && !n) show_line(&pl, tr("No playlists yet"), false);
	/* TR: Made For You, or Mixes & Radio, before the streaming service has made any. */
	if (pl_kind == PL_MIXES && st == UI_SP_READY && !n) show_line(&pl, tr("No mixes yet"), false);
	set_count(&pl, st == UI_SP_READY ? n : 0);
}

static const char *recent_kind(const ui_sp_item_t *item) {
	if (strncmp(item->id, "album:", 6) == 0) return tr("Album");
	if (strncmp(item->id, "artist:", 7) == 0) return tr("Artist");
	return tr("Playlist");
}

/* A name made entirely of unsupported glyphs (e.g. emoji) would show only boxes. */
static bool readable_title(const char *title) {
	for (uint32_t i = 0; title[i];) {
		uint32_t cp = lv_text_encoded_next(title, &i);
		lv_font_glyph_dsc_t glyph;
		if (lv_font_get_glyph_dsc(type_body, &glyph, cp, 0) && !glyph.is_placeholder && glyph.box_w) return true;
	}
	return false;
}

/* One sheet at a time. Keep its key even if a refresh changes the rows underneath. */
static char queue_key[KEY_CAP];

static void queue_chosen(void *ud, int choice) {
	(void)ud;
	const ui_actions_t *a = ui_actions();
	if (choice >= 0 && a && a->sp_queue_list) a->sp_queue_list(queue_key, choice == 0);
}

/* sub and cover: the item's; no sub: NULL or "". */
static void queue_sheet(const char *key, const char *title, const char *sub, const char *cover) {
	const sheet_row_t rows[] = {{.kind = SHEET_ROW_TILE, .text = tr("Play next"), .icon = ICON_QUEUE},
		{.kind = SHEET_ROW_TILE, .text = trc("swipe", "Queue"), .icon = ICON_PLUS}};
	snprintf(queue_key, sizeof queue_key, "%s", key);
	sheet_set_subject(sub, &cover, 1);
	sheet_open_rows(title, rows, 2, queue_chosen, NULL);
}

static void list_open(const char *key, const char *cover, const char *title, lv_obj_t *from);

static void item_action(lv_event_t *e, sp_service_t svc, const char *list_key, const char *prefix, size_t index) {
	const ui_sp_item_t *it;
	size_t n;
	if (read_list(svc_key(svc, list_key), &it, &n) != UI_SP_READY || index >= n) return;
	char key[KEY_CAP + sizeof it->id], cover[17], title[128];
	snprintf(key, sizeof key, "%s%s", svc_key(svc, prefix), it[index].id); /* copied: sp_list_open may change what it points to */
	snprintf(cover, sizeof cover, "%s", it[index].cover);
	const char *name = it[index].title;
	if (strcmp(list_key, "recent") == 0 && !readable_title(name)) name = recent_kind(&it[index]);
	snprintf(title, sizeof title, "%s", name);
	if (lv_event_get_code(e) == LV_EVENT_LONG_PRESSED) {
		if (strcmp(list_key, "artists") && strncmp(it[index].id, "artist:", 7)) queue_sheet(key, title, it[index].sub, it[index].cover);
	} else {
		bool album = !strcmp(prefix, "album:") || !strncmp(it[index].id, "album:", 6);
		list_open(key, cover, title, album ? lv_obj_get_child(lv_event_get_current_target(e), 0) : NULL); /* a row's art, or a cell's */
	}
}

/* A press on an album: its page's backdrop starts building, from what the list knows of it. */
static void press_album(const ui_sp_item_t *it) {
	lib_album_t a = album_of(it);
	a.color = thumbs_color(a.cover);
	album_prepare(&a);
}

static void item_press(sp_service_t svc, const char *list_key, bool albums, size_t index) {
	const ui_sp_item_t *it;
	size_t n;
	if (read_list(svc_key(svc, list_key), &it, &n) == UI_SP_READY && index < n && (albums || !strncmp(it[index].id, "album:", 6)))
		press_album(&it[index]);
}

static void pl_press(lv_event_t *e) {
	item_press(pl.svc, pl_list(), false, vlist_index_of(lv_event_get_current_target(e)));
}

static void pl_tap(lv_event_t *e) {
	const char *prefix = pl_kind == PL_ARTISTS ? "artist:" : pl_kind == PL_RECENT ? "" : pl_kind == PL_MIXES ? "mix:" : "playlist:";
	item_action(e, pl.svc, pl_list(), prefix, vlist_index_of(lv_event_get_current_target(e)));
}

static lv_obj_t *pl_make_row(void *ud, lv_obj_t *parent) {
	lv_obj_t *r = rows_make_album(ud, parent);
	lv_obj_add_event_cb(r, pl_press, LV_EVENT_PRESSED, NULL);
	lv_obj_add_event_cb(r, pl_tap, LV_EVENT_SHORT_CLICKED, NULL);
	lv_obj_add_event_cb(r, pl_tap, LV_EVENT_LONG_PRESSED, NULL);
	return r;
}

static void pl_bind_row(void *ud, lv_obj_t *row, size_t i) {
	(void)ud;
	const ui_sp_item_t *it;
	size_t n;
	if (read_list(pl_key(), &it, &n) != UI_SP_READY || i >= n) {
		rows_clear(row);
		return;
	}
	lib_album_t a = album_of(&it[i]);
	rows_art_circle(lv_obj_get_child(row, 0), pl_kind == PL_ARTISTS || !strncmp(it[i].id, "artist:", 7));
	if (pl_kind == PL_ARTISTS) a.artist[0] = '\0'; /* the page says what they are */
	if (pl_kind == PL_RECENT) {
		const char *kind = recent_kind(&it[i]);
		if (readable_title(a.title)) snprintf(a.artist, sizeof a.artist, "%s", kind);
		else snprintf(a.title, sizeof a.title, "%s", kind);
	}
	want_cover(a.cover);
	rows_bind_album_brief(row, &a); /* the name, and "<n> songs · <owner>" (a mix: its line) in the artist's place */
}

static void pl_show(intptr_t arg, int32_t scroll_y) {
	pl_kind = arg >= SP_ARG_ARTISTS ? PL_ARTISTS : arg == SP_ARG_RECENT ? PL_RECENT : arg >= SP_ARG_MIXES ? PL_MIXES : PL_PLAYLISTS;
	pl.svc = arg % SVC_COUNT;
	const char *mixes = pl.svc == SVC_SPOTIFY ? tr("Made For You") : tr("Mixes & Radio");
	rows_header_title(pl.header, pl_kind == PL_ARTISTS ? tr("Artists") : pl_kind == PL_RECENT ? tr("Recently Played") : pl_kind == PL_MIXES ? mixes : tr("Playlists"));
	sp_family_show(pl.svc);
	pl.shown = (size_t)-1;
	pl_refresh();
	vlist_scroll_to(pl.list, scroll_y);
}

static int32_t pl_scroll_y(void) {
	return vlist_scroll_y(pl.list);
}

static void pl_hide(void) {
	spinner_set(pl.spinner, false, 0);
	sp_family_hide();
}

static void pl_art(void) {
	rebind(&pl);
}

static void pl_create(void) {
	lv_obj_t *root = nav_make_root();
	pl.scr = (nav_screen_t){.root = root, .show = pl_show, .scroll_y = pl_scroll_y, .hide = pl_hide,
		.art_ready = pl_art, .now_playing_changed = NULL};
	pl.header = nav_header(root, tr("Playlists"), true);
	pl.list = vlist_create(rows_body(root), KIT_ROW_H, 0, pl_make_row, pl_bind_row, NULL);
	vlist_set_fastscroll(pl.list, NULL, NULL);
	nav_header_track(pl.header, vlist_scroller(pl.list));
	make_status(&pl, 0);
	pl.retry = pl_refresh;
	nav_register(SCR_SP_PLAYLISTS, &pl.scr);
}

/* ---- Albums ------------------------------------------------------------------------------------ */

static void al_refresh(void) {
	const ui_sp_item_t *it;
	size_t n;
	ui_sp_list_t st = read_list(svc_key(al.svc, "albums"), &it, &n);
	set_status(&al, st, svc_key(al.svc, "albums"));
	if (st == UI_SP_READY && !n) show_line(&al, tr("No albums yet"), false);
	set_count(&al, st == UI_SP_READY ? n : 0);
}

static size_t al_cell_index(lv_event_t *e) {
	lv_obj_t *cell = lv_event_get_current_target(e);
	return vlist_index_of(lv_obj_get_parent(cell)) * 2 + (size_t)lv_obj_get_index(cell);
}

static void al_press(lv_event_t *e) {
	item_press(al.svc, "albums", true, al_cell_index(e));
}

static void al_tap(lv_event_t *e) {
	item_action(e, al.svc, "albums", "album:", al_cell_index(e));
}

static void al_row_press(lv_event_t *e) {
	item_press(al.svc, "albums", true, vlist_index_of(lv_event_get_current_target(e)));
}

static void al_row_tap(lv_event_t *e) {
	item_action(e, al.svc, "albums", "album:", vlist_index_of(lv_event_get_current_target(e)));
}

static lv_obj_t *al_make_row(void *ud, lv_obj_t *parent) {
	lv_obj_t *r = rows_make_album(ud, parent);
	lv_obj_add_event_cb(r, al_row_press, LV_EVENT_PRESSED, NULL);
	lv_obj_add_event_cb(r, al_row_tap, LV_EVENT_SHORT_CLICKED, NULL);
	lv_obj_add_event_cb(r, al_row_tap, LV_EVENT_LONG_PRESSED, NULL);
	return r;
}

static void al_bind_row(void *ud, lv_obj_t *row, size_t i) {
	(void)ud;
	const ui_sp_item_t *it;
	size_t n;
	if (read_list(svc_key(al.svc, "albums"), &it, &n) != UI_SP_READY || i >= n) {
		rows_clear(row);
		return;
	}
	lib_album_t a = album_of(&it[i]); /* copied first: sp_cover may free the items */
	rows_bind_album_brief(row, &a);
	want_cover(a.cover);
}

static lv_obj_t *al_make_pair(void *ud, lv_obj_t *parent) {
	lv_obj_t *r = rows_make_album_pair(ud, parent);
	for (int c = 0; c < 2; c++) {
		lv_obj_add_event_cb(lv_obj_get_child(r, c), al_press, LV_EVENT_PRESSED, NULL);
		lv_obj_add_event_cb(lv_obj_get_child(r, c), al_tap, LV_EVENT_SHORT_CLICKED, NULL);
		lv_obj_add_event_cb(lv_obj_get_child(r, c), al_tap, LV_EVENT_LONG_PRESSED, NULL);
	}
	return r;
}

static void al_bind_pair(void *ud, lv_obj_t *row, size_t i) {
	(void)ud;
	const ui_sp_item_t *it;
	size_t n;
	bool ready = read_list(svc_key(al.svc, "albums"), &it, &n) == UI_SP_READY;
	lib_album_t a[2];
	bool has[2];
	for (int c = 0; c < 2; c++) { /* copied first: sp_cover may free the items */
		size_t k = i * 2 + (size_t)c;
		has[c] = ready && k < n;
		if (has[c]) a[c] = album_of(&it[k]);
	}
	for (int c = 0; c < 2; c++) rows_bind_album_cell(row, c, has[c] ? &a[c] : NULL, NULL);
	for (int c = 0; c < 2; c++)
		if (has[c]) want_cover(a[c].cover);
}

/* The cover grid's fast-scroll bubble: the place of the top row's first album. */
static void al_grid_label(void *ud, size_t row, char *buf, size_t cap) {
	(void)ud;
	fmt_place(buf, cap, row * 2 + 1, al.items);
}

/* Only the view in use is visible; the status line, the ring and the top bar's hairline follow it. */
static void al_set_view(bool grid) {
	al.grid = grid;
	al.list = alv.list[grid ? 0 : 1];
	for (int k = 0; k < 2; k++) {
		lv_obj_t *body = lv_obj_get_parent(vlist_scroller(alv.list[k]));
		if (alv.list[k] == al.list) lv_obj_remove_flag(body, LV_OBJ_FLAG_HIDDEN);
		else lv_obj_add_flag(body, LV_OBJ_FLAG_HIDDEN);
	}
	lv_obj_t *body = lv_obj_get_parent(vlist_scroller(al.list));
	lv_obj_set_parent(al.status, body);
	lv_obj_set_parent(al.spinner, body);
	nav_header_track(al.header, vlist_scroller(al.list));
	lv_label_set_text(alv.toggle_label, grid ? ICON_LIST : ICON_SQUARES_FOUR); /* the view it switches to */
	vlist_set_fastscroll_overlay(alv.list[0], true, azstrip_autohide()); /* on the covers, as Albums' strip */
	al.shown = (size_t)-1;
}

static void al_on_toggle(lv_event_t *e) {
	(void)e;
	prefs_set("albums.view", al.grid ? "list" : "grid");
	al_set_view(!al.grid);
	al_refresh();
	vlist_scroll_to(al.list, 0);
}

static void al_show(intptr_t arg, int32_t scroll_y) {
	al.svc = arg == SVC_TIDAL ? SVC_TIDAL : SVC_SPOTIFY;
	sp_family_show(al.svc);
	bool grid = strcmp(prefs_get("albums.view", "grid"), "list") != 0;
	if (grid != al.grid) scroll_y = 0; /* the other page changed the view */
	al_set_view(grid);
	al_refresh();
	vlist_scroll_to(al.list, scroll_y);
}

static int32_t al_scroll_y(void) {
	return vlist_scroll_y(al.list);
}

static void al_hide(void) {
	spinner_set(al.spinner, false, 0);
	sp_family_hide();
}

static void al_art(void) {
	rebind(&al);
}

static void al_create(void) {
	lv_obj_t *root = nav_make_root();
	al.scr = (nav_screen_t){.root = root, .show = al_show, .scroll_y = al_scroll_y, .hide = al_hide, .art_ready = al_art};
	al.header = nav_header(root, tr("Albums"), true);
	nav_header_set_right(al.header, KIT_BAR_TARGET); /* the grid/list toggle */
	/* Transparent at rest, so the bar's hairline shows through it while a list is scrolled. */
	alv.toggle_label = lv_obj_get_child(
		kit_icon_button(al.header, ICON_LIST, 480 - KIT_BAR_TARGET, 0, al_on_toggle, NULL), 0);
	alv.list[0] = vlist_create(rows_body(root), ROWS_GRID_H, 0, al_make_pair, al_bind_pair, NULL);
	alv.list[1] = vlist_create(rows_body(root), KIT_ROW_H, 0, al_make_row, al_bind_row, NULL);
	vlist_set_fastscroll_overlay(alv.list[0], true, azstrip_autohide());
	vlist_set_fastscroll(alv.list[0], al_grid_label, NULL);
	vlist_set_fastscroll(alv.list[1], NULL, NULL);
	al.list = alv.list[0];
	make_status(&al, 0);
	al_set_view(true);
	al.retry = al_refresh;
	nav_register(SCR_SP_ALBUMS, &al.scr);
}

/* ---- A list: Liked Songs, a playlist, an album or a song's radio ---------------------------------- */

/* A track row's five children, then an album's number and, last, a section's name. */
enum { TL_ART, TL_TITLE, TL_SUB, TL_RIGHT, TL_LINE, TL_NUMBER, TL_HEADING };

/* The page is two copies, SCR_SP_LIST and SCR_SP_LIST2, as Folders' are: a list opened from a list (a song's radio)
 * goes to the copy not showing, so the two slide as any two pages do. Each history entry carries its own key, cover
 * and title as the route's state (nav_go_state), restored into its copy before it shows, so going back through any
 * number of lists shows each its own. */
typedef struct {
	view_t v;
	char key[KEY_CAP], cover[17], title[128];
	pagehdr_t hdr;     /* the cover (a one-cover mosaic), the name and the hairline */
	lv_obj_t *meta, *play, *shuffle, *more;
	lv_obj_t *portrait, *follow; /* an artist's round portrait, in the mosaic's place */
	albumhdr_t ahdr;   /* an album's, in hdr's place: as the library's album page */
	wallhdr_t wall;    /* Liked Songs', in hdr's place: as Favourites'. With no songs, or none with a cover, hdr and a heart */
	pagebg_view_t bg;  /* the backdrop, from the header's cover, or the wall */
	lib_album_t art;   /* the header's cover; no key: none */
	bool saved, artist;
	bool mixed;        /* sections, and links to other lists among the songs: an artist's, or the search's */
	bool savable;      /* whether the album is saved is known: until then its button waits */
	bool album;        /* it has ahdr, and the rows are numbered, without the cover the header shows */
	bool heading_first; /* a section's band is the first row: the header needs no hairline over it */
	size_t skip; /* @profile belongs in the header */
	char artist_key[KEY_CAP], artist_name[128];
} tlist_t;

/* The page's two copies, then the search page's rows (sp_results_create), which are the rows alone. */
#define TL_PAGES 2
#define TL_SEARCH TL_PAGES
static tlist_t tls[TL_PAGES + 1];
#define FOLLOW_H 40 /* the Follow pill; its touch area reaches a button's height */
#define FOLLOWING_OPA 51 /* 20 %: Following's fill, ROLE_TEXT over the page or its backdrop */
#define SAVE_WAIT_OPA 102 /* 40 %: the save button before the account's albums are in */
#define WALL_SCAN 64 /* liked songs looked at for the wall's covers */
#define NUM_W 44                    /* an album's rows, as rows_make_numbered's: the number's column ... */
#define NUM_TEXT_X (KIT_MARGIN + NUM_W) /* ... and the title after it */
#define BAND_OPA 20 /* a section's band over a backdrop, as rows_bind_group_heading's */
static const screen_id_t tl_ids[TL_PAGES] = {SCR_SP_LIST, SCR_SP_LIST2};

#define LIST_STATE_CAP (KEY_CAP + 1 + sizeof tls[0].cover + 1 + sizeof tls[0].title)

/* SCR_SP_LIST's route state for the list; false for a key sp_list does not keep. */
static bool list_state(const char *key, const char *cover, const char *title, char state[LIST_STATE_CAP]) {
	if (strlen(key) >= KEY_CAP || strchr(key, STATE_SEP)) return false;
	if (strlen(cover) >= sizeof tls[0].cover || strchr(cover, STATE_SEP)) cover = "";
	snprintf(state, LIST_STATE_CAP, "%s%c%s%c%.*s", key, STATE_SEP, cover, STATE_SEP, (int)sizeof tls[0].title - 1, title);
	return true;
}

/* The copy a list opens in: the one not on top. */
static screen_id_t free_copy(void) {
	screen_id_t top;
	intptr_t arg;
	char state[512];
	return nav_route_now(&top, &arg, state, sizeof state) && top == SCR_SP_LIST ? SCR_SP_LIST2 : SCR_SP_LIST;
}

/* from: the cover tapped, for an album's page to grow out of; NULL none. */
static void list_open(const char *key, const char *cover, const char *title, lv_obj_t *from) {
	char state[LIST_STATE_CAP];
	if (!list_state(key, cover, title, state)) return;
	if (from) nav_hero_from(from);
	nav_go_state(free_copy(), 0, state);
}

void sp_list_open(const char *key, const char *cover, const char *title) {
	list_open(key, cover, title, NULL);
}

void sp_list_jump(const char *key, const char *cover, const char *title) {
	char state[LIST_STATE_CAP];
	if (!list_state(key, cover, title, state)) return;
	screen_id_t id = free_copy();
	if (!nav_available(id, 0, state)) {
		ui_toast(tr("Not available"));
		return;
	}
	nowplaying_close();
	nav_jump_next(); /* Now Playing is over the page: nothing to slide from (as origin_open) */
	nav_jump_state(id, 0, state);
}

void sp_radio_open(const char *track_id, const char *title, bool from_now_playing) {
	char key[KEY_CAP], name[sizeof tls[0].title];
	snprintf(key, sizeof key, "radio:%s", track_id);
	if (title[0]) snprintf(name, sizeof name, tr("%s Radio"), title); /* as the queue is named (spotify.c's list_label) */
	else snprintf(name, sizeof name, "%s", tr("Song Radio"));
	if (from_now_playing) sp_list_jump(key, "", name);
	else sp_list_open(key, "", name);
}

/* A route's state: "<key>\x1f<cover>\x1f<title>". */
static void tl_restore(tlist_t *t, const char *state) {
	const char *sep = strchr(state, STATE_SEP);
	size_t klen = sep ? (size_t)(sep - state) : strlen(state);
	snprintf(t->key, sizeof t->key, "%.*s", (int)(klen < KEY_CAP ? klen : KEY_CAP - 1), state);
	const char *cover = sep ? sep + 1 : "";
	const char *sep2 = sep ? strchr(cover, STATE_SEP) : NULL;
	size_t clen = sep2 ? (size_t)(sep2 - cover) : 0;
	snprintf(t->cover, sizeof t->cover, "%.*s", (int)(clen < sizeof t->cover ? clen : 0), cover);
	snprintf(t->title, sizeof t->title, "%s", sep2 ? sep2 + 1 : cover); /* "<key>\x1f<title>": no cover */
}

static void tl_play(tlist_t *t, size_t start, int shuffle) {
	const ui_actions_t *a = ui_actions();
	char origin[600];
	origin_now(origin, sizeof origin);
	if (a && a->sp_play) a->sp_play(t->key, start, shuffle, origin);
}

static void tl_on_play(lv_event_t *e) {
	tlist_t *t = lv_event_get_user_data(e);
	if (!playbtn_toggle(SCR_SP_LIST, 0, t->key)) tl_play(t, 0, 0);
}

/* Play, in whichever header the list has. */
static void tl_sync_play(tlist_t *t) {
	playbtn_t st = playbtn_state(SCR_SP_LIST, 0, t->key);
	playbtn_set(t->play, st);
	playbtn_set(t->wall.play, st);
	albumhdr_set_play(&t->ahdr, st);
}

/* Shuffle keeps the track it starts on first: one of the playable ones, at random. */
static void tl_on_shuffle(lv_event_t *e) {
	tlist_t *t = lv_event_get_user_data(e);
	const ui_sp_item_t *it;
	size_t n, playable = 0;
	if (read_list(t->key, &it, &n) != UI_SP_READY) return;
	for (size_t i = 0; i < n; i++) playable += it[i].playable;
	if (!playable) return;
	size_t skip = (size_t)rand() % playable, i = 0;
	while (!it[i].playable || skip--) i++;
	tl_play(t, i, 1);
}

static void tl_on_more(lv_event_t *e) {
	tlist_t *t = lv_event_get_user_data(e);
	queue_sheet(t->key, t->title, t->album ? t->artist_name : NULL, t->art.cover);
}

static void tl_on_save(lv_event_t *e) {
	tlist_t *t = lv_event_get_user_data(e);
	const ui_actions_t *a = ui_actions();
	if (a && a->sp_save) a->sp_save(t->key, !t->saved);
}

/* The rows' backdrop colour, of the header shown. */
static uint32_t tl_behind(const tlist_t *t) {
	return t->album ? t->ahdr.behind : t->hdr.behind;
}

static void tl_artist(lv_event_t *e) {
	tlist_t *t = lv_event_get_user_data(e);
	if (t->artist_key[0]) sp_list_open(t->artist_key, "", t->artist_name);
}

/* A press on an album among an artist's, or a search's. */
static void tl_press(lv_event_t *e) {
	tlist_t *t = lv_event_get_user_data(e);
	const ui_sp_item_t *it;
	size_t n, i = vlist_index_of(lv_event_get_current_target(e)) + t->skip;
	if (t->mixed && read_list(t->key, &it, &n) == UI_SP_READY && i < n && !strncmp(it[i].id, "album:", 6)) press_album(&it[i]);
}

static void tl_tap(lv_event_t *e) {
	tlist_t *t = lv_event_get_user_data(e);
	size_t i = vlist_index_of(lv_event_get_current_target(e));
	const ui_sp_item_t *it;
	size_t n;
	i += t->skip;
	if (read_list(t->key, &it, &n) != UI_SP_READY || i >= n) return;
	if (t->mixed && strchr(it[i].id, ':'))
		list_open(svc_key(t->v.svc, it[i].id), it[i].cover, it[i].title,
			!strncmp(it[i].id, "album:", 6) ? lv_obj_get_child(lv_event_get_current_target(e), TL_ART) : NULL);
	else if (it[i].playable) tl_play(t, i, -1);
}

/* The actions a song's hold sheet can offer. */
typedef enum { HOLD_LIKE, HOLD_ADD, HOLD_REMOVE, HOLD_RADIO, HOLD_NEXT, HOLD_QUEUE, HOLD_ALBUM, HOLD_ARTIST, HOLD_COUNT } hold_row_t;

/* The song a row's hold sheet is about, kept from its opening: the list may change while it is up. rows: the
 * sheet's, in order (Liked Songs only once they are in, for a song that is in them (liked) or not; Remove for a
 * playlist of the account's, pl). */
static struct {
	char id[sizeof ((ui_sp_item_t *)0)->id], title[128], pl[sizeof ((ui_sp_item_t *)0)->id];
	sp_service_t svc;
	bool liked;
	char artist_key[KEY_CAP], artist[160];
	char album_key[KEY_CAP], album[128], cover[17];
	sp_meta_t track;
	hold_row_t rows[HOLD_COUNT];
	size_t n;
} held;

static void held_path(char *out, size_t cap) {
	snprintf(out, cap, "%s%s", sp_track_prefix(held.svc), held.id);
}

/* Whether the account can change the songs of its playlist id, as the playlists list says (false before it is in). */
static bool pl_editable(const char *id) {
	const ui_sp_item_t *it;
	size_t n;
	if (read_list(svc_key(held.svc, "playlists"), &it, &n) != UI_SP_READY) return false;
	for (size_t i = 0; i < n; i++)
		if (strcmp(it[i].id, id) == 0) return it[i].editable;
	return false;
}

static void tl_hold_chosen(void *ud, int choice) {
	(void)ud;
	if (choice < 0 || (size_t)choice >= held.n) return;
	const ui_actions_t *a = ui_actions();
	char path[96];
	held_path(path, sizeof path);
	switch (held.rows[choice]) {
	case HOLD_LIKE:
		if (a && a->sp_like && a->sp_like(path, !held.liked)) /* else toasted */
			ui_toast(held.svc == SVC_TIDAL ? (held.liked ? tr("Removed from Tracks") : tr("Added to Tracks")) :
			         held.liked ? tr("Removed from Liked Songs") : tr("Added to Liked Songs"));
		break;
	case HOLD_ADD: sp_pladd_open(path); break;
	case HOLD_REMOVE:
		if (a && a->sp_pl_edit) a->sp_pl_edit(path, held.pl, false); /* toasts */
		break;
	case HOLD_NEXT:
	case HOLD_QUEUE:
		if (a && a->sp_queue) a->sp_queue(&held.track, held.rows[choice] == HOLD_NEXT);
		break;
	case HOLD_ARTIST: sp_list_open(held.artist_key, "", held.artist); break;
	case HOLD_ALBUM: sp_list_open(held.album_key, held.cover, held.album); break;
	case HOLD_COUNT: break;
	case HOLD_RADIO: sp_radio_open(held.id, held.title, false); break;
	}
}

/* A song's hold: playlists put the queue first and removal last, as on the card. */
static void tl_hold(lv_event_t *e) {
	tlist_t *t = lv_event_get_user_data(e);
	size_t i = vlist_index_of(lv_event_get_current_target(e));
	const ui_sp_item_t *it;
	size_t n;
	i += t->skip;
	if (read_list(t->key, &it, &n) != UI_SP_READY || i >= n) return;
	if (t->mixed && (it[i].id[0] == '@' || strchr(it[i].id, ':'))) {
		if (!strncmp(it[i].id, "album:", 6) || !strncmp(it[i].id, "playlist:", 9)) queue_sheet(svc_key(t->v.svc, it[i].id), it[i].title, it[i].sub, it[i].cover);
		return;
	}
	const char *key;
	held.svc = sp_key_service(t->key, &key);
	bool playlist = !strncmp(key, "playlist:", 9);
	held.artist_key[0] = '\0';
	if (!playlist && it[i].artist_id[0]) {
		snprintf(held.artist_key, sizeof held.artist_key, "%sartist:%s", held.svc == SVC_TIDAL ? "tidal:" : "", it[i].artist_id);
		snprintf(held.artist, sizeof held.artist, "%s", it[i].sub);
	}
	held.album_key[0] = '\0';
	if (!playlist && it[i].album_id[0]) {
		snprintf(held.album_key, sizeof held.album_key, "%salbum:%s", held.svc == SVC_TIDAL ? "tidal:" : "", it[i].album_id);
		snprintf(held.album, sizeof held.album, "%s", it[i].album[0] ? it[i].album : tr("Album"));
		snprintf(held.cover, sizeof held.cover, "%s", it[i].cover);
	}
	snprintf(held.id, sizeof held.id, "%s", it[i].id);
	snprintf(held.title, sizeof held.title, "%s", it[i].title);
	char sub[sizeof it->sub], cover[sizeof it->cover]; /* copied: what follows may ask the service, which can free the items */
	snprintf(sub, sizeof sub, "%s", it[i].sub);
	snprintf(cover, sizeof cover, "%s", it[i].cover);
	const ui_actions_t *a = ui_actions();
	char path[96];
	held_path(path, sizeof path);
	bool playable = a && a->sp_track && a->sp_track(t->key, i, &held.track);
	ui_sp_like_t like = a && a->sp_liked ? a->sp_liked(path) : UI_SP_LIKE_NONE;
	held.liked = like == UI_SP_LIKE_YES;
	const char *labels[HOLD_COUNT] = {[HOLD_ADD] = tr("Add to playlist")};
	if (playable) {
		labels[HOLD_NEXT] = tr("Play next");
		labels[HOLD_QUEUE] = trc("swipe", "Queue");
	}
	if (like != UI_SP_LIKE_NONE && playable) labels[HOLD_LIKE] = held.liked ? tr("Unlike") : tr("Like"); /* a tile's: short */
	else if (like != UI_SP_LIKE_NONE)
		labels[HOLD_LIKE] = held.svc == SVC_TIDAL ? (held.liked ? tr("Remove from Tracks") : tr("Add to Tracks")) :
		                    held.liked ? tr("Remove from Liked Songs") : tr("Add to Liked Songs");
	if (held.svc == SVC_SPOTIFY) labels[HOLD_RADIO] = tr("Go to song radio");
	if (playlist && pl_editable(key + 9)) {
		snprintf(held.pl, sizeof held.pl, "%s", key + 9);
		labels[HOLD_REMOVE] = tr("Remove from this playlist");
	}
	if (held.album_key[0] && strcmp(held.album_key, t->key)) labels[HOLD_ALBUM] = tr("Go to album");
	if (held.artist_key[0] && strcmp(held.artist_key, t->key)) labels[HOLD_ARTIST] = tr("Go to artist");

	/* The tiles first; the like alone, of a song that cannot be queued, is a row. */
	static const hold_row_t order[] = {HOLD_NEXT, HOLD_QUEUE, HOLD_LIKE, HOLD_ADD, HOLD_RADIO, HOLD_ALBUM, HOLD_ARTIST, HOLD_REMOVE};
	static const char *const icons[HOLD_COUNT] = {[HOLD_NEXT] = ICON_QUEUE, [HOLD_QUEUE] = ICON_PLUS, [HOLD_LIKE] = ICON_HEART,
		[HOLD_ADD] = ICON_PLAYLIST, [HOLD_RADIO] = ICON_RADIO, [HOLD_ALBUM] = ICON_VINYL_RECORD, [HOLD_ARTIST] = ICON_MICROPHONE_STAGE,
		[HOLD_REMOVE] = ICON_MINUS};
	sheet_row_t rows[HOLD_COUNT];
	held.n = 0;
	for (size_t j = 0; j < sizeof order / sizeof *order; j++) {
		hold_row_t action = order[j];
		if (!labels[action]) continue;
		held.rows[held.n] = action;
		bool tile = playable && (action == HOLD_NEXT || action == HOLD_QUEUE || action == HOLD_LIKE);
		rows[held.n++] = (sheet_row_t){.kind = tile ? SHEET_ROW_TILE : SHEET_ROW_ACTION, .text = labels[action], .icon = icons[action],
			.checked = tile && action == HOLD_LIKE && held.liked, .red = action == HOLD_REMOVE};
	}
	sheet_set_subject(sub, (const char *const[]){cover}, 1);
	sheet_open_rows(held.title, rows, held.n, tl_hold_chosen, NULL);
}


/* After the row's own size handler (rows.c): the section's name runs to the row's margin. */
static void tl_row_size(lv_event_t *e) {
	lv_obj_t *row = lv_event_get_target_obj(e);
	int32_t w = lv_obj_get_width(row) - 2 * KIT_MARGIN;
	if (w > 0) lv_obj_set_width(lv_obj_get_child(row, TL_HEADING), w);
}

/* A song's row, one that can be played; the sections, albums, playlists and artists beside them are the page's to swipe. */
static bool tl_swiped(const tlist_t *t, lv_obj_t *row, sp_meta_t *out) {
	const ui_actions_t *a = ui_actions();
	const ui_sp_item_t *it;
	size_t n, i = vlist_index_of(row) + t->skip;
	if (!a || !a->sp_track || read_list(t->key, &it, &n) != UI_SP_READY || i >= n) return false;
	if (it[i].id[0] == '@' || strchr(it[i].id, ':')) return false;
	return a->sp_track(t->key, i, out);
}

/* trackswipe's hook takes no argument: one per copy of the page, and the search's. */
static bool tl_swiped0(lv_obj_t *row, sp_meta_t *out) { return tl_swiped(&tls[0], row, out); }
static bool tl_swiped1(lv_obj_t *row, sp_meta_t *out) { return tl_swiped(&tls[1], row, out); }
static bool tl_swiped2(lv_obj_t *row, sp_meta_t *out) { return tl_swiped(&tls[TL_SEARCH], row, out); }
static const trackswipe_row_t tl_swipes[TL_PAGES + 1] = {{.song = tl_swiped0}, {.song = tl_swiped1}, {.song = tl_swiped2}};

static lv_obj_t *tl_make_row(void *ud, lv_obj_t *parent) {
	lv_obj_t *r = rows_make_track_art(NULL, parent);
	lv_obj_t *number = kit_label(r, type_secondary, ROLE_TEXT_DIM, NUM_W);
	lv_obj_align(number, LV_ALIGN_LEFT_MID, KIT_MARGIN, 0);
	lv_obj_t *heading = kit_label(r, type_title, ROLE_TEXT, 480 - 2 * KIT_MARGIN);
	lv_obj_align(heading, LV_ALIGN_LEFT_MID, KIT_MARGIN, 0);
	lv_obj_add_flag(heading, LV_OBJ_FLAG_HIDDEN);
	lv_obj_add_event_cb(r, tl_row_size, LV_EVENT_SIZE_CHANGED, NULL);
	lv_obj_add_event_cb(r, tl_press, LV_EVENT_PRESSED, ud);
	lv_obj_add_event_cb(r, tl_tap, LV_EVENT_SHORT_CLICKED, ud);
	lv_obj_add_event_cb(r, tl_hold, LV_EVENT_LONG_PRESSED, ud); /* as rows_on_long_press, with the copy */
	trackswipe_row(r, &tl_swipes[(tlist_t *)ud - tls]);
	return r;
}

static const char *sp_songs_title(sp_service_t svc) {
	if (svc == SVC_TIDAL) return tr("Tracks");
	/* TR: The songs a search on Spotify found, under its artists, albums and playlists. */
	return tr("Songs");
}

static const char *section_title(sp_service_t svc, const char *tag) {
	/* TR: An artist's most popular songs. */
	if (!strcmp(tag, "@popular")) return tr("Popular");
	/* TR: An artist's singles and short releases. */
	if (!strcmp(tag, "@singles")) return tr("Singles & EPs");
	/* TR: Albums collecting previously released songs. */
	if (!strcmp(tag, "@compilations")) return tr("Compilations");
	/* TR: Other releases featuring this artist. */
	if (!strcmp(tag, "@appears")) return tr("Appears on");
	/* TR: Similar artists. */
	if (!strcmp(tag, "@related")) return tr("Fans also like");
	if (!strcmp(tag, "@artists")) return tr("Artists");
	if (!strcmp(tag, "@playlists")) return tr("Playlists");
	if (!strcmp(tag, "@songs")) return sp_songs_title(svc);
	return tr("Albums");
}

static void set_shown(lv_obj_t *o, bool on) {
	if (on == lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) lv_obj_set_flag(o, LV_OBJ_FLAG_HIDDEN, !on);
}

/* A local background opacity at rest and pressed, or (LV_OPA_COVER) none: the role's own. */
static void band_opa(lv_obj_t *row, lv_opa_t opa) {
	static const lv_style_selector_t sel[] = {LV_STATE_DEFAULT, LV_STATE_PRESSED};
	for (int i = 0; i < 2; i++) {
		if (opa == LV_OPA_COVER) lv_obj_remove_local_style_prop(row, LV_STYLE_BG_OPA, sel[i]);
		else lv_obj_set_style_bg_opa(row, opa, sel[i]);
	}
}

/* A section's row ("Popular", "Albums"): its name on a band, as the album page's discs, or a track's or a link's row
 * again. The band is no button: it takes no press. */
static void tl_row_form(const tlist_t *t, lv_obj_t *row, bool heading) {
	lv_obj_t *name = lv_obj_get_child(row, TL_HEADING);
	bool was = !lv_obj_has_flag(name, LV_OBJ_FLAG_HIDDEN);
	set_shown(name, heading);
	set_shown(lv_obj_get_child(row, TL_ART), !heading && !t->album);
	set_shown(lv_obj_get_child(row, TL_NUMBER), !heading && t->album);
	set_shown(lv_obj_get_child(row, TL_TITLE), !heading);
	set_shown(lv_obj_get_child(row, TL_RIGHT), !heading);
	if (heading) {
		set_shown(lv_obj_get_child(row, TL_SUB), false); /* else rows_bind's to show */
		rows_group_line(row, false); /* the band is its own divider */
		lv_obj_remove_flag(row, LV_OBJ_FLAG_CLICKABLE);
		role_t band = tl_behind(t) ? ROLE_TEXT : ROLE_SURFACE;
		style_pressable(row, band, band);
		band_opa(row, tl_behind(t) ? BAND_OPA : LV_OPA_COVER);
		return;
	}
	if (was) {
		band_opa(row, LV_OPA_COVER);
		style_press_only(row, ROLE_SURFACE);
		set_shown(lv_obj_get_child(row, TL_SUB), true); /* rows_bind hides an empty one */
	}
	lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
	rows_set_over_backdrop(row, tl_behind(t));
}

/* The title, its line and the hairline start after the cover, or after an album's number. */
static void tl_text_x(lv_obj_t *row, int32_t x) {
	lv_obj_t *title = lv_obj_get_child(row, TL_TITLE);
	if (lv_obj_get_style_x(title, 0) != x) rows_text_inset(row, x); /* the bind that follows fits the title to its duration */
}

/* An album's number, or the level bars on the track that plays, as rows_make_numbered's. */
static void tl_number(lv_obj_t *row, size_t number, role_t title_role) {
	lv_obj_t *l = lv_obj_get_child(row, TL_NUMBER);
	bool playing = title_role == ROLE_ACCENT;
	char text[24] = ICON_CHART_BAR;
	if (!playing) snprintf(text, sizeof text, "%zu", number);
	if (playing != (lv_obj_get_style_text_font(l, 0) == &icons_f24)) style_text(l, playing ? &icons_f24 : type_secondary, ROLE_TEXT_DIM);
	style_apply(l, PROP_TEXT, playing ? ROLE_ACCENT : title_role == ROLE_TEXT_FAINT ? ROLE_TEXT_FAINT : ROLE_TEXT_DIM, 0);
	lv_obj_set_height(l, lv_font_get_line_height(playing ? &icons_f24 : type_secondary));
	kit_label_set(l, text);
}

static void tl_bind_row(void *ud, lv_obj_t *row, size_t i) {
	tlist_t *t = ud;
	trackswipe_rebind(row); /* the list was read again */
	i += t->skip;
	const ui_sp_item_t *it;
	size_t n;
	if (read_list(t->key, &it, &n) != UI_SP_READY || i >= n) {
		tl_row_form(t, row, false);
		rows_clear(row);
		kit_label_set(lv_obj_get_child(row, TL_NUMBER), "");
		return;
	}
	bool heading = t->mixed && it[i].id[0] == '@';
	tl_row_form(t, row, heading);
	if (heading) {
		kit_label_set(lv_obj_get_child(row, TL_HEADING), section_title(t->v.svc, it[i].id));
		return;
	}
	rows_group_line(row, !(t->mixed && i + 1 < n && it[i + 1].id[0] == '@')); /* a section's band divides them itself */
	tl_text_x(row, t->album ? NUM_TEXT_X : ROWS_TEXT_X);
	bool related = !strncmp(it[i].id, "artist:", 7);
	rows_art_circle(lv_obj_get_child(row, TL_ART), related);
	if (t->mixed && strchr(it[i].id, ':')) {
		lib_album_t a = album_of(&it[i]);
		rows_art_bind(lv_obj_get_child(row, TL_ART), &a);
		rows_bind(row, NULL, a.title, ROLE_TEXT, related ? "" : a.artist, "");
		want_cover(a.cover);
		return;
	}
	char path[64], dur[24];
	snprintf(path, sizeof path, "%s%s", sp_track_prefix(t->v.svc), it[i].id);
	role_t role = !it[i].playable ? ROLE_TEXT_FAINT : strcmp(path, ui_playing_path()) == 0 ? ROLE_ACCENT : ROLE_TEXT;
	fmt_duration(dur, sizeof dur, it[i].duration_ms);
	if (t->album) { /* the cover and the artist are the header's: a line only for a track by someone else, or all of them
	                 * where it names no one */
		bool same = t->artist_key[0] && strncmp(it[i].sub, t->artist_name, sizeof t->artist_name - 1) == 0;
		rows_bind(row, NULL, it[i].title, role, same ? "" : it[i].sub, dur);
		tl_number(row, i + 1, role);
		return;
	}
	/* Everything is copied out of the item before sp_cover: a failed write loses the helper and frees the items. */
	lib_album_t a = album_of(&it[i]);
	char title[128], sub[160];
	snprintf(title, sizeof title, "%s", it[i].title);
	snprintf(sub, sizeof sub, "%s", it[i].sub);
	rows_art_bind(lv_obj_get_child(row, TL_ART), &a);
	rows_bind(row, NULL, title, role, sub, dur);
	want_cover(a.cover);
}

/* An album's save, where the library's page has its heart, as Spotify draws it: a plus in a thin circle, then a green
 * filled one with a tick. Faint, and no button, until it is known which. */
static void tl_paint_save(tlist_t *t) {
	lv_obj_t *icon = t->ahdr.own_icon;
	if (!icon) return;
	bool done = t->savable && t->saved, bar = lv_obj_get_parent(t->ahdr.own_btn) == t->v.header; /* there, as large as the others */
	const lv_font_t *font = done ? (bar ? &icons_f32 : &icons_f44) : bar ? &icons_r32 : &icons_r44;
	if (lv_obj_get_style_text_font(icon, 0) != font) lv_obj_set_style_text_font(icon, font, 0);
	kit_label_set(icon, done ? ICON_CHECK_CIRCLE : ICON_PLUS_CIRCLE);
	style_apply(icon, PROP_TEXT, done ? ROLE_SPOTIFY : albumhdr_own_role(&t->ahdr), 0);
	lv_obj_set_style_text_opa(icon, t->savable ? LV_OPA_COVER : SAVE_WAIT_OPA, 0);
	lv_obj_set_flag(t->ahdr.own_btn, LV_OBJ_FLAG_CLICKABLE, t->savable);
}

/* The header's picture and the backdrop from it, with what changes over it (pagehdr_over_*, or an album's header's own).
 * Without the cover's file (it is on its way, or there is none) the page is plain. Cheap when nothing changed. */
static void tl_refresh_bg(tlist_t *t) {
	view_t *v = &t->v;
	const char *key = pagehdr_cover_known(&t->hdr, t->art.cover) ? t->art.cover : ""; /* first: it reads the colour */
	const char *own;
	sp_key_service(t->key, &own);
	if (t->album) {
		albumhdr_bind_bg(&t->ahdr, key, t->hdr.color, v->state == UI_SP_READY);
		tl_paint_save(t);
		return;
	}
	if (t->wall.on) {
		wallhdr_bind_bg(&t->wall, v->state == UI_SP_READY);
		return;
	}
	bool playlist = !strncmp(own, "playlist:", 9);
	bool over = (playlist ? pagebg_view_bind_playlist : pagebg_view_bind)(&t->bg, key, t->hdr.color, PAGEHDR_FADE_Y,
		vlist_scroll_y(v->list));
	pagehdr_over_begin(&t->hdr, &t->bg, over);
	if (t->artist) {
		rows_art_bind(t->portrait, &t->art);
		/* Round as it draws, not in its pixels: around a circle this large the backdrop is no one colour. */
		if (lv_obj_get_style_radius(t->portrait, 0) != LV_RADIUS_CIRCLE) lv_obj_set_style_radius(t->portrait, LV_RADIUS_CIRCLE, 0);
	} else if (!strcmp(own, "liked")) {
		mosaic_heart(t->hdr.art);
	} else {
		mosaic_bind(t->hdr.art, &t->art, t->art.cover[0] ? 1 : 0);
	}
	pagehdr_over_end(&t->hdr, &t->bg, v->state == UI_SP_READY && !t->heading_first);
}

static void tl_scrolled(lv_event_t *e) {
	tlist_t *t = lv_event_get_user_data(e);
	if (t->album) albumhdr_scrolled(&t->ahdr);
	else if (t->wall.on) wallhdr_scrolled(&t->wall);
	else pagebg_view_scroll(&t->bg, vlist_scroll_y(t->v.list));
}

/* The Follow pill: outlined while there is something to do, filled with a tick once it is done. */
static void tl_bind_follow(tlist_t *t) {
	set_shown(lv_obj_get_child(t->follow, 0), t->saved);
	/* TR: Artist button. Tap Following to stop following. */
	kit_label_set(kit_button_label(t->follow), t->saved ? tr("Following") : tr("Follow"));
	lv_obj_set_style_border_width(t->follow, t->saved ? 0 : 1, 0);
	lv_obj_set_style_bg_opa(t->follow, t->saved ? FOLLOWING_OPA : LV_OPA_TRANSP, 0);
}

/* The artist of more than half an album's tracks, as a track of theirs has it (the shortest line of them: the others may
 * name guests too); NULL for a compilation, or when the tracks have no artist's id. */
static const ui_sp_item_t *album_artist(const ui_sp_item_t *it, size_t n) {
	const ui_sp_item_t *most = NULL;
	size_t lead = 0, count = 0;
	for (size_t i = 0; i < n; i++) { /* whoever has more than half is the one left */
		if (!lead) most = &it[i];
		if (strcmp(it[i].artist_id, most->artist_id) == 0) lead++;
		else lead--;
	}
	if (!most || !most->artist_id[0]) return NULL;
	const ui_sp_item_t *best = most;
	for (size_t i = 0; i < n; i++) {
		if (strcmp(it[i].artist_id, most->artist_id) != 0) continue;
		count++;
		if (it[i].sub[0] && strlen(it[i].sub) < strlen(best->sub)) best = &it[i];
	}
	return count > n / 2 ? best : NULL;
}

/* An album's header: the cover and the title at once, the rest with the songs. */
static void tl_bind_album(tlist_t *t, bool ready, const ui_sp_item_t *it, size_t n) {
	lib_album_t a = {0};
	char songs[64] = "", meta[160] = "";
	t->artist_key[0] = '\0';
	if (ready) {
		const ui_sp_item_t *by = album_artist(it, n);
		if (by) {
			snprintf(t->artist_key, sizeof t->artist_key, "%sartist:%s", t->v.svc == SVC_TIDAL ? "tidal:" : "", by->artist_id);
			snprintf(t->artist_name, sizeof t->artist_name, "%.127s", by->sub);
		}
		uint64_t ms = 0;
		for (size_t i = 0; i < n; i++) ms += it[i].duration_ms;
		char length[64];
		fmt_songs(songs, sizeof songs, n);
		fmt_listen(length, sizeof length, ms);
		snprintf(meta, sizeof meta, ms ? "%s \xc2\xb7 %s" : "%s", songs, length);
		snprintf(a.cover, sizeof a.cover, "%s", it[0].cover);
	}
	if (t->cover[0]) snprintf(a.cover, sizeof a.cover, "%s", t->cover);
	snprintf(a.title, sizeof a.title, "%s", t->title);
	t->art = a;
	const ui_actions_t *act = ui_actions();
	bool saves = t->v.svc == SVC_SPOTIFY && act && act->sp_saved; /* TIDAL's albums are only read */
	ui_sp_like_t saved = saves && ready ? act->sp_saved(t->key) : UI_SP_LIKE_NONE;
	t->savable = saved != UI_SP_LIKE_NONE;
	t->saved = saved == UI_SP_LIKE_YES;
	albumhdr_set(&t->ahdr, &(albumhdr_text_t){.album = &a, .artist = t->artist_key[0] ? t->artist_name : "", .meta = meta,
		.brief = songs, .own = saves, .green = t->v.svc == SVC_SPOTIFY});
	lv_obj_set_flag(t->ahdr.artist, LV_OBJ_FLAG_CLICKABLE, t->artist_key[0] != '\0');
	albumhdr_show_buttons(&t->ahdr, ready);
	tl_paint_save(t);
	want_cover(t->art.cover); /* last: it may free the items */
}

/* Liked Songs' header: the covers of the songs liked last, across the top. While the songs are on their way it is there
 * without them, for them to come into. */
static void tl_bind_wall(tlist_t *t, bool ready, const ui_sp_item_t *it, size_t n) {
	lib_album_t *covers = calloc(PAGEBG_WALL, sizeof *covers);
	size_t k = 0;
	uint64_t ms = 0;
	char meta[160] = "";
	for (size_t i = 0; ready && covers && i < n && i < WALL_SCAN && k < PAGEBG_WALL; i++) {
		bool seen = !it[i].cover[0];
		for (size_t j = 0; j < k && !seen; j++) seen = strcmp(covers[j].cover, it[i].cover) == 0;
		if (!seen) covers[k++] = album_of(&it[i]);
	}
	for (size_t i = 0; ready && i < n; i++) ms += it[i].duration_ms;
	bool on = !ready || k;
	wallhdr_show(&t->wall, on);
	set_shown(t->hdr.box, !on);
	if (on) {
		if (ready) {
			char songs[64], length[64];
			fmt_songs(songs, sizeof songs, n);
			fmt_listen(length, sizeof length, ms);
			snprintf(meta, sizeof meta, ms ? "%s \xc2\xb7 %s" : "%s", songs, length);
		}
		t->hdr.behind = 0; /* the rows lie on the page's own colour, below the wall */
		wallhdr_set(&t->wall, t->title, meta, ready, t->v.svc == SVC_SPOTIFY);
		wallhdr_covers(&t->wall, covers, k);
		for (size_t j = 0; j < k; j++) want_cover(covers[j].cover); /* last: it may free the items */
	} else {
		vlist_set_header_h(t->v.list, PAGEHDR_H);
	}
	free(covers);
}

/* The header: which picture (Liked Songs' heart, else the list's own cover, else the first song's; tl_refresh_bg shows
 * it), the name, the count and the buttons. */
static void tl_bind_header(tlist_t *t, ui_sp_list_t st, const ui_sp_item_t *it, size_t n) {
	const char *own;
	sp_key_service(t->key, &own);
	bool ready = st == UI_SP_READY && n;
	t->skip = 0;
	t->heading_first = false;
	if (t->album) {
		tl_bind_album(t, ready, it, n);
		return;
	}
	bool buttons = ready;
	char meta[96] = "";
	if (ready) fmt_songs(meta, sizeof meta, n);
	lib_album_t a = {0};
	bool liked = !strcmp(own, "liked");
	if (t->artist) {
		t->skip = ready && !strcmp(it[0].id, "@profile");
		t->heading_first = ready && n > t->skip && it[t->skip].id[0] == '@';
		buttons = false;
		for (size_t i = 0; ready && i < n; i++) buttons |= it[i].playable;
		if (t->skip && it[0].title[0]) {
			snprintf(t->title, sizeof t->title, "%s", it[0].title);
			rows_header_title(t->v.header, t->title);
		}
	}
	if (ready) a = album_of(it);
	if (t->cover[0] && (!t->artist || !a.cover[0])) snprintf(a.cover, sizeof a.cover, "%s", t->cover);
	lv_obj_set_flag(t->hdr.art, LV_OBJ_FLAG_HIDDEN, t->artist);
	lv_obj_set_flag(t->portrait, LV_OBJ_FLAG_HIDDEN, !t->artist);
	if (liked) {
		a.cover[0] = '\0'; /* a heart, where there is no wall */
		tl_bind_wall(t, ready || st != UI_SP_LOADING, it, ready ? n : 0);
		if (t->wall.on) {
			t->art = a;
			return;
		}
	}
	t->art = a;
	int y = pagehdr_set_name(&t->hdr, t->title, t->meta);
	lv_obj_set_flag(t->meta, LV_OBJ_FLAG_HIDDEN, t->artist);
	if (t->artist) lv_obj_set_y(t->follow, y + 6);
	kit_label_set(t->meta, meta);
	const ui_actions_t *act = ui_actions();
	ui_sp_like_t saved = ready && t->artist && act && act->sp_saved ? act->sp_saved(t->key) : UI_SP_LIKE_NONE;
	lv_obj_set_flag(t->follow, LV_OBJ_FLAG_HIDDEN, saved == UI_SP_LIKE_NONE);
	if (saved != UI_SP_LIKE_NONE) {
		t->saved = saved == UI_SP_LIKE_YES;
		tl_bind_follow(t);
	}
	lv_obj_set_flag(t->play, LV_OBJ_FLAG_HIDDEN, !buttons);
	lv_obj_set_flag(t->shuffle, LV_OBJ_FLAG_HIDDEN, !buttons);
	pagehdr_place_buttons(t->play, t->shuffle);
	want_cover(t->art.cover); /* last: it may free the items */
}

/* The one of the two headers t's list has. */
static void tl_pick_header(tlist_t *t) {
	set_shown(t->hdr.box, !t->album);
	wallhdr_show(&t->wall, false); /* Liked Songs' bind shows it */
	if (t->album) return; /* albumhdr_set makes it */
	if (t->ahdr.built) albumhdr_clear(&t->ahdr);
	vlist_set_header_h(t->v.list, PAGEHDR_H);
}

/* All but the picture and what follows from it (tl_refresh_bg, which comes after, with the list where it scrolls). */
static void tl_refresh(tlist_t *t) {
	const ui_sp_item_t *it;
	size_t n;
	ui_sp_list_t st = read_list(t->key, &it, &n);
	tl_bind_header(t, st, it, n);
	tl_sync_play(t);
	t->v.top = t->album ? albumhdr_wait_y(&t->ahdr) : t->wall.on ? wallhdr_wait_y() : PAGEHDR_BUTTONS_Y - PAGEHDR_GAP; /* no buttons while there are no songs */
	set_status(&t->v, st, t->key);
	size_t rows = st == UI_SP_READY ? n - t->skip : 0;
	/* TR: A playlist, an album or Liked Songs on the streaming service, with nothing in it. */
	if (st == UI_SP_READY && !rows) show_line(&t->v, t->artist ? tr("Nothing to play here") : tr("No songs yet"), false);
	set_count(&t->v, rows);
}

static void tl_reread(tlist_t *t) {
	if (!landed() || !visible(&t->v) || still_failed(&t->v, t->key)) return;
	tl_refresh(t);
	tl_refresh_bg(t);
}

static void tl_swipe_cancelled(tlist_t *t) {
	if (landed() && visible(&t->v)) tl_refresh_bg(t);
}

static void tl_show(tlist_t *t, int32_t scroll_y) {
	const char *rest;
	t->v.svc = sp_key_service(t->key, &rest);
	sp_family_show(t->v.svc);
	t->artist = t->mixed = !strncmp(rest, "artist:", 7);
	vlist_set_fastscroll_allowed(t->v.list, !t->artist); /* none on an artist's page, as in the library: its sections' bands run to the edge */
	t->album = !strncmp(rest, "album:", 6);
	bool more = !strncmp(rest, "playlist:", 9) || !strncmp(rest, "mix:", 4); /* an album's is its header's */
	lv_obj_set_flag(t->more, LV_OBJ_FLAG_HIDDEN, !more);
	nav_header_set_right(t->v.header, more ? KIT_BAR_TARGET : 0);
	tl_pick_header(t);
	/* A song's radio is named after the song: the page it came from is left to the chevron alone. */
	nav_header_set_labels(t->v.header, true, strncmp(rest, "radio:", 6) != 0);
	bool spotify = t->v.svc == SVC_SPOTIFY;
	style_pressable(t->play, spotify ? ROLE_SPOTIFY : ROLE_CTL_FILL, spotify ? ROLE_SPOTIFY_PRESSED : ROLE_CTL_PRESSED);
	for (int i = 0; i < 2; i++)
		style_apply(lv_obj_get_child(t->play, i), PROP_TEXT, spotify ? ROLE_BLACK : ROLE_ON_CTL, 0);
	rows_header_title(t->v.header, t->title);
	if (t->artist || !strncmp(t->key, "album:", 6)) {
		const ui_sp_item_t *it;
		size_t n;
		read_list(t->artist ? svc_key(t->v.svc, "artists") : "albums", &it, &n);
	}
	t->v.shown = (size_t)-1;
	tl_refresh(t);
	vlist_scroll_to(t->v.list, scroll_y);
	tl_refresh_bg(t);
	if (strncmp(rest, "playlist:", 9) == 0) {
		const ui_sp_item_t *it;
		size_t n;
		read_list(svc_key(t->v.svc, "playlists"), &it, &n); /* asked for now: a song's hold asks whether the playlist is the account's */
	}
}

static void tl_hide(tlist_t *t) {
	spinner_set(t->v.spinner, false, 0);
	pagebg_view_hide(&t->bg);
	sp_family_hide();
}

static void tl_appearance(void) {
	for (int k = 0; k < TL_PAGES; k++) tl_swipe_cancelled(&tls[k]); /* the backdrop is painted again, and the picture's corners into it */
}

static bool tl_hero_begin(tlist_t *t, hero_target_t *out) {
	flying = t->album && albumhdr_hero_begin(&t->ahdr, out);
	return flying;
}

static void tl_hero_end(tlist_t *t) {
	albumhdr_hero_end(&t->ahdr);
	flying = false;
	if (!late) return;
	late = false;
	sp_lists_changed();
}

/* Signed in; a list gone on the server shows the page's own error. */
static bool tl_available(intptr_t arg, const char *state) {
	(void)arg;
	const ui_actions_t *a = ui_actions();
	ui_sp_state_t st;
	const char *rest;
	if (!a || !a->sp_state) return false;
	a->sp_state(sp_key_service(state ? state : "", &rest), &st);
	return st.state == UI_SP_SIGNED_IN;
}

/* nav's and the retry line's hooks take no argument: one set per copy. */
#define TL_HOOKS(k)                                                                                                  \
	static void tl_show##k(intptr_t arg, int32_t scroll_y) {                                                     \
		(void)arg;                                                                                           \
		tl_show(&tls[k], scroll_y);                                                                          \
	}                                                                                                            \
	static int32_t tl_scroll_y##k(void) { return vlist_scroll_y(tls[k].v.list); }                                \
	static void tl_hide##k(void) { tl_hide(&tls[k]); }                                                           \
	static void tl_art##k(void) { tl_reread(&tls[k]); }                                                          \
	static void tl_play_state##k(void) {                                                                         \
		if (visible(&tls[k].v)) tl_sync_play(&tls[k]);                                                       \
	}                                                                                                            \
	static void tl_playing##k(void) {                                                                            \
		rebind(&tls[k].v);                                                                                   \
		tl_play_state##k();                                                                                  \
	}                                                                                                            \
	static void tl_restore##k(const char *state) { tl_restore(&tls[k], state); }                                 \
	static void tl_cancelled##k(void) { tl_swipe_cancelled(&tls[k]); }                                           \
	static bool tl_hero_begin##k(hero_target_t *out) { return tl_hero_begin(&tls[k], out); }                     \
	static void tl_hero_end##k(void) { tl_hero_end(&tls[k]); }                                                   \
	static void tl_retry##k(void) {                                                                              \
		tl_refresh(&tls[k]);                                                                                 \
		tl_refresh_bg(&tls[k]);                                                                              \
	}
TL_HOOKS(0)
TL_HOOKS(1)
#undef TL_HOOKS

static void tl_create(int k) {
	static const struct {
		nav_screen_t scr;
		void (*retry)(void);
	} hooks[2] = {
#define H(k)                                                                                                         \
	{{.show = tl_show##k, .scroll_y = tl_scroll_y##k, .hide = tl_hide##k, .art_ready = tl_art##k,                   \
		.now_playing_changed = tl_playing##k, .play_state_changed = tl_play_state##k, .restore_state = tl_restore##k, .available = tl_available,        \
		.swipe_cancelled = tl_cancelled##k, .backdrop = true, .hero_begin = tl_hero_begin##k,                   \
		.hero_end = tl_hero_end##k},                                                                            \
		tl_retry##k}
		H(0), H(1)
#undef H
	};
	tlist_t *t = &tls[k];
	view_t *v = &t->v;
	lv_obj_t *root = nav_make_root();
	v->scr = hooks[k].scr;
	v->scr.root = root;
	v->header = nav_header(root, "Spotify", true);
	t->more = kit_icon_button(v->header, ICON_DOTS_THREE, 480 - KIT_BAR_TARGET, 0, tl_on_more, t);
	v->list = vlist_create(rows_body(root), KIT_ROW_H, PAGEHDR_H, tl_make_row, tl_bind_row, t);
	vlist_set_fastscroll(v->list, NULL, NULL);
	nav_header_track(v->header, vlist_scroller(v->list));
	lv_obj_add_event_cb(vlist_scroller(v->list), tl_scrolled, LV_EVENT_SCROLL, t);
	pagehdr_create(&t->hdr, v->header, v->list);
	lv_obj_t *h = t->hdr.box;
	t->portrait = rows_art_create_capped(h, PAGEHDR_ART_THUMB, PAGEHDR_ART);
	lv_obj_set_pos(t->portrait, KIT_MARGIN, MOSAIC_TOP);
	t->meta = pagehdr_label(&t->hdr, type_caption, ROLE_TEXT_DIM, 1);
	/* Spotify's Follow: a slim pill as wide as its word, under the name (placed at bind), outlined for Follow and filled
	 * with a tick for Following (tl_bind_follow). A press dims it. */
	t->follow = lv_obj_create(h);
	lv_obj_remove_style_all(t->follow);
	lv_obj_set_pos(t->follow, PAGEHDR_TEXT_X, MOSAIC_TOP);
	lv_obj_set_size(t->follow, LV_SIZE_CONTENT, FOLLOW_H);
	lv_obj_set_style_pad_hor(t->follow, 20, 0);
	lv_obj_set_style_pad_column(t->follow, 8, 0);
	lv_obj_set_flex_flow(t->follow, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(t->follow, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_radius(t->follow, LV_RADIUS_CIRCLE, 0);
	style_apply(t->follow, PROP_BORDER, ROLE_TEXT_DIM, 0);
	style_bg(t->follow, ROLE_TEXT);
	lv_obj_set_style_opa(t->follow, LV_OPA_60, LV_STATE_PRESSED);
	lv_obj_remove_flag(t->follow, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(t->follow, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_ext_click_area(t->follow, (KIT_BUTTON_H - FOLLOW_H) / 2);
	lv_obj_add_event_cb(t->follow, tl_on_save, LV_EVENT_CLICKED, t);
	kit_icon(t->follow, &icons_r24, ICON_CHECK, ROLE_TEXT);
	lv_obj_t *follow = lv_label_create(t->follow); /* kit_button_label: the last child */
	style_text(follow, type_secondary, ROLE_TEXT);
	/* TR: Follow this artist on the streaming service. */
	lv_label_set_text(follow, tr("Follow"));
	tl_bind_follow(t);
	t->play = pagehdr_button(&t->hdr, KIT_BUTTON_PRIMARY, ICON_PLAY, tr("Play"), tl_on_play, t);
	t->shuffle = pagehdr_button(&t->hdr, KIT_BUTTON_SECONDARY, ICON_SHUFFLE, tr("Shuffle"), tl_on_shuffle, t);
	pagehdr_place_buttons(t->play, t->shuffle);
	t->ahdr = (albumhdr_t){.on_artist = tl_artist, .on_play = tl_on_play, .on_shuffle = tl_on_shuffle, .on_own = tl_on_save,
		.on_more = tl_on_more, .ud = t, .own = ICON_PLUS_CIRCLE, .own_bare = true};
	albumhdr_create(&t->ahdr, v->header, v->list, &t->bg);
	wallhdr_create(&t->wall, v->header, v->list, &t->bg, tl_on_play, tl_on_shuffle, t);
	pagebg_view_create(&t->bg, root); /* behind the bar and the list */
	make_status(v, PAGEHDR_BUTTONS_Y - PAGEHDR_GAP);
	v->retry = hooks[k].retry;
	nav_register(tl_ids[k], &v->scr);
}

/* ---- the search page's results ----------------------------------------------------------------- */

static struct {
	lv_obj_t *heading, *jump;
	size_t songs; /* the row of the songs' section, where the button goes */
} sr;

static void sr_on_jump(lv_event_t *e) {
	(void)e;
	vlist_scroll_to_index(tls[TL_SEARCH].v.list, sr.songs);
}

/* The songs' button: their name and a caret, at the header's right end. */
static lv_obj_t *sr_make_jump(lv_obj_t *head) {
	lv_obj_t *b = lv_obj_create(head);
	lv_obj_remove_style_all(b);
	lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_size(b, LV_SIZE_CONTENT, KIT_ROW_H);
	lv_obj_align(b, LV_ALIGN_TOP_RIGHT, 0, 0);
	lv_obj_set_style_pad_hor(b, KIT_MARGIN, 0);
	lv_obj_set_style_pad_column(b, 4, 0);
	lv_obj_set_flex_flow(b, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(b, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_add_event_cb(b, sr_on_jump, LV_EVENT_CLICKED, NULL);
	kit_press_fade(b);
	style_text(lv_label_create(b), type_secondary, ROLE_ACCENT);
	kit_icon(b, &icons_r32, ICON_CARET_DOWN, ROLE_ACCENT);
	return b;
}

vlist_t *sp_results_create(lv_obj_t *root, lv_obj_t *body) {
	tlist_t *t = &tls[TL_SEARCH];
	t->mixed = true;
	t->skip = 1; /* the first section's name: the header has it */
	t->v.scr.root = root;
	t->v.list = vlist_create(body, KIT_ROW_H, KIT_ROW_H, tl_make_row, tl_bind_row, t);
	lv_obj_t *head = vlist_header(t->v.list);
	style_bg(head, ROLE_SURFACE); /* a band, as the other sections' rows */
	sr.heading = kit_label(head, type_title, ROLE_TEXT, 480 - 2 * KIT_MARGIN);
	lv_obj_align(sr.heading, LV_ALIGN_LEFT_MID, KIT_MARGIN, 0);
	sr.jump = sr_make_jump(head);
	return t->v.list;
}

ui_sp_list_t sp_results_show(sp_service_t svc, const char *text, size_t *n) {
	tlist_t *t = &tls[TL_SEARCH];
	const ui_sp_item_t *it = NULL;
	ui_sp_list_t st = UI_SP_READY;
	*n = 0;
	t->v.svc = svc;
	snprintf(t->key, sizeof t->key, "%ssearch:%s", svc == SVC_TIDAL ? "tidal:" : "", text);
	if (text[0]) st = read_list(t->key, &it, n);
	if (st != UI_SP_READY) *n = 0;
	size_t above = 0, i = 0; /* the results over the songs */
	for (; i < *n && strcmp(it[i].id, "@songs") != 0; i++) above += it[i].id[0] != '@';
	bool jump = i < *n && above >= 3;
	set_shown(vlist_header(t->v.list), *n > 0);
	set_shown(sr.jump, jump);
	if (*n) kit_label_set(sr.heading, section_title(svc, it[0].id));
	if (jump) {
		sr.songs = i - t->skip;
		kit_label_set(lv_obj_get_child(sr.jump, 0), sp_songs_title(svc));
	}
	set_count(&t->v, *n > t->skip ? *n - t->skip : 0);
	return st;
}

bool sp_results_failed(const char **line) {
	return sp_list_failed(tls[TL_SEARCH].key, line);
}

void sp_results_rebind(void) {
	rebind(&tls[TL_SEARCH].v);
}

/* ---- all three ------------------------------------------------------------------------------- */

void sp_lists_create(void) {
	pl_create();
	al_create();
	tl_create(0);
	tl_create(1);
	style_listen(tl_appearance);
}

void sp_lists_changed(void) {
	if (!landed()) return;
	if (visible(&pl) && !still_failed(&pl, pl_key())) pl_refresh();
	if (visible(&al) && !still_failed(&al, svc_key(al.svc, "albums"))) al_refresh();
	for (int k = 0; k < TL_PAGES; k++) tl_reread(&tls[k]);
	sp_search_changed();
}
