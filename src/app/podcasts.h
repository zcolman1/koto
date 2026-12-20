/* The podcasts' work (spec Part 4b §2-§4): search, preview, subscribe, refresh, OPML import, downloads, cancel,
 * delete and unsubscribe, through r1net's jobs (podnet.h) and user.db's shows and episodes. Everything here runs on
 * the UI thread, user.db included. Every line logged starts "podcasts: "; each toast is logged as
 * "podcasts: toast: <text>".
 *
 * - Jobs run one at a time, in the order asked; downloads after every other job (one that comes stops a download
 *   until it is done, and r1net resumes its .part).
 * - Wi-Fi: a job that needs the network turns Wi-Fi on if it is off; with no connection in 20 s the work waiting is
 *   dropped with "No Wi-Fi". Wi-Fi goes back off when the work has ended (and stayed ended for
 *   30 s; R1_POD_WIFI_LINGER_MS for host checks), only if the podcasts turned it on, the person has not touched it
 *   since (pod_wifi_touched), and Spotify and LocalSend do not use it; when one of their helpers does, once it stops
 *   (pod_wifi_recheck). Wi-Fi turned on for the work is not saved as the person's wifi.on (wifi_set_on_for_work).
 * - While any job runs or waits, standby counts as busy (duties_set_podcasts): no suspend takes Wi-Fi down mid-job.
 * - Files: Podcasts/<Show>/<YYYY-MM-DD> <Title>.<ext> under the card root (podlogic's pod_file_name), chosen when
 *   the download is asked for and kept in episodes.partial (its .part is resumed there, whatever the titles become),
 *   then episodes.file, the path relative to the root. A name is taken by a file or .part on the card or another
 *   episode's path, ignoring case (exFAT). A download is queued, and starts, only when pod_space_ok says so (the
 *   card's free space, or R1_POD_FREE_BYTES in decimal in host builds, for their checks).
 * - Covers: fetched with r1net's get into <work dir>, made into thumbnails by spcovers under the key
 *   pod_cover_key(address) ("S<15 hex>": Spotify's covers directory, which the library's cover pass leaves alone);
 *   the listeners are told when one is made. A show's cover is its feed's artwork when that can be made; else (not
 *   an image, over 2 MB, or not there: an http-4xx but 408 and 429, which are tried again later; kept as
 *   shows.cover_failed, not fetched again until the address changes) Apple's 100 px artwork, from a search for its
 *   title whose result has its feed. A cover that works is not replaced by one that does not.
 *
 * Start-up: pod_start after lsend_start, with a card's user.db (NULL: no card, every call refuses or does nothing).
 * Shutdown: pod_shutdown before lsend_shutdown (r1net killed; a download's .part stays for the next tap). */
#ifndef R1_APP_PODCASTS_H
#define R1_APP_PODCASTS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "src/core/loop.h"
#include "src/library/userdata.h"

typedef enum { POD_IDLE, POD_SEARCHING, POD_CHECKING, POD_IMPORTING, POD_DOWNLOADING } pod_busy_t;
typedef struct {
	char title[256], author[256], artwork[1024], feed[1024];
	char cover_key[17]; /* thumbs' key for artwork ("" none) */
	bool followed;      /* a show subscribed to in user.db has this feed (one kept for its downloads alone has not) */
} pod_result_t;

/* ud: the card's user.db; work_dir: where covers are fetched to (beside the library database). */
void pod_start(loop_t *loop, userdata_t *ud, const char *work_dir);
void pod_shutdown(void);
/* The person switched Wi-Fi, joined a network or opened the Wi-Fi page (player.c's Wi-Fi actions): Wi-Fi is theirs
 * now, so the podcasts do not turn it off after their work. */
void pod_wifi_touched(void);
/* Spotify's or LocalSend's helper stopped: Wi-Fi the podcasts turned on and left on for it goes off now, if their own
 * work and its 30 s have ended and nothing else uses it. */
void pod_wifi_recheck(void);
/* LocalSend leaves Wi-Fi it turned on: while podcast work runs, it becomes the podcasts' (off after their work) and
 * true; else false (LocalSend's to turn off). */
bool pod_wifi_adopt(void);
/* The radio leaves Wi-Fi it turned on to Spotify's or LocalSend's helper: it becomes the podcasts', to turn off once
 * nothing uses it (pod_wifi_recheck at the helper's stop). False when Wi-Fi is off or the podcasts never started. */
bool pod_wifi_take(void);
/* spcovers made thumbnails (main's on_spcovers_fd, after spcovers_dispatch): listeners told if one was ours. */
void pod_covers_made(void);

/* Apple's search for words: up to 25 results via pod_results() (a search before is dropped), each one's cover fetched
 * after; listeners told. Failure toasts "Search failed" (no network: "No Wi-Fi"). */
void pod_search(const char *words);
size_t pod_results(const pod_result_t **out);
/* Whether the last search was answered (no results then is "No shows found"); false while it runs or after a failure. */
bool pod_search_ok(void);
/* A number that changes whenever pod_results' list or a result's tick changes, or a cover is made (not for a
 * download's progress): a page reads the results again only then. */
unsigned pod_results_version(void);
/* Reads the feed and adds the show (the initial merge: no episode "new"), then its cover; "Subscribed" toasted.
 * A feed followed already: nothing. A feed that fails: "<Show>: couldn't check". The feed previewed: added from
 * what its preview read (at once, when read; else that read goes on as the subscribe's), not read again. A show kept
 * for its downloads (pod_unsubscribe) is subscribed again: its episodes merged back, the downloaded ones as they
 * were. */
void pod_subscribe(const char *feed);
/* Whether feed is being read to be followed (a subscribe's or an import's read is queued or runs). */
bool pod_subscribing(const char *feed);
/* Whether user.db has a show of feed, subscribed or kept for its downloads (either has its own page); *id (may be
 * NULL) its id. */
bool pod_show_of(const char *feed, int64_t *id);

/* A show not followed, seen before it is (the Search page's tap; spec Part 4b §2): its feed read as a subscribe's
 * (the newest 300 episodes) and kept in memory only, never in user.db, and no cover fetched for it; one at a time
 * (a preview of another feed is dropped). A feed of a show in user.db (pod_show_of) or being read to be: nothing. A
 * feed that fails: "<Show>: couldn't check" (no network: "No Wi-Fi"). Listeners told when it is
 * read. */
void pod_preview(const char *feed);
typedef enum { POD_PREVIEW_NONE, POD_PREVIEW_LOADING, POD_PREVIEW_READY, POD_PREVIEW_FAILED } pod_preview_state_t;
typedef struct {
	char title[256], author[256]; /* the feed's once read; the search result's before */
	char cover_key[17];           /* the search result's cover ("" none) */
	const ud_episode_t *eps;      /* READY: newest first, ids 0; valid until the preview changes; else NULL */
	size_t n;
} pod_preview_t;
/* The preview of feed: NONE when there is none of it; *out (may be NULL) filled unless NONE. */
pod_preview_state_t pod_preview_get(const char *feed, pod_preview_t *out);
/* The preview's memory freed, its read stopped (the page was left). */
void pod_preview_drop(void);
/* Every subscribed show's feed in turn ("Checking i of n…"; those kept for their downloads are not checked); a feed
 * that fails toasts "<Show>: couldn't check". */
void pod_refresh(void);
/* Each feed in the OPML file not followed yet (one of a show kept for its downloads included: subscribed again), in
 * turn ("Importing i of n…"), then "Subscribed to <n> shows" (with ", <m> failed"). */
void pod_import(const char *opml_path);
/* Queues the episode's download; false (with a toast for space) when refused: no card, not found, its show not
 * subscribed, downloaded or queued already, or "Not enough space on the card". */
bool pod_download(int64_t episode);
/* A queued or running download stopped; its .part removed. */
void pod_cancel(int64_t episode);
/* Whether the episode's download is queued or runs; *have and *total (either may be NULL) its bytes so far and its
 * size (0 unknown). */
bool pod_downloading(int64_t episode, uint64_t *have, uint64_t *total);
/* The episode's file deleted and episodes.file cleared (an empty show folder goes too). Of a show kept for its
 * downloads, the episode goes from user.db, and with its last download the show too (userdata_show_unsubscribe). */
bool pod_delete_download(int64_t episode);
/* The show's downloads cancelled (their .part removed: a download begun is not kept), its check dropped. With
 * delete_files its files are deleted and the show and its episodes go from user.db. Else the show is kept for its
 * downloads (userdata_show_unsubscribe): not subscribed, not checked, its episodes downloaded kept with their ids,
 * places and state (playable as before), the others gone; with none downloaded it goes as with delete_files. A show
 * that goes has its cover's jobs dropped too. */
bool pod_unsubscribe(int64_t show, bool delete_files);
/* The .opml files in the card's root, in Podcasts/ and in LocalSend's received folder, newest first: *paths
 * malloc'd (free() it; NULL when none), absolute. */
size_t pod_opml_files(char (**paths)[512]);
/* What runs now: a search before an import before a check before downloads; *i and *n (either may be NULL) the
 * check's or import's place ("Checking i of n…", 1-based), else 0. */
pod_busy_t pod_busy(int *i, int *n);
/* changed() is called (deferred, coalesced) after anything above changes: results, shows, episodes, downloads,
 * covers, busy. Up to 8 listeners. */
void pod_listen(void (*changed)(void));

#endif
