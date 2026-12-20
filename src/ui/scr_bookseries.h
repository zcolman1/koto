#ifndef R1_UI_SCR_BOOKSERIES_H
#define R1_UI_SCR_BOOKSERIES_H

/* Builds and registers a series' page (SCR_BOOK_SERIES: its books in number order, as the Author page's rows). It is
 * opened with nav_go_state and the state "<series key>\x1f<name>" (the Audiobooks page's Series tab builds it). */
void bookseries_pages_create(void);

#endif
