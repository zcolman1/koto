/* The LocalSend glue: runs the helper r1send (spawn, the app channel, stop), turns its offers into the accept
 * sheet and its progress into the page's state, applies the Wi-Fi rules and the prefs. Everything here runs on the
 * UI thread. Env for host checks: R1_LSEND_BIN (default /usr/bin/r1send), R1_LSEND_PORT (53317), R1_LSEND_IP
 * (overrides the Wi-Fi IP and the connected check), R1_LSEND_NO_MULTICAST. Every line logged starts
 * "localsend: ".
 *
 * Start-up: lsend_start after spotify_start. Shutdown: lsend_shutdown before spotify_shutdown. */
#ifndef R1_APP_LSEND_H
#define R1_APP_LSEND_H

#include <stdbool.h>

#include "src/core/loop.h"
#include "src/library/library.h"
#include "src/ui/ui.h"

void lsend_start(loop_t *loop);       /* prefs, the id file; nothing runs yet */
void lsend_shutdown(void);            /* the helper stopped and reaped (SIGTERM, 5 s, SIGKILL) */
void lsend_wifi_changed(bool connected, const char *ip);
void lsend_wifi_touched(void);        /* wifi.on was switched by the person: clears "ours" */
void lsend_card_changed(bool online);
/* The screen went off or on (duties): with it off, an open page is not visible, so the helper stops (and Wi-Fi goes
 * back off if LocalSend turned it on) unless a transfer is in progress, or when it ends; on again, the page starts
 * receiving as if just shown. */
void lsend_screen(bool on);
/* Every library event (main's on_library_fd): files received while a scan ran are scanned when it ends. */
void lsend_library_event(const lib_event_t *ev);

/* The UI's actions (ui_actions_t's ls_*). */
void lsend_ui_page(bool shown, bool to_wifi);
void lsend_ui_state(ui_ls_state_t *out);
void lsend_ui_answer(bool accept, const char *folder_abs, ui_ls_existing_t existing);
void lsend_ui_cancel(void);
void lsend_ui_retry(void);

/* Verify (host checks). */
bool lsend_helper_running(void);

#endif
