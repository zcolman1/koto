#ifndef R1_UI_SCR_SHOW_H
#define R1_UI_SCR_SHOW_H

/* Builds and registers a show's page (SCR_SHOW, arg: the show's id in user.db; spec Part 4b §2): the cover, title
 * and author at the top (a hold: Unsubscribe), then the episodes newest first, each with its title, "12 Oct · 54 min"
 * and its state at the right (the download icon, a progress ring, "23 min left" or the length, a tick for played).
 * A tap plays a downloaded episode, starts the download of one that is not, cancels one that downloads; a hold opens
 * its sheet (podhold_episode). Subscribed in the bar opens Unsubscribe too. A show kept for its downloads (not
 * subscribed) has only those, no hold on the header, and Subscribe in the bar (pod_subscribe: hidden while its feed is
 * read; then the episodes merged back and Subscribed). Not available once the show is gone; shown, the page goes
 * back when it goes (unsubscribed with nothing kept, or its last download deleted). */
void show_page_create(void);

/* Opens the page (arg 0) as the preview of a show not followed (pod_preview; the Search page's tap): its cover, title
 * and author, "Loading…" while its feed is read, then its episodes, with no state at the right; a tap on one toasts
 * "Subscribe to download", a hold does nothing. Subscribe in the bar subscribes (pod_subscribe) and the page becomes
 * the show's own, in the preview's place (Back goes to Search). Left, the preview is dropped (pod_preview_drop). */
void show_page_preview(const char *feed);

#endif
