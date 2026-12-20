#include "src/app/lsrules.h"
#include "test.h"

#include <stdio.h>
#include <string.h>

#define KB 1024ull
#define MB (1024ull * 1024ull)

static void test_ls_folder_abs(void) {
	char out[256];
	CHECK(ls_folder_abs("/c", "Music/New", out, sizeof out) && strcmp(out, "/c/Music/New") == 0);
	CHECK(ls_folder_abs("/c", "", out, sizeof out) && strcmp(out, "/c") == 0); /* the root */
	CHECK(ls_folder_abs("/c", "LocalSend", out, sizeof out) && strcmp(out, "/c/LocalSend") == 0);
	CHECK(!ls_folder_abs("/c", "../x", out, sizeof out));
	CHECK(!ls_folder_abs("/c", "a/../../x", out, sizeof out));
	CHECK(!ls_folder_abs("/c", "Music/New", out, 8)); /* does not fit */
}

static void test_ls_folder_rel(void) {
	char out[256];
	CHECK(ls_folder_rel("/c", "/c", out, sizeof out) && strcmp(out, "") == 0);
	CHECK(ls_folder_rel("/c", "/c/Music/New", out, sizeof out) && strcmp(out, "Music/New") == 0);
	CHECK(!ls_folder_rel("/c", "/cx/a", out, sizeof out));
	CHECK(!ls_folder_rel("/c", "/d/a", out, sizeof out));
	CHECK(!ls_folder_rel("/c", "/c/../d", out, sizeof out));
}

static void test_ls_fits(void) {
	CHECK(ls_fits(100 * MB, 116 * MB));
	CHECK(!ls_fits(100 * MB, 115 * MB));
}

static void test_ls_wifi_back_off(void) {
	CHECK(ls_wifi_back_off(true, true, false, false, false));
	CHECK(!ls_wifi_back_off(false, true, false, false, false)); /* not ours */
	CHECK(!ls_wifi_back_off(true, true, true, false, false));	/* left for the Wi-Fi page */
	CHECK(!ls_wifi_back_off(true, true, false, true, false));	/* Spotify runs */
	CHECK(!ls_wifi_back_off(true, true, false, false, true));	/* a station plays */
}

/* After a stop that left Wi-Fi on: still ours only at a screen off under the page, Spotify or a station alone keeping
 * it on. */
static void test_ls_wifi_still_ours(void) {
	/* ours, wifi_on, left_to_wifi, spotify_running, radio, page_shown */
	CHECK(ls_wifi_still_ours(true, true, false, true, false, true));	/* the screen off, Spotify runs: kept */
	CHECK(ls_wifi_still_ours(true, true, false, false, true, true));	/* the screen off, a station plays: kept */
	CHECK(!ls_wifi_still_ours(true, true, false, true, false, false)); /* the page left, Spotify runs: decided */
	CHECK(!ls_wifi_still_ours(true, false, false, true, false, true)); /* Wi-Fi went off anyway */
	CHECK(!ls_wifi_still_ours(false, true, false, true, true, true));  /* never ours */
	CHECK(!ls_wifi_still_ours(true, true, false, false, false, true)); /* turned off now: nothing left to own */
	/* The screen off with Spotify on, then the page left after Spotify stopped: Wi-Fi goes off then. */
	bool ours = ls_wifi_still_ours(true, true, false, true, false, true);
	CHECK(!ls_wifi_back_off(ours, true, false, true, false) && ls_wifi_back_off(ours, true, false, false, false));
}

static void test_ls_helper_wanted(void) {
	/* page_shown, screen_on, offer, receiving, connected, card */
	CHECK(ls_helper_wanted(true, true, false, false, true, true));	 /* shown */
	CHECK(ls_helper_wanted(false, true, true, false, true, true));	 /* hidden, an offer */
	CHECK(ls_helper_wanted(false, true, false, true, true, true));	 /* hidden, a transfer */
	CHECK(!ls_helper_wanted(false, true, false, false, true, true)); /* hidden, no session */
	CHECK(!ls_helper_wanted(true, true, false, true, true, false));	 /* no card */
	CHECK(!ls_helper_wanted(true, true, false, true, false, true));	 /* not connected */
	CHECK(!ls_helper_wanted(true, false, false, false, true, true)); /* shown, the screen off, idle: stops */
	CHECK(ls_helper_wanted(true, false, false, true, true, true));	 /* shown, the screen off, a transfer: kept */
	CHECK(ls_helper_wanted(false, false, false, true, true, true));	 /* hidden, the screen off, a transfer: kept */
	CHECK(!ls_helper_wanted(true, false, false, true, false, true)); /* the screen off, a transfer, no network */
	CHECK(!ls_helper_wanted(true, false, true, false, true, true));	 /* shown, the screen off, an offer: stops */
	CHECK(!ls_helper_wanted(false, false, true, false, true, true)); /* hidden, the screen off, an offer: stops */
}

void run_lsend_tests(void) {
	RUN(test_ls_folder_abs);
	RUN(test_ls_folder_rel);
	RUN(test_ls_fits);
	RUN(test_ls_wifi_back_off);
	RUN(test_ls_wifi_still_ours);
	RUN(test_ls_helper_wanted);
}
