#ifndef R1_UI_SCR_SEARCH_H
#define R1_UI_SCR_SEARCH_H
/* Builds and registers Search: a text field in the header, the results as one
 * list (Artists, Albums, Tracks, each under a header row) and LVGL's keyboard
 * under them. */
void search_create(void);
/* The next show starts afresh, with no text and the keyboard up (Home's search
 * field); otherwise a show (coming back to it) keeps the text and results. */
void search_reset(void);
#endif
