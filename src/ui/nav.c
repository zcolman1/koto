#include "src/ui/nav.h"

#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include "lvgl_private.h" /* lv_inv_area, and whether the display is rendering */
#include "src/core/prefs.h"
#include "src/core/utf8.h"
#include "src/ui/azstrip.h"
#include "src/ui/vlist.h"
#include "src/ui/cpanel.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/kit.h"
#include "src/ui/lockscreen.h"
#include "src/ui/minibar.h"
#include "src/ui/navstack.h"
#include "src/ui/nowplaying.h"
#include "src/ui/powerpage.h"
#include "src/ui/recapview.h"
#include "src/ui/rows.h"
#include "src/ui/sheet.h"
#include "src/ui/sheetpage.h"
#include "src/ui/statusbar.h"
#include "src/ui/style.h"
#include "src/ui/swipe.h"
#include "src/ui/trackswipe.h"
#include "src/ui/theme.h"
#include "src/ui/touch.h"

#define SCREEN_W 480
#define SCREEN_H 800
#define SETTLE_MS 200 /* a whole screen width; shorter distances take less */
#define SLIDE_FIRST_STEP_MS 16 /* a refresh */
#define SLIDE_FORWARD (-1) /* a page slide's direction, as nav.direction */
#define SLIDE_BACK 1

static struct {
	lv_obj_t *parent;
	const nav_screen_t *screens[SCR_COUNT];
	navstack_t stack;
	bool inited;
	/* Interactive history navigation (cur NULL: no drag or settle). */
	swipe_t swipe;
	bool swipe_back, swipe_forward; /* nav_set_swipes */
	bool np_swipe; /* nav_set_np_swipe: a swipe left is Now Playing's */
	bool np_drag;  /* ... and this one has it: Now Playing follows the finger */
	const nav_screen_t *no_back; /* nav_no_swipe_back */
	screen_id_t home_stop;       /* nav_set_home_stop; SCR_COUNT none */
	lv_obj_t *cur, *prev;
	bool commit, same_root;
	int direction; /* +1 Back, -1 Forward */
	const nav_screen_t *preview;
	const nav_screen_t *prepared; /* already bound & bar-applied by drag_begin; settle_finish skips re-preparing */
	/* A page slide: the stack has moved already, cur is the page leaving and prev the one arriving. */
	bool page_slide;  /* nav_set_page_slide */
	bool hero_morph;  /* nav_set_hero_morph */
	bool sliding;
	bool slide_moved; /* it has taken a step: a frame may show it */
	bool slide_coming; /* show_top is preparing the page a slide will bring */
	bool jump_next;   /* the next show_top does not slide */
	bool pend_hero;   /* nav_hero_from: source cover rect for the next nav_go */
	hero_rect_t pend_hero_rect;
	bool back_hero;   /* nav_back: leaving an entry with a saved hero origin at scroll 0 */
	hero_rect_t back_hero_rect;
	heromorph_t hero; /* active shared-element cover morph, when hero.active */
	const nav_screen_t *hero_scr; /* screen whose hero_end runs when hero ends */
	const nav_screen_t *slide_left; /* the page leaving: its hide waits for the slide's end */
	statusbar_page_t bar_cur, bar_prev; /* the status bar's background of cur's page and of prev's, while they move */
	lv_obj_t *scrolled; /* a tracked list that has just scrolled */
	bool touch_down;
	int32_t touch_x, touch_y; /* the last reading's point: nav_cancel_touch's release is there */
	bool swallow; /* the finger down was let go of by nav_let_go: its readings are nobody's, to its release */
	bool own_touch; /* the press that began this touch belongs to a control of the page (owns_touch) */
	int shown; /* the screen show_top showed last, -1 before the first */
	bool (*override)(bool pressed, int32_t x, int32_t y, uint32_t now);
} nav;

static void drag_stop(void);
static void place_order(lv_obj_t *cur, lv_obj_t *dest, int direction);
static void slide_start(const nav_screen_t *left, const nav_screen_t *to, int direction);
static void swipes_reset(void);
static void settle_finish(void);
static void settle_done(lv_anim_t *a);
static void label_back(const nav_entry_t *entry);
static void save_title(nav_entry_t *entry, const nav_screen_t *s);

static const nav_screen_t *screen_of(int id) {
	return id >= 0 && id < SCR_COUNT ? nav.screens[id] : NULL;
}

const nav_screen_t *nav_current(void) {
	return nav.inited ? screen_of(navstack_top(&nav.stack)->screen) : NULL;
}

screen_id_t nav_current_id(void) {
	return nav.inited ? (screen_id_t)navstack_top(&nav.stack)->screen : SCR_COUNT;
}

bool nav_route_now(screen_id_t *id, intptr_t *arg, char *state, size_t cap) {
	if (!nav.inited || nav.shown < 0) return false; /* not started */
	const nav_entry_t *top = navstack_top(&nav.stack);
	const nav_screen_t *s = screen_of(top->screen);
	*id = (screen_id_t)top->screen;
	*arg = top->arg;
	if (s && s->save_state) s->save_state(state, cap);
	else snprintf(state, cap, "%s", top->has_state ? top->state : ""); /* kept as pushed */
	return true;
}

bool nav_route_below(screen_id_t *id, intptr_t *arg) {
	if (!nav.inited || nav.shown < 0 || nav.stack.depth < 2) return false;
	const nav_entry_t *e = &nav.stack.e[nav.stack.depth - 2];
	*id = (screen_id_t)e->screen;
	*arg = e->arg;
	return true;
}

bool nav_available(screen_id_t id, intptr_t arg, const char *state) {
	const nav_screen_t *s = nav.inited ? screen_of(id) : NULL;
	return s && (!s->available || s->available(arg, state));
}

const nav_screen_t *nav_preview(void) {
	return nav.preview;
}

bool nav_is_moving(void) {
	return nav.slide_coming || nav.cur;
}

const nav_screen_t *nav_leaving(void) {
	return nav.slide_left;
}

static void prepare(const nav_entry_t *entry) {
	const nav_screen_t *s = screen_of(entry->screen);
	if (!s) return;
	if (entry->has_state && s->restore_state) s->restore_state(entry->state);
	s->show(entry->arg, entry->scroll_y);
	rows_art_restore_under(s->root);
	label_back(entry);
}

void nav_foreach(void (*fn)(const nav_screen_t *)) {
	for (int i = 0; i < SCR_COUNT; i++)
		if (nav.screens[i]) fn(nav.screens[i]);
}

lv_obj_t *nav_make_root(void) {
	lv_obj_t *r = lv_obj_create(nav.parent);
	lv_obj_remove_style_all(r);
	lv_obj_set_pos(r, 0, KIT_STATUS_H);
	lv_obj_set_size(r, SCREEN_W, SCREEN_H - KIT_STATUS_H); /* to the bottom: the mini player docks over its bottom */
	style_bg(r, ROLE_BG); /* opaque: a swipe shows no page through it */
	lv_obj_remove_flag(r, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(r, LV_OBJ_FLAG_HIDDEN);
	return r;
}

void nav_register(screen_id_t id, const nav_screen_t *scr) {
	if (id >= 0 && id < SCR_COUNT) nav.screens[id] = scr;
}

bool nav_registered(screen_id_t id) {
	return screen_of(id) != NULL;
}

#ifdef R1_HOST
const nav_screen_t *nav_screen(screen_id_t id) {
	return screen_of(id);
}
#endif

static role_t page_role(const nav_screen_t *s) {
	return s && s->grouped ? ROLE_BG_GROUPED : ROLE_BG;
}

/* The status bar's background as the page in view has it: its colour, or its backdrop's slice. */
static statusbar_page_t bar_now(void) {
	return (statusbar_page_t){
		.role = statusbar_page_bg(),
		.img = statusbar_page_image(),
		.ink = statusbar_ink(),
		.ink_right = statusbar_ink_right(),
		.fullscreen = statusbar_is_hidden(),
	};
}

/* The bars that stay put (the status bar and the mini player) take the page they are over: grouped
 * pages (Settings) have their own background. */
static void bars_follow(const nav_screen_t *s) {
	role_t page_bg = page_role(s);
	statusbar_set_page_bg(page_bg);
	statusbar_set_hidden(s && s->fullscreen);
	minibar_set_page_bg(page_bg);
}

/* No mini player while either page in view is bar_low (b may be NULL). It must not come up under a finger that is
 * swiping: it would take the touch as its own, and the swipe would never hear its end. */
static void mini_follow(const nav_screen_t *a, const nav_screen_t *b) {
	minibar_set_page_hidden((a && a->bar_low) || (b && b->bar_low));
}

/* Makes the stack's top the screen in view, bound to its entry. direction 0 shows it at once; a slide's leaves the
 * page it left up and moving until the slide's end (slide_finish), when that page's hide runs. */
static void show_top(int direction) {
	drag_stop();
	sheet_drop_leaving(); /* a sheet closed just now does not go down over the page that comes */
	nav_entry_t *top = navstack_top(&nav.stack);
	const nav_screen_t *left = nav.shown != top->screen ? screen_of(nav.shown) : NULL;
	const nav_screen_t *s = screen_of(top->screen);
	/* Only with the leaving page in view, and two roots to draw the two pages. */
	bool slide = direction && nav.page_slide && !nav.jump_next && left && s && left->root != s->root &&
		!lv_obj_has_flag(left->root, LV_OBJ_FLAG_HIDDEN) && !nowplaying_is_open() && !lockscreen_is_up() &&
		!recapview_is_open();
	nav.jump_next = false;
	bool back_hero = direction == SLIDE_BACK && nav.back_hero;
	nav.back_hero = false;
	const nav_screen_t *prepared = nav.prepared;
	nav.prepared = NULL;
	nav.shown = top->screen;
	nav.slide_coming = slide;
	if (slide) nav.bar_cur = bar_now(); /* the leaving page's, for the slide's status bar */
	if (left && left->hide && !slide) left->hide();
	for (int i = 0; i < SCR_COUNT; i++) {
		const nav_screen_t *o = nav.screens[i];
		if (o && i != top->screen && (!s || o->root != s->root) && !(slide && o->root == left->root)) {
			if (!lv_obj_has_flag(o->root, LV_OBJ_FLAG_HIDDEN)) {
				lv_obj_add_flag(o->root, LV_OBJ_FLAG_HIDDEN);
				rows_art_release_under(o->root);
			}
		}
	}
	/* Every committed swipe and settle ends here (through nav_back / nav_forward). */
	bool already_prepared = !slide && prepared && prepared == s;
	if (!already_prepared) bars_follow(s);
	mini_follow(s, slide ? left : NULL);
	if (!s) return;
	bool hero_open = slide && nav.hero_morph && direction == SLIDE_FORWARD && top->has_hero && top->scroll_y == 0 && s->hero_begin && s->hero_end;
	bool hero_close = slide && nav.hero_morph && direction == SLIDE_BACK && back_hero && left->hero_begin && left->hero_end;
	if (!hero_open && !hero_close) lv_obj_remove_flag(s->root, LV_OBJ_FLAG_HIDDEN);
	if (!already_prepared) prepare(top);
	if (!already_prepared && direction == SLIDE_BACK) rows_art_load_under(s->root);
	nav.slide_coming = false;
	if (slide) {
		nav.bar_prev = bar_now();
		nav.back_hero = back_hero;
		slide_start(left, s, direction);
		nav.back_hero = false;
	}
}

void nav_keep_scroll(void) {
	nav_entry_t *top = navstack_top(&nav.stack);
	const nav_screen_t *s = screen_of(top->screen);
	if (s && s->scroll_y) top->scroll_y = s->scroll_y();
}

/* Remembers where the current screen is scrolled to, before it is left, and its title (the
 * back label of the entry above it). */
static void save_scroll(void) {
	nav_entry_t *top = navstack_top(&nav.stack);
	const nav_screen_t *s = screen_of(top->screen);
	save_title(top, s);
	if (s && s->scroll_y) top->scroll_y = s->scroll_y();
	if (s && s->save_state) {
		s->save_state(top->state, sizeof top->state);
		top->has_state = true;
	}
}

static void go(screen_id_t id, intptr_t arg, const char *state, bool jump) {
	bool has_hero = nav.pend_hero && !jump;
	hero_rect_t hero_rect = nav.pend_hero_rect;
	nav.pend_hero = false;
	if (!nav.inited || !screen_of(id)) return;
	if (nav.cur) settle_finish();
	recapview_close(); /* a page opened from over the stories (the Control Panel, a jump): they close first */
	nav_entry_t entry = {.screen = id, .arg = arg, .has_state = state != NULL};
	if (has_hero) {
		entry.has_hero = true;
		entry.hero_x = (int16_t)hero_rect.x;
		entry.hero_y = (int16_t)hero_rect.y;
		entry.hero_s = (int16_t)hero_rect.size;
	}
	if (state) snprintf(entry.state, sizeof entry.state, "%s", state);
	save_scroll();
	if (jump) {
		bool folders = id == SCR_FOLDERS || id == SCR_FOLDERS2, files = id == SCR_FILES || id == SCR_FILES2;
		bool sp_list = id == SCR_SP_LIST || id == SCR_SP_LIST2;
		navstack_drop(&nav.stack, folders ? SCR_FOLDERS : files ? SCR_FILES : sp_list ? SCR_SP_LIST : id,
					  folders ? SCR_FOLDERS2 : files ? SCR_FILES2 : sp_list ? SCR_SP_LIST2 : id);
	}
	navstack_push(&nav.stack, entry);
	show_top(SLIDE_FORWARD);
}

void nav_go_state(screen_id_t id, intptr_t arg, const char *state) {
	go(id, arg, state, false);
}

void nav_jump_state(screen_id_t id, intptr_t arg, const char *state) {
	go(id, arg, state, true);
}

void nav_go(screen_id_t id, intptr_t arg) {
	nav_go_state(id, arg, NULL);
}

/* Back and Home first close an open sheet, then the recap's stories, then Now Playing: that is all they do then. */
static bool close_sheet(void) {
	if (sheet_is_open()) {
		sheet_close();
		return true;
	}
	if (recapview_is_open()) {
		recapview_close();
		return true;
	}
	if (nowplaying_is_open()) {
		nowplaying_close();
		return true;
	}
	return false;
}

void nav_back(void) {
	nav.pend_hero = false;
	if (close_sheet()) return;
	if (!nav.inited) return;
	if (nav.cur) settle_finish();
	if (nav.stack.depth <= 1) return;
	save_scroll();
	const nav_entry_t *leaving = navstack_top(&nav.stack);
	const nav_screen_t *top = screen_of(leaving->screen);
	if (top && top->up && top->up()) return;
	if (leaving->has_hero) {
		nav.back_hero = true;
		nav.back_hero_rect = (hero_rect_t){leaving->hero_x, leaving->hero_y, leaving->hero_s};
	}
	navstack_back(&nav.stack);
	show_top(SLIDE_BACK);
}

void nav_back_past(screen_id_t a, screen_id_t b) {
	nav_back_past3(a, b, b);
}

void nav_back_past3(screen_id_t a, screen_id_t b, screen_id_t c) {
	nav.pend_hero = false;
	if (close_sheet()) return;
	if (!nav.inited) return;
	if (nav.cur) settle_finish();
	if (nav.stack.depth <= 1) return;
	save_scroll();
	do {
		navstack_back(&nav.stack);
		screen_id_t id = navstack_top(&nav.stack)->screen;
		if (id != a && id != b && id != c) break;
	} while (nav.stack.depth > 1);
	show_top(SLIDE_BACK);
}

bool nav_can_forward(void) {
	return nav.inited && nav.stack.depth < nav.stack.count;
}

void nav_forward(void) {
	nav.pend_hero = false;
	if (close_sheet() || !nav.inited) return;
	if (nav.cur) settle_finish();
	if (!nav_can_forward()) return;
	save_scroll();
	navstack_forward(&nav.stack);
	show_top(SLIDE_FORWARD);
}

void nav_drop_forward(void) {
	if (nav.inited) nav.stack.count = nav.stack.depth;
}

size_t nav_depth(void) {
	return nav.stack.depth;
}

void nav_home(void) {
	nav.pend_hero = false;
	if (close_sheet()) return;
	if (!nav.inited) return;
	if (nav.home_stop != SCR_COUNT && navstack_top(&nav.stack)->screen == (int)nav.home_stop) return; /* there */
	if (nav.cur) settle_finish();
	save_scroll();
	if (nav.home_stop == SCR_COUNT) {
		navstack_home(&nav.stack);
	} else if (!navstack_back_to(&nav.stack, nav.home_stop)) { /* dropped from a full history */
		navstack_home(&nav.stack);
		navstack_push(&nav.stack, (nav_entry_t){.screen = nav.home_stop});
	}
	show_top(SLIDE_BACK);
}

void nav_set_home_stop(screen_id_t id) {
	nav.home_stop = id;
	navstack_pin(&nav.stack, id == SCR_COUNT ? -1 : (int)id); /* nor does a full history drop it */
}

/* ---- header ---------------------------------------------------------------- */

#define HEADERS_MAX 96     /* the app makes about 60 */
#define BACK_ICON_X 8      /* the chevron's x in the back target */
#define BACK_LABEL_MAX 160 /* the back label's widest */
#define BACK_LABEL_MIN 48  /* a back label cut narrower than this is left out: the chevron alone */
#define BACK_PAD 16        /* balance the chevron inset plus the blank space inside its glyph */
#define TITLE_GAP 8        /* between the title and a side's target, on each side */

typedef struct {
	lv_obj_t *bar, *title, *back, *back_label, *hairline;
	lv_obj_t *scroller;  /* nav_header_track's, or NULL */
	int32_t label_x;     /* the back label's x: after the chevron */
	int32_t right_w;     /* the screen's own icons at the right end */
	int32_t title_full, back_full; /* the two texts' widths uncut */
	bool show_title, show_back; /* nav_header_set_labels */
	bool large;          /* the page has a large title: the small one waits for the scroll */
	int32_t large_at;    /* nav_header_set_large_title_at; 0: KIT_LARGE_TITLE_H */
	bool title_up;       /* the small title's state as last laid out */
	int32_t line_at;     /* nav_header_set_line_at: the scroll from which the hairline shows; 0: any */
	bool clear;          /* nav_header_set_clear: over a backdrop */
	style_ink_t ink, ink_right; /* nav_header_set_ink */
	char text[NAV_TITLE_MAX]; /* the title in full: a DOTS label cuts its own text to "..." */
} header_t;

/* Every live header; a slot is free while its bar is NULL. */
static header_t headers[HEADERS_MAX];

static header_t *header_find(lv_obj_t *bar) {
	for (int i = 0; bar && i < HEADERS_MAX; i++)
		if (headers[i].bar == bar) return &headers[i];
	return NULL;
}

/* The header nav_header made on root, or NULL. */
static header_t *header_on(lv_obj_t *root) {
	for (int i = 0; root && i < HEADERS_MAX; i++)
		if (headers[i].bar && lv_obj_get_parent(headers[i].bar) == root) return &headers[i];
	return NULL;
}

/* Copies at most NAV_TITLE_MAX - 1 bytes, cut between characters. */
static void copy_title(char *out, const char *in) {
	utf8_copy(out, NAV_TITLE_MAX, in);
}

static void set_shown(lv_obj_t *o, bool shown) {
	if (shown) lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
	else lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
}

/* A label's text width uncut, in its own font. */
static int32_t text_width(lv_obj_t *label, const char *text) {
	return lv_text_get_width(text, (uint32_t)strlen(text), lv_obj_get_style_text_font(label, LV_PART_MAIN),
		lv_obj_get_style_text_letter_space(label, LV_PART_MAIN));
}

/* Whether the small title shows: not while a large title is on the page and still in view. */
static bool title_wanted(const header_t *h) {
	return h->show_title && !(h->large && (!h->scroller || lv_obj_get_scroll_y(h->scroller) < (h->large_at ? h->large_at : KIT_LARGE_TITLE_H)));
}

/* The title wins, the back label gives way (spec 6.2). The title is as wide as its text, up to
 * the room left between the sides: at least a KIT_BAR_TARGET back target at the left (when there is one)
 * and the screen's icons at the right, mirrored so it stays centred, with TITLE_GAP on each side.
 * The back label then takes what is left beside the title, up to its text's width and
 * BACK_LABEL_MAX; cut below BACK_LABEL_MIN, it is left out and the chevron stands alone. The
 * target spans the chevron and the label, and is never narrower than KIT_BAR_TARGET. */
static void layout(header_t *h) {
	int32_t side = h->back && h->right_w < KIT_BAR_TARGET ? KIT_BAR_TARGET : h->right_w;
	int32_t room = SCREEN_W - 2 * side - 2 * TITLE_GAP;
	bool title_up = title_wanted(h);
	h->title_up = title_up;
	int32_t title_w = title_up ? h->title_full : 0;
	if (title_w > room) title_w = room;
	if (title_w < 0) title_w = 0;
	lv_obj_set_width(h->title, title_w);
	set_shown(h->title, title_up);
	if (!h->back) return;

	int32_t w = h->back_full;
	int32_t beside = (SCREEN_W - title_w) / 2 - TITLE_GAP - h->label_x - BACK_PAD;
	if (w > BACK_LABEL_MAX) w = BACK_LABEL_MAX;
	if (w > beside) w = beside;
	bool label = h->show_back && w > 0 && (w == h->back_full || w >= BACK_LABEL_MIN);
	int32_t end = h->label_x + w + BACK_PAD;
	lv_obj_set_width(h->back_label, label ? w : 0);
	set_shown(h->back_label, label);
	lv_obj_set_width(h->back, label && end > KIT_BAR_TARGET ? end : KIT_BAR_TARGET);
}

static void set_back_label(header_t *h, const char *text) {
	lv_label_set_text(h->back_label, text);
	h->back_full = text_width(h->back_label, text);
	layout(h);
}

/* Labels the back target of the entry's screen with the title of the entry under it: the one
 * saved when that entry was last left or, when there is none, what its screen's header says.
 * Home, at the bottom, has nothing under it. */
static void label_back(const nav_entry_t *entry) {
	const nav_screen_t *s = screen_of(entry->screen);
	header_t *h = s ? header_on(s->root) : NULL;
	if (!h || !h->back) return;
	size_t i = (size_t)(entry - nav.stack.e);
	const char *t = "";
	if (i > 0) {
		const nav_entry_t *below = &nav.stack.e[i - 1];
		t = below->title;
		if (!t[0]) {
			const nav_screen_t *b = screen_of(below->screen);
			header_t *bh = b ? header_on(b->root) : NULL;
			if (bh) t = bh->text;
		}
	}
	set_back_label(h, t);
}

/* Each entry keeps its own title: a screen's one header shows only the route bound last (the
 * Folders levels share two, Album and Artist one each). */
static void save_title(nav_entry_t *entry, const nav_screen_t *s) {
	header_t *h = s ? header_on(s->root) : NULL;
	copy_title(entry->title, h ? h->text : "");
}

static void on_back_click(lv_event_t *e) {
	(void)e;
	nav_back();
}

static void on_back_long(lv_event_t *e) {
	(void)e;
	nav_home();
}

/* Shows the hairline while the tracked scroller is scrolled down at all. It comes to the front
 * of the bar when it shows, over anything the screen added there. */
static void update_hairline(header_t *h) {
	bool down = h->scroller && lv_obj_get_scroll_y(h->scroller) > h->line_at;
	if (down != lv_obj_has_flag(h->hairline, LV_OBJ_FLAG_HIDDEN)) return; /* already right */
	if (down) {
		lv_obj_move_foreground(h->hairline);
		lv_obj_remove_flag(h->hairline, LV_OBJ_FLAG_HIDDEN);
	} else {
		lv_obj_add_flag(h->hairline, LV_OBJ_FLAG_HIDDEN);
	}
}

static void on_tracked_scroll(lv_event_t *e) {
	header_t *h = lv_event_get_user_data(e);
	nav.scrolled = h->scroller; /* it invalidates itself right after this event: on_invalidate */
	update_hairline(h);
	if (h->large && title_wanted(h) != h->title_up) layout(h);
}

/* The tracked scroller is going: the header forgets it. */
static void on_tracked_delete(lv_event_t *e) {
	header_t *h = lv_event_get_user_data(e);
	if (nav.scrolled == h->scroller) nav.scrolled = NULL;
	h->scroller = NULL;
	update_hairline(h);
	if (h->large) layout(h);
}

static void untrack(header_t *h) {
	if (!h->scroller) return;
	lv_obj_remove_event_cb_with_user_data(h->scroller, on_tracked_scroll, h);
	lv_obj_remove_event_cb_with_user_data(h->scroller, on_tracked_delete, h);
	if (nav.scrolled == h->scroller) nav.scrolled = NULL;
	h->scroller = NULL;
}

/* The bar is going: a scroller it tracked forgets it, and its slot is free. */
static void on_header_delete(lv_event_t *e) {
	header_t *h = header_find(lv_event_get_current_target_obj(e));
	if (!h) return;
	untrack(h);
	memset(h, 0, sizeof *h);
}

lv_obj_t *nav_header(lv_obj_t *root, const char *title, bool back) {
	if (!title) title = "";
	lv_obj_t *bar = lv_obj_create(root);
	lv_obj_remove_style_all(bar);
	lv_obj_set_pos(bar, 0, 0);
	lv_obj_set_size(bar, SCREEN_W, KIT_TOPBAR_H);
	lv_obj_remove_flag(bar, LV_OBJ_FLAG_SCROLLABLE);

	/* With no free slot the bar is still made, but nav cannot find it again: no back label,
	 * the title as made, no hairline. */
	header_t spare, *h = NULL;
	for (int i = 0; !h && i < HEADERS_MAX; i++)
		if (!headers[i].bar) h = &headers[i];
	if (!h) {
		fprintf(stderr, "nav_header: error: more than %d headers: \"%s\" has no back label, title updates or hairline\n",
		        HEADERS_MAX, title);
		h = &spare;
	}
	memset(h, 0, sizeof *h);
	h->bar = bar;
	h->show_title = h->show_back = true;
	copy_title(h->text, title);

	h->title = kit_label(bar, type_title, ROLE_TEXT, 0);
	lv_obj_set_style_text_align(h->title, LV_TEXT_ALIGN_CENTER, 0);
	lv_label_set_text(h->title, title);
	h->title_full = text_width(h->title, title);
	lv_obj_align(h->title, LV_ALIGN_CENTER, 0, 0);

	if (back) {
		lv_obj_t *b = lv_obj_create(bar);
		lv_obj_remove_style_all(b); /* transparent until pressed */
		lv_obj_set_pos(b, 0, 0);
		lv_obj_set_size(b, KIT_BAR_TARGET, KIT_TOPBAR_H);
		lv_obj_set_style_radius(b, KIT_R_BUTTON, 0);
		style_apply(b, PROP_BG, ROLE_SURFACE, LV_STATE_PRESSED);
		lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLLABLE);
		lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
		lv_obj_add_event_cb(b, on_back_click, LV_EVENT_CLICKED, NULL);
		lv_obj_add_event_cb(b, on_back_long, LV_EVENT_LONG_PRESSED, NULL);
		lv_obj_align(kit_icon(b, &icons_r32, ICON_CARET_LEFT, ROLE_HEADER), LV_ALIGN_LEFT_MID, BACK_ICON_X, 0);
		h->label_x = BACK_ICON_X + lv_text_get_width(ICON_CARET_LEFT, (uint32_t)strlen(ICON_CARET_LEFT), &icons_r32, 0);
		h->back_label = kit_label(b, type_label, ROLE_HEADER, 0);
		lv_obj_align(h->back_label, LV_ALIGN_LEFT_MID, h->label_x, 0);
		h->back = b;
	}
	h->hairline = kit_hairline(bar, 0, KIT_TOPBAR_H - 1, SCREEN_W, ROLE_SEP);
	lv_obj_add_flag(h->hairline, LV_OBJ_FLAG_HIDDEN);
	layout(h);
	if (h != &spare) lv_obj_add_event_cb(bar, on_header_delete, LV_EVENT_DELETE, NULL);
	return bar;
}

void nav_header_set_right(lv_obj_t *header, int32_t right_w) {
	header_t *h = header_find(header);
	if (!h) return;
	h->right_w = right_w > 0 ? right_w : 0;
	layout(h);
}

void nav_header_set_title(lv_obj_t *header, const char *title) {
	header_t *h = header_find(header);
	if (!h) return;
	if (!title) title = "";
	copy_title(h->text, title);
	nav_header_show_as(header, title);
}

void nav_header_show_as(lv_obj_t *header, const char *text) {
	header_t *h = header_find(header);
	if (!h) return;
	lv_label_set_text(h->title, text);
	h->title_full = text_width(h->title, text);
	layout(h);
}

void nav_header_set_labels(lv_obj_t *header, bool title, bool back_label) {
	header_t *h = header_find(header);
	if (!h) return;
	h->show_title = title;
	h->show_back = back_label;
	layout(h);
}

void nav_header_set_large_title(lv_obj_t *header, bool large) {
	header_t *h = header_find(header);
	if (!h) return;
	h->large = large;
	layout(h);
}

void nav_header_set_large_title_at(lv_obj_t *header, int32_t y) {
	header_t *h = header_find(header);
	if (!h || h->large_at == y) return;
	h->large_at = y;
	layout(h);
}

void nav_header_set_line_at(lv_obj_t *header, int32_t y) {
	header_t *h = header_find(header);
	if (!h || h->line_at == y) return;
	h->line_at = y;
	update_hairline(h);
}

void nav_header_track(lv_obj_t *header, lv_obj_t *scroller) {
	header_t *h = header_find(header);
	if (!h) return;
	untrack(h);
	if (scroller) {
		h->scroller = scroller;
		lv_obj_add_event_cb(scroller, on_tracked_scroll, LV_EVENT_SCROLL, h);
		lv_obj_add_event_cb(scroller, on_tracked_delete, LV_EVENT_DELETE, h);
	}
	update_hairline(h);
	if (h->large) layout(h);
}

/* The bar's parts in its role (clear or not) and ink. */
static void paint_parts(header_t *h) {
	role_t r = h->clear ? ROLE_TEXT : ROLE_HEADER;
	style_apply_ink(h->title, PROP_TEXT, ROLE_TEXT, 0, h->ink);
	if (h->back) {
		style_apply_ink(lv_obj_get_child(h->back, 0), PROP_TEXT, r, 0, h->ink); /* the chevron */
		style_apply_ink(h->back_label, PROP_TEXT, r, 0, h->ink);
		style_apply_ink(h->back, PROP_BG, ROLE_SURFACE, LV_STATE_PRESSED, h->ink);
	}
	/* The screen's own icon buttons: every other child of the bar, its glyph the first child. */
	uint32_t n = lv_obj_get_child_count(h->bar);
	for (uint32_t i = 0; i < n; i++) {
		lv_obj_t *c = lv_obj_get_child(h->bar, (int32_t)i);
		if (c == h->title || c == h->back || c == h->hairline) continue;
		lv_obj_t *glyph = lv_obj_get_child(c, 0);
		if (!glyph || !lv_obj_check_type(glyph, &lv_label_class)) continue;
		style_apply_ink(glyph, PROP_TEXT, r, 0, h->ink_right);
		style_apply_ink(c, PROP_BG, ROLE_SURFACE, LV_STATE_PRESSED, h->ink_right);
	}
}

void nav_header_set_clear(lv_obj_t *header, bool clear) {
	header_t *h = header_find(header);
	if (!h || h->clear == clear) return;
	h->clear = clear;
	paint_parts(h);
}

void nav_header_set_ink(lv_obj_t *header, style_ink_t ink, style_ink_t right) {
	header_t *h = header_find(header);
	if (!h || (h->ink == ink && h->ink_right == right)) return;
	h->ink = ink;
	h->ink_right = right;
	paint_parts(h);
}

role_t nav_header_icon_role(lv_obj_t *header) {
	header_t *h = header_find(header);
	return h && h->clear ? ROLE_TEXT : ROLE_HEADER;
}

const char *nav_header_title(lv_obj_t *header) {
	header_t *h = header_find(header);
	return h ? h->text : "";
}

/* ---- interactive Back / Forward -------------------------------------------- */

/* Back reveals the destination below; Forward brings it over from the right. A redraw starts at the top object that
 * covers all of an area, so moving the roots the usual way, their old and new places one area, starts at the screen and
 * paints both pages over each other. Instead the part each page shows is its own area, starting at that page's root;
 * and the status bar and the mini player, opaque and unchanged, are left out. The page on top begins at the seam, and
 * dx in 0..SCREEN_W leaves no gap between the two (the swipe's dx and the settle's stay in it). */
static void drag_place(int32_t dx) {
	if (nav.same_root) return; /* one root cannot draw two route states at once */
	bool back = nav.direction > 0;
	int32_t cur_x = back ? dx : -dx / 3, prev_x = back ? (dx - SCREEN_W) / 3 : SCREEN_W - dx;
	int32_t seam = back ? dx : SCREEN_W - dx;
	/* The status bar's background moves with each page too: the page under the seam's left, the other's right. */
	nav.bar_cur.x = cur_x;
	nav.bar_prev.x = prev_x;
	/* Two plain pages of one colour (most of the app) look the same split or not: the bar is left as it is. */
	if (nav.bar_cur.img || nav.bar_prev.img || nav.bar_cur.role != nav.bar_prev.role ||
	    nav.bar_cur.fullscreen != nav.bar_prev.fullscreen)
		statusbar_split(seam, back ? &nav.bar_prev : &nav.bar_cur, back ? &nav.bar_cur : &nav.bar_prev);
	if (lv_obj_get_style_x(nav.cur, 0) == cur_x && lv_obj_get_style_x(nav.prev, 0) == prev_x) return;
	lv_obj_t *screen = lv_obj_get_screen(nav.cur);
	lv_display_t *d = lv_obj_get_display(nav.cur);
	lv_obj_update_layout(screen); /* anything else that was due invalidates as usual */
	lv_display_enable_invalidation(d, false);
	lv_obj_set_x(nav.cur, cur_x);
	lv_obj_set_x(nav.prev, prev_x);
	lv_obj_update_layout(screen);
	lv_display_enable_invalidation(d, true);
	int32_t top = (nav.bar_cur.fullscreen || nav.bar_prev.fullscreen) ? 0 : KIT_STATUS_H;
	int32_t bottom = minibar_top() - 1;
	lv_area_t under = {0, top, seam - 1, bottom}, over = {seam, top, SCREEN_W - 1, bottom};
	lv_obj_invalidate_area(screen, &under);
	lv_obj_invalidate_area(screen, &over);
}

static void anim_x(void *var, int32_t v) {
	(void)var;
	if (nav.sliding && v > 0) nav.slide_moved = true;
	if (nav.hero.active) heromorph_step(&nav.hero, v);
	else drag_place(v);
}

/* Back: the destination just under the page it reveals; Forward: just over it. Only ever among the page roots,
 * which stay under what the screen holds above them (the status bar, the mini player, Now Playing, all made after
 * them): a page in front of everything would cover the mini player and take its taps. */
static void place_order(lv_obj_t *cur, lv_obj_t *dest, int direction) {
	int32_t i = lv_obj_get_index(cur), p = lv_obj_get_index(dest);
	if (direction > 0 ? p > i : p < i) lv_obj_move_to_index(dest, i);
}

/* Tries to start a shared-element cover hero morph for this transition; false falls back to the horizontal slide. */
static bool try_hero(const nav_screen_t *left, const nav_screen_t *to, int direction) {
	if (!nav.hero_morph) return false;
	bool closing = direction == SLIDE_BACK;
	const nav_screen_t *morph_scr = NULL;
	hero_rect_t src = {0};
	if (!closing) {
		const nav_entry_t *top = navstack_top(&nav.stack);
		if (!top->has_hero || top->scroll_y != 0 || !to->hero_begin || !to->hero_end) return false;
		morph_scr = to;
		src = (hero_rect_t){top->hero_x, top->hero_y, top->hero_s};
	} else {
		if (!nav.back_hero || !left->hero_begin || !left->hero_end) return false;
		morph_scr = left;
		src = nav.back_hero_rect;
	}
	/* Full viewport including y = 0..KIT_STATUS_H-1 so the rounded card sweeps seamlessly behind status bar icons. */
	lv_area_t view = {0, 0, SCREEN_W - 1, minibar_top() - 1};
	const statusbar_page_t *other_bar = closing ? &nav.bar_prev : &nav.bar_cur;
	lv_obj_t *under_root = closing ? to->root : left->root;
	hero_target_t target = {.from_size = src.size};
	lv_display_t *d = lv_obj_get_display(morph_scr->root);
	lv_display_enable_invalidation(d, false);
	bool ok = morph_scr->hero_begin(&target);
	lv_display_enable_invalidation(d, true);
	if (!ok) return false;
	if (!heromorph_begin(&nav.hero, morph_scr->root, under_root, src, &target, view, other_bar, closing)) {
		lv_display_enable_invalidation(d, false);
		morph_scr->hero_end();
		lv_display_enable_invalidation(d, true);
		return false;
	}
	nav.hero_scr = morph_scr;
	return true;
}

/* The swipe's picture, on its own: over a whole width in SETTLE_MS, moving from the next frame. */
static void slide_start(const nav_screen_t *left, const nav_screen_t *to, int direction) {
	nav.sliding = true;
	nav.slide_moved = false;
	nav.slide_left = left;
	nav.same_root = false;
	nav.direction = direction;
	nav.cur = left->root;
	nav.prev = to->root;
	nav.preview = NULL;
	place_order(nav.cur, nav.prev, direction);
	bool hero = try_hero(left, to, direction);
	if (!hero) lv_obj_remove_flag(to->root, LV_OBJ_FLAG_HIDDEN);
	lv_anim_t a;
	lv_anim_init(&a);
	lv_anim_set_var(&a, &nav);
	lv_anim_set_exec_cb(&a, anim_x);
	lv_anim_set_values(&a, 0, hero ? 1024 : SCREEN_W);
	lv_anim_set_duration(&a, hero ? heromorph_duration_ms(nav.hero.closing) : SETTLE_MS);
	lv_anim_set_path_cb(&a, hero ? lv_anim_path_linear : lv_anim_path_ease_out);
	lv_anim_set_completed_cb(&a, settle_done);
	/* The next frame already shows a step: otherwise it would show what the panel has now, a frame of lag on a tap. */
	a.act_time = SLIDE_FIRST_STEP_MS;
	lv_anim_start(&a); /* places that step */
	nav.slide_moved = false; /* placed, not shown yet: a page pushed on this one still arrives at once */
}

/* Ends a slide, wherever it is: the page that left goes, and hears it. A page's hide can undo what the next page's
 * show began (Spotify's family, the keyboard), so the show runs again after it, as at a swipe's end. A backdrop page's
 * hide undoes nothing (it lets go of its buffer only). */
static void slide_finish(void) {
	const nav_screen_t *left = nav.slide_left;
	const nav_entry_t *top = navstack_top(&nav.stack);
	lv_obj_t *hid = nav.cur, *kept = nav.prev;
	lv_anim_delete(&nav, anim_x);
	statusbar_unsplit(); /* the arriving page's, before the leaving page lets go of its slice */
	if (nav.hero.active) {
		bool hide_root = nav.hero.closing; /* closing: nav.cur is morph_root; opening: nav.prev is morph_root */
		heromorph_end(&nav.hero, hide_root);
		if (nav.hero_scr && nav.hero_scr->hero_end) nav.hero_scr->hero_end();
		nav.hero_scr = NULL;
		if (!hide_root) lv_obj_add_flag(nav.cur, LV_OBJ_FLAG_HIDDEN);
	} else {
		lv_obj_set_x(nav.prev, 0);
		lv_obj_set_x(nav.cur, 0);
		lv_obj_add_flag(nav.cur, LV_OBJ_FLAG_HIDDEN);
	}
	nav.cur = nav.prev = NULL;
	nav.sliding = false;
	nav.slide_left = NULL;
	mini_follow(screen_of(top->screen), NULL);
	if (hid && hid != kept && lv_obj_has_flag(hid, LV_OBJ_FLAG_HIDDEN)) rows_art_release_under(hid);
	if (left && left->hide) {
		left->hide();
		if (!left->backdrop) prepare(top);
	}
}

/* Ends a drag or its settling, wherever it is: both roots back at x 0 and the
 * previous one hidden (show_top shows it again if it becomes the top). */
static void drag_stop(void) {
	if (!nav.cur) return;
	lv_anim_delete(&nav, anim_x);
	statusbar_unsplit(); /* before the preview's hide or the stayed page's rebind */
	if (nav.hero.active) {
		bool hide_root = nav.sliding ? !nav.hero.closing : nav.commit;
		heromorph_end(&nav.hero, hide_root);
		if (nav.hero_scr && nav.hero_scr->hero_end) nav.hero_scr->hero_end();
		nav.hero_scr = NULL;
	}
	lv_obj_t *hid = NULL;
	if (nav.prepared) {
		lv_obj_add_flag(nav.cur, LV_OBJ_FLAG_HIDDEN); /* move back off-screen without invalidating prev */
		if (nav.cur != nav.prev) hid = nav.cur;
	}
	lv_obj_set_x(nav.cur, 0);
	if (nav.prev) {
		lv_obj_set_x(nav.prev, 0);
		if (!nav.prepared) {
			lv_obj_add_flag(nav.prev, LV_OBJ_FLAG_HIDDEN);
			if (nav.prev != nav.cur) hid = nav.prev;
		}
	}
	if (hid && lv_obj_has_flag(hid, LV_OBJ_FLAG_HIDDEN)) rows_art_release_under(hid);
	if (nav.preview && !nav.commit && nav.preview->hide) nav.preview->hide();
	nav.preview = NULL; /* the swipe is over: the bars are the stayed page's again (pagebg's view_on_top) */
	if (!nav.commit) {
		const nav_screen_t *stayed = nav_current();
		bars_follow(stayed); /* a cancelled swipe: the bars go back to the page that stayed */
		mini_follow(stayed, NULL);
		if (stayed && stayed->swipe_cancelled) stayed->swipe_cancelled();
	}
	nav.cur = nav.prev = NULL;
}

/* Ends a settle at its selected history destination, or a slide. A second navigation before a slide's first step
 * (the DAC page's two pushes, a picker's levels) arrives at once: nothing of the first was seen. */
static void settle_finish(void) {
	if (nav.sliding) {
		nav.jump_next = !nav.slide_moved;
		slide_finish();
		return;
	}
	bool commit = nav.commit;
	int direction = nav.direction;
	const nav_screen_t *cur = nav_current();
	bool keep_prepared = commit && !nav.same_root && nav.preview && cur &&
		!(direction > 0 && cur->up) && (!cur->hide || cur->backdrop) &&
		!sheet_is_open() && !recapview_is_open() && !nowplaying_is_open();
	if (keep_prepared) nav.prepared = nav.preview;
	drag_stop();
	if (commit) {
		nav.jump_next = true; /* the swipe has shown the slide */
		if (direction > 0) nav_back();
		else nav_forward();
		nav.jump_next = false;
		mini_follow(nav_current(), NULL); /* the page may have stayed: what opened meanwhile closed instead */
	}
	nav.prepared = NULL;
}

static void settle_done(lv_anim_t *a) {
	(void)a;
	settle_finish();
}

static void drag_begin(int32_t dx, int32_t dy) {
	/* Horizontal navigation owns the touch even when this direction has no
	 * destination: a swipe must never turn into a row click on release. */
	lv_indev_t *pointer = lv_indev_active();
	if (pointer) {
		lv_indev_reset(pointer, NULL);
		lv_indev_wait_release(pointer);
	}
	if (nav.cur) settle_finish();
	int direction = nav.swipe.direction;
	if (direction < 0 && nav.np_swipe) {
		nav.np_drag = nowplaying_side_begin(dx);
		return;
	}
	if (direction > 0 ? nav.stack.depth <= 1 : !nav_can_forward()) return;
	const nav_screen_t *cur = nav_current();
	if (direction > 0 && cur && (cur == nav.no_back || cur->no_swipe_back)) return; /* the touch is owned; nothing moves */
	save_scroll();
	const nav_entry_t *leaving = navstack_top(&nav.stack);
	const nav_entry_t *entry = &nav.stack.e[direction > 0 ? nav.stack.depth - 2 : nav.stack.depth];
	const nav_screen_t *dest = screen_of(entry->screen);
	if (!cur || !dest) return;
	touch_set_gesture_active(true);
	nav.direction = direction;
	nav.commit = false;
	nav.same_root = dest->root == cur->root;
	nav.cur = cur->root;
	nav.prev = nav.same_root ? NULL : dest->root;
	nav.preview = nav.same_root ? NULL : dest;
	nav.bar_cur = bar_now();
	/* The bars take the destination's page from the first pixel, and go back if it is cancelled. The same root (album
	 * B over album A) moves nothing while dragged: its bars stay until the commit binds it again. */
	if (!nav.same_root) bars_follow(dest);
	mini_follow(cur, dest);
	if (nav.prev) {
		prepare(entry); /* bind once, before moving either page */
		rows_art_load_under(dest->root);
		nav.bar_prev = bar_now();
		place_order(nav.cur, nav.prev, direction);
		if (direction > 0 && nav.hero_morph && !cur->up && leaving->has_hero && cur->hero_begin && cur->hero_end) {
			hero_rect_t src = {leaving->hero_x, leaving->hero_y, leaving->hero_s};
			lv_area_t view = {0, 0, SCREEN_W - 1, minibar_top() - 1};
			hero_target_t target = {.from_size = src.size};
			lv_display_t *d = lv_obj_get_display(cur->root);
			lv_display_enable_invalidation(d, false);
			bool ok = cur->hero_begin(&target);
			lv_display_enable_invalidation(d, true);
			if (ok) {
				if (heromorph_begin(&nav.hero, cur->root, dest->root, src, &target, view, &nav.bar_prev, true)) {
					nav.hero_scr = cur;
					heromorph_drag(&nav.hero, dx, dy);
					return;
				}
				lv_display_enable_invalidation(d, false);
				cur->hero_end();
				lv_display_enable_invalidation(d, true);
			}
		}
		lv_obj_remove_flag(nav.prev, LV_OBJ_FLAG_HIDDEN);
	}
	drag_place(dx);
}

/* Slides the current root to x 480 (commit) or back to 0, at a whole width per SETTLE_MS;
 * an interactive hero drag folds directly into the source cover slot (commit) or springs back (cancel). */
static void drag_settle(int32_t dx, bool commit) {
	if (dx > SCREEN_W) dx = SCREEN_W;
	nav.commit = commit;
	lv_anim_t a;
	lv_anim_init(&a);
	lv_anim_set_var(&a, &nav);
	lv_anim_set_exec_cb(&a, anim_x);
	if (nav.hero.active) {
		uint32_t ms = heromorph_begin_settle(&nav.hero, commit);
		lv_anim_set_values(&a, 0, 1024);
		lv_anim_set_duration(&a, ms);
		lv_anim_set_path_cb(&a, lv_anim_path_linear);
	} else {
		int32_t to = commit ? SCREEN_W : 0;
		lv_anim_set_values(&a, dx, to);
		lv_anim_set_duration(&a, nav.same_root ? 1 : (uint32_t)abs(to - dx) * SETTLE_MS / SCREEN_W);
		lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
	}
	lv_anim_set_completed_cb(&a, settle_done);
	a.act_time = SLIDE_FIRST_STEP_MS; /* the next frame moves on from where the finger left it */
	lv_anim_start(&a);
}

/* Every pointer reading: horizontal content gestures navigate history;
 * the header, mini player and visible A-Z strip keep their own touch. */
static void on_touch(bool pressed, int32_t x, int32_t y, uint32_t now, void *ud) {
	(void)ud;
	nav.touch_x = x;
	nav.touch_y = y;
	if (!pressed) nav.swallow = false;
	if (powerpage_touch(pressed, x, y, now)) { /* the power page is over everything, the lock and the volume pop-up included */
		nav.touch_down = pressed;
		return;
	}
	if (ui_volume_touch(pressed, x, y, now)) { /* the volume pop-up is over everything else: a drag on it is its own */
		nav.touch_down = pressed;
		return;
	}
	if (ui_toast_touch(pressed, x, y)) { /* a toast's Undo: the page under it does not move */
		nav.touch_down = pressed;
		return;
	}
	if (lockscreen_touch(pressed, x, y, now)) { /* the lock first: nothing under it moves, no panel pull */
		nav.touch_down = pressed;
		return;
	}
	if (nav.swallow) return;
	if (recapview_touch(pressed, x, y, now)) { /* then the recap's stories: nothing under them moves, no panel pull */
		nav.touch_down = pressed;
		return;
	}
	if (cpanel_touch(pressed, x, y, now)) { /* then the Control Panel: nothing moves under it */
		nav.touch_down = pressed;
		return;
	}
	if (sheet_touch(pressed, x, y, now)) { /* then an open sheet: a swipe down on it closes it */
		nav.touch_down = pressed;
		return;
	}
	if (nav.override && nav.override(pressed, x, y, now)) {
		nav.touch_down = pressed;
		return;
	}
	if (!nav.override) {
		/* The bar's two gestures, a swipe up and a sideways skip, both hear every reading: each lets go of a touch
		 * the other locked, and needs its release to be ready for the next. */
		bool skip = minibar_touch(pressed, x, y, now);
		bool pull = nowplaying_pull_up(pressed, x, y, now);
		if (skip || pull) {
			int32_t dx;
			if (!pressed) swipe_feed(&nav.swipe, false, x, y, now, &dx); /* the page's swipe (it never locked): idle again */
			nav.touch_down = pressed;
			return;
		}
	}
	if (pressed && !nav.touch_down) {
		trackswipe_press();
		/* Resolve a released gesture before LVGL dispatches a new press.
		 * Otherwise a row callback could set destination state, then have
		 * nav_go's pending-settle completion overwrite it with an old route. */
		if (nav.cur && lv_anim_get(&nav, anim_x)) {
			settle_finish();
			nav.jump_next = false; /* what this press opens slides */
			lv_obj_update_layout(nav.parent); /* hit-test the settled positions immediately */
		}
		const nav_screen_t *s = nav_current();
		bool strip = s && s->azstrip && !lv_obj_has_flag(s->azstrip, LV_OBJ_FLAG_HIDDEN);
		/* The A-Z strip's column and a shown fast-scroll bar's column are not the page's to swipe. */
		nav.swipe.zone_right = strip ? SCREEN_W - AZSTRIP_W : SCREEN_W;
		if (vlist_fastscroll_at(x, y)) nav.swipe.zone_right = 0;
		/* Hidden mini players leave the bottom band available to page gestures. */
		nav.swipe.zone_bottom = minibar_shown() ? KIT_MINI_Y : SCREEN_H;
		nav.swipe.zone_top = s && s->bar_low ? KIT_STATUS_H : KIT_STATUS_H + KIT_TOPBAR_H;
		nav.own_touch = s && s->owns_touch && s->owns_touch(x, y);
	}
	nav.touch_down = pressed;
	if (nav.own_touch) { /* a slider's drag: not a swipe */
		if (!pressed) nav.own_touch = false;
		return;
	}
	int32_t dx;
	if (trackswipe_touch(pressed, x, y, now)) { /* a track's title: its swipe, not the page's */
		swipe_feed(&nav.swipe, false, x, y, now, &dx); /* which never locked: idle again */
		return;
	}
	swipe_action_t act = swipe_feed(&nav.swipe, pressed, x, y, now, &dx);
	if (act == SWIPE_BEGIN) {
		if (close_sheet()) { /* the swipe closes the sheet and moves nothing */
			lv_indev_t *pointer = lv_indev_active();
			if (pointer) {
				lv_indev_reset(pointer, NULL);
				lv_indev_wait_release(pointer);
			}
			return;
		}
		drag_begin(dx, y - nav.swipe.y0);
	} else if (nav.np_drag) {
		if (act == SWIPE_MOVE) {
			nowplaying_side_drag(dx);
		} else {
			nav.np_drag = false;
			nowplaying_side_end(act == SWIPE_COMMIT);
		}
	} else if (nav.cur && !lv_anim_get(&nav, anim_x)) { /* a drag of ours, not yet settling */
		if (act == SWIPE_MOVE) {
			if (nav.hero.active) heromorph_drag(&nav.hero, dx, y - nav.swipe.y0);
			else drag_place(dx > SCREEN_W ? SCREEN_W : dx);
		} else if (act == SWIPE_COMMIT || act == SWIPE_CANCEL) {
			if (nav.hero.active) heromorph_drag(&nav.hero, dx, y - nav.swipe.y0);
			drag_settle(dx, act == SWIPE_COMMIT);
		}
	}
}

void nav_cancel_touch(void) {
	if (!nav.touch_down) return;
	/* Every layer hears the release, not only the first that would take it: the panel's forget at screen off
	 * (cpanel_close_now, before the raise) has it swallow this one. A layer the touch was not on reads it as the
	 * idle release it hears every poll. */
	int32_t x = nav.touch_x, y = nav.touch_y;
	uint32_t now = lv_tick_get();
	ui_volume_touch(false, x, y, now);
	ui_toast_touch(false, x, y);
	powerpage_touch(false, x, y, now); /* a hold not over yet is let go */
	recapview_touch(false, x, y, now); /* a drag down settles */
	cpanel_touch(false, x, y, now);
	sheet_touch(false, x, y, now);
	if (nav.override) nav.override(false, x, y, now); /* Now Playing's drag settles */
	else {
		minibar_cancel_touch();
		nowplaying_pull_up(false, x, y, now);
	}
	nav.touch_down = nav.own_touch = false;
	trackswipe_cancel();
	if (nav.np_drag) {
		nav.np_drag = false;
		nowplaying_side_end(false);
	}
	swipes_reset(); /* the swipe: idle for the next press */
	if (nav.sliding) {
		slide_finish();
	} else if (nav.cur) { /* a page drag: back where it was at once (the raise is not a swipe's end) */
		nav.commit = false;
		drag_stop();
	}
}

void nav_let_go(void) {
	if (nav.touch_down) {
		nav_cancel_touch();
		touch_drop_press();
		touch_set_gesture_active(false);
		nav.swallow = true;
	}
	if (nav.cur) settle_finish();
}

/* A fresh recognizer for the content area, with the person's two switches applied. */
static void swipes_reset(void) {
	swipe_reset(&nav.swipe, KIT_STATUS_H + KIT_TOPBAR_H, KIT_MINI_Y, SCREEN_W);
	nav.swipe.allow_back = nav.swipe_back;
	nav.swipe.allow_forward = nav.np_swipe || nav.swipe_forward;
}

void nav_set_swipes(bool back, bool forward) {
	nav.swipe_back = back;
	nav.swipe_forward = forward;
	swipes_reset();
}

void nav_set_np_swipe(bool on) {
	nav.np_swipe = on;
	swipes_reset();
}

bool nav_np_swipe(void) {
	return nav.np_swipe;
}

bool nav_swipe_back(void) {
	return nav.swipe_back;
}

void nav_no_swipe_back(const nav_screen_t *scr) {
	nav.no_back = scr;
}

void nav_set_page_slide(bool on) {
	nav.page_slide = on;
}

bool nav_page_slide(void) {
	return nav.page_slide;
}

void nav_set_hero_morph(bool on) {
	nav.hero_morph = on;
}

bool nav_hero_morph(void) {
	return nav.hero_morph;
}

void nav_jump_next(void) {
	nav.jump_next = true;
}

void nav_hero_from_area(lv_area_t area) {
	int32_t w = area.x2 - area.x1 + 1, h = area.y2 - area.y1 + 1;
	int32_t size = w < h ? w : h;
	if (size < 16) return;
	nav.pend_hero = true;
	nav.pend_hero_rect = (hero_rect_t){.x = area.x1 + (w - size) / 2, .y = area.y1 + (h - size) / 2, .size = size};
}

void nav_hero_from(lv_obj_t *art) {
	if (!art || lv_obj_has_flag(art, LV_OBJ_FLAG_HIDDEN)) return;
	lv_area_t a;
	lv_obj_get_coords(art, &a);
	nav_hero_from_area(a);
}

/* An area across a bar's edge has no one object to start its redraw at but the screen, so it paints the screen, the
 * page and then the bar over them. Cut at the edges of what is opaque over the page, each part starts at what covers
 * it. Cutting changes no pixel: LVGL still finds what covers each part, and what it finds does not depend on the cut. */
static void on_invalidate(lv_event_t *e) {
	lv_display_t *d = lv_event_get_target(e);
	if (d->rendering_in_progress) return; /* a partial display's probe for a rounder: an area of no place on screen */
	lv_area_t *a = lv_event_get_param(e);
	int32_t np_top = nowplaying_top();
	/* A page's list scrolled: it runs under the mini player, opaque and unchanged, which so need not be redrawn. */
	if (nav.scrolled) {
		lv_area_t list;
		lv_obj_get_coords(nav.scrolled, &list);
		if (memcmp(a, &list, sizeof list) == 0) {
			if (a->y1 < minibar_top() && a->y2 >= minibar_top()) a->y2 = minibar_top() - 1;
			nav.scrolled = NULL;
		}
	}
	/* Ascending. Those of what slides over the page are cut at the refresh (cut_at_overlays). */
	const int32_t seams[] = {statusbar_is_hidden() ? 0 : KIT_STATUS_H, minibar_top()};
	int32_t panel = cpanel_opaque_bottom(), lock = lockscreen_opaque_bottom(), recap = recapview_opaque_top();
	for (size_t i = 0; i < sizeof seams / sizeof seams[0]; i++) {
		int32_t y = seams[i];
		if (y > np_top || y < panel || y < lock || (recap >= 0 && y > recap)) continue; /* beneath what is over the page */
		if (y <= a->y1 || y > a->y2) continue; /* not inside */
		lv_area_t above = *a;
		above.y2 = y - 1;
		a->y1 = y;
		lv_inv_area(d, &above);
	}
}

/* The rows where what slides over the page begins or stops hiding it whole: Now Playing, the Control Panel, the lock
 * screen, the recap, a sheet, and a sheet page (Queue, Chapters). Ascending, each once; 0 and the screen's height are
 * no cut. Returns how many. */
static int overlay_seams(int32_t out[6]) {
	const int32_t at[6] = {nowplaying_top(), cpanel_opaque_bottom(), lockscreen_opaque_bottom(), recapview_opaque_top(),
		sheet_opaque_top(), sheetpage_opaque_top()};
	int n = 0;
	for (int i = 0; i < 6; i++) {
		if (at[i] <= 0 || at[i] >= SCREEN_H) continue;
		int k = n;
		while (k > 0 && out[k - 1] > at[i]) k--;
		if (k > 0 && out[k - 1] == at[i]) continue;
		memmove(out + k + 1, out + k, (size_t)(n - k) * sizeof *out);
		out[k] = at[i];
		n++;
	}
	return n;
}

/* As on_invalidate, at the edges of what moves over the page: the page under it is then not drawn, only its part in
 * sight. Cut here, as the refresh begins, and not as each area comes: a move gives the old place and the new one, which
 * overlap, and a cut at the old edge leaves an area across the new one, hidden whole by nothing. */
static void cut_at_overlays(lv_event_t *e) {
	lv_display_t *d = lv_event_get_target(e);
	int32_t seams[6];
	int n = overlay_seams(seams);
	if (n == 0) return;
	/* The refresh does these two next: what they move is among the areas before the cut. */
	lv_obj_update_layout(lv_display_get_screen_active(d));
	lv_obj_update_layout(lv_display_get_layer_top(d));
	n = overlay_seams(seams);
	for (uint32_t i = 0; i < d->inv_p; i++)
		for (int k = 0; k < n && d->inv_p < LV_INV_BUF_SIZE; k++) {
			lv_area_t *a = &d->inv_areas[i];
			if (seams[k] <= a->y1 || seams[k] > a->y2) continue;
			lv_area_t *below = &d->inv_areas[d->inv_p++];
			*below = *a;
			below->y1 = seams[k];
			a->y2 = seams[k] - 1; /* the rest is cut in its turn */
		}
}

void nav_init(lv_obj_t *parent) {
	nav.parent = parent;
	lv_display_t *d = lv_obj_get_display(parent);
	lv_display_remove_event_cb_with_user_data(d, on_invalidate, NULL);
	lv_display_add_event_cb(d, on_invalidate, LV_EVENT_INVALIDATE_AREA, NULL);
	navstack_init(&nav.stack, SCR_HOME);
	nav.home_stop = SCR_COUNT;
	nav.inited = true;
	nav.shown = -1;
	nav.swipe_back = strcmp(prefs_get("nav.swipe_back", "1"), "0") != 0;
	nav.swipe_forward = strcmp(prefs_get("nav.swipe_forward", "1"), "0") != 0;
	nav.np_swipe = strcmp(prefs_get("ui.np_open", "mini"), "swipe") == 0;
	nav.page_slide = strcmp(prefs_get("nav.page_slide", "1"), "0") != 0;
	nav.hero_morph = strcmp(prefs_get("nav.hero_morph", "1"), "0") != 0;
	/* Only a visible strip reserves its column, over the content's full height. Forward may start
	 * at the right edge of any page whose strip is hidden or absent. */
	swipes_reset(); /* from under the top bar to the mini player */
	touch_set_listener(on_touch, NULL);
}

void nav_set_touch_override(bool (*fn)(bool pressed, int32_t x, int32_t y, uint32_t now)) {
	nav.override = fn;
	nav.np_drag = false;
	swipes_reset(); /* no half-made swipe survives */
}

/* Shows the stack's top (Home) once the screens are registered. */
void nav_start(void) {
	/* Here, the screens and layers all made: after the other listeners of a refresh's start, which move lists to the
	 * finger's place. */
	lv_display_t *d = lv_obj_get_display(nav.parent);
	lv_display_remove_event_cb_with_user_data(d, cut_at_overlays, NULL);
	lv_display_add_event_cb(d, cut_at_overlays, LV_EVENT_REFR_START, NULL);
	show_top(0);
}
