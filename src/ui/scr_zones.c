#include "src/ui/scr_zones.h"

#include <stdio.h>
#include <string.h>

#include "src/core/lang.h"
#include "src/core/zones.h"
#include "src/ui/datetime.h"
#include "src/ui/kit.h"
#include "src/ui/nav.h"
#include "src/ui/rows.h"
#include "src/ui/vlist.h"

#define REGIONS_MAX 16

/* Two pages, each a nav entry with a root of its own, so a back swipe from a region's cities previews the
 * regions under it (one root holding both levels previewed Date & time, then landed on the regions). */
enum { REGIONS, CITIES };

static struct {
	nav_screen_t scr;
	lv_obj_t *header;
	vlist_t *list;
} pg[2];

static struct {
	char regions[REGIONS_MAX][16];
	size_t nregions;
	char **zones; /* the cities page's region's zones */
	size_t nzones;
	char region[16]; /* the cities page's region: its route state */
	char cur[64];    /* the current zone, worked out when a page is shown (not per row) */
} s;

static void free_zones(void) {
	zones_free(s.zones, s.nzones);
	s.zones = NULL;
	s.nzones = 0;
}

static void current_zone(void) {
	ui_clock_t c;
	datetime_get(&c);
	snprintf(s.cur, sizeof s.cur, "%s", c.zone);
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

static lv_obj_t *make_region(void *ud, lv_obj_t *parent) {
	lv_obj_t *r = rows_make_text(ud, parent);
	lv_obj_add_event_cb(r, on_region, LV_EVENT_CLICKED, NULL);
	return r;
}

static void bind_region(void *ud, lv_obj_t *row, size_t index) {
	(void)ud;
	if (index >= s.nregions) {
		rows_clear(row);
		return;
	}
	size_t n = strlen(s.regions[index]);
	bool here = strcmp(s.regions[index], s.cur) == 0 || (strncmp(s.regions[index], s.cur, n) == 0 && s.cur[n] == '/');
	rows_bind(row, NULL, s.regions[index], here ? ROLE_ACCENT : ROLE_TEXT, "", NULL);
}

static void regions_show(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	current_zone();
	s.nregions = zones_regions(zones_root(), s.regions, REGIONS_MAX);
	vlist_set_count(pg[REGIONS].list, s.nregions);
	vlist_rebind(pg[REGIONS].list);
	vlist_scroll_to(pg[REGIONS].list, scroll_y);
}

static int32_t regions_scroll_y(void) {
	return lv_obj_get_scroll_y(vlist_scroller(pg[REGIONS].list));
}

/* ---- a region's cities ---- */

static void on_city(lv_event_t *e) {
	size_t i = vlist_index_of(lv_event_get_current_target(e));
	if (i >= s.nzones) return;
	datetime_set_zone(s.zones[i]);
	nav_back_past(SCR_ZONE_CITIES, SCR_ZONES); /* to the Date & time controls */
}

static lv_obj_t *make_city(void *ud, lv_obj_t *parent) {
	lv_obj_t *r = rows_make_text(ud, parent);
	lv_obj_add_event_cb(r, on_city, LV_EVENT_CLICKED, NULL);
	return r;
}

static void bind_city(void *ud, lv_obj_t *row, size_t index) {
	(void)ud;
	if (index >= s.nzones) {
		rows_clear(row);
		return;
	}
	char shown[64];
	zones_shown(s.zones[index], shown, sizeof shown);
	rows_bind(row, NULL, shown, strcmp(s.zones[index], s.cur) == 0 ? ROLE_ACCENT : ROLE_TEXT, "", NULL);
}

static void cities_restore(const char *state) {
	snprintf(s.region, sizeof s.region, "%s", state ? state : "");
}

static void cities_save(char *out, size_t cap) {
	snprintf(out, cap, "%s", s.region);
}

static void cities_show(intptr_t arg, int32_t scroll_y) {
	(void)arg;
	free_zones();
	current_zone();
	s.zones = zones_list(zones_root(), s.region, &s.nzones);
	nav_header_set_title(pg[CITIES].header, s.region);
	vlist_set_count(pg[CITIES].list, s.nzones);
	vlist_rebind(pg[CITIES].list);
	vlist_scroll_to(pg[CITIES].list, scroll_y);
	if (scroll_y == 0) /* opened from the regions, not come back to: the current zone in view */
		for (size_t i = 0; i < s.nzones; i++)
			if (strcmp(s.zones[i], s.cur) == 0) vlist_scroll_to_index(pg[CITIES].list, i);
}

static int32_t cities_scroll_y(void) {
	return lv_obj_get_scroll_y(vlist_scroller(pg[CITIES].list));
}

static void cities_hide(void) {
	free_zones();
	datetime_hidden();
}

static void make_page(int k, screen_id_t id, nav_screen_t scr, lv_obj_t *(*make)(void *, lv_obj_t *),
	void (*bind)(void *, lv_obj_t *, size_t)) {
	lv_obj_t *root = nav_make_root();
	pg[k].scr = scr;
	pg[k].scr.root = root;
	pg[k].header = nav_header(root, tr("Time zone"), true);
	lv_obj_t *body = rows_body(root);
	pg[k].list = vlist_create(body, KIT_ROW_H, 0, make, bind, NULL);
	vlist_set_fastscroll(pg[k].list, NULL, NULL);
	nav_header_track(pg[k].header, vlist_scroller(pg[k].list));
	nav_register(id, &pg[k].scr);
}

void zones_page_create(void) {
	make_page(REGIONS, SCR_ZONES,
		(nav_screen_t){.show = regions_show, .scroll_y = regions_scroll_y, .hide = datetime_hidden}, make_region,
		bind_region);
	make_page(CITIES, SCR_ZONE_CITIES,
		(nav_screen_t){.show = cities_show, .scroll_y = cities_scroll_y, .save_state = cities_save,
			.restore_state = cities_restore, .hide = cities_hide},
		make_city, bind_city);
}
