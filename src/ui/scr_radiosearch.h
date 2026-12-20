#ifndef R1_UI_SCR_RADIOSEARCH_H
#define R1_UI_SCR_RADIOSEARCH_H

/* Builds and registers SCR_RADIO_SEARCH (spec Part 5b §4): a text field and the keyboard as the podcasts' search,
 * whose Search key sends the words to Radio Browser (ui_actions_t.radio_search: names and tags); up to 50 results,
 * each a station's row (scr_radio.h) with a + at the right, a tick once saved. A tap on the row plays that station
 * alone and opens Now Playing; on the + it is saved at the end of Radio, on the tick removed. "Searching…" while
 * the directory answers, "No stations found", and the podcasts' texts for no connection and a failed search. */
void radio_search_create(void);
/* ui_radio_changed: the results and the status line are read again (while shown). */
void radio_search_changed(void);

#endif
