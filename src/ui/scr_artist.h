#ifndef R1_UI_SCR_ARTIST_H
#define R1_UI_SCR_ARTIST_H

#include <stdint.h>

#include "src/library/library.h"

/* Builds and registers the artist page: the artist's albums, then "All tracks". */
void artist_create(void);
/* The name of the artist the page (and the Tracks screen under it) is for;
 * set by the Artists list before it navigates here. */
void artist_set_name(const char *name);
const char *artist_name(void);
/* Every track of the artist, in the order the artist's Tracks page lists them (artist_tracks.sort: A-Z, or by album):
 * the page's Play, Shuffle and more button, and the Artists list's hold sheet. */
lib_track_query_t artist_tracks_query(int64_t artist);
/* The Settings > Display > Album pages look or reach changed: repaint the page if it is shown. */
void artist_page_bg_changed(void);
/* At LV_EVENT_PRESSED of what opens the artist's page: its backdrop starts building (pagebg_prepare). */
void artist_prepare(int64_t artist);
#endif
