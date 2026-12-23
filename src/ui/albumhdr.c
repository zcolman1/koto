#include "src/ui/albumhdr.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "src/core/lang.h"
#include "src/core/prefs.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/kit.h"
#include "src/ui/mosaic.h"
#include "src/ui/nav.h"
#include "src/ui/nighttint.h"
#include "src/ui/rows.h"
#include "src/ui/theme.h"
#include "src/ui/thumbs.h"

_Static_assert(PAGEBG_LIST_Y == KIT_STATUS_H + KIT_TOPBAR_H, "the list starts under the status bar and the top bar");

/* How far past the artist line a tap still opens the artist: the line itself is shorter than a touch target. */
#define ARTIST_REACH 16
/* The title wraps to three lines: with the format's line too the column still ends at the cover's foot. */
#define TITLE_LINES 3
#define TAG_PAD 8 /* the format pill's padding either side of its text */
#define PAIR_Y ((KIT_TOPBAR_H - KIT_BAR_PAIR) / 2) /* the bar's own button and more, a pair */

#define BIG_THUMB 400
#define TEXT_W (480 - 2 * KIT_MARGIN)
/* The button row: a wide Play capsule, then Shuffle and the page's own as circles, 16 px apart, margin to margin;
 * centred, Play between the two. */
#define ROW_GAP 16
#define PLAY_W (TEXT_W - 2 * (KIT_BUTTON_H + ROW_GAP))
#define SHUFFLE_X (KIT_MARGIN + PLAY_W + ROW_GAP)
#define OWN_X (SHUFFLE_X + KIT_BUTTON_H + ROW_GAP)
#define CENTRED_ART 304
/* The side buttons: four circles beside the cover, every gap (cover to circles, circle to circle) SIDE_GAP; three stand
 * over the same height. */
#define SIDE_BTN 72
#define SIDE_GAP 18
#define SIDE_ART (4 * SIDE_BTN + 3 * SIDE_GAP)
#define SIDE_X (KIT_MARGIN + SIDE_ART + SIDE_GAP)
/* The poster's title stands on its buttons and grows up into the cover: the list starts at one place on every album. */
#define POSTER_BUTTONS_Y 380
#define POSTER_LINE_Y (POSTER_BUTTONS_Y + KIT_BUTTON_H + 20)

/* ---- the setting ------------------------------------------------------------------------------ */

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
	return ALBUM_POSTER;
}

/* The layout an album gets: one without a cover has no poster. */
static album_layout_t layout_for(const lib_album_t *a) {
	album_layout_t l = album_page_layout();
	return l == ALBUM_POSTER && !a->cover[0] ? ALBUM_CENTRED : l;
}

/* ---- where things are -------------------------------------------------------------------------- */

static const lv_font_t *title_font(album_layout_t lay) {
	return lay == ALBUM_POSTER ? type_display : type_title;
}

static int text_w(const lv_font_t *font, const char *text) {
	lv_point_t sz;
	lv_text_get_size(&sz, text, font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
	return sz.x;
}

static albumhdr_place_t place_of(album_layout_t lay, const char *title) {
	albumhdr_place_t p = {.art_x = KIT_MARGIN, .art_y = MOSAIC_TOP, .art = PAGEHDR_ART, .buttons_y = PAGEHDR_BUTTONS_Y, .line_y = PAGEHDR_LINE_Y};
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

/* The header reach's backdrop fades out at the header's hairline (screen rows). */
static int fade_y(const albumhdr_place_t *p) {
	return PAGEBG_LIST_Y + p->line_y;
}

void album_prepare(const lib_album_t *a) {
	if (!a || !a->cover[0]) return;
	album_layout_t lay = layout_for(a);
	albumhdr_place_t p = place_of(lay, a->title);
	if (lay != ALBUM_COMPACT) thumbs_prefetch(a->cover, BIG_THUMB);
	if (lay == ALBUM_POSTER) pagebg_prepare_poster(a->cover, a->color, fade_y(&p), PAGEBG_LIST_Y + p.title_y);
	else pagebg_prepare(a->cover, a->color, fade_y(&p));
}

int32_t albumhdr_wait_y(const albumhdr_t *h) {
	return h->lay == ALBUM_COMPACT ? PAGEHDR_BUTTONS_Y - PAGEHDR_GAP : h->lay == ALBUM_SIDE ? h->at.artist_y : h->at.buttons_y - 20;
}

/* ---- making it -------------------------------------------------------------------------------- */

/* A filled circle with a glyph of the 32 px icons. */
static lv_obj_t *circle(albumhdr_t *h, const char *glyph, int x, int y, int size, lv_event_cb_t cb) {
	lv_obj_t *b = kit_icon_button_sized(h->box, glyph, x, y, size, cb, h->ud);
	style_pressable(b, ROLE_SURFACE, ROLE_PRESSED);
	style_apply(lv_obj_get_child(b, 0), PROP_TEXT, ROLE_TEXT, 0);
	return b;
}

static lv_obj_t *bar_icon(albumhdr_t *h, const char *glyph, int x, lv_event_cb_t cb) {
	lv_obj_t *b = kit_icon_button_sized(h->bar, glyph, x, PAIR_Y, KIT_BAR_PAIR, cb, h->ud);
	style_apply(lv_obj_get_child(b, 0), PROP_TEXT, nav_header_icon_role(h->bar), 0);
	return b;
}

static void make_texts(albumhdr_t *h) {
	lv_obj_t *box = h->box;
	if (h->lay == ALBUM_COMPACT) {
		h->title = mosaic_page_label(box, type_title, ROLE_TEXT, MOSAIC_TOP, TITLE_LINES);
		h->artist = mosaic_page_label(box, type_label, ROLE_HEADER, MOSAIC_TOP, 1);
		h->meta = mosaic_page_label(box, type_caption, ROLE_TEXT_DIM, MOSAIC_TOP, 1);
	} else {
		h->title = kit_label(box, title_font(h->lay), ROLE_TEXT, TEXT_W);
		h->artist = kit_label(box, type_label, ROLE_HEADER, TEXT_W);
		h->meta = kit_label(box, h->lay == ALBUM_POSTER ? type_label : type_caption, ROLE_TEXT_DIM, TEXT_W);
		if (h->lay == ALBUM_CENTRED) lv_obj_set_style_text_align(h->title, LV_TEXT_ALIGN_CENTER, 0);
	}
	lv_obj_set_ext_click_area(h->artist, ARTIST_REACH);
	lv_obj_set_style_opa(h->artist, LV_OPA_50, LV_STATE_PRESSED);
	lv_obj_add_event_cb(h->artist, h->on_artist, LV_EVENT_SHORT_CLICKED, h->ud);
	if (h->on_artist_press) lv_obj_add_event_cb(h->artist, h->on_artist_press, LV_EVENT_PRESSED, h->ud);
	/* The format, in a filled pill under the details: one caption line tall (no vertical padding), its fill the text's
	 * colour faint, so it reads over a cover backdrop too. */
	h->tag = lv_label_create(box);
	style_text(h->tag, type_caption, ROLE_TEXT);
	lv_label_set_long_mode(h->tag, LV_LABEL_LONG_MODE_CLIP);
	lv_obj_set_width(h->tag, LV_SIZE_CONTENT);
	lv_obj_set_height(h->tag, lv_font_get_line_height(type_caption));
	lv_obj_set_style_max_width(h->tag, PAGEHDR_TEXT_W + TAG_PAD, 0);
	style_apply(h->tag, PROP_BG, ROLE_TEXT, 0);
	lv_obj_set_style_bg_opa(h->tag, LV_OPA_20, 0);
	lv_obj_set_style_radius(h->tag, 8, 0);
	lv_obj_set_style_pad_hor(h->tag, TAG_PAD, 0);
	/* Its text, not its fill, on the column's left edge: the fill reaches TAG_PAD into the gap beside the cover. */
	lv_obj_set_x(h->tag, PAGEHDR_TEXT_X - TAG_PAD);
}

/* The circle's place with nothing filled: a press dims the icon. */
static void make_bare(lv_obj_t *b) {
	style_pressable(b, ROLE_BG, ROLE_BG);
	lv_obj_set_style_bg_opa(b, LV_OPA_TRANSP, 0);
	lv_obj_set_style_bg_opa(b, LV_OPA_TRANSP, LV_STATE_PRESSED);
	lv_obj_set_style_opa(b, LV_OPA_60, LV_STATE_PRESSED);
}

/* Play and Shuffle, then the page's own button and more, or more alone in its place. */
static void make_buttons(albumhdr_t *h, int y) {
	const char *own = h->has_own ? h->own : ICON_DOTS_THREE;
	lv_event_cb_t on_own = h->has_own ? h->on_own : h->on_more;
	lv_obj_t *b, *more = NULL;
	int right = 0;
	if (h->lay == ALBUM_COMPACT) {
		h->play = kit_button(h->box, KIT_BUTTON_PRIMARY, ICON_PLAY, tr("Play"), KIT_MARGIN, y, MOSAIC_BUTTON_W, h->on_play, h->ud);
		h->shuffle = kit_button(h->box, KIT_BUTTON_SECONDARY, ICON_SHUFFLE, tr("Shuffle"), MOSAIC_BUTTON2_X, y, MOSAIC_BUTTON_W, h->on_shuffle, h->ud);
		b = bar_icon(h, own, 480 - (h->has_own ? 2 : 1) * KIT_BAR_PAIR, on_own);
		if (h->has_own) more = bar_icon(h, ICON_DOTS_THREE, 480 - KIT_BAR_PAIR, h->on_more);
		right = (h->has_own ? 2 : 1) * KIT_BAR_PAIR;
	} else if (h->lay == ALBUM_SIDE) {
		const int step = h->has_own ? SIDE_BTN + SIDE_GAP : (SIDE_ART - SIDE_BTN) / 2;
		h->play = circle(h, ICON_PLAY, SIDE_X, MOSAIC_TOP, SIDE_BTN, h->on_play);
		lv_obj_set_style_text_font(lv_obj_get_child(h->play, 0), &icons_f36, 0);
		lv_obj_center(lv_obj_get_child(h->play, 0));
		h->shuffle = circle(h, ICON_SHUFFLE, SIDE_X, MOSAIC_TOP + step, SIDE_BTN, h->on_shuffle);
		b = circle(h, own, SIDE_X, MOSAIC_TOP + 2 * step, SIDE_BTN, on_own);
		if (h->has_own) more = circle(h, ICON_DOTS_THREE, SIDE_X, MOSAIC_TOP + 3 * step, SIDE_BTN, h->on_more);
	} else {
		bool mid = h->lay == ALBUM_CENTRED;
		h->play = kit_button(h->box, KIT_BUTTON_PRIMARY, ICON_PLAY, tr("Play"), mid ? KIT_MARGIN + KIT_BUTTON_H + ROW_GAP : KIT_MARGIN, y,
			PLAY_W, h->on_play, h->ud);
		lv_obj_set_style_radius(h->play, KIT_BUTTON_H / 2, 0);
		h->shuffle = circle(h, ICON_SHUFFLE, mid ? KIT_MARGIN : SHUFFLE_X, y, KIT_BUTTON_H, h->on_shuffle);
		b = circle(h, own, OWN_X, y, KIT_BUTTON_H, on_own);
		if (h->has_own) more = bar_icon(h, ICON_DOTS_THREE, 480 - KIT_BAR_PAIR, h->on_more);
		right = h->has_own ? KIT_BAR_PAIR : 0;
	}
	if (h->has_own && h->own_bare && h->lay != ALBUM_COMPACT) make_bare(b);
	h->own_btn = h->has_own ? b : NULL;
	h->own_icon = h->has_own ? lv_obj_get_child(b, 0) : NULL;
	h->more = more ? more : b;
	nav_header_set_right(h->bar, right);
}

static void drop_from_bar(albumhdr_t *h, lv_obj_t *b) {
	if (b && lv_obj_get_parent(b) == h->bar) lv_obj_delete(b);
}

static void build(albumhdr_t *h, album_layout_t lay, bool own) {
	albumhdr_clear(h);
	h->built = true;
	h->lay = lay;
	h->has_own = own;
	albumhdr_place_t p = h->at = place_of(lay, "");
	if (p.art) {
		h->art = rows_art_create_capped(h->box, lay == ALBUM_COMPACT ? PAGEHDR_ART_THUMB : BIG_THUMB, p.art); /* scaled once from the thumbnail */
		rows_art_set_shown(h->art, p.art);
		lv_obj_set_pos(h->art, p.art_x, p.art_y);
	}
	make_texts(h);
	make_buttons(h, p.buttons_y);
	h->line = kit_hairline(h->box, KIT_MARGIN, p.line_y, TEXT_W, ROLE_SEP);
}

void albumhdr_clear(albumhdr_t *h) {
	drop_from_bar(h, h->own_btn);
	drop_from_bar(h, h->more);
	lv_obj_clean(h->box);
	nav_header_set_ink(h->bar, h->ink = INK_PAGE, h->ink_right = INK_PAGE); /* new icons are made in it */
	nav_header_set_line_at(h->bar, 0);
	h->art = h->own_btn = h->own_icon = h->more = h->play = h->shuffle = NULL;
	h->title = h->artist = h->meta = h->tag = h->line = NULL;
	h->built = false;
	h->behind = 0;
	memset(&h->album, 0, sizeof h->album);
}

void albumhdr_create(albumhdr_t *h, lv_obj_t *bar, vlist_t *list, pagebg_view_t *bg) {
	h->bar = bar;
	h->list = list;
	h->bg = bg;
	h->box = lv_obj_create(vlist_header(list));
	lv_obj_remove_style_all(h->box);
	lv_obj_set_pos(h->box, 0, 0);
	lv_obj_set_width(h->box, 480);
	lv_obj_remove_flag(h->box, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	nav_header_set_large_title(bar, true);
}

/* ---- the album in it --------------------------------------------------------------------------- */

/* The title (up to three lines), and under it the artist, the details and the format at their natural heights. With
 * three title lines the format's line ends level with the cover's foot, clear of the buttons. */
static void place_compact(albumhdr_t *h, const albumhdr_text_t *t, const char *title) {
	kit_label_set(h->artist, t->artist);
	kit_label_set(h->meta, t->meta);
	int32_t artist_y = mosaic_header_name_lines(h->title, h->artist, title, TITLE_LINES);
	/* No artist (a compilation on a service): the details in its place. */
	int32_t meta_y = artist_y + (t->artist[0] ? lv_font_get_line_height(type_label) + 4 : 0);
	lv_obj_set_y(h->meta, meta_y);
	lv_obj_set_y(h->tag, meta_y + lv_font_get_line_height(type_caption) + 2);
}

/* Text sized to its one line, at most max wide, at (x, y). Its width. */
static int put_line(lv_obj_t *l, const char *text, int x, int y, int max) {
	int w = text_w(lv_obj_get_style_text_font(l, 0), text);
	if (w > max) w = max;
	lv_obj_set_width(l, w);
	lv_obj_set_pos(l, x, y);
	kit_label_set(l, text);
	return w;
}

/* The texts of the three other layouts. */
static void place_large(albumhdr_t *h, const albumhdr_text_t *t, const char *title, bool tagged) {
	const albumhdr_place_t *p = &h->at;
	lv_obj_set_pos(h->title, KIT_MARGIN, p->title_y);
	lv_obj_set_size(h->title, TEXT_W, p->title_h);
	kit_label_set(h->title, title);
	if (h->lay == ALBUM_POSTER) { /* "Lorde · 2017" */
		char brief[96] = "";
		if (t->brief[0]) snprintf(brief, sizeof brief, "%s%s", t->artist[0] ? "\xc2\xb7 " : "", t->brief);
		int bw = brief[0] ? text_w(type_label, brief) + 8 : 0;
		int w = put_line(h->artist, t->artist, KIT_MARGIN, p->artist_y, TEXT_W - bw);
		put_line(h->meta, brief, t->artist[0] ? KIT_MARGIN + w + 8 : KIT_MARGIN, p->artist_y, TEXT_W);
		return;
	}
	bool centred = h->lay == ALBUM_CENTRED;
	int aw = text_w(type_label, t->artist);
	if (aw > TEXT_W) aw = TEXT_W;
	put_line(h->artist, t->artist, centred ? (480 - aw) / 2 : KIT_MARGIN, p->artist_y, TEXT_W);
	int mw = text_w(type_caption, t->meta), tw = tagged ? text_w(type_caption, t->album->format) + 2 * TAG_PAD + 12 : 0;
	int x = centred ? (480 - mw - tw) / 2 : KIT_MARGIN;
	put_line(h->meta, t->meta, x, t->artist[0] || !t->meta[0] ? p->meta_y : p->artist_y, TEXT_W);
	lv_obj_set_pos(h->tag, x + mw + 12, p->meta_y);
}

static void paint_play(albumhdr_t *h, bool green) {
	style_pressable(h->play, green ? ROLE_SPOTIFY : ROLE_CTL_FILL, green ? ROLE_SPOTIFY_PRESSED : ROLE_CTL_PRESSED);
	for (uint32_t i = 0; i < lv_obj_get_child_count(h->play); i++)
		style_apply(lv_obj_get_child(h->play, (int32_t)i), PROP_TEXT, green ? ROLE_BLACK : ROLE_ON_CTL, 0);
}

/* The cover is in the page's first frame: one a press has not brought in by now is read here. */
static void load_cover(const albumhdr_t *h) {
	const char *key = h->album.cover;
	if (h->lay == ALBUM_COMPACT || h->lay == ALBUM_POSTER || !key[0] || thumbs_cached(key, BIG_THUMB) || thumbs_failed(key, BIG_THUMB)) return;
	uint16_t *px = malloc((size_t)BIG_THUMB * BIG_THUMB * sizeof *px);
	uint32_t t0 = lv_tick_get();
	if (px && thumbs_load_now(key, BIG_THUMB, px)) printf("album: cover loaded at show in %u ms\n", (unsigned)lv_tick_elaps(t0));
	free(px);
}

void albumhdr_set(albumhdr_t *h, const albumhdr_text_t *t) {
	static const lib_album_t none;
	album_layout_t lay = layout_for(t->album ? t->album : &none);
	if (!h->built || lay != h->lay || t->own != h->has_own) build(h, lay, t->own);
	h->album = t->album ? *t->album : none; /* after the build, which forgets it */
	h->known = t->album != NULL;
	paint_play(h, t->green);
	const char *title = h->album.title;
	h->at = place_of(lay, title);
	const albumhdr_place_t *p = &h->at;
	lv_obj_set_height(h->box, p->line_y + 1);
	lv_obj_set_y(h->line, p->line_y);
	if (lay == ALBUM_CENTRED) {
		lv_obj_set_y(h->play, p->buttons_y);
		lv_obj_set_y(h->shuffle, p->buttons_y);
		lv_obj_set_y(h->has_own ? h->own_btn : h->more, p->buttons_y);
	}
	vlist_set_header_h(h->list, p->line_y + 1);
	int32_t gone = p->title_y + p->title_h; /* the scroll that takes the title under the bar */
	nav_header_set_large_title_at(h->bar, lay == ALBUM_COMPACT ? 0 : gone);
	nav_header_set_line_at(h->bar, lay == ALBUM_POSTER ? gone : 0); /* no line across the cover */
	bool tagged = h->album.format[0] && lay != ALBUM_POSTER;
	kit_label_set(h->tag, h->album.format);
	lv_obj_set_flag(h->tag, LV_OBJ_FLAG_HIDDEN, !tagged);
	if (lay == ALBUM_COMPACT) place_compact(h, t, title);
	else place_large(h, t, title, tagged);
	rows_header_title(h->bar, title);
	load_cover(h);
	if (h->art) rows_art_bind(h->art, h->known ? &h->album : NULL);
}

void albumhdr_set_play(albumhdr_t *h, playbtn_t st) {
	if (h->play) playbtn_set(h->play, st);
}

void albumhdr_show_buttons(albumhdr_t *h, bool on) {
	lv_obj_set_flag(h->play, LV_OBJ_FLAG_HIDDEN, !on);
	lv_obj_set_flag(h->shuffle, LV_OBJ_FLAG_HIDDEN, !on);
	if (h->own_btn) lv_obj_set_flag(h->own_btn, LV_OBJ_FLAG_HIDDEN, !on);
	if (lv_obj_get_parent(h->more) == h->box) lv_obj_set_flag(h->more, LV_OBJ_FLAG_HIDDEN, !on);
}

role_t albumhdr_own_role(const albumhdr_t *h) {
	return h->own_btn && lv_obj_get_parent(h->own_btn) == h->bar ? nav_header_icon_role(h->bar) : ROLE_TEXT;
}

/* ---- over the backdrop ------------------------------------------------------------------------- */

/* The artist line over a backdrop: the cover's tint (readable over the frame's brightest), or ROLE_TEXT while there is
 * no thumbnail; light pages keep their own colours, as does a plain page (the accent). */
static void paint_artist(albumhdr_t *h, bool over) {
	bool dark = over && style_appearance() == APPEARANCE_DARK;
	uint32_t tint = dark ? pagebg_view_tint(h->bg) : 0;
	if (tint) {
		lv_color_t c = nighttint_color(tint & 0xFFFFFF);
		lv_style_value_t cur;
		if (lv_obj_get_local_style_prop(h->artist, LV_STYLE_TEXT_COLOR, &cur, 0) != LV_STYLE_RES_FOUND ||
			!lv_color_eq(cur.color, c))
			lv_obj_set_style_text_color(h->artist, c, 0); /* only a new colour redraws it */
		return;
	}
	lv_obj_remove_local_style_prop(h->artist, LV_STYLE_TEXT_COLOR, 0);
	style_apply(h->artist, PROP_TEXT, dark ? ROLE_TEXT : ROLE_HEADER, 0);
}

/* The bar's text reads over what a poster has behind it as it scrolls. */
static void ink_bar(albumhdr_t *h) {
	/* The rows the text is in, the middle of the bar. */
	int mid = (KIT_STATUS_H + PAGEBG_LIST_Y) / 2;
	h->ink = pagebg_view_ink(h->bg, PAGEBG_INK_LEFT, mid - 16, mid + 16, h->ink);
	h->ink_right = pagebg_view_ink(h->bg, PAGEBG_INK_CORNER, mid - 16, mid + 16, h->ink_right);
	nav_header_set_ink(h->bar, h->ink, h->ink_right);
}

void albumhdr_bind_bg(albumhdr_t *h, const char *key, uint32_t color, bool line) {
	int32_t scroll = vlist_scroll_y(h->list);
	h->album.color = color;
	bool over = h->lay == ALBUM_POSTER
		? pagebg_view_bind_poster(h->bg, key, color, fade_y(&h->at), PAGEBG_LIST_Y + h->at.title_y, scroll)
		: pagebg_view_bind(h->bg, key, color, fade_y(&h->at), scroll);
	ink_bar(h);
	uint32_t behind = pagebg_view_behind(h->bg);
	nav_header_set_clear(h->bar, over);
	paint_artist(h, over);
	if (h->art) {
		rows_art_set_bg_rgb(h->art, h->bg->mean);
		rows_art_bind(h->art, h->known ? &h->album : NULL);
		/* The corners into the backdrop's own pixels behind them, not its average (a gradient or blur varies). */
		rows_art_round_over(h->art, h->bg->px, PAGEBG_W, PAGEBG_H, h->at.art_x, PAGEBG_LIST_Y + h->at.art_y);
	}
	rows_line_over(h->line, behind != 0);
	/* Cover colour on the header ends sharp at the hairline's row: the edge is the header's end, the line left out. */
	lv_obj_set_flag(h->line, LV_OBJ_FLAG_HIDDEN, !line || pagebg_view_edge(h->bg));
	if (behind != h->behind) {
		h->behind = behind;
		vlist_rebind(h->list);
	}
}

void albumhdr_scrolled(albumhdr_t *h) {
	pagebg_view_scroll(h->bg, vlist_scroll_y(h->list));
	ink_bar(h);
}

bool albumhdr_hero_begin(albumhdr_t *h, hero_target_t *out) {
	if (!h->built || !h->art) return false;
	out->scrolled = vlist_scroll_y(h->list) != 0;
	out->dst = (hero_rect_t){h->at.art_x, PAGEBG_LIST_Y + h->at.art_y, h->at.art};
	out->bg_px = h->bg->px;
	out->bg_scroll = h->bg->scroll;
	out->fill_rgb = h->known && h->album.color ? h->album.color : style_rgb(ROLE_PRESSED);
	if (h->known && h->album.cover[0]) {
		/* The 220 px one first when the cover is no larger at either end (not from the Cover Flow's 280): a third of
		 * the pixels to copy, tint and halve before the first frame. */
		static const int large[] = {400, 220, 160, 64}, small[] = {220, 400, 160, 64};
		const int *sizes = out->dst.size <= 220 && out->from_size <= 220 ? small : large;
		for (size_t i = 0; i < sizeof large / sizeof large[0]; i++) {
			const uint16_t *px = thumbs_cached(h->album.cover, sizes[i]);
			if (px) {
				out->src_px = px;
				out->src_size = sizes[i];
				break;
			}
		}
	}
	if (!out->scrolled) lv_obj_add_flag(h->art, LV_OBJ_FLAG_HIDDEN);
	return true;
}

void albumhdr_hero_end(albumhdr_t *h) {
	if (h->art) lv_obj_remove_flag(h->art, LV_OBJ_FLAG_HIDDEN);
}
