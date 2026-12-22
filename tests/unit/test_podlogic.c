#include "src/app/podlogic.h"
#include "test.h"

#include <limits.h>
#include <stdio.h>
#include <string.h>

#include "src/core/utf8.h"

#define MB (1024ull * 1024ull)
#define SEP_2023 1700000000 /* 2023-11-14 22:13:20 UTC */

/* The last component of a relative path. */
static const char *last_part(const char *rel) {
	const char *s = strrchr(rel, '/');
	return s ? s + 1 : rel;
}

static const char *taken[4];

static bool taken_exists(const char *rel) {
	for (size_t i = 0; i < sizeof taken / sizeof *taken; i++)
		if (taken[i] && strcmp(taken[i], rel) == 0) return true;
	return false;
}

static void test_pod_file_name(void) {
	char out[512];
	CHECK(pod_file_name(out, sizeof out, "My Show", SEP_2023, "Episode 1", "https://x.com/a/ep1.mp3?t=1#f", NULL));
	CHECK(strcmp(out, "Podcasts/My Show/2023-11-14 Episode 1.mp3") == 0);
	/* '/' and the reserved characters; a show of ".." is no folder name */
	CHECK(pod_file_name(out, sizeof out, "..", SEP_2023, "AC/DC: \"Live\" <1>?*|\\", "https://x.com/e.mp3", NULL));
	CHECK(strcmp(out, "Podcasts/_/2023-11-14 AC_DC_ _Live_ _1_____.mp3") == 0);
	CHECK(pod_file_name(out, sizeof out, "../../etc", 0, "../passwd", "https://x.com/e.mp3", NULL));
	CHECK(strcmp(out, "Podcasts/.._.._etc/.._passwd.mp3") == 0); /* no '/' of its own: no way out */
	/* control characters, trailing dots and spaces */
	CHECK(pod_file_name(out, sizeof out, "Show. . .", SEP_2023, "Tab\there\x01 end...", "https://x.com/e.mp3", NULL));
	CHECK(strcmp(out, "Podcasts/Show/2023-11-14 Tab_here_ end.mp3") == 0);
	/* an emoji is kept */
	CHECK(pod_file_name(out, sizeof out, "\xF0\x9F\x8E\x99 Mic", SEP_2023, "Caf\xC3\xA9 \xF0\x9F\x98\x80",
		"https://x.com/e.mp3", NULL));
	CHECK(strcmp(out, "Podcasts/\xF0\x9F\x8E\x99 Mic/2023-11-14 Caf\xC3\xA9 \xF0\x9F\x98\x80.mp3") == 0);
	/* a 300-byte title is cut on a UTF-8 boundary: the file's name is at most 120 bytes, extension included */
	char title[301];
	for (int i = 0; i < 100; i++) memcpy(title + 3 * i, "\xE2\x82\xAC", 3); /* 100 euro signs */
	title[300] = '\0';
	CHECK(pod_file_name(out, sizeof out, "S", SEP_2023, title, "https://x.com/e.mp3", NULL));
	const char *f = last_part(out);
	CHECK(strlen(f) <= POD_NAME_MAX && strlen(f) > POD_NAME_MAX - 3);
	CHECK(utf8_valid((const uint8_t *)f, strlen(f)));
	CHECK(strcmp(f + strlen(f) - 4, ".mp3") == 0 && strncmp(f, "2023-11-14 \xE2\x82\xAC", 14) == 0);
	CHECK((strlen(f) - 4 - 11) % 3 == 0); /* whole euro signs only */
	/* a long show name is cut too */
	char show[300];
	memset(show, 'a', 299);
	show[299] = '\0';
	CHECK(pod_file_name(out, sizeof out, show, 0, "t", "audio/mpeg", NULL));
	CHECK(strncmp(out, "Podcasts/", 9) == 0 && strcspn(out + 9, "/") == POD_NAME_MAX);
	/* a clash gets " (2)", then " (3)" */
	taken[0] = "Podcasts/S/2023-11-14 T.mp3";
	CHECK(pod_file_name(out, sizeof out, "S", SEP_2023, "T", "https://x.com/e.mp3", taken_exists));
	CHECK(strcmp(out, "Podcasts/S/2023-11-14 T (2).mp3") == 0);
	taken[1] = "Podcasts/S/2023-11-14 T (2).mp3";
	CHECK(pod_file_name(out, sizeof out, "S", SEP_2023, "T", "https://x.com/e.mp3", taken_exists));
	CHECK(strcmp(out, "Podcasts/S/2023-11-14 T (3).mp3") == 0);
	taken[0] = taken[1] = NULL;
	/* the extension: the URL's path, else the MIME type, else mp3 */
	CHECK(pod_file_name(out, sizeof out, "S", 0, "T", "https://x.com/ep.M4A?x=y.mp3", NULL));
	CHECK(strcmp(out, "Podcasts/S/T.m4a") == 0);
	CHECK(pod_file_name(out, sizeof out, "S", 0, "T", "http://x.com/v.mp4", NULL));
	CHECK(strcmp(out, "Podcasts/S/T.m4a") == 0);
	CHECK(pod_file_name(out, sizeof out, "S", 0, "T", "https://x.com/download.php?id=4", NULL));
	CHECK(strcmp(out, "Podcasts/S/T.mp3") == 0);
	CHECK(pod_file_name(out, sizeof out, "S", 0, "T", "audio/ogg", NULL));
	CHECK(strcmp(out, "Podcasts/S/T.ogg") == 0);
	CHECK(pod_file_name(out, sizeof out, "S", 0, "T", "audio/x-m4a", NULL));
	CHECK(strcmp(out, "Podcasts/S/T.m4a") == 0);
	CHECK(pod_file_name(out, sizeof out, "S", 0, "T", "application/octet-stream", NULL));
	CHECK(strcmp(out, "Podcasts/S/T.mp3") == 0);
	CHECK(pod_file_name(out, sizeof out, "S", 0, "", NULL, NULL));
	CHECK(strcmp(out, "Podcasts/S/_.mp3") == 0);
	/* too small */
	CHECK(!pod_file_name(out, 16, "S", 0, "T", "audio/mpeg", NULL));
}

static void test_pod_space_ok(void) {
	CHECK(pod_space_ok(600 * MB, 100 * MB));
	CHECK(!pod_space_ok(600 * MB - 1, 100 * MB));
	CHECK(pod_space_ok(500 * MB, 0) == false); /* unknown: 100 MB */
	CHECK(pod_space_ok(600 * MB, 0));
	CHECK(!pod_space_ok(600 * MB - 1, 0));
	CHECK(!pod_space_ok(10 * MB, 20 * MB)); /* more than is free */
	CHECK(pod_space_ok(500 * MB + 1, 1));
}

static void test_pod_download_max(void) {
	CHECK(pod_download_max(0, 600 * MB) == 100 * MB); /* the floor stays free */
	CHECK(pod_download_max(30 * MB, 600 * MB) == 130 * MB); /* the part counts: it is on the card already */
	CHECK(pod_download_max(0, 500 * MB) == 1); /* never 0, which is no limit */
	CHECK(pod_download_max(7, 0) == 7);
	CHECK(pod_download_max(UINT64_MAX, 600 * MB) == UINT64_MAX);
}

static void test_pod_cover_key(void) {
	char a[17], b[17];
	pod_cover_key("https://x.com/a.jpg", a);
	pod_cover_key("https://x.com/b.jpg", b);
	CHECK(strlen(a) == 16 && a[0] == 'S' && strspn(a + 1, "0123456789abcdef") == 15);
	CHECK(strcmp(a, b) != 0);
	pod_cover_key("https://x.com/a.jpg", b);
	CHECK(strcmp(a, b) == 0);
	pod_cover_key("", a);
	CHECK(a[0] == '\0');
	pod_cover_key(NULL, a);
	CHECK(a[0] == '\0');
}

static void test_pod_wifi_back_off(void) {
	CHECK(pod_wifi_back_off(true, true, false, false, false));
	CHECK(!pod_wifi_back_off(false, true, false, false, false)); /* not ours */
	CHECK(!pod_wifi_back_off(true, false, false, false, false)); /* off already */
	CHECK(!pod_wifi_back_off(true, true, true, false, false));   /* Spotify uses it */
	CHECK(!pod_wifi_back_off(true, true, false, true, false));   /* LocalSend uses it */
	CHECK(!pod_wifi_back_off(true, true, false, false, true));   /* a station plays */
}

static void test_pod_wifi_still_ours(void) {
	CHECK(pod_wifi_still_ours(true, true, true, false, false));   /* Spotify uses it: off once it stops */
	CHECK(pod_wifi_still_ours(true, true, false, true, false));   /* LocalSend uses it */
	CHECK(pod_wifi_still_ours(true, true, false, false, true));   /* a station: off once the radio stops */
	CHECK(!pod_wifi_still_ours(true, true, false, false, false)); /* nobody: it went off */
	CHECK(!pod_wifi_still_ours(true, false, true, false, true));  /* off already */
	CHECK(!pod_wifi_still_ours(false, true, true, true, true));   /* never ours */
}

static void test_pod_cover_gone(void) {
	CHECK(pod_cover_gone("http-404"));
	CHECK(pod_cover_gone("http-403"));
	CHECK(pod_cover_gone("http-410"));
	CHECK(!pod_cover_gone("http-408")); /* a timeout: tried again later */
	CHECK(!pod_cover_gone("http-429")); /* rate-limited (an import's many covers at one CDN) */
	CHECK(!pod_cover_gone("http-500"));
	CHECK(!pod_cover_gone("http-4"));
	CHECK(!pod_cover_gone("connect"));
	CHECK(!pod_cover_gone(""));
	CHECK(!pod_cover_gone(NULL));
	CHECK(pod_cover_gone("too-big")); /* over the 2 MB r1net was given: never an image here */
	CHECK(!pod_cover_gone("deadline")); /* a trickle: tried again later */
	CHECK(!pod_cover_gone("stalled"));
}

static bool parse(const char *s, pod_line_t *l) {
	return pod_line_parse(s, strlen(s), l);
}

static void test_pod_line_parse(void) {
	static pod_line_t l;
	/* search */
	CHECK(parse("{\"title\":\"Caf\\u00e9 Talk\",\"author\":\"Jane \\\"JD\\\" Doe\",\"artwork\":\"https://a/c.jpg\","
				"\"feed\":\"https://cafe.example.org/rss\"}", &l));
	CHECK(l.kind == POD_LINE_RESULT && strcmp(l.title, "Caf\xC3\xA9 Talk") == 0);
	CHECK(strcmp(l.author, "Jane \"JD\" Doe") == 0 && strcmp(l.artwork, "https://a/c.jpg") == 0);
	CHECK(strcmp(l.feed, "https://cafe.example.org/rss") == 0);
	/* opml */
	CHECK(parse("{\"feed\":\"https://e.com/a.xml?a=1&b=2\",\"title\":\"Second & Co\"}\n", &l));
	CHECK(l.kind == POD_LINE_RESULT && strcmp(l.feed, "https://e.com/a.xml?a=1&b=2") == 0);
	CHECK(strcmp(l.title, "Second & Co") == 0 && l.author[0] == '\0' && l.artwork[0] == '\0');
	/* feed */
	CHECK(parse("{\"show\":{\"title\":\"Tom & Jerry\xE2\x80\x99s Show\",\"author\":\"Example Media\","
				"\"artwork\":\"https://example.com/cover.jpg\"}}", &l));
	CHECK(l.kind == POD_LINE_SHOW && strcmp(l.title, "Tom & Jerry\xE2\x80\x99s Show") == 0);
	CHECK(strcmp(l.author, "Example Media") == 0 && strcmp(l.artwork, "https://example.com/cover.jpg") == 0);
	CHECK(parse("{\"ep\":{\"guid\":\"ep-1\",\"title\":\"Seconds\\nonly \\ud83d\\ude00\",\"published\":1055217600,"
				"\"duration_ms\":754000,\"url\":\"https://example.com/ep1.mp3\",\"size\":12345678,"
				"\"type\":\"audio/mpeg\"}}", &l));
	CHECK(l.kind == POD_LINE_EP && strcmp(l.guid, "ep-1") == 0);
	CHECK(strcmp(l.title, "Seconds\nonly \xF0\x9F\x98\x80") == 0);
	CHECK(l.published == 1055217600 && l.duration_ms == 754000 && l.size == 12345678);
	CHECK(strcmp(l.url, "https://example.com/ep1.mp3") == 0 && strcmp(l.type, "audio/mpeg") == 0);
	/* get */
	CHECK(parse("{\"progress\":{\"have\":400,\"total\":1000}}", &l));
	CHECK(l.kind == POD_LINE_PROGRESS && l.have == 400 && l.total == 1000);
	CHECK(parse("{\"done\":true,\"size\":1000}", &l));
	CHECK(l.kind == POD_LINE_DONE && l.size == 1000);
	CHECK(parse("{\"done\":true,\"count\":3}", &l));
	CHECK(l.kind == POD_LINE_DONE && l.count == 3);
	/* an error */
	CHECK(parse("{\"error\":\"http-404\",\"detail\":\"Not Found\"}", &l));
	CHECK(l.kind == POD_LINE_ERROR && strcmp(l.error, "http-404") == 0 && strcmp(l.detail, "Not Found") == 0);
	/* unknown keys and values are skipped */
	CHECK(parse(" { \"x\" : [1, {\"a\": null}, \"]\"] , \"done\" : true , \"count\" : 0, \"y\": -1.5e3 } ", &l));
	CHECK(l.kind == POD_LINE_DONE && l.count == 0);
	/* a text longer than its field is cut on a character boundary */
	char big[1400] = "{\"title\":\"";
	size_t n = strlen(big);
	for (int i = 0; i < 300; i++, n += 2) memcpy(big + n, "\xC3\xA9", 2);
	strcpy(big + n, "\",\"feed\":\"f\"}");
	CHECK(parse(big, &l) && l.kind == POD_LINE_RESULT && strlen(l.title) == 510 && utf8_valid((const uint8_t *)l.title, 510));
	/* Last.fm's: a session, a scrobble, each with what it leaves out as 0 or "" */
	CHECK(parse("{\"session\":{\"name\":\"Colm\\u00e1n\",\"key\":\"SK123\"}}", &l) && l.kind == POD_LINE_LF_SESSION);
	CHECK(strcmp(l.lf_name, "Colm\xC3\xA1n") == 0 && strcmp(l.lf_key, "SK123") == 0);
	CHECK(parse("{\"session\":{\"name\":\"Colman\"}}", &l) && l.kind == POD_LINE_LF_SESSION);
	CHECK(strcmp(l.lf_name, "Colman") == 0 && l.lf_key[0] == '\0');
	CHECK(parse("{\"session\":{}}", &l) && l.kind == POD_LINE_LF_SESSION && !l.lf_name[0] && !l.lf_key[0]);
	CHECK(parse("{\"scrobble\":{\"id\":123456789012,\"ignored\":5}}", &l) && l.kind == POD_LINE_LF_SCROBBLE);
	CHECK(l.lf_id == 123456789012 && l.lf_ignored == 5);
	CHECK(parse("{\"scrobble\":{\"id\":7}}", &l) && l.kind == POD_LINE_LF_SCROBBLE && l.lf_id == 7 && l.lf_ignored == 0);
	CHECK(parse("{\"scrobble\":{\"ignored\":3}}", &l) && l.kind == POD_LINE_LF_SCROBBLE && l.lf_id == 0 && l.lf_ignored == 3);
	CHECK(parse("{\"scrobble\":{\"id\":1,\"ignored\":99999999999}}", &l) && l.lf_ignored == INT_MAX); /* never a false 0 */
	CHECK(parse("{\"scrobble\":{\"id\":1,\"ignored\":-1}}", &l) && l.lf_ignored == -1);
	CHECK(parse("{\"session\":{\"name\":\"x\",\"key\":\"k\"},\"error\":\"lastfm\"}", &l) && l.kind == POD_LINE_ERROR);
	/* only under its own object: these name nothing of Last.fm's */
	CHECK(!parse("{\"name\":\"x\",\"key\":\"k\"}", &l));
	CHECK(!parse("{\"session\":\"x\"}", &l));
	CHECK(!parse("{\"scrobble\":3}", &l));
	/* update-check's */
	CHECK(parse("{\"update\":{\"version\":\"0.10.0\",\"size\":48068608,\"sha256\":\"ab12\"}}", &l));
	CHECK(l.kind == POD_LINE_UPDATE && strcmp(l.up_version, "0.10.0") == 0 && l.size == 48068608);
	CHECK(strcmp(l.up_sha256, "ab12") == 0);
	CHECK(!parse("{\"update\":\"0.10.0\"}", &l));
	/* radio-search's: a station; the name is the title, the favicon the artwork */
	CHECK(parse("{\"station\":{\"uuid\":\"u-1\",\"name\":\"Caf\\u00e9 FM\",\"url\":\"http://x/s\",\"codec\":\"MP3\","
				"\"bitrate\":128,\"country\":\"Netherlands\",\"favicon\":\"http://x/f.png\","
				"\"homepage\":\"https://x.example/live\"}}", &l));
	CHECK(l.kind == POD_LINE_STATION && strcmp(l.st_uuid, "u-1") == 0 && strcmp(l.title, "Caf\xC3\xA9 FM") == 0);
	CHECK(strcmp(l.url, "http://x/s") == 0 && strcmp(l.st_codec, "MP3") == 0 && l.st_bitrate == 128);
	CHECK(strcmp(l.st_country, "Netherlands") == 0 && strcmp(l.artwork, "http://x/f.png") == 0);
	CHECK(strcmp(l.st_homepage, "https://x.example/live") == 0);
	CHECK(parse("{\"station\":{\"uuid\":\"u\"}}", &l) && l.kind == POD_LINE_STATION);
	CHECK(!l.title[0] && !l.url[0] && !l.artwork[0] && !l.st_codec[0] && !l.st_country[0] && l.st_bitrate == 0);
	CHECK(!l.st_homepage[0]);
	CHECK(parse("{\"station\":{\"uuid\":\"u\",\"bitrate\":-5}}", &l) && l.st_bitrate == 0);
	CHECK(parse("{\"station\":{\"uuid\":\"u\",\"bitrate\":99999999999}}", &l) && l.st_bitrate == INT_MAX);
	/* texts cut to their buffers on a character boundary */
	{
		static char s[1400];
		char u[200] = "", c[200] = "";
		for (int i = 0; i < 70; i++) strcat(u, "\xC3\xA9"), strcat(c, "\xC3\xA9"); /* 140 bytes */
		snprintf(s, sizeof s, "{\"station\":{\"uuid\":\"%s\",\"name\":\"%s\",\"codec\":\"%s\",\"country\":\"%s\"}}", u, u, c, c);
		CHECK(parse(s, &l) && l.kind == POD_LINE_STATION);
		CHECK(strlen(l.st_uuid) == 38 && utf8_valid((const uint8_t *)l.st_uuid, 38));
		CHECK(strlen(l.st_codec) == 14 && utf8_valid((const uint8_t *)l.st_codec, 14));
		CHECK(strlen(l.st_country) == 62 && utf8_valid((const uint8_t *)l.st_country, 62));
		CHECK(strlen(l.title) == 140); /* the title's buffer is wider */
	}
	/* no uuid, or an empty one: junk */
	CHECK(!parse("{\"station\":{\"name\":\"n\",\"url\":\"u\"}}", &l) && l.kind == POD_LINE_JUNK);
	CHECK(!parse("{\"station\":{\"uuid\":\"\",\"name\":\"n\"}}", &l) && l.kind == POD_LINE_JUNK);
	CHECK(!parse("{\"uuid\":\"u\",\"name\":\"n\"}", &l)); /* only under its own object */
	CHECK(!parse("{\"station\":\"u\"}", &l));
	/* junk */
	CHECK(!parse("", &l) && l.kind == POD_LINE_JUNK);
	CHECK(!parse("r1net: something on the wrong stream", &l));
	CHECK(!parse("{\"title\":\"no feed\"}", &l));
	CHECK(!parse("{\"done\":false}", &l));
	CHECK(!parse("{\"done\":true", &l)); /* cut short */
	CHECK(!parse("{\"title\":\"x\",\"feed\":\"f\"} trailing", &l));
	CHECK(!parse("[1,2]", &l));
	CHECK(!parse("{\"feed\":\"bad \\x escape\"}", &l));
	CHECK(parse("{\"feed\":\"\\ud800 lone\"}", &l) && strcmp(l.feed, "\xEF\xBF\xBD lone") == 0); /* U+FFFD */
	char deep[200] = "{\"a\":";
	for (int i = 0; i < 40; i++) strcat(deep, "[");
	CHECK(!parse(deep, &l));
}

static void test_pod_queue_build(void) {
	pod_qep_t eps[] = { /* newest first, as userdata_episodes gives them */
		{.id = 5, .published = 500, .downloaded = true},
		{.id = 4, .published = 400, .downloaded = false},
		{.id = 3, .published = 300, .downloaded = true, .played = true},
		{.id = 6, .published = 200, .downloaded = true}, /* same date as 2, higher id */
		{.id = 2, .published = 200, .downloaded = true},
		{.id = 1, .published = 100, .downloaded = true, .played = true},
	};
	int64_t q[8];
	CHECK(pod_queue_build(eps, 6, 2, q, 8) == 3 && q[0] == 2 && q[1] == 6 && q[2] == 5);
	CHECK(pod_queue_build(eps, 6, 1, q, 8) == 4 && q[0] == 1 && q[1] == 2 && q[2] == 6 && q[3] == 5); /* X played: queued */
	CHECK(pod_queue_build(eps, 6, 5, q, 8) == 1 && q[0] == 5);    /* the newest: alone */
	CHECK(pod_queue_build(eps, 6, 4, q, 8) == 0);                 /* not downloaded */
	CHECK(pod_queue_build(eps, 6, 9, q, 8) == 0);                 /* not the show's */
	CHECK(pod_queue_build(eps, 6, 2, q, 2) == 2 && q[1] == 6);    /* the cap */
	CHECK(pod_queue_build(eps, 6, 2, q, 0) == 0);
}

void run_podlogic_tests(void) {
	RUN(test_pod_queue_build);
	RUN(test_pod_file_name);
	RUN(test_pod_space_ok);
	RUN(test_pod_download_max);
	RUN(test_pod_cover_key);
	RUN(test_pod_wifi_back_off);
	RUN(test_pod_wifi_still_ours);
	RUN(test_pod_cover_gone);
	RUN(test_pod_line_parse);
}
