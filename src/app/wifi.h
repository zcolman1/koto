/* The Wi-Fi glue (step 5f): wifi.on, wifistack's events into the UI's state (ui_wifi_changed, the
 * status bar's glyph, a join's result for the join page), the page's scans, the clock from the
 * network, and the duties' suspend hooks. Everything runs on the UI thread.
 *
 * Prefs: wifi.on (0/1, default 0), restored at wifi_start; clock.auto (0/1, default 1). Saved
 * networks are wpa_supplicant's (its config under /data/koto), not prefs.
 *
 * Wi-Fi on does not keep the R1 awake (spec 4.7): the duties' suspend takes it down
 * (wifi_suspend) and brings it back after (wifi_woke).
 *
 * Start-up: after bt_start, before duties_start. Shutdown: wifi_shutdown after bt_shutdown. */
#ifndef R1_APP_WIFI_H
#define R1_APP_WIFI_H

#include <stdbool.h>
#include <stddef.h>

#include "src/core/loop.h"
#include "src/ui/ui.h"

/* wifistack_start, the prefs, and Wi-Fi up again if wifi.on is 1. */
void wifi_start(loop_t *loop);
/* wifistack_stop: down, its worker joined (at exit, a re-exec included); wifi.on untouched. */
void wifi_shutdown(void);
/* Before the suspend writes mem: down, blocking, at most 3 s (wifistack_down_now); wifi.on untouched. */
void wifi_suspend(void);
/* After the suspend (slept or refused): up again if wifi.on is 1. */
void wifi_woke(void);
/* The screen went off or came on (the duties): the page's 15 s scan stops with the screen and comes
 * back with it. */
void wifi_screen(bool on);

/* The UI's actions (ui_actions_t's wifi_*, clock_auto, set_clock_auto). wifi_set_on is the person's choice, saved
 * as wifi.on (or the app's turning off of Wi-Fi it turned on). */
void wifi_set_on(bool on);
/* Wi-Fi on for the app's own work (the podcasts', LocalSend's): as wifi_set_on(true), but wifi.on is not saved as on,
 * so the next run starts as the person left it. It becomes the person's (saved) at their switch, or when they use it
 * (wifi_touched). */
void wifi_set_on_for_work(void);
/* The person uses Wi-Fi (the page opened, a network joined): Wi-Fi on for the app's work is theirs now, saved. */
void wifi_touched(void);
void wifi_scan(bool on);
size_t wifi_networks(ui_wifi_net_t *out, size_t cap);
void wifi_state(ui_wifi_state_t *out);
void wifi_join(const char *ssid, const char *pass);
void wifi_join_cancel(void);
void wifi_forget(const char *ssid);
bool wifi_clock_auto(void);
void wifi_set_clock_auto(bool on);

/* The network's clock sets that succeeded this run (the host check's `clockauto`). */
int wifi_clock_sets(void);
bool wifi_clock_synced(void); /* ... there was one (ui_actions_t's clock_synced) */
/* The clock is being set from the network and has not been yet this run: it may be wrong until then, and HTTPS
 * (certificates checked against it) may fail. The r1net jobs wait for it (podcasts' gate; podnet_kick at its end). */
bool wifi_clock_setting(void);
/* The clock is still to be set from the network this run: clock.auto on, no set has succeeded, and one is out or a
 * retry of it is armed. An HTTPS failure on a certificate's dates (r1net's "clock") may be the clock's until then:
 * such jobs wait for it (podnet_clock_changed, radio_clock_changed, spotify_clock_changed when this changes). */
bool wifi_clock_coming(void);

#endif
