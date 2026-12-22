#include "src/ui/scr_sp_lists.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lvgl_private.h" /* lv_text_encoded_next */
#include "src/core/lang.h"
#include "src/core/prefs.h"
#include "src/core/spproto.h"
#include "src/ui/azstrip.h"
#include "src/ui/fmt.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/kit.h"
#include "src/ui/mosaic.h"
#include "src/ui/nav.h"
#include "src/ui/nighttint.h"
#include "src/ui/nowplaying.h"
#include "src/ui/origin.h"
#include "src/ui/pagebg.h"
#include "src/ui/rows.h"
#include "src/ui/scr_pladd.h"
#include "src/ui/scr_spotify.h"
#include "src/ui/sheet.h"
#include "src/ui/spinner.h"
#include "src/ui/style.h"
#include "src/ui/theme.h"
#include "src/ui/thumbs.h"
#include "src/ui/ui.h"
#include "src/ui/vlist.h"

/* Items from sp_list stay valid only until the next ui_spotify_changed: no screen here keeps a pointer past the
 * call that got it (a bind or a tap asks again and copies what it needs). */

#define KEY_CAP 96 /* "tidal:playlist:" and a UUID, with room */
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

static void set_status(view_t *v, ui_sp_list_t st) {
	v->state = st;
	spinner_set_page(v->spinner, st == UI_SP_LOADING, v->top);
	if (st == UI_SP_FAILED) show_line(v, tr("Couldn't load. Tap to retry"), true);
	else lv_obj_add_flag(v->status, LV_OBJ_FLAG_HIDDEN);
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
	if (visible(v)) vlist_rebind(v->list);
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
	set_status(&pl, st);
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

static void queue_sheet(const char *key, const char *title) {
	const char *options[] = {tr("Play next"), tr("Add to queue")};
	snprintf(queue_key, sizeof queue_key, "%s", key);
	sheet_open(title, options, 2, queue_chosen, NULL);
}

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
		if (strcmp(list_key, "artists") && strncmp(it[index].id, "artist:", 7)) queue_sheet(key, title);
	} else sp_list_open(key, cover, title);
}

static void pl_tap(lv_event_t *e) {
	const char *prefix = pl_kind == PL_ARTISTS ? "artist:" : pl_kind == PL_RECENT ? "" : pl_kind == PL_MIXES ? "mix:" : "playlist:";
	item_action(e, pl.svc, pl_list(), prefix, vlist_index_of(lv_event_get_current_target(e)));
}

static lv_obj_t *pl_make_row(void *ud, lv_obj_t *parent) {
	lv_obj_t *r = rows_make_album(ud, parent);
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
	if (pl_kind == PL_ARTISTS) snprintf(a.artist, sizeof a.artist, "%s", tr("Artist"));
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
	set_status(&al, st);
	if (st == UI_SP_READY && !n) show_line(&al, tr("No albums yet"), false);
	set_count(&al, st == UI_SP_READY ? n : 0);
}

static void al_tap(lv_event_t *e) {
	lv_obj_t *cell = lv_event_get_current_target(e);
	item_action(e, al.svc, "albums", "album:", vlist_index_of(lv_obj_get_parent(cell)) * 2 + (size_t)lv_obj_get_index(cell));
}

static void al_row_tap(lv_event_t *e) {
	item_action(e, al.svc, "albums", "album:", vlist_index_of(lv_event_get_current_target(e)));
}

static lv_obj_t *al_make_row(void *ud, lv_obj_t *parent) {
	lv_obj_t *r = rows_make_album(ud, parent);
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

/* The page is two copies, SCR_SP_LIST and SCR_SP_LIST2, as Folders' are: a list opened from a list (a song's radio)
 * goes to the copy not showing, so the two slide as any two pages do. Each history entry carries its own key, cover
 * and title as the route's state (nav_go_state), restored into its copy before it shows, so going back through any
 * number of lists shows each its own. */
typedef struct {
	view_t v;
	char key[KEY_CAP], cover[17], title[128];
	lv_obj_t *mosaic, *name_label, *meta, *play, *shuffle, *save, *more;
	lv_obj_t *portrait, *follow, *byline, *line;
	pagebg_view_t bg;  /* the backdrop, from the header's cover; none for Liked Songs, which shows a heart */
	uint32_t behind;   /* the rows' backdrop colour (rows_set_over_backdrop): the whole page's average, else 0 */
	lib_album_t art;   /* the header's cover; no key: none */
	char bg_key[17];   /* the cover bg_color is of */
	uint32_t bg_color; /* its colour, 0 until it has been read */
	bool saved, artist;
	bool album;        /* the rows are numbered, without the cover the header shows */
	bool heading_first; /* a section's band is the first row: the header needs no hairline over it */
	size_t skip; /* @profile belongs in the header */
	char artist_key[KEY_CAP], artist_name[128];
} tlist_t;

static tlist_t tls[2];
#define FOLLOW_H 40 /* the Follow pill; its touch area reaches a button's height */
#define FOLLOWING_OPA 51 /* 20 %: Following's fill, ROLE_TEXT over the page or its backdrop */
#define LINK_REACH 16 /* the artist's touch area past its text, as the album page's */
#define TL_LINE_Y (MOSAIC_HEADER_H - 1) /* the header's hairline, at its last pixel */
#define TL_FADE_Y (PAGEBG_LIST_Y + TL_LINE_Y) /* the header reach's backdrop fades out at it */
#define NUM_W 44                    /* an album's rows, as rows_make_numbered's: the number's column ... */
#define NUM_TEXT_X (KIT_MARGIN + NUM_W) /* ... and the title after it */
#define BAND_OPA 20 /* a section's band over a backdrop, as rows_bind_group_heading's */
static const screen_id_t tl_ids[2] = {SCR_SP_LIST, SCR_SP_LIST2};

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

void sp_list_open(const char *key, const char *cover, const char *title) {
	char state[LIST_STATE_CAP];
	if (list_state(key, cover, title, state)) nav_go_state(free_copy(), 0, state);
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
	tl_play(lv_event_get_user_data(e), 0, 0);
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
	queue_sheet(t->key, t->title);
}

static void tl_on_save(lv_event_t *e) {
	tlist_t *t = lv_event_get_user_data(e);
	const ui_actions_t *a = ui_actions();
	if (a && a->sp_save) a->sp_save(t->key, !t->saved);
}

static void tl_artist(lv_event_t *e) {
	tlist_t *t = lv_event_get_user_data(e);
	if (t->artist_key[0]) sp_list_open(t->artist_key, "", t->artist_name);
}

static void tl_tap(lv_event_t *e) {
	tlist_t *t = lv_event_get_user_data(e);
	size_t i = vlist_index_of(lv_event_get_current_target(e));
	const ui_sp_item_t *it;
	size_t n;
	i += t->skip;
	if (read_list(t->key, &it, &n) != UI_SP_READY || i >= n) return;
	if (t->artist && strchr(it[i].id, ':')) sp_list_open(svc_key(t->v.svc, it[i].id), it[i].cover, it[i].title);
	else if (it[i].playable) tl_play(t, i, 0);
}

/* The rows a song's hold sheet can have, in their order. */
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

/* A song's hold: likes, playlists, radio (Spotify only) and, for playable songs, the queue. */
static void tl_hold(lv_event_t *e) {
	tlist_t *t = lv_event_get_user_data(e);
	size_t i = vlist_index_of(lv_event_get_current_target(e));
	const ui_sp_item_t *it;
	size_t n;
	i += t->skip;
	if (read_list(t->key, &it, &n) != UI_SP_READY || i >= n) return;
	if (t->artist && (it[i].id[0] == '@' || strchr(it[i].id, ':'))) {
		if (!strncmp(it[i].id, "album:", 6)) queue_sheet(svc_key(t->v.svc, it[i].id), it[i].title);
		return;
	}
	held.svc = t->v.svc;
	held.artist_key[0] = '\0';
	if (it[i].artist_id[0]) {
		snprintf(held.artist_key, sizeof held.artist_key, "%sartist:%s", held.svc == SVC_TIDAL ? "tidal:" : "", it[i].artist_id);
		snprintf(held.artist, sizeof held.artist, "%s", it[i].sub);
	}
	held.album_key[0] = '\0';
	if (it[i].album_id[0]) {
		snprintf(held.album_key, sizeof held.album_key, "%salbum:%s", held.svc == SVC_TIDAL ? "tidal:" : "", it[i].album_id);
		snprintf(held.album, sizeof held.album, "%s", it[i].album[0] ? it[i].album : tr("Album"));
		snprintf(held.cover, sizeof held.cover, "%s", it[i].cover);
	}
	snprintf(held.id, sizeof held.id, "%s", it[i].id);
	snprintf(held.title, sizeof held.title, "%s", it[i].title);
	const ui_actions_t *a = ui_actions();
	char path[96];
	held_path(path, sizeof path);
	bool playable = a && a->sp_track && a->sp_track(t->key, i, &held.track);
	ui_sp_like_t like = a && a->sp_liked ? a->sp_liked(path) : UI_SP_LIKE_NONE;
	held.liked = like == UI_SP_LIKE_YES;
	held.pl[0] = '\0';
	const char *key;
	sp_key_service(t->key, &key);
	if (strncmp(key, "playlist:", 9) == 0 && pl_editable(key + 9)) snprintf(held.pl, sizeof held.pl, "%s", key + 9);
	const char *options[HOLD_COUNT];
	held.n = 0;
	if (like != UI_SP_LIKE_NONE) {
		options[held.n] = held.svc == SVC_TIDAL ? (held.liked ? tr("Remove from Tracks") : tr("Add to Tracks")) :
		                  held.liked ? tr("Remove from Liked Songs") : tr("Add to Liked Songs");
		held.rows[held.n++] = HOLD_LIKE;
	}
	options[held.n] = tr("Add to playlist");
	held.rows[held.n++] = HOLD_ADD;
	if (held.pl[0]) {
		options[held.n] = tr("Remove from this playlist");
		held.rows[held.n++] = HOLD_REMOVE;
	}
	if (held.svc == SVC_SPOTIFY) {
		options[held.n] = tr("Go to song radio");
		held.rows[held.n++] = HOLD_RADIO;
	}
	if (playable) {
		options[held.n] = tr("Play next");
		held.rows[held.n++] = HOLD_NEXT;
		options[held.n] = tr("Add to queue");
		held.rows[held.n++] = HOLD_QUEUE;
	}
	if (held.album_key[0] && strcmp(held.album_key, t->key)) {
		options[held.n] = tr("Go to album");
		held.rows[held.n++] = HOLD_ALBUM;
	}
	if (held.artist_key[0] && strcmp(held.artist_key, t->key)) {
		options[held.n] = tr("Go to artist");
		held.rows[held.n++] = HOLD_ARTIST;
	}
	sheet_open(held.title, options, held.n, tl_hold_chosen, NULL);
}

/* A track row's five children, then an album's number and, last, a section's name. */
enum { TL_ART, TL_TITLE, TL_SUB, TL_RIGHT, TL_LINE, TL_NUMBER, TL_HEADING };

/* After the row's own size handler (rows.c): the section's name runs to the row's margin. */
static void tl_row_size(lv_event_t *e) {
	lv_obj_t *row = lv_event_get_target_obj(e);
	int32_t w = lv_obj_get_width(row) - 2 * KIT_MARGIN;
	if (w > 0) lv_obj_set_width(lv_obj_get_child(row, TL_HEADING), w);
}

static lv_obj_t *tl_make_row(void *ud, lv_obj_t *parent) {
	lv_obj_t *r = rows_make_track_art(NULL, parent);
	lv_obj_t *number = kit_label(r, type_secondary, ROLE_TEXT_DIM, NUM_W);
	lv_obj_align(number, LV_ALIGN_LEFT_MID, KIT_MARGIN, 0);
	lv_obj_t *heading = kit_label(r, type_title, ROLE_TEXT, 480 - 2 * KIT_MARGIN);
	lv_obj_align(heading, LV_ALIGN_LEFT_MID, KIT_MARGIN, 0);
	lv_obj_add_flag(heading, LV_OBJ_FLAG_HIDDEN);
	lv_obj_add_event_cb(r, tl_row_size, LV_EVENT_SIZE_CHANGED, NULL);
	lv_obj_add_event_cb(r, tl_tap, LV_EVENT_SHORT_CLICKED, ud);
	lv_obj_add_event_cb(r, tl_hold, LV_EVENT_LONG_PRESSED, ud); /* as rows_on_long_press, with the copy */
	return r;
}

static const char *section_title(const char *tag) {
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
		role_t band = t->behind ? ROLE_TEXT : ROLE_SURFACE;
		style_pressable(row, band, band);
		band_opa(row, t->behind ? BAND_OPA : LV_OPA_COVER);
		return;
	}
	if (was) {
		band_opa(row, LV_OPA_COVER);
		style_press_only(row, ROLE_SURFACE);
		set_shown(lv_obj_get_child(row, TL_SUB), true); /* rows_bind hides an empty one */
	}
	lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
	rows_set_over_backdrop(row, t->behind);
}

/* The title, its line and the hairline start after the cover, or after an album's number. */
static void tl_text_x(lv_obj_t *row, int32_t x) {
	lv_obj_t *title = lv_obj_get_child(row, TL_TITLE);
	if (lv_obj_get_style_x(title, 0) == x) return;
	rows_text_inset(row, x);
	int32_t w = lv_obj_get_width(row) - KIT_MARGIN - ROWS_RIGHT_W - 8 - x; /* rows_text_inset knows of no duration */
	if (w > 0) lv_obj_set_width(title, w);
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
	i += t->skip;
	const ui_sp_item_t *it;
	size_t n;
	if (read_list(t->key, &it, &n) != UI_SP_READY || i >= n) {
		tl_row_form(t, row, false);
		rows_clear(row);
		kit_label_set(lv_obj_get_child(row, TL_NUMBER), "");
		return;
	}
	bool heading = t->artist && it[i].id[0] == '@';
	tl_row_form(t, row, heading);
	if (heading) {
		kit_label_set(lv_obj_get_child(row, TL_HEADING), section_title(it[i].id));
		return;
	}
	rows_group_line(row, !(t->artist && i + 1 < n && it[i + 1].id[0] == '@')); /* a section's band divides them itself */
	tl_text_x(row, t->album ? NUM_TEXT_X : ROWS_TEXT_X);
	bool related = !strncmp(it[i].id, "artist:", 7);
	rows_art_circle(lv_obj_get_child(row, TL_ART), related);
	if (t->artist && strchr(it[i].id, ':')) {
		lib_album_t a = album_of(&it[i]);
		rows_art_bind(lv_obj_get_child(row, TL_ART), &a);
		rows_bind(row, NULL, a.title, ROLE_TEXT, related ? tr("Artist") : a.artist, "");
		want_cover(a.cover);
		return;
	}
	char path[64], dur[24];
	snprintf(path, sizeof path, "%s%s", sp_track_prefix(t->v.svc), it[i].id);
	role_t role = !it[i].playable ? ROLE_TEXT_FAINT : strcmp(path, ui_playing_path()) == 0 ? ROLE_ACCENT : ROLE_TEXT;
	fmt_duration(dur, sizeof dur, it[i].duration_ms);
	if (t->album) { /* the cover and the artist are the header's: a line only for a track by someone else */
		rows_bind(row, NULL, it[i].title, role, strcmp(it[i].sub, it[0].sub) ? it[i].sub : "", dur);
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

/* The artist's name on an album's header over the backdrop, as the album page's: the cover's tint, or ROLE_TEXT while
 * there is none; light pages and plain ones keep the accent. */
static void tl_paint_byline(tlist_t *t, bool over) {
	bool dark = over && style_appearance() == APPEARANCE_DARK;
	uint32_t tint = dark ? pagebg_view_tint(&t->bg) : 0;
	if (tint) {
		lv_color_t c = nighttint_color(tint & 0xFFFFFF);
		lv_style_value_t cur;
		if (lv_obj_get_local_style_prop(t->byline, LV_STYLE_TEXT_COLOR, &cur, 0) != LV_STYLE_RES_FOUND || !lv_color_eq(cur.color, c))
			lv_obj_set_style_text_color(t->byline, c, 0); /* only a new colour redraws it */
		return;
	}
	lv_obj_remove_local_style_prop(t->byline, LV_STYLE_TEXT_COLOR, 0);
	style_apply(t->byline, PROP_TEXT, dark ? ROLE_TEXT : ROLE_HEADER, 0);
}

/* The colour of the header's cover, which comes with its pixels (a streamed cover has none in the list): they are read
 * now if the file is there, so that a page opened again has its backdrop in its first frame. False while it is not. */
static bool tl_cover_known(tlist_t *t) {
	const char *key = t->art.cover;
	if (strcmp(t->bg_key, key) != 0) {
		snprintf(t->bg_key, sizeof t->bg_key, "%s", key);
		t->bg_color = 0;
	}
	if (!key[0]) return false;
	if (!t->bg_color) t->bg_color = thumbs_color(key);
	if (!t->bg_color && !thumbs_cached(key, MOSAIC_SIZE) && !thumbs_failed(key, MOSAIC_SIZE)) {
		uint16_t *px = malloc(MOSAIC_SIZE * MOSAIC_SIZE * sizeof *px);
		if (px && thumbs_load_now(key, MOSAIC_SIZE, px)) t->bg_color = thumbs_color(key);
		free(px);
	}
	return t->bg_color || thumbs_cached(key, MOSAIC_SIZE);
}

/* The header's picture and the backdrop from it, with what changes over it, as on the album and artist pages: the
 * clear bar, the artist's name, the picture's corners and, over the whole page, the rows and the header's hairline.
 * Without the cover's file (it is on its way, or there is none) the page is plain. Cheap when nothing changed. */
static void tl_refresh_bg(tlist_t *t) {
	view_t *v = &t->v;
	const char *key = tl_cover_known(t) ? t->art.cover : ""; /* first: it reads bg_color */
	const char *own;
	sp_key_service(t->key, &own);
	bool playlist = !strncmp(own, "playlist:", 9);
	bool over = (playlist ? pagebg_view_bind_playlist : pagebg_view_bind)(&t->bg, key, t->bg_color, TL_FADE_Y,
		vlist_scroll_y(v->list));
	uint32_t behind = pagebg_view_behind(&t->bg);
	nav_header_set_clear(v->header, over);
	tl_paint_byline(t, over);
	if (t->artist) {
		rows_art_bind(t->portrait, &t->art);
		/* Round as it draws, not in its pixels: around a circle this large the backdrop is no one colour. */
		if (lv_obj_get_style_radius(t->portrait, 0) != LV_RADIUS_CIRCLE) lv_obj_set_style_radius(t->portrait, LV_RADIUS_CIRCLE, 0);
	} else if (!strcmp(own, "liked")) {
		mosaic_heart(t->mosaic);
	} else {
		mosaic_set_bg_rgb(t->mosaic, t->bg.mean);
		mosaic_bind(t->mosaic, &t->art, t->art.cover[0] ? 1 : 0);
		mosaic_round_over(t->mosaic, t->bg.px, PAGEBG_W, PAGEBG_H, KIT_MARGIN, PAGEBG_LIST_Y + MOSAIC_TOP);
	}
	rows_line_over(t->line, behind != 0);
	set_shown(t->line, v->state == UI_SP_READY && !t->heading_first && !pagebg_view_edge(&t->bg));
	if (behind != t->behind) {
		t->behind = behind;
		vlist_rebind(v->list);
	}
}

static void tl_scrolled(lv_event_t *e) {
	tlist_t *t = lv_event_get_user_data(e);
	pagebg_view_scroll(&t->bg, vlist_scroll_y(t->v.list));
}

/* The Follow pill: outlined while there is something to do, filled with a tick once it is done. */
static void tl_bind_follow(tlist_t *t) {
	set_shown(lv_obj_get_child(t->follow, 0), t->saved);
	/* TR: Artist button. Tap Following to stop following. */
	kit_label_set(kit_button_label(t->follow), t->saved ? tr("Following") : tr("Follow"));
	lv_obj_set_style_border_width(t->follow, t->saved ? 0 : 1, 0);
	lv_obj_set_style_bg_opa(t->follow, t->saved ? FOLLOWING_OPA : LV_OPA_TRANSP, 0);
}

/* The header: which picture (Liked Songs' heart, else the list's own cover, else the first song's; tl_refresh_bg shows
 * it), the name, the count and the buttons. */
static void tl_bind_header(tlist_t *t, ui_sp_list_t st, const ui_sp_item_t *it, size_t n) {
	const char *own;
	sp_key_service(t->key, &own);
	bool ready = st == UI_SP_READY && n;
	bool buttons = ready;
	char meta[96] = "";
	if (ready) snprintf(meta, sizeof meta, trn("%zu song", "%zu songs", (long)n), n);
	lib_album_t a = {0};
	bool liked = !strcmp(own, "liked");
	t->artist_key[0] = '\0';
	t->skip = t->artist && ready && !strcmp(it[0].id, "@profile");
	t->heading_first = t->artist && ready && n > t->skip && it[t->skip].id[0] == '@';
	if (t->artist) {
		buttons = false;
		for (size_t i = 0; ready && i < n; i++) buttons |= it[i].playable;
		if (t->skip && it[0].title[0]) {
			snprintf(t->title, sizeof t->title, "%s", it[0].title);
			rows_header_title(t->v.header, t->title);
		}
	} else if (ready && !strncmp(own, "album:", 6) && it[0].artist_id[0]) {
		snprintf(t->artist_key, sizeof t->artist_key, "%sartist:%s", t->v.svc == SVC_TIDAL ? "tidal:" : "", it[0].artist_id);
		snprintf(t->artist_name, sizeof t->artist_name, "%.127s", it[0].sub);
	}
	if (ready) a = album_of(it);
	if (t->cover[0] && (!t->artist || !a.cover[0])) snprintf(a.cover, sizeof a.cover, "%s", t->cover);
	lv_obj_set_flag(t->mosaic, LV_OBJ_FLAG_HIDDEN, t->artist);
	lv_obj_set_flag(t->portrait, LV_OBJ_FLAG_HIDDEN, !t->artist);
	if (liked) a.cover[0] = '\0'; /* a heart */
	t->art = a;
	int y = mosaic_header_name(t->name_label, t->meta, t->title);
	nav_header_set_large_title_at(t->v.header, MOSAIC_TOP + lv_obj_get_style_height(t->name_label, 0)); /* scrolled away */
	lv_obj_set_flag(t->meta, LV_OBJ_FLAG_HIDDEN, t->artist);
	lv_obj_set_flag(t->byline, LV_OBJ_FLAG_HIDDEN, !t->artist_key[0]);
	if (t->artist) lv_obj_set_y(t->follow, y + 6);
	if (t->artist_key[0]) {
		lv_obj_set_y(t->byline, y);
		kit_label_set(t->byline, t->artist_name);
		lv_obj_set_y(t->meta, y + lv_font_get_line_height(type_label) + 4);
	}
	kit_label_set(t->meta, meta);
	const ui_actions_t *act = ui_actions();
	bool collection = t->artist || !strncmp(t->key, "album:", 6);
	ui_sp_like_t saved = ready && collection && act && act->sp_saved ? act->sp_saved(t->key) : UI_SP_LIKE_NONE;
	bool show_save = !t->artist && saved != UI_SP_LIKE_NONE;
	lv_obj_set_flag(t->save, LV_OBJ_FLAG_HIDDEN, !show_save);
	lv_obj_set_flag(t->follow, LV_OBJ_FLAG_HIDDEN, !t->artist || saved == UI_SP_LIKE_NONE);
	if (t->artist && saved != UI_SP_LIKE_NONE) {
		t->saved = saved == UI_SP_LIKE_YES;
		tl_bind_follow(t);
	}
	if (show_save) {
		t->saved = saved == UI_SP_LIKE_YES;
		lv_obj_t *icon = lv_obj_get_child(t->save, 0);
		kit_label_set(icon, t->saved ? ICON_CHECK_CIRCLE : ICON_PLUS_CIRCLE);
		style_apply(icon, PROP_TEXT, t->saved ? ROLE_SPOTIFY : ROLE_TEXT, 0);
		lv_obj_set_style_text_font(icon, t->saved ? &icons_f44 : &icons_r44, 0);
	}
	int32_t trim = show_save ? (KIT_BUTTON_H + 16) / 2 : 0;
	lv_obj_set_width(t->play, MOSAIC_BUTTON_W - trim);
	lv_obj_set_x(t->shuffle, MOSAIC_BUTTON2_X - trim);
	lv_obj_set_width(t->shuffle, MOSAIC_BUTTON_W - trim);
	lv_obj_set_flag(t->play, LV_OBJ_FLAG_HIDDEN, !buttons);
	lv_obj_set_flag(t->shuffle, LV_OBJ_FLAG_HIDDEN, !buttons);
	want_cover(t->art.cover); /* last: it may free the items */
}

/* All but the picture and what follows from it (tl_refresh_bg, which comes after, with the list where it scrolls). */
static void tl_refresh(tlist_t *t) {
	const ui_sp_item_t *it;
	size_t n;
	ui_sp_list_t st = read_list(t->key, &it, &n);
	set_status(&t->v, st);
	tl_bind_header(t, st, it, n);
	size_t rows = st == UI_SP_READY ? n - t->skip : 0;
	/* TR: A playlist, an album or Liked Songs on the streaming service, with nothing in it. */
	if (st == UI_SP_READY && !rows) show_line(&t->v, t->artist ? tr("Nothing to play here") : tr("No songs yet"), false);
	set_count(&t->v, rows);
}

/* Shown, and not showing a failure (only its tap asks again). */
static void tl_reread(tlist_t *t) {
	if (!visible(&t->v) || t->v.state == UI_SP_FAILED) return;
	tl_refresh(t);
	tl_refresh_bg(t);
}

static void tl_swipe_cancelled(tlist_t *t) {
	if (visible(&t->v)) tl_refresh_bg(t);
}

static void tl_show(tlist_t *t, int32_t scroll_y) {
	const char *rest;
	t->v.svc = sp_key_service(t->key, &rest);
	sp_family_show(t->v.svc);
	bool more = !strncmp(rest, "album:", 6) || !strncmp(rest, "playlist:", 9) || !strncmp(rest, "mix:", 4);
	lv_obj_set_flag(t->more, LV_OBJ_FLAG_HIDDEN, !more);
	nav_header_set_right(t->v.header, more ? KIT_BAR_TARGET : 0);
	t->artist = !strncmp(rest, "artist:", 7);
	t->album = !strncmp(rest, "album:", 6);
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
	for (int k = 0; k < 2; k++) tl_swipe_cancelled(&tls[k]); /* the backdrop is painted again, and the picture's corners into it */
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
	static void tl_playing##k(void) { rebind(&tls[k].v); }                                                       \
	static void tl_restore##k(const char *state) { tl_restore(&tls[k], state); }                                 \
	static void tl_cancelled##k(void) { tl_swipe_cancelled(&tls[k]); }                                           \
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
		.now_playing_changed = tl_playing##k, .restore_state = tl_restore##k, .available = tl_available,        \
		.swipe_cancelled = tl_cancelled##k, .backdrop = true},                                                  \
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
	nav_header_set_large_title(v->header, true); /* the name beside the picture, until it has scrolled away */
	t->more = kit_icon_button(v->header, ICON_DOTS_THREE, 480 - KIT_BAR_TARGET, 0, tl_on_more, t);
	v->list = vlist_create(rows_body(root), KIT_ROW_H, MOSAIC_HEADER_H, tl_make_row, tl_bind_row, t);
	vlist_set_fastscroll(v->list, NULL, NULL);
	nav_header_track(v->header, vlist_scroller(v->list));
	lv_obj_add_event_cb(vlist_scroller(v->list), tl_scrolled, LV_EVENT_SCROLL, t);
	lv_obj_t *h = vlist_header(v->list);
	t->portrait = rows_art_create(h, MOSAIC_SIZE);
	lv_obj_set_pos(t->portrait, KIT_MARGIN, MOSAIC_TOP);
	t->mosaic = mosaic_create(h);
	lv_obj_set_pos(t->mosaic, KIT_MARGIN, MOSAIC_TOP);
	t->name_label = mosaic_header_label(h, type_title, ROLE_TEXT, MOSAIC_TOP, 2);
	t->meta = mosaic_header_label(h, type_caption, ROLE_TEXT_DIM, MOSAIC_TOP, 1);
	/* An album's artist: styled and pressed as the album page's link. */
	t->byline = mosaic_header_label(h, type_label, ROLE_HEADER, MOSAIC_TOP, 1);
	lv_obj_add_flag(t->byline, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_ext_click_area(t->byline, LINK_REACH);
	lv_obj_set_style_opa(t->byline, LV_OPA_50, LV_STATE_PRESSED);
	lv_obj_add_event_cb(t->byline, tl_artist, LV_EVENT_SHORT_CLICKED, t);
	/* Spotify's Follow: a slim pill as wide as its word, under the name (placed at bind), outlined for Follow and filled
	 * with a tick for Following (tl_bind_follow). A press dims it. */
	t->follow = lv_obj_create(h);
	lv_obj_remove_style_all(t->follow);
	lv_obj_set_pos(t->follow, MOSAIC_TEXT_X, MOSAIC_TOP);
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
	t->play = kit_button(h, KIT_BUTTON_PRIMARY, ICON_PLAY, tr("Play"), KIT_MARGIN, MOSAIC_BUTTONS_Y, MOSAIC_BUTTON_W, tl_on_play, t);
	t->shuffle = kit_button(h, KIT_BUTTON_SECONDARY, ICON_SHUFFLE, tr("Shuffle"), MOSAIC_BUTTON2_X, MOSAIC_BUTTONS_Y,
		MOSAIC_BUTTON_W, tl_on_shuffle, t);
	t->save = kit_icon_button_sized(h, ICON_PLUS_CIRCLE, 480 - KIT_MARGIN - KIT_BUTTON_H, MOSAIC_BUTTONS_Y,
		KIT_BUTTON_H, tl_on_save, t);
	/* A bare icon, as Spotify's: no disc at rest or pressed; a press dims it. */
	lv_obj_set_style_bg_opa(t->save, LV_OPA_TRANSP, LV_STATE_PRESSED);
	lv_obj_set_style_opa(t->save, LV_OPA_60, LV_STATE_PRESSED);
	t->line = kit_hairline(h, KIT_MARGIN, TL_LINE_Y, 480 - 2 * KIT_MARGIN, ROLE_SEP);
	pagebg_view_create(&t->bg, root); /* behind the bar and the list */
	make_status(v, MOSAIC_HEADER_H);
	v->retry = hooks[k].retry;
	nav_register(tl_ids[k], &v->scr);
}

/* ---- all three ------------------------------------------------------------------------------- */

void sp_lists_create(void) {
	pl_create();
	al_create();
	tl_create(0);
	tl_create(1);
	style_listen(tl_appearance);
}

/* A screen showing the failure does not ask again by itself (sp_list would): only its tap does. */
void sp_lists_changed(void) {
	if (visible(&pl) && pl.state != UI_SP_FAILED) pl_refresh();
	if (visible(&al) && al.state != UI_SP_FAILED) al_refresh();
	for (int k = 0; k < 2; k++) tl_reread(&tls[k]);
}
