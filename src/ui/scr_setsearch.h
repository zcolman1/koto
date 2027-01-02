#ifndef R1_UI_SCR_SETSEARCH_H
#define R1_UI_SCR_SETSEARCH_H

/* Builds and registers SCR_SET_SEARCH, the search of Settings: a text field and the keyboard as Library's search, and
 * the settings that match at each key (setfind.h), each with the page it is on. A tap opens that page with the setting
 * in view; Back returns to the results as they were. While the field is empty the settings last opened from here are
 * listed, newest first (RECENTS_MAX, kept in search.settings). */
void setsearch_create(void);

/* Opens it with an empty field: Settings' magnifying glass. */
void setsearch_open(void);

/* Something a setting can depend on changed (Bluetooth): while the page shows, what is there to find is read again. */
void setsearch_changed(void);

#endif
