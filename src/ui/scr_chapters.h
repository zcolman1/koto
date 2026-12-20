/* The Chapters sheet: a book's lower half of Now Playing, a page of the layer that rises over it as
 * the Queue does for music (spec 4b §7.2), with the Queue's strip at its top. Under the strip
 * two tabs, "Chapters" (its count and length) and "Bookmarks" (how many are saved; with a
 * user.db only), then the tab's list. Chapters lists the book's chapters: the current one in accent
 * with the level icon for its number, those before it dim. A tap on a row moves to that chapter and
 * lowers the sheet; so does a tap on the strip, or a swipe down (from the list only while it is at
 * its top). Bookmarks lists the book's saved places, each with its chapter, date and place in the
 * chapter: a tap moves there and lowers the sheet, a hold opens a sheet that deletes it. The sheet
 * always opens on Chapters. The page, its strip and its slide are sheetpage's. The names mirror
 * scr_queue.h's, so Now Playing's pull can pick either. */
#ifndef R1_UI_SCR_CHAPTERS_H
#define R1_UI_SCR_CHAPTERS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "lvgl.h"

/* Once, on the layer, after the Queue page. Hidden until opened. */
void chapters_page_create(lv_obj_t *layer);
/* Rises from wherever it is (the bottom, or where a pull left it) to the top, scrolled so the
 * current chapter is in view (centred when the list allows). */
void chapters_page_open(void);
/* A swipe up on Now Playing's Chapters bar, dy px from its press: the sheet opens (if it was not)
 * and its top follows the finger at 800 - dy. chapters_page_open or chapters_page_close ends it. */
void chapters_page_pull(int32_t dy);
/* Slides back down, then hides. */
void chapters_page_close(void);
/* Hidden at once, with no slide: the layer has closed (or opens afresh). */
void chapters_page_close_now(void);
/* True from the start of an open to the start of a close. */
bool chapters_page_is_open(void);
/* The page's root, for the host check's dump. */
lv_obj_t *chapters_page_root(void);
/* A pointer reading from the layer's touch override. True: the page took it (it is shown, or the
 * touch began on it), so Now Playing must not see it. */
bool chapters_page_touch(bool pressed, int32_t x, int32_t y, uint32_t now);
/* The chapter playing (ui_np_t.chapter): the rows' highlight follows it. */
void chapters_page_now(size_t chapter);

#endif
