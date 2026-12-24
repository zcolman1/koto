/* nav.c's swipe back, headless: a scripted pointer goes through the touch hook
 * and LVGL's own input processing, with lv_tick_inc driving the settle. */
#include "lvgl.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/heromorph.h"
#include "src/ui/nav.h"
#include "src/ui/navstack.h"
#include "src/ui/powerpage.h"
#include <stdio.h>
#include <string.h>
#include "src/ui/kit.h"
#include "src/ui/minibar.h"
#include "src/ui/sheet.h"
#include "src/ui/statusbar.h"
#include "src/ui/style.h"
#include "src/ui/theme.h"
#include "src/ui/touch.h"
#include "src/ui/ui.h"
#include "test.h"

static uint8_t draw_buf[480 * 40 * 2];

/* A point the flushes are watched for: its red channel, 0..255, each time it is drawn. */
static int32_t watch_x = -1, watch_y;
static int watch_red;

static void flush_cb(lv_display_t *d, const lv_area_t *a, uint8_t *px) {
	if (watch_x >= a->x1 && watch_x <= a->x2 && watch_y >= a->y1 && watch_y <= a->y2) {
		size_t at = (size_t)(watch_y - a->y1) * (size_t)lv_area_get_width(a) + (size_t)(watch_x - a->x1);
#if LV_COLOR_DEPTH == 16
		watch_red = (((const uint16_t *)px)[at] >> 11) << 3;
#else
		watch_red = px[at * (LV_COLOR_DEPTH / 8) + 2];
#endif
	}
	(void)a;
	(void)px;
	lv_display_flush_ready(d);
}

static struct {
	bool pressed;
	int32_t x, y;
} finger;

static void read_cb(lv_indev_t *indev, lv_indev_data_t *data) {
	(void)indev;
	data->state = finger.pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
	data->point.x = finger.x;
	data->point.y = finger.y;
}

static void noshow(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	(void)scroll_y;
}

static nav_screen_t home, albums, album, deep;
static int ups_left, up_calls; /* deep.up consumes this many backs */
static lv_obj_t *row_album; /* every screen has one clickable row, in its root y KIT_TOPBAR_H.. (the screen's y 122..202) */
static int clicks;
static int album_hides; /* album.hide calls */
static lv_obj_t *overlay; /* made after the roots, over their bottom, as the mini player is */

static void album_hide(void) {
	album_hides++;
}

static void on_click(lv_event_t *e) {
	(void)e;
	clicks++;
}

static bool deep_up(void) {
	up_calls++;
	return ups_left-- > 0;
}

static lv_obj_t *add_row(lv_obj_t *root) {
	lv_obj_t *r = lv_obj_create(root);
	lv_obj_remove_style_all(r);
	lv_obj_set_pos(r, 0, KIT_TOPBAR_H);
	lv_obj_set_size(r, 480, 80);
	lv_obj_add_flag(r, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(r, on_click, LV_EVENT_CLICKED, NULL);
	return r;
}

/* One 16 ms frame with the finger at (x, y). */
static void frame(bool pressed, int32_t x, int32_t y) {
	finger.pressed = pressed;
	finger.x = x;
	finger.y = y;
	lv_tick_inc(16);
	lv_timer_handler();
}

/* Frames with the finger up until any settle is long over. */
static void idle(void) {
	for (int i = 0; i < 20; i++)
		frame(false, finger.x, finger.y);
}

static void setup(void) {
	static bool done;
	if (done) return;
	done = true;
	if (!lv_is_initialized()) lv_init();
	if (!lv_display_get_default()) {
		lv_display_t *d = lv_display_create(480, 800);
		lv_display_set_flush_cb(d, flush_cb);
		lv_display_set_buffers(d, draw_buf, NULL, sizeof draw_buf, LV_DISPLAY_RENDER_MODE_PARTIAL);
	}
	lv_obj_t *scr = lv_obj_create(NULL); /* a screen of our own: nothing else under the finger */
	lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
	lv_screen_load(scr);
	lv_indev_t *in = lv_indev_create();
	lv_indev_set_type(in, LV_INDEV_TYPE_POINTER);
	lv_indev_set_read_cb(in, read_cb);
	touch_install(in);

	nav_init(scr);
	nav_set_page_slide(false); /* each step's page is up at once; check_page_slide.py has the slides */
	home = (nav_screen_t){.root = nav_make_root(), .show = noshow};
	albums = (nav_screen_t){.root = nav_make_root(), .show = noshow};
	album = (nav_screen_t){.root = nav_make_root(), .show = noshow, .hide = album_hide};
	deep = (nav_screen_t){.root = nav_make_root(), .show = noshow, .up = deep_up};
	add_row(deep.root);
	add_row(home.root);
	add_row(albums.root);
	row_album = add_row(album.root);
	overlay = lv_obj_create(scr);
	lv_obj_remove_style_all(overlay);
	lv_obj_remove_flag(overlay, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_pos(overlay, 12, 704);
	lv_obj_set_size(overlay, 456, 84);
	nav_register(SCR_HOME, &home);
	nav_register(SCR_ALBUMS, &albums);
	nav_register(SCR_ALBUM, &album);
	nav_register(SCR_GENRES, &deep);
	nav_start();
	idle();
}

/* Home -> Albums -> Album, settled, nothing clicked yet. */
static void at_album(void) {
	setup();
	nav_home();
	nav_go(SCR_ALBUMS, 0);
	nav_go(SCR_ALBUM, 0);
	idle();
	clicks = 0;
}

static screen_id_t route(intptr_t *arg) {
	screen_id_t id = SCR_COUNT;
	char state[512];
	nav_route_now(&id, arg, state, sizeof state);
	return id;
}

/* A jump stacks, but first takes every page of its kind out of the history (an album it reached by the pages too);
 * nav_go still stacks a page of the same kind. */
static void test_nav_jump_one_page_per_kind(void) {
	setup();
	nav_home();
	nav_go(SCR_ALBUMS, 0);
	nav_go(SCR_ALBUM, 7);
	nav_jump_state(SCR_ALBUMS, 0, NULL);
	nav_jump_state(SCR_ALBUM, 8, NULL);
	idle();
	intptr_t arg = 0;
	CHECK(nav_depth() == 3 && route(&arg) == SCR_ALBUM && arg == 8);
	nav_back();
	CHECK(route(&arg) == SCR_ALBUMS);
	nav_back();
	CHECK(route(&arg) == SCR_HOME && nav_can_forward());
	nav_go(SCR_ALBUM, 1);
	nav_go(SCR_ALBUM, 2);
	CHECK(nav_depth() == 3 && !nav_can_forward());
	nav_jump_state(SCR_ALBUM, 3, NULL);
	idle();
	CHECK(nav_depth() == 2 && route(&arg) == SCR_ALBUM && arg == 3);
	nav_home();
	idle();
}

static bool hidden(const nav_screen_t *s) {
	return lv_obj_has_flag(s->root, LV_OBJ_FLAG_HIDDEN);
}

static int32_t x_of(const nav_screen_t *s) {
	return lv_obj_get_style_x(s->root, LV_PART_MAIN);
}

/* setup() makes the roots before anything in this binary calls style_init: style.c builds its
 * styles on first use (dark), so a root is the opaque page background whatever the order. */
static void test_nav_root_styled_before_style_init(void) {
	setup();
	CHECK((lv_color_to_u32(lv_obj_get_style_bg_color(home.root, LV_PART_MAIN)) & 0xFFFFFF) == 0x000000);
	CHECK(lv_obj_get_style_bg_opa(home.root, LV_PART_MAIN) == LV_OPA_COVER);
}

static void test_nav_tap_clicks(void) {
	at_album();
	frame(true, 200, 140);
	frame(true, 203, 141);
	frame(false, 203, 141);
	idle();
	CHECK(clicks == 1 && nav_current() == &album);
}

static int drag_released;

static void on_drag_released(lv_event_t *e) {
	(void)e;
	drag_released++;
}

/* A release more than TAP_SLOP from its press is no tap, however quickly the finger left. */
static void test_release_far_no_click(void) {
	at_album();
	frame(true, 200, 140);
	frame(false, 200, 180);
	idle();
	CHECK(clicks == 0);
}

static void test_release_near_clicks(void) {
	at_album();
	frame(true, 200, 140);
	frame(false, 206, 150);
	idle();
	CHECK(clicks == 1);
}

static void test_release_far_on_drag_object_kept(void) {
	at_album();
	lv_obj_add_flag(row_album, TOUCH_FLAG_DRAGS);
	lv_obj_add_event_cb(row_album, on_drag_released, LV_EVENT_RELEASED, NULL);
	drag_released = 0;
	frame(true, 200, 140);
	frame(true, 200, 141);
	frame(false, 200, 181);
	idle();
	CHECK(drag_released == 1);
	lv_obj_remove_flag(row_album, TOUCH_FLAG_DRAGS);
	lv_obj_remove_event_cb(row_album, on_drag_released);
}

static void test_nav_swipe_commit_goes_back_one(void) {
	at_album();
	frame(true, 40, 140); /* on the row */
	frame(true, 60, 140); /* locks: BEGIN at dx 20 */
	CHECK(!hidden(&albums) && x_of(&album) == 20 && x_of(&albums) == (20 - 480) / 3);
	CHECK(lv_obj_get_index(albums.root) < lv_obj_get_index(album.root)); /* under the current one */
	CHECK(!lv_obj_has_state(row_album, LV_STATE_PRESSED)); /* the row is not shown pressed */
	for (int x = 80; x <= 300; x += 20)
		frame(true, x, 140);
	CHECK(x_of(&album) == 260 && x_of(&albums) == (260 - 480) / 3);
	frame(false, 300, 140);
	CHECK(nav_current() == &album); /* settling: (480 - 260) * 200 / 480 = 91 ms */
	idle();
	CHECK(nav_current() == &albums && !hidden(&albums) && hidden(&album));
	CHECK(x_of(&albums) == 0 && x_of(&album) == 0);
	CHECK(clicks == 0);
}

static void test_nav_swipe_cancel_stays(void) {
	at_album();
	frame(true, 100, 400);
	frame(true, 120, 400);
	frame(true, 160, 400);
	for (int i = 0; i < 5; i++)
		frame(true, 160, 400); /* held still: not a flick */
	frame(false, 160, 400);
	idle();
	CHECK(nav_current() == &album && !hidden(&album) && hidden(&albums));
	CHECK(x_of(&albums) == 0 && x_of(&album) == 0);
	CHECK(clicks == 0);
}

/* DAC modes suppress the mini player: its old bottom band is page content again. */
static void test_nav_bottom_swipe_without_miniplayer(void) {
	at_album();
	CHECK(!minibar_shown());
	frame(true, 40, 780);
	for (int x = 60; x <= 300; x += 20)
		frame(true, x, 780);
	frame(false, 300, 780);
	idle();
	CHECK(nav_current() == &albums && hidden(&album));
}

static void test_nav_swipe_at_home_does_nothing(void) {
	setup();
	nav_home();
	idle();
	clicks = 0;
	frame(true, 40, 140);
	for (int x = 60; x <= 300; x += 20)
		frame(true, x, 140);
	frame(false, 300, 140);
	idle();
	CHECK(nav_current() == &home && x_of(&home) == 0);
}

/* A second swipe that begins while the first one settles: the first back is
 * taken at once, the second drags the screen under it, and nothing is clicked. */
static void test_nav_swipe_during_settle(void) {
	at_album();
	frame(true, 40, 140); /* a flick from dx 90: settles over 160 ms */
	frame(true, 70, 140);
	frame(true, 100, 140);
	frame(true, 130, 140);
	frame(false, 130, 140);
	CHECK(nav_current() == &album);
	frame(true, 40, 140); /* 16 ms later, on Albums' row where it shows */
	for (int x = 60; x <= 300; x += 20) {
		frame(true, x, 140);
		if (x == 60) CHECK(nav_current() == &albums && !hidden(&home) && x_of(&albums) == 20);
	}
	frame(false, 300, 140);
	idle();
	CHECK(nav_current() == &home && hidden(&albums) && hidden(&album));
	CHECK(x_of(&home) == 0 && x_of(&albums) == 0 && x_of(&album) == 0);
	CHECK(clicks == 0);

	/* the same when the settle ends at Home: no drag, and still no click */
	nav_home();
	nav_go(SCR_ALBUMS, 0);
	idle();
	clicks = 0;
	frame(true, 40, 140);
	frame(true, 70, 140);
	frame(true, 100, 140);
	frame(true, 130, 140);
	frame(false, 130, 140);
	frame(true, 40, 140);
	for (int x = 60; x <= 300; x += 20)
		frame(true, x, 140);
	frame(false, 300, 140);
	idle();
	CHECK(nav_current() == &home && x_of(&home) == 0 && x_of(&albums) == 0);
	CHECK(clicks == 0);
}

/* A screen whose up hook handles N backs (the Folders screen's in-place levels): nav_back and a
 * committed swipe both give it those N before popping. */
static void swipe_commit(void) {
	frame(true, 40, 400);
	for (int x = 60; x <= 300; x += 20)
		frame(true, x, 400);
	frame(false, 300, 400);
	idle();
}

static void test_nav_up_hook_before_pop(void) {
	setup();
	nav_home();
	nav_go(SCR_ALBUMS, 0);
	nav_go(SCR_GENRES, 0);
	idle();
	ups_left = 3;
	up_calls = 0;
	nav_back();
	swipe_commit();
	nav_back();
	CHECK(up_calls == 3 && nav_current() == &deep && ups_left == 0);
	swipe_commit(); /* the hook says no: the stack pops */
	CHECK(up_calls == 4 && nav_current() == &albums && !hidden(&albums) && hidden(&deep));
	nav_back();
	CHECK(up_calls == 4 && nav_current() == &home); /* only the top screen's hook is asked */
	CHECK(nav_depth() == 1);
}

/* More pushes than the stack holds: nav_depth stops at NAV_MAX. */
/* hide runs once each time another screen replaces the shown one, not when it is shown again. */
static void test_nav_hide_hook(void) {
	at_album();
	album_hides = 0;
	nav_go(SCR_ALBUM, 0); /* the same screen again: not left */
	CHECK(album_hides == 0);
	nav_back();
	ups_left = 0;
	nav_go(SCR_GENRES, 0);
	CHECK(album_hides == 1 && nav_current() == &deep);
	nav_back();
	CHECK(album_hides == 1 && nav_current() == &album);
	frame(true, 40, 140); /* a swipe back that commits */
	frame(true, 60, 140);
	CHECK(album_hides == 1); /* dragging is not leaving */
	frame(true, 300, 140);
	frame(false, 300, 140);
	idle();
	CHECK(album_hides == 2 && nav_current() == &albums);
}

/* Slides from a backdrop page (the album and artist pages' nav_screen_t.backdrop). Its hide undoes nothing, so the page
 * the slide brings is shown once, the other backdrop page too (its build starts in the leaving page's hide); a page
 * with a hide and no backdrop still has the next page shown again, as ever. */
static int plain_shows, bd1_shows, bd2_shows, bd_hides;
static nav_screen_t plain_page, bd1, bd2;

static void show_plain(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	(void)scroll_y;
	plain_shows++;
}

static void show_bd1(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	(void)scroll_y;
	bd1_shows++;
}

static void show_bd2(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	(void)scroll_y;
	bd2_shows++;
}

static void bd_hide(void) {
	bd_hides++;
}

static void shows_zero(void) {
	plain_shows = bd1_shows = bd2_shows = bd_hides = 0;
}

static void test_nav_slide_from_backdrop_shows_once(void) {
	setup();
	static bool made;
	if (!made) {
		made = true;
		plain_page = (nav_screen_t){.root = nav_make_root(), .show = show_plain};
		bd1 = (nav_screen_t){.root = nav_make_root(), .show = show_bd1, .hide = bd_hide, .backdrop = true};
		bd2 = (nav_screen_t){.root = nav_make_root(), .show = show_bd2, .hide = bd_hide, .backdrop = true};
		nav_register(SCR_ARTISTS, &plain_page);
		nav_register(SCR_ARTIST, &bd1);
		nav_register(SCR_TRACKS, &bd2);
	}
	nav_home();
	nav_go(SCR_ARTISTS, 0);
	nav_go(SCR_ARTIST, 0);
	idle();
	nav_set_page_slide(true);
	shows_zero();
	nav_back(); /* backdrop -> plain: Back to Albums */
	CHECK(nav_is_moving()); /* it slides */
	idle();
	CHECK(nav_current() == &plain_page && bd_hides == 1);
	CHECK(plain_shows == 1);
	nav_go(SCR_ARTIST, 0);
	idle();
	shows_zero();
	nav_go(SCR_TRACKS, 0); /* backdrop -> backdrop: once too */
	CHECK(nav_is_moving());
	idle();
	CHECK(nav_current() == &bd2 && bd_hides == 1 && bd2_shows == 1);
	shows_zero();
	nav_back();
	idle();
	CHECK(nav_current() == &bd1 && bd_hides == 1 && bd1_shows == 1);
	nav_go(SCR_ALBUM, 0); /* the album fake: a hide, no backdrop */
	idle();
	shows_zero();
	nav_back();
	CHECK(nav_is_moving());
	idle();
	CHECK(nav_current() == &bd1 && bd1_shows == 2);
	/* Committed swipe back from a backdrop page also shows its destination once (no redundant prepare on settle). */
	nav_go(SCR_TRACKS, 0);
	idle();
	shows_zero();
	frame(true, 40, 400);
	frame(true, 60, 400);
	frame(true, 300, 400);
	frame(false, 300, 400);
	idle();
	CHECK(nav_current() == &bd1 && bd_hides == 1 && bd1_shows == 1);
	nav_set_page_slide(false);
	nav_home();
	idle();
}

static void test_nav_depth_capped(void) {
	setup();
	nav_home();
	for (int i = 0; i < NAV_MAX + 12; i++)
		nav_go(i % 2 ? SCR_ALBUM : SCR_ALBUMS, 0);
	CHECK(nav_depth() == NAV_MAX);
	nav_home();
}

static void swipe_left_commit(void) {
	frame(true, 350, 140);
	for (int x = 330; x >= 90; x -= 20) frame(true, x, 140);
	frame(false, 90, 140);
	idle();
}

static void test_nav_forward_swipe_and_home(void) {
	at_album();
	nav_back();
	clicks = 0;
	CHECK(nav_current() == &albums && nav_can_forward());
	frame(true, 350, 140);
	frame(true, 330, 140);
	CHECK(nav_preview() == &album && !hidden(&album));
	CHECK(x_of(&albums) == -20 / 3 && x_of(&album) == 460);
	CHECK(lv_obj_get_index(album.root) > lv_obj_get_index(albums.root));
	frame(true, 90, 140);
	frame(false, 90, 140);
	idle();
	CHECK(nav_current() == &album && !nav_can_forward() && clicks == 0);
	CHECK(x_of(&albums) == 0 && x_of(&album) == 0 && nav_preview() == NULL);
	nav_back();
	nav_back();
	CHECK(nav_current() == &home && nav_can_forward());
	swipe_left_commit();
	CHECK(nav_current() == &albums);
	swipe_left_commit();
	CHECK(nav_current() == &album);
}

/* With Now Playing a swipe left away that swipe never steps forward, whatever its own switch says; the history and the
 * swipe back stay, and it is a step forward again once the mini player is back. */
static void test_nav_np_swipe_takes_the_swipe_left(void) {
	at_album();
	nav_back();
	clicks = 0;
	nav_set_np_swipe(true);
	swipe_left_commit();
	CHECK(nav_current() == &albums && nav_can_forward() && clicks == 0 && x_of(&albums) == 0);
	nav_set_swipes(true, false);
	frame(true, 350, 140);
	frame(true, 250, 140);
	frame(false, 250, 140); /* the touch is the gesture's: no row under it is tapped */
	idle();
	CHECK(nav_current() == &albums && clicks == 0);
	swipe_commit();
	CHECK(nav_current() == &home);
	nav_set_swipes(true, true);
	nav_set_np_swipe(false);
	swipe_left_commit();
	CHECK(nav_current() == &albums);
}

static bool roots_under_overlay(void) {
	const nav_screen_t *all[] = {&home, &albums, &album, &deep};
	for (size_t k = 0; k < sizeof all / sizeof all[0]; k++)
		if (lv_obj_get_index(all[k]->root) > lv_obj_get_index(overlay)) return false;
	return true;
}

/* A Forward drag puts the destination just over the current page, never over what the screen
 * holds above the pages (the mini player's card, made after them): the roots run to y 800 under
 * it, and one in front of it would cover the card and take its taps. Back keeps it so too. */
static void test_nav_forward_keeps_pages_under_overlay(void) {
	setup();
	nav_home();
	ups_left = 0;
	nav_go(SCR_GENRES, 0);
	nav_go(SCR_ALBUMS, 0);
	nav_back();
	idle();
	CHECK(nav_current() == &deep && nav_can_forward());
	lv_obj_move_to_index(deep.root, lv_obj_get_index(overlay) - 1); /* the topmost page: Forward must raise Albums */
	CHECK(roots_under_overlay() && lv_obj_get_index(albums.root) < lv_obj_get_index(deep.root));
	frame(true, 350, 140);
	frame(true, 330, 140);
	CHECK(nav_preview() == &albums && !hidden(&albums));
	CHECK(lv_obj_get_index(albums.root) == lv_obj_get_index(deep.root) + 1); /* just over the current page */
	CHECK(roots_under_overlay());
	frame(true, 90, 140);
	frame(false, 90, 140);
	idle();
	CHECK(nav_current() == &albums && roots_under_overlay());
	swipe_commit(); /* and back again */
	CHECK(nav_current() == &deep && roots_under_overlay());
	nav_home();
}

static void test_nav_forward_cancel_and_unavailable(void) {
	at_album();
	clicks = 0;
	swipe_left_commit(); /* no future: neither a navigation nor a row click */
	CHECK(nav_current() == &album && clicks == 0);
	nav_back();
	frame(true, 350, 140);
	frame(true, 330, 140);
	frame(true, 290, 140);
	for (int i = 0; i < 6; i++) frame(true, 290, 140);
	frame(false, 290, 140);
	idle();
	CHECK(nav_current() == &albums && hidden(&album) && nav_can_forward() && clicks == 0);
	/* A new branch replaces the old Album future. Explicit Home clears it even at Home. */
	ups_left = 0;
	nav_go(SCR_GENRES, 0);
	CHECK(!nav_can_forward());
	nav_back();
	nav_forward();
	CHECK(nav_current() == &deep);
	nav_home();
	CHECK(nav_current() == &home && !nav_can_forward());
	nav_go(SCR_ALBUMS, 0);
	nav_back();
	CHECK(nav_can_forward());
	nav_home();
	CHECK(!nav_can_forward());
}

/* A finished task's pages (a picker whose choice is made or given up) leave Forward: it goes nowhere. */
static void test_nav_drop_forward(void) {
	at_album();
	nav_back();
	CHECK(nav_current() == &albums && nav_can_forward());
	nav_drop_forward();
	CHECK(nav_current() == &albums && !nav_can_forward());
	nav_forward();
	swipe_left_commit();
	CHECK(nav_current() == &albums);
	nav_back();
	CHECK(nav_current() != &albums); /* Back is kept */
	nav_drop_forward(); /* none to drop: nothing changes */
	CHECK(!nav_can_forward());
}

/* nav_set_home_stop (first-run Setup): Home goes back to the stop, not past it; there, it does nothing; a stop no
 * longer in the history is opened over Home; cleared, Home is Home again. */
static void test_nav_home_stop(void) {
	setup();
	nav_home();
	nav_go(SCR_ALBUMS, 0);
	nav_go(SCR_ALBUM, 0);
	nav_go(SCR_GENRES, 0);
	idle();
	nav_set_home_stop(SCR_ALBUMS);
	nav_home();
	idle();
	CHECK(nav_current() == &albums && !nav_can_forward() && nav_depth() == 2);
	nav_home();
	idle();
	CHECK(nav_current() == &albums && nav_depth() == 2);
	nav_set_home_stop(SCR_COUNT);
	nav_home();
	idle();
	CHECK(nav_current() == &home);
	nav_set_home_stop(SCR_ALBUMS);
	nav_home();
	idle();
	CHECK(nav_current() == &albums && nav_depth() == 2);
	/* A full history keeps the stop: Back from the oldest page above it comes to it, never Home. */
	for (int i = 0; i < NAV_MAX + 12; i++)
		nav_go(i % 2 ? SCR_ALBUM : SCR_GENRES, 0);
	CHECK(nav_depth() == NAV_MAX);
	for (int i = 0; i < NAV_MAX && nav_depth() > 2; i++) {
		nav_back();
		idle();
	}
	CHECK(nav_depth() == 2 && nav_current() == &albums); /* the entry over Home is still the stop */
	nav_set_home_stop(SCR_COUNT);
	nav_home();
	idle();
}

static void test_nav_forward_interrupted_by_back(void) {
	at_album();
	nav_back();
	clicks = 0;
	frame(true, 350, 140);
	frame(true, 320, 140);
	frame(true, 290, 140);
	frame(true, 260, 140);
	frame(false, 260, 140);
	CHECK(nav_current() == &albums); /* Forward still settling */
	frame(true, 40, 140);
	frame(true, 60, 140);
	CHECK(nav_current() == &album && x_of(&album) == 20);
	frame(true, 300, 140);
	frame(false, 300, 140);
	idle();
	CHECK(nav_current() == &albums && nav_can_forward() && clicks == 0);
}

static int32_t route_scroll;
static intptr_t route_arg;
static char route_state[512];
static int32_t saved_scroll(void) { return route_scroll; }
static void state_save(char *out, size_t cap) { snprintf(out, cap, "%s", route_state); }
static void state_restore(const char *state) { snprintf(route_state, sizeof route_state, "%s", state); }
static void state_show(intptr_t arg, int32_t y) { route_arg = arg; route_scroll = y; }

static void test_nav_forward_restores_args_scroll_and_context(void) {
	at_album();
	album.show = state_show;
	album.scroll_y = saved_scroll;
	album.save_state = state_save;
	album.restore_state = state_restore;
	route_scroll = 280;
	strcpy(route_state, "first route");
	nav_go(SCR_ALBUM, 71); /* repeated screen root: distinct route state */
	route_scroll = 640;
	strcpy(route_state, "second route");
	nav_back();
	CHECK(route_arg == 0 && route_scroll == 280 && strcmp(route_state, "first route") == 0);
	frame(true, 350, 140);
	frame(true, 330, 140);
	CHECK(x_of(&album) == 0 && nav_preview() == NULL); /* no duplicate-root blank page */
	frame(true, 90, 140);
	frame(false, 90, 140);
	idle();
	CHECK(route_arg == 71 && route_scroll == 640 && strcmp(route_state, "second route") == 0);
	nav_back();
	nav_back();
	nav_forward();
	nav_forward();
	CHECK(route_arg == 71 && route_scroll == 640 && strcmp(route_state, "second route") == 0);
	nav_home();
	album.show = noshow;
	album.scroll_y = NULL;
	album.save_state = NULL;
	album.restore_state = NULL;
}

static void test_nav_forward_right_edge_and_strip_exclusion(void) {
	at_album();
	nav_back();
	/* No strip: Forward starts at the right edge, not just left of x440. */
	frame(true, 479, 400);
	frame(true, 459, 400);
	CHECK(nav_preview() == &album);
	frame(true, 200, 400);
	frame(false, 200, 400);
	idle();
	CHECK(nav_current() == &album);
	nav_back();
	lv_obj_t *strip = lv_obj_create(albums.root);
	lv_obj_remove_style_all(strip);
	lv_obj_set_pos(strip, 440, 80);
	lv_obj_set_size(strip, 40, 624);
	albums.azstrip = strip;
	frame(true, 460, 400);
	frame(true, 440, 400);
	CHECK(nav_preview() == NULL);
	frame(true, 200, 400);
	frame(false, 200, 400);
	idle();
	CHECK(nav_current() == &albums);
	/* A hidden strip (Albums grid) gives the edge back to navigation. */
	lv_obj_add_flag(strip, LV_OBJ_FLAG_HIDDEN);
	frame(true, 479, 400);
	frame(true, 459, 400);
	CHECK(nav_preview() == &album);
	frame(true, 200, 400);
	frame(false, 200, 400);
	idle();
	CHECK(nav_current() == &album);
	albums.azstrip = NULL;
	lv_obj_delete(strip);
}

static void test_nav_new_press_finishes_pending_history_before_dispatch(void) {
	at_album();
	nav_back();
	clicks = 0;
	frame(true, 350, 140);
	frame(true, 320, 140);
	frame(true, 290, 140);
	frame(true, 260, 140);
	frame(false, 260, 140);
	CHECK(nav_current() == &albums);
	/* A fresh tap belongs to the completed destination, including any
	 * route state the row callback will set before calling nav_go. */
	frame(true, 200, 140);
	CHECK(nav_current() == &album && x_of(&album) == 0);
	frame(false, 200, 140);
	idle();
	CHECK(clicks == 1 && nav_current() == &album);
}

static int activity_count;
static void on_activity(void) {
	activity_count++;
}

/* touch_set_activity: every pressed reading, none released, beside the listener. */
static void test_touch_activity_slot(void) {
	setup();
	idle();
	activity_count = 0;
	touch_set_activity(on_activity);
	frame(true, 240, 400);
	frame(true, 240, 400);
	int pressed = activity_count;
	frame(false, 240, 400);
	idle();
	CHECK(pressed >= 2 && activity_count == pressed);
	touch_set_activity(NULL);
	frame(true, 240, 400);
	frame(false, 240, 400);
	idle();
	CHECK(activity_count == pressed);
}

static int sheet_calls, sheet_choice;
static void on_sheet(void *ud, int choice) {
	(void)ud;
	sheet_calls++;
	sheet_choice = choice;
}

static int power_calls, power_choice;
static void on_power(int choice) {
	power_calls++;
	power_choice = choice;
}

/* An option sheet closed without a choice (back, another sheet over it) tells
 * its fn -1, and so does the power page, so its opener knows it is gone. */
static void test_sheet_dismissal_reports_minus_one(void) {
	setup();
	if (!sheet_root()) sheet_create();
	static const char *const opts[] = {"A", "B"};
	sheet_calls = 0;
	sheet_open("T", opts, 2, on_sheet, NULL);
	CHECK(sheet_is_open());
	sheet_close();
	CHECK(!sheet_is_open() && sheet_calls == 1 && sheet_choice == -1);
	sheet_close(); /* closed already: nothing */
	CHECK(sheet_calls == 1);

	/* The power page closes an open sheet (it hears -1); a second open is the open page's -1, then a new one. */
	if (!powerpage_root()) powerpage_create();
	sheet_open("T", opts, 2, on_sheet, NULL);
	power_calls = 0;
	ui_power_sheet(on_power);
	CHECK(sheet_calls == 2 && sheet_choice == -1 && !ui_sheet_is_open() && powerpage_is_open() && power_calls == 0);
	ui_power_sheet(on_power);
	CHECK(power_calls == 1 && power_choice == -1 && powerpage_is_open());
	ui_power_sheet_close();
	CHECK(power_calls == 2 && power_choice == -1 && !powerpage_is_open());
	ui_power_sheet_close(); /* closed already: nothing */
	CHECK(power_calls == 2);
	idle();
}

/* The finger down at x, y for ms, and up again. */
static void press_for(int32_t x, int32_t y, int ms) {
	for (int t = 0; t < ms; t += 16) frame(true, x, y);
	idle();
}

/* Power off (left) and Restart (right) are held until their ring has closed; anything shorter, or that wanders off,
 * is nothing. The choice comes once, as the ring closes. */
static void test_power_page_holds(void) {
	enum { OFF_X = 124, RESTART_X = 356, Y = 354 };
	setup();
	if (!powerpage_root()) powerpage_create();
	power_calls = 0;
	powerpage_open(on_power);
	for (int n = 0; n < 3; n++) { /* a moment apart: they do not add up */
		for (int t = 0; t < POWERPAGE_HOLD_MS * 3 / 4; t += 16) frame(true, OFF_X, Y);
		frame(false, OFF_X, Y);
	}
	idle();
	/* The UI held up during a tap: the lift is read late, but no hold has come of it. */
	for (int n = 0; n < 5; n++) frame(true, OFF_X, Y);
	lv_tick_inc(POWERPAGE_HOLD_MS * 3);
	frame(true, OFF_X, Y);
	idle();
	press_for(240, 550, POWERPAGE_HOLD_MS * 2); /* on neither */
	CHECK(power_calls == 0 && powerpage_is_open());
	for (int t = 0; t < POWERPAGE_HOLD_MS / 2; t += 16) frame(true, OFF_X, Y);
	press_for(RESTART_X, Y, POWERPAGE_HOLD_MS * 2); /* a slide onto the other holds neither */
	CHECK(power_calls == 0 && powerpage_is_open());
	press_for(OFF_X + 100, Y, POWERPAGE_HOLD_MS * 2); /* the ring's edge */
	CHECK(power_calls == 1 && power_choice == 0);
	press_for(RESTART_X, Y, POWERPAGE_HOLD_MS * 2); /* it is chosen: nothing more counts */
	CHECK(power_calls == 1);
	powerpage_close();
	CHECK(power_calls == 1);

	powerpage_open(on_power);
	press_for(RESTART_X, Y, POWERPAGE_HOLD_MS + 100);
	CHECK(power_calls == 2 && power_choice == 1);
	powerpage_close();

	/* It has been heard while the button still slides, and closing (the screen going off) says nothing more. */
	powerpage_open(on_power);
	for (int t = 0; t < POWERPAGE_HOLD_MS + 100; t += 16) frame(true, RESTART_X, Y);
	CHECK(power_calls == 3 && power_choice == 1 && powerpage_is_open());
	powerpage_close();
	idle();
	CHECK(power_calls == 3 && !powerpage_is_open());

	/* Cancel, and a hold left by it: -1, once. */
	powerpage_open(on_power);
	press_for(240, 720, 80);
	CHECK(power_calls == 4 && power_choice == -1 && !powerpage_is_open());

	/* Closed under the finger (the empty battery's warning): that touch does not go on to the page below. */
	nav_go(SCR_ALBUM, 0);
	idle();
	powerpage_open(on_power);
	for (int n = 0; n < 5; n++) frame(true, OFF_X, Y);
	powerpage_close();
	CHECK(power_calls == 5 && power_choice == -1);
	for (int x = OFF_X; x <= 400; x += 20) frame(true, x, Y);
	frame(false, 400, Y);
	idle();
	CHECK(nav_current() == &album && x_of(&album) == 0);
	swipe_commit(); /* the next one does */
	CHECK(nav_current() == &home);

	/* Opened under a finger (the power key): what it is on gets no tap from its lift, and a page swipe goes back. */
	at_album();
	for (int n = 0; n < 5; n++) frame(true, 240, 160); /* its row */
	powerpage_open(on_power);
	press_for(240, 160, 80);
	CHECK(clicks == 0 && powerpage_is_open());
	powerpage_close();
	press_for(240, 160, 80);
	CHECK(clicks == 1);
	for (int x = 40; x <= 300; x += 20) frame(true, x, 400);
	CHECK(x_of(&album) > 0);
	powerpage_open(on_power);
	CHECK(x_of(&album) == 0);
	press_for(300, 400, 80);
	press_for(240, 720, 80); /* Cancel, by a tap */
	CHECK(power_calls == 7 && !powerpage_is_open() && nav_current() == &album && x_of(&album) == 0);
	nav_home();
	idle();

	/* The end of a run: up whatever showed, and it takes every touch. */
	powerpage_closing(true);
	CHECK(powerpage_is_open() && powerpage_touch(true, OFF_X, Y, 0) && power_calls == 7);
	powerpage_close();
	idle();
}

/* The sheet's parts, found the way the host dump finds them: the panel is the scrim's newest child
 * and its last child is the list, whose children are the rows in the order they were given. */
static lv_obj_t *sheet_panel(void) {
	return lv_obj_get_child(sheet_root(), -1);
}

static lv_obj_t *sheet_row(size_t i) {
	return lv_obj_get_child(lv_obj_get_child(sheet_panel(), -1), (int32_t)i);
}

/* The visible label with exactly this text under o, or NULL. */
static lv_obj_t *find_label(lv_obj_t *o, const char *text) {
	if (lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) return NULL;
	if (lv_obj_check_type(o, &lv_label_class) && strcmp(lv_label_get_text(o), text) == 0) return o;
	for (uint32_t i = 0; i < lv_obj_get_child_count(o); i++) {
		lv_obj_t *l = find_label(lv_obj_get_child(o, (int32_t)i), text);
		if (l) return l;
	}
	return NULL;
}

/* ---- the top bar ---------------------------------------------------------- */

static lv_obj_t *find_in(lv_obj_t *o, const char *text, bool prefix) {
	if (lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) return NULL;
	if (lv_obj_check_type(o, &lv_label_class)) {
		const char *t = lv_label_get_text(o);
		if (prefix ? strncmp(t, text, strlen(text)) == 0 : strcmp(t, text) == 0) return o;
	}
	for (uint32_t i = 0; i < lv_obj_get_child_count(o); i++) {
		lv_obj_t *f = find_in(lv_obj_get_child(o, (int32_t)i), text, prefix);
		if (f) return f;
	}
	return NULL;
}

/* The first visible label under o (o included) whose text starts with text (all of it unless
 * `prefix`), or NULL, as drawn: a label in DOTS mode holds its text cut, with "...", once it is
 * laid out at its width. */
static lv_obj_t *find_text(lv_obj_t *o, const char *text, bool prefix) {
	lv_obj_update_layout(lv_obj_get_screen(o));
	return find_in(o, text, prefix);
}

static lv_obj_t *bar_label(lv_obj_t *o, const char *text) {
	return find_text(o, text, false);
}

static lv_area_t coords(lv_obj_t *o) {
	lv_obj_update_layout(lv_obj_get_screen(o));
	lv_area_t a;
	lv_obj_get_coords(o, &a);
	return a;
}

/* Home ("Library") -> Albums: Albums' back target reads "Library"; a click on it goes back. */
static void test_topbar_back_label(void) {
	setup();
	nav_home();
	lv_obj_t *hh = nav_header(home.root, "Library", false);
	lv_obj_t *ha = nav_header(albums.root, "Albums", true);
	CHECK(strcmp(nav_header_title(hh), "Library") == 0 && strcmp(nav_header_title(ha), "Albums") == 0);
	nav_go(SCR_ALBUMS, 0);
	idle();
	lv_obj_t *back = bar_label(ha, "Library");
	CHECK(back != NULL);
	CHECK(lv_obj_get_height(ha) == 72 && lv_obj_get_width(ha) == 480);
	lv_area_t t = coords(lv_obj_get_parent(back));
	CHECK(lv_area_get_width(&t) >= 72 && lv_area_get_height(&t) >= 72);
	CHECK(t.x2 - coords(back).x2 == 16); /* match the visible inset before the chevron */
	/* A click on the target is Back (the bar is above the swipe band). */
	frame(true, 20, 68);
	frame(false, 20, 68);
	idle();
	CHECK(nav_current() == &home);
	nav_forward();
	CHECK(nav_current() == &albums && bar_label(ha, "Library") != NULL);
	nav_home();
	lv_obj_delete(hh);
	lv_obj_delete(ha);
}

static lv_obj_t *albums_header;
static void albums_titled(intptr_t arg, int32_t scroll_y) {
	(void)scroll_y;
	nav_header_set_title(albums_header, arg == 1 ? "One" : "Two");
}

/* A screen's one header shows only the route bound last: Home -> Albums "One" -> Album ->
 * Albums "Two", then Back to Album, whose back label still reads "One". */
static void test_topbar_back_label_per_entry(void) {
	setup();
	nav_home();
	albums_header = nav_header(albums.root, "", true);
	lv_obj_t *ha = nav_header(album.root, "Album", true);
	albums.show = albums_titled;
	nav_go(SCR_ALBUMS, 1);
	nav_go(SCR_ALBUM, 0);
	CHECK(bar_label(ha, "One") != NULL);
	nav_go(SCR_ALBUMS, 2);
	CHECK(bar_label(albums_header, "Album") != NULL && strcmp(nav_header_title(albums_header), "Two") == 0);
	nav_back();
	CHECK(nav_current() == &album && bar_label(ha, "One") != NULL);
	nav_back();
	CHECK(nav_current() == &albums && strcmp(nav_header_title(albums_header), "One") == 0);
	nav_home();
	albums.show = noshow;
	lv_obj_delete(albums_header);
	lv_obj_delete(ha);
}

/* The back label's room beside a 176 px title: half of what the title leaves, less the 8 px gap, the
 * chevron's 8 px inset and glyph (icons_r32) and the 16 px past the label. */
#define BACK_ROOM ((480 - 176) / 2 - 8 - (8 + 32) - 16)

static nav_screen_t forty, sixty;
static char t40[41], t60[61];
static lv_obj_t *home_header;

/* Home titled "Library", then forty (SCR_ARTISTS, titled with 40 small letters) and sixty
 * (SCR_ARTIST, 60 capitals, right_w of icons), both with a back target. Returns sixty's header. */
static lv_obj_t *titled_screens(int32_t right_w) {
	setup();
	for (int i = 0; i < 40; i++) t40[i] = (char)('a' + i % 26);
	for (int i = 0; i < 60; i++) t60[i] = (char)('A' + i % 26);
	forty = (nav_screen_t){.root = nav_make_root(), .show = noshow};
	sixty = (nav_screen_t){.root = nav_make_root(), .show = noshow};
	nav_header(forty.root, t40, true);
	lv_obj_t *h = nav_header(sixty.root, t60, true);
	nav_header_set_right(h, right_w);
	home_header = nav_header(home.root, "Library", false);
	nav_register(SCR_ARTISTS, &forty);
	nav_register(SCR_ARTIST, &sixty);
	return h;
}

static void drop_titled_screens(void) {
	nav_home();
	nav_register(SCR_ARTISTS, NULL);
	nav_register(SCR_ARTIST, NULL);
	lv_obj_delete(forty.root);
	lv_obj_delete(sixty.root);
	lv_obj_delete(home_header);
}

static int32_t width_of(lv_obj_t *o) {
	lv_area_t a = coords(o);
	return lv_area_get_width(&a);
}

/* The labels under o that show. */
static int shown_labels(lv_obj_t *o) {
	if (lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) return 0;
	int n = lv_obj_check_type(o, &lv_label_class);
	for (uint32_t i = 0; i < lv_obj_get_child_count(o); i++) n += shown_labels(lv_obj_get_child(o, (int32_t)i));
	return n;
}

/* The back target: the chevron's parent. */
static lv_obj_t *back_target(lv_obj_t *header) {
	lv_obj_t *chevron = bar_label(header, ICON_CARET_LEFT);
	return chevron ? lv_obj_get_parent(chevron) : NULL;
}

/* The title keeps its width when a later show gives a shorter back label, and follows its own
 * text: a shorter title narrows to it (and leaves the back label more room), the long one widens
 * back to its widest. */
static void test_topbar_relayout(void) {
	lv_obj_t *h = titled_screens(144);
	nav_home();
	nav_go(SCR_ARTISTS, 0);
	nav_go(SCR_ARTIST, 0);
	idle();
	lv_obj_t *title = find_text(h, "ABCD", true);
	CHECK(title != NULL && width_of(title) == 176);
	nav_home();
	nav_go(SCR_ARTIST, 0); /* now under Home: "Library" fits whole in the room beside the title */
	idle();
	CHECK(bar_label(h, "Library") != NULL && title != NULL && width_of(title) == 176);
	CHECK(lv_obj_get_style_text_font(bar_label(h, "Library"), LV_PART_MAIN) == type_label); /* quieter than the title */
	nav_header_set_title(h, "Short");
	lv_obj_t *s = bar_label(h, "Short");
	CHECK(s != NULL && s == title && width_of(s) < 176);
	if (s) {
		lv_area_t a = coords(s);
		CHECK(a.x1 + a.x2 >= 478 && a.x1 + a.x2 <= 480); /* centred */
	}
	nav_header_set_title(h, t60);
	CHECK(title != NULL && width_of(title) == 176 && strcmp(nav_header_title(h), t60) == 0);
	drop_titled_screens();
}

/* A screen whose own control takes the bar (Search) shows the chevron alone and no title, but
 * keeps its title for the next page's back label. */
static void test_topbar_labels_hidden(void) {
	setup();
	lv_obj_t *hh = nav_header(home.root, "Library", false);
	lv_obj_t *hs = nav_header(albums.root, "Search", true);
	lv_obj_t *ha = nav_header(album.root, "Album", true);
	nav_header_set_labels(hs, false, false);
	nav_home();
	nav_go(SCR_ALBUMS, 0);
	idle();
	lv_obj_t *target = back_target(hs);
	CHECK(target != NULL && shown_labels(hs) == 1 && width_of(target) == 72); /* the chevron */
	CHECK(strcmp(nav_header_title(hs), "Search") == 0);
	nav_go(SCR_ALBUM, 0);
	idle();
	CHECK(bar_label(ha, "Search") != NULL);
	nav_home();
	lv_obj_delete(hh);
	lv_obj_delete(hs);
	lv_obj_delete(ha);
}

/* A tap at the middle of o, through the touch hook and LVGL's input processing. */
static void tap(lv_obj_t *o) {
	lv_area_t a;
	lv_obj_get_coords(o, &a);
	int32_t x = (a.x1 + a.x2) / 2, y = (a.y1 + a.y2) / 2;
	frame(true, x, y);
	frame(true, x + 2, y + 1);
	frame(false, x + 2, y + 1);
	idle();
}

/* A sheet's head: the grabber, then the 56 px title band from y 20; the content starts under it. */
#define SHEET_HEAD_H (20 + 56)
#define SHEET_LABEL_H 44 /* a section label's row */

static void test_sheet_rows_kinds(void) {
	setup();
	if (!sheet_root()) sheet_create();
	static const sheet_row_t rows[] = {
		{.kind = SHEET_ROW_LABEL, .text = "Sort by"},
		{.kind = SHEET_ROW_CHECK, .text = "Title", .checked = true},
		{.kind = SHEET_ROW_CHECK, .text = "Artist"},
		{.kind = SHEET_ROW_LABEL, .text = "Show"},
		{.kind = SHEET_ROW_VALUE, .text = "Genre", .value = "All"},
	};
	sheet_calls = 0;
	sheet_choice = -2;
	sheet_open_rows("Sort", rows, 5, on_sheet, NULL);
	idle(); /* the slide is over */
	CHECK(sheet_is_open());
	CHECK(find_label(sheet_panel(), "Sort") != NULL);

	CHECK(!lv_obj_has_flag(sheet_row(0), LV_OBJ_FLAG_CLICKABLE));
	CHECK(find_label(sheet_row(0), "SORT BY") != NULL); /* a section label: capitals */
	CHECK(lv_obj_get_height(sheet_row(0)) == SHEET_LABEL_H && lv_obj_get_height(sheet_row(1)) == SHEET_ROW_H);
	CHECK(lv_obj_has_flag(sheet_row(1), LV_OBJ_FLAG_CLICKABLE));
	CHECK(find_label(sheet_row(1), ICON_CHECK) != NULL);
	CHECK(find_label(sheet_row(2), ICON_CHECK) == NULL);
	CHECK(find_label(sheet_row(4), "All") != NULL && find_label(sheet_row(4), ICON_CARET_RIGHT) != NULL);
	CHECK(find_label(sheet_row(1), ICON_CARET_RIGHT) == NULL);

	tap(sheet_row(0)); /* nothing under a section label to choose, and it is not a tap outside */
	CHECK(sheet_calls == 0 && sheet_is_open());
	tap(sheet_row(2));
	CHECK(sheet_calls == 1 && sheet_choice == 2 && !sheet_is_open());
	idle();
}

/* sheet_open is sheet_open_rows with action rows, up to SHEET_MAX_ROWS of them. */
static void test_sheet_open_is_action_rows(void) {
	setup();
	if (!sheet_root()) sheet_create();
	static const char *const opts[] = {"A", "B", "C", "D", "E", "F", "G", "H", "I", "J", "K", "L", "M"};
	sheet_calls = 0;
	sheet_open("T", opts, 13, on_sheet, NULL); /* one over the cap: the thirteenth is dropped */
	idle();
	CHECK(SHEET_MAX_OPTIONS == SHEET_MAX_ROWS && SHEET_MAX_ROWS == 12);
	CHECK(lv_obj_get_child_count(lv_obj_get_child(sheet_panel(), -1)) == 12);
	CHECK(lv_obj_has_flag(sheet_row(11), LV_OBJ_FLAG_CLICKABLE) && find_label(sheet_row(11), "L") != NULL);
	CHECK(find_label(sheet_row(11), ICON_CHECK) == NULL && find_label(sheet_row(11), ICON_CARET_RIGHT) == NULL);
	tap(sheet_row(3));
	CHECK(sheet_calls == 1 && sheet_choice == 3 && !sheet_is_open());
	idle();
}

/* A stepper row: the value between a minus and a plus pill. A tap on a pill steps and the sheet
 * stays; a pill held steps again and again until let go; a row below it still chooses and closes. */
static void test_sheet_stepper_row(void) {
	setup();
	if (!sheet_root()) sheet_create();
	static const sheet_row_t rows[] = {
		{.kind = SHEET_ROW_STEPPER, .text = "1.25\xc3\x97"},
		{.kind = SHEET_ROW_CHECK, .text = "0.75\xc3\x97"},
		{.kind = SHEET_ROW_CHECK, .text = "1\xc3\x97", .checked = true},
		{.kind = SHEET_ROW_CHECK, .text = "1.5\xc3\x97"},
	};
	sheet_calls = 0;
	sheet_choice = 0;
	sheet_open_rows("Speed", rows, 4, on_sheet, NULL);
	idle();
	lv_obj_t *row = sheet_row(0);
	CHECK(SHEET_STEP_DOWN == -2 && SHEET_STEP_UP == -3);
	CHECK(lv_obj_get_height(row) == 104 && !lv_obj_has_flag(row, LV_OBJ_FLAG_CLICKABLE));
	lv_obj_t *minus = lv_obj_get_child(row, 0), *value = lv_obj_get_child(row, 1), *plus = lv_obj_get_child(row, 2);
	CHECK(find_label(minus, ICON_MINUS) != NULL && find_label(plus, ICON_PLUS) != NULL);
	CHECK(strcmp(lv_label_get_text(value), "1.25\xc3\x97") == 0);
	lv_area_t a, b;
	lv_obj_get_coords(minus, &a);
	lv_obj_get_coords(plus, &b);
	CHECK(lv_area_get_width(&a) == 136 && lv_area_get_height(&a) == 80 && lv_area_get_width(&b) == 136);
	CHECK(a.x1 == KIT_MARGIN && b.x2 == 480 - KIT_MARGIN - 1);
	CHECK(lv_obj_has_flag(minus, LV_OBJ_FLAG_CLICKABLE) && lv_obj_has_flag(plus, LV_OBJ_FLAG_CLICKABLE));

	tap(plus);
	CHECK(sheet_calls == 1 && sheet_choice == SHEET_STEP_UP && sheet_is_open());
	tap(minus);
	CHECK(sheet_calls == 2 && sheet_choice == SHEET_STEP_DOWN && sheet_is_open());
	tap(row); /* the middle of the row is the value: nothing */
	CHECK(sheet_calls == 2 && sheet_is_open());

	/* Held a second: the first step at the press, then one a 125 ms after 400 ms; none once let go. */
	int32_t px = (b.x1 + b.x2) / 2, py = (b.y1 + b.y2) / 2;
	for (int i = 0; i < 63; i++)
		frame(true, px, py);
	CHECK(sheet_calls >= 2 + 5 && sheet_calls <= 2 + 7 && sheet_choice == SHEET_STEP_UP && sheet_is_open());
	int held = sheet_calls;
	idle();
	idle();
	CHECK(sheet_calls == held);

	sheet_set_row_text(0, "1.3\xc3\x97");
	CHECK(find_label(sheet_row(0), "1.3\xc3\x97") != NULL && find_label(sheet_row(0), "1.25\xc3\x97") == NULL);
	sheet_set_row_text(9, "x"); /* no such row: nothing */
	sheet_set_row_text(2, "1.0");
	CHECK(find_label(sheet_row(2), "1.0") != NULL);

	tap(sheet_row(3));
	CHECK(sheet_calls == held + 1 && sheet_choice == 3 && !sheet_is_open());
	idle();
}

/* The Speed sheet's ten rows are taller than the screen: they scroll under the title, which stays
 * below the status bar, and the last one can be scrolled to and chosen. */
static void test_sheet_scrolls(void) {
	setup();
	if (!sheet_root()) sheet_create();
	sheet_row_t rows[10] = {{.kind = SHEET_ROW_STEPPER, .text = "1\xc3\x97"}};
	for (size_t i = 1; i < 10; i++) rows[i] = (sheet_row_t){.kind = SHEET_ROW_CHECK, .text = "x", .checked = i == 2};
	sheet_calls = 0;
	sheet_open_rows("Speed", rows, 10, on_sheet, NULL);
	idle();
	CHECK(sheet_scrolls() && !sheet_scrolled());
	lv_area_t a;
	lv_obj_get_coords(sheet_panel(), &a);
	CHECK(a.y1 >= KIT_STATUS_H);
	lv_obj_t *list = lv_obj_get_child(sheet_panel(), -1);
	lv_obj_scroll_to_y(list, LV_COORD_MAX, LV_ANIM_OFF);
	idle();
	CHECK(sheet_scrolled());
	lv_obj_get_coords(sheet_row(9), &a);
	CHECK(a.y2 <= 800);
	tap(sheet_row(9));
	CHECK(sheet_calls == 1 && sheet_choice == 9 && !sheet_is_open() && !sheet_scrolls());
	sheet_open_rows("Short", rows, 4, on_sheet, NULL); /* one that fits does not scroll */
	idle();
	CHECK(sheet_is_open() && !sheet_scrolls());
	sheet_close();
	idle();
}

static int usb_calls, usb_choice;
static void on_usb(int choice) {
	usb_calls++;
	usb_choice = choice;
}

/* The USB connected sheet: three choices, Charge only ticked (what the R1 does until one is picked), no other row. */
static void test_usb_sheet(void) {
	setup();
	if (!sheet_root()) sheet_create();
	usb_calls = 0;
	ui_usb_sheet(on_usb);
	idle();
	lv_obj_t *list = lv_obj_get_child(sheet_panel(), -1);
	CHECK(lv_obj_get_child_count(list) == 3);
	CHECK(find_label(sheet_row(0), "Mass storage") != NULL && find_label(sheet_row(0), ICON_CHECK) == NULL);
	CHECK(find_label(sheet_row(1), "Charge only") != NULL && find_label(sheet_row(1), ICON_CHECK) != NULL);
	CHECK(find_label(sheet_row(2), "USB DAC") != NULL && find_label(sheet_row(2), ICON_CHECK) == NULL);
	CHECK(find_label(sheet_panel(), "Don't ask again") == NULL);
	tap(sheet_row(2));
	CHECK(usb_calls == 1 && usb_choice == 2 && !sheet_is_open());
	ui_usb_sheet(on_usb);
	idle();
	ui_usb_sheet_close();
	CHECK(usb_calls == 2 && usb_choice == -1 && !sheet_is_open());
	idle();
}

/* The body and text sheets keep their behaviour. */
static void test_sheet_body_and_text(void) {
	setup();
	if (!sheet_root()) sheet_create();
	static const char *const opts[] = {"Go", "Cancel"};
	sheet_calls = 0;
	sheet_set_body("A body\nof two lines");
	sheet_open("T", opts, 2, on_sheet, NULL);
	idle();
	CHECK(find_label(sheet_panel(), "A body\nof two lines") != NULL);
	tap(sheet_row(1));
	CHECK(sheet_calls == 1 && sheet_choice == 1 && !sheet_is_open());
	/* For that sheet only: the next has none. */
	sheet_open("T", opts, 2, on_sheet, NULL);
	idle();
	CHECK(find_label(sheet_panel(), "A body\nof two lines") == NULL);
	sheet_close();
	idle();

	sheet_calls = 0;
	sheet_open_text("About", "Version  1\nBuilt  now");
	idle();
	CHECK(find_label(sheet_panel(), "About") != NULL && find_label(sheet_panel(), "Version  1\nBuilt  now") != NULL);
	{ /* 24 px under the body, not 48 */
		lv_obj_t *body = find_label(sheet_panel(), "Version  1\nBuilt  now");
		lv_obj_update_layout(body);
		CHECK(lv_obj_get_height(sheet_panel()) - KIT_R_SHEET == lv_obj_get_y(body) + lv_obj_get_height(body) + KIT_MARGIN);
	}
	tap(find_label(sheet_panel(), "Version  1\nBuilt  now")); /* a tap anywhere on it closes it, with no fn */
	CHECK(!sheet_is_open() && sheet_calls == 0);
	idle();
}

static int hero_begins, hero_ends;
static int32_t hero_scroll_val;
static lv_obj_t *hero_art_obj, *hero_child_obj;
static uint16_t hero_test_px[64 * 64];

static int32_t hero_scroll(void) {
	return hero_scroll_val;
}

static bool test_hero_begin(hero_target_t *out) {
	hero_begins++;
	out->scrolled = hero_scroll_val != 0;
	out->dst = (hero_rect_t){24, 130, 192};
	out->src_px = hero_test_px;
	out->src_size = 64;
	out->fill_rgb = 0x336699;
	out->bg_px = NULL;
	out->bg_scroll = 0;
	if (!out->scrolled) lv_obj_add_flag(hero_art_obj, LV_OBJ_FLAG_HIDDEN);
	return true;
}

static void test_hero_end(void) {
	hero_ends++;
	lv_obj_remove_flag(hero_art_obj, LV_OBJ_FLAG_HIDDEN);
}

static void test_heromorph_pure(void) {
	lv_area_t view = {0, 0, 479, 715};
	hero_rect_t dst = {24, 130, 192};
	/* Usable checks (must clear both top header at y 122 and mini player at view.y2) */
	CHECK(!heromorph_usable((hero_rect_t){0, 100, 10}, view));
	CHECK(!heromorph_usable((hero_rect_t){0, 750, 64}, view));
	CHECK(!heromorph_usable((hero_rect_t){16, -120, 220}, view)); /* fully behind header (y2 = 99 < 122) */
	CHECK(!heromorph_usable((hero_rect_t){16, -90, 220}, view));  /* < 16 px visible below header (y2 = 129) */
	CHECK(heromorph_usable((hero_rect_t){16, -8, 220}, view));    /* partially behind header (90 px visible) */
	CHECK(heromorph_usable((hero_rect_t){244, 200, 220}, view));

	/* Cover partially behind top header or mini player clips cleanly at rest with flat clipped edge */
	{
		int32_t top = KIT_STATUS_H + KIT_TOPBAR_H;
		hero_rect_t behind_hdr = {16, -8, 220};
		hero_frame_t o0 = heromorph_frame(behind_hdr, dst, view, 0, false);
		hero_frame_t c1 = heromorph_frame(behind_hdr, dst, view, 1024, true);
		CHECK(o0.box.y1 == top && o0.box.y2 == 211 && o0.top_radius == 0 && o0.bot_radius == KIT_R_COVER_M);
		CHECK(c1.box.y1 == top && c1.box.y2 == 211 && c1.top_radius == 0 && c1.bot_radius == KIT_R_COVER_M);
		hero_frame_t om = heromorph_frame(behind_hdr, dst, view, 320, false);
		CHECK(om.top_radius > 0 && om.bot_radius > 0);
		hero_frame_t d_un = heromorph_drag_frame(behind_hdr, dst, view, 160, 0, false);
		hero_frame_t sc_un = heromorph_settle_frame(&d_un, behind_hdr, dst, view, 1024, true);
		CHECK(sc_un.box.y1 == top && sc_un.top_radius == 0 && sc_un.bot_radius == KIT_R_COVER_M);
		hero_frame_t d_sc = heromorph_drag_frame(behind_hdr, dst, view, 160, 0, true);
		hero_frame_t sc_sc = heromorph_settle_frame(&d_sc, behind_hdr, dst, view, 1024, true);
		CHECK(sc_sc.box.y1 == top && sc_sc.box.y2 == 211 && sc_sc.top_radius == 0 && sc_sc.bot_radius == KIT_R_COVER_M);

		hero_rect_t behind_bot = {16, 650, 220};
		hero_frame_t b0 = heromorph_frame(behind_bot, dst, view, 0, false);
		CHECK(b0.box.y1 == 650 && b0.box.y2 == view.y2 && b0.top_radius == KIT_R_COVER_M && b0.bot_radius == 0);
	}

	/* Endpoints, box-reaches-status-bar, and content alpha fade across grid (220), list (64), Cover Flow (280) */
	hero_rect_t srcs[] = {{244, 220, 220}, {24, 380, 64}, {100, 148, 280}};
	for (size_t s = 0; s < sizeof srcs / sizeof srcs[0]; s++) {
		hero_rect_t src = srcs[s];
		for (int closing = 0; closing <= 1; closing++) {
			hero_frame_t f0 = heromorph_frame(src, dst, view, 0, closing != 0);
			hero_frame_t f1 = heromorph_frame(src, dst, view, 1024, closing != 0);
			if (!closing) {
				CHECK(f0.hero.x == src.x && f0.hero.y == src.y && f0.hero.size == src.size && f0.content_alpha == 0);
				CHECK(f0.bg_scale_q == 1024 && f0.bg_dim == 32);
				CHECK(f1.hero.x == dst.x && f1.hero.y == dst.y && f1.hero.size == dst.size && f1.content_alpha == 32);
				CHECK(f1.bg_scale_q < 1024 && f1.bg_dim < 32);
				CHECK(f1.box.x1 == view.x1 && f1.box.y1 == 0 && f1.box.x2 == view.x2 && f1.box.y2 == view.y2);
			} else {
				CHECK(f0.hero.x == dst.x && f0.hero.y == dst.y && f0.hero.size == dst.size && f0.content_alpha == 32);
				CHECK(f0.bg_scale_q < 1024 && f0.bg_dim < 32);
				CHECK(f0.box.x1 == view.x1 && f0.box.y1 == 0 && f0.box.x2 == view.x2 && f0.box.y2 == view.y2);
				CHECK(f1.hero.x == src.x && f1.hero.y == src.y && f1.hero.size == src.size && f1.content_alpha == 0);
				CHECK(f1.bg_scale_q == 1024 && f1.bg_dim == 32);
			}
			for (int32_t t = 0; t <= 1024; t += 32) {
				hero_frame_t f = heromorph_frame(src, dst, view, t, closing != 0);
				CHECK(f.box.x1 >= view.x1 && f.box.y1 >= view.y1 && f.box.x2 <= view.x2 && f.box.y2 <= view.y2);
				CHECK(f.card_radius >= 0 && f.hero.size >= 1 && f.content_alpha <= 32);
			}
			/* Floating rounded card mid-flight, flat at full screen */
			hero_frame_t fmid = heromorph_frame(src, dst, view, 320, closing != 0);
			CHECK(fmid.card_radius > 0);
			if (!closing) CHECK(f1.card_radius == 0);
			else CHECK(f0.card_radius == 0);
		}
	}

	/* Interactive back-swipe drag & settle invariants (unscrolled & scrolled) */
	{
		hero_rect_t src = {16, 200, 220}, dst = {16, 114, 192};
		hero_frame_t d0 = heromorph_drag_frame(src, dst, view, 0, 0, false);
		CHECK(d0.box.x1 == view.x1 && d0.box.y1 == view.y1 && d0.box.x2 == view.x2 && d0.box.y2 == view.y2);
		CHECK(d0.hero.x == dst.x && d0.hero.y == dst.y && d0.hero.size == dst.size);
		CHECK(d0.page_scale == 65536 && d0.page_x == 0 && d0.page_y == 0);
		CHECK(d0.card_radius == 0 && d0.shadow == 0 && d0.content_alpha == 32);

		hero_frame_t dm = heromorph_drag_frame(src, dst, view, 160, 40, false);
		CHECK(dm.box.x1 > 110 && dm.box.y1 > 0 && dm.page_scale < 65536);
		CHECK(dm.card_radius > 0 && dm.shadow > 0 && dm.content_alpha == 32);
		CHECK(dm.bg_dim > 13 && dm.bg_scale_q > 962);

		/* Vertical tracking moves card vertically when dy != 0 */
		hero_frame_t dm_up = heromorph_drag_frame(src, dst, view, 160, -60, false);
		CHECK(dm_up.box.y1 < dm.box.y1);

		/* Commit settle starts bit-identical to dragged frame and lands cleanly on src */
		hero_frame_t sc0 = heromorph_settle_frame(&dm, src, dst, view, 0, true);
		CHECK(sc0.box.x1 == dm.box.x1 && sc0.box.y1 == dm.box.y1 && sc0.box.x2 == dm.box.x2 && sc0.box.y2 == dm.box.y2);
		CHECK(sc0.hero.x == dm.hero.x && sc0.hero.y == dm.hero.y && sc0.hero.size == dm.hero.size);
		CHECK(sc0.page_scale == dm.page_scale && sc0.page_x == dm.page_x && sc0.page_y == dm.page_y);
		hero_frame_t sc1 = heromorph_settle_frame(&dm, src, dst, view, 1024, true);
		CHECK(sc1.hero.x == src.x && sc1.hero.y == src.y && sc1.hero.size == src.size);
		CHECK(sc1.box.x1 == src.x && sc1.box.y1 == src.y && sc1.box.x2 == src.x + src.size - 1 && sc1.box.y2 == src.y + src.size - 1);
		CHECK(sc1.bg_scale_q == 1024 && sc1.bg_dim == 32 && sc1.shadow == 0 && sc1.content_alpha == 0);

		/* Cancel settle starts bit-identical to dragged frame and springs cleanly back to full screen */
		hero_frame_t sn0 = heromorph_settle_frame(&dm, src, dst, view, 0, false);
		CHECK(sn0.box.x1 == dm.box.x1 && sn0.box.y1 == dm.box.y1 && sn0.page_scale == dm.page_scale);
		hero_frame_t sn1 = heromorph_settle_frame(&dm, src, dst, view, 1024, false);
		CHECK(sn1.box.x1 == view.x1 && sn1.box.y1 == view.y1 && sn1.box.x2 == view.x2 && sn1.box.y2 == view.y2);
		CHECK(sn1.hero.x == dst.x && sn1.hero.y == dst.y && sn1.hero.size == dst.size);
		CHECK(sn1.page_scale == 65536 && sn1.card_radius == 0 && sn1.shadow == 0 && sn1.content_alpha == 32);

		/* Scrolled mode: omits header cover overlay, cross-fades scrolled card into cover on commit */
		hero_frame_t sd0 = heromorph_drag_frame(src, dst, view, 0, 0, true);
		CHECK(sd0.hero.size == 0 && sd0.page_scale == 65536 && sd0.box.x1 == view.x1 && sd0.box.x2 == view.x2);
		hero_frame_t sdm = heromorph_drag_frame(src, dst, view, 180, 30, true);
		CHECK(sdm.hero.size == 0 && sdm.box.x1 > 120 && sdm.card_radius > 0 && sdm.content_alpha == 32);
		hero_frame_t ssc0 = heromorph_settle_frame(&sdm, src, dst, view, 0, true);
		CHECK(ssc0.hero.size == 0 && ssc0.box.x1 == sdm.box.x1 && ssc0.page_scale == sdm.page_scale && ssc0.content_alpha == 32);
		hero_frame_t ssc_mid = heromorph_settle_frame(&sd0, src, dst, view, 256, true);
		CHECK(ssc_mid.card_radius > 0 && ssc_mid.shadow > 0);
		hero_frame_t ssc1 = heromorph_settle_frame(&sdm, src, dst, view, 1024, true);
		CHECK(ssc1.hero.size == 0 && ssc1.box.x1 == src.x && ssc1.box.y1 == src.y &&
		      ssc1.box.x2 == src.x + src.size - 1 && ssc1.box.y2 == src.y + src.size - 1 &&
		      ssc1.content_alpha == 0 && ssc1.bg_scale_q == 1024 && ssc1.bg_dim == 32 && ssc1.shadow == 0);
		hero_frame_t ssn1 = heromorph_settle_frame(&sdm, src, dst, view, 1024, false);
		CHECK(ssn1.hero.size == 0 && ssn1.box.x1 == view.x1 && ssn1.box.y1 == view.y1 &&
		      ssn1.box.x2 == view.x2 && ssn1.box.y2 == view.y2 &&
		      ssn1.page_scale == 65536 && ssn1.card_radius == 0 && ssn1.content_alpha == 32);
	}

	/* Mip and scaling preserve a uniform RGB565 colour */
	uint16_t src[64 * 64], mip[32 * 32], out_bi[96 * 96], out_nn[200 * 200];
	for (size_t i = 0; i < 64 * 64; i++) src[i] = 0x7BEF;
	heromorph_mip_half(src, 64, mip);
	CHECK(mip[0] == 0x7BEF && mip[32 * 32 - 1] == 0x7BEF);
	heromorph_scale(src, 64, out_bi, 96);
	CHECK(out_bi[0] == 0x7BEF && out_bi[96 * 96 - 1] == 0x7BEF);
	heromorph_scale(src, 64, out_nn, 200);
	CHECK(out_nn[0] == 0x7BEF && out_nn[200 * 200 - 1] == 0x7BEF);
}

static void test_nav_hero_morph(void) {
	setup();
	for (size_t i = 0; i < 64 * 64; i++) hero_test_px[i] = 0xF800; /* bright red cover */
	static nav_screen_t hero_page;
	if (!hero_page.root) {
		hero_page = (nav_screen_t){.root = nav_make_root(), .show = noshow, .scroll_y = hero_scroll,
			.hero_begin = test_hero_begin, .hero_end = test_hero_end};
		lv_obj_move_to_index(hero_page.root, lv_obj_get_index(overlay)); /* roots sit under overlays, as in ui_create */
		hero_child_obj = lv_obj_create(hero_page.root);
		lv_obj_remove_style_all(hero_child_obj);
		lv_obj_set_pos(hero_child_obj, 0, KIT_TOPBAR_H);
		lv_obj_set_size(hero_child_obj, 480, 600);
		hero_art_obj = lv_obj_create(hero_child_obj);
		lv_obj_remove_style_all(hero_art_obj);
		lv_obj_set_pos(hero_art_obj, 24, 8);
		lv_obj_set_size(hero_art_obj, 192, 192);
		nav_register(SCR_PLAYLIST, &hero_page);
	}
	nav_home();
	nav_go(SCR_ALBUMS, 0);
	idle();
	nav_set_page_slide(true);
	hero_begins = hero_ends = 0;
	hero_scroll_val = 0;

	/* Open with hero origin: live root stays hidden while rounded zoom card flies under overlay, then swaps in */
	nav_hero_from_area((lv_area_t){244, 240, 463, 459});
	nav_go(SCR_PLAYLIST, 1);
	CHECK(nav_is_moving() && hero_begins == 1 && hero_ends == 0);
	CHECK(lv_obj_has_flag(hero_art_obj, LV_OBJ_FLAG_HIDDEN));
	CHECK(lv_obj_has_flag(hero_page.root, LV_OBJ_FLAG_HIDDEN));
	CHECK(lv_obj_get_index(hero_page.root) < lv_obj_get_index(overlay));
	frame(false, 0, 0);
	CHECK(nav_is_moving());
	idle();
	CHECK(!nav_is_moving() && hero_ends == 1);
	CHECK(!lv_obj_has_flag(hero_page.root, LV_OBJ_FLAG_HIDDEN));
	CHECK(!lv_obj_has_flag(hero_art_obj, LV_OBJ_FLAG_HIDDEN));
	CHECK(lv_obj_get_x(hero_page.root) == 0 && lv_obj_get_y(hero_page.root) == KIT_STATUS_H);
	CHECK(lv_obj_get_width(hero_page.root) == 480 && lv_obj_get_height(hero_page.root) == 800 - KIT_STATUS_H);
	CHECK(lv_obj_get_x(hero_child_obj) == 0 && lv_obj_get_y(hero_child_obj) == KIT_TOPBAR_H);

	/* Back at scroll 0: reverse zoom morph runs and cleans up */
	nav_back();
	CHECK(nav_is_moving() && hero_begins == 2 && hero_ends == 1);
	CHECK(lv_obj_has_flag(hero_art_obj, LV_OBJ_FLAG_HIDDEN));
	CHECK(lv_obj_has_flag(hero_page.root, LV_OBJ_FLAG_HIDDEN));
	CHECK(lv_obj_has_flag(albums.root, LV_OBJ_FLAG_HIDDEN));
	idle();
	CHECK(!nav_is_moving() && hero_ends == 2 && nav_current() == &albums);
	CHECK(lv_obj_has_flag(hero_page.root, LV_OBJ_FLAG_HIDDEN));
	CHECK(!lv_obj_has_flag(albums.root, LV_OBJ_FLAG_HIDDEN));
	CHECK(!lv_obj_has_flag(hero_art_obj, LV_OBJ_FLAG_HIDDEN));
	CHECK(lv_obj_get_width(hero_page.root) == 480 && lv_obj_get_height(hero_page.root) == 800 - KIT_STATUS_H);

	/* Open with hero origin, scroll down, then Back: scrolled zoom morph folds and cross-fades into cover */
	nav_hero_from_area((lv_area_t){24, 300, 87, 363});
	nav_go(SCR_PLAYLIST, 2);
	idle();
	CHECK(hero_begins == 3 && hero_ends == 3);
	hero_scroll_val = 200;
	nav_back();
	CHECK(nav_is_moving() && hero_begins == 4 && hero_ends == 3);
	CHECK(!lv_obj_has_flag(hero_art_obj, LV_OBJ_FLAG_HIDDEN)); /* scrolled close leaves header art untouched */
	CHECK(lv_obj_has_flag(hero_page.root, LV_OBJ_FLAG_HIDDEN));
	idle();
	CHECK(nav_current() == &albums && hero_ends == 4);

	/* Open without hero origin: horizontal slide only */
	hero_scroll_val = 0;
	nav_go(SCR_PLAYLIST, 3);
	CHECK(nav_is_moving() && hero_begins == 4);
	idle();
	nav_back();
	idle();

	/* Mid-morph interruption (Back while still opening): finishes cleanly with balanced hero_end */
	nav_hero_from_area((lv_area_t){100, 148, 379, 427});
	nav_go(SCR_PLAYLIST, 4);
	frame(false, 0, 0);
	CHECK(nav_is_moving() && hero_begins == 5 && hero_ends == 4);
	nav_back();
	idle();
	CHECK(!nav_is_moving() && nav_current() == &albums);
	CHECK(hero_begins == hero_ends);
	CHECK(!lv_obj_has_flag(hero_art_obj, LV_OBJ_FLAG_HIDDEN));
	CHECK(lv_obj_get_width(hero_page.root) == 480 && lv_obj_get_height(hero_page.root) == 800 - KIT_STATUS_H);

	/* Interactive swipe-right back: cancel springs back to hero_page cleanly */
	nav_hero_from_area((lv_area_t){16, 240, 235, 459});
	nav_go(SCR_PLAYLIST, 5);
	idle();
	int b0 = hero_begins, e0 = hero_ends;
	frame(true, 40, 400);
	frame(true, 60, 400); /* locks swipe right: begins interactive hero drag */
	CHECK(nav_is_moving() && hero_begins == b0 + 1 && hero_ends == e0);
	CHECK(lv_obj_has_flag(hero_page.root, LV_OBJ_FLAG_HIDDEN));
	CHECK(lv_obj_has_flag(albums.root, LV_OBJ_FLAG_HIDDEN));
	frame(true, 110, 420);
	for (int i = 0; i < 5; i++)
		frame(true, 110, 420); /* held still: cancel */
	frame(false, 110, 420);
	CHECK(nav_is_moving() && nav_current() == &hero_page);
	idle();
	CHECK(!nav_is_moving() && nav_current() == &hero_page);
	CHECK(hero_begins == hero_ends && !lv_obj_has_flag(hero_page.root, LV_OBJ_FLAG_HIDDEN));
	CHECK(lv_obj_has_flag(albums.root, LV_OBJ_FLAG_HIDDEN));
	CHECK(!lv_obj_has_flag(hero_art_obj, LV_OBJ_FLAG_HIDDEN));

	/* Interactive swipe-right back: commit folds into cover slot and pops to albums */
	b0 = hero_begins;
	e0 = hero_ends;
	frame(true, 40, 400);
	for (int x = 60; x <= 420; x += 40)
		frame(true, x, 400 + (x - 40) / 8); /* deep drag past right edge + vertical drift */
	CHECK(nav_is_moving() && hero_begins == b0 + 1 && hero_ends == e0);
	frame(false, 420, 445);
	CHECK(nav_is_moving() && nav_current() == &hero_page);
	idle();
	CHECK(!nav_is_moving() && nav_current() == &albums);
	CHECK(hero_begins == hero_ends && lv_obj_has_flag(hero_page.root, LV_OBJ_FLAG_HIDDEN));
	CHECK(!lv_obj_has_flag(albums.root, LV_OBJ_FLAG_HIDDEN));
	CHECK(!lv_obj_has_flag(hero_art_obj, LV_OBJ_FLAG_HIDDEN));

	/* Interactive swipe-right back when scrolled down: still runs scrolled hero peel + cross-fade commit */
	nav_hero_from_area((lv_area_t){16, 240, 235, 459});
	nav_go(SCR_PLAYLIST, 6);
	idle();
	b0 = hero_begins;
	e0 = hero_ends;
	hero_scroll_val = 200;
	frame(true, 40, 400);
	frame(true, 60, 400);
	CHECK(nav_is_moving() && hero_begins == b0 + 1 && hero_ends == e0);
	CHECK(lv_obj_has_flag(hero_page.root, LV_OBJ_FLAG_HIDDEN));
	CHECK(!lv_obj_has_flag(hero_art_obj, LV_OBJ_FLAG_HIDDEN));
	frame(true, 260, 400);
	frame(false, 260, 400);
	idle();
	CHECK(nav_current() == &albums && hero_begins == hero_ends);
	CHECK(!lv_obj_has_flag(albums.root, LV_OBJ_FLAG_HIDDEN));

	/* New press interrupting an interactive hero swipe-back settle resolves cleanly */
	hero_scroll_val = 0;
	nav_hero_from_area((lv_area_t){244, 240, 463, 459});
	nav_go(SCR_PLAYLIST, 7);
	idle();
	b0 = hero_begins;
	frame(true, 40, 400);
	frame(true, 80, 400);
	frame(true, 130, 400);
	frame(false, 130, 400); /* fast flick commits */
	CHECK(nav_is_moving() && hero_begins == b0 + 1);
	frame(true, 200, 400); /* interrupts settle */
	frame(false, 200, 400);
	idle();
	CHECK(!nav_is_moving() && nav_current() == &albums && hero_begins == hero_ends);
	CHECK(!lv_obj_has_flag(hero_art_obj, LV_OBJ_FLAG_HIDDEN));

	/* Disabling hero morph turns off zoom open, Back close, and interactive hero swipe-back */
	nav_set_hero_morph(false);
	CHECK(!nav_hero_morph());
	b0 = hero_begins;
	nav_hero_from_area((lv_area_t){16, 240, 235, 459});
	nav_go(SCR_PLAYLIST, 8);
	CHECK(nav_is_moving() && hero_begins == b0 && !lv_obj_has_flag(hero_page.root, LV_OBJ_FLAG_HIDDEN));
	idle();
	frame(true, 40, 400);
	frame(true, 60, 400);
	CHECK(hero_begins == b0 && !lv_obj_has_flag(hero_page.root, LV_OBJ_FLAG_HIDDEN) && x_of(&hero_page) == 20);
	frame(true, 260, 400);
	frame(false, 260, 400);
	idle();
	CHECK(nav_current() == &albums && hero_begins == b0);
	nav_hero_from_area((lv_area_t){16, 240, 235, 459});
	nav_go(SCR_PLAYLIST, 9);
	idle();
	nav_back();
	CHECK(nav_is_moving() && hero_begins == b0);
	idle();
	CHECK(nav_current() == &albums && hero_begins == hero_ends);
	nav_set_hero_morph(true);
	CHECK(nav_hero_morph());

	nav_set_page_slide(false);
	nav_home();
	idle();
}

static void test_nav_no_swipe_back_and_fullscreen(void) {
	setup();
	nav_home();
	idle();
	albums.no_swipe_back = true;
	albums.fullscreen = true;
	album.no_swipe_back = true;
	album.fullscreen = true;

	nav_go(SCR_ALBUMS, 0);
	idle();
	CHECK(statusbar_is_hidden());
	frame(true, 40, 400);
	for (int x = 60; x <= 300; x += 20) frame(true, x, 400);
	frame(false, 300, 400);
	idle();
	CHECK(nav_current() == &albums && x_of(&albums) == 0 && hidden(&home));

	nav_go(SCR_ALBUM, 0);
	idle();
	CHECK(statusbar_is_hidden());
	frame(true, 40, 400);
	for (int x = 60; x <= 300; x += 20) frame(true, x, 400);
	frame(false, 300, 400);
	idle();
	CHECK(nav_current() == &album && x_of(&album) == 0 && hidden(&albums));

	/* Pushing a normal (non-fullscreen) subpage over a fullscreen page restores the status bar
	 * and allows swiping back to the fullscreen page, which hides the status bar again. */
	ups_left = 0;
	nav_go(SCR_GENRES, 0);
	idle();
	CHECK(!statusbar_is_hidden());
	swipe_commit();
	CHECK(nav_current() == &album && statusbar_is_hidden());

	albums.no_swipe_back = albums.fullscreen = false;
	album.no_swipe_back = album.fullscreen = false;
	nav_home();
	idle();
	CHECK(!statusbar_is_hidden());
}

void run_nav_tests(void) {
	RUN(test_heromorph_pure);
	RUN(test_nav_hero_morph);
	RUN(test_nav_no_swipe_back_and_fullscreen);
	RUN(test_nav_root_styled_before_style_init);
	RUN(test_touch_activity_slot);
	RUN(test_sheet_dismissal_reports_minus_one);
	RUN(test_power_page_holds);
	RUN(test_sheet_rows_kinds);
	RUN(test_sheet_open_is_action_rows);
	RUN(test_sheet_stepper_row);
	RUN(test_sheet_scrolls);
	RUN(test_sheet_body_and_text);
	RUN(test_usb_sheet);
	RUN(test_nav_up_hook_before_pop);
	RUN(test_nav_forward_swipe_and_home);
	RUN(test_nav_np_swipe_takes_the_swipe_left);
	RUN(test_nav_forward_keeps_pages_under_overlay);
	RUN(test_nav_new_press_finishes_pending_history_before_dispatch);
	RUN(test_nav_forward_right_edge_and_strip_exclusion);
	RUN(test_nav_forward_cancel_and_unavailable);
	RUN(test_nav_forward_interrupted_by_back);
	RUN(test_nav_drop_forward);
	RUN(test_nav_home_stop);
	RUN(test_nav_forward_restores_args_scroll_and_context);
	RUN(test_nav_depth_capped);
	RUN(test_nav_hide_hook);
	RUN(test_nav_slide_from_backdrop_shows_once);
	RUN(test_nav_tap_clicks);
	RUN(test_release_far_no_click);
	RUN(test_release_near_clicks);
	RUN(test_release_far_on_drag_object_kept);
	RUN(test_nav_jump_one_page_per_kind);
	RUN(test_nav_swipe_commit_goes_back_one);
	RUN(test_nav_swipe_cancel_stays);
	RUN(test_nav_bottom_swipe_without_miniplayer);
	RUN(test_nav_swipe_at_home_does_nothing);
	RUN(test_nav_swipe_during_settle);
	RUN(test_topbar_back_label);
	RUN(test_topbar_back_label_per_entry);
	RUN(test_topbar_relayout);
	RUN(test_topbar_labels_hidden);
}
