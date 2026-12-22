/* The Queue: Now Playing's lower half, a sheet of the layer that rises over Now Playing (D3b).
 * At its top a strip of what plays (cover, title, artist, play/pause) and "Up next" with the
 * count line and a menu (save it as a playlist, clear it); under them a virtualised list of the
 * queue in play order without the playing track, the ones to come first and the played ones
 * (dim) above them: a tap jumps to a row, the ≡ handle drags it to a new place, and a left swipe
 * on a row removes it (rowact.h). A tap on the
 * strip or a swipe down from the strip or "Up next" lowers it; a right swipe does nothing. The
 * page, its strip and its slide are sheetpage's. A book raises its Chapters sheet instead
 * (scr_chapters.h). */
#ifndef R1_UI_SCR_QUEUE_H
#define R1_UI_SCR_QUEUE_H

#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"

/* Once, on the layer, after the Now Playing page (so it sits above it). Hidden until opened. */
void queue_page_create(lv_obj_t *layer);
/* Rises from wherever it is (the bottom, or where a pull left it) to the top, scrolled to the
 * first track to come. */
void queue_page_open(void);
/* A swipe up on Now Playing, dy px from its press: the sheet opens (if it was not) and its top
 * follows the finger at 800 - dy. queue_page_open or queue_page_close ends it. */
void queue_page_pull(int32_t dy);
/* Slides back down, then hides. */
void queue_page_close(void);
/* Hidden at once, with no slide: the layer has closed (or opens afresh). */
void queue_page_close_now(void);
/* True from the start of an open to the start of a close. */
bool queue_page_is_open(void);
/* The page's root, for the host check's dump. */
lv_obj_t *queue_page_root(void);
/* ui_queue_changed: the queue's tracks or order changed. */
void queue_page_changed(void);
/* Now playing moved to another track in the queue: update the rows and the Up next
 * summary (called for a change of repeat too). */
void queue_page_current_changed(void);
/* A library scan finished: drop cached queue track metadata and re-sum on next open. */
void queue_page_library_changed(void);
/* Cover thumbnails came in. */
void queue_page_art_ready(void);
/* A pointer reading from the layer's touch override. True: the page took it (it is shown, or
 * the touch began on it), so Now Playing's pull-down must not see it. */
bool queue_page_touch(bool pressed, int32_t x, int32_t y, uint32_t now);

#endif
