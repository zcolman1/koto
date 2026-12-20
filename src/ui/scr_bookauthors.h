#ifndef R1_UI_SCR_BOOKAUTHORS_H
#define R1_UI_SCR_BOOKAUTHORS_H

/* Builds and registers an author's page (SCR_BOOK_AUTHOR): their books grouped by series, then Other books. It is
 * opened with nav_go_state and the state "<author key>\x1f<name>" (the Audiobooks page's Authors tab builds it). */
void bookauthors_pages_create(void);

#endif
