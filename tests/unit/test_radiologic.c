#include "src/app/radiologic.h"
#include "test.h"

#include <string.h>

static bool parse(const char *s, radio_line_t *l) {
	return radio_parse_line(s, strlen(s), l);
}

static void test_radio_parse_line(void) {
	static radio_line_t l;
	CHECK(parse("{\"format\":\"aac\",\"bitrate\":64}", &l) && l.kind == RADIO_LINE_FORMAT);
	CHECK(strcmp(l.format, "aac") == 0 && l.bitrate == 64);
	CHECK(parse("{\"format\":\"ogg\",\"bitrate\":0}", &l) && strcmp(l.format, "ogg") == 0 && l.bitrate == 0);
	CHECK(parse(" { \"bitrate\" : 128 , \"format\" : \"mp3\" } ", &l) && l.kind == RADIO_LINE_FORMAT && l.bitrate == 128);
	CHECK(parse("{\"format\":\"mp3\"}", &l) && l.bitrate == 0);
	CHECK(parse("{\"title\":\"A \\\"B\\\"\"}", &l) && l.kind == RADIO_LINE_TITLE && strcmp(l.title, "A \"B\"") == 0);
	CHECK(parse("{\"title\":\"\"}", &l) && l.kind == RADIO_LINE_TITLE && l.title[0] == '\0');
	CHECK(parse("{\"title\":\"Caf\\u00e9 \\ud83c\\udfb5\"}", &l) && strcmp(l.title, "Caf\xC3\xA9 \xF0\x9F\x8E\xB5") == 0);
	CHECK(parse("{\"title\":\"Caf\xC3\xA9\"}", &l) && strcmp(l.title, "Caf\xC3\xA9") == 0);
	CHECK(parse("{\"error\":\"network\",\"detail\":\"x\"}", &l) && l.kind == RADIO_LINE_ERROR);
	CHECK(strcmp(l.error, "network") == 0 && strcmp(l.detail, "x") == 0);
	CHECK(parse("{\"error\":\"format\"}", &l) && l.kind == RADIO_LINE_ERROR && l.detail[0] == '\0');
	CHECK(parse("{\"title\":\"x\",\"other\":[1]}", &l) == false); /* nothing nested */
	CHECK(parse("{\"title\":\"x\",\"live\":true,\"n\":null}", &l) && l.kind == RADIO_LINE_TITLE);
	/* a long text is cut on a character boundary to fit */
	char big[800] = "{\"title\":\"";
	size_t n = strlen(big);
	for (int i = 0; i < 300; i++, n += 2) memcpy(big + n, "\xC3\xA9", 2);
	strcpy(big + n, "\"}");
	CHECK(parse(big, &l) && l.kind == RADIO_LINE_TITLE && strlen(l.title) == 254);
	/* junk */
	CHECK(!parse("", &l) && l.kind == RADIO_LINE_JUNK);
	CHECK(!parse("{}", &l));
	CHECK(!parse("{\"bitrate\":64}", &l)); /* no format */
	CHECK(!parse("not json", &l));
	CHECK(!parse("[1,2]", &l));
	CHECK(!parse("{\"title\":\"x\"", &l)); /* cut short */
	CHECK(!parse("{\"title\":\"x\"} trailing", &l));
	CHECK(!parse("{\"title\":\"bad \\x escape\"}", &l));
	CHECK(!radio_parse_line(NULL, 0, &l));
}

static void test_radio_prebuffer_bytes(void) {
	CHECK(radio_prebuffer_bytes(128) == 48000);
	CHECK(radio_prebuffer_bytes(64) == 24000);
	CHECK(radio_prebuffer_bytes(0) == 49152);
	CHECK(radio_prebuffer_bytes(-5) == 49152);
	CHECK(radio_prebuffer_bytes(320) == 120000);
	CHECK(radio_prebuffer_bytes(524) == 196500);
	CHECK(radio_prebuffer_bytes(525) == 196608);
	CHECK(radio_prebuffer_bytes(1000000) == 196608);
	CHECK(radio_prebuffer_bytes(2147483647) == 196608);
}

static void test_radio_kind(void) {
	const uint8_t opus[] = "OggS\0\2xxxxxxxxxxxxxxxxxxxxOpusHead\1\2";
	const uint8_t vorbis[] = "OggS\0\2xxxxxxxxxxxxxxxxxxxx\1vorbis";
	CHECK(radio_kind("mp3", NULL, 0) == RADIO_CODEC_MP3);
	CHECK(radio_kind("aac", NULL, 0) == RADIO_CODEC_ADTS);
	CHECK(radio_kind("ogg", opus, sizeof opus) == RADIO_CODEC_OPUS);
	CHECK(radio_kind("ogg", vorbis, sizeof vorbis) == RADIO_CODEC_VORBIS);
	CHECK(radio_kind("ogg", NULL, 0) == RADIO_CODEC_VORBIS);
	CHECK(radio_kind("ogg", opus, 20) == RADIO_CODEC_VORBIS); /* OpusHead not in the bytes given */
	CHECK(radio_kind("flac", opus, sizeof opus) == RADIO_CODEC_NONE);
	CHECK(radio_kind("", NULL, 0) == RADIO_CODEC_NONE);
	CHECK(radio_kind(NULL, NULL, 0) == RADIO_CODEC_NONE);
}

static void test_radio_wifi_back_off(void) {
	CHECK(radio_wifi_back_off(true, true, false, false, false));
	CHECK(!radio_wifi_back_off(false, true, false, false, false));
	CHECK(!radio_wifi_back_off(true, false, false, false, false));
	CHECK(!radio_wifi_back_off(true, true, true, false, false));
	CHECK(!radio_wifi_back_off(true, true, false, true, false));
	CHECK(!radio_wifi_back_off(true, true, false, false, true));
}

static bool touch(const char *homepage, const char *want) {
	char out[96];
	memset(out, 'x', sizeof out);
	bool ok = radio_touch_icon(homepage, out, sizeof out);
	return want ? ok && strcmp(out, want) == 0 : !ok && out[0] == '\0';
}

static void test_radio_budget(void) {
	radio_budget_t b = {0};
	for (int i = 0; i < 4; i++) CHECK(radio_budget_take(&b, 1000 + (uint64_t)i, 4, 10000)); /* the burst */
	CHECK(!radio_budget_take(&b, 1010, 4, 10000));
	CHECK(!radio_budget_take(&b, 10999, 4, 10000));
	CHECK(radio_budget_take(&b, 11000, 4, 10000)); /* one back after 10 s */
	CHECK(!radio_budget_take(&b, 11001, 4, 10000));
	/* A title every 50 ms for 100 s: about one line every 10 s after the burst. */
	int n = 0;
	for (uint64_t t = 20000; t < 120000; t += 50) n += radio_budget_take(&b, t, 4, 10000);
	CHECK(n >= 10 && n <= 11);
	/* A long quiet spell fills it again, to the burst and no more. */
	n = 0;
	for (uint64_t t = 1000000; t < 1000010; t++) n += radio_budget_take(&b, t, 4, 10000);
	CHECK(n == 4);
}

static void test_radio_touch_icon(void) {
	CHECK(touch("https://www.kexp.org/", "https://www.kexp.org/apple-touch-icon.png"));
	CHECK(touch("http://dublab.com/listen?x=1#top", "http://dublab.com/apple-touch-icon.png"));
	CHECK(touch("https://radio.example:8443", "https://radio.example:8443/apple-touch-icon.png"));
	CHECK(touch("HTTPS://Example.org?a", "HTTPS://Example.org/apple-touch-icon.png"));
	CHECK(touch("", NULL));
	CHECK(touch(NULL, NULL));
	CHECK(touch("www.example.com", NULL)); /* no scheme: not an address the logo can be fetched from */
	CHECK(touch("ftp://example.com/", NULL));
	CHECK(touch("https://", NULL));
	CHECK(touch("https:///path", NULL));
	CHECK(touch("https://user@example.com/", NULL));
	CHECK(touch("https://exa mple.com/", NULL));
	char small[30];
	CHECK(!radio_touch_icon("https://www.kexp.org/", small, sizeof small) && small[0] == '\0'); /* too long to fit */
}

void run_radiologic_tests(void) {
	RUN(test_radio_parse_line);
	RUN(test_radio_prebuffer_bytes);
	RUN(test_radio_kind);
	RUN(test_radio_wifi_back_off);
	RUN(test_radio_touch_icon);
	RUN(test_radio_budget);
}
