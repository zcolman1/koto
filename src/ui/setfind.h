/* The settings the search of Settings finds (scr_setsearch.c). Each page of Settings tells of itself and, as it makes
 * them, of its rows, so the list is where the rows are. A row that is left out on purpose is named in
 * tests/host/check_settings_search.py, which fails on any other that is missing. */
#ifndef R1_UI_SETFIND_H
#define R1_UI_SETFIND_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "lvgl.h"
#include "src/ui/nav.h"
#include "src/ui/setmatch.h"

/* More words to find a setting by: what else people call it, separated by commas, all in lower case. TR_MARK for these:
 * `make pot` gives each a note that says what it is. The name's own words need no repeating. */
#define SET_WORDS(s) (s)

typedef struct {
	screen_id_t page;
	const char *title;      /* translated, kept as it is given */
	bool (*there)(int id);  /* whether the page has this row now, and it can be used; NULL: it always does */
	void (*read)(void);     /* before there is asked about the page's rows: reads what it goes by (once for the pages that
	                         * share it); may be NULL */
} setfind_page_t;

typedef struct {
	screen_id_t page;    /* told of before (setfind_page) */
	int id;              /* the page's own, for there */
	const char *name;    /* as the row shows it: translated, kept as it is given */
	const char *words;   /* SET_WORDS, or NULL */
	const char *section; /* translated: the heading over the row, where the name alone does not say what it is; or NULL */
	lv_obj_t *row;       /* what to show; NULL for a page that makes its rows again at each show: found there by its name */
	screen_id_t opens;   /* the row only leads to this page, which a result then opens; 0 (Home): it does not */
	intptr_t opens_arg;
} setfind_row_t;

void setfind_page(const setfind_page_t *page);
/* A row named as its page is left out (the switch of Night mode, on Night mode's page): the row that leads to the page
 * is the same answer. */
void setfind_add(const setfind_row_t *row);

/* Reads which of the rows are there now: before a search, when they may have changed. */
void setfind_refresh(void);
/* The settings that match, best first, for setfind_name and the others; out has room for SETMATCH_MAX. */
size_t setfind_search(const char *query, uint8_t *out);
const char *setfind_name(size_t i);
/* Whether it was there at the last setfind_refresh. */
bool setfind_there(size_t i);
/* Where it is: "Display", or "Controls · Lock screen" on a page further in, or the page and the section. */
void setfind_where(size_t i, char *out, size_t cap);
/* Eight hex digits that stand for it in settings.ini (the recent ones): a hash of its name and its place as they are
 * shown, so they never come to mean another setting. A rename, or another language, and it is not found by them. */
#define SETFIND_KEY_CAP 9
void setfind_key(size_t i, char out[SETFIND_KEY_CAP]);
/* The setting a key is for, if it is there now; SIZE_MAX otherwise. */
size_t setfind_by_key(const char *key);
/* Opens its page with the row in view and lit for a moment, or the page it leads to. Nothing is set. */
void setfind_open(size_t i);

#ifdef R1_HOST
/* verify: "setrow: <page> <found|page|missing> <name>" for each row of every page of Settings' kind that exists now (a
 * page that makes its rows at its show has those of the last), and "setpage: <page> <rows>" for each such page; page is
 * its screen_id_t. */
void setfind_dump(void);
/* verify: "setthere: <page> <there> <usable> <name>" for each setting of the page on show: what there says, and whether
 * the row shows and takes a tap. */
void setfind_dump_page(void);
/* verify: "setlit: <y> <h> <name>", the row lit now, or "setlit: none". */
void setfind_dump_lit(void);
#endif

#endif
