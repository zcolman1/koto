#ifndef R1_UI_SCR_PODSEARCH_H
#define R1_UI_SCR_PODSEARCH_H

/* Builds and registers SCR_POD_SEARCH: a text field and the keyboard as Library's search, whose Search key sends the
 * words to Apple (pod_search); up to 25 results, each a 72 px cover, the title and the author. A tap opens the show's
 * preview (show_page_preview), where it can be subscribed to; a followed show has a tick and a tap opens its page. */
void pod_search_create(void);

/* The "Import from file" sheet: the .opml files on the card (name and date, newest first); one chosen is imported
 * (pod_import). Opened from the Podcasts page's + sheet. */
void pod_import_sheet(void);

#endif
