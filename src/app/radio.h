/* Internet radio (spec Part 5b): the saved stations (user.db), Radio Browser's search (r1net radio-search on podnet's
 * queue), the logos, and a station played live: r1net radio-play as a child of its own (its audio on a pipe, fd 3,
 * read by radiostream.c; its format and titles on stdout, read on the main loop), the reconnects and the Wi-Fi it
 * needs. Everything here runs on the UI thread. Every line logged starts "radio: "; each toast is logged as
 * "radio: toast: <text>" and each song title as "radio: title: <text>".
 *
 * - A station's path is radio:<uuid>. Playing a saved one queues every saved station from it (next and previous move
 *   through them and wrap); a search result is queued alone. Its details are the saved row's, the search result's,
 *   or, for one played from search, prefs' radio.last (one JSON line, written at each start), for a restore.
 * - A start the person made (radio_gate): with Wi-Fi off it is turned on for the radio (wifi_set_on_for_work) and the
 *   start waits 20 s for a connection ("No Wi-Fi"); then radio-play runs. The engine's open fails
 *   as a lost source until the format line has come and 3 s of the stream (radio_prebuffer_bytes) are in the pipe,
 *   or 8 s after the format line: then the pipe is attached and the player resumes. No format line in 20 s, an http
 *   or format error, a stream the engine cannot decode, or no sound 10 s after the attach: "Couldn't play this
 *   station".
 * - A drop while playing (radio-play ends, the source is lost, the stream cannot be decoded on, the connection goes):
 *   "Reconnecting…", started again after 2 s, 5 s and 10 s, never turning Wi-Fi on; sound back resets the count; after
 *   that, "Lost the station".
 * - Pause or stop (radio_paused) ends radio-play: nothing is fetched while paused. Wi-Fi the radio turned on goes off
 *   30 s after the radio stops (R1_RADIO_WIFI_LINGER_MS on the host), unless the person has used it since, podcast
 *   work takes it over (pod_wifi_adopt), or Spotify's or LocalSend's helper uses it.
 * - Host checks: R1_NET_BIN (podnet.h), R1_RADIO_WIFI_LINGER_MS, R1_RADIO_WAIT_SCALE (a factor, 0 to 1, on the 20 s,
 *   8 s, 10 s and 2/5/10 s waits), R1_RADIO_NO_RESUME (the radio never resumes the player); host builds only.
 *
 * Start-up: decoder_add_source(radio_source()) before the engine starts; radio_start after pod_start, with a card's
 * user.db. Shutdown: radio_shutdown before pod_shutdown. */
#ifndef R1_APP_RADIO_H
#define R1_APP_RADIO_H

#include <stdbool.h>
#include <stddef.h>

#include "src/core/loop.h"
#include "src/decoders/source.h"
#include "src/library/library.h"
#include "src/library/userdata.h"
#include "src/ui/ui.h"

/* work_dir: where logos are fetched to (beside the library database). The saved stations' logos are fetched when
 * Wi-Fi is connected. */
void radio_start(loop_t *loop, userdata_t *ud, const char *work_dir);
/* radio-play stopped (and reaped); Wi-Fi off if the radio turned it on. */
void radio_shutdown(void);
/* path is a station's: "radio:". */
bool radio_path(const char *path);
/* The source to give decoder_add_source (radiostream.c's). */
const decoder_source_t *radio_source(void);

/* The player's calls. */
/* A play of path (a play, a resume, next, previous, a jump): for a station, the person's start (true; false, with a
 * toast, when its details are not known). Any other path passes. */
bool radio_gate(const char *path);
/* An EV_ERROR of path: true when it is the radio's (a station's error: handled, quietly or with its toast). */
bool radio_engine_error(const char *path, const char *message);
/* The player paused or stopped a station, or another queue replaced it: radio-play ends, the engine's stream closes
 * (when a station is loaded), and the Wi-Fi linger starts. Nothing when no station runs. */
void radio_paused(void);
/* EV_TRACK of path while playing: a station's sound, which resets the failures. */
void radio_track_started(const char *path);
/* A station's metadata: the song (the station's name when it sends none) as the title, the station's name as the
 * artist, the logo's key as the cover, duration 0, the badge as the format. False for any other path. */
bool radio_meta(const char *path, lib_track_t *out);
/* The badge of a station ("MP3 128 kbps": the stream's format and bitrate, else the directory's); false for any other
 * path. */
bool radio_badge_for(const char *path, char *out, size_t cap);
/* A station connects, plays or reconnects: it needs the network (Podcasts' and LocalSend's Wi-Fi rules). */
bool radio_running(void);

/* Wi-Fi's (wifi.c, player.c). */
void radio_wifi_changed(bool connected); /* the connection went: a drop; came: the saved stations' logos */
void radio_wifi_touched(void);           /* the person uses Wi-Fi: the radio no longer turns it off */
/* The clock was set from the network, or may not come now (wifi_clock_coming): a start that failed on its
 * certificate's dates ("clock", while the clock was still to be set) connects again, once, or gives up. */
void radio_clock_changed(void);
/* No connection came (podcasts.c, which toasts): the search and the logos waiting for one end. */
void radio_drop_network(void);
/* spcovers made thumbnails (main's on_spcovers_fd): the screens are told if a logo was the radio's. */
void radio_covers_made(void);

/* The UI's actions (ui_actions_t's radio_*). */
void radio_ui_state(ui_radio_t *out);
size_t radio_ui_stations(ui_station_t *out, size_t cap);
size_t radio_ui_results(ui_station_t *out, size_t cap);
void radio_ui_search(const char *text);
void radio_ui_play(const char *uuid);
void radio_ui_save(const char *uuid);
void radio_ui_unsave(const char *uuid);
void radio_ui_order(const char *const *uuids, size_t n);

/* Verify (host checks): the failures in a row, whether radio-play runs, whether the radio turned Wi-Fi on. */
void radio_verify(int *failures, bool *child, bool *wifi_ours);

#endif
