/* Now Playing for a book (spec 4b §7.1): what the page shows instead of music's. "AUDIOBOOK" over
 * the time left in the book, the chapter's line under the title, the skip back and forward (book.back_s, book.forward_s) rings in
 * place of shuffle and repeat, and the bottom row in place of Up next: the Chapters bar, the speed
 * button (its sheet) and the sleep button (its sheet), and the bookmark button on the heart's spot
 * (with a user.db; a tap saves the place and toasts). nowplaying.c owns the rest: the title, the
 * seek bar (over the chapter), the transport, and hiding what music shows.
 * A podcast episode's show queue (podcast queue §3) keeps music's lines and seek bar and shows the
 * rings, the bookmark button and the bottom row with an Up next bar in the Chapters bar's place
 * (its text from npbook_upnext); no "AUDIOBOOK" line, time left or chapter line. */
#ifndef R1_UI_NPBOOK_H
#define R1_UI_NPBOOK_H

#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"
#include "src/ui/ui.h"

/* Builds the book's widgets on Now Playing's page, hidden. */
void npbook_create(lv_obj_t *page);
/* The rings' seconds, from book.back_s and book.forward_s: after a change of one. */
void npbook_skips_changed(void);
/* What the page plays: music (all hidden), a book, or an episode's show queue. */
enum { NPBOOK_MUSIC, NPBOOK_BOOK, NPBOOK_EPISODE };
/* Shows the kind's widgets (the bookmark button only with a user.db) and hides the others. */
void npbook_show(int kind);
/* A book's ui_np_t (ui_now_playing): the chapter, the time left, the speed and the timer. */
void npbook_update(const ui_np_t *np);
/* The place heard in the chapter (from ui_position): the time left moves on, by the speed. */
void npbook_position(uint64_t chapter_ms);
/* The bookmark button's tap: the place saved, or why not, in a toast. */
void npbook_bookmark(void);
/* The Chapters bar (the Chapters sheet hooks its tap and pull). */
lv_obj_t *npbook_chapters_bar(void);
/* An episode queue's Up next bar (Now Playing hooks its tap and pull) and its line: the next
 * episode's title, or "End of queue". */
lv_obj_t *npbook_upnext_bar(void);
void npbook_upnext(const char *text);
/* Opacity of the book's top header lines ("AUDIOBOOK" and time left) during Now Playing's open/close handoff. */
void npbook_set_header_opa(lv_opa_t opa);
/* And of the rings (none under Customise's panel). */
void npbook_set_rings_opa(lv_opa_t opa);

#endif
