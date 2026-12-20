#include "src/device/wpactrl.h"
#include "src/device/wpajoin.h"
#include "tests/unit/test.h"

#include <string.h>

static void test_wpa_scan_results(void) {
	const char *r = "bssid / frequency / signal level / flags / ssid\n"
		"02:00:00:00:00:c1\t2452\t-48\t[WPA2-PSK-CCMP][ESS]\tHomeNet_A1B2_2G\n"
		"aa:aa:aa:aa:aa:01\t2412\t-80\t[WPA2-PSK-CCMP][ESS]\tHomeNet_A1B2_2G\n"
		"aa:aa:aa:aa:aa:02\t2437\t-70\t[ESS]\tCafe Guest\n"
		"aa:aa:aa:aa:aa:03\t2437\t-65\t[WPA2-EAP-CCMP][ESS]\tUni\n"
		"aa:aa:aa:aa:aa:04\t2437\t-55\t[WPA2-SAE-CCMP][ESS]\tNew\n"
		"aa:aa:aa:aa:aa:05\t2437\t-56\t[WPA2-PSK+SAE-CCMP][ESS]\tMixed\n"
		"aa:aa:aa:aa:aa:06\t2437\t-50\t[WEP][ESS]\tOld\n"
		"aa:aa:aa:aa:aa:07\t2437\t-40\t[WPA2-PSK-CCMP][ESS]\t\n";
	wpa_bss_t b[16], l[16];
	/* OWE (Enhanced Open) is encrypted with no password: unsupported; the open half of a transition pair is open. */
	CHECK(wpa_security("[WPA2-OWE-CCMP][ESS]") == WPA_SEC_UNSUPPORTED);
	CHECK(wpa_security("[RSN-OWE-CCMP][OWE-TRANS-OPEN][ESS]") == WPA_SEC_UNSUPPORTED);
	CHECK(wpa_security("[OWE-TRANS][ESS]") == WPA_SEC_OPEN && wpa_security("[ESS]") == WPA_SEC_OPEN);
	size_t n = wpa_parse_scan_results(r, b, 16);
	CHECK(n == 8);
	CHECK(b[0].freq == 2452 && b[0].level == -48 && b[0].sec == WPA_SEC_PSK);
	CHECK(b[2].sec == WPA_SEC_OPEN && b[3].sec == WPA_SEC_UNSUPPORTED && b[4].sec == WPA_SEC_UNSUPPORTED);
	CHECK(b[5].sec == WPA_SEC_PSK && b[6].sec == WPA_SEC_UNSUPPORTED);
	size_t m = wpa_scan_list(b, n, "Old", l, 20);
	CHECK(m == 5); /* one TP-Link (the -48), no hidden, no "Old" */
	CHECK(strcmp(l[0].ssid, "HomeNet_A1B2_2G") == 0 && strcmp(l[1].ssid, "New") == 0 && strcmp(l[2].ssid, "Mixed") == 0);
	CHECK(l[0].level == -48 && strcmp(l[3].ssid, "Uni") == 0 && strcmp(l[4].ssid, "Cafe Guest") == 0);
	CHECK(wpa_scan_list(b, n, NULL, l, 2) == 2);
	/* The strongest are kept past the cap, wherever they sit in the scan. */
	CHECK(strcmp(l[0].ssid, "HomeNet_A1B2_2G") == 0 && strcmp(l[1].ssid, "Old") == 0); /* Old is -50, row 7 of 8 */
	CHECK(wpa_scan_list(b, n, "Old", l, 2) == 2 && strcmp(l[0].ssid, "HomeNet_A1B2_2G") == 0 && strcmp(l[1].ssid, "New") == 0);
}
static void test_wpa_ssid_escapes(void) {
	char s[33];
	CHECK(wpa_unescape_ssid("Caf\\xc3\\xa9 \\\"Q\\\" \\\\", s, sizeof s) && strcmp(s, "Caf\xc3\xa9 \"Q\" \\") == 0);
	CHECK(!wpa_unescape_ssid("a\\x00b", s, sizeof s));
	CHECK(wpa_unescape_ssid("\\xf0\\x9f\\x8e\\xb5", s, sizeof s) && strcmp(s, "\xf0\x9f\x8e\xb5") == 0);
}
static void test_wpa_hex_roundtrip(void) {
	char h[65], out[96];
	wpa_hex("A \"b\"\\", h, sizeof h);
	CHECK(strcmp(h, "4120226222" "5c") == 0);
	CHECK(wpa_req_set_ssid(out, sizeof out, 3, "TP") > 0 && strcmp(out, "SET_NETWORK 3 ssid 5450") == 0);
	char big[33]; memset(big, 'x', 32); big[32] = 0;
	CHECK(wpa_req_set_ssid(out, sizeof out, 0, big) > 0); /* 32 bytes: 64 hex digits fit */
}
static void test_wpa_req_psk_quotes(void) {
	char out[96];
	CHECK(wpa_req_set_psk(out, sizeof out, 1, "a \"q\" b\\c") > 0 && strcmp(out, "SET_NETWORK 1 psk \"a \"q\" b\\c\"") == 0);
	CHECK(wpa_req_set_psk(out, sizeof out, 1, "short") == -1);
	CHECK(!wpa_psk_valid("1234567") && wpa_psk_valid("12345678") && !wpa_psk_valid("tab\there!"));
}
static void test_wpa_status_and_networks(void) {
	wpa_status_t st;
	CHECK(wpa_parse_status("bssid=02:00:00:00:00:c1\nfreq=2452\nssid=HomeNet_A1B2_2G\nid=0\nmode=station\n"
		"wpa_state=COMPLETED\nip_address=192.168.0.5\n", &st));
	CHECK(strcmp(st.state, "COMPLETED") == 0 && st.id == 0 && strcmp(st.ip, "192.168.0.5") == 0);
	CHECK(wpa_parse_status("wpa_state=SCANNING\n", &st) && st.id == -1 && st.ip[0] == 0 && st.ssid[0] == 0);
	wpa_network_t nw[4];
	size_t n = wpa_parse_list_networks("network id / ssid / bssid / flags\n0\tHome\tany\t[CURRENT]\n1\tWork\tany\t[DISABLED]\n", nw, 4);
	CHECK(n == 2 && nw[0].current && !nw[0].disabled && nw[1].disabled && strcmp(nw[1].ssid, "Work") == 0);
}
static void test_wpa_events(void) {
	wpa_evt_t e = wpa_parse_event("<3>CTRL-EVENT-CONNECTED - Connection to 02:00:00:00:00:c1 completed [id=2 id_str=]");
	CHECK(e.type == WPA_EVT_CONNECTED && e.id == 2);
	e = wpa_parse_event("<3>CTRL-EVENT-DISCONNECTED bssid=02:00:00:00:00:c1 reason=3 locally_generated=1");
	CHECK(e.type == WPA_EVT_DISCONNECTED && e.reason == 3);
	CHECK(wpa_parse_event("<3>CTRL-EVENT-SCAN-RESULTS ").type == WPA_EVT_SCAN_RESULTS);
	e = wpa_parse_event("<3>CTRL-EVENT-SSID-TEMP-DISABLED id=1 ssid=\"Guest\" auth_failures=1 duration=10 reason=WRONG_KEY");
	CHECK(e.type == WPA_EVT_WRONG_KEY && e.id == 1 && strcmp(e.ssid, "Guest") == 0);
	e = wpa_parse_event("<3>CTRL-EVENT-SSID-TEMP-DISABLED id=1 ssid=\"Guest\" auth_failures=2 duration=20 reason=CONN_FAILED");
	CHECK(e.type == WPA_EVT_TEMP_DISABLED);
	/* An SSID cannot spoof the reason: only the last reason= counts. */
	e = wpa_parse_event("<3>CTRL-EVENT-SSID-TEMP-DISABLED id=4 ssid=\"x reason=WRONG_KEY\" auth_failures=1 duration=10 "
						"reason=CONN_FAILED");
	CHECK(e.type == WPA_EVT_TEMP_DISABLED && e.id == 4 && strcmp(e.ssid, "x reason=WRONG_KEY") == 0);
	e = wpa_parse_event("<3>CTRL-EVENT-SSID-TEMP-DISABLED id=4 ssid=\"reason=CONN_FAILED\" auth_failures=1 duration=10 "
						"reason=WRONG_KEY");
	CHECK(e.type == WPA_EVT_WRONG_KEY && strcmp(e.ssid, "reason=CONN_FAILED") == 0);
	e = wpa_parse_event("<3>CTRL-EVENT-SSID-TEMP-DISABLED id=4 ssid=\"a\" auth_failures=1 duration=10 reason=WRONG_KEYS");
	CHECK(e.type == WPA_EVT_TEMP_DISABLED);
	CHECK(wpa_parse_event("<3>CTRL-EVENT-NETWORK-NOT-FOUND").type == WPA_EVT_NOT_FOUND);
	CHECK(wpa_parse_event("<3>CTRL-EVENT-TERMINATING").type == WPA_EVT_TERMINATING);
	CHECK(wpa_parse_event("<3>Trying to associate with 3c:52").type == WPA_EVT_NONE);
	CHECK(wpa_arcs(-60) == 3 && wpa_arcs(-61) == 2 && wpa_arcs(-72) == 2 && wpa_arcs(-73) == 1);
}
static void test_wpajoin_new_ok(void) {
	wpajoin_t j; wj_init(&j);
	CHECK(wj_feed(&j, WJ_EV_START, 4, true, 0) == 0);
	CHECK(wj_feed(&j, WJ_EV_CONNECTED, 4, false, 3000) == 0);      /* waits for the address */
	CHECK(wj_feed(&j, WJ_EV_ADDRESSED, 0, false, 5000) == (WJ_ACT_ENABLE_ALL | WJ_ACT_SAVE | WJ_DONE_OK));
	CHECK(j.phase == WJ_IDLE);
}
static void test_wpajoin_saved_ok(void) {
	wpajoin_t j; wj_init(&j);
	wj_feed(&j, WJ_EV_START, 1, false, 0);
	wj_feed(&j, WJ_EV_CONNECTED, 1, false, 100);
	CHECK(wj_feed(&j, WJ_EV_ADDRESSED, 0, false, 200) == (WJ_ACT_ENABLE_ALL | WJ_DONE_OK)); /* nothing new to save */
}
static void test_wpajoin_wrong_key(void) {
	wpajoin_t j; wj_init(&j);
	wj_feed(&j, WJ_EV_START, 4, true, 0);
	CHECK(wj_feed(&j, WJ_EV_WRONG_KEY, 9, false, 100) == 0);       /* another network's: ignored */
	CHECK(wj_feed(&j, WJ_EV_WRONG_KEY, 4, false, 4000) == (WJ_ACT_REMOVE | WJ_ACT_ENABLE_ALL | WJ_DONE_WRONG_KEY));
}
static void test_wpajoin_timeout(void) {
	wpajoin_t j; wj_init(&j);
	wj_feed(&j, WJ_EV_START, 4, true, 1000);
	CHECK(wj_feed(&j, WJ_EV_TICK, 0, false, 20999) == 0);
	CHECK(wj_feed(&j, WJ_EV_TICK, 0, false, 21000) == (WJ_ACT_REMOVE | WJ_ACT_ENABLE_ALL | WJ_DONE_TIMEOUT));
	wj_init(&j);
	wj_feed(&j, WJ_EV_START, 1, false, 0);                         /* a saved one is never removed */
	CHECK(wj_feed(&j, WJ_EV_TICK, 0, false, 20000) == (WJ_ACT_ENABLE_ALL | WJ_DONE_TIMEOUT));
}
static void test_wpajoin_cancel(void) {
	wpajoin_t j; wj_init(&j);
	wj_feed(&j, WJ_EV_START, 4, true, 0);
	CHECK(wj_feed(&j, WJ_EV_CANCEL, 0, false, 10) == (WJ_ACT_REMOVE | WJ_ACT_ENABLE_ALL | WJ_DONE_CANCELLED));
	CHECK(wj_feed(&j, WJ_EV_ADDRESSED, 0, false, 20) == 0);         /* idle: late events do nothing */
	CHECK(wj_feed(&j, WJ_EV_CANCEL, 0, false, 30) == 0);
}

/* Edges beyond the spec's cases: escapes, bounds, malformed and empty input. */
static void test_wpa_edges(void) {
	char s[33], h[65], out[96];
	CHECK(wpa_unescape_ssid("a\\eb\\nc\\rd\\te", s, sizeof s) && strcmp(s, "a\033b\nc\rd\te") == 0);
	CHECK(wpa_unescape_ssid("", s, sizeof s) && s[0] == 0);
	CHECK(!wpa_unescape_ssid("a\\x4", s, sizeof s));          /* truncated escape */
	CHECK(!wpa_unescape_ssid("a\\xzz", s, sizeof s));
	CHECK(!wpa_unescape_ssid("abc", s, 3));                   /* needs 4 with the NUL */
	CHECK(wpa_unescape_ssid("abc", s, 4) && strcmp(s, "abc") == 0);
	/* 32 bytes fit, 33 do not */
	char b32[33], b33[34];
	memset(b32, 'y', 32); b32[32] = 0;
	memset(b33, 'y', 33); b33[33] = 0;
	CHECK(wpa_unescape_ssid(b32, s, sizeof s));
	CHECK(!wpa_unescape_ssid(b33, s, sizeof s));
	wpa_hex("TP", h, 4);                                      /* too small: truncated, terminated */
	CHECK(strcmp(h, "54") == 0);
	CHECK(wpa_req_set_ssid(out, 10, 3, "TP") == -1);
	CHECK(wpa_req_set_psk(out, 10, 1, "12345678") == -1);
	CHECK(wpa_req_set_psk(out, sizeof out, 1, "12345678") > 0);
	wpa_bss_t b[4];
	CHECK(wpa_parse_scan_results("", b, 4) == 0);
	CHECK(wpa_parse_scan_results("bssid / frequency / signal level / flags / ssid\n", b, 4) == 0);
	CHECK(wpa_parse_scan_results("bad line\nx\ty\n", b, 4) == 0);
	CHECK(wpa_parse_scan_results("h\n"
		"aa:aa:aa:aa:aa:01\t2412\t-80\t[ESS]\ta\\x00b\n"
		"aa:aa:aa:aa:aa:02\t2412\t-80\t[ESS]\tok\n", b, 4) == 1);
	CHECK(strcmp(b[0].ssid, "ok") == 0);
	CHECK(wpa_parse_scan_results("h\n"
		"aa:aa:aa:aa:aa:01\t2412\t-80\t[ESS]\ta\n"
		"aa:aa:aa:aa:aa:02\t2412\t-80\t[ESS]\tb\n", b, 1) == 1);
	CHECK(wpa_parse_scan_results("h\naa:aa:aa:aa:aa:01\t2412\t-80\t[ESS]\tCaf\\xc3\\xa9", b, 4) == 1); /* no final newline */
	CHECK(strcmp(b[0].ssid, "Caf\xc3\xa9") == 0);
	wpa_status_t st;
	CHECK(!wpa_parse_status("", &st));
	CHECK(!wpa_parse_status("FAIL\n", &st));
	wpa_network_t nw[2];
	CHECK(wpa_parse_list_networks("", nw, 2) == 0);
	CHECK(wpa_parse_list_networks("network id / ssid / bssid / flags\n0\tA\tany\t\n1\tB\tany\t\n2\tC\tany\t\n", nw, 2) == 2);
	CHECK(!nw[0].current && !nw[0].disabled);
	CHECK(wpa_parse_event("").type == WPA_EVT_NONE);
	CHECK(wpa_parse_event("CTRL-EVENT-TERMINATING").type == WPA_EVT_TERMINATING); /* no <n> prefix */
	CHECK(wpa_security("[WPA-PSK-TKIP][ESS]") == WPA_SEC_PSK);
	CHECK(wpa_security("[WPA2-PSK-CCMP][WPA2-EAP-CCMP]") == WPA_SEC_UNSUPPORTED);
	CHECK(wpa_security("[WPA2-SAE-CCMP]") == WPA_SEC_UNSUPPORTED);
	CHECK(wpa_security("[ESS]") == WPA_SEC_OPEN && wpa_security("") == WPA_SEC_OPEN);
	CHECK(!wpa_psk_valid("") && !wpa_psk_valid(NULL));
	char p63[64], p64[65];
	memset(p63, 'p', 63); p63[63] = 0;
	memset(p64, 'p', 64); p64[64] = 0;
	CHECK(wpa_psk_valid(p63) && !wpa_psk_valid(p64));
}
static void test_wpajoin_misc(void) {
	wpajoin_t j; wj_init(&j);
	CHECK(wj_feed(&j, WJ_EV_TICK, 0, false, 99999) == 0);          /* idle ticks do nothing */
	wj_feed(&j, WJ_EV_START, 2, false, 0);
	CHECK(wj_feed(&j, WJ_EV_ADDRESSED, 0, false, 10) == (WJ_ACT_ENABLE_ALL | WJ_DONE_OK)); /* addressed w/o event: ok */
	wj_feed(&j, WJ_EV_START, 5, true, 0);
	CHECK(wj_feed(&j, WJ_EV_CONNECTED, 9, false, 100) == 0);       /* another network's connect: ignored */
	CHECK(wj_feed(&j, WJ_EV_CANCEL, 0, false, 200) == (WJ_ACT_REMOVE | WJ_ACT_ENABLE_ALL | WJ_DONE_CANCELLED));
	wj_feed(&j, WJ_EV_START, 1, false, 0);                         /* saved: cancel never removes */
	CHECK(wj_feed(&j, WJ_EV_CANCEL, 0, false, 5) == (WJ_ACT_ENABLE_ALL | WJ_DONE_CANCELLED));
}

void run_wpactrl_tests(void) {
	RUN(test_wpa_scan_results);
	RUN(test_wpa_ssid_escapes);
	RUN(test_wpa_hex_roundtrip);
	RUN(test_wpa_req_psk_quotes);
	RUN(test_wpa_status_and_networks);
	RUN(test_wpa_events);
	RUN(test_wpa_edges);
	RUN(test_wpajoin_new_ok);
	RUN(test_wpajoin_saved_ok);
	RUN(test_wpajoin_wrong_key);
	RUN(test_wpajoin_timeout);
	RUN(test_wpajoin_cancel);
	RUN(test_wpajoin_misc);
}
