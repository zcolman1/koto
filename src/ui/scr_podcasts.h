#ifndef R1_UI_SCR_PODCASTS_H
#define R1_UI_SCR_PODCASTS_H

/* Builds and registers the Podcasts page (SCR_PODCASTS; spec Part 4b §2), opened from Online: the large title,
 * Refresh and + in the bar ("Checking i of n…" there while the shows are read), a Continue card for the episode
 * last left part-way, then the shows newest episode first, each with its cover, its title and "3 new · 1
 * downloaded" (either part left out at 0; neither: the latest episode's date). No shows: a note. + opens a sheet:
 * Search (SCR_POD_SEARCH) and Import from file (pod_import_sheet). A show's row opens SCR_SHOW. */
void podcasts_create(void);

#endif
