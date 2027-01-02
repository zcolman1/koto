#include "src/ui/nowplaying.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "lvgl_private.h" /* lv_cover_check_info_t */
#include "src/core/lang.h"
#include "src/core/prefs.h"
#include "src/decoders/tags.h"
#include "src/ui/backdrop.h"
#include "src/ui/coverslide.h"
#include "src/engine/playqueue.h"
#include "src/ui/cpanel.h"
#include "src/ui/fmt.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/azstrip.h"
#include "src/ui/vlist.h"
#include "src/ui/gesture.h"
#include "src/ui/kit.h"
#include "src/ui/lyricsview.h"
#include "src/ui/nav.h"
#include "src/ui/nighttint.h"
#include "src/ui/nplogic.h"
#include "src/ui/npprof.h"
#include "src/ui/origin.h"
#include "src/ui/npbook.h"
#include "src/ui/playicon.h"
#include "src/ui/podhold.h"
#include "src/ui/scr_pladd.h"
#include "src/ui/scr_sp_lists.h"
#include "src/ui/pxscale.h"
#include "src/ui/scr_chapters.h"
#include "src/ui/scr_lockset.h"
#include "src/ui/scr_npset.h"
#include "src/ui/scr_queue.h"
#include "src/ui/sheet.h"
#include "src/ui/sheetpage.h"
#include "src/ui/style.h"
#include "src/ui/theme.h"
#include "src/ui/touch.h"
#include "src/ui/trackmeta.h"
#include "src/ui/thumbs.h"
#include "src/ui/minibar.h"
#include "src/ui/skipfx.h"
#include "src/ui/swipe.h"
#include "src/ui/uiidle.h"

#define W 480
#define H 800
#define COVER 400
#define COVER_X 40
#define COVER_Y 64
#define GRAD_TOP 25 /* the gradient holds the cover's colour above this row, then fades to bg at the page's foot */
/* The reflection's strip: as wide as the cover and its soft sides, from the gap under the cover. */
#define REFL_X (COVER_X - BACKDROP_REFL_PAD)
#define REFL_Y (COVER_Y + COVER + BACKDROP_REFL_GAP)
#define REFL_W (COVER + 2 * BACKDROP_REFL_PAD)
#define REFL_H (H - REFL_Y) /* to the page's foot: 332 */
/* On the floor (np.refl.floor): the page's width, from the cover's foot. */
#define FLOOR_Y (COVER_Y + COVER)
#define FLOOR_H (H - FLOOR_Y)
#define BAR_X 40
#define BAR_W 400
#define BAR_Y 564 /* the seek track */
#define BAR_H 5
#define KNOB 14
#define KNOB_HELD 22    /* while a finger holds it */
#define KNOB_GROW_MS 100
#define SEEK_TOP 532 /* the seek bar's touch zone */
#define SEEK_BOTTOM 596
#define KNOB_HIT 128 /* the knob's touch width, centred on it: a press there grows the knob at once */
#define SEEK_SLOP 8	 /* a press on the knob seeks once it has moved this far sideways (a tap never seeks) */
#define SEEK_CANCEL 160 /* ... and is called off, for the rest of the press, once it has moved this far up or down */
#define TRANSPORT_Y 644 /* the transport row's centre */
#define SKIP_COMMIT 80 /* a track swipe let go of this far out skips: a thumb's from a side ends 75-150 px out, slowly (recorded on the R1) */
#define UPNEXT_Y 718 /* the Up next bar: x 16-464, y 718-782 */
#define UPNEXT_H 64
#define BADGE_RIGHT 456 /* the format badge's right edge, centred on y 32 */
#define LINES_X 16 /* the title and artist lines' hold target: from the cover's foot to the artist line's, up to the heart's target */
#define LINES_Y 464
#define LINES_W 376
#define LINES_H 82
#define BADGE_RADIUS 7
#define BADGE_MAX_W 140
#define SRC_HALF 160 /* the source line is x 80-400 when nothing is in its way */
/* The close target, from the top-left corner. Taps on the R1 land around (70, 72), well right of and below the
 * glyph at (32, 32) (the case keeps a finger out of the corner), so it reaches into the cover's corner. */
#define CLOSE_W 112
#define CLOSE_H 128
#define LOGO_GAP 5 /* between a service's logo and the badge's text */
#define BADGE_H 29      /* a Caption line, 2 px of padding and the 1 px outline on each side */
/* A swipe up that begins on the Up next bar raises the Queue sheet. Fed mirrored (y' = H - y),
 * as the mini player's pull-up is: a press at y' >= this (y < UPNEXT_Y) never begins one. */
#define SHEET_PULL_DEAD (H - UPNEXT_Y + 1)
#define PULL_UP_ZONE (H - KIT_MINI_Y) /* a drag up from y >= 716, the mini player's bar: mirrored y' <= 84 */
#define CORNER_RAMP KIT_STATUS_H /* the top corners round from 0 to KIT_R_MINI over the status bar's height */
#define MINI_COVER_X 24          /* the mini player's 56 px cover in the bar's coordinates (minibar.c) */
#define MINI_COVER_Y ((KIT_MINI_H - 56) / 2)
#define MINI_COVER 56
#define MINI_BG_FADE 52          /* px above KIT_MINI_Y where the mini player's background strip dissolves under the cover */
#define MINI_FLAT_FADE 64        /* ... and for a flat plain mini player card (no bottom edge) */
#define MINI_TEXT_FADE 44        /* px above KIT_MINI_Y where the mini player's title/artist/play fade out */
#define SLIDE_HDR_IN 144         /* Simple slide: px above KIT_MINI_Y where the header is in, from MINI_TEXT_FADE */
#define COVER_Y_SETTLE 105       /* px above KIT_MINI_Y where the cover's top reaches COVER_Y, clear of the header */
#define HDR_FADE_START 95        /* px above KIT_MINI_Y where Now Playing's header starts fading in */
#define HDR_FADE_END 200         /* px above KIT_MINI_Y where the header reaches full opacity */
#define MORPH_DIST 280           /* px above KIT_MINI_Y over which Cover morph / Subtle zoom settle */
#define ZOOM_START 32            /* px above KIT_MINI_Y where the 84% cover peeks onto the bottom of the screen */
#define CHAPTERS_RIGHT 312 /* a book's Chapters bar (an episode's Up next) is x 16-312: the speed and sleep buttons right of it never pull */

/* The page a swipe up from the bottom row raises: the Queue for music (and an episode's queue), the Chapters sheet
 * for a book. */
typedef struct {
	void (*pull)(int32_t dy);
	void (*open)(void);
	void (*close)(void);
} sheet_page_t;

static const sheet_page_t queue_sheet = {queue_page_pull, queue_page_open, queue_page_close};
static const sheet_page_t chapters_sheet = {chapters_page_pull, chapters_page_open, chapters_page_close};

#define OPEN_SOON_MS 3000
/* A track's lyrics (and the glyph) are looked for once it has stayed this long: Next held skips every 125 ms,
 * and a skipped track's file is never read. */
#define LYRICS_SETTLE_MS 300
#define LYR_BTN_CHIP 40 /* the lyrics button's disc, 12 px in from the cover's bottom-right corner */
#define LYR_BTN_REACH 20 /* the button answers this far around its disc */
/* The lyrics take the page from under the header to the seek bar, the title's place too: the header names the song. */
#define LYR_Y 64
#define LYR_H (526 - LYR_Y)
#define LYR_OFF_Y 498 /* the button that turns them off: its centre, in the heart's column */

/* The lyrics view is on (the lyrics button, or a hold on the cover): held across tracks and opens until the player
 * restarts. */
static bool lyrics_chosen;

static struct {
	lv_obj_t *layer, *page; /* the page is Now Playing; the Queue sheet rises over it */
	bool open, ready;
	/* Customise (nowplaying_edit): its box over the page, and the box in it that fades with the page's header; NULL
	 * without it. editing until the layer begins to close, edit until it is out of sight. */
	lv_obj_t *edit, *edit_head;
	bool editing;
	void (*edit_closed)(void);
	/* The look painted while look_on (else the saved one), and its paint, one a frame at the most. */
	np_look_t look, drawn; /* drawn: what the page's paint was made with, while editing */
	bool look_on, want_draft;
	bool draft;    /* the paint under way is a quick one */
	bool rough, bg_rough; /* something shown is a draft; the background is */
	lv_timer_t *preview;
	backdrop_refl_t refl_keep;	 /* the reflection's layers of cover_gen's cover, for the drafts */
	uint32_t refl_gen, cover_gen; /* cover_gen: a new one with each change to cover_show's picture (or its tint) */
	bool blocked; /* the USB DAC mode is on: no pull-up from the mini player */
	bool keyboard; /* an on-screen keyboard is up where the bar would be: no pull-up either */

	/* What the track shows (copied: the caller's strings are borrowed). */
	bool loaded, dirty, ended;
	bool open_soon;        /* nowplaying_open_soon: open at the update that shows another track ... */
	uint32_t open_soon_at; /* ... if it comes within OPEN_SOON_MS of this tick ... */
	screen_id_t open_soon_scr; /* ... and the page, with no sheet or panel over it, is still the one asked from */
	char open_soon_old[1024]; /* the track playing when asked: the update right after the play still shows it */
	char open_soon_src[256];  /* ... and the queue's label then: a new play of the same track is told by it */
	bool open_soon_loaded;    /* a track was loaded when asked */
	char origin[600]; /* the page the queue came from, "" for none */
	char path[512], source[256], title_text[512]; /* title_text: a file name can be as long as path */
	bool book, playing, shuffle;
	bool episode; /* the book queue is a podcast show's (its key "pod:<id>"): music's lines, npbook's bottom row */
	int64_t date_id; /* the episode whose date (its published day) is in date, 0 none */
	char date[32];
	bool live; /* a station (radio:): "Live" in place of the seek bar and times, no shuffle or repeat */
	int repeat;
	uint64_t duration_ms, pos_ms;
	uint32_t pos_at; /* the tick pos_ms was heard at: the lyrics carry it on from there while playing */
	/* A book's chapter, which the seek bar spans (span: there is one; else it spans the file). */
	char book_key[512];
	bool span;
	uint64_t span_start, span_ms; /* its start in the file and its length */
	size_t chapter, chapters;     /* a book's, 0 of 0 else */
	uint32_t rate;
	uint8_t bits, factor;
	bool bit_perfect;
	uint8_t depth_bits;
	float gain_db;
	bool dsd, dop;
	char codec[16]; /* Bluetooth's codec: the badge reads it, Info's Output line says it */
	char badge[32]; /* a stream's own, "Spotify <kbps>", "TIDAL FLAC" or a station's "MP3 128 kbps": the badge without a codec */

	/* What is bound to the widgets. */
	bool bound;
	char bound_path[512], cover_key[17];
	uint32_t dominant;
	bool cover_ok, grad_ok; /* grad_ok: grad_px holds the cover's gradient (else the page is flat bg) */
	appearance_t painted; /* the appearance the gradient and the cover's corners were baked for */
	int painted_warmth;   /* and the night tint they were baked under (nighttint_warmth) */
	bool repaint_due;     /* they changed with the layer hidden: show_layer paints them */
	bool cover_later;     /* bind leaves a new cover to the next step of prep (cover_ok false until then) */
	char fav_rel[1024];
	bool fav_on, fav_known;
	/* They are read for the bound path, and hold until a favourite may have changed: ui_favourites_changed's word, or a
	 * sheet's choice (a list row's Favourites tells only its own page); or the card or user.db came or went. */
	bool fav_read;
	uint32_t fav_choices; /* sheet_choices then */
	const void *fav_lib, *fav_ud;
	bool heart_painted, heart_font_on; /* the heart's font was set for heart_font_on */
	int32_t last_fill;
	uint64_t last_sec;

	bool seeking;  /* a drag on the seek bar moves the knob */
	bool seek_held; /* a press on the bar is live (not yet seeking, or seeking); off once called off */
	int32_t seek_x0, seek_y0, seek_fill0; /* where the press began (x: where the seek began); the knob's fill then */
	uint64_t seek_ms;

	/* Buffers, once at create. */
	/* cover_px: the cover as read (untinted, never rounded); cover_show: what the image draws, tinted and rounded;
	 * grad_px is tinted too. */
	uint16_t *cover_px, *cover_show, *grad_px;
	lv_image_dsc_t cover_dsc, grad_dsc, grad_cap_dsc, grad_body_dsc;
	bool lyr_fade; /* the lyrics' fades are made of the background now (else at the next showing) */

	/* Pull-down. */
	pulldown_t pd;
	bool dragging, swallow, sliding;
	int32_t corner_radius; /* the layer's top corner radius while moving (0 at y 0, up to KIT_R_MINI) */
	lv_opa_t header_opa;   /* header opacity during the mini-player handoff (LV_OPA_COVER at rest) */
	lv_opa_t body_opa;     /* body controls opacity during the mini-player handoff (LV_OPA_COVER at rest) */
	/* Single-cover morph from the mini player's 56 px thumbnail to Now Playing's 400 px cover. */
	bool morphing, morph_mips_ok, mini_strip_on, mini_same; /* morph_mips_ok: mip200 and mip100 hold the cover, kept to its end */
	np_morph_t morph_mode;
	int32_t morph_size, morph_h, morph_cx, morph_cy;
	uint16_t *morph_px, *mip200, *mip100;
	lv_image_dsc_t morph_dsc, mini_strip_dsc;
	lv_obj_t *mini_bg_flat, *mini_bg_strip, *morph_box, *morph_img;
	bool touching, on_bar; /* a touch is down; it began on the Up next bar, which never pulls down */
	bool on_list; /* it began over a sheet whose rows scroll: a swipe up or down there scrolls them */
	bool list_down; /* ... and they were scrolled down from their top */
	/* A sideways swipe over the page (not the seek bar or the Up next bar): Next (finger moving left) or Previous (right). */
	swipe_t skip;
	bool skipping; /* it locked: the cover follows the finger; the title and artist stay put */
	bool skip_still; /* the cover's animation is off (SKIPFX_PREF_ANIM_NP) */
	/* Now Playing a swipe away (nav_np_swipe): the layer comes and goes by the right edge. */
	bool side;    /* the move under way, or the last, is along x */
	bool siding;  /* a page's swipe left has it, while closed */
	int32_t side_x0; /* where the layer was when that swipe took it: W, or part of the way back there */
	swipe_t back; /* a swipe right over the open page (not from the cover's rows, while those change the track) */
	bool backing; /* it locked: the layer follows the finger out */
	const sheet_page_t *left_on; /* the sheet the last close left open: a swipe left brings it back */
	/* The cover goes with that swipe (coverslide). Until it has landed, the next track's background and cover wait: */
	bool bg_due, art_due;
	coverslide_next_t near[2]; /* the covers a swipe would bring, back and on: looked up at the press */
	size_t near_pos[2];        /* their places in the queue (a book's chapters: 0); SIZE_MAX: nothing that way */
	char want[512];            /* the track a skip was asked for, until it is loaded; "" for none */
	size_t want_pos;
	lv_timer_t *want_timer;    /* ... or until it has not come for WANT_MS */
	lv_timer_t *settle_timer;  /* slices the next track's background and reflection across frames */
	/* Pull-up from the mini player, while the layer is closed. */
	pulldown_t pu;
	bool pulling;
	/* Pull-up of the Queue (or a book's Chapters) sheet, from below the seek band; the page is
	 * chosen at the press, NULL for none (a book's speed and sleep buttons). */
	pulldown_t qu;
	bool qpulling;
	const sheet_page_t *pull_page;

	lv_obj_t *grad_img, *grad_cap_clip, *grad_cap, *grad_flat, *cover_box, *cover_img;
	lv_obj_t *refl_img;		 /* the cover's reflection (np.reflection), over the background on this page only */
	lv_image_dsc_t refl_dsc; /* refl_px */
	uint16_t *refl_px;		 /* room for W x FLOOR_H (either strip) while the reflection is on, else NULL */
	bool refl_ok;			 /* refl_px holds the current cover's reflection */
	bool deferring; /* opening, not at rest yet: the reflection and the lyrics wait for slide_done */
	bool refl_due;	/* the reflection waited (paint_reflection) */
	lv_obj_t *down_icon, *from_label, *src_label, *from_target, *title, *artist, *lines_target, *heart, *fav_icon;
	lv_obj_t *seek_zone, *track, *fill, *knob, *elapsed, *total, *format, *format_target;
	lv_obj_t *format_logo, *upnext_logo; /* a streamed song's service, before the badge's text and after UP NEXT */
	int32_t upnext_x;                    /* where upnext_logo starts */
	lv_obj_t *prev, *play, *next, *prev_label, *next_label;
	playicon_t play_icon;
	lv_obj_t *shuffle_btn, *repeat_btn, *shuffle_label, *repeat_label;
	lv_obj_t *upnext_bar, *upnext_hdr, *upnext_text, *upnext_icon;
	lv_obj_t *live_label, *radio_icon; /* a station's: "Live", and the radio icon on the accent while it has no logo */

	/* Lyrics, in place of the cover and the title's lines (lyricsview); the glyph on the cover says a track has them. */
	lyricsview_t *lyrics;
	lv_obj_t *lyr_btn, *lyr_off; /* on, over the cover; off, over the lyrics */
	lv_obj_t *about; /* holds the title's and the artist's lines, their hold target and the heart: the lyrics hide it */
	bool lyr_page;   /* the page is laid out for the lyrics: no cover, no lines, the song in the header */
	char artist_text[256]; /* the artist line in full */
	lv_timer_t *lyr_settle; /* LYRICS_SETTLE_MS after a track change while the layer shows */
	char lyr_path[512]; /* the track lyr_has and the view are for ("": none yet) */
	bool lyr_has, lyr_read; /* it has lyrics (a tag, or an .lrc beside it); the view holds them */
	bool on_lyrics; /* the touch began on the lyrics view: it scrolls them, it never pulls down */
	bool dark; /* the screen is off: the view is not on screen (nowplaying_screen) */
	lv_obj_t *title_box; /* the title's line: it clips the title while it scrolls (title_roll) */
	int32_t title_x, title_dist; /* the title's place in its line while it scrolls; how far it scrolls */
} np;

static void cover_moved(int32_t dist);
static void cover_settle(void);
static void cover_finish(void);
static void settle_cancel(void);
static void settle_kick(void);
static void on_settle_tick(lv_timer_t *t);
static void on_want_late(lv_timer_t *t);
static void on_preview(lv_timer_t *t);
static uint16_t behind_cover(int x, int y, void *ud);

#define WANT_MS 2500 /* a skip that brought no other track by then (refused, or a stream's that will not come) */

static const char *base_name(const char *path) {
	const char *s = strrchr(path, '/');
	return s ? s + 1 : path;
}

static void set_text(lv_obj_t *l, const char *t) {
	const char *old = lv_label_get_text(l);
	if (!old || strcmp(old, t) != 0) lv_label_set_text(l, t);
}

/* ---- construction ---------------------------------------------------------- */

static lv_obj_t *box(lv_obj_t *parent, int x, int y, int w, int h) {
	lv_obj_t *o = lv_obj_create(parent);
	lv_obj_remove_style_all(o);
	lv_obj_set_pos(o, x, y);
	lv_obj_set_size(o, w, h);
	lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	return o;
}

static lv_obj_t *target(lv_obj_t *parent, int cx, int cy, int w, int h, lv_event_cb_t cb) {
	lv_obj_t *o = box(parent, cx - w / 2, cy - h / 2, w, h);
	lv_obj_add_flag(o, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(o, cb, LV_EVENT_CLICKED, NULL);
	return o;
}

/* A target over labels that are not its children (the source line, the format badge) shows its press on them:
 * they take its pressed state, and kit_press_fade fades them. objs ends with NULL. */
static void on_press_mirror(lv_event_t *e) {
	lv_event_code_t code = lv_event_get_code(e);
	if (code != LV_EVENT_PRESSED && code != LV_EVENT_RELEASED && code != LV_EVENT_PRESS_LOST &&
	    code != LV_EVENT_INDEV_RESET)
		return;
	for (lv_obj_t **o = lv_event_get_user_data(e); *o; o++) lv_obj_set_state(*o, LV_STATE_PRESSED, code == LV_EVENT_PRESSED);
}

static void press_mirror(lv_obj_t *target, lv_obj_t **objs) {
	for (lv_obj_t **o = objs; *o; o++) kit_press_fade(*o);
	lv_obj_add_event_cb(target, on_press_mirror, LV_EVENT_ALL, objs);
}

/* Every colour here is a role of the theme set: Now Playing follows the appearance. */
static lv_obj_t *label(lv_obj_t *parent, const lv_font_t *font, role_t role) {
	lv_obj_t *l = lv_label_create(parent);
	style_text(l, font, role);
	lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
	lv_obj_set_height(l, lv_font_get_line_height(font)); /* one line: DOTS needs a height */
	lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);
	return l;
}

/* A one-line label whose top is at y. */
static lv_obj_t *label_at(lv_obj_t *parent, const lv_font_t *font, role_t role, int x, int y, int w) {
	lv_obj_t *l = label(parent, font, role);
	lv_obj_set_width(l, w);
	lv_obj_set_pos(l, x, y);
	return l;
}

static lv_obj_t *label_mid(lv_obj_t *parent, const lv_font_t *font, role_t role, int cy) {
	lv_obj_t *l = label_at(parent, font, role, 80, cy - lv_font_get_line_height(font) / 2, 320);
	lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
	return l;
}

/* A glyph (an ICON_* string) of an icon font, as wide and tall as the glyph. */
static lv_obj_t *icon(lv_obj_t *parent, const lv_font_t *icon_font, const char *glyph, role_t role) {
	lv_obj_t *l = lv_label_create(parent);
	style_text(l, icon_font, role);
	lv_label_set_text(l, glyph);
	lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);
	return l;
}

static void init_dsc(lv_image_dsc_t *d, uint16_t *px, int w, int h) {
	memset(d, 0, sizeof *d);
	d->header.magic = LV_IMAGE_HEADER_MAGIC;
	d->header.cf = LV_COLOR_FORMAT_RGB565;
	d->header.w = (uint32_t)w;
	d->header.h = (uint32_t)h;
	d->header.stride = (uint32_t)w * 2;
	d->data_size = (uint32_t)w * (uint32_t)h * 2;
	d->data = (const uint8_t *)px;
}

/* The background image body (always radius 0, starting at y = corner_radius) is opaque and fills its area,
 * so LVGL skips painting the page underneath it. */
static void on_grad_cover(lv_event_t *e) {
	lv_cover_check_info_t *info = lv_event_get_param(e);
	if (info->res == LV_COVER_RES_MASKED) return;
	info->res = LV_COVER_RES_COVER;
}

static void show_image(lv_obj_t *img, lv_image_dsc_t *d, bool on) {
	if (on) {
		lv_image_cache_drop(d); /* the pixels changed under the same source */
		lv_image_set_src(img, d);
		lv_obj_remove_flag(img, LV_OBJ_FLAG_HIDDEN);
		lv_obj_invalidate(img);
	} else {
		lv_obj_add_flag(img, LV_OBJ_FLAG_HIDDEN);
	}
}

static void on_close(lv_event_t *e) {
	(void)e;
	nowplaying_close();
}

/* The caption and the source line open the page the queue came from. */
/* A hold on the format badge: the next saved profile (npprof), its name in a toast. */
static void on_badge_hold(lv_event_t *e) {
	(void)e;
	np_look_t look;
	np_look_read(&look);
	int i = np_prof_next(&look);
	char name[NP_PROF_NAME_MAX + 1];
	if (i < 0 || !np_prof_get(i, &look, name, sizeof name)) {
		ui_toast(tr("No profiles saved"));
		return;
	}
	np_look_write(&look);
	nowplaying_background_changed();
	npset_page_changed(); /* it may be the page under this one */
	ui_toast("%s", name);
}

static void on_from(lv_event_t *e) {
	(void)e;
	if (np.origin[0] && !origin_open(np.origin)) ui_toast(tr("Not available"));
}

static void on_prev(lv_event_t *e) {
	(void)e;
	const ui_actions_t *a = ui_actions();
	if (a && a->prev) a->prev(); /* a book queue: the chapter's start, or the previous one */
}

static void on_next(lv_event_t *e) {
	(void)e;
	const ui_actions_t *a = ui_actions();
	if (a && a->next) a->next();
}

static void on_info(lv_event_t *e) {
	(void)e;
	if (!np.loaded || !np.path[0]) return;
	media_tags_t *t = malloc(sizeof *t);
	np_info_row_t *rows = malloc(NP_INFO_ROWS * sizeof *rows);
	if (!t || !rows) {
		free(t);
		free(rows);
		return;
	}
	char err[64];
	ui_np_t n = {0};
	n.rate = np.rate;
	n.factor = np.factor;
	n.bit_perfect = np.bit_perfect;
	n.depth_bits = np.depth_bits;
	n.gain_db = np.gain_db;
	n.dsd = np.dsd;
	n.dop = np.dop;
	n.codec = np.codec[0] ? np.codec : NULL; /* over Bluetooth: its codec, the Output row */
	const ui_actions_t *act = ui_actions();
	ui_eq_state_t eq = {.active = -1};
	if (act && act->eq_state) act->eq_state(&eq);
	n.eq = eq.on && eq.name[0] ? eq.name : NULL;
	ui_sound_t snd = {0};
	if (act && act->sound_get) act->sound_get(&snd);
	n.replaygain = snd.replaygain;
	lib_track_t meta;
	size_t count;
	if (ui_is_station(np.path)) { /* the station's name and line, from the radio */
		const ui_actions_t *a = ui_actions();
		ui_radio_t r = {0};
		if (a && a->radio_state) a->radio_state(&r);
		bool ours = strcmp(np.path + 6, r.uuid) == 0; /* "radio:" then the uuid */
		count = np_info_station(rows, NP_INFO_ROWS, ours ? r.station : "", ours ? r.line : "", &n);
	} else if (ui_is_stream(np.path)) { /* a stream: its metadata from the app, no file to read */
		bool known = ui_track_meta(np.path, &meta);
		count = np_info_stream(rows, NP_INFO_ROWS, sp_service_of(np.path) == SVC_TIDAL ? "TIDAL" : "Spotify", known ? meta.album : "", known ? meta.artist : "",
			known ? meta.format : "", np.duration_ms, &n);
	} else {
		struct stat st;
		uint64_t bytes = stat(np.path, &st) == 0 ? (uint64_t)st.st_size : 0;
		bool ok = tags_read(np.path, t, err, sizeof err);
		library_t *l = ui_library();
		count = np_info_file(rows, NP_INFO_ROWS, np.path, l ? library_root(l) : NULL, ok ? t : NULL, bytes, &n);
	}
	sheet_pair_t pairs[NP_INFO_ROWS];
	for (size_t i = 0; i < count; i++) {
		pairs[i].label = rows[i].label[0] ? rows[i].label : NULL; /* "": a heading */
		pairs[i].value = rows[i].value;
	}
	sheet_open_table(np.title_text, pairs, count);
	free(t);
	free(rows);
}

static void on_play(lv_event_t *e) {
	(void)e;
	const ui_actions_t *a = ui_actions();
	if (a && a->playpause) a->playpause();
}

static void on_shuffle(lv_event_t *e) {
	(void)e;
	const ui_actions_t *a = ui_actions();
	if (a && a->set_shuffle) a->set_shuffle(!np.shuffle);
}

static void on_repeat(lv_event_t *e) {
	(void)e;
	const ui_actions_t *a = ui_actions();
	if (a && a->cycle_repeat) a->cycle_repeat();
}

static void on_queue(lv_event_t *e) {
	(void)e;
	queue_page_open();
}

static void on_chapters(lv_event_t *e) {
	(void)e;
	chapters_page_open();
}

#define POP_MS 280
#define POP_PEAK 320 /* 125 % of 256 */
#define POP_UP 340   /* of the 1024 steps: the way up, eased out; the rest eases back down */

static void heart_scale(void *var, int32_t v) {
	int32_t b;
	if (v < POP_UP) {
		int32_t u = 1024 - v * 1024 / POP_UP;
		b = 1024 - u * u / 1024;
	} else {
		int32_t d = (v - POP_UP) * 1024 / (1024 - POP_UP);
		b = 1024 - d * d / 1024 * (3072 - 2 * d) / 1024; /* 1 - smoothstep */
	}
	lv_obj_set_style_transform_scale(var, 256 + (POP_PEAK - 256) * b / 1024, 0);
}

/* A heart turned on grows a quarter and settles back. */
static void pop_heart(void) {
	lv_anim_delete(np.fav_icon, heart_scale);
	lv_anim_t a;
	lv_anim_init(&a);
	lv_anim_set_var(&a, np.fav_icon);
	lv_anim_set_exec_cb(&a, heart_scale);
	lv_anim_set_values(&a, 0, 1024);
	lv_anim_set_duration(&a, POP_MS);
	lv_anim_start(&a);
}

/* A dim outline for a track that is not a favourite, a red filled heart for one that is. */
static void paint_heart(void) {
	style_apply(np.fav_icon, PROP_TEXT, np.fav_on ? ROLE_HEART : ROLE_NP_DIM, 0);
	if (np.heart_painted && np.heart_font_on == np.fav_on) return; /* font and centring are unchanged */
	np.heart_painted = true;
	np.heart_font_on = np.fav_on;
	lv_obj_set_style_text_font(np.fav_icon, np.fav_on ? &icons_f32 : &icons_r32, 0);
	lv_obj_center(np.fav_icon);
}

/* A library track's favourite, or a Spotify song in or out of Liked Songs (sent; a failure puts the heart back:
 * nowplaying_spotify_changed). False, and why toasted, when it stays as it was. */
static bool toggle_heart(void) {
	bool on = !np.fav_on;
	if (ui_is_stream(np.path)) {
		const ui_actions_t *a = ui_actions();
		if (!a || !a->sp_like || !a->sp_like(np.path, on)) return false; /* toasted */
		np.fav_on = on;
		paint_heart();
		if (on) pop_heart();
		return true;
	}
	userdata_t *u = ui_userdata();
	if (!u) return false;
	if (!userdata_set_favourite(u, np.fav_rel, on, (int64_t)time(NULL))) {
		ui_toast_status(TOAST_ERROR, tr("Could not save the favourite"));
		return false;
	}
	np.fav_on = on;
	paint_heart();
	if (on) pop_heart();
	ui_favourites_changed();
	return true;
}

static void on_heart(lv_event_t *e) {
	(void)e;
	if (np.fav_known) toggle_heart();
}

/* A hold on the heart: the playlist picker for the track (a Spotify song's: its playlists on Spotify), and back here
 * after it. Not for a book, or a stream that is not a service's. */
static void on_heart_long(lv_event_t *e) {
	(void)e;
	if (sp_service_of(np.path) != SVC_COUNT) {
		char path[sizeof np.path];
		snprintf(path, sizeof path, "%s", np.path);
		nowplaying_close();
		sp_pladd_open(path);
		pladd_from_now_playing();
		return;
	}
	if (!np.fav_known || np.book || ui_is_stream(np.path)) return;
	const char *p = np.path;
	nowplaying_close();
	pladd_open(&p, 1);
	pladd_from_now_playing();
}

/* Where the hold sheet's rows go, kept from its opening: a track that follows while it is up does not move them. */
static struct {
	int64_t album, artist;
	char artist_name[128];
} place;

static void on_place_chosen(void *ud, int choice) {
	(void)ud;
	char route[192];
	if (choice == 0) snprintf(route, sizeof route, "artist %lld %s", (long long)place.artist, place.artist_name);
	else if (choice == 1) snprintf(route, sizeof route, "album %lld", (long long)place.album);
	else return;
	if (!origin_open(route)) ui_toast(tr("Not available"));
}

/* The streamed song and its album, kept while the sheet is up as place is. */
static struct {
	sp_service_t svc;
	char path[sizeof np.path], title[sizeof np.title_text];
	ui_sp_item_t album;
	int artist_row;
} stream_song;

static void on_stream_chosen(void *ud, int choice) {
	(void)ud;
	if (choice == 0) {
		nowplaying_close();
		sp_pladd_open(stream_song.path);
		pladd_from_now_playing();
	} else if (choice == 1 && stream_song.svc == SVC_SPOTIFY) {
		sp_radio_open(stream_song.path + strlen(sp_track_prefix(stream_song.svc)), stream_song.title, true);
	} else if (choice >= 0 && choice == stream_song.artist_row) {
		char key[64];
		snprintf(key, sizeof key, "%sartist:%s", stream_song.svc == SVC_TIDAL ? "tidal:" : "", stream_song.album.artist_id);
		sp_list_jump(key, "", stream_song.album.sub);
	} else if (choice >= 0 && stream_song.album.id[0]) {
		char key[64];
		snprintf(key, sizeof key, "%salbum:%s", stream_song.svc == SVC_TIDAL ? "tidal:" : "", stream_song.album.id);
		sp_list_jump(key, stream_song.album.cover, stream_song.album.title[0] ? stream_song.album.title : tr("Album"));
	}
}

/* A hold on the title and artist lines: a library track's artist and album, or a streamed song's playlist
 * picker, radio (Spotify) and album when known. */
static void on_lines_hold(lv_event_t *e) {
	(void)e;
	if (sp_service_of(np.path) != SVC_COUNT) {
		const ui_actions_t *a = ui_actions();
		stream_song.svc = sp_service_of(np.path);
		snprintf(stream_song.path, sizeof stream_song.path, "%s", np.path);
		snprintf(stream_song.title, sizeof stream_song.title, "%s", np.title_text);
		const char *options[4] = {tr("Add to playlist")};
		size_t n = 1;
		if (stream_song.svc == SVC_SPOTIFY) options[n++] = tr("Go to song radio");
		stream_song.album.id[0] = '\0';
		stream_song.artist_row = -1;
		if (a && a->sp_track_place && a->sp_track_place(np.path, &stream_song.album)) {
			if (stream_song.album.id[0]) options[n++] = tr("Go to album");
			if (stream_song.album.artist_id[0]) {
				stream_song.artist_row = (int)n;
				options[n++] = tr("Go to artist");
			}
		}
		sheet_open(np.title_text, options, n, on_stream_chosen, NULL);
		return;
	}
	if (!library_track_place(ui_library(), np.path, &place.album, &place.artist, place.artist_name, sizeof place.artist_name)) {
		ui_toast(tr("Not in the library"));
		return;
	}
	const char *const options[] = {tr("Go to artist"), tr("Go to album")};
	sheet_open(np.title_text, options, 2, on_place_chosen, NULL);
}

/* ---- seek ------------------------------------------------------------------ */

/* What the seek bar spans: a book's chapter, else the file. */
static uint64_t span_start(void) {
	return np.span ? np.span_start : 0;
}

static uint64_t span_ms(void) {
	return np.span ? np.span_ms : np.duration_ms;
}

/* ms: the place in the file. At the right the length ("--:--" not known), or "-m:ss", what is left: of a book's chapter
 * always, of anything else with np.time_left on. */
static void show_progress(uint64_t ms) {
	uint64_t start = span_start(), len = span_ms();
	uint64_t in = ms > start ? ms - start : 0;
	bool left = np.span || (len && strcmp(prefs_get(NOWPLAYING_LEFT_PREF, "0"), "1") == 0);
	if (left && in > len) in = len;
	char t[24];
	fmt_duration(t, sizeof t, in);
	set_text(np.elapsed, t);
	if (left) {
		memcpy(t, "\xE2\x88\x92", 3); /* U+2212, the minus sign */
		fmt_duration(t + 3, sizeof t - 3, len - in + 999); /* whole seconds, up: with the elapsed's, down, the length */
	} else if (len) {
		fmt_duration(t, sizeof t, len);
	} else {
		snprintf(t, sizeof t, "--:--");
	}
	set_text(np.total, t);
	if (np.span) npbook_position(in);
	int32_t f = np_seek_fill(in, len, BAR_W);
	if (f != np.last_fill) {
		np.last_fill = f;
		lv_obj_set_width(np.fill, f);
		lv_obj_set_x(np.knob, BAR_X + f - KNOB / 2);
	}
}

static void lyrics_feed(void);
static void round_cover(uint16_t *px);

/* A drag anywhere on the bar moves the knob, never a tap: a press moves nothing until it has gone SEEK_SLOP
 * sideways; from then the knob moves as far as the finger does (it does not jump to the finger). A move
 * SEEK_CANCEL up or down calls the seek off. The knob grows at a press on it, or elsewhere once the drag starts. */
/* The knob grows while a finger holds it, so the grab shows round the finger. */
static void knob_held(bool on) {
	if (on) lv_obj_add_state(np.knob, LV_STATE_USER_1);
	else lv_obj_remove_state(np.knob, LV_STATE_USER_1);
}

static void seek_off(void) {
	bool was = np.seeking;
	np.seeking = np.seek_held = false;
	knob_held(false);
	if (was) show_progress(np.pos_ms);
}

static void on_seek(lv_event_t *e) {
	lv_event_code_t code = lv_event_get_code(e);
	if (code == LV_EVENT_PRESS_LOST || code == LV_EVENT_INDEV_RESET) { /* the latter: lv_indev_reset (a gesture) */
		seek_off(); /* a drag's knob goes back to the playing place */
		return;
	}
	if (span_ms() == 0) return;
	lv_indev_t *in = lv_indev_active();
	if (!in) return;
	lv_point_t p;
	lv_indev_get_point(in, &p);
	if (code == LV_EVENT_PRESSED) {
		np.seeking = false;
		np.seek_held = true;
		knob_held(abs(p.x - (BAR_X + (np.last_fill > 0 ? np.last_fill : 0))) <= KNOB_HIT / 2);
		np.seek_x0 = p.x;
		np.seek_y0 = p.y;
	} else if (code == LV_EVENT_PRESSING) {
		if (!np.seek_held) return;
		if (abs(p.y - np.seek_y0) >= SEEK_CANCEL) {
			seek_off();
			return;
		}
		if (!np.seeking) {
			if (abs(p.x - np.seek_x0) < SEEK_SLOP) return;
			np.seeking = true;
			knob_held(true);
			np.seek_x0 = p.x; /* from here, so the knob does not jump by the slop */
			np.seek_fill0 = np.last_fill > 0 ? np.last_fill : 0;
		}
		np.seek_ms = span_start() + np_seek_ms(BAR_X + np.seek_fill0 + (p.x - np.seek_x0), BAR_X, BAR_W, span_ms());
		show_progress(np.seek_ms);
	} else if (code == LV_EVENT_RELEASED) {
		bool was = np.seeking;
		np.seeking = np.seek_held = false;
		knob_held(false);
		if (was) {
			const ui_actions_t *a = ui_actions();
			if (a && a->seek) a->seek(np.seek_ms);
			np.pos_ms = np.seek_ms;
			np.pos_at = lv_tick_get();
			show_progress(np.pos_ms);
			lyrics_feed();
		}
	}
}

/* ---- lyrics ---------------------------------------------------------------- */

/* Settings > Lists and gestures > Lyrics button: off hides the button only (a hold on the cover still shows them). */
static bool lyrics_button_pref(void) {
	return strcmp(prefs_get("np.lyrics_button", "1"), "0") != 0;
}

/* Not for a service's stream, a station or a book: no button and the cover does not answer a hold. */
static bool lyrics_allowed(void) {
	return np.loaded && !np.book && !ui_is_stream(np.path) && !ui_is_station(np.path);
}

/* The lyrics take the page. Not while it is customised: the cover and its reflection show then. */
static bool lyrics_on(void) {
	return lyrics_chosen && lyrics_allowed() && !np.edit;
}

/* The layer is drawn: open, or during a pull-up from the mini player (shown at its start, open only at the
 * release) or a slide down. A track change then is the lyrics' to follow, as it is when open. */
static bool layer_shown(void) {
	return !lv_obj_has_flag(np.layer, LV_OBJ_FLAG_HIDDEN);
}

/* The view holds the loaded track's lyrics: the position is its. */
static bool lyrics_current(void) {
	return np.lyr_read && strcmp(np.lyr_path, np.path) == 0;
}

/* The place heard now: the last one given, carried on by the clock while playing. */
static void lyrics_feed(void) {
	if (sheetpage_covering()) return;
	if (lyrics_current())
		lyricsview_position(np.lyrics, np.pos_ms + (np.playing ? lv_tick_elaps(np.pos_at) : 0), np.playing);
}

static uint16_t behind_lyrics(int32_t x, int32_t y) {
	return np.grad_ok ? np.grad_px[(size_t)(LYR_Y + y) * W + (size_t)x] : nighttint_px(style_rgb(ROLE_BG));
}

/* The header's two lines: where the queue came from, or, over the lyrics, whose song it is. */
static void paint_source(void) {
	set_text(np.from_label, np.lyr_page ? np.artist_text : tr("PLAYING FROM"));
	set_text(np.src_label, np.lyr_page ? np.title_text : np.source);
	lv_obj_set_style_text_letter_space(np.from_label, np.lyr_page ? 0 : 1, 0);
}

static void title_roll(bool restart);

/* The page with the lyrics or without. While the cover moves to or from the mini player it is as without. */
static void lyrics_layout(bool on) {
	if (on == np.lyr_page) return;
	np.lyr_page = on;
	lv_obj_set_flag(np.about, LV_OBJ_FLAG_HIDDEN, on);
	lv_obj_set_flag(np.cover_box, LV_OBJ_FLAG_HIDDEN, on || np.morphing);
	paint_source();
	title_roll(false);
}

static void refl_visible(void);

/* A title too long for its line waits, scrolls to its end, waits, jumps back to its start and goes again; only
 * while its line shows (not under the lyrics), the screen is on and the track plays: hidden, in the dark or paused, it is cut with dots at
 * its start and nothing is animating.
 * One animation is the whole round, from the time in it (np_title_x); the waits move nothing, so draw nothing. */
#define TITLE_LINE_W 344

static void title_step(void *var, int32_t t) {
	(void)var;
	int32_t x = np_title_x(t, np.title_dist);
	if (x == np.title_x) return;
	np.title_x = x;
	lv_obj_set_x(np.title, x);
}

static void title_still(void) {
	lv_anim_delete(&np.title_x, title_step);
	np.title_x = 0;
	lv_obj_set_x(np.title, 0);
	lv_obj_set_width(np.title, TITLE_LINE_W);
	lv_label_set_long_mode(np.title, LV_LABEL_LONG_MODE_DOTS);
}

/* restart: a new title, from its start; else a roll already going goes on. */
static void title_roll(bool restart) {
	bool going = lv_anim_get(&np.title_x, title_step) != NULL;
	bool may = layer_shown() && !np.dark && np.playing && !np.lyr_page && !sheetpage_covering();
	if (going && !restart && may) return;
	title_still();
	if (!may) return;
	const char *text = np.title_text; /* the label's own text has the dots written into it */
	int32_t w = lv_text_get_width(text, (uint32_t)strlen(text), type_np_title,
	                              lv_obj_get_style_text_letter_space(np.title, LV_PART_MAIN));
	if (w <= TITLE_LINE_W) return;
	np.title_dist = w - TITLE_LINE_W;
	lv_label_set_long_mode(np.title, LV_LABEL_LONG_MODE_CLIP);
	lv_obj_set_width(np.title, w);
	uint32_t round = np_title_round_ms(np.title_dist);
	lv_anim_t a;
	lv_anim_init(&a);
	lv_anim_set_var(&a, &np.title_x);
	lv_anim_set_exec_cb(&a, title_step);
	lv_anim_set_values(&a, 0, (int32_t)round);
	lv_anim_set_duration(&a, round);
	lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
	lv_anim_start(&a);
}

/* The view while chosen and on screen (the layer shown, the screen lit, the cover not on its way to or from the mini
 * player); the button on the cover while the track has lyrics, and the one over them, which takes them off. */
static void paint_lyrics(void) {
	bool on = lyrics_on();
	if (on) lyrics_feed(); /* the line right at once (a reopen, a wake) */
	bool shown = on && !np.dark && layer_shown() && !np.morphing;
	lyrics_layout(on && !np.morphing);
	if (shown && !np.lyr_fade) {
		np.lyr_fade = true;
		lyricsview_fade(np.lyrics, behind_lyrics);
	}
	lyricsview_show(np.lyrics, shown);
	if (!shown && np.lyr_fade) {
		np.lyr_fade = false;
		lyricsview_fade(np.lyrics, NULL);
	}
	lv_obj_set_flag(np.lyr_off, LV_OBJ_FLAG_HIDDEN, !(np.lyr_page && lyrics_button_pref()));
	bool glyph = !on && !np.edit && lyrics_allowed() && lyrics_button_pref() && np.lyr_has && strcmp(np.lyr_path, np.path) == 0;
	if (glyph) lv_obj_remove_flag(np.lyr_btn, LV_OBJ_FLAG_HIDDEN);
	else lv_obj_add_flag(np.lyr_btn, LV_OBJ_FLAG_HIDDEN);
	refl_visible(); /* not under the lyrics */
}

/* A lyrics tag in the file (a tag read: no text kept). */
static bool lyrics_tagged(const char *path) {
	media_tags_t *t = malloc(sizeof *t);
	char err[64];
	bool has = t && tags_read_text(path, t, err, sizeof err) && t->has_lyrics;
	free(t);
	return has;
}

/* Reads the loaded track's lyrics into the view. */
static void lyrics_read(void) {
	char *text = NULL;
	tags_read_lyrics(np.path, &text);
	printf("lyrics: %s\n", base_name(np.path));
	fflush(stdout);
	np.lyr_has = text != NULL;
	np.lyr_read = true;
	lyricsview_set(np.lyrics, text);
	lyrics_feed();
}

/* The track has settled (or the layer shows it, or the screen lights it): whether it has lyrics, and the lyrics too
 * while the view is on. */
static void lyrics_load(void) {
	lv_timer_pause(np.lyr_settle);
	snprintf(np.lyr_path, sizeof np.lyr_path, "%s", np.path);
	np.lyr_has = np.lyr_read = false;
	if (!lyrics_allowed() || !lyrics_chosen) lyricsview_clear(np.lyrics); /* the last track's, freed */
	if (lyrics_allowed()) {
		if (lyrics_chosen) lyrics_read();
		else np.lyr_has = tags_lrc_beside(np.path) || lyrics_tagged(np.path); /* the cheap look first */
	}
	paint_lyrics();
}

/* Not in the dark: nothing is read for a view that cannot be seen (the wake loads it). */
static void on_lyr_settle(lv_timer_t *t) {
	lv_timer_pause(t);
	if (np.deferring) return; /* slide_done looks */
	if (layer_shown() && !np.dark && np.loaded && strcmp(np.lyr_path, np.path) != 0) lyrics_load();
}

/* Another track while the layer shows: the old one's glyph and lyrics go (the view shows nothing, so a skip flashes
 * nothing); the new one's are looked for once it stays. */
static void lyrics_track_changed(void) {
	lyricsview_clear(np.lyrics);
	np.lyr_read = false;
	paint_lyrics();
	lv_timer_reset(np.lyr_settle);
	lv_timer_resume(np.lyr_settle);
}

/* The lyrics view on or off. */
static void lyrics_choose(bool on) {
	if (!lyrics_allowed() || on == lyrics_chosen) return;
	cover_finish();
	lyrics_chosen = on;
	if (!lyrics_chosen) { /* freed; turned on again, they are read again */
		lyricsview_clear(np.lyrics);
		np.lyr_read = false;
	} else if (strcmp(np.lyr_path, np.path) != 0) {
		lyrics_load(); /* not settled yet: now */
	} else if (!np.lyr_read) {
		lyrics_read();
	}
	paint_lyrics();
}

/* The lyrics buttons: the one on the cover, on; the one over the lyrics, off. */
static void on_lyrics_button(lv_event_t *e) {
	lyrics_choose(lv_event_get_current_target(e) == np.lyr_btn);
}

static lv_obj_t *lyrics_button(lv_obj_t *parent, int32_t x, int32_t y) {
	lv_obj_t *b = box(parent, x, y, LYR_BTN_CHIP, LYR_BTN_CHIP);
	lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
	lv_obj_add_flag(b, LV_OBJ_FLAG_HIDDEN | LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(b, on_lyrics_button, LV_EVENT_CLICKED, NULL);
	kit_press_fade(b);
	return b;
}

static void lyrics_choose_async(void *on) {
	lyrics_choose(on != NULL);
}

/* The choice now, or, for a press that began on the lyrics (bubbled up from a line or the box), on the next loop
 * turn: turning them off deletes the lines, and LVGL is still dispatching this event from the one pressed. */
static void cover_choose(lv_event_t *e, bool on) {
	if (lv_event_get_target(e) == lv_event_get_current_target(e)) lyrics_choose(on);
	else lv_async_call(lyrics_choose_async, on ? (void *)1 : NULL); /* no memory for it: the press does nothing */
}

/* A hold on the cover turns the lyrics on, and a hold on them off. */
static void on_cover_hold(lv_event_t *e) {
	cover_choose(e, !lyrics_chosen);
}

/* The close target reaches over the cover's corner, but the lyrics there have their own taps. */
static void on_close_hit(lv_event_t *e) {
	lv_hit_test_info_t *hit = lv_event_get_param(e);
	if (lyricsview_owns_touch(np.lyrics, hit->point->x, hit->point->y)) hit->res = false;
}

/* A tap on the lyrics (not level with a synced line, which seeks): off. One on the cover does nothing (a stray one
 * never swaps them). */
static void on_cover_tap(lv_event_t *e) {
	if (lyrics_chosen) cover_choose(e, false);
}

bool nowplaying_lyrics_allowed(void) {
	return np.ready && lyrics_allowed();
}

void nowplaying_lyrics_open(void) {
	if (!nowplaying_lyrics_allowed()) return;
	if (!nowplaying_is_open()) nowplaying_open();
	lyrics_choose(true);
}

void nowplaying_lyrics_pref(void) {
	paint_lyrics();
}

void nowplaying_left_pref(void) {
	if (np.ready && np.loaded && !np.seeking) show_progress(np.pos_ms);
}

/* A tap on a synced line: the seek bar's seek, held to the track's end (an .lrc may run past it), and play. */
static void lyrics_seek(uint64_t ms) {
	const ui_actions_t *a = ui_actions();
	if (!a || !a->seek || !lyrics_current()) return;
	if (np.duration_ms && ms > np.duration_ms) ms = np.duration_ms;
	printf("lyrics: seek %llu\n", (unsigned long long)ms);
	fflush(stdout);
	a->seek(ms);
	np.pos_ms = ms;
	np.pos_at = lv_tick_get();
	show_progress(ms);
	if (!np.playing && a->playpause) a->playpause();
	lyrics_feed();
}

/* A settled Queue or Chapters sheet covers np.page completely: hiding it skips layout walks over its children
 * and prevents background progress/title/lyrics updates from dirtying the sheet above it. */
static void on_sheet_cover(bool covered) {
	if (!np.ready) return;
	if (covered) {
		title_still();
		lv_obj_add_flag(np.page, LV_OBJ_FLAG_HIDDEN);
		return;
	}
	lv_obj_remove_flag(np.page, LV_OBJ_FLAG_HIDDEN);
	if (np.open && !np.seeking) show_progress(np.pos_ms);
	title_roll(false);
	lyrics_feed();
}

static void theme_changed(void);

void nowplaying_create(lv_obj_t *parent) {
	memset(&np, 0, sizeof np);
	np.cover_px = malloc((size_t)COVER * COVER * 2);
	np.cover_show = malloc((size_t)COVER * COVER * 2);
	np.grad_px = malloc((size_t)W * H * 2); /* the whole page: every style but plain covers it */
	if (np.cover_show) init_dsc(&np.cover_dsc, np.cover_show, COVER, COVER);
	if (np.grad_px) init_dsc(&np.grad_dsc, np.grad_px, W, H);

	np.layer = lv_obj_create(parent);
	lv_obj_remove_style_all(np.layer);
	lv_obj_set_size(np.layer, W, H);
	lv_obj_set_pos(np.layer, 0, H);
	lv_obj_remove_flag(np.layer, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(np.layer, LV_OBJ_FLAG_HIDDEN);

	np.page = box(np.layer, 0, 0, W, H);

	/* The background (ui.np): the cover's colour fading down, blurred, flat, or plain bg (the flat box). One of the
	 * two always covers the layer, which so has no background of its own to paint under it. */
	np.grad_flat = box(np.page, 0, 0, W, H);
	style_bg(np.grad_flat, ROLE_BG);
	/* Split background: while sliding with rounded top corners (r > 0), grad_cap_clip clips a 2*r image to the
	 * top r rows so LVGL's scanline radius_only runs on <= 20 rows instead of 800, while grad_img stays radius 0
	 * (bulk memcpy fast path) across rows r..799. */
	np.grad_cap_clip = box(np.page, 0, 0, W, KIT_R_MINI);
	lv_obj_add_flag(np.grad_cap_clip, LV_OBJ_FLAG_HIDDEN);
	np.grad_cap = lv_image_create(np.grad_cap_clip);
	lv_obj_remove_flag(np.grad_cap, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_pos(np.grad_cap, 0, 0);
	np.grad_img = lv_image_create(np.page);
	lv_obj_remove_flag(np.grad_img, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_pos(np.grad_img, 0, 0);
	lv_obj_add_flag(np.grad_img, LV_OBJ_FLAG_HIDDEN);
	lv_obj_add_event_cb(np.grad_img, on_grad_cover, LV_EVENT_COVER_CHECK, NULL);
	/* The reflection: a strip of the background with the cover's reflection laid in, over the background here alone
	 * (the sheets show grad_px, without it). */
	np.refl_img = lv_image_create(np.page);
	lv_obj_remove_flag(np.refl_img, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_pos(np.refl_img, REFL_X, REFL_Y);
	lv_obj_add_flag(np.refl_img, LV_OBJ_FLAG_HIDDEN);
	/* Short background dissolve from the mini player's surface into Now Playing's, under the morphing cover. */
	np.mini_bg_flat = box(np.page, 0, 0, W, H);
	style_bg(np.mini_bg_flat, ROLE_MINI);
	lv_obj_add_flag(np.mini_bg_flat, LV_OBJ_FLAG_HIDDEN);
	lv_obj_t *strip_clip = box(np.page, 0, 0, W, KIT_MINI_H);
	np.mini_bg_strip = lv_image_create(strip_clip);
	lv_obj_remove_flag(np.mini_bg_strip, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_pos(np.mini_bg_strip, 0, 0);
	lv_obj_add_flag(np.mini_bg_strip, LV_OBJ_FLAG_HIDDEN);

	/* Header. */
	lv_obj_t *down = target(np.page, CLOSE_W / 2, CLOSE_H / 2, CLOSE_W, CLOSE_H, on_close);
	kit_press_fade(down);
	lv_obj_add_flag(down, LV_OBJ_FLAG_ADV_HITTEST);
	lv_obj_add_event_cb(down, on_close_hit, LV_EVENT_HIT_TEST, NULL);
	np.down_icon = icon(down, &icons_r32, ICON_CARET_DOWN, ROLE_TEXT);
	lv_obj_align(np.down_icon, LV_ALIGN_CENTER, 32 - CLOSE_W / 2, 32 - CLOSE_H / 2); /* centred at (32, 32) */
	lv_obj_t *pf = np.from_label = label_mid(np.page, type_np_caption, ROLE_NP_DIM, 18);
	lv_obj_set_style_text_letter_space(pf, 1, 0);
	lv_label_set_text(pf, tr("PLAYING FROM"));
	np.src_label = label_mid(np.page, type_np_headline, ROLE_TEXT, 44);
	np.from_target = box(np.page, CLOSE_W, 0, SRC_HALF + W / 2 - CLOSE_W, 64); /* right of the close target; place_source narrows it */
	lv_obj_add_flag(np.from_target, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(np.from_target, on_from, LV_EVENT_CLICKED, NULL);
	static lv_obj_t *from_shown[3];
	from_shown[0] = np.from_label;
	from_shown[1] = np.src_label;
	press_mirror(np.from_target, from_shown);

	/* Cover: a placeholder box under the image, which has its corners rounded in its pixels
	 * (load_cover) rather than clipped by LVGL on every frame. */
	np.cover_box = box(np.page, COVER_X, COVER_Y, COVER, COVER);
	lv_obj_set_style_radius(np.cover_box, KIT_R_COVER_L, 0);
	style_bg(np.cover_box, ROLE_PRESSED);
	np.cover_img = lv_image_create(np.cover_box);
	lv_obj_remove_flag(np.cover_img, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_pos(np.cover_img, 0, 0);
	lv_obj_add_flag(np.cover_img, LV_OBJ_FLAG_HIDDEN);
	np.radio_icon = icon(np.cover_box, &icons_r64, ICON_RADIO, ROLE_ON_ACCENT);
	lv_obj_center(np.radio_icon);
	lv_obj_add_flag(np.radio_icon, LV_OBJ_FLAG_HIDDEN);
	/* The lyrics button (a disc in the cover's bottom-right corner, shown while the track has them) or a hold on the
	 * cover turns it into the lyrics; their own button, a hold on them and a tap that is not level with a synced line
	 * turn it back. */
	lv_obj_add_flag(np.cover_box, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(np.cover_box, on_cover_hold, LV_EVENT_LONG_PRESSED, NULL);
	np.lyr_btn = lyrics_button(np.cover_box, COVER - 12 - LYR_BTN_CHIP, COVER - 12 - LYR_BTN_CHIP);
	style_bg(np.lyr_btn, ROLE_BG);
	lv_obj_set_style_bg_opa(np.lyr_btn, LV_OPA_60, 0); /* the glyph reads over any cover */
	lv_obj_center(icon(np.lyr_btn, &icons_f24, ICON_SUBTITLES, ROLE_TEXT));
	lv_obj_set_ext_click_area(np.lyr_btn, LYR_BTN_REACH);
	np.lyrics = lyricsview_create(np.page, 0, LYR_Y, W, LYR_H, lyrics_seek);
	lv_obj_add_event_cb(lyricsview_obj(np.lyrics), on_cover_hold, LV_EVENT_LONG_PRESSED, NULL);
	lv_obj_add_event_cb(lyricsview_obj(np.lyrics), on_cover_tap, LV_EVENT_SHORT_CLICKED, NULL); /* not the click after a hold */
	np.lyr_settle = lv_timer_create(on_lyr_settle, LYRICS_SETTLE_MS, NULL);
	lv_timer_pause(np.lyr_settle);
	coverslide_init(&(coverslide_cfg_t){.box = np.cover_box, .img = np.cover_img, .dsc = &np.cover_dsc, .px = &np.cover_show,
		.ok = &np.cover_ok, .raw = np.cover_px, .x = COVER_X, .size = COVER, .radius = KIT_R_COVER_L, .behind = behind_cover,
		.moved = cover_moved, .settle = cover_settle});
	np.want_timer = lv_timer_create(on_want_late, WANT_MS, NULL);
	lv_timer_pause(np.want_timer);
	np.settle_timer = lv_timer_create(on_settle_tick, 12, NULL);
	lv_timer_pause(np.settle_timer);
	np.preview = lv_timer_create(on_preview, LV_DEF_REFR_PERIOD, NULL);
	lv_timer_pause(np.preview);
	/* Single cover shown while opening/closing: grows from the mini player's 56 px thumbnail to COVER. */
	np.morph_box = box(np.page, MINI_COVER_X, MINI_COVER_Y, MINI_COVER, MINI_COVER);
	lv_obj_set_style_radius(np.morph_box, KIT_R_COVER_S, 0);
	style_bg(np.morph_box, ROLE_PRESSED);
	lv_obj_add_flag(np.morph_box, LV_OBJ_FLAG_HIDDEN);
	np.morph_img = lv_image_create(np.morph_box);
	lv_obj_remove_flag(np.morph_img, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_pos(np.morph_img, 0, 0);
	lv_obj_add_flag(np.morph_img, LV_OBJ_FLAG_HIDDEN);
	lv_obj_move_foreground(down); /* over the cover's corner (not the lyrics': on_close_hit) */

	/* The two lines are 36 + 30 px tall from y 480; the heart is centred on them (y 513). In one box with their targets
	 * (the page's size, so each keeps the page's coordinates), which goes over the seek zone below. */
	np.about = box(np.page, 0, 0, W, H);
	np.title_box = box(np.about, 40, 480, TITLE_LINE_W, lv_font_get_line_height(type_np_title));
	np.title = label_at(np.title_box, type_np_title, ROLE_TEXT, 0, 0, TITLE_LINE_W);
	lv_label_set_text(np.title, ""); /* as np.title_text is: bind sets it when they differ */
	np.artist = label_at(np.about, type_np_body, ROLE_NP_DIM, 40, 516, 344);

	/* Seek bar. */
	np.track = box(np.page, BAR_X, BAR_Y, BAR_W, BAR_H);
	lv_obj_set_style_radius(np.track, 3, 0);
	style_bg(np.track, ROLE_NP_TRACK);
	np.fill = box(np.page, BAR_X, BAR_Y, 0, BAR_H);
	lv_obj_set_style_radius(np.fill, 3, 0);
	style_bg(np.fill, ROLE_CTL); /* the seek bar follows the chosen accent */
	np.knob = box(np.page, BAR_X - KNOB / 2, BAR_Y + BAR_H / 2 - KNOB / 2, KNOB, KNOB);
	lv_obj_set_style_radius(np.knob, LV_RADIUS_CIRCLE, 0);
	style_bg(np.knob, ROLE_TEXT); /* white in dark, black in light */
	{
		static const lv_style_prop_t props[] = {LV_STYLE_WIDTH, LV_STYLE_HEIGHT, LV_STYLE_TRANSLATE_X, LV_STYLE_TRANSLATE_Y,
		                                        LV_STYLE_PROP_INV};
		static lv_style_transition_dsc_t grow;
		lv_style_transition_dsc_init(&grow, props, lv_anim_path_ease_out, KNOB_GROW_MS, 0, NULL);
		lv_obj_set_style_transition(np.knob, &grow, 0);
		lv_obj_set_style_transition(np.knob, &grow, LV_STATE_USER_1);
		lv_obj_set_style_width(np.knob, KNOB_HELD, LV_STATE_USER_1);
		lv_obj_set_style_height(np.knob, KNOB_HELD, LV_STATE_USER_1);
		lv_obj_set_style_translate_x(np.knob, -(KNOB_HELD - KNOB) / 2, LV_STATE_USER_1); /* centred where it was */
		lv_obj_set_style_translate_y(np.knob, -(KNOB_HELD - KNOB) / 2, LV_STATE_USER_1);
	}
	np.seek_zone = box(np.page, 16, SEEK_TOP, W - 32, SEEK_BOTTOM - SEEK_TOP);
	lv_obj_add_flag(np.seek_zone, TOUCH_FLAG_DRAGS); /* a seek is a drag */
	touch_set_read_at_frame(np.seek_zone);
	lv_obj_add_flag(np.seek_zone, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(np.seek_zone, on_seek, LV_EVENT_ALL, NULL);

	/* The lines' target and the heart's 64 px one reach up into the seek zone (y 532-545): created after it, they win
	 * there, so a hold on the artist line never seeks. */
	lv_obj_move_foreground(np.about);
	np.lines_target = box(np.about, LINES_X, LINES_Y, LINES_W, LINES_H);
	lv_obj_add_flag(np.lines_target, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(np.lines_target, on_lines_hold, LV_EVENT_LONG_PRESSED, NULL);
	np.heart = target(np.about, 424, 513, 64, 64, on_heart);
	lv_obj_remove_event_cb(np.heart, on_heart); /* a tap toggles; the long press that ends in a click must not */
	lv_obj_add_event_cb(np.heart, on_heart, LV_EVENT_SHORT_CLICKED, NULL);
	lv_obj_add_event_cb(np.heart, on_heart_long, LV_EVENT_LONG_PRESSED, NULL);
	kit_press_fade(np.heart);
	np.fav_icon = icon(np.heart, &icons_r32, ICON_HEART, ROLE_NP_DIM);
	lv_obj_set_style_transform_pivot_x(np.fav_icon, lv_pct(50), 0); /* the pop grows it round its middle */
	lv_obj_set_style_transform_pivot_y(np.fav_icon, lv_pct(50), 0);
	lv_obj_center(np.fav_icon);
	np.lyr_off = lyrics_button(np.page, 424 - LYR_BTN_CHIP / 2, LYR_OFF_Y - LYR_BTN_CHIP / 2);
	style_bg(np.lyr_off, ROLE_CTL_FILL); /* on */
	lv_obj_center(icon(np.lyr_off, &icons_f24, ICON_SUBTITLES, ROLE_ON_CTL));
	lv_obj_set_ext_click_area(np.lyr_off, 12);

	np.elapsed = label_at(np.page, type_np_caption, ROLE_NP_DIM, BAR_X, 578, 120);
	np.total = label_at(np.page, type_np_caption, ROLE_NP_DIM, BAR_X + BAR_W - 100, 578, 100);
	lv_obj_set_style_text_align(np.total, LV_TEXT_ALIGN_RIGHT, 0);
	np.live_label = label_mid(np.page, type_np_caption, ROLE_ACCENT, BAR_Y + BAR_H / 2); /* a station's, on the bar's line */
	lv_obj_set_style_text_letter_space(np.live_label, 1, 0);
	lv_label_set_text(np.live_label, tr("Live"));
	lv_obj_add_flag(np.live_label, LV_OBJ_FLAG_HIDDEN);

	/* The format badge. Its size and place are
	 * set with its text (place_badge); the target, at least 64 x 64 around it, opens Info. */
	np.format = lv_label_create(np.page);
	style_text(np.format, type_np_caption, ROLE_NP_DIM);
	style_apply(np.format, PROP_BORDER, ROLE_NP_DIM, 0);
	lv_obj_set_style_border_width(np.format, 1, 0);
	lv_obj_set_style_radius(np.format, BADGE_RADIUS, 0);
	lv_obj_set_style_pad_ver(np.format, 2, 0);
	lv_obj_set_style_pad_hor(np.format, 8, 0);
	lv_obj_set_style_text_align(np.format, LV_TEXT_ALIGN_CENTER, 0);
	lv_label_set_long_mode(np.format, LV_LABEL_LONG_MODE_CLIP);
	lv_obj_remove_flag(np.format, LV_OBJ_FLAG_CLICKABLE);
	np.format_target = box(np.page, BADGE_RIGHT - 64, 0, 64, 64);
	lv_obj_add_flag(np.format_target, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(np.format_target, on_info, LV_EVENT_SHORT_CLICKED, NULL); /* not the click after a hold */
	lv_obj_add_event_cb(np.format_target, on_badge_hold, LV_EVENT_LONG_PRESSED, NULL);
	np.format_logo = icon(np.page, &icons_f20, "", ROLE_NP_DIM);
	lv_obj_add_flag(np.format_logo, LV_OBJ_FLAG_HIDDEN);
	static lv_obj_t *badge_shown[3];
	badge_shown[0] = np.format;
	badge_shown[1] = np.format_logo;
	press_mirror(np.format_target, badge_shown);

	/* Transport: 72 px targets on y 644. */
	np.shuffle_btn = target(np.page, 56, TRANSPORT_Y, 72, 72, on_shuffle);
	np.shuffle_label = icon(np.shuffle_btn, &icons_r32, ICON_SHUFFLE, ROLE_NP_DIM);
	lv_obj_center(np.shuffle_label);
	kit_press_fade(np.shuffle_btn);
	np.prev = target(np.page, 148, TRANSPORT_Y, 72, 72, on_prev);
	np.prev_label = icon(np.prev, &icons_f44, ICON_SKIP_BACK, ROLE_TEXT);
	lv_obj_center(np.prev_label);
	kit_press_fade(np.prev);
	np.play = target(np.page, 240, TRANSPORT_Y, 84, 84, on_play);
	lv_obj_set_style_radius(np.play, LV_RADIUS_CIRCLE, 0);
	style_pressable(np.play, ROLE_CTL_FILL, ROLE_CTL_PRESSED);
	kit_press_dip(np.play);
	playicon_create(&np.play_icon, np.play, ROLE_ON_CTL);
	np.next = target(np.page, 332, TRANSPORT_Y, 72, 72, on_next);
	np.next_label = icon(np.next, &icons_f44, ICON_SKIP_FORWARD, ROLE_TEXT);
	lv_obj_center(np.next_label);
	kit_press_fade(np.next);
	np.repeat_btn = target(np.page, 424, TRANSPORT_Y, 72, 72, on_repeat);
	np.repeat_label = icon(np.repeat_btn, &icons_r32, ICON_REPEAT, ROLE_NP_DIM);
	lv_obj_center(np.repeat_label);
	kit_press_fade(np.repeat_btn);

	/* The Up next bar: the text colour at 9 % over the gradient, what plays next, and the queue glyph. A tap
	 * opens the Queue; so does a swipe up that begins on it (sheet_pull). */
	np.upnext_bar = target(np.page, W / 2, UPNEXT_Y + UPNEXT_H / 2, W - 32, UPNEXT_H, on_queue);
	lv_obj_set_style_radius(np.upnext_bar, KIT_R_BUTTON, 0);
	style_bg(np.upnext_bar, ROLE_TEXT);
	lv_obj_set_style_bg_opa(np.upnext_bar, 23, 0); /* 9 % */
	kit_press_ink(np.upnext_bar, KIT_INK_PRESSED);
	lv_obj_t *un = np.upnext_hdr = label_at(np.upnext_bar, type_np_caption, ROLE_NP_DIM, 16, 8, 200);
	lv_obj_set_style_text_letter_space(un, 1, 0);
	lv_label_set_text(un, tr("UP NEXT"));
	/* The next song's service, after the heading's text and centred on its line. */
	lv_point_t un_sz;
	lv_text_get_size(&un_sz, tr("UP NEXT"), type_np_caption, 1, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
	np.upnext_logo = icon(np.upnext_bar, &icons_f20, "", ROLE_NP_DIM);
	np.upnext_x = 16 + un_sz.x + 8;
	lv_obj_add_flag(np.upnext_logo, LV_OBJ_FLAG_HIDDEN);
	np.upnext_text = label_at(np.upnext_bar, type_np_secondary, ROLE_TEXT, 16, 31, 376);
	np.upnext_icon = icon(np.upnext_bar, &icons_r28, ICON_QUEUE, ROLE_NP_DIM);
	lv_obj_align(np.upnext_icon, LV_ALIGN_RIGHT_MID, -16, 0);

	npbook_create(np.page); /* hidden: a book's bind shows it in place of what only music shows */
	/* A book's Chapters bar raises the Chapters sheet, as the Up next bar raises the Queue; an episode's Up next
	 * bar the Queue. */
	lv_obj_add_event_cb(npbook_chapters_bar(), on_chapters, LV_EVENT_CLICKED, NULL);
	lv_obj_add_event_cb(npbook_upnext_bar(), on_queue, LV_EVENT_CLICKED, NULL);
	queue_page_create(np.layer); /* after the page: the Queue is pushed over it */
	chapters_page_create(np.layer); /* and the Chapters sheet */
	sheetpage_set_cover_cb(on_sheet_cover);

	pulldown_reset(&np.pd, SEEK_TOP, SEEK_BOTTOM);
	pulldown_reset(&np.pu, PULL_UP_ZONE + 1, INT32_MAX);
	pulldown_reset(&np.qu, SHEET_PULL_DEAD, INT32_MAX);
	np.header_opa = LV_OPA_COVER;
	np.body_opa = LV_OPA_COVER;
	style_listen(theme_changed);
	np.ready = true;
}

/* ---- binding --------------------------------------------------------------- */

/* The source line stays centred on x 240 and gives way symmetrically to the badge: it ends 8 px
 * before the badge's left edge (0: no badge). */
static void place_source(int32_t badge_left) {
	int32_t half = SRC_HALF;
	if (badge_left > 0 && badge_left - 8 - W / 2 < half) half = badge_left - 8 - W / 2;
	lv_obj_set_x(np.src_label, W / 2 - half);
	lv_obj_set_width(np.src_label, 2 * half);
	lv_obj_set_width(np.from_target, W / 2 + half - CLOSE_W);
}

/* A streamed song's service logo, in the badge and on the Up next bar; glyph NULL for a local file or a station.
 * TIDAL's wide, flat mark is drawn larger, to look as big as Spotify's disc. */
typedef struct {
	const char *glyph;
	const lv_font_t *font;
} logo_t;

static logo_t service_logo(const char *path) {
	switch (sp_service_of(path)) {
	case SVC_SPOTIFY: return (logo_t){ICON_SPOTIFY_LOGO, &icons_f20};
	case SVC_TIDAL: return (logo_t){ICON_TIDAL_LOGO, &icons_f24};
	default: return (logo_t){NULL, NULL};
	}
}

/* Shows the logo in l, its line centred on y; hidden without one. */
static void show_logo(lv_obj_t *l, logo_t logo, int32_t x, int32_t y) {
	lv_obj_set_flag(l, LV_OBJ_FLAG_HIDDEN, !logo.glyph);
	if (!logo.glyph) return;
	if (lv_obj_get_style_text_font(l, 0) != logo.font) lv_obj_set_style_text_font(l, logo.font, 0);
	set_text(l, logo.glyph);
	lv_obj_set_pos(l, x, y - lv_font_get_line_height(logo.font) / 2);
}

/* The badge shows `text` after `logo` (a streamed song's service, or NULL), hidden when both are empty, right-aligned
 * at x 456 and centred on y 32; its tap target is at least 64 x 64 around it, never past x 464. */
static void place_badge(const char *text, logo_t logo) {
	if (!text[0] && !logo.glyph) {
		lv_obj_add_flag(np.format_logo, LV_OBJ_FLAG_HIDDEN);
		lv_obj_add_flag(np.format, LV_OBJ_FLAG_HIDDEN);
		lv_obj_add_flag(np.format_target, LV_OBJ_FLAG_HIDDEN);
		place_source(0);
		return;
	}
	lv_point_t sz;
	lv_text_get_size(&sz, text, type_np_caption, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
	int32_t lead = 0;
	if (logo.glyph) {
		lv_point_t lsz;
		lv_text_get_size(&lsz, logo.glyph, logo.font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
		lead = text[0] ? lsz.x + LOGO_GAP : lsz.x - 1; /* the logo alone fills the text's room */
	}
	int32_t w = lead + sz.x + 1 + 2 * 8 + 2; /* the logo, the text, the padding and the outline */
	if (w > BADGE_MAX_W) w = BADGE_MAX_W; /* the label clips */
	lv_obj_set_style_pad_left(np.format, 8 + lead, 0);
	set_text(np.format, text);
	show_logo(np.format_logo, logo, BADGE_RIGHT - w + 1 + 8, 32);
	lv_obj_set_size(np.format, w, BADGE_H);
	lv_obj_set_pos(np.format, BADGE_RIGHT - w, 32 - BADGE_H / 2);
	int32_t tw = w + 16 > 64 ? w + 16 : 64;
	lv_obj_set_size(np.format_target, tw, 64);
	lv_obj_set_pos(np.format_target, BADGE_RIGHT + 8 - tw, 0);
	lv_obj_remove_flag(np.format, LV_OBJ_FLAG_HIDDEN);
	lv_obj_remove_flag(np.format_target, LV_OBJ_FLAG_HIDDEN);
	place_source(BADGE_RIGHT - w);
}

/* The Up next bar's line: the track the engine plays next (np_up_next), by its library title and
 * artist or else its file name; "End of queue" when none. An episode's bar (npbook's) has the next
 * episode's title alone: its show is the one playing. */
static void paint_upnext(void) {
	const ui_actions_t *a = ui_actions();
	size_t pos = a && a->queue_count && a->queue_current && a->queue_path
	                 ? np_up_next(a->queue_current(), a->queue_count(), np.repeat) : SIZE_MAX;
	const char *path = pos == SIZE_MAX ? NULL : a->queue_path(pos);
	char shown[256], text[640]; /* a title, " \xC2\xB7 " and an artist; a longer file name is cut by snprintf */
	if (!path) {
		np_up_next_text(text, sizeof text, NULL, NULL);
	} else {
		lib_track_t t;
		if (ui_track_meta(path, &t)) np_up_next_text(text, sizeof text, t.title, np.episode ? "" : fmt_shown_name(t.artist, shown, sizeof shown));
		else np_up_next_text(text, sizeof text, base_name(path), "");
	}
	if (np.episode) npbook_upnext(text);
	else set_text(np.upnext_text, text);
	show_logo(np.upnext_logo, np.episode ? (logo_t){NULL, NULL} : service_logo(path), np.upnext_x, 8 + lv_font_get_line_height(type_np_caption) / 2);
}

/* A station that ended is not one connecting. */
static void paint_play(void) {
	playicon_set(&np.play_icon, np.ended ? "" : np.path, np.playing);
}

void nowplaying_start_changed(void) {
	if (!np.play) return;
	paint_play();
	sheetpage_play(np.playing);
}

/* Shuffle and repeat that are on are accent (a book hides them: show_kind). */
static void paint_controls(void) {
	paint_play();
	style_apply(np.shuffle_label, PROP_TEXT, np.shuffle ? ROLE_ACCENT : ROLE_NP_DIM, 0);
	bool rep = np.repeat == REPEAT_ALL || np.repeat == REPEAT_ONE;
	style_apply(np.repeat_label, PROP_TEXT, rep ? ROLE_ACCENT : ROLE_NP_DIM, 0);
	set_text(np.repeat_label, np.repeat == REPEAT_ONE ? ICON_REPEAT_ONCE : ICON_REPEAT);
	lv_obj_center(np.repeat_label);
	paint_heart();
	paint_upnext();
	/* The sheets' strip: an episode's show under it, not its date. */
	sheetpage_now(np.title_text, np.episode ? np.source : lv_label_get_text(np.artist), np.cover_key, np.playing);
}

/* The look to paint: Customise's while it shows one, else the saved one. */
static void look_now(np_look_t *l) {
	if (np.look_on) *l = np.look;
	else np_look_read(l);
}

static np_bg_t bg_style(void) {
	return np.look_on ? np.look.bg : np_bg_parse(prefs_get("ui.np", NULL));
}

/* Applies np.corner_radius to the split background: when r > 0 and grad_ok, grad_cap_clip clips a 2*r rounded
 * cap to the top r rows and grad_img starts at y = r with radius 0 (bulk memcpy); when r == 0, grad_img fills 0..H. */
static void sync_grad_split(void) {
	if (!np.grad_ok || !np.grad_px) {
		lv_obj_add_flag(np.grad_cap_clip, LV_OBJ_FLAG_HIDDEN);
		show_image(np.grad_img, &np.grad_dsc, false);
		lv_obj_remove_flag(np.grad_flat, LV_OBJ_FLAG_HIDDEN);
		return;
	}
	lv_obj_add_flag(np.grad_flat, LV_OBJ_FLAG_HIDDEN);
	int32_t r = np.corner_radius;
	if (r > 0) {
		lv_obj_set_height(np.grad_cap_clip, r);
		lv_obj_set_style_radius(np.grad_cap, r, 0);
		init_dsc(&np.grad_cap_dsc, np.grad_px, W, 2 * r);
		show_image(np.grad_cap, &np.grad_cap_dsc, true);
		lv_obj_remove_flag(np.grad_cap_clip, LV_OBJ_FLAG_HIDDEN);
		lv_obj_set_y(np.grad_img, r);
		init_dsc(&np.grad_body_dsc, np.grad_px + (size_t)r * W, W, H - r);
		show_image(np.grad_img, &np.grad_body_dsc, true);
	} else {
		lv_obj_add_flag(np.grad_cap_clip, LV_OBJ_FLAG_HIDDEN);
		lv_obj_set_y(np.grad_img, 0);
		show_image(np.grad_img, &np.grad_dsc, true);
	}
}

/* The page's background on or off: grad_px over the whole page, and the sheets' images of the same buffer; off, the
 * page and the sheets are plain bg (the flat box wears its role). */
static void show_background(bool on) {
	np.grad_ok = on;
	sync_grad_split();
	sheetpage_background(on ? &np.grad_dsc : NULL); /* the sheets' second images of the same buffer */
	queue_page_art_ready(); /* its covers' corners are over it */
}

/* The styles made from the cover itself: the blur, the duotone and the mesh. */
static bool cover_style(np_bg_t s) {
	return s == NP_BG_BLUR || s == NP_BG_DUOTONE || s == NP_BG_MESH;
}

/* A cover style into grad_px, from cover_px as read (untinted, unrounded): toward black in dark and toward bg in
 * light, held where the text stays readable (np_player_lum; in light, greys held lighter: np_player_grey_lum); then night mode's tint. Whole and
 * at once; each style's time is logged once. */
static void paint_blur(void) {
	static bool logged[NP_BG_COUNT];
	appearance_t a = style_appearance();
	np_look_t look;
	look_now(&look);
	np_bg_t s = look.bg;
	backdrop_tune_t tune;
	backdrop_kind_t kind;
	int strength = np_look_tune(&look, &kind, &tune);
	double lo, hi;
	np_player_lum(a, &lo, &hi);
	tune.grey_floor = (int)(np_player_grey_lum(a) * 10000);
	uint32_t t0 = lv_tick_get();
	/* From the cover's 160 px thumbnail when it is at hand, as the pages' backdrop: both are shrunk to the same small
	 * image first, and the 400 px one has six times the pixels to read for it. */
	const uint16_t *thumb = thumbs_cached(np.cover_key, 160);
	const uint16_t *src = thumb ? thumb : np.cover_px, toward = lv_color_to_u16(lv_color_hex(style_rgb(ROLE_BG)));
	const int size = thumb ? 160 : COVER, keep = np_player_keep(strength, a);
	if (np.draft) {
		uint32_t scale[3];
		nighttint_scales(scale);
		backdrop_page_draft(src, size, np.grad_px, H, keep, toward, lo, hi, kind, &tune, scale);
		show_background(true);
		return;
	}
	backdrop_page_kind(src, size, np.grad_px, H, keep, toward, lo, hi, kind, &tune);
	nighttint_buf(np.grad_px, W, W, H);
	if (!logged[s]) printf("nowplaying: %s background in %u ms\n", np_bg_name(s), (unsigned)lv_tick_elaps(t0));
	logged[s] = true;
	show_background(true);
}

/* A cover style's pixels, once the cover is in (before then it shows the cover's colour). */
static void paint_blur_if_wanted(void) {
	if (np.grad_ok && cover_style(bg_style())) paint_blur();
}

/* The reflection shown while it holds the cover's and the lyrics are not over the cover. */
static void refl_visible(void) {
	show_image(np.refl_img, &np.refl_dsc, !np.morphing && np.refl_ok && !lyrics_on());
}

/* The reflection (np.reflection), once the background is painted and before the cover's corners are rounded: the
 * strip of what is behind it (the background, or plain bg) with the cover's reflection laid in. Both are tinted
 * already and the blend is linear, so the strip is not tinted again. Its buffer is freed
 * while it is off or there is no cover. */
static void paint_reflection(void) {
	np_look_t look;
	look_now(&look);
	bool want = look.reflection && np.cover_ok;
	np.refl_ok = false;
	np.refl_due = want && np.deferring;
	if (np.refl_due) { /* not in the opening's first frame: once it rests (opened) */
		refl_visible();
		return;
	}
	if (want && !np.refl_px) np.refl_px = malloc((size_t)W * FLOOR_H * 2);
	if (!want || !np.refl_px) {
		free(np.refl_px);
		np.refl_px = NULL;
		refl_visible();
		return;
	}
	static bool logged[2];
	uint32_t t0 = lv_tick_get();
	const int sx = look.floor ? 0 : REFL_X, sy = look.floor ? FLOOR_Y : REFL_Y, sw = look.floor ? W : REFL_W, sh = H - sy;
	init_dsc(&np.refl_dsc, np.refl_px, sw, sh);
	lv_obj_set_pos(np.refl_img, sx, sy);
	uint16_t bg = nighttint_px(style_rgb(ROLE_BG));
	for (int y = 0; y < sh; y++) {
		uint16_t *d = np.refl_px + (size_t)y * sw;
		if (np.grad_ok) memcpy(d, np.grad_px + (size_t)(sy + y) * W + sx, (size_t)sw * sizeof *d);
		else
			for (int x = 0; x < sw; x++) d[x] = bg;
	}
	int rows = (sh * look.reach + 50) / 100, peak = look.strength * 256 / 100;
	if (np.draft) {
		if (np.refl_gen != np.cover_gen || np.refl_keep.floor != look.floor || !np.refl_keep.pl) {
			backdrop_refl_end(&np.refl_keep);
			backdrop_refl_keep(&np.refl_keep, look.floor, np.cover_show, COVER, KIT_R_COVER_L, sw, sh);
			np.refl_gen = np.cover_gen;
		}
		backdrop_refl_draft(&np.refl_keep, np.refl_px, rows, peak, look.fade);
		np.refl_ok = true;
		refl_visible();
		return;
	}
	if (look.floor) backdrop_reflect_floor(np.cover_show, COVER, KIT_R_COVER_L, np.refl_px, sw, sh, rows, peak, look.fade);
	else backdrop_reflect(np.cover_show, COVER, KIT_R_COVER_L, np.refl_px, rows, peak, look.fade);
	if (!logged[look.floor]) printf("nowplaying: %s reflection in %u ms\n", look.floor ? "floor" : "plain", (unsigned)lv_tick_elaps(t0));
	logged[look.floor] = true;
	np.refl_ok = true;
	refl_visible();
}

/* The style's background for the cover with this dominant colour (0: no cover, plain bg): the colour fading down the
 * whole page, or flat (the blurred style's too, until load_cover has the cover), each readable (np_player_tint). */
static void paint_background(uint32_t dominant) {
	np.painted = style_appearance();
	np.painted_warmth = nighttint_warmth();
	np_bg_t s = bg_style();
	if (!np.grad_px || dominant == 0 || s == NP_BG_PLAIN) {
		show_background(false);
		return;
	}
	uint32_t tint = np_player_tint(dominant, style_appearance());
	if (s == NP_BG_GRADIENT) {
		np_look_t look;
		look_now(&look);
		int length = np_look_value(&look, NP_SET_GRAD_LENGTH);
		uint32_t bg = style_rgb(ROLE_BG), top = np_rgb_mix(bg, tint, np_look_value(&look, NP_SET_GRAD_STRENGTH));
		np_gradient(np.grad_px, W, H, top, bg, GRAD_TOP, length ? length : H);
	}
	else np_gradient(np.grad_px, W, H, tint, tint, 0, H);
	nighttint_buf(np.grad_px, W, W, H);
	show_background(true);
}

static uint16_t behind_cover(int x, int y, void *ud) {
	(void)ud;
	if (!np.grad_ok) return nighttint_px(style_rgb(ROLE_BG));
	x += COVER_X; /* (a cover part of the way off the page) */
	return np.grad_px[(size_t)(COVER_Y + y) * W + (x < 0 ? 0 : x >= W ? W - 1 : x)];
}

/* Rounds a cover-sized image's corners into what is behind each corner pixel. So it runs after paint_background. */
static void round_cover(uint16_t *px) {
	pxscale_round_565_over(px, COVER, KIT_R_COVER_L, behind_cover, NULL);
}

/* What the image draws, before its corners are rounded (round_cover, after paint_reflection): the cover as read,
 * tinted. */
static void tint_cover(void) {
	memcpy(np.cover_show, np.cover_px, (size_t)COVER * COVER * 2);
	nighttint_buf(np.cover_show, COVER, COVER, COVER);
	np.cover_gen++;
}

/* A rounded cover's corners as tint_cover left them, for round_cover over another background. */
static void square_cover(void) {
	enum { R = KIT_R_COVER_L };
	for (int c = 0; c < 4; c++) {
		size_t at = (size_t)(c & 2 ? COVER - R : 0) * COVER + (c & 1 ? COVER - R : 0);
		for (int y = 0; y < R; y++) memcpy(np.cover_show + at + (size_t)y * COVER, np.cover_px + at + (size_t)y * COVER, R * sizeof *np.cover_show);
		nighttint_buf(np.cover_show + at, COVER, R, R);
	}
}

/* The reflection that waited: from the cover tinted and not rounded yet, so that is made again, and rounded after. */
static void refl_flush(void) {
	if (!np.refl_due || np.deferring) return;
	if (np.cover_ok) tint_cover();
	paint_reflection();
	if (np.cover_ok) round_cover(np.cover_show);
}

static void set_y(void *var, int32_t v);

/* The morph's small covers, made at its first frame that shows one and kept from open to open: gone with the cover. */
static void mips_free(void) {
	np.morph_mips_ok = false;
	free(np.mip200);
	free(np.mip100);
	np.mip200 = np.mip100 = NULL;
}

/* The colour of a cover that is not the library's comes with the cover itself, after the track was bound without one.
 * True when the background is to be made from it now. */
static bool learn_colour(void) {
	if (np.dominant || !np.cover_key[0]) return false;
	np.dominant = thumbs_color(np.cover_key);
	return np.dominant != 0;
}

/* Copies the cover in and shows it (once per track, not per frame). */
static void load_cover(void) {
	np.cover_ok = false;
	np.lyr_fade = false; /* the background may be a new one */
	mips_free();
	if (np.cover_key[0] && np.cover_px && np.cover_show) np.cover_ok = thumbs_copy(np.cover_key, COVER, np.cover_px);
	if (learn_colour()) paint_background(np.dominant);
	if (np.cover_ok) {
		paint_blur_if_wanted(); /* from the cover as read */
		tint_cover();
	}
	paint_reflection(); /* from the tinted cover (or none) */
	if (np.cover_ok) round_cover(np.cover_show);
	show_image(np.cover_img, &np.cover_dsc, np.cover_ok);
	lv_obj_set_style_bg_opa(np.cover_box, np.cover_ok ? LV_OPA_TRANSP : LV_OPA_COVER, 0); /* the image is opaque and fills it */
	paint_lyrics(); /* their backdrop too, if they show */
	if (np.morphing) {
		np.morph_size = 0; /* force redraw with the cover that just arrived */
		set_y(&np, lv_obj_get_y(np.layer));
	}
}

/* Paints the background again (the appearance, the style or the night tint changed), and the cover over it from
 * cover_px, as the thumbnail cache may no longer hold the cover. */
static void repaint(void) {
	cover_finish();
	np.repaint_due = false;
	mips_free(); /* tinted as the cover was */
	look_now(&np.drawn);
	np.rough = np.bg_rough = false;
	if (np.cover_ok && np.grad_px && np.dominant && cover_style(bg_style())) { /* the cover's covers the whole page */
		np.painted = style_appearance();
		np.painted_warmth = nighttint_warmth();
		np.grad_ok = true;
	} else {
		paint_background(np.dominant);
	}
	if (np.cover_ok) {
		paint_blur_if_wanted();
		tint_cover();
	}
	paint_reflection();
	if (np.cover_ok) {
		round_cover(np.cover_show);
		show_image(np.cover_img, &np.cover_dsc, true);
	}
	np.lyr_fade = false;
	paint_lyrics();
}

/* The look has changed under Customise: what it changes of the page, painted again; a draft while a slider moves, then the
 * whole of it, over the draft's coarser background too. */
static void paint_change(bool draft) {
	static bool logged[2][2];
	uint32_t t0 = lv_tick_get();
	np_look_t now, was = np.drawn;
	look_now(&now);
	np_look_t bg = now; /* the look now, but with the background as painted: equal when only the reflection is new */
	bg.bg = was.bg;
	memcpy(bg.set, was.set, sizeof bg.set);
	bool page = np.bg_rough || !np_look_equal(&bg, &now);
	if (page && !draft) {
		repaint();
	} else {
		cover_finish();
		np.draft = draft;
		if (page) {
			if (np.cover_ok && np.grad_px && np.dominant && cover_style(now.bg)) paint_blur();
			else paint_background(np.dominant);
		}
		if (np.cover_ok) square_cover();
		paint_reflection();
		if (np.cover_ok) {
			round_cover(np.cover_show);
			if (page) show_image(np.cover_img, &np.cover_dsc, true); /* its corners */
		}
		np.draft = false;
		np.rough = draft;
		np.bg_rough = draft && page;
		np.drawn = now;
	}
	if (!logged[page][draft]) printf("nowplaying: %s %s in %u ms\n", page ? "page" : "reflection", draft ? "draft" : "paint", (unsigned)lv_tick_elaps(t0));
	logged[page][draft] = true;
}

static void on_preview(lv_timer_t *t) {
	lv_timer_pause(t);
	if (layer_shown()) paint_change(np.want_draft);
}

void nowplaying_preview(const np_look_t *l, bool draft) {
	if (!np.editing) return;
	np.look = *l;
	np.look_on = true;
	np.want_draft = draft;
	lv_timer_resume(np.preview); /* not reset: a run of changes must not put it off */
}

/* An appearance switch or a new night tint: the background is the new one's. An accent change also calls this:
 * nothing baked depends on the accent, so it returns. With the layer hidden it waits for show_layer: a repaint is 75 ms
 * on the R1, and the Night page's slider comes here at every step. */
static void theme_changed(void) {
	bool same = style_appearance() == np.painted && nighttint_warmth() == np.painted_warmth;
	np.repaint_due = !same && !layer_shown();
	if (!same && !np.repaint_due) repaint();
}

void nowplaying_background_changed(void) {
	if (np.layer) repaint();
	if (minibar_style_parse(prefs_get("ui.mini", NULL)) == MINIBAR_SAME) minibar_style_changed();
}

/* Reads the favourite state for the loaded path: a Spotify song's is its place in Liked Songs (no heart until the
 * liked songs are in; none for TIDAL's). A book or an episode hides the heart (its bookmark
 * button takes the spot); the state is still read, but nothing can fire on a hidden target. */
static void bind_heart(bool moved) {
	userdata_t *u = ui_userdata();
	library_t *lib = ui_library();
	if (!moved && np.fav_read && np.fav_choices == sheet_choices() && np.fav_lib == lib && np.fav_ud == u) return;
	np.fav_read = true;
	np.fav_choices = sheet_choices();
	np.fav_lib = lib;
	np.fav_ud = u;
	if (ui_is_stream(np.path)) {
		const ui_actions_t *a = ui_actions();
		ui_sp_like_t like = a && a->sp_liked ? a->sp_liked(np.path) : UI_SP_LIKE_NONE;
		np.fav_known = like != UI_SP_LIKE_NONE;
		np.fav_on = like == UI_SP_LIKE_YES;
	} else {
		np.fav_known = u && lib && library_rel(lib, np.path, np.fav_rel, sizeof np.fav_rel);
		np.fav_on = np.fav_known && userdata_is_favourite(u, np.fav_rel);
	}
	if (np.fav_known && !np.book) lv_obj_remove_flag(np.heart, LV_OBJ_FLAG_HIDDEN);
	else lv_obj_add_flag(np.heart, LV_OBJ_FLAG_HIDDEN);
}

void nowplaying_favourite(void) {
	if (!np.ready || !np.loaded || np.book) return;
	bind_heart(true); /* closed, the layer has not read it for this track */
	if (!np.fav_known) {
		ui_toast(tr("Not available"));
		return;
	}
	if (!toggle_heart()) return;
	if (ui_is_stream(np.path)) ui_toast(np.fav_on ? tr("Added to Liked Songs") : tr("Removed from Liked Songs"));
	else ui_toast(np.fav_on ? tr("Added to Favourites") : tr("Removed from Favourites"));
}

void nowplaying_favourites_changed(void) {
	np.fav_read = false;
}

void nowplaying_spotify_changed(void) {
	if (!np.ready || !np.bound || !ui_is_stream(np.bound_path)) return;
	np.fav_read = false;
	if (!layer_shown()) return; /* show_layer's bind reads it */
	bind_heart(false);
	paint_heart();
}

/* A book shows its own top line, chapter line, rings, bottom row and bookmark button (npbook) in place of the
 * source, the artist, shuffle, repeat, the heart and the Up next bar; music the reverse. An episode keeps music's
 * source and artist lines (the show, the date) and takes npbook's rings, bottom row (Up next in the Chapters bar's
 * place) and bookmark button. A station (live) shows "Live" in place of the seek bar and the times, and no shuffle or
 * repeat. */
static void show_kind(int kind, bool live) {
	lv_obj_t *lines[] = {np.from_label, np.src_label, np.from_target, np.artist};
	for (size_t i = 0; i < sizeof lines / sizeof lines[0]; i++) lv_obj_set_flag(lines[i], LV_OBJ_FLAG_HIDDEN, kind == NPBOOK_BOOK);
	lv_obj_t *music[] = {np.lines_target, np.shuffle_btn, np.repeat_btn, np.upnext_bar};
	for (size_t i = 0; i < sizeof music / sizeof music[0]; i++) lv_obj_set_flag(music[i], LV_OBJ_FLAG_HIDDEN, kind != NPBOOK_MUSIC);
	lv_obj_t *timed[] = {np.track, np.fill, np.knob, np.seek_zone, np.elapsed, np.total};
	for (size_t i = 0; i < sizeof timed / sizeof timed[0]; i++) lv_obj_set_flag(timed[i], LV_OBJ_FLAG_HIDDEN, live);
	if (live) {
		lv_obj_add_flag(np.shuffle_btn, LV_OBJ_FLAG_HIDDEN);
		lv_obj_add_flag(np.repeat_btn, LV_OBJ_FLAG_HIDDEN);
	}
	lv_obj_set_flag(np.live_label, LV_OBJ_FLAG_HIDDEN, !live);
	npbook_show(kind);
}

/* The episode's date ("12 Oct", the year when not this year), read once for each episode key. */
static const char *episode_date(void) {
	long long id;
	char end;
	if (sscanf(np.book_key, "pod:%lld%c", &id, &end) != 1) return "";
	if (np.date_id != id) {
		np.date_id = id;
		np.date[0] = '\0';
		ud_episode_t *e = malloc(sizeof *e); /* ~5 KB */
		userdata_t *u = ui_userdata();
		if (e && u && userdata_episode_get(u, id, e) && e->published)
			podhold_date(np.date, sizeof np.date, e->published, (int64_t)time(NULL));
		free(e);
	}
	return np.date;
}

/* A station without a logo: the radio icon on the accent where the cover goes; else the flat placeholder. */
static void show_radio_icon(bool on) {
	style_bg(np.cover_box, on ? ROLE_ACCENT_FILL : ROLE_PRESSED);
	lv_obj_set_flag(np.radio_icon, LV_OBJ_FLAG_HIDDEN, !on);
}

/* Binds everything the loaded track shows to the widgets. reread_heart reads the
 * favourite again even for the same track: a list row may have toggled it while closed. */
static void bind(bool reread_heart) {
	bool changed = !np.bound || strcmp(np.bound_path, np.path) != 0;
	lib_track_t t;
	bool in_lib = false;
	library_t *lib = ui_library();
	if (changed || np.dirty) in_lib = ui_track_meta_art(np.path, &t); /* the library or Spotify */

	if (changed || np.dirty) {
		lib_book_t bk; /* a book is titled by its own title, not its file's */
		bool is_bk = np.book && lib && library_book_by_key(lib, np.book_key, &bk);
		char shown_title[sizeof bk.title];
		const char *title = is_bk ? fmt_book_title(bk.title, shown_title, sizeof shown_title) : in_lib ? t.title : base_name(np.path);
		if (strcmp(np.title_text, title) != 0) {
			snprintf(np.title_text, sizeof np.title_text, "%s", title);
			lv_label_set_text(np.title, title);
			title_roll(true); /* a new title scrolls from its start, not from where the last one was */
		}
		np.live = ui_is_station(np.path);
		show_kind(np.episode ? NPBOOK_EPISODE : np.book ? NPBOOK_BOOK : NPBOOK_MUSIC, np.live);
		char shown_artist[256];
		snprintf(np.artist_text, sizeof np.artist_text, "%s", np.episode ? episode_date() :
			ui_station_line(np.path, in_lib ? fmt_shown_name(t.artist, shown_artist, sizeof shown_artist) : "", NULL));
		set_text(np.artist, np.artist_text); /* a station's: "Connecting…" meanwhile */
		paint_source();
		const char *key = in_lib ? t.cover : "";
		uint32_t dominant = in_lib ? t.color : 0;
		bool key_changed = !np.bound || strcmp(np.cover_key, key) != 0;
		if (!dominant && key[0] && !key_changed) dominant = np.dominant; /* learned (learn_colour), and forgotten since */
		bool grad_changed = !np.bound || dominant != np.dominant;
		bool hold = coverslide_busy(); /* cover_settle draws them */
		if (hold && (changed || key_changed || grad_changed)) settle_cancel();
		if (grad_changed) {
			np.dominant = dominant;
			if (hold) np.bg_due = true;
			else paint_background(dominant);
		}
		snprintf(np.cover_key, sizeof np.cover_key, "%s", key);
		if (!hold) show_radio_icon(np.live && !key[0]);
		if (key_changed || grad_changed || !np.cover_ok) { /* a new gradient: new corners */
			if (hold) np.art_due = true;
			else if (np.cover_later && key[0]) np.cover_ok = false; /* prep's next step, else show_layer's bind */
			else load_cover();
		}
		char fmt[48];
		if (np.codec[0]) snprintf(fmt, sizeof fmt, "%s", np.codec); /* spec 6: the badge reads the codec */
		else if (np.badge[0]) snprintf(fmt, sizeof fmt, "%s", np.badge);
		else np_format_label(fmt, sizeof fmt, in_lib ? t.format : "", np.rate, np.bits, np.dsd, np.dop);
		char shown[48];
		np_badge_text(shown, sizeof shown, fmt); /* "16/44.1": Info names the codec */
		/* A stream's logo says the service: its name alone ("Spotify", no rate yet) is not repeated. */
		logo_t logo = service_logo(np.path);
		if (logo.glyph && !np.codec[0] && !strchr(np.badge, ' ')) shown[0] = '\0';
		place_badge(shown, logo);
		snprintf(np.bound_path, sizeof np.bound_path, "%s", np.path);
		np.bound = true;
		bind_heart(changed);
		np.dirty = false;
	} else if (reread_heart) {
		bind_heart(false);
	}
	if (!np.cover_ok && np.cover_key[0]) { /* a cover that came in while closed */
		if (coverslide_busy()) np.art_due = true;
		else load_cover();
	}
	np.last_fill = -1;
	if (!np.seeking) show_progress(np.pos_ms);
	paint_controls();
	settle_kick();  /* begin building the next track's background and reflection while the cover glides */
	cover_settle(); /* the track a landed cover waited for */
}

/* ---- the cover under a sideways swipe --------------------------------------- */

/* The reflection goes as the cover leaves it, and comes back under the one that settles. */
#define REFL_GONE 120 /* px of the cover's way */
#define REFL_IN_MS 200
#define SETTLE_GLIDE_US 5000 /* per-frame slice budget while the cover or lines glide (16.3 ms refresh) */
#define SETTLE_IDLE_US  5000 /* per-slice budget after landing, yielding to touch between slices */
#define SETTLE_HOLD_BAND 10  /* small-image rows per hold step (bright covers search lum on every pixel) */
#define SETTLE_UPSCALE_BAND 80
#define SETTLE_GRAD_BAND 160

static struct {
	enum { ST_IDLE, ST_INIT, ST_PLANES, ST_HOLD, ST_UPSCALE, ST_GRAD, ST_REFL_PREP, ST_REFL, ST_READY } phase;
	bool waiting_art;  /* thumb was not cached yet during the glide; art_ready or landing resumes */
	bool bg_replace;   /* commit replaces the page background (new buffer or plain) */
	bool bg_ok;        /* bg holds a newly built background to swap into np.grad_px */
	bool cover_ok;     /* np.cover_px holds the new cover */
	bool refl_ok;      /* np.refl_px holds the new reflection */
	uint16_t *bg;      /* staging 480x800 background, swapped into np.grad_px on commit */
	uint16_t *cover_tinted; /* non-NULL only when nighttint is active during reflection build */
	appearance_t app;
	int warmth;
	np_look_t look;
	/* Cover-style blur/duotone/mesh state. */
	backdrop_planes_t planes;
	backdrop_small_t small;
	backdrop_finish_t fin;
	int sh, keep, grey_floor;
	uint16_t toward;
	double lo, hi;
	int part;
	/* Gradient / flat colour state. */
	uint32_t top, bottom;
	int gy0, gy1;
	/* Reflection state. */
	backdrop_refl_t refl;
	int refl_x, refl_y, refl_w, refl_h;
} st;

static uint64_t settle_now_us(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)(ts.tv_nsec / 1000);
}

static void settle_reset(void) {
	if (np.settle_timer) lv_timer_pause(np.settle_timer);
	backdrop_refl_end(&st.refl);
	free(st.bg);
	free(st.cover_tinted);
	memset(&st, 0, sizeof st);
}

static void settle_cancel(void) {
	if (st.phase == ST_IDLE) return;
	settle_reset();
}

static void refl_opa(void *var, int32_t v) {
	(void)var;
	if (lv_obj_get_style_image_opa(np.refl_img, 0) != (lv_opa_t)v) lv_obj_set_style_image_opa(np.refl_img, (lv_opa_t)v, 0);
}

static void cover_moved(int32_t dist) {
	if (!np.refl_ok) return;
	lv_anim_delete(&np.refl_img, refl_opa);
	if (dist > 0 || lv_obj_get_style_image_opa(np.refl_img, 0) == LV_OPA_COVER) {
		refl_opa(NULL, dist >= REFL_GONE ? LV_OPA_TRANSP : LV_OPA_COVER - dist * LV_OPA_COVER / REFL_GONE);
		return;
	}
	lv_anim_t a;
	lv_anim_init(&a);
	lv_anim_set_var(&a, &np.refl_img);
	lv_anim_set_exec_cb(&a, refl_opa);
	lv_anim_set_values(&a, lv_obj_get_style_image_opa(np.refl_img, 0), LV_OPA_COVER);
	lv_anim_set_duration(&a, REFL_IN_MS);
	lv_anim_start(&a);
}

/* Swaps the prebuilt background, cover corners and reflection in one frame so they always match. */
static void settle_commit(void) {
	np.bg_due = np.art_due = false;
	np.want[0] = '\0';
	lv_timer_pause(np.want_timer);
	if (st.bg_replace) {
		np.painted = st.app;
		np.painted_warmth = st.warmth;
		if (st.bg_ok && st.bg) {
			free(np.grad_px);
			np.grad_px = st.bg;
			st.bg = NULL;
			np.grad_dsc.data = (const uint8_t *)np.grad_px;
			show_background(true);
		} else {
			show_background(false);
		}
	}
	np.cover_ok = st.cover_ok;
	np.lyr_fade = false;
	mips_free();
	if (np.cover_ok) {
		if (st.cover_tinted) {
			memcpy(np.cover_show, st.cover_tinted, (size_t)COVER * COVER * 2);
			np.cover_gen++;
		} else {
			tint_cover();
		}
		round_cover(np.cover_show);
	}
	show_radio_icon(np.live && !np.cover_key[0]);
	show_image(np.cover_img, &np.cover_dsc, np.cover_ok);
	lv_obj_set_style_bg_opa(np.cover_box, np.cover_ok ? LV_OPA_TRANSP : LV_OPA_COVER, 0);
	if (st.refl_ok && np.refl_px) {
		init_dsc(&np.refl_dsc, np.refl_px, st.refl_w, st.refl_h);
		lv_obj_set_pos(np.refl_img, st.refl_x, st.refl_y);
		refl_opa(NULL, LV_OPA_TRANSP);
		np.refl_ok = true;
		refl_visible();
	} else {
		if (!st.look.reflection || !np.cover_ok) {
			free(np.refl_px);
			np.refl_px = NULL;
		}
		np.refl_ok = false;
		refl_visible();
	}
	np.drawn = st.look;
	np.rough = np.bg_rough = false;
	settle_reset();
	coverslide_rest(false);
	paint_lyrics();
}

/* One bounded step of the off-screen settle build. Returns false when paused (waiting for art or reflection fade). */
static bool settle_step(bool moving) {
	switch (st.phase) {
	case ST_INIT: {
		st.app = style_appearance();
		st.warmth = nighttint_warmth();
		look_now(&st.look);
		st.cover_ok = false;
		if (np.cover_key[0] && np.cover_px && np.cover_show) {
			st.cover_ok = thumbs_copy(np.cover_key, COVER, np.cover_px);
			if (!st.cover_ok && moving) {
				st.waiting_art = true; /* retry when art_ready arrives or the cover lands */
				return false;
			}
		}
		if (learn_colour()) np.bg_due = true;
		bool cov_style = cover_style(st.look.bg);
		st.bg_replace = np.bg_due || (st.cover_ok && cov_style);
		st.bg_ok = false;
		if (!st.bg_replace || st.look.bg == NP_BG_PLAIN || np.dominant == 0) {
			st.phase = ST_REFL_PREP;
			return true;
		}
		st.bg = malloc((size_t)W * H * sizeof *st.bg);
		if (!st.bg) {
			st.phase = ST_REFL_PREP;
			return true;
		}
		if (st.cover_ok && cov_style) {
			backdrop_tune_t tune;
			backdrop_kind_t kind;
			int strength = np_look_tune(&st.look, &kind, &tune);
			np_player_lum(st.app, &st.lo, &st.hi);
			st.grey_floor = (int)(np_player_grey_lum(st.app) * 10000);
			st.keep = np_player_keep(strength, st.app);
			st.toward = lv_color_to_u16(lv_color_hex(style_rgb(ROLE_BG)));
			memset(&st.fin, 0, sizeof st.fin);
			nighttint_scales(st.fin.scale);
			st.sh = backdrop_planes_begin(&st.planes, np.cover_px, COVER, backdrop_page_sh(H), kind, &tune);
			st.part = 0;
			st.phase = ST_PLANES;
		} else {
			uint32_t tint = np_player_tint(np.dominant, st.app);
			if (st.look.bg == NP_BG_GRADIENT) {
				int length = np_look_value(&st.look, NP_SET_GRAD_LENGTH);
				uint32_t bg = style_rgb(ROLE_BG);
				st.top = np_rgb_mix(bg, tint, np_look_value(&st.look, NP_SET_GRAD_STRENGTH));
				st.bottom = bg;
				st.gy0 = GRAD_TOP;
				st.gy1 = length ? length : H;
			} else {
				st.top = st.bottom = tint;
				st.gy0 = 0;
				st.gy1 = H;
			}
			st.part = 0;
			st.phase = ST_GRAD;
		}
		return true;
	}
	case ST_PLANES:
		if (backdrop_planes_step(&st.planes, st.small.c)) {
			st.phase = ST_HOLD;
			st.part = 0;
		}
		return true;
	case ST_HOLD: {
		int y0 = st.part, y1 = y0 + SETTLE_HOLD_BAND;
		if (y1 > st.sh) y1 = st.sh;
		backdrop_page_hold_grey(&st.small, y0, y1, st.keep, st.toward, st.lo, st.hi, st.grey_floor);
		st.part = y1;
		if (st.part >= st.sh) {
			st.phase = ST_UPSCALE;
			st.part = 0;
		}
		return true;
	}
	case ST_UPSCALE: {
		int y = st.part, rows = H - y < SETTLE_UPSCALE_BAND ? H - y : SETTLE_UPSCALE_BAND;
		backdrop_upscale_finish(&st.small, st.sh, st.bg, H, y, rows, &st.fin);
		st.part = y + rows;
		if (st.part >= H) {
			st.bg_ok = true;
			st.phase = ST_REFL_PREP;
		}
		return true;
	}
	case ST_GRAD: {
		int y = st.part, rows = H - y < SETTLE_GRAD_BAND ? H - y : SETTLE_GRAD_BAND;
		np_gradient_rows(st.bg, W, H, y, rows, st.top, st.bottom, st.gy0, st.gy1);
		nighttint_buf(st.bg + (size_t)y * W, W, W, rows);
		st.part = y + rows;
		if (st.part >= H) {
			st.bg_ok = true;
			st.phase = ST_REFL_PREP;
		}
		return true;
	}
	case ST_REFL_PREP: {
		bool want = st.look.reflection && st.cover_ok;
		st.refl_ok = false;
		if (!want) {
			st.phase = ST_READY;
			return true;
		}
		/* np.refl_px is reused directly: only write it once the old reflection has faded out of view. */
		if (np.refl_ok && !lv_obj_has_flag(np.refl_img, LV_OBJ_FLAG_HIDDEN) &&
		    lv_obj_get_style_image_opa(np.refl_img, 0) > LV_OPA_TRANSP)
			return false;
		np.refl_ok = false;
		refl_visible();
		if (!np.refl_px) np.refl_px = malloc((size_t)W * FLOOR_H * 2);
		if (!np.refl_px) {
			st.phase = ST_READY;
			return true;
		}
		const uint16_t *cover_src = np.cover_px;
		if (st.warmth > 0) {
			st.cover_tinted = malloc((size_t)COVER * COVER * 2);
			if (st.cover_tinted) {
				memcpy(st.cover_tinted, np.cover_px, (size_t)COVER * COVER * 2);
				nighttint_buf(st.cover_tinted, COVER, COVER, COVER);
				cover_src = st.cover_tinted;
			}
		}
		const int sx = st.look.floor ? 0 : REFL_X, sy = st.look.floor ? FLOOR_Y : REFL_Y;
		const int sw = st.look.floor ? W : REFL_W, sh = H - sy;
		st.refl_x = sx;
		st.refl_y = sy;
		st.refl_w = sw;
		st.refl_h = sh;
		const uint16_t *bg_src = st.bg_replace ? (st.bg_ok ? st.bg : NULL) : (np.grad_ok ? np.grad_px : NULL);
		uint16_t bg_px = nighttint_px(style_rgb(ROLE_BG));
		for (int y = 0; y < sh; y++) {
			uint16_t *d = np.refl_px + (size_t)y * (size_t)sw;
			if (bg_src) memcpy(d, bg_src + (size_t)(sy + y) * W + sx, (size_t)sw * sizeof *d);
			else
				for (int x = 0; x < sw; x++) d[x] = bg_px;
		}
		int rows = (sh * st.look.reach + 50) / 100, peak = st.look.strength * 256 / 100;
		if (!backdrop_refl_begin(&st.refl, st.look.floor, cover_src, COVER, KIT_R_COVER_L, np.refl_px, sw, sh, rows, peak,
			    st.look.fade)) {
			st.phase = ST_READY;
			return true;
		}
		st.phase = ST_REFL;
		return true;
	}
	case ST_REFL:
		if (backdrop_refl_step(&st.refl)) {
			backdrop_refl_end(&st.refl);
			st.refl_ok = true;
			st.phase = ST_READY;
		}
		return true;
	default:
		return false;
	}
}

static void on_settle_tick(lv_timer_t *t) {
	(void)t;
	if (!coverslide_busy() || st.phase == ST_IDLE || st.waiting_art) {
		lv_timer_pause(np.settle_timer);
		return;
	}
	if (np.touching) return; /* yield immediately to a press or drag */
	bool moving = coverslide_moving();
	lv_timer_set_period(np.settle_timer, moving ? 12 : 1);
	uint64_t t0 = settle_now_us(), budget = moving ? SETTLE_GLIDE_US : SETTLE_IDLE_US;
	do {
		if (!settle_step(moving)) break;
	} while (st.phase != ST_READY && settle_now_us() - t0 < budget);
	if (st.waiting_art) lv_timer_pause(np.settle_timer);
	else if (st.phase == ST_READY) {
		lv_timer_pause(np.settle_timer);
		if (!moving && (!np.want[0] || strcmp(np.want, np.path) == 0)) settle_commit();
	}
}

/* Starts building the next track's background and reflection off-screen as soon as the track event arrives during a
 * glide, so they are ready (or nearly ready) by the time the cover lands. */
static void settle_kick(void) {
	if (!coverslide_busy() || st.phase != ST_IDLE) return;
	if (!np.bg_due && !np.art_due) return;
	if (np.want[0] && strcmp(np.want, np.path) != 0) return;
	st.phase = ST_INIT;
	bool moving = coverslide_moving();
	lv_timer_set_period(np.settle_timer, moving ? 12 : 1);
	lv_timer_reset(np.settle_timer); /* skip the track-event frame itself during a glide */
	lv_timer_resume(np.settle_timer);
	if (!moving) lv_timer_ready(np.settle_timer);
}

/* Everything in its place at once, with what waited: the loaded track's background and cover. */
static void cover_finish(void) {
	if (!coverslide_busy()) return;
	if (st.phase == ST_READY && (!np.want[0] || strcmp(np.want, np.path) == 0)) {
		settle_commit();
		return;
	}
	settle_cancel();
	bool bg = np.bg_due, art = np.art_due || bg;
	np.bg_due = np.art_due = false;
	np.want[0] = '\0';
	lv_timer_pause(np.want_timer);
	coverslide_rest(!art);
	if (bg && !(art && cover_style(bg_style()) && np.cover_key[0] && np.dominant != 0)) paint_background(np.dominant);
	if (art) {
		show_radio_icon(np.live && !np.cover_key[0]);
		if (bg && cover_style(bg_style()) && np.cover_key[0] && np.dominant != 0) {
			np.painted = style_appearance();
			np.painted_warmth = nighttint_warmth();
			np.grad_ok = true; /* paint_blur_if_wanted paints grad_px if the cover loads; else fallback below */
			load_cover();
			if (!np.cover_ok) paint_background(np.dominant);
		} else {
			load_cover();
		}
	}
}

/* Once the cover has landed and the track it stands for is the one loaded: whichever is last calls this. */
static void cover_settle(void) {
	if (!coverslide_busy() || coverslide_moving()) return;
	if (np.want[0] && strcmp(np.want, np.path) != 0) {
		if (lv_timer_get_paused(np.want_timer)) {
			lv_timer_reset(np.want_timer);
			lv_timer_resume(np.want_timer);
		}
		return;
	}
	if (!np.bg_due && !np.art_due) {
		cover_finish();
		return;
	}
	if (st.phase == ST_READY) {
		settle_commit();
		return;
	}
	if (st.phase == ST_IDLE) settle_kick();
	st.waiting_art = false;
	lv_timer_set_period(np.settle_timer, 1);
	lv_timer_resume(np.settle_timer);
	lv_timer_ready(np.settle_timer);
}

static void on_want_late(lv_timer_t *t) {
	lv_timer_pause(t);
	if (!coverslide_moving()) cover_finish(); /* (else the swipe's own end asks again) */
}

/* A press that may become a swipe: the covers either side, asked of the loader now, so they are there when it locks. */
static void near_look(void) {
	const ui_actions_t *a = ui_actions();
	for (int on = 0; on < 2; on++) {
		coverslide_next_t *n = &np.near[on];
		memset(n, 0, sizeof *n);
		np.near_pos[on] = SIZE_MAX;
		if (!a || np.ended) continue;
		bool pending = np.want[0] != '\0';
		if (np.book && !np.episode) { /* its chapters, all under one cover */
			if (on && np.chapter + 1 >= np.chapters) continue;
			np.near_pos[on] = 0;
			snprintf(n->key, sizeof n->key, "%s", np.cover_key);
		} else {
			if (!a->queue_count || !a->queue_current || !a->queue_path) continue;
			size_t pos = np_skip_to(pending ? np.want_pos : a->queue_current(), a->queue_count(), np.repeat, on ? 1 : -1, np.live);
			const char *path = pos == SIZE_MAX ? NULL : a->queue_path(pos);
			if (!path) continue;
			np.near_pos[on] = pos;
			lib_track_t t;
			if (ui_track_meta_art(path, &t)) snprintf(n->key, sizeof n->key, "%s", t.cover);
			n->station = ui_is_station(path);
		}
		if (!pending && !np.art_due && np.cover_ok && strcmp(n->key, np.cover_key) == 0) n->raw = np.cover_px;
		else thumbs_prefetch(n->key, COVER);
	}
}

/* The swipe locked. Over the lyrics there is no cover to go with it. */
static void cover_begin(int dir) {
	if (np.skip_still || lyrics_on()) {
		cover_finish();
		return;
	}
	settle_cancel();
	int on = dir < 0;
	if (coverslide_begin(dir, np.near_pos[on] == SIZE_MAX ? NULL : &np.near[on])) np.art_due = true;
}

/* Let go of, and skipped or not. */
static void cover_release(bool skip, int dir) {
	if (!coverslide_moving()) return;
	int on = dir < 0;
	if (skip && np.near_pos[on] != SIZE_MAX) {
		const ui_actions_t *a = ui_actions();
		const char *path = np.book && !np.episode ? NULL : a->queue_path(np.near_pos[on]);
		snprintf(np.want, sizeof np.want, "%s", path ? path : "");
		np.want_pos = np.near_pos[on];
		lv_timer_pause(np.want_timer); /* from when it lands */
	}
	coverslide_release(skip);
}

/* ---- made ready while hidden ----------------------------------------------- */

/* A track that comes while the layer is hidden is bound once the UI has been still for PREP_STILL_MS, in steps with a
 * poll between them (uiidle): the text and the background; the cover (its blur, reflection and corners: the bulk, a
 * hundred ms and more on the R1); then whether it has lyrics. The open, a pull-up's first frame, then finds it done;
 * a step not reached by then show_layer does, as it always did. Not in the dark: the wake asks again. */
#define PREP_STILL_MS 300
#define PREP_STEP_MS 100 /* between steps: the UI has been still since the first, unless a finger or a slide says not */

static enum { PREP_NONE, PREP_BIND, PREP_COVER, PREP_LYRICS } prep_step;

static void prep(void *ud) {
	(void)ud;
	if (!np.ready || !np.loaded || layer_shown()) {
		prep_step = PREP_NONE; /* show_layer bound it, or nothing is loaded */
		return;
	}
	if (np.dark) return; /* nowplaying_screen asks again at the wake */
	uint32_t t0 = lv_tick_get();
	const char *step = "";
	switch (prep_step) {
	case PREP_BIND:
		step = "bind";
		np.cover_later = true;
		bind(false);
		np.cover_later = false;
		prep_step = PREP_COVER;
		break;
	case PREP_COVER:
		step = "cover";
		if (np.repaint_due) repaint(); /* the theme changed while hidden: the background (and a cover in) again */
		if (!np.cover_ok && np.cover_key[0]) load_cover();
		prep_step = PREP_LYRICS;
		break;
	case PREP_LYRICS:
		step = "lyrics";
		if (strcmp(np.lyr_path, np.path) != 0) lyrics_load();
		prep_step = PREP_NONE;
		break;
	default: return;
	}
	printf("nowplaying: prepared %s in %u ms (cover %d)\n", step, (unsigned)lv_tick_elaps(t0), np.cover_ok);
	fflush(stdout);
	if (prep_step != PREP_NONE) uiidle_when_still(prep, NULL, PREP_STEP_MS, 0);
}

/* Afresh at each track: a run of skips binds only the one that stays. */
static void prep_start(void) {
	prep_step = PREP_BIND;
	uiidle_cancel(prep, NULL);
	uiidle_when_still(prep, NULL, PREP_STILL_MS, 0);
}

static void prep_stop(void) {
	prep_step = PREP_NONE;
	uiidle_cancel(prep, NULL);
}

void nowplaying_update(const ui_np_t *n) {
	if (!np.ready) return;
	if (!n->path || !*n->path) {
		/* The queue ended: an open layer keeps the last track, stopped. */
		np.playing = false;
		title_roll(false); /* still, at its start */
		lyrics_feed(); /* the lines stop where it stopped */
		if (np.open && np.loaded) {
			np.ended = true;
			cover_finish();
			paint_controls();
		} else {
			np.loaded = false;
			npset_page_changed();
		}
		queue_page_current_changed(); /* no row plays now */
		return;
	}
	bool moved = strcmp(np.path, n->path) != 0;
	if (moved) {
		np.pos_ms = 0;
		np.pos_at = lv_tick_get();
		np.seeking = np.seek_held = false;
		knob_held(false);
		np.dirty = true;
	}
	snprintf(np.path, sizeof np.path, "%s", n->path);
	snprintf(np.source, sizeof np.source, "%s", n->source ? n->source : "");
	snprintf(np.origin, sizeof np.origin, "%s", n->origin ? n->origin : "");
	np.book = n->book && *n->book;
	snprintf(np.book_key, sizeof np.book_key, "%s", np.book ? n->book : "");
	np.episode = np.book && strncmp(np.book_key, "pod:", 4) == 0;
	np.chapter = np.book ? n->chapter : 0;
	np.chapters = np.book ? n->chapters : 0;
	/* A book's seek bar spans its chapter, which starts at the chapter's file_ms in the file; an episode's, music's,
	 * its file. */
	const ui_actions_t *a = ui_actions();
	ui_chapter_t c;
	np.span = np.book && !np.episode && n->chapters && a && a->book_chapter_get && a->book_chapter_get(n->chapter, &c);
	if (np.span) {
		np.span_start = c.file_ms;
		np.span_ms = n->chapter_dur_ms;
		if (!np.seeking) { /* the place heard, as of this update */
			np.pos_ms = c.file_ms + n->chapter_ms;
			np.pos_at = lv_tick_get();
		}
	}
	if (np.book) npbook_update(n); /* the speed and the timer (a book's chapter and time left) */
	if (np.book && !np.episode) {
		chapters_page_now(n->chapter); /* the highlight follows the chapter */
		queue_page_close();            /* a book's bar is the Chapters sheet's */
	} else {
		chapters_page_close(); /* music or an episode now: its bar is the Queue's */
	}
	bool was_playing = np.playing;
	np.playing = n->playing;
	np.shuffle = n->shuffle;
	np.repeat = n->repeat;
	np.duration_ms = n->duration_ms;
	np.rate = n->rate;
	np.bits = n->bits;
	np.factor = n->factor;
	np.bit_perfect = n->bit_perfect;
	np.depth_bits = n->depth_bits;
	np.gain_db = n->gain_db;
	np.dsd = n->dsd;
	np.dop = n->dop;
	snprintf(np.codec, sizeof np.codec, "%s", n->codec ? n->codec : "");
	snprintf(np.badge, sizeof np.badge, "%s", n->badge ? n->badge : "");
	bool first = !np.loaded;
	np.loaded = true;
	if (first) { /* their Customise rows */
		npset_page_changed();
		lockset_page_changed();
	}
	np.ended = false;
	np.dirty = true; /* the format and duration may have come with this call */
	bool shown = layer_shown(); /* (a pull-up's layer is bound at its start, and opens only at the release) */
	if (shown) bind(false);
	if (shown && np.playing != was_playing) title_roll(false); /* paused: still at its start; playing: it goes */
	if (shown && moved) lyrics_track_changed();
	else lyrics_feed(); /* the play state */
	if (!shown && moved) prep_start();
	if (np.open_soon && lv_tick_elaps(np.open_soon_at) >= OPEN_SOON_MS) np.open_soon = false;
	/* A new play shows a track, or a queue label, other than the ones the ask found. */
	if (np.open_soon && (!np.open_soon_loaded || strcmp(n->path, np.open_soon_old) != 0 ||
						 strcmp(n->source ? n->source : "", np.open_soon_src) != 0)) {
		np.open_soon = false;
		if (nav_current_id() == np.open_soon_scr && !sheet_is_open() && !cpanel_is_open()) nowplaying_open();
	}
	queue_page_current_changed(); /* the highlight (and the accent) follow the track */
}

int nowplaying_repeat(void) {
	return np.repeat;
}

void nowplaying_position(uint64_t ms) {
	if (!np.ready) return;
	np.pos_ms = ms;
	np.pos_at = lv_tick_get();
	if (np.open && !np.seeking && !sheetpage_covering()) show_progress(ms);
	lyrics_feed();
}

void nowplaying_played_out(void) {
	if (!np.ready || !np.loaded || !np.duration_ms) return;
	np.pos_ms = np.duration_ms;
	np.pos_at = lv_tick_get();
	if (np.open && !np.seeking && !sheetpage_covering()) show_progress(np.duration_ms);
	lyrics_feed();
}

void nowplaying_art_ready(void) {
	if (!np.ready) return;
	sheetpage_art_ready(); /* the sheets' 64 px cover may come in apart from the 400 px one */
	queue_page_art_ready();
	coverslide_art_ready();
	if (st.waiting_art) {
		st.waiting_art = false;
		lv_timer_resume(np.settle_timer);
		lv_timer_ready(np.settle_timer);
	}
	if (coverslide_busy()) return; /* settling loads the page's */
	if (np.cover_ok || !np.cover_key[0]) return;
	/* Shown, not only open: during a pull-up from the mini player the layer is drawn (and bound)
	 * before the release opens it, and a cover loaded meanwhile would otherwise never be drawn. */
	if (!lv_obj_has_flag(np.layer, LV_OBJ_FLAG_HIDDEN)) {
		load_cover();
		return;
	}
	/* Hidden: the cover prep's step asked for may have come in (a new track's is seldom in the cache at once). Its own
	 * step, once the UI is still; a thumbnail for a list scrolling only keeps it waiting. */
	if (prep_step != PREP_BIND && np.bound && strcmp(np.bound_path, np.path) == 0) {
		prep_step = PREP_COVER;
		uiidle_when_still(prep, NULL, PREP_STEP_MS, 0);
	}
}

void nowplaying_radio_changed(void) {
	if (!np.ready || !np.loaded || !np.live || !layer_shown()) return;
	np.dirty = true; /* the line under the title and the play button */
	bind(false);
}

void nowplaying_screen(bool on) {
	if (!np.ready) return;
	np.dark = !on;
	if (np.dark) cover_finish();
	title_roll(false);
	/* A track that came in the dark is read now; else the view's clock stops in the dark, and at the wake the line
	 * is where the clock is, at once. */
	if (on && np.loaded && layer_shown() && strcmp(np.lyr_path, np.path) != 0) lyrics_load();
	else paint_lyrics();
	if (on && prep_step != PREP_NONE) uiidle_when_still(prep, NULL, PREP_STILL_MS, 0); /* what the dark held off */
}

void nowplaying_queue_changed(void) {
	if (np.ready && np.open) paint_upnext();
	queue_page_changed();
}

/* ---- open, close, the pull-down -------------------------------------------- */

static bool touch_override(bool pressed, int32_t x, int32_t y, uint32_t now);
static void lock_touch(void);

static int32_t closed_y(void) {
	return minibar_shown() ? KIT_MINI_Y : H;
}

static void set_corner_radius(int32_t r) {
	if (r == np.corner_radius) return;
	np.corner_radius = r;
	lv_obj_set_style_radius(np.grad_flat, r, 0);
	if (np.grad_ok) sync_grad_split();
	sheetpage_set_radius(r);
}

static void cache_morph_prefs(void) {
	np.morph_mode = nowplaying_morph_parse(prefs_get("ui.mini_morph", NULL));
	np.mini_same = minibar_style_parse(prefs_get("ui.mini", NULL)) == MINIBAR_SAME;
}

np_morph_t nowplaying_morph_parse(const char *s) {
	if (s && (strcmp(s, "morph") == 0 || strcmp(s, "compact") == 0)) return NP_MORPH_COMPACT;
	if (s && strcmp(s, "full") == 0) return NP_MORPH_FULL;
	if (s && strcmp(s, "slide") == 0) return NP_MORPH_SLIDE;
	return NP_MORPH_ZOOM;
}

const char *nowplaying_morph_name(np_morph_t m) {
	static const char *const names[NP_MORPH_COUNT] = {"zoom", "morph", "full", "slide"};
	return m >= 0 && m < NP_MORPH_COUNT ? names[m] : names[0];
}

const char *nowplaying_morph_label(np_morph_t m) {
	static const char *const labels[NP_MORPH_COUNT] = {TR_MARK("Subtle zoom"), TR_MARK("Quick expand"), TR_MARK("Full expand"), TR_MARK("Simple slide")};
	return m >= 0 && m < NP_MORPH_COUNT ? labels[m] : labels[0];
}

/* The header's opacity as np.header_opa says; Customise's own is in its place. */
static void apply_header_opa(void) {
	lv_opa_t hdr_opa = np.header_opa;
	if (np.edit) {
		lv_obj_set_style_opa(np.edit_head, hdr_opa, 0);
		hdr_opa = LV_OPA_TRANSP;
	}
	lv_obj_set_style_opa(np.down_icon, hdr_opa, 0);
	lv_obj_set_style_opa(np.from_label, hdr_opa, 0);
	lv_obj_set_style_opa(np.src_label, hdr_opa, 0);
	lv_obj_set_style_opa(np.format, hdr_opa, 0);
	lv_obj_set_style_opa(np.format_logo, hdr_opa, 0);
	npbook_set_header_opa(hdr_opa);
}

static void set_header_opa(lv_opa_t hdr_opa) {
	if (hdr_opa == np.header_opa) return;
	np.header_opa = hdr_opa;
	apply_header_opa();
}

/* The rest's as np.body_opa says; none of what is from the transport down while Customise's panel is in its place. */
static void apply_body_opa(void) {
	lv_opa_t opa = np.body_opa;
	lv_obj_set_style_opa(np.title, opa, 0);
	lv_obj_set_style_opa(np.artist, opa, 0);
	lv_obj_set_style_opa(np.track, opa, 0);
	lv_obj_set_style_opa(np.fill, opa, 0);
	lv_obj_set_style_opa(np.knob, opa, 0);
	lv_obj_set_style_opa(np.fav_icon, opa, 0);
	lv_obj_set_style_opa(np.elapsed, opa, 0);
	lv_obj_set_style_opa(np.total, opa, 0);
	lv_obj_set_style_opa(np.live_label, opa, 0);
	if (np.edit) opa = LV_OPA_TRANSP;
	npbook_set_rings_opa(np.edit ? LV_OPA_TRANSP : LV_OPA_COVER);
	lv_obj_set_style_opa(np.shuffle_label, opa, 0);
	lv_obj_set_style_opa(np.prev_label, opa, 0);
	playicon_set_opa(&np.play_icon, opa);
	lv_obj_set_style_bg_opa(np.play, opa, 0);
	lv_obj_set_style_opa(np.next_label, opa, 0);
	lv_obj_set_style_opa(np.repeat_label, opa, 0);
	lv_obj_set_style_bg_opa(np.upnext_bar, (lv_opa_t)(23 * opa / 255), 0);
	lv_obj_set_style_opa(np.upnext_hdr, opa, 0);
	lv_obj_set_style_opa(np.upnext_text, opa, 0);
	lv_obj_set_style_opa(np.upnext_icon, opa, 0);
	lv_obj_set_style_opa(np.upnext_logo, opa, 0);
}

static void set_body_opa(lv_opa_t opa) {
	if (opa == np.body_opa) return;
	np.body_opa = opa;
	apply_body_opa();
}

/* Customise is over, and out of sight: the page as it was. */
static void edit_gone(void) {
	if (!np.edit || np.editing) return;
	lv_obj_delete(np.edit);
	np.edit = np.edit_head = NULL;
	apply_header_opa();
	apply_body_opa();
}

/* The layer begins to close under Customise: its panel goes with it, and the page is the saved look's from here (a draft
 * of it, which the slide does not wait long for; the next showing paints it whole). */
static void edit_closing(void) {
	if (!np.editing) return;
	np.editing = false;
	lv_timer_pause(np.preview);
	np.look_on = false;
	np_look_t saved;
	np_look_read(&saved);
	if (!np_look_equal(&saved, &np.drawn)) paint_change(true);
	if (np.rough) np.repaint_due = true;
	backdrop_refl_end(&np.refl_keep);
	np.edit_closed();
}

/* 2x2 box downsample of an even-sized square RGB565 image (s -> s/2), rounded half up. */
static void mip_half(const uint16_t *src, int s, uint16_t *dst) {
	int h = s / 2;
	for (int y = 0; y < h; y++) {
		const uint16_t *r0 = src + (size_t)(2 * y) * (size_t)s;
		const uint16_t *r1 = r0 + s;
		uint16_t *d = dst + (size_t)y * (size_t)h;
		for (int x = 0; x < h; x++) {
			uint32_t a = r0[2 * x], b = r0[2 * x + 1], c = r1[2 * x], e = r1[2 * x + 1];
			uint32_t rb = ((a & 0xF81Fu) + (b & 0xF81Fu) + (c & 0xF81Fu) + (e & 0xF81Fu) + 0x1002u) >> 2;
			uint32_t g = ((a & 0x07E0u) + (b & 0x07E0u) + (c & 0x07E0u) + (e & 0x07E0u) + 0x0040u) >> 2;
			d[x] = (uint16_t)((rb & 0xF81Fu) | (g & 0x07E0u));
		}
	}
}

/* Fast packed-RGB565 bilinear square scale (s -> n), sampling from the nearest larger mip level so there is no shimmer. */
static void scale_bilinear(const uint16_t *src, int s, uint16_t *dst, int n) {
	if (n == s) {
		memcpy(dst, src, (size_t)n * (size_t)n * sizeof *dst);
		return;
	}
	uint32_t step = ((uint32_t)s << 16) / (uint32_t)n;
	uint32_t v0 = step >> 1;
	v0 = v0 >= 0x8000u ? v0 - 0x8000u : 0;
	uint32_t v = v0;
	for (int y = 0; y < n; y++, v += step) {
		int sy0 = (int)(v >> 16);
		if (sy0 >= s - 1) sy0 = s - 1;
		int sy1 = sy0 + 1 < s ? sy0 + 1 : sy0;
		uint32_t wy = (v >> 12) & 15u, iwy = 16u - wy;
		const uint16_t *r0 = src + (size_t)sy0 * (size_t)s;
		const uint16_t *r1 = src + (size_t)sy1 * (size_t)s;
		uint16_t *dr = dst + (size_t)y * (size_t)n;
		uint32_t u = v0;
		for (int x = 0; x < n; x++, u += step) {
			int sx0 = (int)(u >> 16);
			if (sx0 >= s - 1) sx0 = s - 1;
			int sx1 = sx0 + 1 < s ? sx0 + 1 : sx0;
			uint32_t wx = (u >> 12) & 15u, iwx = 16u - wx;
			uint32_t w00 = iwx * iwy, w01 = wx * iwy, w10 = iwx * wy, w11 = wx * wy;
			uint32_t p00 = r0[sx0], p01 = r0[sx1], p10 = r1[sx0], p11 = r1[sx1];
			uint32_t rb = ((((p00 & 0xF800u) << 5) | (p00 & 0x001Fu)) * w00 +
			               (((p01 & 0xF800u) << 5) | (p01 & 0x001Fu)) * w01 +
			               (((p10 & 0xF800u) << 5) | (p10 & 0x001Fu)) * w10 +
			               (((p11 & 0xF800u) << 5) | (p11 & 0x001Fu)) * w11 + 0x00800080u) >> 8;
			uint32_t g = ((p00 & 0x07E0u) * w00 + (p01 & 0x07E0u) * w01 +
			              (p10 & 0x07E0u) * w10 + (p11 & 0x07E0u) * w11 + 0x1000u) >> 8;
			dr[x] = (uint16_t)(((rb >> 5) & 0xF800u) | (g & 0x07E0u) | (rb & 0x001Fu));
		}
	}
}

/* Fast LUT nearest-neighbour scale of the top draw_h rows of a square RGB565 image (s -> n). */
static void scale_nearest_rows(const uint16_t *src, int s, uint16_t *dst, int n, int draw_h) {
	if (draw_h <= 0) return;
	if (draw_h > n) draw_h = n;
	if (n == s) {
		memcpy(dst, src, (size_t)draw_h * (size_t)n * sizeof *dst);
		return;
	}
	uint16_t sx[COVER];
	uint32_t step = ((uint32_t)s << 16) / (uint32_t)n;
	uint32_t u = step >> 1;
	for (int x = 0; x < n; x++, u += step) {
		int i = (int)(u >> 16);
		sx[x] = (uint16_t)(i < s ? i : s - 1);
	}
	uint32_t v = step >> 1;
	for (int y = 0; y < draw_h; y++, v += step) {
		int sy = (int)(v >> 16);
		if (sy >= s) sy = s - 1;
		const uint16_t *sr = src + (size_t)sy * (size_t)s;
		uint16_t *dr = dst + (size_t)y * (size_t)n;
		int x = 0;
		for (; x + 3 < n; x += 4) {
			dr[x] = sr[sx[x]];
			dr[x + 1] = sr[sx[x + 1]];
			dr[x + 2] = sr[sx[x + 2]];
			dr[x + 3] = sr[sx[x + 3]];
		}
		for (; x < n; x++) dr[x] = sr[sx[x]];
	}
}

typedef struct {
	int32_t x, y;
	uint16_t bg;
} morph_bg_t;

static uint16_t behind_morph(int x, int y, void *ud) {
	const morph_bg_t *b = ud;
	if (!np.grad_ok) return b->bg;
	int32_t gx = b->x + x, gy = b->y + y;
	if (gx < 0) gx = 0;
	else if (gx >= W) gx = W - 1;
	if (gy < 0) gy = 0;
	else if (gy >= H) gy = H - 1;
	return np.grad_px[(size_t)gy * W + (size_t)gx];
}

/* The morph's styles, each frame: setting one redraws its object even at the value it has already. */
static void opa_to(lv_obj_t *o, lv_opa_t opa) {
	if (lv_obj_get_style_opa(o, 0) != opa) lv_obj_set_style_opa(o, opa, 0);
}

static void bg_opa_to(lv_obj_t *o, lv_opa_t opa) {
	if (lv_obj_get_style_bg_opa(o, 0) != opa) lv_obj_set_style_bg_opa(o, opa, 0);
}

static void radius_to(lv_obj_t *o, int32_t r) {
	if (lv_obj_get_style_radius(o, 0) != r) lv_obj_set_style_radius(o, r, 0);
}

/* Fast opaque zoom draw for NP_MORPH_ZOOM: no mipmaps, only visible rows scaled from already-tinted cover_show
 * (its 12 px corners scale to <= 12 px and are overwritten by pxscale_round_565_over), so LVGL uses its raw
 * memcpy blit with zero corner masking, zero night-tint pass, and zero offscreen alpha layer. */
static void morph_draw_zoom(int32_t size, int32_t cx, int32_t cy, int32_t vis_h) {
	if (size < 1) size = 1;
	if (size > COVER) size = COVER;
	if (vis_h > size) vis_h = size;
	if (vis_h <= 0) {
		lv_obj_add_flag(np.morph_box, LV_OBJ_FLAG_HIDDEN);
		return;
	}
	int32_t draw_h = vis_h > size - KIT_R_COVER_L ? size : vis_h;
	lv_obj_set_pos(np.morph_box, cx, cy);
	lv_obj_set_size(np.morph_box, size, size);
	radius_to(np.morph_box, KIT_R_COVER_L);
	opa_to(np.morph_box, LV_OPA_COVER);
	lv_obj_remove_flag(np.morph_box, LV_OBJ_FLAG_HIDDEN);
	if (np.cover_ok && np.cover_show) {
		if (!np.morph_px) np.morph_px = malloc((size_t)COVER * COVER * sizeof *np.morph_px);
		if (np.morph_px) {
			if (size != np.morph_size || draw_h != np.morph_h || cx != np.morph_cx || cy != np.morph_cy) {
				scale_nearest_rows(np.cover_show, COVER, np.morph_px, size, draw_h);
				morph_bg_t bg = {cx, cy, nighttint_px(style_rgb(ROLE_BG))};
				pxscale_round_565_over(np.morph_px, size, KIT_R_COVER_L, behind_morph, &bg);
				init_dsc(&np.morph_dsc, np.morph_px, size, draw_h);
				lv_image_cache_drop(&np.morph_dsc);
				lv_image_set_src(np.morph_img, &np.morph_dsc);
				lv_obj_invalidate(np.morph_img);
				np.morph_size = size;
				np.morph_h = draw_h;
				np.morph_cx = cx;
				np.morph_cy = cy;
			}
			radius_to(np.morph_img, 0);
			lv_obj_remove_flag(np.morph_img, LV_OBJ_FLAG_HIDDEN);
			bg_opa_to(np.morph_box, LV_OPA_TRANSP);
			return;
		}
	}
	np.morph_size = size;
	np.morph_h = draw_h;
	lv_obj_add_flag(np.morph_img, LV_OBJ_FLAG_HIDDEN);
	style_bg(np.morph_box, np.live ? ROLE_ACCENT_FILL : ROLE_PRESSED);
	lv_obj_set_style_bg_opa(np.morph_box, LV_OPA_COVER, 0);
}

static void morph_build_mips(void) {
	if (!np.cover_ok || !np.cover_px) return;
	if (!np.morph_px) np.morph_px = malloc((size_t)COVER * COVER * sizeof *np.morph_px);
	if (!np.mip200) np.mip200 = malloc((size_t)(COVER / 2) * (COVER / 2) * sizeof *np.mip200);
	if (!np.mip100) np.mip100 = malloc((size_t)(COVER / 4) * (COVER / 4) * sizeof *np.mip100);
	if (np.morph_mips_ok || !np.morph_px || !np.mip200 || !np.mip100) return;
	mip_half(np.cover_px, COVER, np.mip200);
	mip_half(np.mip200, COVER / 2, np.mip100);
	if (nighttint_warmth() > 0) {
		nighttint_buf(np.mip200, COVER / 2, COVER / 2, COVER / 2);
		nighttint_buf(np.mip100, COVER / 4, COVER / 4, COVER / 4);
	}
	np.morph_mips_ok = true;
}

static void morph_draw(int32_t size, int32_t cr, int32_t cx, int32_t cy, int32_t vis_h, bool preround) {
	if (size < 1) size = 1;
	if (size > COVER) size = COVER;
	if (vis_h > size) vis_h = size;
	if (vis_h <= 0) {
		lv_obj_add_flag(np.morph_box, LV_OBJ_FLAG_HIDDEN);
		return;
	}
	if (np.cover_ok) {
		morph_build_mips();
		if (np.morph_mips_ok && np.morph_px) {
			bool fast = preround && size > 200 && np.cover_show;
			int32_t draw_h = fast ? (vis_h > size - cr ? size : vis_h) : size;
			if (size != np.morph_size || draw_h != np.morph_h || (fast && (cx != np.morph_cx || cy != np.morph_cy))) {
				if (fast) {
					scale_nearest_rows(np.cover_show, COVER, np.morph_px, size, draw_h);
					morph_bg_t bg = {cx, cy, nighttint_px(style_rgb(ROLE_BG))};
					pxscale_round_565_over(np.morph_px, size, cr, behind_morph, &bg);
				} else if (size <= 200) {
					const uint16_t *src = size <= 100 ? np.mip100 : np.mip200;
					int src_s = size <= 100 ? COVER / 4 : COVER / 2;
					scale_bilinear(src, src_s, np.morph_px, size);
				} else {
					scale_nearest_rows(np.cover_px, COVER, np.morph_px, size, size);
					if (nighttint_warmth() > 0) nighttint_buf(np.morph_px, size, size, size);
				}
				init_dsc(&np.morph_dsc, np.morph_px, size, draw_h);
				lv_image_cache_drop(&np.morph_dsc);
				lv_image_set_src(np.morph_img, &np.morph_dsc);
				lv_obj_invalidate(np.morph_img);
				np.morph_size = size;
				np.morph_h = draw_h;
				np.morph_cx = cx;
				np.morph_cy = cy;
			}
			radius_to(np.morph_img, fast ? 0 : cr);
			lv_obj_remove_flag(np.morph_img, LV_OBJ_FLAG_HIDDEN);
			bg_opa_to(np.morph_box, LV_OPA_TRANSP);
			return;
		}
	}
	np.morph_size = size;
	np.morph_h = size;
	lv_obj_add_flag(np.morph_img, LV_OBJ_FLAG_HIDDEN);
	style_bg(np.morph_box, np.live ? ROLE_ACCENT_FILL : ROLE_PRESSED);
	lv_obj_set_style_bg_opa(np.morph_box, LV_OPA_COVER, 0);
}

static void morph_show(bool on) {
	if (on == np.morphing) return;
	np.morphing = on;
	if (on) {
		np.morph_size = 0;
		lv_obj_add_flag(np.cover_box, LV_OBJ_FLAG_HIDDEN);
		refl_visible();
		lv_obj_set_style_opa(np.morph_box, LV_OPA_COVER, 0);
		lv_obj_remove_flag(np.morph_box, LV_OBJ_FLAG_HIDDEN);
	} else {
		np.morph_size = 0;
		lv_obj_set_style_opa(np.morph_box, LV_OPA_COVER, 0);
		lv_obj_add_flag(np.morph_box, LV_OBJ_FLAG_HIDDEN);
		lv_obj_remove_flag(np.cover_box, LV_OBJ_FLAG_HIDDEN);
		refl_visible();
	}
	paint_lyrics(); /* not under a cover on its way */
}

static void morph_end(void) {
	lv_obj_add_flag(np.mini_bg_flat, LV_OBJ_FLAG_HIDDEN);
	lv_obj_add_flag(np.mini_bg_strip, LV_OBJ_FLAG_HIDDEN);
	np.mini_strip_on = false;
	morph_show(false);
	free(np.morph_px);
	np.morph_px = NULL;
	mips_free();
}

static lv_opa_t ramp_opa(int32_t x, int32_t a, int32_t b) {
	if (x <= a) return LV_OPA_TRANSP;
	if (x >= b) return LV_OPA_COVER;
	return (lv_opa_t)((x - a) * 255 / (b - a));
}

static void mini_bg_hide(void) {
	lv_obj_add_flag(np.mini_bg_flat, LV_OBJ_FLAG_HIDDEN);
	if (np.mini_strip_on) {
		lv_obj_add_flag(np.mini_bg_strip, LV_OBJ_FLAG_HIDDEN);
		np.mini_strip_on = false;
	}
}

static void mini_bg_fade(int32_t d, int32_t r, int32_t strip_dist, int32_t flat_dist) {
	if (np.mini_same && np.grad_ok) {
		/* Same as Now Playing: grad_px already matches the mini player's top 84 rows. */
		mini_bg_hide();
		return;
	}
	if (minibar_strip_dsc(&np.mini_strip_dsc)) {
		lv_opa_t bg_opa = (lv_opa_t)(255 - ramp_opa(d, 0, strip_dist));
		lv_obj_add_flag(np.mini_bg_flat, LV_OBJ_FLAG_HIDDEN);
		if (bg_opa <= LV_OPA_MIN) {
			if (np.mini_strip_on) {
				lv_obj_add_flag(np.mini_bg_strip, LV_OBJ_FLAG_HIDDEN);
				np.mini_strip_on = false;
			}
		} else {
			if (!np.mini_strip_on) {
				lv_image_cache_drop(&np.mini_strip_dsc);
				lv_image_set_src(np.mini_bg_strip, &np.mini_strip_dsc);
				lv_obj_remove_flag(np.mini_bg_strip, LV_OBJ_FLAG_HIDDEN);
				np.mini_strip_on = true;
			}
			radius_to(np.mini_bg_strip, r);
			if (lv_obj_get_style_image_opa(np.mini_bg_strip, 0) != bg_opa) lv_obj_set_style_image_opa(np.mini_bg_strip, bg_opa, 0);
		}
	} else {
		lv_opa_t bg_opa = (lv_opa_t)(255 - ramp_opa(d, 0, flat_dist));
		if (np.mini_strip_on) {
			lv_obj_add_flag(np.mini_bg_strip, LV_OBJ_FLAG_HIDDEN);
			np.mini_strip_on = false;
		}
		if (bg_opa <= LV_OPA_MIN) {
			lv_obj_add_flag(np.mini_bg_flat, LV_OBJ_FLAG_HIDDEN);
		} else {
			radius_to(np.mini_bg_flat, r);
			opa_to(np.mini_bg_flat, bg_opa);
			lv_obj_remove_flag(np.mini_bg_flat, LV_OBJ_FLAG_HIDDEN);
		}
	}
}

static void set_y(void *var, int32_t v) {
	(void)var;
	if (v < 0) v = 0;
	if (v > H) v = H;
	int32_t r = v <= 0 ? 0 : v >= CORNER_RAMP ? KIT_R_MINI : (v * KIT_R_MINI + CORNER_RAMP - 1) / CORNER_RAMP;
	set_corner_radius(r);
	lv_obj_set_y(np.layer, v);
	bool sheet_up = queue_page_is_open() || chapters_page_is_open();
	if (minibar_shown() && !sheet_up) {
		int32_t d = KIT_MINI_Y - v;
		np_morph_t mode = np.morph_mode;
		if (mode == NP_MORPH_SLIDE) {
			/* Simple slide: the page rises whole; the mini player fades out first, then Now Playing's header fades in
			 * where its title was, so the two never show together. */
			morph_end();
			set_body_opa(LV_OPA_COVER);
			set_header_opa(ramp_opa(d, MINI_TEXT_FADE, SLIDE_HDR_IN));
			lv_opa_t text_opa = (lv_opa_t)(255 - ramp_opa(d, 0, MINI_TEXT_FADE));
			minibar_ride(np.layer, v < KIT_MINI_Y ? v : KIT_MINI_Y, text_opa, 0, true);
			return;
		}
		if (mode == NP_MORPH_ZOOM) {
			/* Subtle zoom: mini bar (with its cover) fades out cleanly; Now Playing's cover gently zooms
			 * 84%->100% over MORPH_DIST (280 px) of visible travel, using fast opaque pre-rounded scaling. */
			set_body_opa(LV_OPA_COVER);
			if (d >= ZOOM_START + MORPH_DIST) {
				set_header_opa(LV_OPA_COVER);
				mini_bg_hide();
				morph_show(false);
				minibar_ride(np.layer, v, LV_OPA_TRANSP, 0, true);
				return;
			}
			int32_t p = d <= ZOOM_START ? 0 : (d - ZOOM_START) * 1000 / MORPH_DIST;
			int32_t q = p * (2000 - p) / 1000;
			int32_t size = 336 + (COVER - 336) * q / 1000;
			int32_t cx = (COVER_X + COVER / 2) - size / 2;
			int32_t cy = (COVER_Y + COVER / 2) - size / 2;
			lv_opa_t text_opa = (lv_opa_t)(255 - ramp_opa(d, 0, 80));
			set_header_opa(ramp_opa(d, 70, 180));
			minibar_ride(np.layer, v < KIT_MINI_Y ? v : KIT_MINI_Y, text_opa, 0, true);
			mini_bg_fade(d, r, 68, 82);
			morph_show(true);
			morph_draw_zoom(size, cx, cy, H - (v + cy));
			return;
		}
		if (mode == NP_MORPH_FULL) {
			/* Full-travel (716 px) cover morph. */
			if (d >= KIT_MINI_Y) {
				set_header_opa(LV_OPA_COVER);
				set_body_opa(LV_OPA_COVER);
				mini_bg_hide();
				morph_show(false);
				minibar_ride(np.layer, v, LV_OPA_TRANSP, 0, false);
				return;
			}
			int32_t p = d <= 0 ? 0 : d * 1000 / KIT_MINI_Y;
			int32_t q = p * (2000 - p) / 1000;
			int32_t size = MINI_COVER + (COVER - MINI_COVER) * p / 1000;
			int32_t center_x = (MINI_COVER_X + MINI_COVER / 2) + ((COVER_X + COVER / 2) - (MINI_COVER_X + MINI_COVER / 2)) * q / 1000;
			int32_t cx = center_x - size / 2;
			int32_t cy = MINI_COVER_Y + (COVER_Y - MINI_COVER_Y) * p / 1000;
			int32_t cr = KIT_R_COVER_S + (KIT_R_COVER_L - KIT_R_COVER_S) * p / 1000;
			lv_opa_t text_opa = (lv_opa_t)(255 - ramp_opa(d, 0, 100));
			int32_t text_dx = (cx + size) - (MINI_COVER_X + MINI_COVER);
			if (text_dx < 0) text_dx = 0;
			set_header_opa(ramp_opa(d, 380, 660));
			set_body_opa(ramp_opa(d, 160, 460));
			minibar_ride(np.layer, v < KIT_MINI_Y ? v : KIT_MINI_Y, text_opa, text_dx, false);
			mini_bg_fade(d, r, 72, 88);
			morph_show(true);
			opa_to(np.morph_box, LV_OPA_COVER);
			lv_obj_remove_flag(np.morph_box, LV_OBJ_FLAG_HIDDEN);
			lv_obj_set_pos(np.morph_box, cx, cy);
			lv_obj_set_size(np.morph_box, size, size);
			radius_to(np.morph_box, cr);
			morph_draw(size, cr, cx, cy, H - (v + cy), d >= 88 || (np.mini_same && np.grad_ok));
			return;
		}
		/* NP_MORPH_COMPACT: 280 px cover morph. */
		set_body_opa(LV_OPA_COVER);
		if (d >= MORPH_DIST) {
			/* Upper portion: full, solid Now Playing card with no cover scaling or mini-bar overlay. */
			set_header_opa(LV_OPA_COVER);
			mini_bg_hide();
			morph_show(false);
			minibar_ride(np.layer, v, LV_OPA_TRANSP, 0, false);
			return;
		}
		int32_t p = d <= 0 ? 0 : d * 1000 / MORPH_DIST;
		lv_opa_t text_opa = (lv_opa_t)(255 - ramp_opa(d, 0, MINI_TEXT_FADE));
		lv_opa_t hdr_opa = ramp_opa(d, HDR_FADE_START, HDR_FADE_END);
		/* Single cover unfolding over the bottom MORPH_DIST px: quadratic ease-out into horizontal centre,
		 * top settling to COVER_Y before the header fades in. */
		int32_t size = MINI_COVER + (COVER - MINI_COVER) * p / 1000;
		int32_t q = p * (2000 - p) / 1000; /* quadratic ease-out 0..1000 */
		int32_t center_x = (MINI_COVER_X + MINI_COVER / 2) + ((COVER_X + COVER / 2) - (MINI_COVER_X + MINI_COVER / 2)) * q / 1000;
		int32_t cx = center_x - size / 2;
		int32_t cy = d <= 0 ? MINI_COVER_Y : d >= COVER_Y_SETTLE ? COVER_Y
		                                                         : MINI_COVER_Y + (COVER_Y - MINI_COVER_Y) * d / COVER_Y_SETTLE;
		int32_t cr = KIT_R_COVER_S + (KIT_R_COVER_L - KIT_R_COVER_S) * p / 1000;
		int32_t text_dx = (cx + size) - (MINI_COVER_X + MINI_COVER);
		if (text_dx < 0) text_dx = 0;
		set_header_opa(hdr_opa);
		minibar_ride(np.layer, v < KIT_MINI_Y ? v : KIT_MINI_Y, text_opa, text_dx, false);
		mini_bg_fade(d, r, MINI_BG_FADE, MINI_FLAT_FADE);
		morph_show(true);
		opa_to(np.morph_box, LV_OPA_COVER);
		lv_obj_remove_flag(np.morph_box, LV_OBJ_FLAG_HIDDEN);
		lv_obj_set_pos(np.morph_box, cx, cy);
		lv_obj_set_size(np.morph_box, size, size);
		radius_to(np.morph_box, cr);
		morph_draw(size, cr, cx, cy, H - (v + cy), d >= MINI_FLAT_FADE || (np.mini_same && np.grad_ok));
	} else {
		set_header_opa(LV_OPA_COVER);
		set_body_opa(LV_OPA_COVER);
		morph_end();
		if (minibar_shown()) {
			int32_t d = KIT_MINI_Y - v;
			lv_opa_t text_opa = (lv_opa_t)(255 - ramp_opa(d, 0, MINI_TEXT_FADE));
			minibar_ride(np.layer, v < KIT_MINI_Y ? v : KIT_MINI_Y, text_opa, 0, true);
		}
	}
}

/* The layer has come to rest, open: what the opening left for now (np.deferring), each a stall of its own: the
 * reflection, and whether the track has lyrics (a read of its file), or the lyrics. */
static void opened(void) {
	if (!np.deferring) return; /* a drag down let go of, back */
	np.deferring = false;
	refl_flush();
	if (!np.dark && np.loaded && strcmp(np.lyr_path, np.path) != 0) lyrics_load();
}

static void slide_done(lv_anim_t *a) {
	(void)a;
	np.sliding = false;
	pulldown_reset(&np.pd, SEEK_TOP, SEEK_BOTTOM);
	pulldown_reset(&np.pu, PULL_UP_ZONE + 1, INT32_MAX);
	pulldown_reset(&np.qu, SHEET_PULL_DEAD, INT32_MAX);
	if (np.open) { /* the layer covers the page: a strip waiting to fade would show in a drag down */
		set_corner_radius(0);
		set_header_opa(LV_OPA_COVER);
		set_body_opa(LV_OPA_COVER);
		morph_end();
		minibar_ride_end(true);
		const nav_screen_t *page = nav_current();
		if (page && page->azstrip) azstrip_hide_now(page->azstrip);
		vlist_fastscroll_hide_now_all();
		opened();
		return;
	}
	np.deferring = false; /* let go of: the next open does it */
	queue_page_close_now(); /* the next open shows Now Playing */
	chapters_page_close_now();
	lv_obj_add_flag(np.layer, LV_OBJ_FLAG_HIDDEN);
	settle_cancel();
	coverslide_free();
	set_corner_radius(0);
	set_header_opa(LV_OPA_COVER);
	set_body_opa(LV_OPA_COVER);
	edit_gone();
	morph_end();
	minibar_ride_end(false);
	lv_timer_pause(np.lyr_settle);
	title_roll(false);
	paint_lyrics(); /* off screen: the view's clock stops */
	if (np.ended) np.loaded = false;
	const ui_actions_t *act = ui_actions();
	if (act && act->positions) act->positions(false);
	nav_set_touch_override(NULL);
}

/* The layer along x, from the right edge (W, out of sight) to its place (0): nothing of it changes on the way. Moving it
 * would invalidate its old and new places as one area, whose redraw starts at the page under both; instead what it
 * covers now and what it has just uncovered are each their own (nav.c's drag_place). */
static void set_x(void *var, int32_t v) {
	(void)var;
	if (v < 0) v = 0;
	if (v > W) v = W;
	int32_t was = lv_obj_get_style_x(np.layer, 0);
	lv_display_t *d = lv_obj_get_display(np.layer);
	/* A drag is read as each frame begins, and a reading that asks for no redraw ends the frames until the panel's next
	 * report: one in the same place as the last, or, going out, one whose areas lie within what that left due. */
	if (np.siding || np.backing) lv_timer_resume(lv_display_get_refr_timer(d));
	if (v == was) return;
	lv_obj_t *screen = lv_obj_get_screen(np.layer);
	lv_obj_update_layout(screen); /* anything else that was due invalidates as usual */
	lv_display_enable_invalidation(d, false);
	lv_obj_set_x(np.layer, v);
	lv_obj_update_layout(screen);
	lv_display_enable_invalidation(d, true);
	if (v > was) {
		lv_area_t bare = {was, 0, v - 1, H - 1};
		lv_obj_invalidate_area(screen, &bare);
	}
	if (v < W) {
		lv_area_t over = {v, 0, W - 1, H - 1};
		lv_obj_invalidate_area(screen, &over);
	}
}

static void stop_moving(void) {
	lv_anim_delete(&np, set_y);
	lv_anim_delete(&np, set_x);
}

/* Slides the layer to `to` along the axis it moves on (np.side), a whole travel in NP_SLIDE_MS. */
static void slide(int32_t to) {
	int32_t from = np.side ? lv_obj_get_style_x(np.layer, 0) : lv_obj_get_y(np.layer);
	int32_t span = np.side ? W : closed_y();
	lv_anim_exec_xcb_t set = np.side ? set_x : set_y;
	stop_moving();
	np.sliding = true;
	uint32_t ms = span > 0 ? (uint32_t)abs(to - from) * NP_SLIDE_MS / (uint32_t)span : 0;
	if (NP_SLIDE_MS == 0 || ms == 0) {
		set(&np, to);
		slide_done(NULL);
		return;
	}
	lv_anim_t a;
	lv_anim_init(&a);
	lv_anim_set_var(&a, &np);
	lv_anim_set_exec_cb(&a, set);
	lv_anim_set_values(&a, from, to);
	lv_anim_set_duration(&a, ms);
	lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
	lv_anim_set_completed_cb(&a, slide_done);
	a.act_time = 16; /* a refresh: the next frame already moves, rather than showing the start again */
	lv_anim_start(&a);
}

/* Where a closed layer waits on the axis np.side. */
static int32_t closed_at(void) {
	return np.side ? W : closed_y();
}

/* The layer shown and bound, placed at `at` on the axis np.side when opening from hidden (by slide, or by a finger). */
static void show_layer(int32_t at) {
	cover_finish();
	edit_gone(); /* reopened during its close */
	int32_t x0 = np.side ? at : 0, y0 = np.side ? 0 : at;
	cache_morph_prefs();
	kit_label_set(np.down_icon, nav_np_swipe() ? ICON_CARET_LEFT : ICON_CARET_DOWN); /* the way it closes */
	prep_stop(); /* bind does what it had not */
	queue_page_close_now(); /* reopened during its close: Now Playing, not a Queue left open */
	chapters_page_close_now();
	np.deferring = !layer_shown() && at > 0; /* it slides in, or follows the finger: slide_done comes */
	bind(true);
	if (np.repaint_due) repaint();
	refl_flush();
	/* Moving it invalidates the whole screen. Hidden, it is placed before showing, and the new order shows nothing. */
	lv_display_t *d = lv_obj_get_display(np.layer);
	bool off_screen = !layer_shown();
	if (off_screen) {
		lv_display_enable_invalidation(d, false);
		lv_obj_set_pos(np.layer, x0, y0);
		lv_obj_move_foreground(np.layer);
		lv_display_enable_invalidation(d, true);
	} else {
		lv_obj_move_foreground(np.layer);
	}
	lv_obj_remove_flag(np.layer, LV_OBJ_FLAG_HIDDEN);
	if (off_screen && !np.side) set_y(&np, y0);
	title_roll(false);
	bool stale = !np.dark && strcmp(np.lyr_path, np.path) != 0; /* a track that came while closed has settled */
	if (stale && !np.deferring) {
		lyrics_load();
		return;
	}
	if (stale) { /* opened's: until then no line or glyph of the last track */
		lyricsview_clear(np.lyrics);
		np.lyr_read = false;
	}
	paint_lyrics(); /* (in the dark, the wake loads it) */
}

/* From wherever the layer is (y = KIT_MINI_Y for a tap, the finger's place for a pull-up or a swipe left) to 0. */
static void finish_open(void) {
	np.open = true;
	np.open_soon = false;
	np.dragging = np.swallow = np.qpulling = np.touching = np.siding = np.backing = false;
	const ui_actions_t *act = ui_actions();
	if (act && act->positions) act->positions(true);
	nav_set_touch_override(touch_override);
	slide(0);
}

void nowplaying_open(void) {
	if (!np.ready || np.open || !np.loaded) return;
	if (!layer_shown()) np.side = nav_np_swipe(); /* else on from where it is, the way it was going */
	show_layer(closed_at());
	finish_open();
}

void nowplaying_open_soon(void) {
	np.open_soon = true;
	np.open_soon_at = lv_tick_get();
	np.open_soon_loaded = np.loaded;
	snprintf(np.open_soon_src, sizeof np.open_soon_src, "%s", np.loaded ? np.source : "");
	np.open_soon_scr = nav_current_id();
	snprintf(np.open_soon_old, sizeof np.open_soon_old, "%s", np.loaded ? np.path : "");
}

/* The sheet of what is loaded: a book's Chapters, else the Queue. */
static const sheet_page_t *own_sheet(void) {
	return np.book && !np.episode ? &chapters_sheet : &queue_sheet;
}

static void note_left_on(void) {
	np.left_on = queue_page_is_open() ? &queue_sheet : chapters_page_is_open() ? &chapters_sheet : NULL;
}

void nowplaying_close(void) {
	if (!np.ready || !np.open) return;
	cover_finish();
	edit_closing();
	note_left_on();
	cache_morph_prefs();
	minibar_uncover();
	np.open = false;
	np.dragging = np.qpulling = np.backing = false; /* the sheet goes with the layer, which then hides it */
	np.seeking = np.seek_held = false;
	knob_held(false);
	/* The way it came, unless a drag has it part of the way down. */
	np.side = nav_np_swipe() && lv_obj_get_y(np.layer) <= 0;
	slide(closed_at());
}

void nowplaying_close_now(void) {
	if (!np.ready || !np.open) return;
	cover_finish();
	edit_closing();
	note_left_on();
	minibar_uncover();
	np.open = false;
	np.dragging = np.qpulling = np.backing = false;
	np.seeking = np.seek_held = false;
	knob_held(false);
	stop_moving();
	lv_obj_set_pos(np.layer, 0, closed_y());
	slide_done(NULL);
}

bool nowplaying_loaded(void) {
	return np.ready && np.loaded;
}

lv_obj_t *nowplaying_edit(lv_obj_t **head, void (*closed)(void)) {
	if (!np.ready || !np.loaded || np.open) return NULL;
	edit_gone(); /* the last one, still on its way down */
	np.edit = box(np.page, 0, 0, W, H);
	lv_obj_add_flag(np.edit, LV_OBJ_FLAG_CLICKABLE); /* the page's buttons take no tap under it */
	np.edit_head = box(np.edit, 0, 0, W, COVER_Y);
	np.editing = true;
	np.edit_closed = closed;
	apply_header_opa();
	apply_body_opa();
	nowplaying_open();
	np_look_read(&np.drawn);
	np.rough = np.bg_rough = false;
	*head = np.edit_head;
	return np.edit;
}

int32_t nowplaying_top(void) {
	if (!np.layer || !layer_shown() || lv_obj_get_style_x(np.layer, 0) > 0) return H;
	int32_t y = lv_obj_get_style_y(np.layer, 0) + np.corner_radius;
	return y > H ? H : y;
}

bool nowplaying_is_open(void) {
	return np.ready && np.open;
}

lv_obj_t *nowplaying_layer(void) {
	return np.layer;
}

lv_obj_t *nowplaying_top_root(void) {
	if (!nowplaying_is_open()) return NULL;
	if (chapters_page_is_open()) return chapters_page_root();
	return queue_page_is_open() ? queue_page_root() : np.page;
}

static void lock_touch(void) {
	lv_indev_t *pointer = lv_indev_active();
	if (pointer) {
		lv_indev_reset(pointer, NULL);
		lv_indev_wait_release(pointer);
	}
}

void nowplaying_set_blocked(bool on) {
	np.blocked = on;
}

void nowplaying_set_keyboard(bool up) {
	np.keyboard = up;
}

/* A press in the mini player's bar (mirrored: y' = 800 - y <= PULL_UP_ZONE) pulled up. */
bool nowplaying_pull_up(bool pressed, int32_t x, int32_t y, uint32_t now) {
	int32_t end = closed_y();
	if (!np.ready || np.open || !np.loaded || np.blocked || np.keyboard || nav_np_swipe() || (np.sliding && !np.pulling) || sheet_is_open()) { /* a sheet's scrim has the touch */
		if (np.pulling) { /* the track went away mid-pull */
			np.pulling = false;
			touch_set_gesture_active(false);
			slide(end);
		}
		pulldown_reset(&np.pu, PULL_UP_ZONE + 1, INT32_MAX);
		return false;
	}
	int32_t dy;
	swipe_action_t act = pulldown_feed(&np.pu, pressed, x, H - y, now, &dy);
	switch (act) {
	case SWIPE_BEGIN:
		lock_touch(); /* neither the bar's tap nor play/pause fires */
		touch_set_gesture_active(true);
		np.pulling = true;
		np.dragging = np.side = false;
		stop_moving();
		show_layer(dy > end ? 0 : end - dy);
		return true;
	case SWIPE_MOVE:
		if (np.pulling) set_y(&np, dy > end ? 0 : end - dy);
		return np.pulling;
	case SWIPE_COMMIT:
		if (!np.pulling) return false;
		np.pulling = false;
		finish_open();
		return true;
	case SWIPE_CANCEL:
		if (!np.pulling) return false;
		np.pulling = false;
		slide(end);
		return true;
	default:
		return np.pulling;
	}
}

bool nowplaying_side_begin(int32_t dx) {
	if (!np.ready || np.open || np.blocked) return false;
	if (!np.loaded) {
		ui_toast(tr("Not playing")); /* with no mini player to say so */
		return false;
	}
	touch_set_gesture_active(true);
	np.siding = np.side = true;
	if (layer_shown()) { /* on its way back from the last swipe: taken from there */
		stop_moving();
		np.sliding = false;
		np.side_x0 = lv_obj_get_style_x(np.layer, 0);
	} else {
		np.side_x0 = W;
		show_layer(W - dx);
		if (np.left_on && np.left_on == own_sheet()) np.left_on->pull(H); /* up at once: it comes in on the layer */
	}
	nowplaying_side_drag(dx);
	return true;
}

void nowplaying_side_drag(int32_t dx) {
	if (!np.siding) return;
	if (!np.loaded || np.blocked) nowplaying_side_end(false); /* the track went away */
	else set_x(&np, np.side_x0 - dx);
}

void nowplaying_side_end(bool commit) {
	if (!np.siding) return;
	np.siding = false;
	if (commit && np.loaded) finish_open();
	else slide(W);
}

/* A swipe up that begins on the Up next bar (a book's Chapters bar, an episode's Up next): its page follows the finger
 * (800 - dy), then rises the rest of the way or goes back down. An open sheet over the layer is
 * closed instead. */
static void sheet_pull(bool pressed, int32_t x, int32_t y, uint32_t now) {
	int32_t dy;
	switch (pulldown_feed(&np.qu, pressed, x, H - y, now, &dy)) {
	case SWIPE_BEGIN:
		lock_touch(); /* the bar under the press does not tap */
		pulldown_reset(&np.pd, SEEK_TOP, SEEK_BOTTOM);
		if (sheet_is_open()) {
			sheet_close();
			pulldown_reset(&np.qu, SHEET_PULL_DEAD, INT32_MAX);
			np.swallow = pressed;
			return;
		}
		touch_set_gesture_active(true);
		cover_finish();
		np.qpulling = true;
		np.pull_page->pull(dy);
		break;
	case SWIPE_MOVE:
		if (np.qpulling) np.pull_page->pull(dy);
		break;
	case SWIPE_COMMIT:
		if (np.qpulling) {
			np.qpulling = false;
			np.pull_page->open();
		}
		break;
	case SWIPE_CANCEL:
		if (np.qpulling) {
			np.qpulling = false;
			np.pull_page->close();
		}
		break;
	default:
		break;
	}
}

/* Feeds the sideways swipe; true while it has the touch. On release past SKIP_COMMIT (or a flick) it skips as the
 * transport's buttons do. */
static bool skip_feed(bool pressed, int32_t x, int32_t y, uint32_t now) {
	int32_t dx;
	swipe_action_t act = swipe_feed(&np.skip, pressed, x, y, now, &dx);
	switch (act) {
	case SWIPE_BEGIN:
		lock_touch(); /* no tap, hold or scroll under it */
		touch_set_gesture_active(true);
		np.skipping = true;
		cover_begin(np.skip.direction);
		coverslide_drag(dx);
		return true;
	case SWIPE_MOVE:
		if (np.skipping) coverslide_drag(dx);
		return np.skipping;
	case SWIPE_COMMIT:
	case SWIPE_CANCEL: {
		if (!np.skipping) return false;
		np.skipping = false;
		/* The pull-down and the swipe up let go of this touch when it locked and never heard its release. */
		pulldown_reset(&np.pd, SEEK_TOP, SEEK_BOTTOM);
		pulldown_reset(&np.qu, SHEET_PULL_DEAD, INT32_MAX);
		const ui_actions_t *a = ui_actions();
		cover_release(act == SWIPE_COMMIT && a, np.skip.direction);
		if (act == SWIPE_COMMIT && a) {
			if (np.skip.direction < 0 && a->next) a->next(); /* the finger went left: on a track */
			else if (np.skip.direction > 0 && a->back) a->back(); /* right: the track before, never a restart */
		}
		return true;
	}
	default:
		return np.skipping;
	}
}

bool nowplaying_back_drag(swipe_action_t act, int32_t dx) {
	switch (act) {
	case SWIPE_BEGIN:
		if (!np.open || !nav_np_swipe() || !nav_swipe_back()) return false;
		lock_touch();
		touch_set_gesture_active(true);
		cover_finish();
		np.backing = np.side = true;
		set_x(&np, dx);
		return true;
	case SWIPE_MOVE:
		if (np.backing) set_x(&np, dx);
		return np.backing;
	case SWIPE_COMMIT:
	case SWIPE_CANCEL:
		if (!np.backing) return false;
		np.backing = false;
		/* These let go of this touch when it locked and never heard its release (as skip_feed's). */
		pulldown_reset(&np.pd, SEEK_TOP, SEEK_BOTTOM);
		pulldown_reset(&np.qu, SHEET_PULL_DEAD, INT32_MAX);
		if (act == SWIPE_COMMIT) nowplaying_close();
		else slide(0);
		return true;
	default:
		return np.backing;
	}
}

/* Feeds the swipe right that sends the page back where a swipe left brought it from; true while it has the touch. */
static bool back_feed(bool pressed, int32_t x, int32_t y, uint32_t now) {
	int32_t dx;
	swipe_action_t act = swipe_feed(&np.back, pressed, x, y, now, &dx);
	return nowplaying_back_drag(act, dx);
}

/* Every pointer reading while the layer is shown; true: navigation ignores it. */
static bool touch_override(bool pressed, int32_t x, int32_t y, uint32_t now) {
	if (!np.open) return true; /* closing */
	if (np.editing) return true; /* the page has no gestures: LVGL's touch is the panel's */
	if (pressed && !np.touching) {
		np.on_bar = y >= UPNEXT_Y;
		np.on_list = sheet_scrolls();
		np.on_lyrics = lyricsview_owns_touch(np.lyrics, x, y) && !sheet_is_open();
		np.list_down = sheet_scrolled();
		np.pull_page = !np.book ? &queue_sheet : x > CHAPTERS_RIGHT ? NULL : np.episode ? &queue_sheet : &chapters_sheet;
		/* Anywhere above the Up next bar but the seek bar, with no sheet over the page. */
		bool free = !sheet_is_open() && (y < SEEK_TOP || y >= SEEK_BOTTOM);
		/* ... and not on the title and artist lines either: a sideways drag there is no skip. */
		bool on_lines = y >= LINES_Y && y < LINES_Y + LINES_H;
		bool skip_ok = !np.on_bar && free && !on_lines && skipfx_pref(SKIPFX_PREF_SWIPE);
		bool back_ok = false;
		if (nav_np_swipe()) { /* swipes in the cover's rows, from side to side of the screen, change the track; a swipe right from anywhere else goes back */
			skip_ok = skip_ok && y >= COVER_Y && y < COVER_Y + COVER;
			back_ok = free && !skip_ok && nav_swipe_back();
		}
		swipe_reset(&np.back, 0, back_ok ? H : 0, W);
		np.skip_still = !skipfx_pref(SKIPFX_PREF_ANIM_NP);
		swipe_reset(&np.skip, 0, skip_ok ? UPNEXT_Y : 0, W);
		np.skip.allow_forward = true;
		np.skip.slanted = true;
		np.skip.commit_dx = SKIP_COMMIT;
		if (np.skipping) cover_finish();
		np.skipping = false;
		if (skip_ok && !np.skip_still) near_look();
	}
	np.touching = pressed;
	if (np.swallow) { /* the pull-down closed a sheet: the rest of this touch is nobody's */
		if (!pressed) np.swallow = false;
		return true;
	}
	if (np.qpulling) { /* the Queue (or Chapters) sheet follows this touch, not its own touch */
		sheet_pull(pressed, x, y, now);
		return true;
	}
	/* While the Queue or Chapters sheet is shown (or a touch that began on it lasts) it has the readings:
	 * no pull-down from it. */
	if (queue_page_touch(pressed, x, y, now) || chapters_page_touch(pressed, x, y, now)) return true;
	if (np.sliding && !np.dragging) return true;
	if (!np.dragging && (skip_feed(pressed, x, y, now) || back_feed(pressed, x, y, now))) return true;
	int32_t dy;
	/* The pull-down has one dead band (the seek zone); a touch that began on the Up next bar is
	 * kept from it here, unless a sheet is open (a swipe down on it closes it, wherever it starts,
	 * unless its rows are scrolled down: the swipe scrolls them back). So is one that began on the
	 * lyrics, which scroll. With Now Playing a swipe away the page has no pull-down: it goes by the side. */
	bool held = ((np.on_bar || nav_np_swipe()) && !sheet_is_open()) || np.list_down || np.on_lyrics;
	swipe_action_t act = held ? SWIPE_NONE : pulldown_feed(&np.pd, pressed, x, y, now, &dy);
	switch (act) {
	case SWIPE_BEGIN:
		lock_touch();
		pulldown_reset(&np.qu, SHEET_PULL_DEAD, INT32_MAX); /* this touch is no swipe up */
		if (sheet_is_open()) {
			sheet_close();
			pulldown_reset(&np.pd, SEEK_TOP, SEEK_BOTTOM);
			np.swallow = pressed;
			return true;
		}
		touch_set_gesture_active(true);
		cover_finish();
		np.dragging = true;
		cache_morph_prefs();
		minibar_uncover(); /* the bar shows under the layer from here */
		{
			int32_t end = closed_y();
			set_y(&np, dy > end ? end : dy);
		}
		break;
	case SWIPE_MOVE:
		if (np.dragging) {
			int32_t end = closed_y();
			set_y(&np, dy > end ? end : dy);
		}
		break;
	case SWIPE_COMMIT:
		if (np.dragging) {
			np.dragging = false;
			nowplaying_close();
		}
		break;
	case SWIPE_CANCEL:
		if (np.dragging) {
			np.dragging = false;
			slide(0);
		}
		break;
	default:
		break;
	}
	/* A swipe up over a sheet's rows scrolls them; one from a book's speed or sleep button raises nothing. */
	if (!np.dragging && !np.swallow && !np.on_list && np.pull_page) sheet_pull(pressed, x, y, now);
	return true;
}
