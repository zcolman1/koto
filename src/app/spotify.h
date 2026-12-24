/* The Spotify glue (step 5g), and TIDAL's: two services (sp_service_t), each with its helper, account, lists and
 * queue file; the names here say spotify for both, and a path or a list's key says whose it is. What follows is
 * written for Spotify; TIDAL's is the same with r1tidal, tidal:track:<id>, tidal.quality (1411: lossless, the default,
 * 320 or 96), <state dir>/tidal/, R1_TIDAL_BIN (no fake: the host checks give its helper a server) and the sign-in a
 * code to enter on the phone (ui_sp_state_t.code).
 *
 * Runs the helper r1spot (spawn, the app channel, stop), keeps the lists the
 * Spotify screens show, the metadata of the tracks queued, and turns the engine's and the network's
 * troubles into toasts. Its tracks play as queue entries spotify:track:<id>, opened by spstream.c (the
 * stream channel, the engine thread's); this file is the app channel (fd 3, the main loop's) and the
 * helper's lifecycle. Everything here runs on the UI thread.
 *
 * Prefs: spotify.quality (320, 160 or 96; default 320). Files: <state dir>/spotify/ (the helper's
 * --data: credentials.json, device_id) and its `queue` (one line per queued track:
 * <path> TAB <title> TAB <artist> TAB <album> TAB <duration_ms> TAB <cover>), written whenever the state
 * is saved with a Spotify queue and read at start-up, so a restored queue shows its titles before the
 * helper runs.
 * Host checks: R1_SPOTIFY_BIN (the helper; default /usr/bin/r1spot), R1_SPOTIFY_FAKE=<dir> (its --fake),
 * R1_SPOTIFY_IDLE_MS (the idle stop; default 300000), R1_SPOTIFY_READ_MS (spstream.h). Every line logged
 * starts "spotify: "; no credential is ever logged.
 *
 * Start-up: spotify_start after wifi_start, with decoder_add_source(spstream_source()) before the engine
 * starts. Shutdown: spotify_shutdown before wifi_shutdown. */
#ifndef R1_APP_SPOTIFY_H
#define R1_APP_SPOTIFY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "src/core/loop.h"
#include "src/core/spproto.h"
#include "src/library/library.h"
#include "src/ui/ui.h"

/* ---- the pure rules (sprules.c) ------------------------------------------------------ */

/* No Spotify use for 5 min (R1_SPOTIFY_IDLE_MS on the host), no Spotify page showing and no Spotify track playing. */
bool sp_idle_stop_due(uint64_t last_use_ms, uint64_t now_ms, bool page_shown, bool playing);
/* A list fetched 10 min ago or more is asked for again, and one made old (fetched_ms 0) at once, however soon after
 * the start (now_ms counts from boot). */
bool sp_list_stale(uint64_t fetched_ms, uint64_t now_ms);
/* The refusals in a row after this track: refused +1, else 0. */
int sp_refusal_streak(int streak, bool refused);
/* A helper loss within 60 s of the one before (last_loss_ms 0: none yet). */
bool sp_second_loss(uint64_t last_loss_ms, uint64_t now_ms);
/* Which cached lists to free so that the items held fit budget: sizes and last-use counters of n slots;
 * keep (a slot index, n for none) is never freed, and a list over the budget stays alone. Sets evict[i];
 * true if any. */
bool sp_cache_evict(const size_t *sizes, const uint64_t *used, size_t n, size_t keep, size_t budget, bool *evict);
/* path is a streaming service's queue entry: "spotify:track:" or "tidal:track:". */
bool spotify_path(const char *path);
/* The cover key of an image id (Spotify's 40 hex digits, TIDAL's UUID): "S" and 15 hex digits of a hash of the whole id (its first digits say
 * only the image's kind and size, the same for every album); "" when the id is shorter. */
void sp_cover_key(const char *image_hex, char out[17]);

/* One line of the queue file, with its newline (tabs and newlines inside a field become spaces); 0 when it
 * does not fit cap. */
size_t sp_meta_format(const sp_meta_t *m, char *out, size_t cap);
/* Parses a line (without its newline; it is cut in place). False when it is not a Spotify track's. */
bool sp_meta_parse(char *line, sp_meta_t *m);

/* ---- the glue ------------------------------------------------------------------------- */

void spotify_load_queue(void);          /* the queue file's titles; before player_restore */
void spotify_start(loop_t *loop);       /* prefs; nothing is spawned yet */
void spotify_shutdown(void);            /* the helper stopped (EOF, SIGTERM after 2 s, SIGKILL after 5 s) */
void spotify_suspend(void);             /* stopped before a suspend */
/* Off: the helper stops, and a playing Spotify track pauses with "No connection". Disconnected, with one playing, the
 * helper stays for a minute: what it has read ahead plays on, then the track waits (the engine paused,
 * player_set_start LOADING) and goes on by itself once the connection is back, unless something ended that LOADING
 * (a pause, another play). After that minute, as off. */
void spotify_wifi_changed(bool connected);
/* The clock was set from the network, or may not come now (wifi_clock_coming): the covers and lists that failed on a
 * certificate's dates ("clock") while it was still to be set are asked for again (the screens), or fail. */
void spotify_clock_changed(void);
bool spotify_ensure(const char *path);  /* path's helper runs (spawned now if needed, HELLO sent); false: no Wi-Fi connection */
bool spotify_meta(const char *path, lib_track_t *out); /* a queued or listed track's metadata; format: the badge */
/* EV_TRACK of a Spotify track: PREPARE the next in play order. opened: its source was; false when it was lost as it
 * opened, which says nothing of whether the account can play. */
void spotify_track_started(const char *path, bool opened);
void spotify_prepare_next(void);        /* PREPARE the next again (the order became known, or the quality changed) */

/* The player's calls. */
/* The queue is restored with path, a Spotify track: the first "source gone" that follows is quiet. */
void spotify_restore_begin(const char *path);
typedef enum { SP_ERR_DEFAULT, SP_ERR_HANDLED, SP_ERR_STOP } sp_err_t;
/* An EV_ERROR message (path the track's, NULL if none): SP_ERR_DEFAULT is not Spotify's, SP_ERR_HANDLED has
 * its toast, SP_ERR_STOP also asks the player to stop (three refusals in a row; on an account that has never played,
 * its first song refused as blocked, or three unplayable). */
sp_err_t spotify_engine_error(const char *path, const char *message);
/* "Spotify <kbps>", "TIDAL <kbps>" or "TIDAL FLAC" for the badge; false when path is neither's track. */
bool spotify_badge(const char *path, char *out, size_t cap);
/* The state is being saved with this queue (n paths): the queue file follows it. */
void spotify_save_queue(char *const *paths, size_t n);

bool spotify_helper_running(void); /* either's */
/* Verify (host checks). */
bool sp_helper_running(sp_service_t id);
bool spotify_fake(const char *line); /* a FAKE frame to the helper (r1spot --fake only) */

/* The UI's actions (ui_actions_t's sp_*, track_meta). */
void spotify_ui_state(sp_service_t id, ui_sp_state_t *out);
void spotify_ui_page(sp_service_t id, bool shown);
void spotify_ui_retry(sp_service_t id);
void spotify_ui_signin(sp_service_t id, bool on);
void spotify_ui_sign_out(sp_service_t id);
void spotify_ui_set_quality(sp_service_t id, int kbps);
ui_sp_list_t spotify_ui_list(const char *key, const ui_sp_item_t **items, size_t *n);
void spotify_ui_play(const char *key, size_t start, int shuffle, const char *origin);
void spotify_ui_cover(const char *cover_key);
bool spotify_ui_refresh(const char *key);
bool spotify_ui_refreshing(const char *key);
ui_sp_like_t spotify_ui_liked(const char *path);
bool spotify_ui_track_place(const char *path, ui_sp_item_t *out);
bool spotify_ui_track(const char *key, size_t i, sp_meta_t *out);
void spotify_ui_queue_list(const char *key, bool next);
void spotify_ui_queue(const sp_meta_t *track, bool next);
ui_sp_like_t spotify_ui_saved(const char *id);
void spotify_ui_save(const char *id, bool on);
bool spotify_ui_like(const char *path, bool on);
bool spotify_ui_pl_edit(const char *path, const char *playlist_id, bool add);
bool spotify_ui_pl_create(const char *path, const char *name);

#endif
