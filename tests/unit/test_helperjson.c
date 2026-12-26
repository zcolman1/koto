/* The corners of the JSON lines the network helpers write (radiologic.h, podlogic.h), and the texts made from what they
 * say; the usual lines are test_radiologic.c's and test_podlogic.c's. */
#include "src/app/lastfmlogic.h"
#include "src/app/podlogic.h"
#include "src/app/radiologic.h"
#include "test.h"

#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define FFFD "\xEF\xBF\xBD"
#define DOT " \xC2\xB7 "

/* A JSON string's inside and the text it stands for; NULL: not JSON. */
static const struct {
	const char *json, *text;
} strings[] = {
	{"a\\\\b\\/c", "a\\b/c"},
	{"a\\tb\\nc\\rd", "a\tb\nc\rd"},
	{"\\u00E9\\u00e9", "\xC3\xA9\xC3\xA9"},
	{"\\u20AC", "\xE2\x82\xAC"},
	{"\\u65e5\\u672C", "\xE6\x97\xA5\xE6\x9C\xAC"},
	{"\\uD83C\\uDFB5", "\xF0\x9F\x8E\xB5"},
	/* half a pair: one replacement, and what follows is kept */
	{"\\ud83cx", FFFD "x"},
	{"\\udfb5x", FFFD "x"},
	{"\\ud83c\\n!", FFFD "\n!"},
	{"\\ud83c", FFFD},
	/* bytes that are not UTF-8 */
	{"a\xFF" "b", "a" FFFD "b"},
	{"a\xC3", "a" FFFD},
	{"\\x41", NULL},
	{"\\u12g4", NULL},
	{"\\u12", NULL},
	{"a\nb", NULL},
	{"a\\", NULL},
};

static void test_helper_strings(void) {
	static radio_line_t r;
	static pod_line_t p;
	for (size_t i = 0; i < sizeof strings / sizeof strings[0]; i++) {
		char line[128];
		snprintf(line, sizeof line, "{\"title\":\"%s\"}", strings[i].json);
		bool ok = radio_parse_line(line, strlen(line), &r);
		CHECK(ok == (strings[i].text != NULL));
		CHECK(strcmp(r.title, strings[i].text ? strings[i].text : "") == 0);
		snprintf(line, sizeof line, "{\"feed\":\"f\",\"title\":\"%s\"}", strings[i].json);
		ok = pod_line_parse(line, strlen(line), &p);
		CHECK(ok == (strings[i].text != NULL));
		if (ok) CHECK(p.kind == POD_LINE_RESULT && strcmp(p.title, strings[i].text) == 0);
		else CHECK(p.kind == POD_LINE_JUNK);
	}
}

/* A line cut anywhere (a helper killed while it wrote) is junk, never half a line. */
static void test_helper_cut_lines(void) {
	static radio_line_t r;
	static pod_line_t p;
	const char *radio = "{\"format\":\"mp3\",\"bitrate\":1.5e+2,\"live\":true,\"title\":\"\\ud83c\\udfb5\"}";
	for (size_t n = 0; n < strlen(radio); n++) {
		CHECK(!radio_parse_line(radio, n, &r));
		CHECK(r.kind == RADIO_LINE_JUNK && !r.format[0] && !r.title[0] && r.bitrate == 0);
	}
	CHECK(radio_parse_line(radio, strlen(radio), &r));
	const char *ep = "{\"ep\":{\"guid\":\"g\",\"title\":\"T\",\"published\":-5,\"url\":\"u\",\"size\":10,\"x\":[1,{\"y\":null}]}}";
	for (size_t n = 0; n < strlen(ep); n++) CHECK(!pod_line_parse(ep, n, &p) && p.kind == POD_LINE_JUNK);
	CHECK(pod_line_parse(ep, strlen(ep), &p) && p.kind == POD_LINE_EP && p.published == -5 && p.size == 10);
}

static int bitrate(const char *number) {
	static radio_line_t r;
	char line[96];
	snprintf(line, sizeof line, "{\"format\":\"mp3\",\"bitrate\":%s}", number);
	return radio_parse_line(line, strlen(line), &r) ? r.bitrate : -1;
}

static void test_radio_numbers(void) {
	CHECK(bitrate("128") == 128);
	CHECK(bitrate("127.9") == 127);
	CHECK(bitrate("-64") == 0);
	CHECK(bitrate("2147483647") == INT_MAX);
	CHECK(bitrate("2147483648") == INT_MAX);
	CHECK(bitrate("99999999999999999999999") == INT_MAX);
	CHECK(bitrate("-") == -1);
	CHECK(bitrate("1x") == -1);
}

static uint64_t done_size(const char *number) {
	static pod_line_t p;
	char line[96];
	snprintf(line, sizeof line, "{\"done\":true,\"size\":%s}", number);
	return pod_line_parse(line, strlen(line), &p) ? p.size : UINT64_MAX;
}

static void test_pod_numbers(void) {
	CHECK(done_size("5000000000") == 5000000000u); /* past 32 bits */
	CHECK(done_size("12.75") == 12);
	CHECK(done_size("-1") == 0);
	CHECK(done_size("9223372036854775807") == INT64_MAX);
	CHECK(done_size("99999999999999999999999") == INT64_MAX);
}

static bool station_is(const char *country, const char *codec, int kbps, const char *want) {
	char out[96];
	radio_station_line(country, codec, kbps, out, sizeof out);
	return strcmp(out, want) == 0;
}

static void test_radio_station_line(void) {
	CHECK(station_is("Netherlands", "MP3", 128, "Netherlands" DOT "MP3 128 kbps"));
	CHECK(station_is("", "mp3", 128, "MP3 128 kbps"));
	CHECK(station_is("Netherlands", "AAC+", 0, "Netherlands" DOT "AAC"));
	CHECK(station_is("Netherlands", "", 64, "Netherlands" DOT "64 kbps"));
	CHECK(station_is("Netherlands", NULL, 0, "Netherlands"));
	CHECK(station_is(NULL, "OGG", -1, "Vorbis"));
	CHECK(station_is(NULL, "opus", 96, "Opus 96 kbps"));
	CHECK(station_is(NULL, "FLAC", 0, "FLAC")); /* one not known by name, as the directory has it */
	CHECK(station_is(NULL, NULL, 0, ""));
}

static bool badge_is(const char *format, const char *codec, int kbps, const char *want) {
	char out[32];
	radio_badge(format, codec, kbps, out, sizeof out);
	return strcmp(out, want) == 0;
}

static void test_radio_badge(void) {
	CHECK(badge_is("mp3", NULL, 128, "MP3 128 kbps"));
	CHECK(badge_is("aac", "MP3", 0, "AAC")); /* what plays, not what the directory said */
	CHECK(badge_is("ogg", "OPUS", 96, "Opus 96 kbps"));
	CHECK(badge_is("ogg", NULL, 96, "Vorbis 96 kbps"));
	CHECK(badge_is(NULL, "MP3", 128, "") && badge_is("hls", "MP3", 128, ""));
}

/* Three waits, each longer, then it gives up. */
static void test_radio_retry_wait(void) {
	CHECK(radio_retry_wait_ms(1) == 2000 && radio_retry_wait_ms(2) == 5000 && radio_retry_wait_ms(3) == 10000);
	CHECK(radio_retry_wait_ms(4) == -1 && radio_retry_wait_ms(INT_MAX) == -1);
}

static void test_pod_import_text(void) {
	char out[64];
	pod_import_text(1, 0, out, sizeof out);
	CHECK(strcmp(out, "Subscribed to 1 show") == 0);
	pod_import_text(3, 2, out, sizeof out);
	CHECK(strcmp(out, "Subscribed to 3 shows, 2 failed") == 0);
	pod_import_text(0, 1, out, sizeof out);
	CHECK(strcmp(out, "Subscribed to 0 shows, 1 failed") == 0);
	pod_import_text(3, 2, out, 10);
	CHECK(strcmp(out, "Subscribe") == 0);
}

static void test_lf_signin_message(void) {
	CHECK(strcmp(lf_signin_message("lastfm", "4: Authentication Failed"), "Wrong username or password") == 0);
	/* only the service's own code 4 blames the password */
	CHECK(strcmp(lf_signin_message("lastfm", "40: x"), "Couldn't reach Last.fm") == 0);
	CHECK(strcmp(lf_signin_message("lastfm", "4 x"), "Couldn't reach Last.fm") == 0);
	CHECK(strcmp(lf_signin_message("lastfm", NULL), "Couldn't reach Last.fm") == 0);
	CHECK(strcmp(lf_signin_message("http", "4: x"), "Couldn't reach Last.fm") == 0);
	CHECK(strcmp(lf_signin_message(NULL, NULL), "Couldn't reach Last.fm") == 0);
	CHECK(strcmp(lf_signin_message("network", ""), "No Wi-Fi") == 0);
}

void run_helperjson_tests(void) {
	RUN(test_helper_strings);
	RUN(test_helper_cut_lines);
	RUN(test_radio_numbers);
	RUN(test_pod_numbers);
	RUN(test_radio_station_line);
	RUN(test_radio_badge);
	RUN(test_radio_retry_wait);
	RUN(test_pod_import_text);
	RUN(test_lf_signin_message);
}
