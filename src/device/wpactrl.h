#ifndef R1_DEVICE_WPACTRL_H
#define R1_DEVICE_WPACTRL_H

#include <stdbool.h>
#include <stddef.h>

/* wpa_supplicant's control-socket protocol as text (spec 4.1): builds the
 * requests that carry user text and parses replies and unsolicited events.
 * Pure: no I/O. An SSID is held as its raw bytes (never containing NUL) and
 * sent hex-encoded, so any SSID round-trips. */

#define WPA_SSID_MAX 32

typedef enum { WPA_SEC_OPEN, WPA_SEC_PSK, WPA_SEC_UNSUPPORTED } wpa_security_t;
typedef struct {
	char bssid[18];
	int freq, level;
	wpa_security_t sec;
	char ssid[WPA_SSID_MAX + 1];
} wpa_bss_t;
typedef struct {
	char state[24];
	char ssid[WPA_SSID_MAX + 1];
	int id;      /* -1 when absent */
	char ip[16]; /* "" when absent */
} wpa_status_t;
typedef struct {
	int id;
	char ssid[WPA_SSID_MAX + 1];
	bool current, disabled;
} wpa_network_t;
typedef enum {
	WPA_EVT_NONE,
	WPA_EVT_CONNECTED,
	WPA_EVT_DISCONNECTED,
	WPA_EVT_SCAN_RESULTS,
	WPA_EVT_WRONG_KEY,
	WPA_EVT_TEMP_DISABLED,
	WPA_EVT_NOT_FOUND,
	WPA_EVT_TERMINATING
} wpa_evt_type_t;
typedef struct {
	wpa_evt_type_t type;
	int id;     /* -1 when the event names none */
	int reason; /* DISCONNECTED's reason code, else 0 */
	char ssid[WPA_SSID_MAX + 1];
} wpa_evt_t;

/* Decodes wpa_supplicant's escaped SSID text (\xNN \\ \" \e \n \r \t) into bytes; false for a NUL byte, a bad escape, or no room (cap includes the NUL). */
bool wpa_unescape_ssid(const char *in, char *out, size_t cap);
/* Writes bytes as lowercase hex ("TP" -> "5450"), truncated to whole pairs that fit, always terminated. */
void wpa_hex(const char *bytes, char *out, size_t cap);
/* Parses a SCAN_RESULTS reply (first line is the header); rows with an unusable SSID are skipped; returns the rows stored. */
size_t wpa_parse_scan_results(const char *reply, wpa_bss_t *out, size_t cap);
/* The list to show: strongest row per SSID, no hidden (empty) SSID, not the excluded one, strongest first, at most cap (callers pass 20). */
size_t wpa_scan_list(const wpa_bss_t *in, size_t n, const char *exclude, wpa_bss_t *out, size_t cap);
/* Parses a STATUS reply; false when it has no wpa_state. */
bool wpa_parse_status(const char *reply, wpa_status_t *out);
/* Parses a LIST_NETWORKS reply (first line is the header); returns the rows stored. */
size_t wpa_parse_list_networks(const char *reply, wpa_network_t *out, size_t cap);
/* Classifies one unsolicited message as received ("<3>CTRL-EVENT-..."); WPA_EVT_NONE for anything else. */
wpa_evt_t wpa_parse_event(const char *msg);
/* Security from a scan row's flags: EAP unsupported, PSK ok, SAE only, WEP or OWE unsupported, else open. */
wpa_security_t wpa_security(const char *flags);
/* Signal strength as 1..3 arcs: >= -60 dBm 3, >= -72 2, else 1. */
int wpa_arcs(int level_dbm);
/* True for a WPA passphrase: 8 to 63 bytes, each printable ASCII (0x20-0x7e). */
bool wpa_psk_valid(const char *pass);
/* Writes "SET_NETWORK <id> ssid <hex>"; returns its length, or -1 if the SSID is over 32 bytes or it does not fit. */
int wpa_req_set_ssid(char *out, size_t cap, int id, const char *ssid);
/* Writes "SET_NETWORK <id> psk \"<pass>\""; returns its length, or -1 if the passphrase is invalid or it does not fit. */
int wpa_req_set_psk(char *out, size_t cap, int id, const char *pass);

#endif
