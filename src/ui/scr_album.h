#ifndef R1_UI_SCR_ALBUM_H
#define R1_UI_SCR_ALBUM_H

#include "src/ui/albumhdr.h" /* the layouts, and album_prepare */

/* Builds and registers the album page (arg: album id). */
void album_create(void);
/* The Settings > Display > Album pages look or reach changed: repaint the page if it is shown. The layout is read at each show. */
void album_page_bg_changed(void);
#endif
