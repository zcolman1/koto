#include "src/ui/scr_zones.h"

#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "src/app/clock.h"
#include "src/core/lang.h"
#include "src/core/zones.h"
#include "src/ui/datetime.h"
#include "src/ui/fonts/fonts.h"
#include "src/ui/fonts/icons.h"
#include "src/ui/keyboard.h"
#include "src/ui/kit.h"
#include "src/ui/nav.h"
#include "src/ui/rows.h"
#include "src/ui/theme.h"
#include "src/ui/vlist.h"

#define REGIONS_MAX 16
#define BODY_H (800 - KIT_STATUS_H - KIT_TOPBAR_H)
#define QUERY_MAX 40
#define OFF_UNREAD INT16_MIN
#define OFF_NONE (INT16_MIN + 1)
#define ICON_GAP 8 /* between a row's text and its icons, and between those */
/* The search field: as Radio's search. */
#define FIELD_X KIT_BAR_TARGET
#define FIELD_W (464 - FIELD_X)
#define FIELD_H 48
#define FIELD_PAD 16
#define FIELD_GAP 12

/* Two pages, each a nav entry with a root of its own, so a back swipe from a region's cities previews the
 * regions under it (one root holding both levels previewed Date & time, then landed on the regions). The search is
 * the cities page too, over every region's zones: its route state begins with SEARCH_MARK, no region's name does. */
enum { REGIONS, CITIES };
#define SEARCH_MARK '?'
#define SEARCHED "?"

static struct {
	nav_screen_t scr;
	lv_obj_t *header, *body, *note;
	vlist_t *list;
} pg[2];

static struct {
	char regions[REGIONS_MAX][16];
	size_t nregions;
	lv_obj_t *search_btn;
	/* The cities page's zones: its region's, or all of them for the search. */
	char **zones;
	size_t nzones;
	int16_t *off;  /* each zone's offset now in minutes, read when its row is first bound */
	uint16_t *hit; /* the rows: indexes of zones */
	size_t nhit;
	char loaded[16]; /* whose zones they are: a region, SEARCHED for all, "" for none */
	char region[16]; /* the cities page's region: its route state */
	char cur[64];    /* the current zone, worked out when a page is shown (not per row) */
	/* The search, its parts made the first time it opens. */
	bool searching;
	bool kb_up; /* the keyboard was up when the search was left */
	lv_obj_t *field, *ta, *clear;
	keyboard_t *kb;
} s;

static void free_zones(void) {
	zones_free(s.zones, s.nzones);
	free(s.off);
	free(s.hit);
	s.zones = NULL;
	s.off = NULL;
	s.hit = NULL;
	s.nzones = s.nhit = 0;
	s.loaded[0] = '\0';
}

static void current_zone(void) {
	ui_clock_t c;
	datetime_get(&c);
	snprintf(s.cur, sizeof s.cur, "%s", c.zone);
}

/* The line an empty list shows; NULL for none. */
static void set_note(int k, const char *text) {
	if (text) lv_label_set_text(pg[k].note, text);
	lv_obj_set_flag(pg[k].note, LV_OBJ_FLAG_HIDDEN, !text);
}

/* ---- the rows: a text row and, at its right, a check (the current one) and a caret (it opens a level) ---- */

enum { ROW_TITLE = 1, ROW_SUB = 2, ROW_CHECK = -2, ROW_CARET = -1 }; /* rows_make_text's children, then ours at the end */

static int32_t icon_w(void) {
	static int32_t w;
	if (!w) w = lv_text_get_width(ICON_CHECK, (uint32_t)strlen(ICON_CHECK), &icons_r24, 0);
	return w;
}

/* After rows_make_text's own: its text ends before the icons. */
static void on_row_size(lv_event_t *e) {
	lv_obj_t *r = lv_event_get_target_obj(e);
	int32_t icons = (int32_t)(intptr_t)lv_event_get_user_data(e); /* the most it shows */
	int32_t w = lv_obj_get_width(r) - 2 * KIT_MARGIN - icons * (icon_w() + ICON_GAP);
	if (w <= 0) return;
	lv_obj_set_width(lv_obj_get_child(r, ROW_TITLE), w);
	lv_obj_set_width(lv_obj_get_child(r, ROW_SUB), w);
}

static lv_obj_t *make_row(lv_obj_t *parent, bool caret, lv_event_cb_t cb) {
	lv_obj_t *r = rows_make_text(NULL, parent);
	lv_obj_align(kit_icon(r, &icons_r24, ICON_CHECK, ROLE_ACCENT), LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
	lv_obj_align(kit_icon(r, &icons_r24, ICON_CARET_RIGHT, ROLE_TEXT_FAINT), LV_ALIGN_RIGHT_MID, -KIT_MARGIN, 0);
	lv_obj_add_event_cb(r, on_row_size, LV_EVENT_SIZE_CHANGED, (void *)(intptr_t)(caret ? 2 : 1));
	lv_obj_add_event_cb(r, cb, LV_EVENT_CLICKED, NULL);
	return r;
}

static void bind_row(lv_obj_t *row, const char *title, const char *sub, bool here, bool caret) {
	rows_bind(row, NULL, title, here ? ROLE_ACCENT : ROLE_TEXT, sub, NULL);
	lv_obj_t *check = lv_obj_get_child(row, ROW_CHECK), *c = lv_obj_get_child(row, ROW_CARET);
	lv_obj_set_flag(check, LV_OBJ_FLAG_HIDDEN, !here);
	lv_obj_set_flag(c, LV_OBJ_FLAG_HIDDEN, !caret);
	lv_obj_set_x(check, -KIT_MARGIN - (caret ? icon_w() + ICON_GAP : 0));
}

/* ---- the regions ---- */

static void on_region(lv_event_t *e) {
	size_t i = vlist_index_of(lv_event_get_current_target(e));
	if (i >= s.nregions) return;
	if (strcmp(s.regions[i], "UTC") == 0) { /* a zone of its own, no second level */
		datetime_set_zone("UTC");
		nav_back();
	} else {
		nav_go_state(SCR_ZONE_CITIES, 0, s.regions[i]);
	}
}

/* A search of its own each time: no text, the keyboard up. */
static void on_search(lv_event_t *e) {
	(void)e;
	const char state[] = {SEARCH_MARK, '1', '0' + KBD_PAGE_LETTERS, '\0'};
	nav_go_state(SCR_ZONE_CITIES, 0, state);
}

static lv_obj_t *make_region(void *ud, lv_obj_t *parent) {
	(void)ud;
	return make_row(parent, true, on_region);
}

static void bind_region(void *ud, lv_obj_t *row, size_t index) {
	(void)ud;
	if (index >= s.nregions) {
		bind_row(row, "", "", false, false);
		return;
	}
	const char *name = s.regions[index];
	size_t n = strlen(name);
	bool here = strcmp(name, s.cur) == 0 || (strncmp(name, s.cur, n) == 0 && s.cur[n] == '/');
	bind_row(row, name, "", here, strcmp(name, "UTC") != 0);
}

static void regions_show(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	current_zone();
	s.nregions = zones_regions(zones_root(), s.regions, REGIONS_MAX);
	vlist_set_count(pg[REGIONS].list, s.nregions);
	vlist_rebind(pg[REGIONS].list);
	vlist_scroll_to(pg[REGIONS].list, scroll_y);
	set_note(REGIONS, s.nregions ? NULL : tr("No time zones found"));
	lv_obj_set_flag(s.search_btn, LV_OBJ_FLAG_HIDDEN, !s.nregions); /* nothing to search */
}

static int32_t regions_scroll_y(void) {
	return lv_obj_get_scroll_y(vlist_scroller(pg[REGIONS].list));
}

/* ---- the zones: a region's cities, or the search's results ---- */

/* The list takes ownership of zones (NULL for none), every one of them a row. */
static void set_zones(char **zones, size_t n, const char *whose) {
	free_zones();
	if (!zones) return;
	s.zones = zones;
	s.nzones = n;
	snprintf(s.loaded, sizeof s.loaded, "%s", whose);
	if (n == 0 || n > UINT16_MAX) return;
	s.off = malloc(n * sizeof *s.off);
	s.hit = malloc(n * sizeof *s.hit);
	if (!s.off || !s.hit) {
		free_zones();
		return;
	}
	for (size_t i = 0; i < n; i++) {
		s.off[i] = OFF_UNREAD;
		s.hit[i] = (uint16_t)i;
	}
	s.nhit = n;
}

/* Every region's zones, in the regions' order, and UTC. */
static void load_all(void) {
	char **all = NULL;
	size_t n = 0;
	if (!s.nregions) s.nregions = zones_regions(zones_root(), s.regions, REGIONS_MAX);
	for (size_t r = 0; r < s.nregions; r++) {
		size_t nz = 0;
		char **v;
		if (strcmp(s.regions[r], "UTC") == 0) {
			v = malloc(sizeof *v);
			if (v && (v[0] = strdup("UTC"))) nz = 1;
		} else {
			v = zones_list(zones_root(), s.regions[r], &nz);
		}
		char **more = nz ? realloc(all, (n + nz) * sizeof *all) : NULL;
		if (!more) {
			zones_free(v, nz);
			continue;
		}
		all = more;
		memcpy(all + n, v, nz * sizeof *all);
		n += nz;
		free(v); /* its names are all's now */
	}
	set_zones(all, n, SEARCHED);
}

/* How well zone matches q (lower case): 2 where a word of its city begins with it, 1 where its whole name
 * ("america/new york") has it anywhere, else 0. "" matches everything alike. */
static int match(const char *zone, const char *q) {
	char name[64];
	size_t n = 0;
	if (!q[0]) return 1;
	for (; zone[n] && n + 1 < sizeof name; n++) name[n] = zone[n] == '_' ? ' ' : (char)tolower((unsigned char)zone[n]);
	name[n] = '\0';
	const char *slash = strchr(name, '/'), *city = slash ? slash + 1 : name;
	for (const char *at = city; (at = strstr(at, q)); at++)
		if (at == city || !isalnum((unsigned char)at[-1])) return 2;
	return strstr(name, q) ? 1 : 0;
}

/* The field's text without the spaces around it, in lower case. */
static void query(char *out, size_t cap) {
	const char *t = lv_textarea_get_text(s.ta);
	size_t n = 0;
	while (*t == ' ') t++;
	for (; *t && n + 1 < cap; t++) out[n++] = (char)tolower((unsigned char)*t);
	while (n > 0 && out[n - 1] == ' ') n--;
	out[n] = '\0';
}

/* The rows for the field's text: the cities it begins a word of, then the other matches. */
static void filter(void) {
	char q[QUERY_MAX * 4 + 1];
	query(q, sizeof q);
	s.nhit = 0;
	for (int want = 2; want > 0 && s.hit; want--)
		for (size_t i = 0; i < s.nzones; i++)
			if (match(s.zones[i], q) == want) s.hit[s.nhit++] = (uint16_t)i;
}

static void sync_list(int32_t scroll_y) {
	vlist_set_count(pg[CITIES].list, s.nhit);
	vlist_rebind(pg[CITIES].list);
	vlist_scroll_to(pg[CITIES].list, scroll_y);
	set_note(CITIES, s.nhit ? NULL : s.nzones ? tr("No results") : tr("No time zones found"));
}

static void on_city(lv_event_t *e) {
	size_t i = vlist_index_of(lv_event_get_current_target(e));
	if (i >= s.nhit) return;
	datetime_set_zone(s.zones[s.hit[i]]);
	nav_back_past(SCR_ZONE_CITIES, SCR_ZONES); /* to the Date & time controls */
}

static lv_obj_t *make_city(void *ud, lv_obj_t *parent) {
	(void)ud;
	return make_row(parent, false, on_city);
}

/* The offset now of zone i: "UTC+11:00"; "" when it cannot be read. */
static void offset_text(size_t i, char *out, size_t cap) {
	if (s.off[i] == OFF_UNREAD) {
		int o;
		s.off[i] = zones_offset(s.zones[i], time(NULL), &o) ? (int16_t)o : OFF_NONE;
	}
	if (s.off[i] == OFF_NONE) out[0] = '\0';
	else clock_offset_label(s.off[i], out, cap);
}

static void bind_city(void *ud, lv_obj_t *row, size_t index) {
	(void)ud;
	if (index >= s.nhit) {
		bind_row(row, "", "", false, false);
		return;
	}
	size_t i = s.hit[index];
	const char *zone = s.zones[i], *slash = strchr(zone, '/');
	char shown[64], off[16], sub[48];
	zones_shown(zone, shown, sizeof shown);
	offset_text(i, off, sizeof off);
	if (!slash) sub[0] = '\0'; /* UTC: its name says it */
	else if (s.searching) snprintf(sub, sizeof sub, "%.*s%s%s", (int)(slash - zone), zone, off[0] ? " \xc2\xb7 " : "", off);
	else snprintf(sub, sizeof sub, "%s", off);
	bind_row(row, shown, sub, strcmp(zone, s.cur) == 0, false);
}

/* ---- the search's field and keyboard ---- */

static void kb_show(bool on) {
	if (!s.kb) return;
	keyboard_show(s.kb, on);
	lv_obj_set_state(s.ta, LV_STATE_FOCUSED, on);
	lv_obj_set_height(pg[CITIES].body, on ? BODY_H - KBD_H : BODY_H);
}

/* The list follows each key: the action only puts the keyboard down. */
static void on_kb_action(void *ud) {
	(void)ud;
	kb_show(false);
}

static void on_field_click(lv_event_t *e) {
	(void)e;
	if (!keyboard_shown(s.kb)) kb_show(true);
}

static void on_changed(lv_event_t *e) {
	(void)e;
	if (!s.clear) return; /* the field is being built */
	lv_obj_set_flag(s.clear, LV_OBJ_FLAG_HIDDEN, !lv_textarea_get_text(s.ta)[0]);
	if (!s.searching || !s.zones) return; /* restore_state: cities_show filters */
	filter();
	sync_list(0);
}

static void on_clear(lv_event_t *e) {
	(void)e;
	lv_textarea_set_text(s.ta, "");
}

static lv_obj_t *plain(lv_obj_t *parent, int32_t x, int32_t y, int32_t w, int32_t h, lv_event_cb_t cb) {
	lv_obj_t *o = lv_obj_create(parent);
	lv_obj_remove_style_all(o);
	lv_obj_set_pos(o, x, y);
	lv_obj_set_size(o, w, h);
	lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(o, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(o, cb, LV_EVENT_CLICKED, NULL);
	return o;
}

static void build_search(void) {
	if (s.field) return;
	const int32_t y = (KIT_TOPBAR_H - FIELD_H) / 2;
	s.field = plain(pg[CITIES].header, FIELD_X, 0, FIELD_W, KIT_TOPBAR_H, on_field_click); /* the bar's height is the target */
	lv_obj_t *ta = s.ta = lv_textarea_create(s.field);
	lv_obj_t *mag = kit_icon(s.field, &icons_r24, ICON_MAGNIFYING_GLASS, ROLE_TEXT_DIM);
	lv_obj_align(mag, LV_ALIGN_LEFT_MID, FIELD_PAD, 0);
	style_text(ta, type_body, ROLE_TEXT);
	style_bg(ta, ROLE_SURFACE);
	lv_obj_set_style_radius(ta, 12, 0);
	lv_obj_set_style_border_width(ta, 0, 0);
	lv_obj_set_style_border_width(ta, 0, LV_STATE_FOCUSED);
	lv_obj_set_style_outline_width(ta, 0, LV_STATE_FOCUS_KEY);
	lv_obj_set_style_pad_left(ta, FIELD_PAD + icon_w() + FIELD_GAP, 0);
	lv_obj_set_style_pad_right(ta, FIELD_H, 0);
	lv_obj_set_style_pad_ver(ta, (FIELD_H - lv_font_get_line_height(type_body)) / 2, 0);
	lv_obj_set_scrollbar_mode(ta, LV_SCROLLBAR_MODE_OFF);
	style_apply(ta, PROP_TEXT, ROLE_TEXT_DIM, LV_PART_TEXTAREA_PLACEHOLDER);
	style_apply(ta, PROP_BORDER, ROLE_ACCENT, LV_PART_CURSOR | LV_STATE_FOCUSED);
	lv_obj_set_style_border_width(ta, 2, LV_PART_CURSOR | LV_STATE_FOCUSED);
	lv_obj_set_style_anim_duration(ta, 0, LV_PART_CURSOR | LV_STATE_FOCUSED); /* a steady cursor: no endless animation */
	lv_textarea_set_one_line(ta, true);
	lv_textarea_set_placeholder_text(ta, tr("Search"));
	lv_textarea_set_max_length(ta, QUERY_MAX);
	lv_obj_set_pos(ta, 0, y);
	lv_obj_set_size(ta, FIELD_W, FIELD_H);
	lv_obj_add_event_cb(ta, on_changed, LV_EVENT_VALUE_CHANGED, NULL);
	lv_obj_add_event_cb(ta, on_field_click, LV_EVENT_CLICKED, NULL);
	s.clear = plain(s.field, FIELD_W - FIELD_H, y, FIELD_H, FIELD_H, on_clear);
	lv_obj_center(kit_icon(s.clear, &icons_f24, ICON_X_CIRCLE, ROLE_TEXT_DIM));
	lv_obj_add_flag(s.clear, LV_OBJ_FLAG_HIDDEN);
	s.kb = keyboard_create(pg[CITIES].scr.root, ta, tr("Done"), on_kb_action, NULL);
}

static bool owns_touch(int32_t x, int32_t y) {
	return s.searching && keyboard_owns_touch(s.kb, x, y);
}

/* ---- the cities page ---- */

/* The state: a region's name, or for the search SEARCH_MARK, the keyboard up ('1') or down, its page and the text. */
static void cities_restore(const char *state) {
	s.searching = state && state[0] == SEARCH_MARK && state[1] && state[2];
	if (!s.searching) {
		snprintf(s.region, sizeof s.region, "%s", state ? state : "");
		return;
	}
	build_search();
	s.kb_up = state[1] == '1';
	keyboard_set_page(s.kb, (kbd_page_t)(state[2] - '0'));
	lv_textarea_set_text(s.ta, state + 3);
}

static void cities_save(char *out, size_t cap) {
	if (s.searching)
		snprintf(out, cap, "%c%c%c%s", SEARCH_MARK, keyboard_shown(s.kb) ? '1' : '0', '0' + (int)keyboard_page(s.kb),
			lv_textarea_get_text(s.ta));
	else snprintf(out, cap, "%s", s.region);
}

static void cities_show(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	lv_obj_t *header = pg[CITIES].header;
	current_zone();
	nav_header_set_title(header, s.searching ? tr("Search") : s.region);
	nav_header_set_labels(header, !s.searching, !s.searching); /* the field takes the bar */
	if (s.field) lv_obj_set_flag(s.field, LV_OBJ_FLAG_HIDDEN, !s.searching);
	/* A page slide shows the page again at its end: its zones are read once. */
	if (s.searching) {
		if (strcmp(s.loaded, SEARCHED) != 0) load_all();
		filter();
		kb_show(s.kb_up); /* before the scroll: the list is shorter over it */
		sync_list(scroll_y);
		return;
	}
	if (!s.region[0] || strcmp(s.loaded, s.region) != 0) {
		size_t n = 0;
		char **v = zones_list(zones_root(), s.region, &n);
		set_zones(v, n, s.region);
	}
	sync_list(scroll_y);
	if (scroll_y == 0) /* opened from the regions, not come back to: the current zone in view */
		for (size_t i = 0; i < s.nhit; i++)
			if (strcmp(s.zones[s.hit[i]], s.cur) == 0) vlist_scroll_to_index(pg[CITIES].list, i);
}

static int32_t cities_scroll_y(void) {
	return lv_obj_get_scroll_y(vlist_scroller(pg[CITIES].list));
}

/* Left: the keyboard goes down so the next page has the mini player. */
static void cities_hide(void) {
	if (s.searching) {
		s.kb_up = keyboard_shown(s.kb);
		kb_show(false);
	}
	free_zones();
	datetime_hidden();
}

static void make_page(int k, screen_id_t id, nav_screen_t scr, lv_obj_t *(*make)(void *, lv_obj_t *),
	void (*bind)(void *, lv_obj_t *, size_t)) {
	lv_obj_t *root = nav_make_root();
	pg[k].scr = scr;
	pg[k].scr.root = root;
	pg[k].header = nav_header(root, tr("Time zone"), true);
	pg[k].body = rows_body(root);
	pg[k].list = vlist_create(pg[k].body, KIT_ROW_H, 0, make, bind, NULL);
	vlist_set_fastscroll(pg[k].list, NULL, NULL);
	nav_header_track(pg[k].header, vlist_scroller(pg[k].list));
	pg[k].note = lv_label_create(pg[k].body);
	style_text(pg[k].note, type_body, ROLE_TEXT_DIM);
	lv_obj_align(pg[k].note, LV_ALIGN_TOP_MID, 0, 32);
	lv_obj_add_flag(pg[k].note, LV_OBJ_FLAG_HIDDEN);
	nav_register(id, &pg[k].scr);
}

void zones_page_create(void) {
	make_page(REGIONS, SCR_ZONES,
		(nav_screen_t){.show = regions_show, .scroll_y = regions_scroll_y, .hide = datetime_hidden}, make_region,
		bind_region);
	s.search_btn = kit_icon_button(pg[REGIONS].header, ICON_MAGNIFYING_GLASS, 480 - KIT_BAR_TARGET, 0, on_search, NULL);
	nav_header_set_right(pg[REGIONS].header, KIT_BAR_TARGET);
	make_page(CITIES, SCR_ZONE_CITIES,
		(nav_screen_t){.show = cities_show, .scroll_y = cities_scroll_y, .save_state = cities_save,
			.restore_state = cities_restore, .hide = cities_hide, .owns_touch = owns_touch},
		make_city, bind_city);
}
