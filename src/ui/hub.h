/* The text of the hub rows (spec 6.3). Pure text handling, so the unit tests reach it
 * without LVGL. */
#ifndef R1_UI_HUB_H
#define R1_UI_HUB_H

#include <stddef.h>

/* Library's status line on Home: "12 albums \xc2\xb7 140 tracks" (singular for 1). */
void hub_library_line(char *out, size_t cap, size_t albums, size_t tracks);
/* Audiobooks' status line on Home: "Title \xc2\xb7 3 h 12 min left" with a title (left is
 * bookprog_left_short's text; "" or NULL leaves the title alone), else "N books" ("1 book"). */
void hub_books_line(char *out, size_t cap, const char *title, const char *left, size_t books);

#endif
