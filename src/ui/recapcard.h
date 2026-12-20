/* The recap stories' drawing helpers and types, shared by recapview.c (which owns their state: the art slots, the
 * big cover, the card's light colour) and recapyear.c (the year-only cards). Internal to those two files. */
#ifndef R1_UI_RECAPCARD_H
#define R1_UI_RECAPCARD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "lvgl.h"
#include "src/library/userdata.h"

#define W 480
#define H 800
#define TEXT_X 32
#define TEXT_W (W - 2 * TEXT_X)

typedef struct {
	char cover[17]; /* "" when the album has no cover or the library no longer has it */
	uint32_t color;
	bool resolved; /* looked up (library_album_by_identity) */
} cover_t;

/* One of userdata_recap_top's lists, with the covers looked up as they are first shown. */
typedef struct {
	ud_top_row_t *rows;
	cover_t *covers;
	size_t n;
} toplist_t;

enum { LIST_ARTISTS, LIST_ALBUMS, LIST_SONGS, LIST_COUNT };

lv_obj_t *rc_box(lv_obj_t *parent, int32_t x, int32_t y, int32_t w, int32_t h);
/* White text at opa percent, one line cut with dots (or `lines` lines, wrapped, the last cut). */
lv_obj_t *rc_text_lines(lv_obj_t *parent, const lv_font_t *f, int32_t x, int32_t y, int32_t w, int lines,
	const char *t, int opa);
lv_obj_t *rc_text(lv_obj_t *parent, const lv_font_t *f, int32_t x, int32_t y, int32_t w, const char *t, int opa);
/* The card's light colour (captions, ranks) on label l. */
void rc_set_light(lv_obj_t *l);
/* A caption in capitals, spaced, in the card's light colour. */
lv_obj_t *rc_caps(lv_obj_t *parent, int32_t x, int32_t y, int32_t w, const char *t);
/* A cover shown x shown, from the thumb px thumbnail, in a box with round corners that clips it. A cover the library
 * no longer has, or none, is a blank surface square. Past the stories' art slots, the blank square too. */
lv_obj_t *rc_cover(lv_obj_t *parent, int32_t x, int32_t y, int shown, int thumb, int radius, const cover_t *c);
void rc_plays_text(unsigned n, char *out, size_t cap); /* "1 play", "12 plays" */
/* Row i's cover (its album's, an artist's most played album's); NULL past the end. */
const cover_t *rc_cover_at(toplist_t *l, size_t i);
/* c looked up from album_identity (the lookup rc_cover_at does, for a row not in a list); resolved after it. */
void rc_resolve(cover_t *c, const char *album_identity);
/* The ink of text t in font f, from the top of its label: the highest glyph's top and the baseline. */
void rc_ink(const lv_font_t *f, const char *t, int32_t *top, int32_t *base);

#endif
