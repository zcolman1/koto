#include "src/ui/scr_recap.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "src/core/lang.h"
#include "src/core/prefs.h"
#include "src/library/library.h"
#include "src/library/userdata.h"
#include "src/ui/backdrop.h"
#include "src/ui/fmt.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/kit.h"
#include "src/ui/nav.h"
#include "src/ui/nighttint.h"
#include "src/ui/recaplogic.h"
#include "src/ui/recapview.h"
#include "src/ui/recapwall.h"
#include "src/ui/rows.h"
#include "src/ui/style.h"
#include "src/ui/theme.h"
#include "src/ui/thumbs.h"
#include "src/ui/ui.h"

#define MAX_PERIODS 96 /* the newest 96 periods are kept (~7 years of months and their years) */
#define MAX_MONTHS 128
#define HERO_X 16
#define HERO_W 448
#define HERO_H 268
#define HERO_R 22
#define NOTE_Y KIT_LARGE_TITLE_H /* when the next recap is ready, under the title */
#define NOTE_H 28
#define HERO_Y (NOTE_Y + NOTE_H + 12)
#define ROW_H 80
#define CAPTION_H 30
#define BLUR_PX 160 /* the thumbnail the blur is made from: it is blurred past recognition, 400 px would only cost */
#define BLUR_W 480  /* the hero's backdrop: wider than the card, centred on it (its sides cut by the card's clip) */
#define WALL_N 12   /* a year hero's cover wall: its top 12 albums, 4 x 3 tiles (the last row cut) */
#define WALL_TILE 112
#define WALL_COLS 4
#define LOADING_OPA 60 /* a card opening its stories, in percent */

typedef struct {
	char cover[17];
	uint32_t color;
} cover_t;

typedef struct {
	recap_period_t p;
	char title[96];  /* "October 2026", "2026" */
	char name[64];   /* a row's title: "September", "2025" */
	char line[200];  /* a row's second line */
	char plays_line[200]; /* the hero's */
	char amount[24]; /* "28" */
	char unit[64];   /* "h" or "m", as the language has it */
	cover_t albums[4];
	int nalbums;
} entry_t;

/* A cover on show, bound again when thumbnails come in. */
typedef struct {
	lv_obj_t *art;
	cover_t c;
} art_slot_t;

static struct {
	nav_screen_t scr;
	lv_obj_t *col, *box;
	lv_timer_t *snap_wait; /* a hero picture due once the page stops sliding (hero_snap_soon) */
	entry_t entries[MAX_PERIODS];
	int n;
	art_slot_t arts[MAX_PERIODS * 4 + 4];
	int narts;
	uint16_t *blur; /* the hero's backdrop, 480 x HERO_H, owned by the page while it is shown */
	lv_image_dsc_t blur_dsc;
	lv_obj_t *blur_img, *hero, *hero_new; /* hero_new: its "New", NULL when none */
	cover_t hero_cover;
	uint32_t hero_color; /* the hero's tint (its top album's colour), 0 for the card role */
	bool blur_ok;     /* the backdrop is complete (a year's wall: every tile had its thumbnail) */
	bool hero_year;   /* the hero is a year's: a cover wall for its backdrop, no tilted covers */
	char wall_keys[WALL_N][17]; /* the wall's albums' covers, rank order ("" an album without one) */
	size_t nwall;
	recapwall_t wall; /* the wall in s.blur while wall_drawn: which tiles still wait for a cover */
	bool wall_drawn;
	int blur_warmth; /* the night tint the blur was baked under (nighttint_warmth) */
	int nhero_arts;  /* s.arts[0 .. nhero_arts - 1]: the hero's covers */
	/* The hero as one picture (hero_snap): its RGB565 pixels, then their A8 alpha (its round corners), HERO_W x HERO_H,
	 * owned by the page while it is shown; pic_img shows it in the card's place while the card is hidden. */
	uint8_t *pic;
	lv_image_dsc_t pic_dsc;
	lv_obj_t *pic_img;
	lv_obj_t *hero_plays;            /* the hero's "N plays · artist" */
	lv_obj_t *rows[MAX_PERIODS];     /* entry i's row (NULL for the hero's, 0) */
	lv_obj_t *row_lines[MAX_PERIODS]; /* its second line */
	int loading;                     /* the entry whose stories are opening (its card says "Loading…"), -1 none */
} s = {.loading = -1};

static void free_blur(void) {
	if (s.blur_img) lv_image_cache_drop(&s.blur_dsc);
	free(s.blur);
	s.blur = NULL;
	s.blur_img = NULL;
	s.blur_ok = false;
	s.wall_drawn = false;
}

static void free_pic(void) {
	if (s.pic_img) lv_image_cache_drop(&s.pic_dsc);
	free(s.pic);
	s.pic = NULL;
	s.pic_img = NULL;
}

static void clear_page(void) {
	if (s.snap_wait) lv_timer_delete(s.snap_wait);
	s.snap_wait = NULL;
	free_blur();
	free_pic();
	if (s.box) lv_obj_clean(s.box);
	s.narts = 0;
	s.nhero_arts = 0;
	s.hero = NULL;
	s.hero_new = NULL;
	s.hero_plays = NULL;
	memset(s.rows, 0, sizeof s.rows);
	memset(s.row_lines, 0, sizeof s.row_lines);
	s.loading = -1;
	s.hero_year = false;
	s.nwall = 0;
}

static void hide(void) {
	clear_page();
}

/* ---- data ------------------------------------------------------------------ */

static void fill_entry(entry_t *e, recap_period_t p) {
	memset(e, 0, sizeof *e);
	e->p = p;
	char title[sizeof e->title], name[sizeof e->name], amount[sizeof e->amount]; /* locals: the fields are one object */
	recap_title(p, title, sizeof title);
	const char *sp = p.month ? strchr(title, ' ') : NULL; /* a month's row is named without its year */
	snprintf(name, sizeof name, "%.*s", sp ? (int)(sp - title) : (int)strlen(title), title);
	snprintf(e->title, sizeof e->title, "%s", title);
	snprintf(e->name, sizeof e->name, "%s", name);
	userdata_t *ud = ui_userdata();
	library_t *lib = ui_library();
	char from[11], to[11];
	recap_range(p, from, to);
	ud_recap_summary_t t;
	memset(&t, 0, sizeof t);
	if (ud) userdata_recap_summary(ud, from, to, &t);
	const char *unit; /* not shown: the hero's own short unit follows */
	recap_amount(t.music_ms, amount, sizeof amount, &unit);
	snprintf(e->amount, sizeof e->amount, "%s", amount);
	/* TR: the small unit beside the big number of hours on the Recap page's top card: one letter. */
	const char *letter = t.music_ms >= 3600000u ? trc("recap unit", "h")
		/* TR: the small unit beside the big number of minutes on the Recap page's top card: one letter. */
		: trc("recap unit", "m");
	snprintf(e->unit, sizeof e->unit, "%s", letter);

	char shown[160], plays[64];
	const char *artist = fmt_shown_name(t.artist, shown, sizeof shown);
	if (p.month) snprintf(e->line, sizeof e->line, "%s %s%s%s", amount, letter, artist[0] ? " \xC2\xB7 " : "", artist);
	/* TR: %1$s is the number of hours or minutes, %2$s its unit letter: "The whole year · 120 h". */
	else snprintf(e->line, sizeof e->line, tr("The whole year \xC2\xB7 %1$s %2$s"), amount, letter);
	snprintf(plays, sizeof plays, trn("%u play", "%u plays", (long)t.plays), t.plays);
	snprintf(e->plays_line, sizeof e->plays_line, "%s%s%s", plays, artist[0] ? " \xC2\xB7 " : "", artist);

	for (size_t i = 0; i < t.nalbums; i++) {
		lib_album_t a;
		cover_t *c = &e->albums[e->nalbums++];
		memset(c, 0, sizeof *c);
		if (lib && library_album_by_identity(lib, t.albums[i], &a)) {
			snprintf(c->cover, sizeof c->cover, "%s", a.cover);
			c->color = a.color;
		}
	}
}

static size_t finished_periods(recap_period_t *ps, size_t cap) {
	userdata_t *ud = ui_userdata();
	if (!ud) return 0;
	time_t now = time(NULL);
	struct tm tm;
	localtime_r(&now, &tm);
	static char months[MAX_MONTHS][8];
	/* More normally needs just the current month and the previous one with plays. If the clock
	 * moved backwards, fall back to the full list so the row still agrees with the hero. */
	size_t limit = cap == 1 ? 2 : MAX_MONTHS;
	size_t nm = userdata_recap_months(ud, months, limit);
	size_t np = recap_periods((const char (*)[8])months, nm, tm.tm_year + 1900, tm.tm_mon + 1, ps, cap);
	if (!np && nm == limit && limit < MAX_MONTHS) {
		nm = userdata_recap_months(ud, months, MAX_MONTHS);
		np = recap_periods((const char (*)[8])months, nm, tm.tm_year + 1900, tm.tm_mon + 1, ps, cap);
	}
	return np;
}

bool recap_has_new(void) {
	recap_period_t latest;
	return finished_periods(&latest, 1) && recap_is_new(latest, prefs_get("recap.seen", ""));
}

static void load(void) {
	s.n = 0;
	recap_period_t ps[MAX_PERIODS];
	size_t np = finished_periods(ps, MAX_PERIODS);
	for (size_t i = 0; i < np; i++) fill_entry(&s.entries[s.n++], ps[i]);
}

/* ---- drawing --------------------------------------------------------------- */

/* True when what the cover shows changed. */
static bool bind_slot(art_slot_t *a) {
	lib_album_t al;
	memset(&al, 0, sizeof al);
	snprintf(al.cover, sizeof al.cover, "%s", a->c.cover);
	al.color = a->c.color;
	return rows_art_bind(a->art, a->c.cover[0] ? &al : NULL);
}

static lv_obj_t *add_art(lv_obj_t *parent, int size, int shown, role_t bg, const cover_t *c) {
	lv_obj_t *art = rows_art_create(parent, size);
	rows_art_set_bg(art, bg);
	rows_art_set_shown(art, shown);
	if (s.narts < (int)(sizeof s.arts / sizeof *s.arts)) {
		s.arts[s.narts].art = art;
		s.arts[s.narts].c = *c;
		s.narts++;
		bind_slot(&s.arts[s.narts - 1]);
	}
	return art;
}

static void hero_live(void) {
	if (s.pic_img) {
		lv_obj_add_flag(s.pic_img, LV_OBJ_FLAG_HIDDEN);
		lv_image_set_src(s.pic_img, NULL);
		lv_image_cache_drop(&s.pic_dsc);
	}
	free(s.pic); /* the picture's 360 KB is not kept while memory is short */
	s.pic = NULL;
	if (s.hero) lv_obj_remove_flag(s.hero, LV_OBJ_FLAG_HIDDEN);
}

/* The hero card shown as one picture of it, taken again each time its look changes (the blur, a cover, the tint,
 * its "New"): the card's tilted covers are each a layer turned in software and the card's round corners another, and
 * redrawn every frame of a slide or a scroll they missed the R1's refreshes. The snapshot is rendered in ARGB8888 (the
 * software renderer draws into no 3-byte format) and kept as RGB565 + A8, so the corners stay transparent over the
 * page. lv_obj_redraw draws the card though it is hidden. Without the memory, or if the snapshot fails, the live card
 * shows. */
static void hero_snap(void) {
	if (!s.hero || !s.pic_img) return;
	const size_t n = (size_t)HERO_W * HERO_H;
	if (!s.pic) s.pic = malloc(n * 3);
	uint8_t *argb = s.pic ? malloc(n * 4) : NULL; /* for the moment of the snapshot */
	if (!argb) {
		hero_live();
		return;
	}
	lv_draw_buf_t buf;
	lv_draw_buf_init(&buf, HERO_W, HERO_H, LV_COLOR_FORMAT_ARGB8888, HERO_W * 4, argb, (uint32_t)n * 4);
	if (lv_snapshot_take_to_draw_buf(s.hero, LV_COLOR_FORMAT_ARGB8888, &buf) != LV_RESULT_OK || buf.header.w != HERO_W ||
		buf.header.h != HERO_H) {
		free(argb);
		hero_live();
		return;
	}
	lv_image_cache_drop(&s.pic_dsc); /* before its pixels change */
	uint16_t *rgb = (uint16_t *)s.pic;
	uint8_t *alpha = s.pic + n * 2;
	for (int y = 0; y < HERO_H; y++) {
		const uint8_t *p = argb + (size_t)y * buf.header.stride; /* B, G, R, A */
		for (int x = 0; x < HERO_W; x++, p += 4, rgb++, alpha++) {
			*rgb = (uint16_t)((p[2] & 0xF8) << 8 | (p[1] & 0xFC) << 3 | p[0] >> 3);
			*alpha = p[3];
		}
	}
	free(argb);
	s.pic_dsc = (lv_image_dsc_t){
		.header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565A8, .w = HERO_W, .h = HERO_H, .stride = HERO_W * 2},
		.data_size = (uint32_t)n * 3,
		.data = s.pic,
	};
	lv_image_set_src(s.pic_img, &s.pic_dsc);
	lv_obj_invalidate(s.pic_img);
	lv_obj_remove_flag(s.pic_img, LV_OBJ_FLAG_HIDDEN);
	lv_obj_add_flag(s.hero, LV_OBJ_FLAG_HIDDEN);
}

/* Entry i's card while its stories open (on) or as it was (off): dimmed, its second line "Loading…" (U+2026). The
 * hero's picture is taken again with the line changed. */
static void set_loading(int i, bool on) {
	lv_opa_t opa = on ? (lv_opa_t)(255 * LOADING_OPA / 100) : LV_OPA_COVER;
	const char *loading = tr("Loading\xE2\x80\xA6");
	if (i == 0) {
		if (!s.hero || !s.hero_plays) return;
		lv_label_set_text(s.hero_plays, on ? loading : s.entries[0].plays_line);
		lv_obj_set_style_opa(s.hero, LV_OPA_COVER, 0); /* the picture is taken undimmed */
		if (s.pic) hero_snap(); /* the card is hidden under its picture: the picture shows the line */
		bool pic = s.pic_img && !lv_obj_has_flag(s.pic_img, LV_OBJ_FLAG_HIDDEN);
		if (s.pic_img) lv_obj_set_style_opa(s.pic_img, pic ? opa : LV_OPA_COVER, 0);
		if (!pic) lv_obj_set_style_opa(s.hero, opa, 0); /* the live card (no memory for the picture) */
	} else if (s.rows[i] && s.row_lines[i]) {
		lv_label_set_text(s.row_lines[i], on ? loading : s.entries[i].line);
		lv_obj_set_style_opa(s.rows[i], opa, 0);
	}
}

/* A year's stories take seconds to gather (~4.4 s on the R1): the tapped card says so first, drawn to the panel now
 * (lv_refr_now, as cpanel's "Ejecting…"), then the stories are opened and the card is itself again under them. A tap
 * while one opens does nothing. */
static void on_period(lv_event_t *e) {
	int i = (int)(intptr_t)lv_event_get_user_data(e);
	if (i < 0 || i >= s.n || s.loading >= 0 || recapview_is_open()) return;
	s.loading = i;
	set_loading(i, true);
	lv_refr_now(NULL);
	recapview_open(s.entries[i].p);
	if (s.loading == i) set_loading(i, false); /* not when the page was built again meanwhile */
	s.loading = -1;
}

void recap_page_seen(recap_period_t p) {
	if (!s.hero_new || s.n == 0) return;
	char key[8];
	recap_key(p, key);
	if (recap_is_new(s.entries[0].p, key)) return;
	lv_obj_delete(s.hero_new);
	s.hero_new = NULL;
	hero_snap();
}

/* The backdrop just drawn into s.blur (night tinted) shown under the hero's texts. */
static void blur_show(void) {
	s.blur_warmth = nighttint_warmth();
	s.blur_dsc = (lv_image_dsc_t){
		.header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565, .w = BLUR_W, .h = HERO_H, .stride = BLUR_W * 2},
		.data_size = (uint32_t)BLUR_W * HERO_H * 2,
		.data = (const uint8_t *)s.blur,
	};
	if (!s.blur_img) {
		s.blur_img = lv_image_create(s.hero);
		lv_obj_move_to_index(s.blur_img, 0); /* under the texts */
		lv_obj_set_pos(s.blur_img, (HERO_W - BLUR_W) / 2, 0);
	}
	lv_image_cache_drop(&s.blur_dsc);
	lv_image_set_src(s.blur_img, &s.blur_dsc);
	lv_obj_invalidate(s.blur_img);
}

static uint16_t rgb565(uint32_t rgb) {
	return (uint16_t)((rgb >> 8 & 0xF800) | (rgb >> 5 & 0x07E0) | (rgb >> 3 & 0x001F));
}

/* A year hero's cover wall: its albums with a cover, rank order, repeated to fill the WALL_N tiles, lined up with the
 * card (the buffer's sides, past the card, are cut by its clip); a tile whose thumbnail is not cached yet is the hero's
 * tint until it is (blur_ok stays false until no tile waits). Once drawn, only the tiles whose covers came in since are
 * pasted. True when the picture changed: drawn, or a tile pasted (an arrival that brings none of its covers changes
 * nothing, so no new snapshot). False too when no album has a cover (the tint shows, as a month's without its blur)
 * or no memory. */
static bool try_wall(void) {
	if (s.wall_drawn) {
		recapwall_rect_t r;
		bool changed = recapwall_update(&s.wall, s.blur, &r) > 0;
		s.blur_ok = recapwall_complete(&s.wall);
		if (changed) {
			lv_image_cache_drop(&s.blur_dsc);
			lv_obj_invalidate(s.blur_img); /* the card is hidden under its picture: hero_snap redraws it whole */
		}
		return changed;
	}
	bool has[WALL_N];
	int order[WALL_N];
	for (size_t i = 0; i < s.nwall; i++) has[i] = s.wall_keys[i][0] != 0;
	if (!recap_wall_order(has, s.nwall, order, WALL_N)) return false;
	if (!s.blur) s.blur = malloc((size_t)BLUR_W * HERO_H * sizeof *s.blur);
	if (!s.blur) return false;
	uint32_t fill = s.hero_color ? s.hero_color : style_rgb(ROLE_CARD); /* hero_bg's, before the night tint */
	s.wall = (recapwall_t){.w = BLUR_W, .h = HERO_H, .tile = WALL_TILE, .cols = WALL_COLS, .x0 = (BLUR_W - HERO_W) / 2,
		.y0 = 0, .ntiles = WALL_N, .fill = rgb565(fill), .shade = RECAPWALL_HERO, .tint = nighttint_buf};
	for (int i = 0; i < WALL_N; i++) memcpy(s.wall.keys[i], s.wall_keys[order[i]], sizeof s.wall.keys[i]);
	s.blur_ok = recapwall_draw(&s.wall, s.blur);
	s.wall_drawn = true;
	blur_show();
	return true;
}

/* The hero's backdrop: a year's cover wall (try_wall), else its cover's blur once that thumbnail is cached. True when
 * it was drawn. */
static bool try_blur(void) {
	if (s.blur_ok || !s.hero) return false;
	if (s.hero_year) return try_wall();
	if (!s.hero_cover.cover[0]) return false;
	static uint16_t src[BLUR_PX * BLUR_PX];
	if (!thumbs_copy(s.hero_cover.cover, BLUR_PX, src)) return false;
	if (!s.blur) s.blur = malloc((size_t)BLUR_W * HERO_H * sizeof *s.blur);
	if (!s.blur) return false;
	backdrop_page(src, BLUR_PX, s.blur, HERO_H, 100, 0, 0, 0.15);
	nighttint_buf(s.blur, BLUR_W, BLUR_W, HERO_H);
	blur_show();
	s.blur_ok = true;
	return true;
}

/* A year hero's wall: the year's top albums (recap_covers), their covers looked up as fill_entry does. hero_cover is
 * the first of them with a cover ("" none), so art_ready waits on the wall as it does on a month's blur. */
static void wall_load(const entry_t *e) {
	static char ids[WALL_N][512];
	userdata_t *ud = ui_userdata();
	library_t *lib = ui_library();
	char from[11], to[11];
	recap_range(e->p, from, to);
	s.nwall = ud ? userdata_recap_covers(ud, from, to, ids, WALL_N) : 0;
	s.hero_cover = (cover_t){0};
	for (size_t i = 0; i < s.nwall; i++) {
		lib_album_t a;
		s.wall_keys[i][0] = 0;
		if (lib && library_album_by_identity(lib, ids[i], &a)) snprintf(s.wall_keys[i], sizeof s.wall_keys[i], "%s", a.cover);
		if (!s.hero_cover.cover[0] && s.wall_keys[i][0]) snprintf(s.hero_cover.cover, sizeof s.hero_cover.cover, "%s", s.wall_keys[i]);
	}
}

static void hero_bg(void) {
	if (!s.hero) return;
	if (s.hero_color) lv_obj_set_style_bg_color(s.hero, nighttint_color(s.hero_color), 0);
	else style_bg(s.hero, ROLE_CARD);
}

static lv_obj_t *white_label(lv_obj_t *parent, const lv_font_t *font, int32_t x, int32_t y, int32_t w, const char *text, int opa) {
	lv_obj_t *l = kit_label(parent, font, ROLE_WHITE, w);
	lv_obj_set_pos(l, x, y);
	lv_obj_set_style_text_opa(l, (lv_opa_t)(255 * opa / 100), 0);
	lv_label_set_text(l, text);
	return l;
}

static void build_hero(lv_obj_t *box, const entry_t *e) {
	s.pic_img = lv_image_create(box); /* the card's picture, in its place (hero_snap) */
	lv_obj_set_pos(s.pic_img, HERO_X, HERO_Y);
	lv_obj_add_flag(s.pic_img, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);
	lv_obj_add_event_cb(s.pic_img, on_period, LV_EVENT_CLICKED, (void *)(intptr_t)0);
	lv_obj_t *card = lv_obj_create(box);
	lv_obj_remove_style_all(card);
	lv_obj_set_pos(card, HERO_X, HERO_Y);
	lv_obj_set_size(card, HERO_W, HERO_H);
	lv_obj_set_style_radius(card, HERO_R, 0);
	lv_obj_set_style_clip_corner(card, true, 0);
	lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
	lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(card, on_period, LV_EVENT_CLICKED, (void *)(intptr_t)0);
	s.hero = card;
	s.hero_cover = e->nalbums ? e->albums[0] : (cover_t){0};
	s.hero_color = e->nalbums ? e->albums[0].color : 0;
	s.hero_year = e->p.month == 0;
	if (s.hero_year) wall_load(e);
	hero_bg();
	try_blur();

	/* a month's top three covers, tilted (a year's wall has them) */
	static const struct { int x, y, size, tenths; } pos[3] = {{240, 24, 96, 60}, {330, 52, 88, -50}, {286, 118, 84, 30}};
	for (int i = 0; !s.hero_year && i < e->nalbums && i < 3; i++) {
		/* The cover sits in a rounded, clipping box that is tilted: its corners are transparent over the blur. */
		lv_obj_t *box = lv_obj_create(card);
		lv_obj_remove_style_all(box);
		lv_obj_set_pos(box, pos[i].x, pos[i].y);
		lv_obj_set_size(box, pos[i].size, pos[i].size);
		lv_obj_set_style_radius(box, KIT_R_COVER_M, 0); /* a little over the baked corner (8), so none of its black shows */
		lv_obj_set_style_clip_corner(box, true, 0);
		lv_obj_remove_flag(box, LV_OBJ_FLAG_SCROLLABLE);
		lv_obj_remove_flag(box, LV_OBJ_FLAG_CLICKABLE);
		lv_obj_set_style_transform_pivot_x(box, pos[i].size / 2, 0);
		lv_obj_set_style_transform_pivot_y(box, pos[i].size / 2, 0);
		lv_obj_set_style_transform_rotation(box, pos[i].tenths, 0);
		lv_obj_t *art = add_art(box, 160, pos[i].size, ROLE_BLACK, &e->albums[i]);
		lv_obj_set_pos(art, 0, 0);
	}
	s.nhero_arts = s.narts;

	const char *seen = prefs_get("recap.seen", "");
	if (recap_is_new(e->p, seen)) {
		lv_obj_t *n = kit_section_label(card, tr("New"), 24, 28);
		style_text(n, NULL, ROLE_WHITE);
		lv_obj_set_style_text_opa(n, 200, 0);
		s.hero_new = n;
	}
	lv_obj_t *t = white_label(card, type_title, 24, 56, 200, e->title, 100);
	if (e->p.month) { /* "October 2026" on two lines, as the board has it */
		lv_label_set_long_mode(t, LV_LABEL_LONG_WRAP);
		lv_obj_set_height(t, LV_SIZE_CONTENT);
	}
	lv_obj_t *num = white_label(card, &inter_bold_40, 24, 160, 140, e->amount, 100);
	lv_label_set_long_mode(num, LV_LABEL_LONG_CLIP);
	lv_obj_set_width(num, LV_SIZE_CONTENT);
	lv_obj_update_layout(num);
	white_label(card, &inter_semibold_26, 24 + lv_obj_get_width(num) + 6, 170, 60, e->unit, 100);
	s.hero_plays = white_label(card, type_secondary, 24, 220, HERO_W - 48, e->plays_line, 80);
	hero_snap();
}

static void build_row(lv_obj_t *box, int idx, int32_t y) {
	const entry_t *e = &s.entries[idx];
	lv_obj_t *row = lv_obj_create(box);
	lv_obj_remove_style_all(row);
	lv_obj_set_pos(row, 0, y);
	lv_obj_set_size(row, 480, ROW_H);
	lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
	style_press_only(row, ROLE_SURFACE);
	lv_obj_add_event_cb(row, on_period, LV_EVENT_CLICKED, (void *)(intptr_t)idx);
	if (e->p.month) {
		cover_t none = {0};
		lv_obj_t *art = add_art(row, 64, 64, ROLE_BG, e->nalbums ? &e->albums[0] : &none);
		lv_obj_set_pos(art, KIT_MARGIN, 8);
	} else { /* a year: a 2 x 2 mosaic of its top four */
		lv_obj_t *m = lv_obj_create(row);
		lv_obj_remove_style_all(m);
		lv_obj_set_pos(m, KIT_MARGIN, 8);
		lv_obj_set_size(m, 64, 64);
		lv_obj_set_style_radius(m, KIT_R_COVER_S, 0);
		lv_obj_set_style_bg_opa(m, LV_OPA_COVER, 0);
		style_bg(m, ROLE_PRESSED);
		lv_obj_remove_flag(m, LV_OBJ_FLAG_SCROLLABLE);
		lv_obj_remove_flag(m, LV_OBJ_FLAG_CLICKABLE);
		for (int i = 0; i < 4 && i < e->nalbums; i++) {
			lv_obj_t *art = add_art(m, 64, 27, ROLE_PRESSED, &e->albums[i]);
			lv_obj_set_pos(art, 4 + (i % 2) * 29, 4 + (i / 2) * 29);
		}
	}
	lv_obj_t *t = kit_label(row, type_body, ROLE_TEXT, 320);
	lv_obj_set_pos(t, 108, 8);
	lv_label_set_text(t, e->name);
	lv_obj_t *l = kit_label(row, type_secondary, ROLE_TEXT_DIM, 320);
	lv_obj_set_pos(l, 108, 44);
	lv_label_set_text(l, e->line);
	s.rows[idx] = row;
	s.row_lines[idx] = l;
	lv_obj_t *c = kit_icon(row, &icons_r24, ICON_CARET_RIGHT, ROLE_TEXT_FAINT);
	lv_obj_set_pos(c, 480 - KIT_MARGIN - 24 + 4, 28);
	kit_hairline(row, 108, ROW_H - 1, 480 - 108, ROLE_SEP);
}

static void build(void) {
	clear_page();
	lv_obj_t *box = s.box;
	time_t now = time(NULL);
	struct tm tm;
	localtime_r(&now, &tm);
	char line[192];
	recap_ready_line(tm.tm_year + 1900, tm.tm_mon + 1, line, sizeof line);
	/* Dim, not faint: before the first recap it is the page's only text, and it keeps 4.5:1 or more. */
	lv_obj_t *l = kit_label(box, &inter_regular_20, ROLE_TEXT_DIM, 480 - 2 * KIT_MARGIN);
	lv_obj_set_pos(l, KIT_MARGIN, NOTE_Y);
	lv_label_set_text(l, line);
	int32_t y = NOTE_Y + NOTE_H;
	if (s.n > 0) {
		build_hero(box, &s.entries[0]);
		y = HERO_Y + HERO_H + 32;
		int last_year = -1;
		for (int i = 1; i < s.n; i++) {
			if (s.entries[i].p.year != last_year) {
				if (last_year != -1) y += 32; /* as much room above a caption after rows as under the hero */
				last_year = s.entries[i].p.year;
				char yr[8];
				snprintf(yr, sizeof yr, "%d", last_year);
				kit_section_label(box, yr, KIT_MARGIN, y);
				y += CAPTION_H;
			}
			build_row(box, i, y);
			y += ROW_H;
		}
	}
	lv_obj_set_height(box, y + kit_bottom_pad());
}

static void show(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	load();
	build();
	lv_obj_update_layout(s.col);
	lv_obj_scroll_to_y(s.col, scroll_y, LV_ANIM_OFF);
}

static int32_t scroll_y(void) {
	return s.col ? lv_obj_get_scroll_y(s.col) : 0;
}

/* The hero's blur and its picture each take a long frame (~20 ms each on the R1): a cover arriving while the page
 * slides is put in them once the page rests. */
static void hero_update(bool covers_changed) {
	bool blur = try_blur();
	if (blur || covers_changed) hero_snap();
}

static void snap_wait_cb(lv_timer_t *t) {
	(void)t;
	if (nav_is_moving()) return;
	lv_timer_delete(s.snap_wait);
	s.snap_wait = NULL;
	hero_update(!s.hero_year); /* a month's covers may have come in meanwhile; a year's hero has none, its wall says */
}

static void art_ready(void) {
	if (!s.scr.root || lv_obj_has_flag(s.scr.root, LV_OBJ_FLAG_HIDDEN)) return;
	bool hero = false;
	for (int i = 0; i < s.narts; i++)
		if (bind_slot(&s.arts[i]) && i < s.nhero_arts) hero = true; /* only the hero's own covers, not the rows' */
	if (s.snap_wait) return; /* already due when the page rests (the covers bound now are in it then) */
	if (!nav_is_moving()) hero_update(hero);
	else if (hero || (!s.blur_ok && s.hero_cover.cover[0])) s.snap_wait = lv_timer_create(snap_wait_cb, 50, NULL);
}

/* A new night tint (or appearance, accent): the hero's colour and blur are baked again under it, the covers bound
 * again, while the page is shown. */
static void theme_changed(void) {
	if (!s.scr.root || lv_obj_has_flag(s.scr.root, LV_OBJ_FLAG_HIDDEN) || !s.hero) return;
	hero_bg();
	/* Drawn (a year's wall perhaps not complete yet); a wall's fill tiles may be the card's colour, which changed too. */
	if (s.blur && (s.hero_year || s.blur_warmth != nighttint_warmth())) {
		s.blur_ok = false;
		s.wall_drawn = false; /* drawn whole again */
		try_blur();
	}
	for (int i = 0; i < s.narts; i++) bind_slot(&s.arts[i]);
	hero_snap();
}

void recap_page_create(void) {
	lv_obj_t *root = nav_make_root();
	s.scr = (nav_screen_t){.root = root, .show = show, .scroll_y = scroll_y, .hide = hide, .art_ready = art_ready};
	lv_obj_t *header = nav_header(root, tr("Recap"), true);
	s.col = lv_obj_create(root);
	lv_obj_remove_style_all(s.col);
	lv_obj_set_pos(s.col, 0, KIT_TOPBAR_H);
	lv_obj_set_size(s.col, 480, 800 - KIT_STATUS_H - KIT_TOPBAR_H);
	lv_obj_add_flag(s.col, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_scroll_dir(s.col, LV_DIR_VER);
	s.box = lv_obj_create(s.col);
	lv_obj_remove_style_all(s.box);
	lv_obj_set_pos(s.box, 0, 0);
	lv_obj_set_size(s.box, 480, 800);
	lv_obj_remove_flag(s.box, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_remove_flag(s.box, LV_OBJ_FLAG_CLICKABLE);
	nav_header_set_large_title(header, true);
	nav_header_track(header, s.col);
	kit_large_title(s.col, tr("Recap"), 0); /* a child of the column, scrolling with it, under the box */
	lv_obj_move_to_index(lv_obj_get_child(s.col, -1), 0);
	style_listen(theme_changed);
	nav_register(SCR_RECAP, &s.scr);
}
