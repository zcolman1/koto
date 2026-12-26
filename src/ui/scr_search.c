#include "src/ui/scr_search.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "src/core/lang.h"
#include "src/core/prefs.h"
#include "src/ui/fmt.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/hilite.h"
#include "src/ui/keyboard.h"
#include "src/ui/kit.h"
#include "src/ui/mosaic.h"
#include "src/ui/nav.h"
#include "src/ui/nighttint.h"
#include "src/ui/origin.h"
#include "src/ui/recents.h"
#include "src/ui/rows.h"
#include "src/ui/scr_album.h"
#include "src/ui/scr_artist.h"
#include "src/ui/scr_playlists.h"
#include "src/ui/searchjob.h"
#include "src/ui/theme.h"
#include "src/ui/trackswipe.h"
#include "src/ui/ui.h"
#include "src/ui/vlist.h"

#define DEBOUNCE_MS 150 /* results follow the last key by this much */
#define RESULT_POLL_MS 20 /* how often a search under way is looked at; no timer runs without one */
#define ROOT_H (800 - KIT_STATUS_H)
#define BODY_H (ROOT_H - KIT_TOPBAR_H)
#define ROW_H KIT_ROW_TEXT_H /* the results' rows, and the recent searches' */
#define HEAD_H 40 /* a group's heading */
#define RECENT_HEAD_H KIT_TOUCH_MIN /* the recent searches' heading, as Clear is in it */
#define RECENT_TEXT_X (KIT_MARGIN + 28 + 16) /* after its icon */
#define RECENT_PREF "search.recent" /* recents_line's */
/* The field: a target as tall as the top bar from the back target's edge to x 464, with a 48 px box
 * centred in it. */
#define FIELD_X KIT_BAR_TARGET
#define FIELD_W (464 - FIELD_X)
#define FIELD_BOX_H 48
#define FIELD_PAD 16 /* the magnifier's inset in the box */
#define FIELD_GAP 12 /* from the magnifier to the text */
#define CLEAR_SIZE 48 /* the clear button's target, at the box's right end */
#define ART 64
#define CHIP 48 /* kit_icon_chip */

enum { G_ARTISTS, G_ALBUMS, G_PLAYLISTS, G_TRACKS, GROUPS };
/* The group names as kit_section_label writes them (its capitals), for a heading row's label. */
static const char *const group_names[GROUPS] = {TR_MARK("ARTISTS"), TR_MARK("ALBUMS"), TR_MARK("PLAYLISTS"), TR_MARK("TRACKS")};
/* A row's children; C_CHIP is the icon of a playlist with no covers, C_CLOCK a recent search's. */
enum { C_ART, C_TITLE, C_SUB, C_RIGHT, C_LINE, C_SECTION, C_CHIP, C_MOSAIC, C_CLOCK, C_COUNT };

static struct {
	nav_screen_t scr;
	lv_obj_t *ta, *clear, *body, *empty;
	keyboard_t *kb;
	bool kb_up; /* the keyboard was up when the page was left (hide), or as restore_state says */
	vlist_t *list;
	lv_timer_t *debounce; /* one-shot, restarted by each key; NULL when none is due */
	lib_search_t res;
	char searched[LIB_SEARCH_MAX_BYTES + 1]; /* the text res is for */
	searchjob_t *job; /* searches off the UI thread; only while the page is shown, and there is text */
	lv_timer_t *poll; /* while the job has a request */
	char asked[LIB_SEARCH_MAX_BYTES + 1]; /* the text of that request */
	int64_t asked_at;
	bool scroll_top; /* the result on its way goes to the top of the list */
	bool ask_again; /* the library changed while a search ran */
	bool stale; /* the results may be old: the next show searches again */
	bool save_due; /* Done was pressed before the results came: the query is saved if they find anything */
	recents_t recents;
	bool recent; /* the list shows them, not the results */
	bool fresh; /* the next show starts afresh */
} s;

void search_reset(void) {
	s.fresh = true;
}

static void show_obj(lv_obj_t *o, bool on) {
	if (on) lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
	else lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
}

static int64_t now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static size_t group_count(int g) {
	switch (g) {
	case G_ARTISTS: return s.res.n_artists;
	case G_ALBUMS: return s.res.n_albums;
	case G_PLAYLISTS: return s.res.n_playlists;
	default: return s.res.n_tracks;
	}
}

/* The results: each group that found something, as a heading row and then its rows. */
static size_t row_count(void) {
	size_t n = 0;
	for (int g = 0; g < GROUPS; g++)
		if (group_count(g)) n += 1 + group_count(g);
	return n;
}

/* Row i's group and item in it (SIZE_MAX: the group's heading); false past the end. */
static bool row_at(size_t i, int *group, size_t *item) {
	for (int g = 0; g < GROUPS; g++) {
		size_t n = group_count(g);
		if (!n) continue;
		if (i <= n) {
			*group = g;
			*item = i == 0 ? SIZE_MAX : i - 1;
			return true;
		}
		i -= n + 1;
	}
	return false;
}

/* ---- the search ---------------------------------------------------------- */

static bool has_text(const char *t) {
	for (; *t; t++)
		if (*t != ' ') return true;
	return false;
}

static void cancel_debounce(void) {
	if (s.debounce) lv_timer_delete(s.debounce);
	s.debounce = NULL;
}

static void run_search(bool scroll_top);

/* The line an empty list shows: "No results", or what is happening while a search runs. */
static void sync_empty(bool searching) {
	bool on = has_text(s.searched) || searching;
	lv_label_set_text(s.empty, searching ? tr("Searching\xe2\x80\xa6") : tr("No results"));
	if (on && row_count() == 0) lv_obj_remove_flag(s.empty, LV_OBJ_FLAG_HIDDEN);
	else lv_obj_add_flag(s.empty, LV_OBJ_FLAG_HIDDEN);
}

/* The list for what is there: the results or, with no search made or under way, the recent searches. */
static void sync_list(void) {
	s.recent = s.recents.n && !has_text(s.searched) && !s.asked[0];
	show_obj(vlist_header(s.list), s.recent);
	vlist_set_header_h(s.list, s.recent ? RECENT_HEAD_H : 0);
	if (s.recent) {
		vlist_set_count(s.list, s.recents.n);
		return;
	}
	size_t heads[GROUPS], k = 0, at = 0;
	for (int g = 0; g < GROUPS; g++) {
		if (!group_count(g)) continue;
		heads[k++] = at;
		at += 1 + group_count(g);
	}
	vlist_set_count_short(s.list, at, heads, k);
}

/* The query the results are for goes first in the recent searches: the person used them. */
static void save_query(void) {
	if (!row_count() || !recents_add(&s.recents, s.searched)) return;
	char line[RECENTS_LINE_CAP];
	recents_line(&s.recents, line, sizeof line);
	prefs_set(RECENT_PREF, line);
}

/* s.res holds what text found: shows it. */
static void show_results(const char *text) {
	snprintf(s.searched, sizeof s.searched, "%s", text);
	sync_list();
	if (s.scroll_top) vlist_scroll_to(s.list, 0);
	s.scroll_top = false;
	s.stale = false;
	if (s.save_due) save_query();
	s.save_due = false;
	sync_empty(false);
}

static void stop_job(void) {
	if (s.poll) lv_timer_delete(s.poll);
	s.poll = NULL;
	s.asked[0] = '\0';
	s.ask_again = false;
	searchjob_destroy(s.job);
	s.job = NULL;
}

static void poll_job(lv_timer_t *t) {
	(void)t;
	char text[sizeof s.asked];
	bool ok = false;
	if (!searchjob_take(s.job, &s.res, text, sizeof text, &ok)) return;
	if (!ok) memset(&s.res, 0, sizeof s.res);
	printf("search: \"%s\": %zu artists, %zu albums, %zu playlists, %zu tracks, %lld ms%s\n", text, s.res.n_artists,
		   s.res.n_albums, s.res.n_playlists, s.res.n_tracks, (long long)(now_ms() - s.asked_at), ok ? "" : " (failed)");
	lv_timer_delete(s.poll);
	s.poll = NULL;
	s.asked[0] = '\0';
	show_results(text);
	if (s.ask_again) {
		s.ask_again = false;
		run_search(false);
	}
}

/* Searches for the field's text, on the job's thread; poll_job shows what it found. scroll_top for a new query. */
static void run_search(bool scroll_top) {
	cancel_debounce();
	const char *text = lv_textarea_get_text(s.ta);
	s.scroll_top = s.scroll_top || scroll_top;
	library_t *lib = ui_library();
	if (lib && has_text(text) && !s.job) s.job = searchjob_create(library_reader(lib));
	if (!s.job || !has_text(text)) { /* nothing to find, or nowhere to look */
		stop_job();
		memset(&s.res, 0, sizeof s.res);
		show_results(text);
		return;
	}
	snprintf(s.asked, sizeof s.asked, "%s", text);
	s.asked_at = now_ms();
	searchjob_request(s.job, text);
	if (!s.poll) s.poll = lv_timer_create(poll_job, RESULT_POLL_MS, NULL);
	if (s.recent) sync_list(); /* they go as the search starts */
	sync_empty(true);
}

static void debounce_fired(lv_timer_t *t) {
	(void)t;
	s.debounce = NULL; /* a repeat_count of 1 deletes the timer after this */
	run_search(true);
}

/* The clear button shows while the field holds text. */
static void sync_clear(void) {
	if (!s.clear) return; /* the field is being built */
	if (lv_textarea_get_text(s.ta)[0]) lv_obj_remove_flag(s.clear, LV_OBJ_FLAG_HIDDEN);
	else lv_obj_add_flag(s.clear, LV_OBJ_FLAG_HIDDEN);
}

static void on_changed(lv_event_t *e) {
	(void)e;
	sync_clear();
	s.save_due = false;
	if (s.debounce) {
		lv_timer_reset(s.debounce);
		return;
	}
	s.debounce = lv_timer_create(debounce_fired, DEBOUNCE_MS, NULL);
	lv_timer_set_repeat_count(s.debounce, 1);
}

/* The field holds at most LIB_SEARCH_MAX_BYTES of UTF-8 (max_length counts characters). */
static void on_insert(lv_event_t *e) {
	const char *add = lv_event_get_param(e);
	if (!add || ((add[0] == LV_KEY_DEL || add[0] == LV_KEY_BACKSPACE) && !add[1])) return; /* a delete comes through here too */
	if (strlen(lv_textarea_get_text(s.ta)) + strlen(add) > LIB_SEARCH_MAX_BYTES)
		lv_textarea_set_insert_replace(s.ta, "");
}

/* A tap on the clear button empties the field and the results at once; the keyboard stays as it is. */
static void on_clear(lv_event_t *e) {
	(void)e;
	lv_textarea_set_text(s.ta, "");
	run_search(true);
}

/* ---- the keyboard -------------------------------------------------------- */

/* Up: the results end at the keyboard's top (y 470) and the field has its cursor; down: the full
 * height. The keyboard hides the mini player while it is up. */
static void kb_show(bool on) {
	keyboard_show(s.kb, on);
	if (on) lv_obj_add_state(s.ta, LV_STATE_FOCUSED);
	else lv_obj_remove_state(s.ta, LV_STATE_FOCUSED);
	lv_obj_set_height(s.body, on ? BODY_H - KBD_H : BODY_H);
}

static void on_kb_done(void *ud) {
	(void)ud;
	kb_show(false);
	if (strcmp(lv_textarea_get_text(s.ta), s.searched) == 0) save_query();
	else s.save_due = true; /* its results are still on their way */
}

static void on_field_click(lv_event_t *e) {
	(void)e;
	if (!keyboard_shown(s.kb)) kb_show(true);
}

/* A slide across the keys is typing, not a back swipe. */
static bool owns_touch(int32_t x, int32_t y) {
	return keyboard_owns_touch(s.kb, x, y);
}

/* ---- the recent searches --------------------------------------------------- */

static void on_recents_clear(lv_event_t *e) {
	(void)e;
	s.recents.n = 0;
	prefs_set(RECENT_PREF, "");
	sync_list();
}

/* A recent search again: its text in the field, searched for at once. */
static void search_recent(size_t i) {
	char text[sizeof s.recents.q[0]];
	snprintf(text, sizeof text, "%s", s.recents.q[i]);
	lv_textarea_set_text(s.ta, text);
	kb_show(false);
	run_search(true); /* and no debounce left from set_text */
}

/* Their heading, in the list's header: "RECENT", and Clear at its right. */
static void make_recent_head(lv_obj_t *head) {
	/* TR: the heading above the last searches made, on the Search page. */
	lv_obj_t *l = kit_section_label(head, tr("Recent"), KIT_MARGIN, (RECENT_HEAD_H - lv_font_get_line_height(type_caption)) / 2);
	lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_t *b = lv_obj_create(head);
	lv_obj_remove_style_all(b);
	lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(b, on_recents_clear, LV_EVENT_CLICKED, NULL);
	kit_press_fade(b);
	lv_obj_t *t = lv_label_create(b);
	style_text(t, type_secondary, ROLE_ACCENT);
	/* TR: the button that empties the list of recent searches. */
	lv_label_set_text(t, tr("Clear"));
	lv_obj_align(t, LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
	lv_obj_update_layout(t);
	int32_t w = lv_obj_get_width(t) + 2 * KIT_MARGIN;
	lv_obj_set_size(b, w, RECENT_HEAD_H);
	lv_obj_align(b, LV_ALIGN_TOP_RIGHT, 0, 0);
}

/* ---- rows ------------------------------------------------------------------ */

/* A press on an artist or an album: its page's backdrop starts building. */
static void on_press(lv_event_t *e) {
	int g;
	size_t i;
	if (!row_at(vlist_index_of(lv_event_get_current_target(e)), &g, &i) || i == SIZE_MAX) return;
	if (g == G_ARTISTS) artist_prepare(s.res.artists[i].id);
	else if (g == G_ALBUMS) album_prepare(&s.res.albums[i]);
}

static void on_tap(lv_event_t *e) {
	int g;
	size_t i = vlist_index_of(lv_event_get_current_target(e));
	if (s.recent) {
		if (i < s.recents.n) search_recent(i);
		return;
	}
	if (!row_at(i, &g, &i) || i == SIZE_MAX) return;
	save_query();
	if (g == G_ARTISTS) {
		artist_set_name(s.res.artists[i].name);
		nav_go(SCR_ARTIST, (intptr_t)s.res.artists[i].id);
	} else if (g == G_ALBUMS) {
		nav_hero_from(lv_obj_get_child(lv_event_get_current_target(e), C_ART));
		nav_go(SCR_ALBUM, (intptr_t)s.res.albums[i].id);
	} else if (g == G_PLAYLISTS) {
		s.stale = true; /* its page can rename or delete it */
		nav_go(SCR_PLAYLIST, (intptr_t)s.res.playlists[i].id);
	} else {
		/* The Tracks group is the queue, from the track tapped. */
		const ui_actions_t *act = ui_actions();
		const char *paths[sizeof s.res.tracks / sizeof s.res.tracks[0]];
		for (size_t k = 0; k < s.res.n_tracks; k++)
			paths[k] = s.res.tracks[k].path;
		char origin[600];
		origin_now(origin, sizeof origin);
		if (act && act->play) act->play(paths, s.res.n_tracks, i, -1, tr("Search"), origin);
	}
}

static void playlist_deleted(void) {
	run_search(false);
}

static void on_long(lv_obj_t *row) {
	int g;
	size_t i;
	if (!row_at(vlist_index_of(row), &g, &i) || i == SIZE_MAX || g == G_ARTISTS) return;
	save_query();
	if (g == G_ALBUMS) {
		rows_album_sheet(&s.res.albums[i], NULL);
	} else if (g == G_PLAYLISTS) {
		s.stale = true; /* Rename is another page */
		playlists_sheet(&s.res.playlists[i], playlist_deleted);
	} else {
		rows_track_sheet(&s.res.tracks[i], NULL);
	}
}

static lv_obj_t *row_label(lv_obj_t *row, const lv_font_t *font, role_t role, lv_text_align_t align) {
	lv_obj_t *l = kit_label(row, font, role, 1); /* place() gives the width */
	lv_obj_set_style_text_align(l, align, 0);
	return l;
}

static bool swiped(lv_obj_t *row, lib_track_t *out) {
	int g;
	size_t i;
	if (s.recent || !row_at(vlist_index_of(row), &g, &i) || i == SIZE_MAX || g != G_TRACKS) return false;
	*out = s.res.tracks[i];
	return true;
}

static const trackswipe_row_t swipes = {.track = swiped};

/* One row for every form: a group's heading (a section label), an artist, an album (with its art), a playlist (with
 * its mosaic), a track or a recent search (with a clock). The shared rows' look (rows.h): the art at the margin, text
 * from ROWS_TEXT_X after it, else from the margin, and a hairline from where the text starts. */
static lv_obj_t *make_row(void *ud, lv_obj_t *parent) {
	(void)ud;
	lv_obj_t *r = lv_obj_create(parent);
	lv_obj_remove_style_all(r);
	style_press_only(r, ROLE_SURFACE);
	lv_obj_remove_flag(r, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(r, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_t *art = rows_art_create(r, ART);
	lv_obj_set_pos(art, KIT_MARGIN, (ROW_H - ART) / 2);
	row_label(r, type_body, ROLE_TEXT, LV_TEXT_ALIGN_LEFT);
	row_label(r, type_secondary, ROLE_TEXT_DIM, LV_TEXT_ALIGN_LEFT);
	row_label(r, type_secondary, ROLE_TEXT_DIM, LV_TEXT_ALIGN_RIGHT);
	rows_line(r, KIT_MARGIN);
	kit_section_label(r, "", KIT_MARGIN, HEAD_H - lv_font_get_line_height(type_caption) - 6);
	lv_obj_set_pos(kit_icon_chip(r, ICON_PLAYLIST, false), KIT_MARGIN + (ART - CHIP) / 2, (ROW_H - CHIP) / 2);
	lv_obj_set_pos(mosaic_create_sized(r, ART), KIT_MARGIN, (ROW_H - ART) / 2);
	lv_obj_align(kit_icon(r, &icons_r28, ICON_CLOCK_COUNTER_CLOCKWISE, ROLE_TEXT_DIM), LV_ALIGN_LEFT_MID, KIT_MARGIN, 0);
	lv_obj_add_event_cb(r, on_tap, LV_EVENT_SHORT_CLICKED, NULL);
	lv_obj_add_event_cb(r, on_press, LV_EVENT_PRESSED, NULL);
	rows_on_long_press(r, on_long);
	trackswipe_row(r, &swipes);
	return r;
}

/* Moves and sizes a label only when it is not there already. */
static void place(lv_obj_t *o, int x, int y, int w) {
	if (lv_obj_get_x(o) != x || lv_obj_get_y(o) != y) lv_obj_set_pos(o, x, y);
	if (lv_obj_get_width(o) != w) lv_obj_set_width(o, w);
}

typedef enum { LEAD_NONE, LEAD_ART, LEAD_PLAYLIST, LEAD_RECENT } lead_t;

/* A row's layout: what leads it, the text's left edge and width, a second line or not (without one the title is
 * centred), the right-hand label's text or none. */
static void form(lv_obj_t *row, lead_t lead, bool two, const char *right) {
	int body = lv_font_get_line_height(type_body), sec = lv_font_get_line_height(type_secondary);
	int w = (int)lv_obj_get_width(row); /* less than 480 beside the fast-scroll bar */
	int end = (w > 0 ? w : 480) - KIT_MARGIN, y = (ROW_H - body - (two ? sec : 0)) / 2;
	int x = lead == LEAD_NONE ? KIT_MARGIN : lead == LEAD_RECENT ? RECENT_TEXT_X : ROWS_TEXT_X;
	show_obj(lv_obj_get_child(row, C_ART), lead == LEAD_ART);
	show_obj(lv_obj_get_child(row, C_TITLE), true);
	show_obj(lv_obj_get_child(row, C_SUB), two);
	show_obj(lv_obj_get_child(row, C_RIGHT), right != NULL);
	show_obj(lv_obj_get_child(row, C_LINE), true);
	show_obj(lv_obj_get_child(row, C_SECTION), false);
	show_obj(lv_obj_get_child(row, C_CLOCK), lead == LEAD_RECENT);
	if (lead != LEAD_PLAYLIST) playlists_lead(lv_obj_get_child(row, C_MOSAIC), lv_obj_get_child(row, C_CHIP), NULL);
	place(lv_obj_get_child(row, C_TITLE), x, y, end - rows_right_room(right) - x);
	place(lv_obj_get_child(row, C_SUB), x, y + body, end - x);
	if (right) place(lv_obj_get_child(row, C_RIGHT), end - ROWS_RIGHT_W, y + (body - sec) / 2, ROWS_RIGHT_W);
	lv_obj_t *line = lv_obj_get_child(row, C_LINE);
	if (lv_obj_get_style_x(line, 0) != x) {
		lv_obj_set_x(line, x);
		lv_obj_send_event(row, LV_EVENT_SIZE_CHANGED, NULL); /* rows_line fits its length to the row again */
	}
	lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
}

/* A group's heading: its section label alone, on the page (HEAD_H tall). NULL: an empty row. */
static void heading(lv_obj_t *row, const char *text) {
	for (int c = 0; c < C_COUNT; c++) show_obj(lv_obj_get_child(row, c), c == C_SECTION && text);
	if (text) kit_label_set(lv_obj_get_child(row, C_SECTION), text);
	lv_obj_remove_flag(row, LV_OBJ_FLAG_CLICKABLE);
}

/* The text to bind as the row's title, and the label's recolour set to suit it, before the text is
 * set. A title the search matched, that fits the label whole, is marked up in the accent
 * (hilite_markup; the colour is read now, and a rebind after an appearance switch reads it again).
 * Anything else is the title as it is, with recolour off: no match, a '#' in it (hilite_find), or a
 * title too long for its label, which LVGL's "..." cut mis-measures once it holds a recolour
 * command. NULL title: "". */
static const char *title_text(lv_obj_t *row, const char *title, char *buf, size_t cap) {
	lv_obj_t *label = lv_obj_get_child(row, C_TITLE);
	size_t start, len;
	bool mark = title && hilite_find(title, s.searched, &start, &len) &&
				lv_text_get_width(title, (uint32_t)strlen(title), type_body, 0) <= lv_obj_get_style_width(label, 0); /* as set by form(); the laid-out width lags a bind */
	lv_label_set_recolor(label, mark);
	if (!mark) return title ? title : "";
	hilite_markup(buf, cap, title, start, len, nighttint_rgb(style_rgb(ROLE_ACCENT)));
	return buf;
}

static void bind_row(void *ud, lv_obj_t *row, size_t index) {
	(void)ud;
	trackswipe_rebind(row);
	int g;
	size_t i;
	char line[300], dur[24], marked[sizeof(((lib_track_t *)0)->title) + 16], shown[128];
	if (s.recent) {
		if (index >= s.recents.n) {
			heading(row, NULL);
			return;
		}
		form(row, LEAD_RECENT, false, NULL);
		lv_label_set_recolor(lv_obj_get_child(row, C_TITLE), false);
		rows_bind(row, NULL, s.recents.q[index], ROLE_TEXT, NULL, NULL);
		return;
	}
	if (!row_at(index, &g, &i)) {
		heading(row, NULL);
		return;
	}
	if (i == SIZE_MAX) {
		/* TR: a section heading above the results, written in capitals. */
		heading(row, tr(group_names[g]));
	} else if (g == G_ARTISTS) {
		const lib_artist_t *a = &s.res.artists[i];
		form(row, LEAD_NONE, true, NULL);
		char na[64], nt[64];
		fmt_albums(na, sizeof na, (size_t)a->albums);
		fmt_tracks(nt, sizeof nt, (size_t)a->tracks);
		snprintf(line, sizeof line, "%s \xc2\xb7 %s", na, nt);
		const char *name = title_text(row, a->name, marked, sizeof marked);
		/* Unmarked (no match to highlight): the stored "Unknown artist" shows in the language. */
		if (name == a->name) name = fmt_shown_name(a->name, shown, sizeof shown);
		rows_bind(row, NULL, name, ROLE_TEXT, line, NULL);
	} else if (g == G_ALBUMS) {
		const lib_album_t *a = &s.res.albums[i];
		form(row, LEAD_ART, true, NULL);
		rows_art_bind(lv_obj_get_child(row, C_ART), a);
		rows_bind(row, NULL, title_text(row, a->title, marked, sizeof marked), ROLE_TEXT,
				  fmt_shown_name(a->artist, shown, sizeof shown), "");
	} else if (g == G_PLAYLISTS) {
		const lib_playlist_t *p = &s.res.playlists[i];
		playlists_folder(p->path, line, sizeof line);
		form(row, LEAD_PLAYLIST, line[0] != '\0', NULL);
		playlists_lead(lv_obj_get_child(row, C_MOSAIC), lv_obj_get_child(row, C_CHIP), p);
		rows_bind(row, NULL, title_text(row, p->name, marked, sizeof marked), ROLE_TEXT, line, NULL);
	} else {
		const lib_track_t *t = &s.res.tracks[i];
		fmt_duration(dur, sizeof dur, t->duration_ms);
		form(row, LEAD_NONE, true, dur);
		snprintf(line, sizeof line, "%s \xc2\xb7 %s", fmt_shown_name(t->artist, shown, sizeof shown), t->album);
		rows_bind(row, NULL, title_text(row, t->title, marked, sizeof marked),
				  strcmp(t->path, ui_playing_path()) == 0 ? ROLE_ACCENT : ROLE_TEXT, line, dur);
	}
}

/* ---- the screen ------------------------------------------------------------ */

static void show(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	if (s.fresh) {
		s.fresh = false;
		lv_textarea_set_text(s.ta, "");
		run_search(true); /* nothing: an empty list (and no debounce left from set_text) */
		sync_clear();
		keyboard_set_page(s.kb, KBD_PAGE_LETTERS);
		kb_show(true);
		return;
	}
	kb_show(s.kb_up); /* hide put it down, so another page has the mini player */
	/* Left before a debounce ran or a result came: search for what the field holds now. Results that may be old stay
	 * until the new ones come. */
	if (strcmp(lv_textarea_get_text(s.ta), s.searched) != 0 || (s.stale && has_text(s.searched))) run_search(false);
	vlist_scroll_to(s.list, scroll_y);
}

static void save_state(char *out, size_t cap) {
	snprintf(out, cap, "%c%c%s", keyboard_shown(s.kb) ? '1' : '0', '0' + (int)keyboard_page(s.kb), lv_textarea_get_text(s.ta));
}

static void restore_state(const char *state) {
	if (strlen(state) < 2) return;
	s.fresh = false; /* Forward must not run Home's fresh-search reset. */
	lv_textarea_set_text(s.ta, state + 2);
	cancel_debounce();
	sync_clear();
	keyboard_set_page(s.kb, (kbd_page_t)(state[1] - '0')); /* out of range: letters */
	s.kb_up = state[0] == '1';
	kb_show(s.kb_up);
}

/* The keyboard goes down with the page (show puts it back), so the next page has the mini player. */
static void hide(void) {
	stop_job();
	cancel_debounce();
	s.kb_up = keyboard_shown(s.kb);
	kb_show(false);
}

static int32_t scroll_y(void) {
	return vlist_scroll_y(s.list);
}

static bool visible(void) {
	return !lv_obj_has_flag(s.scr.root, LV_OBJ_FLAG_HIDDEN);
}

/* A scan may add or remove what was found: search again, where the list is. */
static void library_changed(void) {
	if (!visible()) s.stale = true;
	if (!visible() || !has_text(s.searched)) return;
	/* A scan's progress comes faster than a search of a huge library: each would interrupt the one before. */
	if (s.asked[0]) s.ask_again = true;
	else run_search(false);
}

static void rebind(void) {
	if (visible()) vlist_rebind(s.list);
}

/* The visible box: surface, radius 12, 48 px tall. Its left padding clears the magnifier and its
 * right one the clear button. */
static void style_field(lv_obj_t *ta, int text_x) {
	int pad = (FIELD_BOX_H - lv_font_get_line_height(type_body)) / 2;
	style_text(ta, type_body, ROLE_TEXT);
	style_bg(ta, ROLE_SURFACE);
	lv_obj_set_style_radius(ta, 12, 0);
	lv_obj_set_style_border_width(ta, 0, 0);
	lv_obj_set_style_border_width(ta, 0, LV_STATE_FOCUSED);
	lv_obj_set_style_outline_width(ta, 0, LV_STATE_FOCUS_KEY);
	lv_obj_set_style_pad_left(ta, text_x, 0);
	lv_obj_set_style_pad_right(ta, CLEAR_SIZE, 0);
	lv_obj_set_style_pad_ver(ta, pad, 0);
	lv_obj_set_scrollbar_mode(ta, LV_SCROLLBAR_MODE_OFF);
	style_apply(ta, PROP_TEXT, ROLE_TEXT_DIM, LV_PART_TEXTAREA_PLACEHOLDER);
	style_apply(ta, PROP_BORDER, ROLE_ACCENT, LV_PART_CURSOR | LV_STATE_FOCUSED);
	lv_obj_set_style_border_width(ta, 2, LV_PART_CURSOR | LV_STATE_FOCUSED);
	/* A steady cursor: a blinking one is an endless animation, which keeps the main loop
	 * waking every frame. */
	lv_obj_set_style_anim_duration(ta, 0, LV_PART_CURSOR | LV_STATE_FOCUSED);
}

void search_create(void) {
	lv_obj_t *root = nav_make_root();
	s.scr = (nav_screen_t){.root = root, .show = show, .scroll_y = scroll_y, .library_changed = library_changed,
						   .now_playing_changed = rebind, .art_ready = rebind, .hide = hide,
						   .save_state = save_state, .restore_state = restore_state, .owns_touch = owns_touch};
	lv_obj_t *header = nav_header(root, tr("Search"), true); /* the next page's back label */
	nav_header_set_labels(header, false, false); /* the field takes the bar: the chevron alone */

	/* The field. The bar-tall target is a transparent object under the box, so a tap just above or below
	 * the box focuses it too; the magnifier and the clear button sit over the box. */
	lv_obj_t *target = lv_obj_create(header);
	lv_obj_remove_style_all(target);
	lv_obj_set_pos(target, FIELD_X, 0);
	lv_obj_set_size(target, FIELD_W, KIT_TOPBAR_H);
	lv_obj_remove_flag(target, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(target, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(target, on_field_click, LV_EVENT_CLICKED, NULL);

	int box_y = (KIT_TOPBAR_H - FIELD_BOX_H) / 2;
	lv_obj_t *mag = kit_icon(header, &icons_r24, ICON_MAGNIFYING_GLASS, ROLE_TEXT_DIM);
	lv_obj_update_layout(mag);
	int text_x = FIELD_PAD + lv_obj_get_width(mag) + FIELD_GAP;
	s.ta = lv_textarea_create(header);
	style_field(s.ta, text_x);
	lv_textarea_set_one_line(s.ta, true);
	lv_textarea_set_placeholder_text(s.ta, tr("Search"));
	lv_textarea_set_max_length(s.ta, LIB_SEARCH_MAX_BYTES); /* characters; on_insert keeps to the bytes */
	lv_obj_set_pos(s.ta, FIELD_X, box_y);
	lv_obj_set_size(s.ta, FIELD_W, FIELD_BOX_H);
	lv_obj_add_event_cb(s.ta, on_insert, LV_EVENT_INSERT, NULL);
	lv_obj_add_event_cb(s.ta, on_changed, LV_EVENT_VALUE_CHANGED, NULL);
	lv_obj_add_event_cb(s.ta, on_field_click, LV_EVENT_CLICKED, NULL);
	lv_obj_move_foreground(mag); /* over the box */
	lv_obj_set_pos(mag, FIELD_X + FIELD_PAD, box_y + (FIELD_BOX_H - lv_obj_get_height(mag)) / 2);

	s.clear = lv_obj_create(header);
	lv_obj_remove_style_all(s.clear);
	lv_obj_set_size(s.clear, CLEAR_SIZE, CLEAR_SIZE);
	lv_obj_set_pos(s.clear, FIELD_X + FIELD_W - CLEAR_SIZE, box_y);
	lv_obj_remove_flag(s.clear, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(s.clear, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(s.clear, on_clear, LV_EVENT_CLICKED, NULL);
	lv_obj_center(kit_icon(s.clear, &icons_f24, ICON_X_CIRCLE, ROLE_TEXT_DIM));
	lv_obj_add_flag(s.clear, LV_OBJ_FLAG_HIDDEN);

	/* Made full height, so the pool covers the list with the keyboard down. */
	s.body = rows_body(root);
	s.list = vlist_create(s.body, ROW_H, RECENT_HEAD_H, make_row, bind_row, NULL);
	vlist_set_short_h(s.list, HEAD_H, GROUPS);
	make_recent_head(vlist_header(s.list));
	vlist_set_fastscroll(s.list, NULL, NULL);
	nav_header_track(header, vlist_scroller(s.list));
	s.empty = lv_label_create(s.body);
	style_text(s.empty, type_body, ROLE_TEXT_DIM);
	lv_label_set_text(s.empty, tr("No results"));
	lv_obj_align(s.empty, LV_ALIGN_TOP_MID, 0, 32);
	lv_obj_add_flag(s.empty, LV_OBJ_FLAG_HIDDEN);

	s.kb = keyboard_create(root, s.ta, tr("Done"), on_kb_done, NULL); /* at the bottom of the screen, y 470-800 */
	kb_show(false);
	recents_parse(&s.recents, prefs_get(RECENT_PREF, ""));
	sync_list();
	nav_register(SCR_SEARCH, &s.scr);
}
