#include "src/ui/scr_spotify.h"

#include <stdio.h>
#include <string.h>

#include "src/core/lang.h"
#include "src/ui/fmt.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/kit.h"
#include "src/ui/nav.h"
#include "src/ui/scr_sp_lists.h"
#include "src/ui/sheet.h"
#include "src/ui/spinner.h"
#include "src/ui/theme.h"
#include "src/ui/nighttint.h"
#include "src/ui/ui.h"

/* One page for each service (sp_service_t), alike but for the names, the rows, the qualities and the sign-in card. */

enum { ROW_NONE, ROW_RECENT, ROW_MIXES, ROW_LIKED, ROW_PLAYLISTS, ROW_ALBUMS, ROW_ARTISTS, ROW_QUALITY, ROW_ACCOUNT, N_ROWS };
#define ROWS_TOP KIT_LARGE_TITLE_H /* in the scroller, under the large title */
#define ROOT_H (800 - KIT_STATUS_H)
#define MARK_GAP 14
#define CARD_X 16
#define CARD_W 448
#define CARD_PAD 24
#define CARD_GAP 12
#define BUTTON_W 220
#define HALF_W ((CARD_W - 2 * CARD_PAD - CARD_GAP) / 2)

#define N_QUALITIES 3
static const struct {
	const char *name; /* the service's own, never translated */
	struct {
		const lv_font_t *font;
		const char *glyph;
		role_t role;
		int w; /* drawn: the glyph's box is wider */
	} mark; /* its logo, before the title */
	int screen;
	const char *liked; /* its Liked Songs' list key */
	const char *liked_glyph, *liked_name;
	int rows[N_ROWS]; /* from the top; ROW_NONE ends them */
	bool count; /* Liked Songs' row says how many, as in the service's own app */
	struct {
		int kbps;
		const char *name;
	} qualities[N_QUALITIES];
} services[SVC_COUNT] = {
	[SVC_SPOTIFY] = {"Spotify", {&icons_f44, ICON_SPOTIFY_LOGO, ROLE_SPOTIFY, 36}, SCR_SPOTIFY, "liked", ICON_HEART, TR_MARK("Liked Songs"),
		{ROW_RECENT, ROW_MIXES, ROW_LIKED, ROW_PLAYLISTS, ROW_ALBUMS, ROW_ARTISTS, ROW_QUALITY, ROW_ACCOUNT}, true,
		{{320, TR_MARK("Very high (320 kbps)")}, {160, TR_MARK("High (160 kbps)")}, {96, TR_MARK("Normal (96 kbps)")}}},
	[SVC_TIDAL] = {"TIDAL", {&icons_r56, ICON_TIDAL_LOGO, ROLE_TEXT, 42}, SCR_TIDAL, "tidal:liked", ICON_MUSIC_NOTES, TR_MARK("Tracks"),
		{ROW_MIXES, ROW_PLAYLISTS, ROW_ALBUMS, ROW_LIKED, ROW_ARTISTS, ROW_QUALITY, ROW_ACCOUNT}, false,
		{{1411, TR_MARK("Lossless (FLAC)")}, {320, TR_MARK("High (320 kbps)")}, {96, TR_MARK("Normal (96 kbps)")}}},
};

typedef struct {
	sp_service_t svc;
	nav_screen_t scr;
	lv_obj_t *col; /* the scroller: the large title and the rows, or the card */
	lv_obj_t *row[N_ROWS]; /* NULL: not one of the service's */
	lv_obj_t *card, *card_alert, *card_title, *card_code, *card_note, *card_text, *card_button, *card_account, *card_chevron;
	lv_obj_t *spinner; /* in the card's place while the service is being reached */
	ui_sp_state_t st;
	bool signin;  /* sp_signin(true) was called for the card showing */
	bool to_wifi; /* a tap on the card opens Wi-Fi settings */
	bool retry;   /* a tap on the card asks the helper again (signed out: for a new code) */
	bool liked_asked; /* the Liked Songs list was asked for (its count): once per show, so a failure is no loop */
	char line[N_ROWS][96]; /* what each row shows, so a refresh that changes nothing sets nothing */
	lv_obj_t *header, *refresh_button, *refresh_status;
	bool refreshing; /* Liked Songs (its count) asked for again */
} page_t;

static page_t pages[SVC_COUNT];

/* ---- the services' family: the pages that keep the helpers -------------------------------- */

bool sp_family_has(int id) {
	return id == SCR_SPOTIFY || id == SCR_TIDAL || id == SCR_SP_PLAYLISTS || id == SCR_SP_ALBUMS || id == SCR_SP_LIST ||
		id == SCR_SP_LIST2;
}

void sp_family_show(sp_service_t svc) {
	const ui_actions_t *a = ui_actions();
	if (!a || !a->sp_page) return;
	for (int i = 0; i < SVC_COUNT; i++) a->sp_page((sp_service_t)i, svc == (sp_service_t)i);
}

void sp_family_hide(void) {
	const ui_actions_t *a = ui_actions();
	if (!a || !a->sp_page || sp_family_has(nav_current_id())) return;
	for (int i = 0; i < SVC_COUNT; i++) a->sp_page((sp_service_t)i, false);
}

/* ---- the refresh button --------------------------------------------------------------- */

static void sp_refresh_update(page_t *p) {
	const ui_actions_t *a = ui_actions();
	bool shown = p->st.state == UI_SP_SIGNED_IN;
	lv_obj_set_flag(p->refresh_button, LV_OBJ_FLAG_HIDDEN, !shown);
	bool on = shown && a && a->sp_refreshing && a->sp_refreshing(services[p->svc].liked);
	if (on == p->refreshing) return;
	p->refreshing = on;
	lv_obj_set_flag(p->refresh_status, LV_OBJ_FLAG_HIDDEN, !on);
	nav_header_set_labels(p->header, !on, !on);
}

static void on_refresh(lv_event_t *e) {
	page_t *p = lv_event_get_user_data(e);
	const ui_actions_t *a = ui_actions();
	if (a && a->sp_refresh) a->sp_refresh(services[p->svc].liked);
	sp_refresh_update(p);
}

static void sp_refresh_init(page_t *p, lv_obj_t *header) {
	p->header = header;
	p->refresh_button = kit_icon_button(header, ICON_ARROWS_CLOCKWISE, 480 - KIT_BAR_TARGET, 0, on_refresh, p);
	p->refresh_status = kit_label(header, type_secondary, ROLE_TEXT_DIM, 480 - 2 * KIT_BAR_TARGET);
	lv_obj_set_style_text_align(p->refresh_status, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_align(p->refresh_status, LV_ALIGN_CENTER, 0, 0);
	lv_label_set_text(p->refresh_status, tr("Refreshing\xE2\x80\xA6"));
	lv_obj_add_flag(p->refresh_status, LV_OBJ_FLAG_HIDDEN);
}

/* ---- the card ------------------------------------------------------------------------- */

static void open_account(page_t *p);

static void set_signin(page_t *p, bool on) {
	const ui_actions_t *a = ui_actions();
	if (on == p->signin) return;
	p->signin = on;
	if (a && a->sp_signin) a->sp_signin(p->svc, on);
}

static void on_retry(lv_event_t *e) {
	const page_t *p = lv_event_get_user_data(e);
	const ui_actions_t *a = ui_actions();
	if (a && a->sp_retry) a->sp_retry(p->svc);
}

static void on_sign_out(lv_event_t *e) {
	open_account(lv_event_get_user_data(e));
}

static void on_card(lv_event_t *e) {
	page_t *p = lv_event_get_user_data(e);
	const ui_actions_t *a = ui_actions();
	if (p->to_wifi) nav_go(SCR_WIFI, 0);
	else if (p->retry && p->st.state == UI_SP_SIGNED_OUT && a && a->sp_signin) a->sp_signin(p->svc, true);
	else if (p->retry) on_retry(e);
}

static void on_wifi_on(lv_event_t *e) {
	(void)e;
	const ui_actions_t *a = ui_actions();
	if (a && a->wifi_set_on) a->wifi_set_on(true);
}

static lv_obj_t *card_label(page_t *p, const lv_font_t *font, role_t role) {
	lv_obj_t *l = lv_label_create(p->card);
	style_text(l, font, role);
	lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
	lv_obj_set_width(l, CARD_W - 2 * CARD_PAD);
	return l;
}

static void make_card(page_t *p, lv_obj_t *root) {
	p->card = lv_obj_create(root);
	lv_obj_remove_style_all(p->card);
	lv_obj_set_size(p->card, CARD_W, LV_SIZE_CONTENT);
	lv_obj_set_pos(p->card, CARD_X, ROWS_TOP + 16);
	lv_obj_set_style_radius(p->card, KIT_R_CARD, 0);
	lv_obj_set_style_pad_all(p->card, CARD_PAD, 0);
	lv_obj_set_style_pad_row(p->card, CARD_GAP, 0);
	lv_obj_set_flex_flow(p->card, LV_FLEX_FLOW_COLUMN);
	lv_obj_remove_flag(p->card, LV_OBJ_FLAG_SCROLLABLE);
	style_pressable(p->card, ROLE_SURFACE, ROLE_PRESSED);
	lv_obj_add_event_cb(p->card, on_card, LV_EVENT_CLICKED, p);
	p->card_alert = card_label(p, type_body, ROLE_REMOVE_TEXT);
	p->card_title = card_label(p, type_body, ROLE_TEXT);
	p->card_code = card_label(p, type_display, ROLE_TEXT);
	p->card_note = card_label(p, type_secondary, ROLE_TEXT_DIM);
	p->card_text = card_label(p, type_secondary, ROLE_TEXT_DIM);
	p->card_button = kit_button(p->card, KIT_BUTTON_PRIMARY, NULL, tr("Turn on Wi-Fi"), 0, 0, BUTTON_W, on_wifi_on, NULL);
	p->card_account = lv_obj_create(p->card);
	lv_obj_remove_style_all(p->card_account);
	lv_obj_set_size(p->card_account, CARD_W - 2 * CARD_PAD, KIT_BUTTON_H);
	lv_obj_set_style_margin_top(p->card_account, 8, 0);
	lv_obj_remove_flag(p->card_account, LV_OBJ_FLAG_SCROLLABLE);
	kit_button(p->card_account, KIT_BUTTON_PRIMARY, NULL, tr("Retry"), 0, 0, HALF_W, on_retry, p);
	lv_obj_t *out = kit_button(p->card_account, KIT_BUTTON_SECONDARY, NULL, tr("Sign out"), HALF_W + CARD_GAP, 0, HALF_W, on_sign_out, p);
	style_pressable(out, ROLE_PRESSED, ROLE_SEP_CARD); /* a secondary button's own fill is the card's */
	p->card_chevron = kit_icon(p->card, &icons_r24, ICON_CARET_RIGHT, ROLE_TEXT_FAINT);
	lv_obj_add_flag(p->card_chevron, LV_OBJ_FLAG_IGNORE_LAYOUT);
	lv_obj_align(p->card_chevron, LV_ALIGN_RIGHT_MID, -CARD_PAD, 0);
}

static void show_hidden(lv_obj_t *o, bool shown) {
	lv_obj_set_flag(o, LV_OBJ_FLAG_HIDDEN, !shown);
}

/* The one card: its title (the instruction line, for the sign-in card), the code to enter, a dim line, a button, a
 * chevron. */
static void set_card(page_t *p, const char *title, const char *code, const char *text, bool button, bool tap_wifi, bool tap_retry) {
	lv_label_set_text(p->card_title, title);
	lv_label_set_text(p->card_code, code ? code : "");
	show_hidden(p->card_code, code != NULL);
	lv_label_set_text(p->card_text, text ? text : "");
	show_hidden(p->card_text, text != NULL);
	show_hidden(p->card_alert, false);
	show_hidden(p->card_note, false);
	show_hidden(p->card_button, button);
	show_hidden(p->card_account, false);
	show_hidden(p->card_chevron, tap_wifi);
	p->to_wifi = tap_wifi;
	p->retry = tap_retry;
	lv_obj_set_flag(p->card, LV_OBJ_FLAG_CLICKABLE, tap_wifi || tap_retry);
	show_hidden(p->card, true);
	spinner_set(p->spinner, false, 0);
}

/* More lines for the card just set: what went wrong, over its title, and a paragraph under it; NULL for none. */
static void card_more(page_t *p, const char *alert, const char *note) {
	lv_label_set_text(p->card_alert, alert ? alert : "");
	show_hidden(p->card_alert, alert != NULL);
	lv_label_set_text(p->card_note, note ? note : "");
	show_hidden(p->card_note, note != NULL);
}

static void set_loading(page_t *p) {
	show_hidden(p->card, false);
	spinner_set_page(p->spinner, true, ROWS_TOP);
}

/* A saved account that can't be used: why, whose it is ("" unknown), Retry and Sign out (and then another's sign-in). */
static void set_account_card(page_t *p, const char *title, const char *user) {
	set_card(p, title, NULL, user[0] ? user : NULL, false, false, false);
	show_hidden(p->card_account, true);
}

/* ---- the rows ------------------------------------------------------------------------- */

static void set_row(page_t *p, int i, const char *line) {
	if (strcmp(line, p->line[i]) == 0) return;
	snprintf(p->line[i], sizeof p->line[i], "%s", line);
	kit_hub_row_set(p->row[i], line, ROLE_TEXT_DIM, NULL);
}

static const char *quality_name(sp_service_t svc, int kbps) {
	for (int i = 0; i < N_QUALITIES; i++)
		if (services[svc].qualities[i].kbps == kbps) return tr(services[svc].qualities[i].name);
	return tr(services[svc].qualities[0].name);
}

static void show_rows(page_t *p, bool shown) {
	if (!shown) lv_obj_scroll_to_y(p->col, 0, LV_ANIM_OFF); /* the card is at the top */
	for (int i = 0; i < N_ROWS; i++)
		if (p->row[i]) show_hidden(p->row[i], shown);
}

/* Signed out: Spotify's is done from the phone's Spotify; TIDAL's with a code entered on its site. */
static void set_signin_card(page_t *p) {
	if (p->svc == SVC_SPOTIFY) {
		set_card(p, tr("On your phone, open Spotify, tap the devices icon and choose HiBy R1"), NULL,
			tr("Waiting for your phone\xE2\x80\xA6"), false, false, false);
		card_more(p,
			p->st.login == UI_SP_LOGIN_NEEDS_PREMIUM ? tr("Spotify refused the sign-in: that account doesn't have Premium")
			: p->st.login == UI_SP_LOGIN_REFUSED     ? tr("Spotify refused the sign-in. Try again")
													 : NULL,
			tr("Your phone only signs you in. Then choose what to play here on the R1.\n\n"
			   "Needs paid Premium; a free trial may not work. Spotify blocks some accounts, mostly newer ones."));
	} else if (p->st.code[0]) {
		char line[160];
		/* TR: %s is a web address (link.tidal.com); the code is shown under this line. */
		snprintf(line, sizeof line, tr("Open %s and enter this code"), p->st.url);
		set_card(p, line, p->st.code, tr("Waiting\xE2\x80\xA6"), false, false, false);
	} else if (p->st.code_failed) {
		set_card(p, tr("Couldn't load. Tap to retry"), NULL, NULL, false, false, true);
	} else {
		set_loading(p); /* the code is on its way */
	}
}

static void refresh(page_t *p) {
	const ui_actions_t *a = ui_actions();
	memset(&p->st, 0, sizeof p->st);
	p->st.liked = -1;
	if (a && a->sp_state) a->sp_state(p->svc, &p->st);
	set_signin(p, p->st.state == UI_SP_SIGNED_OUT);
	if (p->st.state != UI_SP_SIGNED_IN) p->liked_asked = false;
	sp_refresh_update(p);
	if (p->st.state == UI_SP_SIGNED_IN) {
		show_hidden(p->card, false);
		spinner_set(p->spinner, false, 0);
		show_rows(p, true);
		char count[96] = "";
		if (p->st.liked >= 0) fmt_songs(count, sizeof count, (size_t)p->st.liked);
		else if (a && a->sp_list && !p->liked_asked) { /* the count comes with the list */
			p->liked_asked = true;
			const ui_sp_item_t *items;
			size_t n;
			a->sp_list(services[p->svc].liked, &items, &n);
		}
		if (services[p->svc].count) set_row(p, ROW_LIKED, count);
		set_row(p, ROW_QUALITY, quality_name(p->svc, p->st.quality));
		set_row(p, ROW_ACCOUNT, p->st.user);
		return;
	}
	show_rows(p, false);
	switch (p->st.state) {
	case UI_SP_WIFI_OFF: set_card(p, tr("Wi-Fi is off"), NULL, NULL, true, false, false); break;
	case UI_SP_NO_NETWORK: set_card(p, tr("Not connected"), NULL, NULL, false, true, false); break;
	case UI_SP_SIGNED_OUT:
		set_signin_card(p);
		break;
	case UI_SP_CONNECTING: set_loading(p); break;
	case UI_SP_NOT_PREMIUM:
		set_account_card(p, tr("Spotify needs Premium"), p->st.user);
		card_more(p, NULL, tr("This account doesn't have a paid Premium plan. Upgrade it and tap Retry, or sign out and use another account."));
		break;
	/* UI_SP_OFFLINE (Wi-Fi up, the service unreachable) and UI_SP_STOPPED: Retry shows the page again (sp_retry),
	 * which starts the helper or has it try the service again. */
	default:
		if (p->st.saved) set_account_card(p, tr("Couldn't load"), "");
		else set_card(p, tr("Couldn't load. Tap to retry"), NULL, NULL, false, false, true);
		break;
	}
}

static void on_quality(void *ud, int choice) {
	const page_t *p = ud;
	const ui_actions_t *a = ui_actions();
	if (choice >= 0 && choice < N_QUALITIES && a && a->sp_set_quality)
		a->sp_set_quality(p->svc, services[p->svc].qualities[choice].kbps);
}

static void open_quality(page_t *p) {
	sheet_row_t rows[N_QUALITIES];
	for (int i = 0; i < N_QUALITIES; i++)
		rows[i] = (sheet_row_t){.kind = SHEET_ROW_CHECK, .text = tr(services[p->svc].qualities[i].name),
			.checked = services[p->svc].qualities[i].kbps == p->st.quality};
	sheet_open_rows(tr("Quality"), rows, N_QUALITIES, on_quality, p);
}

static void on_account(void *ud, int choice) {
	const page_t *p = ud;
	const ui_actions_t *a = ui_actions();
	if (choice == 0 && a && a->sp_sign_out) a->sp_sign_out(p->svc); /* the account event moves the page to the sign-in card */
}

static void open_account(page_t *p) {
	const sheet_row_t rows[] = {{.kind = SHEET_ROW_ACTION, .text = tr("Sign out")}};
	char body[160];
	/* TR: %s is the Spotify or TIDAL account name. */
	snprintf(body, sizeof body, tr("Signed in as %s"), p->st.user);
	if (p->st.user[0]) sheet_set_body(body); /* (not known while the service can't be reached) */
	sheet_open_rows(tr("Account"), rows, 1, on_account, p);
}

static void on_row(lv_event_t *e) {
	page_t *p = lv_event_get_user_data(e);
	int row = ROW_RECENT;
	while (row < ROW_ACCOUNT && p->row[row] != lv_event_get_current_target(e)) row++;
	switch (row) {
	case ROW_RECENT: nav_go(SCR_SP_PLAYLISTS, SP_ARG_RECENT); break;
	case ROW_MIXES: nav_go(SCR_SP_PLAYLISTS, SP_ARG_MIXES + p->svc); break;
	case ROW_LIKED: sp_list_open(services[p->svc].liked, "", tr(services[p->svc].liked_name)); break;
	case ROW_PLAYLISTS: nav_go(SCR_SP_PLAYLISTS, p->svc); break;
	case ROW_ALBUMS: nav_go(SCR_SP_ALBUMS, p->svc); break;
	case ROW_ARTISTS: nav_go(SCR_SP_PLAYLISTS, SP_ARG_ARTISTS + p->svc); break;
	case ROW_QUALITY: open_quality(p); break;
	default: open_account(p); break;
	}
}

/* ---- the screen ----------------------------------------------------------------------- */

static void show(page_t *p, int32_t scroll_y) {
	/* (signin is kept: a slide shows the page twice, and asking again would replace TIDAL's code; hide clears it) */
	p->liked_asked = false;
	sp_family_show(p->svc);
	refresh(p);
	lv_obj_update_layout(p->col);
	lv_obj_scroll_to_y(p->col, scroll_y, LV_ANIM_OFF);
}

static void show_spotify(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	show(&pages[SVC_SPOTIFY], scroll_y);
}

static void show_tidal(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	show(&pages[SVC_TIDAL], scroll_y);
}

static void hide_spotify(void) {
	set_signin(&pages[SVC_SPOTIFY], false);
	spinner_set(pages[SVC_SPOTIFY].spinner, false, 0);
	sp_family_hide();
}

static void hide_tidal(void) {
	set_signin(&pages[SVC_TIDAL], false);
	spinner_set(pages[SVC_TIDAL].spinner, false, 0);
	sp_family_hide();
}

static int32_t scroll_spotify(void) {
	return lv_obj_get_scroll_y(pages[SVC_SPOTIFY].col);
}

static int32_t scroll_tidal(void) {
	return lv_obj_get_scroll_y(pages[SVC_TIDAL].col);
}

void spotify_page_changed(void) {
	for (page_t *p = pages; p < pages + SVC_COUNT; p++)
		if (p->scr.root && !lv_obj_has_flag(p->scr.root, LV_OBJ_FLAG_HIDDEN)) refresh(p);
}

/* Spotify's Liked Songs cover. Sample the current night tint on each draw. */
static void liked_cover(lv_event_t *e) {
	lv_draw_rect_dsc_t d;
	lv_draw_rect_dsc_init(&d);
	d.radius = 4;
	d.bg_grad.dir = LV_GRAD_DIR_VER;
	d.bg_grad.stops[0].opa = d.bg_grad.stops[1].opa = LV_OPA_COVER;
	d.bg_grad.stops[0].color = nighttint_color(0x4920dd);
	d.bg_grad.stops[1].color = nighttint_color(0xa8c9e9);
	lv_area_t area;
	lv_obj_get_coords(lv_event_get_current_target(e), &area);
	lv_draw_rect(lv_event_get_layer(e), &d, &area);
}

static void create(sp_service_t svc) {
	page_t *p = &pages[svc];
	const char *name = services[svc].name;
	p->svc = svc;
	lv_obj_t *root = nav_make_root();
	p->scr = (nav_screen_t){.root = root, .show = svc == SVC_TIDAL ? show_tidal : show_spotify,
		.scroll_y = svc == SVC_TIDAL ? scroll_tidal : scroll_spotify, .hide = svc == SVC_TIDAL ? hide_tidal : hide_spotify};
	lv_obj_t *header = nav_header(root, name, true);
	lv_obj_t *col = p->col = lv_obj_create(root);
	lv_obj_remove_style_all(col);
	lv_obj_set_pos(col, 0, KIT_TOPBAR_H);
	lv_obj_set_size(col, 480, ROOT_H - KIT_TOPBAR_H);
	kit_bottom_inset(col); /* the last row scrolls clear of the mini player */
	lv_obj_add_flag(col, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_scroll_dir(col, LV_DIR_VER);
	nav_header_set_large_title(header, true);
	nav_header_track(header, col);
	nav_header_set_right(header, KIT_BAR_TARGET);
	sp_refresh_init(p, header);
	lv_obj_t *title = kit_large_title(col, name, 0);
	int mark_w = services[svc].mark.w;
	lv_obj_t *mark = kit_icon(col, services[svc].mark.font, services[svc].mark.glyph, services[svc].mark.role);
	lv_obj_update_layout(col);
	lv_obj_set_pos(mark, KIT_MARGIN - (lv_obj_get_width(mark) - mark_w) / 2,
		lv_obj_get_y(title) + (lv_obj_get_height(title) - lv_obj_get_height(mark)) / 2 + 1); /* (the capitals' middle) */
	lv_obj_set_x(title, KIT_MARGIN + mark_w + MARK_GAP);
	lv_obj_set_width(title, 480 - 2 * KIT_MARGIN - mark_w - MARK_GAP);
	const struct {
		const char *glyph, *name;
	} defs[N_ROWS] = {
		[ROW_RECENT] = {ICON_CLOCK_COUNTER_CLOCKWISE, TR_MARK("Recently Played")},
		[ROW_MIXES] = {ICON_BROADCAST, svc == SVC_SPOTIFY ? TR_MARK("Made For You") : TR_MARK("Mixes & Radio")},
		[ROW_LIKED] = {services[svc].liked_glyph, services[svc].liked_name},
		[ROW_PLAYLISTS] = {ICON_PLAYLIST, TR_MARK("Playlists")},
		[ROW_ALBUMS] = {ICON_VINYL_RECORD, TR_MARK("Albums")},
		[ROW_ARTISTS] = {ICON_MICROPHONE_STAGE, TR_MARK("Artists")},
		[ROW_QUALITY] = {ICON_MUSIC_NOTE, TR_MARK("Quality")},
		[ROW_ACCOUNT] = {ICON_GEAR_SIX, TR_MARK("Account")},
	};
	const int *rows = services[svc].rows;
	for (int i = 0; rows[i] != ROW_NONE; i++) {
		lv_obj_t *r = kit_hub_row(col, defs[rows[i]].glyph, tr(defs[rows[i]].name), ROWS_TOP + i * KIT_ROW_HUB_H,
			rows[i + 1] == ROW_NONE, on_row, p);
		p->row[rows[i]] = r;
		lv_obj_t *chip = kit_hub_row_set_plain(r, svc == SVC_SPOTIFY);
		if (svc != SVC_SPOTIFY) continue;
		if (rows[i] == ROW_LIKED) {
			lv_obj_add_event_cb(chip, liked_cover, LV_EVENT_DRAW_MAIN, NULL);
			style_text(lv_obj_get_child(chip, 0), &icons_f24, ROLE_WHITE);
		} else if (rows[i] == ROW_RECENT || rows[i] == ROW_MIXES || rows[i] == ROW_PLAYLISTS || rows[i] == ROW_ALBUMS || rows[i] == ROW_ARTISTS) {
			style_bg(chip, ROLE_SURFACE);
			if (rows[i] == ROW_MIXES) style_text(lv_obj_get_child(chip, 0), NULL, ROLE_SPOTIFY);
			lv_obj_set_style_radius(chip, 4, 0);
		}
	}
	make_card(p, col);
	p->spinner = spinner_create_page(col);
	nav_register(services[svc].screen, &p->scr);
}

void spotify_page_create(void) {
	for (int i = 0; i < SVC_COUNT; i++) create((sp_service_t)i);
}
