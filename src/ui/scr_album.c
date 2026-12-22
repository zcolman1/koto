#include "src/ui/scr_album.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "src/core/lang.h"
#include "src/core/prefs.h"
#include "src/ui/fmt.h"
#include "src/ui/groups.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/kit.h"
#include "src/ui/mosaic.h"
#include "src/ui/nav.h"
#include "src/ui/nighttint.h"
#include "src/ui/pagebg.h"
#include "src/ui/rowcache.h"
#include "src/ui/rows.h"
#include "src/ui/scr_artist.h"
#include "src/ui/theme.h"
#include "src/ui/thumbs.h"
#include "src/ui/ui.h"
#include "src/ui/vlist.h"

#define MAX_DISCS 64 /* an album with more shows its tracks without headings */

static struct {
	nav_screen_t scr;
	vlist_t *list;
	rowcache_t *cache;
	albumhdr_t hdr;   /* the cover, the texts and the buttons, in the layout chosen */
	pagebg_view_t bg; /* the backdrop */
	char key[512]; /* the album's identity, the favourite's key; "" when none */
	bool fav;
	lib_album_t album; /* what the header shows; id 0 when none */
	int64_t artist_id; /* the album's one artist, which a tap on its line opens; 0 for Various Artists */
	lib_track_query_t q;
	char label[128];
	size_t n; /* the album's tracks */
	/* Two discs or more: a heading row for each, then its tracks (groups maps the rows); else none, a row a track. */
	lib_disc_t discs[MAX_DISCS];
	groups_t groups;
	bool grouped;
} s;

static size_t fetch(void *ud, size_t offset, size_t limit, void *out) {
	(void)ud;
	return ui_library() ? library_tracks(ui_library(), &s.q, offset, limit, out) : 0;
}

/* The track a list row shows (its place among the album's tracks); false for a disc's heading. */
static bool track_of(size_t row, size_t *track) {
	if (!s.grouped) {
		*track = row;
		return true;
	}
	size_t group, offset;
	if (groups_locate(&s.groups, row, &group, &offset)) return false;
	*track = groups_track_index(&s.groups, row);
	return true;
}

static void on_tap(lv_event_t *e) {
	size_t t;
	if (track_of(vlist_index_of(lv_event_get_current_target(e)), &t)) rows_play(&s.q, t, 0, s.label);
}

static void on_play(lv_event_t *e) {
	(void)e;
	rows_play(&s.q, 0, 0, s.label);
}

/* A tap on the artist line: that artist's page, when the album has one artist. Come from that page, it is Back, so
 * artist, album, artist, album... never piles up in the history. */
static void on_artist(lv_event_t *e) {
	(void)e;
	if (!s.artist_id) return;
	screen_id_t below;
	intptr_t below_arg;
	if (nav_route_below(&below, &below_arg) && below == SCR_ARTIST && (int64_t)below_arg == s.artist_id) {
		nav_back();
		return;
	}
	artist_set_name(s.album.artist); /* the page's title: one artist's album shows that artist's name */
	nav_go(SCR_ARTIST, (intptr_t)s.artist_id);
}

/* A press on the artist line: the artist page's backdrop starts building. */
static void on_artist_press(lv_event_t *e) {
	(void)e;
	if (s.artist_id) artist_prepare(s.artist_id);
}

static void on_shuffle(lv_event_t *e) {
	(void)e;
	if (s.n) rows_play(&s.q, (size_t)rand() % s.n, 1, s.label);
}

/* The heart's icon outline when the album is not a favourite, a red filled heart when it is. */
static void paint_heart(void) {
	lv_obj_t *icon = s.hdr.own_icon;
	style_apply(icon, PROP_TEXT, s.fav ? ROLE_HEART : albumhdr_own_role(&s.hdr), 0);
	const lv_font_t *font = s.fav ? &icons_f32 : &icons_r32;
	if (lv_obj_get_style_text_font(icon, 0) == font) return; /* an unchanged heart redraws nothing */
	lv_obj_set_style_text_font(icon, font, 0);
	lv_obj_center(icon);
}

static void bind_heart(void) {
	userdata_t *u = ui_userdata();
	library_t *lib = ui_library();
	if (!s.album.id || !lib || !library_album_identity(lib, s.album.id, s.key, sizeof s.key)) s.key[0] = '\0';
	s.fav = u && s.key[0] && userdata_is_favourite_album(u, s.key);
	paint_heart();
}

static void on_heart(lv_event_t *e) {
	(void)e;
	userdata_t *u = ui_userdata();
	if (!u) {
		ui_toast("%s", ui_library() ? tr("Favourites are unavailable") : tr("Favourites need the card"));
		return;
	}
	if (!s.key[0]) return;
	bool on = !s.fav;
	if (!userdata_set_favourite_album(u, s.key, on, (int64_t)time(NULL))) {
		ui_toast("%s", tr("Could not save the favourite"));
		return;
	}
	s.fav = on;
	paint_heart();
	ui_favourites_changed();
}

static void on_more(lv_event_t *e) {
	(void)e;
	if (s.album.id) rows_album_sheet(&s.album, bind_heart);
}

static void on_long(lv_obj_t *row) {
	size_t t;
	if (track_of(vlist_index_of(row), &t)) rows_track_sheet(rowcache_get(s.cache, t), NULL);
}

static lv_obj_t *make_row(void *ud, lv_obj_t *parent) {
	lv_obj_t *r = rows_make_grouped(ud, parent); /* a track's numbered form, or a disc's heading */
	lv_obj_add_event_cb(r, on_tap, LV_EVENT_SHORT_CLICKED, NULL);
	rows_on_long_press(r, on_long);
	return r;
}

/* "Disc 2" ("No disc number" for untagged tracks) and "12 tracks · 48 min". */
static void bind_heading(lv_obj_t *row, const lib_disc_t *d) {
	char title[64], count[64], len[64], line[160];
	if (d->disc > 0) snprintf(title, sizeof title, tr("Disc %d"), d->disc);
	else snprintf(title, sizeof title, "%s", tr("No disc number"));
	fmt_tracks(count, sizeof count, (size_t)d->tracks);
	fmt_listen(len, sizeof len, d->duration_ms);
	snprintf(line, sizeof line, "%s \xc2\xb7 %s", count, len);
	rows_bind_group_heading(row, title, line, s.hdr.behind);
}

static void bind_row(void *ud, lv_obj_t *row, size_t index) {
	(void)ud;
	size_t i = 0, group, offset;
	if (s.grouped && groups_locate(&s.groups, index, &group, &offset)) {
		bind_heading(row, &s.discs[group]);
		return;
	}
	track_of(index, &i);
	const lib_track_t *t = rowcache_get(s.cache, i);
	char num[16] = "", dur[24] = "";
	role_t role = ROLE_TEXT;
	if (t) {
		snprintf(num, sizeof num, "%d", t->number > 0 ? t->number : (int)i + 1);
		fmt_duration(dur, sizeof dur, t->duration_ms);
		if (strcmp(t->path, ui_playing_path()) == 0) role = ROLE_ACCENT;
	}
	rows_bind_group_numbered(row, num, t ? t->title : "", role, dur);
	rows_set_over_backdrop(row, s.hdr.behind); /* after the bind, which resets the press */
	/* A disc's last track: the next disc's band divides them, no hairline on it. */
	if (s.grouped && index + 1 < groups_rows(&s.groups) && groups_locate(&s.groups, index + 1, &group, &offset))
		rows_group_line(row, false);
}

/* The album's discs, and the rows: grouped under headings when it has two or more. */
static size_t build_rows(library_t *lib) {
	groups_free(&s.groups);
	s.grouped = false;
	size_t nd = lib && s.q.id ? library_album_discs(lib, s.q.id, s.discs, MAX_DISCS) : 0;
	if (nd < 2 || nd == MAX_DISCS) return s.n; /* one disc, or more than the headings hold */
	size_t counts[MAX_DISCS];
	unsigned char first[MAX_DISCS] = {0};
	size_t total = 0;
	for (size_t i = 0; i < nd; i++) total += counts[i] = (size_t)s.discs[i].tracks;
	if (total != s.n || !groups_build(&s.groups, counts, first, nd)) return s.n; /* changing under us: plain */
	s.grouped = true;
	return groups_rows(&s.groups);
}

/* "2017 · 41 min": the year when tagged, then the length. */
static void album_meta(char *out, size_t cap, const lib_album_t *a) {
	char d[64];
	fmt_listen(d, sizeof d, a->duration_ms);
	if (a->year) snprintf(out, cap, "%d \xc2\xb7 %s", a->year, d);
	else snprintf(out, cap, "%s", d);
}

static void refresh(void) {
	lib_album_t *a = &s.album;
	library_t *lib = ui_library();
	char meta[200] = "", year[24] = "", shown[128] = "";
	const char *artist = "";
	bool known = lib && library_album(lib, s.q.id, a);
	if (known) {
		album_meta(meta, sizeof meta, a);
		if (a->year) snprintf(year, sizeof year, "%d", a->year);
		artist = fmt_shown_name(a->artist, shown, sizeof shown);
		snprintf(s.label, sizeof s.label, "%s", a->title);
		s.artist_id = library_album_artist(lib, a->id);
	} else {
		memset(a, 0, sizeof *a);
		s.artist_id = 0;
	}
	albumhdr_set(&s.hdr, &(albumhdr_text_t){.album = known ? a : NULL, .artist = artist, .meta = meta, .brief = year, .own = true});
	lv_obj_set_flag(s.hdr.artist, LV_OBJ_FLAG_CLICKABLE, s.artist_id != 0);
	bind_heart();
	rowcache_clear(s.cache);
	s.n = lib ? library_track_count(lib, &s.q) : 0;
	vlist_set_count(s.list, build_rows(lib));
}

/* The backdrop for the album's cover (an album without art: none), and what changes over it. */
static void refresh_bg(void) {
	/* Grouped, the first disc's band is the header's end: no hairline on it. */
	albumhdr_bind_bg(&s.hdr, s.album.cover, s.album.color, !s.grouped);
	paint_heart();
}

static void show(intptr_t arg, int32_t scroll_y) {
	s.q = (lib_track_query_t){.scope = LIB_TRACKS_ALBUM, .id = (int64_t)arg};
	refresh();
	vlist_scroll_to(s.list, scroll_y);
	refresh_bg();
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
	(void)e;
	albumhdr_scrolled(&s.hdr);
}

static int32_t scroll_y(void) {
	return vlist_scroll_y(s.list);
}

static void library_changed(void) {
	if (!shown()) return;
	refresh();
	refresh_bg();
}

static void now_playing_changed(void) {
	if (!lv_obj_has_flag(s.scr.root, LV_OBJ_FLAG_HIDDEN)) vlist_rebind(s.list);
}

/* Only the header has art. */
static void art_ready(void) {
	if (shown()) refresh_bg();
	else if (s.hdr.art) rows_art_bind(s.hdr.art, s.album.id ? &s.album : NULL);
}

/* An appearance switch or a night tint: the backdrop is painted again, and the cover's corners were blended into the
 * old colour; bind it again. */
static void appearance_changed(void) {
	art_ready();
}

static bool available(intptr_t arg, const char *state) {
	(void)state;
	lib_album_t a;
	return ui_library() && library_album(ui_library(), (int64_t)arg, &a);
}

static bool hero_begin(hero_target_t *out) {
	if (!s.hdr.art) return false; /* the poster's cover is the backdrop, none to fly: the page slides */
	out->scrolled = vlist_scroll_y(s.list) != 0;
	out->dst = (hero_rect_t){s.hdr.at.art_x, PAGEBG_LIST_Y + s.hdr.at.art_y, s.hdr.at.art};
	out->bg_px = s.bg.px;
	out->bg_scroll = s.bg.scroll;
	out->fill_rgb = s.album.id && s.album.color ? s.album.color : style_rgb(ROLE_PRESSED);
	if (s.album.id && s.album.cover[0]) {
		/* The 220 px one first when the cover is no larger at either end (not from the Cover Flow's 280): a third of
		 * the pixels to copy, tint and halve before the first frame. */
		static const int large[] = {400, 220, 160, 64}, small[] = {220, 400, 160, 64};
		const int *sizes = out->dst.size <= 220 && out->from_size <= 220 ? small : large;
		for (size_t i = 0; i < sizeof large / sizeof large[0]; i++) {
			const uint16_t *px = thumbs_cached(s.album.cover, sizes[i]);
			if (px) {
				out->src_px = px;
				out->src_size = sizes[i];
				break;
			}
		}
	}
	if (!out->scrolled) lv_obj_add_flag(s.hdr.art, LV_OBJ_FLAG_HIDDEN);
	return true;
}

static void hero_end(void) {
	if (s.hdr.art) lv_obj_remove_flag(s.hdr.art, LV_OBJ_FLAG_HIDDEN);
}

void album_create(void) {
	lv_obj_t *root = nav_make_root();
	s.scr = (nav_screen_t){.root = root, .show = show, .scroll_y = scroll_y, .library_changed = library_changed,
		.now_playing_changed = now_playing_changed, .art_ready = art_ready, .hide = hide, .available = available,
		.swipe_cancelled = swipe_cancelled, .backdrop = true, .hero_begin = hero_begin, .hero_end = hero_end};
	s.q = (lib_track_query_t){.scope = LIB_TRACKS_ALBUM};
	lv_obj_t *bar = nav_header(root, "", true);
	s.cache = rowcache_create(sizeof(lib_track_t), 32, 4, fetch, NULL);
	s.list = vlist_create(rows_body(root), KIT_ROW_H, PAGEHDR_H, make_row, bind_row, NULL);
	nav_header_track(bar, vlist_scroller(s.list)); /* no fast-scroll bar on an album (the user's choice) */
	lv_obj_add_event_cb(vlist_scroller(s.list), on_scroll, LV_EVENT_SCROLL, NULL);
	pagebg_view_create(&s.bg, root); /* behind the bar and the list */
	s.hdr = (albumhdr_t){.on_artist = on_artist, .on_artist_press = on_artist_press, .on_play = on_play, .on_shuffle = on_shuffle,
		.on_own = on_heart, .on_more = on_more, .own = ICON_HEART};
	albumhdr_create(&s.hdr, bar, s.list, &s.bg);
	albumhdr_set(&s.hdr, &(albumhdr_text_t){.artist = "", .meta = "", .brief = "", .own = true});
	paint_heart();
	style_listen(appearance_changed);
	nav_register(SCR_ALBUM, &s.scr);
}

void album_page_bg_changed(void) {
	if (s.scr.root && shown()) refresh_bg();
}
