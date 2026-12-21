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
#include "src/ui/fonts/icons.h"
#include "src/ui/kit.h"
#include "src/ui/mosaic.h"
#include "src/ui/nav.h"
#include "src/ui/nowplaying.h"
#include "src/ui/origin.h"
#include "src/ui/rows.h"
#include "src/ui/scr_pladd.h"
#include "src/ui/scr_spotify.h"
#include "src/ui/sheet.h"
#include "src/ui/spinner.h"
#include "src/ui/theme.h"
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
	sp_refresh_t refresh;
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
	sp_refresh_update(&v->refresh);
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

static enum { PL_PLAYLISTS, PL_MIXES, PL_RECENT } pl_kind;

static const char *pl_list(void) {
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
	if (pl_kind == PL_RECENT && st == UI_SP_READY && !n) show_line(&pl, tr("No recent music"), false);
	set_count(&pl, st == UI_SP_READY ? n : 0);
}

static const char *recent_kind(const ui_sp_item_t *item) {
	if (strncmp(item->id, "album:", 6) == 0) return tr("Album");
	if (strncmp(item->id, "artist:", 7) == 0) return tr("Artist · Top songs");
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

static void open_item(sp_service_t svc, const char *list_key, const char *prefix, size_t index) {
	const ui_sp_item_t *it;
	size_t n;
	if (read_list(svc_key(svc, list_key), &it, &n) != UI_SP_READY || index >= n) return;
	char key[KEY_CAP + sizeof it->id], cover[17], title[128];
	snprintf(key, sizeof key, "%s%s", svc_key(svc, prefix), it[index].id); /* copied: sp_list_open may change what it points to */
	snprintf(cover, sizeof cover, "%s", it[index].cover);
	const char *name = it[index].title;
	if (strcmp(list_key, "recent") == 0 && !readable_title(name)) name = recent_kind(&it[index]);
	snprintf(title, sizeof title, "%s", name);
	sp_list_open(key, cover, title);
}

static void pl_tap(lv_event_t *e) {
	const char *prefix = pl_kind == PL_RECENT ? "" : pl_kind == PL_MIXES ? "mix:" : "playlist:";
	open_item(pl.svc, pl_list(), prefix, vlist_index_of(lv_event_get_current_target(e)));
}

static lv_obj_t *pl_make_row(void *ud, lv_obj_t *parent) {
	lv_obj_t *r = rows_make_album(ud, parent);
	lv_obj_add_event_cb(r, pl_tap, LV_EVENT_SHORT_CLICKED, NULL);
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
	if (pl_kind == PL_RECENT) {
		const char *kind = recent_kind(&it[i]);
		if (readable_title(a.title)) snprintf(a.artist, sizeof a.artist, "%s", kind);
		else snprintf(a.title, sizeof a.title, "%s", kind);
	}
	want_cover(a.cover);
	rows_bind_album_brief(row, &a); /* the name, and "<n> songs · <owner>" (a mix: its line) in the artist's place */
}

static void pl_show(intptr_t arg, int32_t scroll_y) {
	pl_kind = arg == SP_ARG_RECENT ? PL_RECENT : arg >= SP_ARG_MIXES ? PL_MIXES : PL_PLAYLISTS;
	pl.svc = pl_kind == PL_RECENT ? SVC_SPOTIFY : pl_kind == PL_MIXES ? arg - SP_ARG_MIXES : arg;
	const char *mixes = pl.svc == SVC_SPOTIFY ? tr("Made For You") : tr("Mixes & Radio");
	rows_header_title(pl.header, pl_kind == PL_RECENT ? tr("Recently Played") : pl_kind == PL_MIXES ? mixes : tr("Playlists"));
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
	nav_header_set_right(pl.header, KIT_BAR_TARGET);
	sp_refresh_init(&pl.refresh, pl.header, 480 - KIT_BAR_TARGET, pl_key);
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
	set_count(&al, st == UI_SP_READY ? n : 0);
}

static void al_tap(lv_event_t *e) {
	lv_obj_t *cell = lv_event_get_current_target(e);
	open_item(al.svc, "albums", "album:", vlist_index_of(lv_obj_get_parent(cell)) * 2 + (size_t)lv_obj_get_index(cell));
}

static void al_row_tap(lv_event_t *e) {
	open_item(al.svc, "albums", "album:", vlist_index_of(lv_event_get_current_target(e)));
}

static lv_obj_t *al_make_row(void *ud, lv_obj_t *parent) {
	lv_obj_t *r = rows_make_album(ud, parent);
	lv_obj_add_event_cb(r, al_row_tap, LV_EVENT_SHORT_CLICKED, NULL);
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
	for (int c = 0; c < 2; c++) lv_obj_add_event_cb(lv_obj_get_child(r, c), al_tap, LV_EVENT_SHORT_CLICKED, NULL);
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

static const char *al_key(void) {
	return svc_key(al.svc, "albums");
}

static void al_create(void) {
	lv_obj_t *root = nav_make_root();
	al.scr = (nav_screen_t){.root = root, .show = al_show, .scroll_y = al_scroll_y, .hide = al_hide, .art_ready = al_art};
	al.header = nav_header(root, tr("Albums"), true);
	nav_header_set_right(al.header, 2 * KIT_BAR_TARGET); /* refresh, and the grid/list toggle */
	sp_refresh_init(&al.refresh, al.header, 480 - 2 * KIT_BAR_TARGET, al_key);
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
	lv_obj_t *mosaic, *name_label, *meta, *play, *shuffle;
} tlist_t;

static tlist_t tls[2];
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

void sp_radio_open(const char *track_id, const char *title, bool from_now_playing) {
	char key[KEY_CAP], name[sizeof tls[0].title], state[LIST_STATE_CAP];
	snprintf(key, sizeof key, "radio:%s", track_id);
	if (title[0]) snprintf(name, sizeof name, tr("%s Radio"), title); /* as the queue is named (spotify.c's list_label) */
	else snprintf(name, sizeof name, "%s", tr("Song Radio"));
	if (!list_state(key, "", name, state)) return;
	screen_id_t id = free_copy();
	if (!from_now_playing) {
		nav_go_state(id, 0, state);
		return;
	}
	if (!nav_available(id, 0, state)) {
		ui_toast(tr("Not available"));
		return;
	}
	nowplaying_close();
	nav_jump_next(); /* Now Playing is over the page: nothing to slide from (as origin_open) */
	nav_jump_state(id, 0, state);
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

static void tl_tap(lv_event_t *e) {
	tlist_t *t = lv_event_get_user_data(e);
	size_t i = vlist_index_of(lv_event_get_current_target(e));
	const ui_sp_item_t *it;
	size_t n;
	if (read_list(t->key, &it, &n) == UI_SP_READY && i < n && it[i].playable) tl_play(t, i, 0); /* unplayable: nothing */
}

/* The rows a song's hold sheet can have, in their order. */
typedef enum { HOLD_LIKE, HOLD_ADD, HOLD_REMOVE, HOLD_RADIO } hold_row_t;

/* The song a row's hold sheet is about, kept from its opening: the list may change while it is up. rows: the
 * sheet's, in order (Liked Songs only once they are in, for a song that is in them (liked) or not; Remove for a
 * playlist of the account's, pl). */
static struct {
	char id[sizeof ((ui_sp_item_t *)0)->id], title[128], pl[sizeof ((ui_sp_item_t *)0)->id];
	sp_service_t svc;
	bool liked;
	hold_row_t rows[4];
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
	case HOLD_RADIO: sp_radio_open(held.id, held.title, false); break;
	}
}

/* A hold on a Spotify song: a sheet to put it in Liked Songs or take it out (once they are in), to add it to a
 * playlist, to take it out of the playlist shown (one of the account's) and to its radio (TIDAL's songs have none
 * here). */
static void tl_hold(lv_event_t *e) {
	tlist_t *t = lv_event_get_user_data(e);
	size_t i = vlist_index_of(lv_event_get_current_target(e));
	const ui_sp_item_t *it;
	size_t n;
	if (read_list(t->key, &it, &n) != UI_SP_READY || i >= n) return;
	held.svc = t->v.svc;
	snprintf(held.id, sizeof held.id, "%s", it[i].id);
	snprintf(held.title, sizeof held.title, "%s", it[i].title);
	const ui_actions_t *a = ui_actions();
	char path[96];
	held_path(path, sizeof path);
	ui_sp_like_t like = a && a->sp_liked ? a->sp_liked(path) : UI_SP_LIKE_NONE;
	held.liked = like == UI_SP_LIKE_YES;
	held.pl[0] = '\0';
	const char *key;
	sp_key_service(t->key, &key);
	if (strncmp(key, "playlist:", 9) == 0 && pl_editable(key + 9)) snprintf(held.pl, sizeof held.pl, "%s", key + 9);
	const char *options[4];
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
	sheet_open(held.title, options, held.n, tl_hold_chosen, NULL);
}

static lv_obj_t *tl_make_row(void *ud, lv_obj_t *parent) {
	lv_obj_t *r = rows_make_track_art(NULL, parent);
	lv_obj_add_event_cb(r, tl_tap, LV_EVENT_SHORT_CLICKED, ud);
	lv_obj_add_event_cb(r, tl_hold, LV_EVENT_LONG_PRESSED, ud); /* as rows_on_long_press, with the copy */
	return r;
}

static void tl_bind_row(void *ud, lv_obj_t *row, size_t i) {
	tlist_t *t = ud;
	const ui_sp_item_t *it;
	size_t n;
	if (read_list(t->key, &it, &n) != UI_SP_READY || i >= n) {
		rows_clear(row);
		return;
	}
	char path[64], dur[24];
	snprintf(path, sizeof path, "%s%s", sp_track_prefix(t->v.svc), it[i].id);
	role_t role = !it[i].playable ? ROLE_TEXT_FAINT : strcmp(path, ui_playing_path()) == 0 ? ROLE_ACCENT : ROLE_TEXT;
	/* Everything is copied out of the item before sp_cover: a failed write loses the helper and frees the items. */
	lib_album_t a = album_of(&it[i]);
	char title[128], sub[160];
	snprintf(title, sizeof title, "%s", it[i].title);
	snprintf(sub, sizeof sub, "%s", it[i].sub);
	fmt_duration(dur, sizeof dur, it[i].duration_ms);
	rows_art_bind(lv_obj_get_child(row, 0), &a);
	rows_bind(row, NULL, title, role, sub, dur);
	want_cover(a.cover);
}

/* The header: the picture (Liked Songs' heart, else the list's own cover, else the first song's), the name, the count
 * and the buttons. */
static void tl_bind_header(tlist_t *t, ui_sp_list_t st, const ui_sp_item_t *it, size_t n) {
	const char *own;
	sp_key_service(t->key, &own);
	bool liked = strcmp(own, "liked") == 0;
	char meta[96] = "";
	if (st == UI_SP_READY) snprintf(meta, sizeof meta, trn("%zu song", "%zu songs", (long)n), n);
	if (liked) {
		mosaic_heart(t->mosaic);
	} else {
		lib_album_t a = {0};
		if (t->cover[0]) snprintf(a.cover, sizeof a.cover, "%s", t->cover);
		else if (st == UI_SP_READY && n) a = album_of(&it[0]);
		want_cover(a.cover);
		mosaic_bind(t->mosaic, &a, a.cover[0] ? 1 : 0);
	}
	mosaic_header_name(t->name_label, t->meta, t->title);
	lv_label_set_text(t->meta, meta);
	bool buttons = st == UI_SP_READY && n > 0;
	lv_obj_set_flag(t->play, LV_OBJ_FLAG_HIDDEN, !buttons);
	lv_obj_set_flag(t->shuffle, LV_OBJ_FLAG_HIDDEN, !buttons);
}

static void tl_refresh(tlist_t *t) {
	const ui_sp_item_t *it;
	size_t n;
	ui_sp_list_t st = read_list(t->key, &it, &n);
	set_status(&t->v, st);
	tl_bind_header(t, st, it, n);
	set_count(&t->v, st == UI_SP_READY ? n : 0);
}

/* Shown, and not showing a failure (only its tap asks again). */
static void tl_reread(tlist_t *t) {
	if (visible(&t->v) && t->v.state != UI_SP_FAILED) tl_refresh(t);
}

static void tl_show(tlist_t *t, int32_t scroll_y) {
	const char *rest;
	t->v.svc = sp_key_service(t->key, &rest);
	sp_family_show(t->v.svc);
	rows_header_title(t->v.header, t->title);
	t->v.shown = (size_t)-1;
	tl_refresh(t);
	vlist_scroll_to(t->v.list, scroll_y);
	if (strncmp(rest, "playlist:", 9) == 0) {
		const ui_sp_item_t *it;
		size_t n;
		read_list(svc_key(t->v.svc, "playlists"), &it, &n); /* asked for now: a song's hold asks whether the playlist is the account's */
	}
}

static void tl_hide(tlist_t *t) {
	spinner_set(t->v.spinner, false, 0);
	sp_family_hide();
}

static void tl_appearance(void) {
	for (int k = 0; k < 2; k++) tl_reread(&tls[k]); /* the mosaic's corners were blended into the old page colour */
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

/* nav's and the refresh button's hooks take no argument: one set per copy. */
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
	static void tl_retry##k(void) { tl_refresh(&tls[k]); }                                                       \
	static const char *tl_key##k(void) { return tls[k].key; }
TL_HOOKS(0)
TL_HOOKS(1)
#undef TL_HOOKS

static void tl_create(int k) {
	static const struct {
		nav_screen_t scr;
		void (*retry)(void);
		const char *(*key)(void);
	} hooks[2] = {
#define H(k)                                                                                                         \
	{{.show = tl_show##k, .scroll_y = tl_scroll_y##k, .hide = tl_hide##k, .art_ready = tl_art##k,                   \
		.now_playing_changed = tl_playing##k, .restore_state = tl_restore##k, .available = tl_available},       \
		tl_retry##k, tl_key##k}
		H(0), H(1)
#undef H
	};
	tlist_t *t = &tls[k];
	view_t *v = &t->v;
	lv_obj_t *root = nav_make_root();
	v->scr = hooks[k].scr;
	v->scr.root = root;
	v->header = nav_header(root, "Spotify", true);
	nav_header_set_right(v->header, KIT_BAR_TARGET);
	sp_refresh_init(&v->refresh, v->header, 480 - KIT_BAR_TARGET, hooks[k].key);
	v->list = vlist_create(rows_body(root), KIT_ROW_H, MOSAIC_HEADER_H, tl_make_row, tl_bind_row, t);
	vlist_set_fastscroll(v->list, NULL, NULL);
	nav_header_track(v->header, vlist_scroller(v->list));
	lv_obj_t *h = vlist_header(v->list);
	t->mosaic = mosaic_create(h);
	lv_obj_set_pos(t->mosaic, KIT_MARGIN, MOSAIC_TOP);
	t->name_label = mosaic_header_label(h, type_title, ROLE_TEXT, MOSAIC_TOP, 2);
	t->meta = mosaic_header_label(h, type_caption, ROLE_TEXT_DIM, MOSAIC_TOP, 1);
	t->play = kit_button(h, KIT_BUTTON_PRIMARY, ICON_PLAY, tr("Play"), KIT_MARGIN, MOSAIC_BUTTONS_Y, MOSAIC_BUTTON_W, tl_on_play, t);
	t->shuffle = kit_button(h, KIT_BUTTON_SECONDARY, ICON_SHUFFLE, tr("Shuffle"), MOSAIC_BUTTON2_X, MOSAIC_BUTTONS_Y,
		MOSAIC_BUTTON_W, tl_on_shuffle, t);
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
	sp_refresh_update(&pl.refresh);
	sp_refresh_update(&al.refresh);
	for (int k = 0; k < 2; k++) sp_refresh_update(&tls[k].v.refresh);
}
