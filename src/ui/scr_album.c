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

_Static_assert(PAGEBG_LIST_Y == KIT_STATUS_H + KIT_TOPBAR_H, "the list starts under the status bar and the top bar");

/* How far past the artist line a tap still opens the artist: the line itself is shorter than a touch target. */
#define ARTIST_REACH 16
/* The title wraps to three lines: with the format's line too the column still ends at the cover's foot. */
#define TITLE_LINES 3
#define TAG_PAD 8 /* the format pill's padding either side of its text */
#define PAIR_Y ((KIT_TOPBAR_H - KIT_BAR_PAIR) / 2) /* the bar's heart and more, a pair */
#define MAX_DISCS 64 /* an album with more shows its tracks without headings */

#define BIG_THUMB 400
#define TEXT_W (480 - 2 * KIT_MARGIN)
/* The button row: a wide Play capsule, then Shuffle and the heart as circles, 16 px apart, margin to margin; centred,
 * Play between the two. */
#define ROW_GAP 16
#define PLAY_W (TEXT_W - 2 * (KIT_BUTTON_H + ROW_GAP))
#define SHUFFLE_X (KIT_MARGIN + PLAY_W + ROW_GAP)
#define HEART_X (SHUFFLE_X + KIT_BUTTON_H + ROW_GAP)
#define CENTRED_ART 304
/* The side buttons: four circles beside the cover, every gap (cover to circles, circle to circle) SIDE_GAP. */
#define SIDE_BTN 72
#define SIDE_GAP 18
#define SIDE_ART (4 * SIDE_BTN + 3 * SIDE_GAP)
#define SIDE_X (KIT_MARGIN + SIDE_ART + SIDE_GAP)
/* The poster's title stands on its buttons and grows up into the cover: the list starts at one place on every album. */
#define POSTER_BUTTONS_Y 380
#define POSTER_LINE_Y (POSTER_BUTTONS_Y + KIT_BUTTON_H + 20)

/* Where a layout puts an album's header, in the list header's rows (screen - PAGEBG_LIST_Y). */
typedef struct {
	int art_x, art_y, art; /* art 0: the poster's, in the backdrop */
	int title_y, title_h, artist_y, meta_y, buttons_y, line_y;
} place_t;

static struct {
	nav_screen_t scr;
	vlist_t *list;
	rowcache_t *cache;
	lv_obj_t *art, *title, *artist, *meta, *tag;
	lv_obj_t *bar, *heart, *heart_icon, *play, *shuffle;
	lv_obj_t *line; /* the header's hairline */
	pagebg_view_t bg; /* the backdrop */
	uint32_t behind; /* the rows' backdrop colour (rows_set_over_backdrop): the whole page's average, else 0 */
	char key[512]; /* the album's identity, the favourite's key; "" when none */
	bool fav;
	lib_album_t album; /* what the header shows; id 0 when none */
	int64_t artist_id; /* the album's one artist, which a tap on its line opens; 0 for Various Artists */
	lib_track_query_t q;
	char label[128];
	album_layout_t lay; /* the layout built */
	place_t at;
	style_ink_t ink, ink_right; /* the bar's: Back's, and its button's */
	lv_obj_t *more;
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

static const lv_font_t *title_font(album_layout_t lay) {
	return lay == ALBUM_POSTER ? type_display : type_title;
}

static int text_w(const lv_font_t *font, const char *text) {
	lv_point_t sz;
	lv_text_get_size(&sz, text, font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
	return sz.x;
}

static place_t place_of(album_layout_t lay, const char *title) {
	place_t p = {.art_x = KIT_MARGIN, .art_y = MOSAIC_TOP, .art = PAGEHDR_ART, .buttons_y = PAGEHDR_BUTTONS_Y, .line_y = PAGEHDR_LINE_Y};
	if (lay == ALBUM_COMPACT) return p;
	const lv_font_t *f = title_font(lay);
	int lh = lv_font_get_line_height(f), label = lv_font_get_line_height(type_label), cap = lv_font_get_line_height(type_caption);
	lv_point_t sz;
	lv_text_get_size(&sz, title, f, 0, 0, TEXT_W, LV_TEXT_FLAG_NONE);
	p.title_h = sz.y > lh ? 2 * lh : lh;
	if (lay == ALBUM_POSTER) {
		p.art = 0;
		p.buttons_y = POSTER_BUTTONS_Y;
		p.line_y = POSTER_LINE_Y;
		p.artist_y = p.meta_y = POSTER_BUTTONS_Y - 20 - label;
		p.title_y = p.artist_y - 2 - p.title_h;
		return p;
	}
	p.art = lay == ALBUM_SIDE ? SIDE_ART : CENTRED_ART;
	if (lay == ALBUM_CENTRED) p.art_x = (480 - p.art) / 2;
	p.title_y = p.art_y + p.art + 16;
	p.artist_y = p.title_y + p.title_h + 2;
	p.meta_y = p.artist_y + label + 4;
	p.buttons_y = p.meta_y + cap + 20;
	p.line_y = lay == ALBUM_SIDE ? p.buttons_y : p.buttons_y + KIT_BUTTON_H + 20;
	return p;
}

static const char *const layout_names[ALBUM_LAYOUTS] = {"compact", "centred", "poster", "side"};

const char *album_layout_name(album_layout_t l) {
	return layout_names[l];
}

const char *album_layout_label(album_layout_t l) {
	static const char *const labels[ALBUM_LAYOUTS] = {TR_MARK("Compact"), TR_MARK("Centred"), TR_MARK("Poster"), TR_MARK("Side buttons")};
	return labels[l];
}

album_layout_t album_page_layout(void) {
	const char *v = prefs_get("ui.album_layout", "");
	for (int l = 0; l < ALBUM_LAYOUTS; l++)
		if (strcmp(v, layout_names[l]) == 0) return (album_layout_t)l;
	return ALBUM_CENTRED;
}

/* The layout an album gets: one without a cover has no poster. */
static album_layout_t layout_for(const lib_album_t *a) {
	album_layout_t l = album_page_layout();
	return l == ALBUM_POSTER && !(a->id && a->cover[0]) ? ALBUM_CENTRED : l;
}

/* The header reach's backdrop fades out at the header's hairline (screen rows). */
static int fade_y(const place_t *p) {
	return PAGEBG_LIST_Y + p->line_y;
}

void album_prepare(const lib_album_t *a) {
	if (!a || !a->id || !a->cover[0]) return;
	album_layout_t lay = layout_for(a);
	place_t p = place_of(lay, a->title);
	if (lay != ALBUM_COMPACT) thumbs_prefetch(a->cover, BIG_THUMB);
	if (lay == ALBUM_POSTER) pagebg_prepare_poster(a->cover, a->color, fade_y(&p), PAGEBG_LIST_Y + p.title_y);
	else pagebg_prepare(a->cover, a->color, fade_y(&p));
}

static void on_shuffle(lv_event_t *e) {
	(void)e;
	if (s.n) rows_play(&s.q, (size_t)rand() % s.n, 1, s.label);
}

static role_t heart_role(void) {
	return lv_obj_get_parent(s.heart) == s.bar ? nav_header_icon_role(s.bar) : ROLE_TEXT;
}

/* The heart's icon outline when the album is not a favourite, a red filled heart when it is. */
static void paint_heart(void) {
	style_apply(s.heart_icon, PROP_TEXT, s.fav ? ROLE_HEART : heart_role(), 0);
	const lv_font_t *font = s.fav ? &icons_f32 : &icons_r32;
	if (lv_obj_get_style_text_font(s.heart_icon, 0) == font) return; /* an unchanged heart redraws nothing */
	lv_obj_set_style_text_font(s.heart_icon, font, 0);
	lv_obj_center(s.heart_icon);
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
	rows_bind_group_heading(row, title, line, s.behind);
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
	rows_set_over_backdrop(row, s.behind); /* after the bind, which resets the press */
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

/* The title (up to three lines), and under it the artist, the details and the format at their natural heights. With
 * three title lines the format's line ends level with the cover's foot, clear of the buttons. */
static void set_title(const char *text, bool tagged) {
	int32_t artist_y = mosaic_header_name_lines(s.title, s.artist, text, TITLE_LINES);
	int32_t meta_y = artist_y + lv_font_get_line_height(type_label) + 4;
	lv_obj_set_y(s.meta, meta_y);
	lv_obj_set_y(s.tag, meta_y + lv_font_get_line_height(type_caption) + 2);
	if (tagged) lv_obj_remove_flag(s.tag, LV_OBJ_FLAG_HIDDEN);
	else lv_obj_add_flag(s.tag, LV_OBJ_FLAG_HIDDEN);
}

/* "2017 · 41 min": the year when tagged, then the length. */
static void album_meta(char *out, size_t cap, const lib_album_t *a) {
	char d[64];
	fmt_listen(d, sizeof d, a->duration_ms);
	if (a->year) snprintf(out, cap, "%d \xc2\xb7 %s", a->year, d);
	else snprintf(out, cap, "%s", d);
}

/* Text sized to its one line, at most max wide, at (x, y). Its width. */
static int put_line(lv_obj_t *l, const char *text, int x, int y, int max) {
	int w = text_w(lv_obj_get_style_text_font(l, 0), text);
	if (w > max) w = max;
	lv_obj_set_width(l, w);
	lv_obj_set_pos(l, x, y);
	lv_label_set_text(l, text);
	return w;
}

static void build_header(album_layout_t lay);

/* The texts of the three new layouts, and the header's height, which follows the title's lines. */
static void place_text(const lib_album_t *a, const char *artist, const char *meta) {
	const place_t *p = &s.at;
	lv_obj_set_pos(s.title, KIT_MARGIN, p->title_y);
	lv_obj_set_size(s.title, TEXT_W, p->title_h);
	lv_label_set_text(s.title, a->title);
	bool centred = s.lay == ALBUM_CENTRED, tagged = a->format[0] && s.lay != ALBUM_POSTER;
	if (s.lay == ALBUM_POSTER) { /* "Lorde · 2017" */
		char year[24] = "";
		if (a->year) snprintf(year, sizeof year, "\xc2\xb7 %d", a->year);
		int yw = year[0] ? text_w(type_label, year) + 8 : 0;
		int w = put_line(s.artist, artist, KIT_MARGIN, p->artist_y, TEXT_W - yw);
		put_line(s.meta, year, KIT_MARGIN + w + 8, p->artist_y, TEXT_W);
	} else {
		int aw = text_w(type_label, artist);
		if (aw > TEXT_W) aw = TEXT_W;
		put_line(s.artist, artist, centred ? (480 - aw) / 2 : KIT_MARGIN, p->artist_y, TEXT_W);
		int mw = text_w(type_caption, meta), tw = tagged ? text_w(type_caption, a->format) + 2 * TAG_PAD + 12 : 0;
		int x = centred ? (480 - mw - tw) / 2 : KIT_MARGIN;
		put_line(s.meta, meta, x, p->meta_y, TEXT_W);
		lv_obj_set_pos(s.tag, x + mw + 12, p->meta_y);
	}
	if (tagged) lv_obj_remove_flag(s.tag, LV_OBJ_FLAG_HIDDEN);
	else lv_obj_add_flag(s.tag, LV_OBJ_FLAG_HIDDEN);
}

/* The header for this album: built again for another layout, then everything under the title in its place. */
static void place_header(const lib_album_t *a) {
	album_layout_t lay = layout_for(a);
	if (lay != s.lay) build_header(lay);
	s.at = place_of(lay, a->id ? a->title : "");
	lv_obj_set_y(s.line, s.at.line_y);
	if (lay == ALBUM_CENTRED) {
		lv_obj_set_y(s.play, s.at.buttons_y);
		lv_obj_set_y(s.shuffle, s.at.buttons_y);
		lv_obj_set_y(s.heart, s.at.buttons_y);
	}
	vlist_set_header_h(s.list, s.at.line_y + 1);
	int32_t gone = s.at.title_y + s.at.title_h; /* the scroll that takes the title under the bar */
	nav_header_set_large_title_at(s.bar, lay == ALBUM_COMPACT ? 0 : gone);
	nav_header_set_line_at(s.bar, lay == ALBUM_POSTER ? gone : 0); /* no line across the cover */
	/* The cover is in the page's first frame: one a press has not brought in by now is read here. */
	if (lay == ALBUM_COMPACT || lay == ALBUM_POSTER || !a->id || !a->cover[0] || thumbs_cached(a->cover, BIG_THUMB) ||
		thumbs_failed(a->cover, BIG_THUMB)) return;
	uint16_t *px = malloc((size_t)BIG_THUMB * BIG_THUMB * sizeof *px);
	uint32_t t0 = lv_tick_get();
	if (px && thumbs_load_now(a->cover, BIG_THUMB, px)) printf("album: cover loaded at show in %u ms\n", (unsigned)lv_tick_elaps(t0));
	free(px);
}

static void refresh(void) {
	lib_album_t *a = &s.album;
	library_t *lib = ui_library();
	if (lib && library_album(lib, s.q.id, a)) {
		place_header(a);
		char meta[200];
		album_meta(meta, sizeof meta, a);
		char shown[128];
		const char *artist = fmt_shown_name(a->artist, shown, sizeof shown);
		lv_label_set_text(s.tag, a->format);
		if (s.lay == ALBUM_COMPACT) {
			lv_label_set_text(s.artist, artist);
			lv_label_set_text(s.meta, meta);
			set_title(a->title, a->format[0]);
		} else {
			place_text(a, artist, meta);
		}
		rows_header_title(s.bar, a->title);
		snprintf(s.label, sizeof s.label, "%s", a->title);
		if (s.art) rows_art_bind(s.art, a);
		s.artist_id = library_album_artist(lib, a->id);
	} else {
		memset(a, 0, sizeof *a);
		place_header(a);
		lv_label_set_text(s.artist, "");
		lv_label_set_text(s.meta, "");
		lv_label_set_text(s.tag, "");
		lv_label_set_text(s.title, "");
		lv_obj_add_flag(s.tag, LV_OBJ_FLAG_HIDDEN);
		rows_header_title(s.bar, "");
		if (s.art) rows_art_bind(s.art, NULL);
		s.artist_id = 0;
	}
	if (s.artist_id) lv_obj_add_flag(s.artist, LV_OBJ_FLAG_CLICKABLE);
	else lv_obj_remove_flag(s.artist, LV_OBJ_FLAG_CLICKABLE);
	bind_heart();
	rowcache_clear(s.cache);
	s.n = lib ? library_track_count(lib, &s.q) : 0;
	vlist_set_count(s.list, build_rows(lib));
}

/* The artist line over a backdrop: the cover's tint (readable over the frame's brightest), or ROLE_TEXT while there is
 * no thumbnail; light pages keep their own colours, as does a plain page (the accent). */
static void paint_artist(bool over) {
	uint32_t tint = over && style_appearance() == APPEARANCE_DARK ? pagebg_view_tint(&s.bg) : 0;
	if (tint) {
		lv_color_t c = nighttint_color(tint & 0xFFFFFF);
		lv_style_value_t cur;
		if (lv_obj_get_local_style_prop(s.artist, LV_STYLE_TEXT_COLOR, &cur, 0) != LV_STYLE_RES_FOUND ||
			!lv_color_eq(cur.color, c))
			lv_obj_set_style_text_color(s.artist, c, 0); /* only a new colour redraws it */
		return;
	}
	lv_obj_remove_local_style_prop(s.artist, LV_STYLE_TEXT_COLOR, 0);
	style_apply(s.artist, PROP_TEXT, over && style_appearance() == APPEARANCE_DARK ? ROLE_TEXT : ROLE_HEADER, 0);
}

/* The bar's text reads over what a poster has behind it as it scrolls. */
static void ink_bar(void) {
	/* The rows the text is in, the middle of the bar. */
	int mid = (KIT_STATUS_H + PAGEBG_LIST_Y) / 2;
	s.ink = pagebg_view_ink(&s.bg, PAGEBG_INK_LEFT, mid - 16, mid + 16, s.ink);
	s.ink_right = pagebg_view_ink(&s.bg, PAGEBG_INK_CORNER, mid - 16, mid + 16, s.ink_right);
	nav_header_set_ink(s.bar, s.ink, s.ink_right);
}

/* The backdrop for the album's cover (an album without art: none), and what changes over it: the clear bar, the
 * artist line, the cover's corners and, over the whole page, the rows and the header's hairline. Cheap when nothing
 * changed (a bind builds only for a cover no buffer holds). */
static void refresh_bg(void) {
	bool cover = s.album.id && s.album.cover[0];
	const char *key = cover ? s.album.cover : "";
	uint32_t color = cover ? s.album.color : 0;
	bool over = s.lay == ALBUM_POSTER
		? pagebg_view_bind_poster(&s.bg, key, color, fade_y(&s.at), PAGEBG_LIST_Y + s.at.title_y, vlist_scroll_y(s.list))
		: pagebg_view_bind(&s.bg, key, color, fade_y(&s.at), vlist_scroll_y(s.list));
	ink_bar();
	uint32_t behind = pagebg_view_behind(&s.bg);
	nav_header_set_clear(s.bar, over);
	paint_heart();
	paint_artist(over);
	if (s.art) {
		rows_art_set_bg_rgb(s.art, s.bg.mean);
		rows_art_bind(s.art, s.album.id ? &s.album : NULL);
		/* The corners into the backdrop's own pixels behind them, not its average (a gradient or blur varies). */
		rows_art_round_over(s.art, s.bg.px, PAGEBG_W, PAGEBG_H, s.at.art_x, PAGEBG_LIST_Y + s.at.art_y);
	}
	rows_line_over(s.line, behind != 0);
	/* Cover colour on the header ends sharp at the hairline's row: the edge is the header's end, the line left out. */
	/* Grouped, the first disc's band is the end: no hairline on it either. */
	if (pagebg_view_edge(&s.bg) || s.grouped) lv_obj_add_flag(s.line, LV_OBJ_FLAG_HIDDEN);
	else lv_obj_remove_flag(s.line, LV_OBJ_FLAG_HIDDEN);
	if (behind != s.behind) {
		s.behind = behind;
		vlist_rebind(s.list);
	}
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
	pagebg_view_scroll(&s.bg, vlist_scroll_y(s.list));
	ink_bar();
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
	else if (s.art) rows_art_bind(s.art, s.album.id ? &s.album : NULL);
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
	if (!s.art) return false; /* the poster's cover is the backdrop, none to fly: the page slides */
	out->scrolled = vlist_scroll_y(s.list) != 0;
	out->dst = (hero_rect_t){s.at.art_x, PAGEBG_LIST_Y + s.at.art_y, s.at.art};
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
	if (!out->scrolled) lv_obj_add_flag(s.art, LV_OBJ_FLAG_HIDDEN);
	return true;
}

static void hero_end(void) {
	if (s.art) lv_obj_remove_flag(s.art, LV_OBJ_FLAG_HIDDEN);
}

/* A filled circle with a glyph of the 32 px icons. */
static lv_obj_t *circle(lv_obj_t *h, const char *glyph, int x, int y, int size, lv_event_cb_t cb) {
	lv_obj_t *b = kit_icon_button_sized(h, glyph, x, y, size, cb, NULL);
	style_pressable(b, ROLE_SURFACE, ROLE_PRESSED);
	style_apply(lv_obj_get_child(b, 0), PROP_TEXT, ROLE_TEXT, 0);
	return b;
}

static lv_obj_t *bar_icon(const char *glyph, int x, lv_event_cb_t cb) {
	lv_obj_t *b = kit_icon_button_sized(s.bar, glyph, x, PAIR_Y, KIT_BAR_PAIR, cb, NULL);
	style_apply(lv_obj_get_child(b, 0), PROP_TEXT, nav_header_icon_role(s.bar), 0);
	return b;
}

static void build_header(album_layout_t lay) {
	lv_obj_t *h = vlist_header(s.list);
	if (s.heart && lv_obj_get_parent(s.heart) == s.bar) lv_obj_delete(s.heart);
	if (s.more && lv_obj_get_parent(s.more) == s.bar) lv_obj_delete(s.more);
	lv_obj_clean(h);
	nav_header_set_ink(s.bar, s.ink = INK_PAGE, s.ink_right = INK_PAGE); /* the new icons are made in it */
	s.art = s.heart = s.heart_icon = s.more = s.play = s.shuffle = NULL;
	s.lay = lay;
	place_t p = place_of(lay, "");
	bool today = lay == ALBUM_COMPACT;
	if (p.art) {
		s.art = rows_art_create_capped(h, today ? PAGEHDR_ART_THUMB : BIG_THUMB, p.art); /* scaled once from the thumbnail */
		rows_art_set_shown(s.art, p.art);
		lv_obj_set_pos(s.art, p.art_x, p.art_y);
	}
	if (today) {
		s.title = mosaic_page_label(h, type_title, ROLE_TEXT, MOSAIC_TOP, TITLE_LINES);
		s.artist = mosaic_page_label(h, type_label, ROLE_HEADER, MOSAIC_TOP, 1);
		s.meta = mosaic_page_label(h, type_caption, ROLE_TEXT_DIM, MOSAIC_TOP, 1);
	} else {
		s.title = kit_label(h, title_font(lay), ROLE_TEXT, TEXT_W);
		s.artist = kit_label(h, type_label, ROLE_HEADER, TEXT_W);
		s.meta = kit_label(h, lay == ALBUM_POSTER ? type_label : type_caption, ROLE_TEXT_DIM, TEXT_W);
		if (lay == ALBUM_CENTRED) lv_obj_set_style_text_align(s.title, LV_TEXT_ALIGN_CENTER, 0);
	}
	lv_obj_set_ext_click_area(s.artist, ARTIST_REACH);
	lv_obj_set_style_opa(s.artist, LV_OPA_50, LV_STATE_PRESSED);
	lv_obj_add_event_cb(s.artist, on_artist, LV_EVENT_SHORT_CLICKED, NULL);
	lv_obj_add_event_cb(s.artist, on_artist_press, LV_EVENT_PRESSED, NULL);
	/* The format, in a filled pill under the details: one caption line tall (no vertical padding), its fill the text's
	 * colour faint, so it reads over a cover backdrop too. */
	s.tag = lv_label_create(h);
	style_text(s.tag, type_caption, ROLE_TEXT);
	lv_label_set_long_mode(s.tag, LV_LABEL_LONG_MODE_CLIP);
	lv_obj_set_width(s.tag, LV_SIZE_CONTENT);
	lv_obj_set_height(s.tag, lv_font_get_line_height(type_caption));
	lv_obj_set_style_max_width(s.tag, PAGEHDR_TEXT_W + TAG_PAD, 0);
	style_apply(s.tag, PROP_BG, ROLE_TEXT, 0);
	lv_obj_set_style_bg_opa(s.tag, LV_OPA_20, 0);
	lv_obj_set_style_radius(s.tag, 8, 0);
	lv_obj_set_style_pad_hor(s.tag, TAG_PAD, 0);
	/* Its text, not its fill, on the column's left edge: the fill reaches TAG_PAD into the gap beside the cover. */
	lv_obj_set_x(s.tag, PAGEHDR_TEXT_X - TAG_PAD);
	lv_obj_add_flag(s.tag, LV_OBJ_FLAG_HIDDEN);

	if (today) {
		s.play = kit_button(h, KIT_BUTTON_PRIMARY, ICON_PLAY, tr("Play"), KIT_MARGIN, p.buttons_y, MOSAIC_BUTTON_W, on_play, NULL);
		s.shuffle = kit_button(h, KIT_BUTTON_SECONDARY, ICON_SHUFFLE, tr("Shuffle"), MOSAIC_BUTTON2_X, p.buttons_y, MOSAIC_BUTTON_W, on_shuffle, NULL);
		s.heart = bar_icon(ICON_HEART, 480 - 2 * KIT_BAR_PAIR, on_heart);
		s.more = bar_icon(ICON_DOTS_THREE, 480 - KIT_BAR_PAIR, on_more);
	} else if (lay == ALBUM_SIDE) {
		const int step = SIDE_BTN + SIDE_GAP;
		s.play = circle(h, ICON_PLAY, SIDE_X, MOSAIC_TOP, SIDE_BTN, on_play);
		style_pressable(s.play, ROLE_CTL_FILL, ROLE_CTL_PRESSED);
		lv_obj_t *icon = lv_obj_get_child(s.play, 0);
		style_text(icon, &icons_f36, ROLE_ON_CTL);
		lv_obj_center(icon);
		s.shuffle = circle(h, ICON_SHUFFLE, SIDE_X, MOSAIC_TOP + step, SIDE_BTN, on_shuffle);
		s.heart = circle(h, ICON_HEART, SIDE_X, MOSAIC_TOP + 2 * step, SIDE_BTN, on_heart);
		s.more = circle(h, ICON_DOTS_THREE, SIDE_X, MOSAIC_TOP + 3 * step, SIDE_BTN, on_more);
	} else {
		bool mid = lay == ALBUM_CENTRED;
		s.play = kit_button(h, KIT_BUTTON_PRIMARY, ICON_PLAY, tr("Play"), mid ? KIT_MARGIN + KIT_BUTTON_H + ROW_GAP : KIT_MARGIN, p.buttons_y,
			PLAY_W, on_play, NULL);
		lv_obj_set_style_radius(s.play, KIT_BUTTON_H / 2, 0);
		s.shuffle = circle(h, ICON_SHUFFLE, mid ? KIT_MARGIN : SHUFFLE_X, p.buttons_y, KIT_BUTTON_H, on_shuffle);
		s.heart = circle(h, ICON_HEART, HEART_X, p.buttons_y, KIT_BUTTON_H, on_heart);
		s.more = bar_icon(ICON_DOTS_THREE, 480 - KIT_BAR_PAIR, on_more);
	}
	s.heart_icon = lv_obj_get_child(s.heart, 0);
	nav_header_set_right(s.bar, today ? 2 * KIT_BAR_PAIR : lay == ALBUM_SIDE ? 0 : KIT_BAR_PAIR);
	s.line = kit_hairline(h, KIT_MARGIN, p.line_y, TEXT_W, ROLE_SEP);
}

void album_create(void) {
	lv_obj_t *root = nav_make_root();
	s.scr = (nav_screen_t){.root = root, .show = show, .scroll_y = scroll_y, .library_changed = library_changed,
		.now_playing_changed = now_playing_changed, .art_ready = art_ready, .hide = hide, .available = available,
		.swipe_cancelled = swipe_cancelled, .backdrop = true, .hero_begin = hero_begin, .hero_end = hero_end};
	s.q = (lib_track_query_t){.scope = LIB_TRACKS_ALBUM};
	lv_obj_t *bar = s.bar = nav_header(root, "", true);
	nav_header_set_large_title(bar, true);
	s.cache = rowcache_create(sizeof(lib_track_t), 32, 4, fetch, NULL);
	s.list = vlist_create(rows_body(root), KIT_ROW_H, PAGEHDR_H, make_row, bind_row, NULL);
	nav_header_track(bar, vlist_scroller(s.list)); /* no fast-scroll bar on an album (the user's choice) */
	lv_obj_add_event_cb(vlist_scroller(s.list), on_scroll, LV_EVENT_SCROLL, NULL);
	pagebg_view_create(&s.bg, root); /* behind the bar and the list */
	s.heart = s.more = NULL;
	build_header(album_page_layout());
	s.at = place_of(s.lay, "");
	paint_heart();
	style_listen(appearance_changed);
	nav_register(SCR_ALBUM, &s.scr);
}

void album_page_bg_changed(void) {
	if (s.scr.root && shown()) refresh_bg();
}
