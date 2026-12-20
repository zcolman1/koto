#ifndef R1_UI_SCR_HISTORY_H
#define R1_UI_SCR_HISTORY_H

/* The lists of History, in the sheet's order: nav_go(SCR_HISTORY_LIST, kind). */
enum { HIST_RECENT_ALBUMS, HIST_RECENT_TRACKS, HIST_MOST_ALBUMS, HIST_MOST_TRACKS, HIST_LATELY, HIST_KINDS };

/* Builds and registers the list screen (SCR_HISTORY_LIST). A list is read each time it is shown, at most LIB_HIST_MAX
 * items; an album kind is the Albums cover view, a track kind plays the list from the tapped track. */
void history_create(void);
/* The History sheet (the Library page's clock): the five lists (dim when empty) and Listening stats. */
void history_open_sheet(void);
/* Listening stats page and the separate Clear history confirmation. */
void listening_stats_create(void);
void history_open_listening(void);
void history_open_clear(void);

#endif
