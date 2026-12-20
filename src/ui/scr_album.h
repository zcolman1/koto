#ifndef R1_UI_SCR_ALBUM_H
#define R1_UI_SCR_ALBUM_H

#include "src/library/library.h"

/* Builds and registers the album page (arg: album id). */
void album_create(void);
/* The page's layouts (pref ui.album_layout, by name): the small cover with the text beside it; a large one with
 * everything centred under it; the cover filling the top of the screen; and a large one with the buttons beside it. */
typedef enum { ALBUM_COMPACT, ALBUM_CENTRED, ALBUM_POSTER, ALBUM_SIDE, ALBUM_LAYOUTS } album_layout_t;
album_layout_t album_page_layout(void);
const char *album_layout_name(album_layout_t l);
const char *album_layout_label(album_layout_t l); /* for tr() */
/* The Settings > Display > Album pages look or reach changed: repaint the page if it is shown. The layout is read at each show. */
void album_page_bg_changed(void);
/* At LV_EVENT_PRESSED of what opens the album's page: its backdrop starts building (pagebg_prepare). */
void album_prepare(const lib_album_t *a);
#endif
