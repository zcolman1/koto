#include "src/ui/setfind.h"

#include <stdio.h>
#include <string.h>

#include "src/core/lang.h"
#include "src/ui/kit.h"

#define PAGES_MAX 24
#define WHERE_DEPTH 4 /* pages in setfind_where's path, at most */
/* The light on a row: inside the card's rounded corners, in once the page has slid in (looked for every LIT_WAIT_MS),
 * and out again. */
#define LIT_INSET 6
#define LIT_R 12
#define LIT_OPA 64
#define LIT_WAIT_MS 30
#define LIT_IN_MS 180
#define LIT_HOLD_MS 800
#define LIT_OUT_MS 500

static struct {
	setfind_page_t page[PAGES_MAX];
	size_t pages;
	setfind_row_t row[SETMATCH_MAX];
	setmatch_t text[SETMATCH_MAX]; /* what is searched: no name for a row that is not there */
	size_t rows;
	lv_obj_t *lit;     /* the light, while there is one */
	lv_timer_t *wait;  /* until the page opened is there: the light is next */
	size_t opened;     /* the setting it is for */
} s;

static const setfind_page_t *page_of(screen_id_t id) {
	for (size_t i = 0; i < s.pages; i++)
		if (s.page[i].page == id) return &s.page[i];
	return NULL;
}

void setfind_page(const setfind_page_t *page) {
	if (s.pages < PAGES_MAX) s.page[s.pages++] = *page;
	else fprintf(stderr, "setfind: error: more than %d pages\n", PAGES_MAX);
}

void setfind_add(const setfind_row_t *row) {
	const setfind_page_t *p = page_of(row->page);
	if (p && strcmp(p->title, row->name) == 0) return;
	if (s.rows == SETMATCH_MAX || !p) {
		fprintf(stderr, "setfind: error: no %s for \"%s\"\n", p ? "room" : "page", row->name);
		return;
	}
	s.row[s.rows] = *row;
	s.text[s.rows++] = (setmatch_t){row->name, row->words ? tr(row->words) : NULL, row->section};
}

/* A page before this one, with a there, has had read run already. */
static bool was_read(size_t before, void (*read)(void)) {
	for (size_t k = 0; k < before; k++)
		if (s.page[k].there && s.page[k].read == read) return true;
	return false;
}

void setfind_refresh(void) {
	for (size_t k = 0; k < s.pages; k++) {
		const setfind_page_t *p = &s.page[k];
		if (!p->there) continue;
		if (p->read && !was_read(k, p->read)) p->read();
		for (size_t i = 0; i < s.rows; i++)
			if (s.row[i].page == p->page) s.text[i].name = p->there(s.row[i].id) ? s.row[i].name : NULL;
	}
}

size_t setfind_search(const char *query, uint8_t *out) {
	return setmatch_find(s.text, s.rows, query, out);
}

bool setfind_there(size_t i) {
	return i < s.rows && s.text[i].name;
}

const char *setfind_name(size_t i) {
	return i < s.rows ? s.row[i].name : "";
}

/* The row that leads to a page, or NULL. */
static const setfind_row_t *way_to(screen_id_t page) {
	for (size_t i = 0; i < s.rows; i++)
		if (s.row[i].opens == page && page) return &s.row[i];
	return NULL;
}

void setfind_where(size_t i, char *out, size_t cap) {
	out[0] = '\0';
	if (i >= s.rows) return;
	const setfind_row_t *r = &s.row[i];
	if (r->section) {
		snprintf(out, cap, "%s \xc2\xb7 %s", page_of(r->page)->title, r->section);
		return;
	}
	const char *title[WHERE_DEPTH];
	size_t n = 0, k = 0;
	for (screen_id_t page = r->page; n < WHERE_DEPTH;) {
		const setfind_row_t *way = way_to(page);
		title[n++] = page_of(page)->title;
		if (!way || way->page == SCR_SETTINGS) break; /* Settings itself goes without saying */
		page = way->page;
	}
	while (n-- > 0 && k < cap) k += (size_t)snprintf(out + k, cap - k, "%s%s", k ? " \xc2\xb7 " : "", title[n]);
}

void setfind_key(size_t i, char out[SETFIND_KEY_CAP]) {
	char where[256];
	uint32_t h = 2166136261u; /* FNV-1a */
	setfind_where(i, where, sizeof where);
	for (const char *p = setfind_name(i); *p; p++) h = (h ^ (unsigned char)*p) * 16777619u;
	h *= 16777619u; /* the NUL between the two */
	for (const char *p = where; *p; p++) h = (h ^ (unsigned char)*p) * 16777619u;
	snprintf(out, SETFIND_KEY_CAP, "%08x", (unsigned)h);
}

size_t setfind_by_key(const char *key) {
	char k[SETFIND_KEY_CAP];
	for (size_t i = 0; i < s.rows; i++) {
		if (!s.text[i].name) continue; /* not there now */
		setfind_key(i, k);
		if (strcmp(k, key) == 0) return i;
	}
	return SIZE_MAX;
}

/* ---- opening one ------------------------------------------------------------------ */

static bool is_row(lv_obj_t *o) {
	return lv_obj_has_flag(o, KIT_FLAG_SETTING_ROW);
}

/* The setting row under o that shows name. */
static lv_obj_t *row_named(lv_obj_t *o, const char *name) {
	if (is_row(o)) return kit_label_is(lv_obj_get_child(o, 0), name) ? o : NULL;
	for (uint32_t i = 0; i < lv_obj_get_child_count(o); i++) {
		lv_obj_t *r = row_named(lv_obj_get_child(o, (int32_t)i), name);
		if (r) return r;
	}
	return NULL;
}

static lv_obj_t *obj_of(const setfind_row_t *r, lv_obj_t *root) {
	return r->row ? r->row : row_named(root, r->name);
}

static void lit_opa(void *obj, int32_t v) {
	lv_obj_set_style_bg_opa(obj, (lv_opa_t)v, 0);
}

static void lit_done(lv_anim_t *a) {
	lv_obj_delete(a->var);
}

static void lit_deleted(lv_event_t *e) {
	if (lv_event_get_target_obj(e) == s.lit) s.lit = NULL;
}

/* Last of the row's children, so that the page finds the others where it put them. */
static void light(lv_obj_t *row) {
	if (s.lit) lv_obj_delete(s.lit);
	lv_obj_t *l = s.lit = lv_obj_create(row);
	lv_obj_remove_style_all(l);
	lv_obj_add_flag(l, LV_OBJ_FLAG_IGNORE_LAYOUT);
	lv_obj_remove_flag(l, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_pos(l, LIT_INSET, LIT_INSET);
	lv_obj_set_size(l, lv_obj_get_width(row) - 2 * LIT_INSET, lv_obj_get_height(row) - 2 * LIT_INSET);
	lv_obj_set_style_radius(l, LIT_R, 0);
	style_bg(l, ROLE_ACCENT);
	lit_opa(l, LV_OPA_TRANSP);
	lv_obj_add_event_cb(l, lit_deleted, LV_EVENT_DELETE, NULL);
	lv_anim_t a;
	lv_anim_init(&a);
	lv_anim_set_var(&a, l);
	lv_anim_set_exec_cb(&a, lit_opa);
	lv_anim_set_values(&a, 0, LIT_OPA);
	lv_anim_set_duration(&a, LIT_IN_MS);
	lv_anim_set_reverse_delay(&a, LIT_HOLD_MS);
	lv_anim_set_reverse_duration(&a, LIT_OUT_MS);
	lv_anim_set_completed_cb(&a, lit_done);
	lv_anim_start(&a);
}

/* Scrolls the page until row is in view: as it is when it shows whole, else to the middle. */
static void bring_into_view(lv_obj_t *row) {
	lv_obj_t *sc = lv_obj_get_parent(row);
	while (sc && !lv_obj_has_flag(sc, LV_OBJ_FLAG_SCROLLABLE)) sc = lv_obj_get_parent(sc);
	if (!sc) return;
	lv_obj_update_layout(sc);
	lv_area_t at, view;
	lv_obj_get_coords(row, &at);
	lv_obj_get_coords(sc, &view);
	int32_t bottom = view.y2 + 1 < kit_content_bottom() ? view.y2 + 1 : kit_content_bottom();
	if (at.y1 >= view.y1 && at.y2 < bottom) return;
	lv_obj_scroll_by_bounded(sc, 0, (view.y1 + bottom) / 2 - (at.y1 + at.y2) / 2, LV_ANIM_OFF);
}

static void wait_stop(void) {
	if (s.wait) lv_timer_delete(s.wait);
	s.wait = NULL;
}

/* The row is looked for only now: the end of the slide shows the page again, and some make their rows again at that. */
static void on_wait(lv_timer_t *t) {
	(void)t;
	const setfind_row_t *r = &s.row[s.opened];
	bool here = nav_current_id() == r->page;
	if (here && nav_is_moving()) return;
	wait_stop();
	lv_obj_t *row = here ? obj_of(r, nav_current()->root) : NULL;
	if (row) light(row);
}

void setfind_open(size_t i) {
	if (i >= s.rows) return;
	wait_stop();
	const setfind_row_t *r = &s.row[i];
	if (r->opens) {
		nav_go(r->opens, r->opens_arg);
		return;
	}
	nav_go(r->page, 0);
	lv_obj_t *row = nav_current_id() == r->page ? obj_of(r, nav_current()->root) : NULL;
	if (!row) return;
	bring_into_view(row);
	nav_keep_scroll();
	s.opened = i;
	s.wait = lv_timer_create(on_wait, LIT_WAIT_MS, NULL);
}

/* ---- the host's checks ------------------------------------------------------------- */

#ifdef R1_HOST
static size_t dump_rows(screen_id_t page, lv_obj_t *o) {
	if (is_row(o)) {
		const setfind_page_t *p = page_of(page);
		lv_obj_t *name = lv_obj_get_child(o, 0);
		const char *is = p && kit_label_is(name, p->title) ? "page" : "missing";
		for (size_t i = 0; i < s.rows; i++)
			if (s.row[i].page == page && (s.row[i].row ? s.row[i].row == o : kit_label_is(name, s.row[i].name))) is = "found";
		printf("setrow: %d %s %s\n", (int)page, is, lv_label_get_text(name));
		return 1;
	}
	size_t n = 0;
	for (uint32_t i = 0; i < lv_obj_get_child_count(o); i++) n += dump_rows(page, lv_obj_get_child(o, (int32_t)i));
	return n;
}

void setfind_dump(void) {
	for (int id = 0; id < SCR_COUNT; id++) {
		const nav_screen_t *scr = nav_screen((screen_id_t)id);
		if (scr && scr->grouped) printf("setpage: %d %zu\n", id, dump_rows((screen_id_t)id, scr->root));
	}
}

static bool takes_taps(lv_obj_t *o) {
	if (lv_obj_has_flag(o, LV_OBJ_FLAG_CLICKABLE)) return !lv_obj_has_state(o, LV_STATE_DISABLED);
	for (uint32_t i = 0; i < lv_obj_get_child_count(o); i++)
		if (takes_taps(lv_obj_get_child(o, (int32_t)i))) return true;
	return false;
}

void setfind_dump_page(void) {
	const nav_screen_t *scr = nav_current();
	setfind_refresh();
	for (size_t i = 0; i < s.rows; i++) {
		if (!scr || s.row[i].page != nav_current_id()) continue;
		lv_obj_t *o = obj_of(&s.row[i], scr->root);
		bool usable = o && (takes_taps(o) || !is_row(o)); /* not a row: a card, which only shows something */
		for (lv_obj_t *p = o; p; p = lv_obj_get_parent(p)) usable = usable && !lv_obj_has_flag(p, LV_OBJ_FLAG_HIDDEN);
		printf("setthere: %d %d %d %s\n", (int)s.row[i].page, s.text[i].name != NULL, usable, s.row[i].name);
	}
}

void setfind_dump_lit(void) {
	if (!s.lit) {
		printf("setlit: none\n");
		return;
	}
	lv_obj_t *row = lv_obj_get_parent(s.lit);
	lv_area_t at;
	lv_obj_get_coords(row, &at);
	const char *name = "";
	for (size_t i = 0; i < s.rows; i++)
		if (s.row[i].page == nav_current_id() && obj_of(&s.row[i], nav_current()->root) == row) name = s.row[i].name;
	printf("setlit: %d %d %s\n", (int)at.y1, (int)lv_area_get_height(&at), name);
}
#endif
