/* Last.fm: plays of card music saved in user.db and sent on r1net's jobs (podnet.h), by the rules in lastfmlogic.h.
 * A send starts at these moments only, with no timers: Wi-Fi connects, a play is saved while Wi-Fi is connected, a
 * sign-in, sending automatically turned on, or "Send now". All but the last are automatic: they wait for the person's
 * lastfm.auto (on unless "0"), never turn Wi-Fi on, never toast and never stop a podcast download. Everything here runs
 * on the UI thread. Every line logged starts "lastfm: "; none holds a password, a session key or the username (toasts
 * are logged "lastfm: toast: <text>"). ui_lastfm_changed tells the UI that lastfm_state has moved. */
#ifndef R1_APP_LASTFM_H
#define R1_APP_LASTFM_H

#include <stdbool.h>
#include <stdint.h>

#include "src/library/library.h"
#include "src/library/userdata.h"
#include "src/ui/ui.h"

/* After pod_start, which starts the queue; wifi_start before it. A send already running is left to pod_shutdown, which
 * must follow lastfm_shutdown: its plays stay. Nothing below does anything before lastfm_start or after shutdown. */
void lastfm_start(userdata_t *ud, library_t *lib);
void lastfm_shutdown(void);
/* The track at abs_path counted as played, after listened_ms of listening: saved when someone is signed in, it is
 * longer than 30 s and it has an artist. */
void lastfm_played(const char *abs_path, uint64_t listened_ms);
/* Wi-Fi's state, as it changes; a change to connected is a moment to send. */
void lastfm_wifi_changed(bool connected);
/* No connection came (podcasts.c, which toasts): Last.fm's jobs waiting for one end. */
void lastfm_drop_network(void);
/* Signs in, in place of whoever is: Wi-Fi is turned on for it if it is off. The password goes on r1net's stdin only. */
void lastfm_sign_in(const char *user, const char *pass);
/* Sends what waits, Wi-Fi turned on for it if it is off; a toast at its end. A podcast download stops until it is
 * done. */
void lastfm_send_now(void);
/* A send or sign-in running is cancelled; the session and the plays waiting go, the counts are reset. */
void lastfm_sign_out(void);
/* Sending automatically on or off, kept; turned on, it is a moment to send. */
void lastfm_set_auto(bool on);
/* The plays that wait are discarded, not counted as not accepted. Nothing while a send runs: its answers settle them. */
void lastfm_clear(void);
void lastfm_state(ui_lastfm_t *out);

#endif
