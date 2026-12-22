#ifndef R1_UI_SCR_SHOW_H
#define R1_UI_SCR_SHOW_H

/* Builds and registers a show's page (SCR_SHOW, arg: the show's id in user.db; spec Part 4b §2): the cover (the
 * backdrop is made from it), title, author and "12 episodes · 3 downloaded" at the top (a hold: Unsubscribe), then the
 * buttons and the episodes newest first, each with its title, "12 Oct · 54 min" ("12 Oct · 23 min left" over a bar once
 * begun) and its state at the right (the download icon, a progress ring, a play icon once downloaded, the level bars
 * for the one loaded, a tick for played). A tap plays a downloaded episode, starts the download of one that is not,
 * cancels one that downloads; a hold opens its sheet (podhold_episode). The header: Play, for the newest episode only
 * (Resume or Replay once begun or played; not downloaded, a tap downloads it, the button counts the download, and it
 * plays once down unless the page was left or a row tapped meanwhile), and beside it the subscription's circle (a
 * plus; a tick once subscribed, which opens Unsubscribe too). A show kept for its downloads (not subscribed) has only
 * those, no hold on the header, and the plus (pod_subscribe: dim while its feed is read). With no
 * episodes a line says so; a tap on it checks the shows. Not available once the show is gone; shown, the page goes
 * back when it goes (unsubscribed with nothing kept, or its last download deleted). */
void show_page_create(void);

/* Opens the page (arg 0) as the preview of a show not followed (pod_preview; the Search page's tap): its cover, title
 * and author, a ring while its feed is read, then its episodes, with no state at the right; a tap on one toasts
 * "Subscribe to download", a hold does nothing. A feed that cannot be read: "Couldn't load. Tap to retry". Its one
 * button, Subscribe, subscribes (pod_subscribe) and the page becomes the show's own, in the preview's place (Back goes
 * to Search). Left, the preview is dropped (pod_preview_drop). */
void show_page_preview(const char *feed);

#endif
