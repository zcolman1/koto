#include "src/ui/scr_artist.h"

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "src/core/lang.h"
#include "src/core/prefs.h"

#include "src/ui/fmt.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/kit.h"
#include "src/ui/mosaic.h"
#include "src/ui/nav.h"
#include "src/ui/nighttint.h"
#include "src/ui/pagebg.h"
#include "src/ui/playbtn.h"
#include "src/ui/rowcache.h"
#include "src/ui/rows.h"
#include "src/ui/scr_album.h"
#include "src/ui/style.h"
#include "src/ui/theme.h"
#include "src/ui/ui.h"
#include "src/ui/vlist.h"

/* One of the two views (spec: the artist's albums as rows or as covers, like Albums): its list,
 * whose header holds its own copy of the page header (mosaic, name, counts and buttons). The
 * grid's is built the first time it is shown: its cells' covers are most of a megabyte. */
typedef struct {
	vlist_t *list;
	lv_obj_t *body, *mosaic, *name_label, *all_link, *counts, *play, *line;
	uint32_t behind; /* its rows' backdrop colour (rows_set_over_backdrop): the whole page's average, else 0 */
} view_t;

/* The header reach's backdrop fades out at the header's hairline (screen rows). */
/* The covers' first row starts this far under the header's hairline (the rows' own art is inset; the covers' is not). */
#define GRID_TOP 16
/* All tracks' reach past its text, as the album page's artist link's. */
#define LINK_REACH 16
#define FADE_Y (KIT_STATUS_H + KIT_TOPBAR_H + PAGEHDR_LINE_Y)
#define PAIR_Y ((KIT_TOPBAR_H - KIT_BAR_PAIR) / 2) /* the bar's more and toggle, a pair */

static struct {
	nav_screen_t scr;
	lv_obj_t *header, *toggle_label;
	pagebg_view_t bg; /* the backdrop, from the mosaic's first album with a cover */
	view_t rows, grid;
	bool grid_shown; /* artist.view: "list" (the default) or "grid" */
	bool view_saving; /* a toggle's artist.view is not written yet: grid_shown is the truth */
	char scroll_view; /* 'g' or 'l': the view the restored entry's scroll was saved in, 0 unknown */
	rowcache_t *cache;
	lib_album_t covers[MOSAIC_COVERS]; /* the artist's first albums by title, for the mosaic */
	size_t n_covers;
	lib_album_t bg_src; /* the backdrop's album: the first by title with a cover; id 0 none */
	int64_t artist;
	size_t albums;
	size_t tracks; /* the artist's tracks, as the Tracks page lists them */
	char name[128];
	/* What the active view currently holds, so returning from an album skips redundant SQLite queries & rebinds. */
	bool loaded;
	int64_t loaded_artist;
	bool loaded_grid;
	library_t *loaded_lib;
	uint32_t loaded_gen;
	char loaded_name[128];
	/* First page prefetched during artist_prepare (on press) so show() avoids re-querying tracks_artist_id. */
	int64_t prep_artist;
	library_t *prep_lib;
	uint32_t prep_gen;
	size_t prep_n;
	lib_album_t prep_albums[16];
} s;

static view_t *active(void) {
	return s.grid_shown ? &s.grid : &s.rows;
}

void artist_set_name(const char *name) {
	snprintf(s.name, sizeof s.name, "%s", name);
}

const char *artist_name(void) {
	return s.name;
}

static size_t fetch(void *ud, size_t offset, size_t limit, void *out) {
	(void)ud;
	library_t *lib = ui_library();
	if (!lib) return 0;
	if (offset == 0 && limit == 16 && s.prep_artist == s.artist && s.prep_lib == lib && s.prep_gen == ui_library_gen()) {
		if (s.prep_n) memcpy(out, s.prep_albums, s.prep_n * sizeof s.prep_albums[0]);
		return s.prep_n;
	}
	return library_albums(lib, &(lib_album_query_t){.artist_id = s.artist, .sort = LIB_SORT_TITLE}, offset, limit, out);
}

static void on_tap(lv_event_t *e) {
	lv_obj_t *row = lv_event_get_current_target(e);
	const lib_album_t *a = rowcache_get(s.cache, vlist_index_of(row));
	if (a) {
		nav_hero_from(lv_obj_get_child(row, 0));
		nav_go(SCR_ALBUM, (intptr_t)a->id);
	}
}

static void on_press(lv_event_t *e) {
	album_prepare(rowcache_get(s.cache, vlist_index_of(lv_event_get_current_target(e))));
}

static void on_long(lv_obj_t *row) {
	rows_album_sheet(rowcache_get(s.cache, vlist_index_of(row)), NULL);
}

static void on_cell_tap(lv_event_t *e) {
	lv_obj_t *cell = lv_event_get_current_target(e);
	size_t index = vlist_index_of(lv_obj_get_parent(cell)) * 2 + (size_t)lv_obj_get_index(cell);
	const lib_album_t *a = rowcache_get(s.cache, index);
	if (a) {
		nav_hero_from(lv_obj_get_child(cell, 0));
		nav_go(SCR_ALBUM, (intptr_t)a->id);
	}
}

static void on_cell_press(lv_event_t *e) {
	lv_obj_t *cell = lv_event_get_current_target(e);
	album_prepare(rowcache_get(s.cache, vlist_index_of(lv_obj_get_parent(cell)) * 2 + (size_t)lv_obj_get_index(cell)));
}

static void on_cell_long(lv_obj_t *cell) {
	rows_album_sheet(rowcache_get(s.cache, vlist_index_of(lv_obj_get_parent(cell)) * 2 + (size_t)lv_obj_get_index(cell)), NULL);
}

static void on_all(lv_event_t *e) {
	(void)e;
	nav_go(SCR_TRACKS, (intptr_t)s.artist);
}

lib_track_query_t artist_tracks_query(int64_t artist) {
	lib_track_query_t q = {.scope = LIB_TRACKS_ARTIST, .id = artist, .sort = LIB_TRACK_SORT_TITLE};
	if (strcmp(prefs_get("artist_tracks.sort", "title"), "album") == 0) q.sort = LIB_TRACK_SORT_ALBUM;
	return q;
}

static lib_track_query_t artist_query(void) {
	return artist_tracks_query(s.artist);
}

/* The source line of playback started from the page. */
static void source_label(char *out, size_t cap) {
	char shown[128];
	snprintf(out, cap, "%s \xc2\xb7 %s", fmt_shown_name(s.name, shown, sizeof shown), tr("All tracks"));
}

/* Every track of the artist, in the Tracks page's order, from the first. */
static void on_play(lv_event_t *e) {
	(void)e;
	if (playbtn_toggle(SCR_ARTIST, (intptr_t)s.artist, NULL)) return;
	char label[160];
	source_label(label, sizeof label);
	lib_track_query_t q = artist_query();
	rows_play(&q, 0, 0, label);
}

static void sync_play(void) {
	playbtn_set(active()->play, playbtn_state(SCR_ARTIST, (intptr_t)s.artist, NULL));
}

/* The same, shuffled. */
static void on_shuffle(lv_event_t *e) {
	(void)e;
	if (!s.tracks) return;
	char label[160];
	source_label(label, sizeof label);
	lib_track_query_t q = artist_query();
	rows_play(&q, (size_t)rand() % s.tracks, 1, label);
}

static void on_more(lv_event_t *e) {
	(void)e;
	lib_track_query_t q = artist_query();
	char shown[128];
	rows_tracks_sheet(fmt_shown_name(s.name, shown, sizeof shown), &q);
}

static lv_obj_t *make_row(void *ud, lv_obj_t *parent) {
	lv_obj_t *r = rows_make_album(ud, parent);
	rows_album_set_chevron(r, true);
	lv_obj_add_event_cb(r, on_tap, LV_EVENT_SHORT_CLICKED, NULL);
	lv_obj_add_event_cb(r, on_press, LV_EVENT_PRESSED, NULL);
	rows_on_long_press(r, on_long);
	return r;
}

static void bind_row(void *ud, lv_obj_t *row, size_t index) {
	(void)ud;
	rows_set_over_backdrop(row, active()->behind);
	const lib_album_t *a = rowcache_get(s.cache, index);
	if (!a) {
		rows_clear(row);
		return;
	}
	char line[128];
	fmt_group_line(line, sizeof line, a); /* "2019 · 8 tracks" */
	rows_art_bind(lv_obj_get_child(row, 0), a);
	rows_bind(row, NULL, a->title, ROLE_TEXT, line, ""); /* no format badge: the chevron closes the row */
}

static lv_obj_t *make_pair(void *ud, lv_obj_t *parent) {
	lv_obj_t *r = rows_make_album_pair(ud, parent);
	for (int c = 0; c < 2; c++) {
		lv_obj_add_event_cb(lv_obj_get_child(r, c), on_cell_tap, LV_EVENT_SHORT_CLICKED, NULL);
		lv_obj_add_event_cb(lv_obj_get_child(r, c), on_cell_press, LV_EVENT_PRESSED, NULL);
		rows_on_long_press(lv_obj_get_child(r, c), on_cell_long);
	}
	return r;
}

static void bind_pair(void *ud, lv_obj_t *row, size_t index) {
	(void)ud;
	rows_set_over_backdrop(row, active()->behind);
	for (int c = 0; c < 2; c++) {
		const lib_album_t *a = rowcache_get(s.cache, index * 2 + (size_t)c);
		char line[128] = "";
		if (a) fmt_group_line(line, sizeof line, a); /* "2019 · 8 tracks": the artist is the page's */
		rows_bind_album_cell(row, c, a, line);
	}
}

/* The first of the artist's albums by title from off with a cover, a few at a time (an artist's albums are few). */
static bool first_cover(library_t *lib, const lib_album_query_t *q, size_t off, size_t end, lib_album_t *out) {
	enum { CHUNK = 8 };
	static lib_album_t more[CHUNK];
	for (; lib && off < end; off += CHUNK) {
		size_t n = library_albums(lib, q, off, end - off < CHUNK ? end - off : CHUNK, more);
		for (size_t i = 0; i < n; i++)
			if (more[i].cover[0]) {
				*out = more[i];
				return true;
			}
		if (n < CHUNK) return false; /* the last (or the end asked for) */
	}
	return false;
}

/* The backdrop's album: the artist's first by title with a cover, the mosaic's mostly; past its four only when none of
 * them has art (once per show). */
static void find_bg(library_t *lib, const lib_album_query_t *q) {
	s.bg_src.id = 0;
	for (size_t i = 0; i < s.n_covers; i++)
		if (s.covers[i].cover[0]) {
			s.bg_src = s.covers[i];
			return;
		}
	if (s.n_covers == MOSAIC_COVERS && !first_cover(lib, q, s.n_covers, SIZE_MAX, &s.bg_src)) s.bg_src.id = 0;
}

/* A press on a row that opens the artist: prefetch the artist's first page of albums (reused by show())
 * and, when the cover backdrop is on, start building the backdrop from the first cover in the mosaic. */
void artist_prepare(int64_t artist) {
	library_t *lib = ui_library();
	if (!lib || !artist) return;
	lib_album_query_t q = {.artist_id = artist, .sort = LIB_SORT_TITLE};
	if (s.prep_artist != artist || s.prep_lib != lib || s.prep_gen != ui_library_gen()) {
		s.prep_n = library_albums(lib, &q, 0, sizeof s.prep_albums / sizeof s.prep_albums[0], s.prep_albums);
		s.prep_artist = artist;
		s.prep_lib = lib;
		s.prep_gen = ui_library_gen();
	}
	if (!pagebg_cover_look()) return;
	size_t lim = s.prep_n < MOSAIC_COVERS ? s.prep_n : MOSAIC_COVERS;
	for (size_t i = 0; i < lim; i++) {
		if (s.prep_albums[i].cover[0]) {
			pagebg_prepare(s.prep_albums[i].cover, s.prep_albums[i].color, FADE_Y);
			return;
		}
	}
}

static void refresh(void) {
	rowcache_clear(s.cache);
	library_t *lib = ui_library();
	lib_album_query_t q = {.artist_id = s.artist, .sort = LIB_SORT_TITLE};
	s.albums = lib ? library_album_count(lib, &q) : 0;
	s.tracks = lib ? library_track_count(lib, &(lib_track_query_t){.scope = LIB_TRACKS_ARTIST, .id = s.artist}) : 0;
	s.n_covers = 0;
	for (size_t i = 0; i < MOSAIC_COVERS && i < s.albums; i++) {
		const lib_album_t *a = rowcache_get(s.cache, i);
		if (!a) break;
		s.covers[s.n_covers++] = *a;
	}
	find_bg(lib, &q);
	char text[160], na[64], nt[64];
	fmt_albums(na, sizeof na, s.albums);
	fmt_tracks(nt, sizeof nt, s.tracks);
	snprintf(text, sizeof text, "%s \xc2\xb7 %s", na, nt);
	view_t *v = active();
	lv_label_set_text(v->counts, text);
	/* As the album page's column: the name, a link (there the artist, here All tracks), the details. */
	char shown[128];
	int32_t link_y = mosaic_header_name(v->name_label, v->all_link, fmt_shown_name(s.name, shown, sizeof shown));
	lv_obj_set_y(v->counts, link_y + lv_font_get_line_height(type_label) + 4);
	mosaic_bind(v->mosaic, s.covers, s.n_covers);
	vlist_set_count(v->list, s.grid_shown ? (s.albums + 1) / 2 : s.albums);
	s.loaded = true;
	s.loaded_artist = s.artist;
	s.loaded_grid = s.grid_shown;
	s.loaded_lib = ui_library();
	s.loaded_gen = ui_library_gen();
	snprintf(s.loaded_name, sizeof s.loaded_name, "%s", s.name);
}

static void make_view(view_t *v, lv_obj_t *root, int32_t row_h, lv_obj_t *(*make)(void *, lv_obj_t *),
	void (*bind)(void *, lv_obj_t *, size_t));
static void refresh_bg(void);

/* Only the view in use is visible and bound (the grid built first, the first time); the top
 * bar's hairline and toggle follow it. */
static void show_view(void) {
	if (s.grid_shown && !s.grid.list) {
		make_view(&s.grid, s.scr.root, ROWS_GRID_H, make_pair, bind_pair);
		lv_obj_move_to_index(s.grid.body, lv_obj_get_index(s.rows.body) + 1); /* beside the rows, under the bar */
	}
	view_t *hidden = s.grid_shown ? &s.rows : &s.grid;
	if (hidden->body) lv_obj_add_flag(hidden->body, LV_OBJ_FLAG_HIDDEN);
	lv_obj_remove_flag(active()->body, LV_OBJ_FLAG_HIDDEN);
	nav_header_track(s.header, vlist_scroller(active()->list));
	lv_label_set_text(s.toggle_label, s.grid_shown ? ICON_LIST : ICON_SQUARES_FOUR); /* the view it switches to */
}

/* The preference is written on the next loop turn, after the toggled frame is out: prefs_set
 * is a write, fsync and rename, which would otherwise sit inside the tap (as ui.c's appearance). */
static void save_view(void *ud) {
	(void)ud;
	s.view_saving = false;
	prefs_set("artist.view", s.grid_shown ? "grid" : "list"); /* a failure is logged */
}

static void on_toggle(lv_event_t *e) {
	(void)e;
	vlist_set_count(active()->list, 0); /* the hidden view keeps no rows bound */
	s.grid_shown = !s.grid_shown;
	if (!s.view_saving) {
		s.view_saving = true;
		lv_async_call(save_view, NULL);
	}
	show_view();
	sync_play();
	refresh();
	vlist_scroll_to(active()->list, 0);
	refresh_bg();
}

static const lib_album_t *bg_album(void) {
	return s.bg_src.id ? &s.bg_src : NULL;
}

/* All tracks over a backdrop, as the album page's artist line: the cover's tint (readable over the frame's brightest),
 * or ROLE_TEXT while there is no thumbnail; light pages keep their own colours, as does a plain page (the accent). */
static void paint_link(lv_obj_t *link, bool over) {
	uint32_t tint = over && style_appearance() == APPEARANCE_DARK ? pagebg_view_tint(&s.bg) : 0;
	if (tint) {
		lv_color_t c = nighttint_color(tint & 0xFFFFFF);
		lv_style_value_t cur;
		if (lv_obj_get_local_style_prop(link, LV_STYLE_TEXT_COLOR, &cur, 0) != LV_STYLE_RES_FOUND ||
			!lv_color_eq(cur.color, c))
			lv_obj_set_style_text_color(link, c, 0); /* only a new colour redraws it */
		return;
	}
	lv_obj_remove_local_style_prop(link, LV_STYLE_TEXT_COLOR, 0);
	style_apply(link, PROP_TEXT, over && style_appearance() == APPEARANCE_DARK ? ROLE_TEXT : ROLE_HEADER, 0);
}

/* The backdrop (none when no album of the mosaic has art) and what changes over it: the clear bar, the mosaic's
 * corners and, over the whole page, the view's rows and its header's hairline. Cheap when nothing
 * changed (a bind builds only for a cover no buffer holds). */
static void refresh_bg(void) {
	view_t *v = active();
	const lib_album_t *a = bg_album();
	bool over = pagebg_view_bind(&s.bg, a ? a->cover : "", a ? a->color : 0, FADE_Y, vlist_scroll_y(v->list));
	uint32_t behind = pagebg_view_behind(&s.bg);
	nav_header_set_clear(s.header, over);
	paint_link(v->all_link, over);
	mosaic_set_bg_rgb(v->mosaic, s.bg.mean);
	mosaic_bind(v->mosaic, s.covers, s.n_covers);
	mosaic_round_over(v->mosaic, s.bg.px, PAGEBG_W, PAGEBG_H, KIT_MARGIN, PAGEBG_LIST_Y + MOSAIC_TOP);
	rows_line_over(v->line, behind != 0);
	/* Cover colour on the header ends sharp at the hairline's row: the edge is the header's end, the line left out. */
	if (pagebg_view_edge(&s.bg)) lv_obj_add_flag(v->line, LV_OBJ_FLAG_HIDDEN);
	else lv_obj_remove_flag(v->line, LV_OBJ_FLAG_HIDDEN);
	if (behind != v->behind) {
		v->behind = behind;
		vlist_rebind(v->list);
	}
}

static bool shown(void) {
	return !lv_obj_has_flag(s.scr.root, LV_OBJ_FLAG_HIDDEN);
}

static void hide(void) {
	pagebg_view_hide(&s.bg);
}

static void swipe_cancelled(void) {
	if (shown()) refresh_bg();
}

static void on_scroll(lv_event_t *e) {
	if (lv_event_get_current_target_obj(e) == vlist_scroller(active()->list))
		pagebg_view_scroll(&s.bg, vlist_scroll_y(active()->list));
}

static void show(intptr_t arg, int32_t scroll_y) {
	s.artist = (int64_t)arg;
	bool grid = s.view_saving ? s.grid_shown : strcmp(prefs_get("artist.view", "list"), "grid") == 0;
	if (grid != s.grid_shown) vlist_set_count(active()->list, 0);
	s.grid_shown = grid;
	/* An offset saved in the other view (toggled on a later artist page) means nothing here. */
	if (s.scroll_view && (s.scroll_view == 'g') != grid) scroll_y = 0;
	s.scroll_view = 0;
	show_view();
	sync_play();
	char shown[128];
	rows_header_title(s.header, fmt_shown_name(s.name, shown, sizeof shown));
	bool same = s.loaded && s.loaded_artist == s.artist && s.loaded_grid == s.grid_shown &&
		s.loaded_lib == ui_library() && s.loaded_gen == ui_library_gen() && strcmp(s.loaded_name, s.name) == 0;
	if (!same) refresh();
	if (vlist_scroll_y(active()->list) != scroll_y) vlist_scroll_to(active()->list, scroll_y);
	refresh_bg();
}

static int32_t scroll_y(void) {
	return vlist_scroll_y(active()->list);
}

static void library_changed(void) {
	s.prep_artist = 0;
	if (!shown()) {
		s.loaded = false;
		return;
	}
	refresh();
	refresh_bg();
}

static void play_changed(void) {
	if (shown()) sync_play();
}

static void art_ready(void) {
	if (shown()) refresh_bg(); /* and the mosaic */
	else mosaic_bind(active()->mosaic, s.covers, s.n_covers);
	vlist_rebind(active()->list);
}

/* An appearance switch or a night tint: the backdrop is painted again, and the mosaic's outer corners were blended
 * into the old colour. */
static void appearance_changed(void) {
	if (shown()) refresh_bg(); /* and the mosaic */
	else mosaic_bind(active()->mosaic, s.covers, s.n_covers);
}

/* The entry's state: the name, then the view its scroll offset belongs to ("\x1fg" or "\x1fl"). */
#define VIEW_SEP '\x1f'

static void save_state(char *out, size_t cap) {
	snprintf(out, cap, "%s%c%c", s.name, VIEW_SEP, s.grid_shown ? 'g' : 'l');
}

static void restore_state(const char *state) {
	const char *sep = strrchr(state, VIEW_SEP);
	s.scroll_view = 0;
	if (sep && (sep[1] == 'g' || sep[1] == 'l') && !sep[2]) {
		snprintf(s.name, sizeof s.name, "%.*s", (int)(sep - state), state);
		s.scroll_view = sep[1];
	} else {
		artist_set_name(state);
	}
}

/* A view's list, with the page header in its scrolling header. */
static void make_view(view_t *v, lv_obj_t *root, int32_t row_h, lv_obj_t *(*make)(void *, lv_obj_t *),
	void (*bind)(void *, lv_obj_t *, size_t)) {
	v->body = rows_body(root);
	/* The album page's header (PAGEHDR_*), its hairline last; the covers' first row GRID_TOP under it. */
	v->list = vlist_create(v->body, row_h, PAGEHDR_H + (row_h == ROWS_GRID_H ? GRID_TOP : 0), make, bind, NULL);
	lv_obj_t *h = vlist_header(v->list);
	v->mosaic = mosaic_create_shown(h, PAGEHDR_ART_THUMB, PAGEHDR_ART);
	lv_obj_set_pos(v->mosaic, KIT_MARGIN, MOSAIC_TOP);
	v->name_label = mosaic_page_label(h, type_title, ROLE_TEXT, MOSAIC_TOP, 2);
	/* All tracks: styled and pressed as the album page's artist link. */
	v->all_link = mosaic_page_label(h, type_label, ROLE_HEADER, MOSAIC_TOP, 1);
	char link[96];
	snprintf(link, sizeof link, "%s \xe2\x80\xba", tr("All tracks")); /* the chevron stays outside the translation */
	lv_label_set_text(v->all_link, link);
	lv_obj_add_flag(v->all_link, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_ext_click_area(v->all_link, LINK_REACH);
	lv_obj_set_style_opa(v->all_link, LV_OPA_50, LV_STATE_PRESSED);
	lv_obj_add_event_cb(v->all_link, on_all, LV_EVENT_SHORT_CLICKED, NULL);
	v->counts = mosaic_page_label(h, type_caption, ROLE_TEXT_DIM, MOSAIC_TOP, 1);
	v->play = kit_button(h, KIT_BUTTON_PRIMARY, ICON_PLAY, tr("Play"), KIT_MARGIN, PAGEHDR_BUTTONS_Y, MOSAIC_BUTTON_W, on_play, NULL);
	kit_button(h, KIT_BUTTON_SECONDARY, ICON_SHUFFLE, tr("Shuffle"), MOSAIC_BUTTON2_X, PAGEHDR_BUTTONS_Y, MOSAIC_BUTTON_W, on_shuffle, NULL);
	v->line = kit_hairline(h, KIT_MARGIN, PAGEHDR_LINE_Y, 480 - 2 * KIT_MARGIN, ROLE_SEP);
	lv_obj_add_event_cb(vlist_scroller(v->list), on_scroll, LV_EVENT_SCROLL, NULL);
}

static bool available(intptr_t arg, const char *state) {
	(void)state;
	return ui_library() && library_track_count(ui_library(), &(lib_track_query_t){.scope = LIB_TRACKS_ARTIST, .id = (int64_t)arg}) > 0;
}

void artist_create(void) {
	lv_obj_t *root = nav_make_root();
	s.scr = (nav_screen_t){.root = root, .show = show, .scroll_y = scroll_y,
		.library_changed = library_changed, .now_playing_changed = play_changed, .play_state_changed = play_changed,
		.art_ready = art_ready,
		.save_state = save_state, .restore_state = restore_state, .available = available, .hide = hide,
		.swipe_cancelled = swipe_cancelled, .backdrop = true};
	s.header = nav_header(root, "", true);
	nav_header_set_large_title(s.header, true);
	nav_header_set_right(s.header, 2 * KIT_BAR_PAIR); /* the more button and the grid/list toggle, a pair */
	kit_icon_button_sized(s.header, ICON_DOTS_THREE, 480 - 2 * KIT_BAR_PAIR, PAIR_Y, KIT_BAR_PAIR, on_more, NULL);
	s.toggle_label = lv_obj_get_child(
		kit_icon_button_sized(s.header, ICON_SQUARES_FOUR, 480 - KIT_BAR_PAIR, PAIR_Y, KIT_BAR_PAIR, on_toggle, NULL), 0);
	s.cache = rowcache_create(sizeof(lib_album_t), 16, 4, fetch, NULL);
	make_view(&s.rows, root, KIT_ROW_H, make_row, bind_row); /* the grid's waits for its first showing; neither view has a
	                                                               fast-scroll bar (the user's choice) */
	pagebg_view_create(&s.bg, root); /* behind the bar and the lists */
	show_view();
	style_listen(appearance_changed);
	nav_register(SCR_ARTIST, &s.scr);
}

void artist_page_bg_changed(void) {
	if (s.scr.root && shown()) refresh_bg();
}
