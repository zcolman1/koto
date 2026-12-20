#ifndef R1_UI_SCR_LIBRARY_H
#define R1_UI_SCR_LIBRARY_H

/* Builds and registers the Library page (spec 6.4): Albums, Artists, Tracks, Playlists and Folders
 * under the large title, then the newest albums' covers, "Recently added"; it all scrolls, with Search in the bar.
 * Needs a library: Home never opens it without one. */
void library_page_create(void);

#endif
