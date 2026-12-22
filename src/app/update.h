/* koto's own updates (Settings > System > Updates): the project's GitHub releases, read and fetched by r1net
 * (update-check, update-get; spotify/src/net/update.rs has what a release is and how it is signed) on podnet's queue.
 *
 * The check: by hand, or by itself when Wi-Fi connects and the last one is a day old (update.auto, on unless "0"). One
 * by itself never turns Wi-Fi on, never stops a download and says nothing: Settings shows what it found. What the last
 * check found is kept (update.latest), so it still shows after a restart.
 *
 * The download and the install are only ever by hand. The image goes to <card>/.koto/update-<version>.upt, a .part
 * until it is whole and its SHA-256 is the signed one; a download cut short goes on from there. The install checks it
 * as Update from SD card does (system_install), then moves it to <card>/r1.upt, the one name recovery installs. An
 * r1.upt that was there waits as .koto/r1.upt.kept. The next start (update.installing) puts the card back as it was:
 * the image is deleted once it is the koto that runs, or else is back under its own name.
 *
 * Everything here runs on the UI thread. Every line logged starts "update: ". ui_update_changed tells the UI that
 * update_state has moved. */
#ifndef R1_APP_UPDATE_H
#define R1_APP_UPDATE_H

#include <stdbool.h>

#include "src/ui/ui.h"

/* After pod_start, which starts the queue, and wifi_start; before system_start. root: the card's. Nothing below does
 * anything without it. A download running at the end is left to pod_shutdown, after update_shutdown: its .part stays. */
void update_start(const char *root);
void update_shutdown(void);
/* Wi-Fi's state, as it changes; a change to connected is a moment to look. */
void update_wifi_changed(bool connected);
/* No connection came (podcasts.c, which toasts): the updates' jobs waiting for one end. */
void update_drop_network(void);
/* A check or a download runs or waits: Wi-Fi does not rest. */
bool update_busy(void);

/* ui_actions_t's. A result by hand that has no place in Settings (nothing newer, a failure) is toasted. */
void update_state(ui_update_t *out);
void update_check(void);
void update_set_auto(bool on);
void update_download(void);
void update_cancel(void);
void update_install(void);

#endif
