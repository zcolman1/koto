#ifndef R1_DEVICE_WIFISTACK_H
#define R1_DEVICE_WIFISTACK_H

#include "src/core/loop.h"
#include "src/device/wpactrl.h"

#include <stdbool.h>
#include <stddef.h>

/* The Wi-Fi stack (spec 4.1-4.5): the radio, wpa_supplicant, udhcpc and the
 * address watch. Blocking work (bring-up, teardown, the control requests, the
 * clock) runs on one worker thread; wpa_supplicant's events and the netlink
 * address socket are served on the app's loop, where the join sequence
 * (wpajoin) runs. Results come back as events through wifistack_event_fd. All
 * calls are on the app thread.
 *
 * R1_WIFI_FAKE=1 (host builds) selects a fake with the same calls, scripted by
 * wifistack_fake_script. */

typedef enum { WIFI_CONN_IDLE, WIFI_CONN_CONNECTING, WIFI_CONN_ADDRESSING, WIFI_CONN_CONNECTED } wifi_conn_t;
typedef enum { WIFI_JOIN_OK, WIFI_JOIN_WRONG_KEY, WIFI_JOIN_TIMEOUT, WIFI_JOIN_CANCELLED, WIFI_JOIN_FAILED } wifi_join_t;
typedef enum {
	WIFI_EV_POWERED,	  /* ok: up (wpa_supplicant joins saved networks by itself); !ok: down after wifistack_power(false) */
	WIFI_EV_POWER_FAILED, /* bring-up failed (error: where), what came up taken down; or wpa_supplicant went (TERMINATING / socket closed) */
	WIFI_EV_STATE,		  /* the connection changed: read wifistack_status */
	WIFI_EV_SCAN,		  /* new scan results: read wifistack_networks */
	WIFI_EV_JOIN_DONE,	  /* join: the result */
	WIFI_EV_CLOCK		  /* wifistack_set_clock's end: ok */
} wifi_event_type_t;
typedef struct {
	wifi_event_type_t type;
	bool ok;
	wifi_join_t join;
	char error[96];
} wifi_event_t;
typedef struct {
	char ssid[WPA_SSID_MAX + 1];
	int level; /* dBm */
	wpa_security_t sec;
	bool saved;
} wifi_net_t;
typedef struct {
	wifi_conn_t conn;
	char ssid[WPA_SSID_MAX + 1]; /* "" while idle */
	char ip[16];				 /* "" unless connected */
	int level;					 /* dBm; 0 when unknown */
} wifi_status_t;

/* Creates the worker; no radio yet. False when it cannot. */
bool wifistack_start(loop_t *loop);
/* Async: WIFI_EV_POWERED or WIFI_EV_POWER_FAILED. On while on reports POWERED
 * again. Off ends a join in progress (JOIN_DONE CANCELLED), the connection
 * goes idle (STATE), then POWERED !ok once all is down. */
void wifistack_power(bool on);
/* Before a suspend: down, blocking, at most limit_ms; true when down. While on
 * or starting it posts what wifistack_power(false) posts; down already,
 * nothing. A bring-up in progress stops at its next step; a clock job queued
 * is skipped (WIFI_EV_CLOCK !ok) and a running ntpdate is killed. */
bool wifistack_down_now(int limit_ms);
/* One SCAN; WIFI_EV_SCAN follows (at once while off: the list is empty). */
void wifistack_scan(void);
/* The last results through wpa_scan_list (the connected network excluded while
 * connecting, addressing or connected; max 20), saved ones marked. */
size_t wifistack_networks(wifi_net_t *out, size_t cap);
void wifistack_status(wifi_status_t *out);
/* pass NULL: a saved or open network. Ends in WIFI_EV_JOIN_DONE; one join at a
 * time: a second replaces the first, which ends CANCELLED. A network is saved
 * only once it connected and got its address (spec 4.5). */
void wifistack_join(const char *ssid, const char *pass);
void wifistack_join_cancel(void);
/* REMOVE_NETWORK (each entry with that SSID), SAVE_CONFIG. */
void wifistack_forget(const char *ssid);
/* ntpdate on the worker, then rtc_write; WIFI_EV_CLOCK. */
void wifistack_set_clock(void);
/* Readable while events wait. */
int wifistack_event_fd(void);
bool wifistack_poll_event(wifi_event_t *ev);
/* Down, worker joined: for exit and re-exec. */
void wifistack_stop(void);

/* The fake's world (R1_WIFI_FAKE=1), one command of the verify script's
 * "wifi-fake <line>": "net <ssid> <dBm> <open|psk|eap> [saved]" (a network in
 * range, or changed), "password <ssid> <pass>" (the right password; any other
 * is WRONG_KEY; without one any valid passphrase joins; for a network already
 * saved, its password changed: the saved one is wrong, so it is not joined by
 * itself and a join without a password ends WRONG_KEY, until a join with the
 * right one replaces it), "drop [<ms>]" (the
 * connection goes, and comes back ms later, 300 without), "fail-power" (the next
 * power-on fails), "daemon-lost" (wpa_supplicant stops while on),
 * "slow-join <ms>" (a join's outcome comes ms after it starts instead of
 * 50 ms; 0 puts it back), "clock-fail" (the next wifistack_set_clock fails), "slow-clock <ms>" (a clock set ends
 * ms after it starts instead of at once; 0 puts it back).
 * The fake powers on after 100 ms, posts a scan at once, and joins the
 * strongest saved network in range 200 ms after power-on (CONNECTING, then
 * ADDRESSING, then CONNECTED with ip 192.168.0.5, 50 ms apart). Joined
 * networks are saved in memory. A join to a network not in range ends
 * TIMEOUT when its outcome is due. False: not the fake, or a line it cannot
 * read. */
bool wifistack_fake_script(const char *line);

#endif
