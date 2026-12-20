#ifndef R1_UI_SCR_BOOKS_H
#define R1_UI_SCR_BOOKS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "lvgl.h"

/* Builds and registers the Audiobooks screen (SCR_BOOKS). */
void books_create(void);

/* The book rows of the Audiobooks and Finished pages, as a vlist's make_row and bind_row with a rowcache of
 * lib_book_t as its ud; a tap plays the book and a hold opens its sheet (bookhold_open). The list's rows are
 * KIT_ROW_BOOK_H, the grid's ROWS_GRID_H with two books each. */
lv_obj_t *books_make_row(void *cache, lv_obj_t *parent);
void books_bind_row(void *cache, lv_obj_t *row, size_t index);
lv_obj_t *books_make_pair(void *cache, lv_obj_t *parent);
void books_bind_pair(void *cache, lv_obj_t *row, size_t index);

/* The same rows with the series place for a lead: "Book 2 \xc2\xb7 3 h 10 min left" (the author is left out), for the
 * Author and Series pages. */
lv_obj_t *books_make_lead_row(void *cache, lv_obj_t *parent);
void books_bind_lead_row(void *cache, lv_obj_t *row, size_t index);

/* A KIT_ROW_TEXT_H row on the page background (surface while pressed): the name, a count and a caret, as the
 * Audiobooks page's "Finished" row. cb is its CLICKED handler. It is created shown; books_nav_row_set sets the
 * count and shows or hides it. */
lv_obj_t *books_nav_row(lv_obj_t *parent, const char *name, int32_t y, lv_event_cb_t cb);
void books_nav_row_set(lv_obj_t *row, size_t count, bool shown);

#endif
