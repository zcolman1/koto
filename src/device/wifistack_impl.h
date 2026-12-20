#ifndef R1_DEVICE_WIFISTACK_IMPL_H
#define R1_DEVICE_WIFISTACK_IMPL_H

#include "src/device/wifistack.h"

/* Inside wifistack: the real stack and the fake behind wifistack.h's calls. */
typedef struct {
	bool (*start)(loop_t *loop);
	void (*power)(bool on);
	bool (*down_now)(int limit_ms);
	void (*scan)(void);
	size_t (*networks)(wifi_net_t *out, size_t cap);
	void (*status)(wifi_status_t *out);
	void (*join)(const char *ssid, const char *pass);
	void (*join_cancel)(void);
	void (*forget)(const char *ssid);
	void (*set_clock)(void);
	void (*stop)(void);
	bool (*script)(const char *line); /* NULL: not scriptable */
} wfs_ops_t;

extern const wfs_ops_t wfs_real;
#ifndef R1_TARGET
extern const wfs_ops_t wfs_fake;
#endif

/* Queues an event for wifistack_poll_event, from any thread. WIFI_EV_STATE and
 * WIFI_EV_SCAN are each queued once until read. */
void wfs_post(const wifi_event_t *ev);
/* Shorthands: an event of type with ok and error (NULL: none); a JOIN_DONE. */
void wfs_post_simple(wifi_event_type_t type, bool ok, const char *error);
void wfs_post_join(wifi_join_t result);

/* Pure: the list to show from scan rows (wpa_scan_list: strongest per SSID, no
 * hidden ones, exclude left out, strongest first, at most 20 and cap), each
 * marked saved when its SSID is one of saved[0..nsaved). */
size_t wfs_list(const wpa_bss_t *rows, size_t n, const char *exclude, const char (*saved)[WPA_SSID_MAX + 1],
				size_t nsaved, wifi_net_t *out, size_t cap);

/* Pure, for the stale-daemon check: cmdline as /proc/<pid>/cmdline
 * (NUL-separated, len bytes) names wlan0 ("wlan0" or "-iwlan0" as an
 * argument). */
bool wfs_cmdline_wlan0(const char *cmdline, size_t len);

/* Tests: the real stack against a scripted control socket. dir holds the
 * daemon's socket "wlan0" and our client sockets; no daemons, rfkill, udhcpc
 * or netlink are touched, and wfs_test_addr stands in for the address watch.
 * NULL (the default): the R1's /tmp/r1-wpa, on the R1 only. */
extern const char *wfs_test_ctrl_dir;
/* Test mode: the resolv.conf watched for a name server once the address shows. NULL (the default):
 * none watched, the address alone is connected. */
extern const char *wfs_test_resolv;
/* App thread, test mode: wlan0 got (ip) or lost (NULL) its IPv4 address, as
 * netlink's RTM_NEWADDR / RTM_DELADDR would say. */
void wfs_test_addr(const char *ip);

#endif
