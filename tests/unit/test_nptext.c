/* What Now Playing, its sheets and the control panel's widgets say (nplogic.h, cplogic.h). */
#include "src/ui/cplogic.h"
#include "src/ui/nplogic.h"
#include "test.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define DOT " \xC2\xB7 "

static void test_np_seek(void) {
	CHECK(np_seek_ms(240, 40, 400, 200000) == 100000);
	CHECK(np_seek_ms(39, 40, 400, 200000) == 0 && np_seek_ms(-500, 40, 400, 200000) == 0);
	CHECK(np_seek_ms(440, 40, 400, 200000) == 200000 && np_seek_ms(9999, 40, 400, 200000) == 200000);
	CHECK(np_seek_ms(240, 40, 400, 0) == 0 && np_seek_ms(240, 40, 0, 200000) == 0);
	CHECK(np_seek_fill(100000, 200000, 400) == 200);
	CHECK(np_seek_fill(200001, 200000, 400) == 400);
	CHECK(np_seek_fill(5, 0, 400) == 0);
	/* a 60 h book: past 32 bits on the way */
	const uint64_t book = 60ull * 3600 * 1000;
	CHECK(np_seek_ms(340, 40, 400, book) == book / 4 * 3);
	CHECK(np_seek_fill(book / 4 * 3, book, 400) == 300);
	/* where a finger let go is where the bar fills to, to a pixel */
	for (int32_t x = 0; x <= 400; x++) {
		int32_t fill = np_seek_fill(np_seek_ms(40 + x, 40, 400, 183457), 183457, 400);
		CHECK(fill == x || fill == x - 1);
	}
}

static bool format_is(const char *lib, uint32_t rate, uint8_t bits, bool dsd, bool dop, const char *want) {
	char out[32];
	np_format_label(out, sizeof out, lib, rate, bits, dsd, dop);
	return strcmp(out, want) == 0;
}

static bool badge_is(const char *label, const char *want) {
	char out[32];
	np_badge_text(out, sizeof out, label);
	return strcmp(out, want) == 0;
}

static void test_np_format_label(void) {
	CHECK(format_is("FLAC 24/96", 44100, 16, false, false, "FLAC 24/96"));
	CHECK(format_is(NULL, 44100, 16, false, false, "16/44.1"));
	CHECK(format_is("", 96000, 24, false, false, "24/96"));
	CHECK(format_is(NULL, 88200, 24, false, false, "24/88.2"));
	CHECK(format_is(NULL, 11025, 16, false, false, "16/11.0"));
	CHECK(format_is(NULL, 0, 16, false, false, "") && format_is(NULL, 44100, 0, false, false, ""));
	/* DSD by its own rate, never the DoP carrier's */
	CHECK(format_is(NULL, 176400, 24, true, true, "DSD64"));
	CHECK(format_is(NULL, 352800, 24, true, true, "DSD128"));
	CHECK(format_is(NULL, 88200, 24, true, false, "DSD"));
	CHECK(badge_is("FLAC 16/44.1", "16/44.1") && badge_is("MP3 128 kbps", "128 kbps"));
	CHECK(badge_is("DSD64", "DSD64") && badge_is("LDAC ", "LDAC ") && badge_is("", ""));
}

static bool chapters_is(size_t n, uint64_t ms, const char *want) {
	char out[48];
	np_chapters_line(out, sizeof out, n, ms);
	return strcmp(out, want) == 0;
}

static void test_np_chapters_line(void) {
	CHECK(chapters_is(24, (11 * 60 + 52) * 60000ull, "24" DOT "11 h 52 min"));
	CHECK(chapters_is(3, 38 * 60000, "3" DOT "38 min"));
	CHECK(chapters_is(3, 0, "3"));
	CHECK(chapters_is(3, 1, "3" DOT "1 s"));
	/* rounded first, then split: never "60 s" or "60 min" */
	CHECK(chapters_is(3, 59499, "3" DOT "59 s"));
	CHECK(chapters_is(3, 59500, "3" DOT "1 min"));
	CHECK(chapters_is(3, 59 * 60000 + 29999, "3" DOT "59 min"));
	CHECK(chapters_is(3, 59 * 60000 + 30000, "3" DOT "1 h 0 min"));
}

/* The value of the row labelled so; NULL: none. */
static const char *value_of(const np_info_row_t *rows, size_t n, const char *label) {
	for (size_t i = 0; i < n; i++)
		if (strcmp(rows[i].label, label) == 0) return rows[i].value;
	return NULL;
}

static bool row_is(const np_info_row_t *rows, size_t n, const char *label, const char *want) {
	const char *v = value_of(rows, n, label);
	return v && strcmp(v, want) == 0;
}

static void test_np_info_file(void) {
	static np_info_row_t r[NP_INFO_ROWS + 1];
	media_tags_t t = {.gain = {.track_db = -7.3f, .track_peak = NAN, .album_db = NAN, .album_peak = NAN},
		.album = "Album", .codec = "FLAC", .rate = 44100, .bits = 16, .channels = 2, .duration_ms = 295600};
	ui_np_t np = {.factor = 1, .bit_perfect = true, .replaygain = 1};
	size_t n = np_info_file(r, NP_INFO_ROWS, "/card/Music/Artist/1.flac", "/card/", &t, 34150000, &np);
	CHECK(row_is(r, n, "Album", "Album") && row_is(r, n, "Format", "FLAC" DOT "16 bit" DOT "44.1 kHz"));
	CHECK(row_is(r, n, "Channels", "Stereo") && row_is(r, n, "Length", "4:56") && row_is(r, n, "Size", "34.2 MB"));
	CHECK(row_is(r, n, "Folder", "Music/Artist") && row_is(r, n, "Signal", "Bit-perfect"));
	CHECK(row_is(r, n, "ReplayGain", "Track -7.3 dB") && !value_of(r, n, "Upsampling"));
	/* lossy, six channels, an hour, in the card's root; ReplayGain off */
	t.bits = 0, t.kbps = 256, t.channels = 6, t.duration_ms = 3599500, t.album[0] = '\0';
	strcpy(t.codec, "AAC");
	np.replaygain = 0;
	n = np_info_file(r, NP_INFO_ROWS, "/card/1.m4a", "/card", &t, 0, &np);
	CHECK(row_is(r, n, "Format", "AAC" DOT "256 kbps" DOT "44.1 kHz") && row_is(r, n, "Channels", "6 channels"));
	CHECK(row_is(r, n, "Length", "1:00:00") && row_is(r, n, "Folder", "Card"));
	CHECK(!value_of(r, n, "Album") && !value_of(r, n, "ReplayGain"));
	/* a folder that only starts as the root does is outside it */
	n = np_info_file(r, NP_INFO_ROWS, "/card2/a/1.m4a", "/card", NULL, 0, &np);
	CHECK(row_is(r, n, "File", "1.m4a") && row_is(r, n, "Folder", "/card2/a") && !value_of(r, n, "Format"));
	/* never past the rows there are */
	strcpy(r[3].label, "kept");
	CHECK(np_info_file(r, 3, "/card/1.m4a", "/card", &t, 0, &np) == 3 && strcmp(r[3].label, "kept") == 0);
}

static bool signal_is(ui_np_t np, const char *want) {
	static np_info_row_t r[NP_INFO_ROWS];
	size_t n = np_info_output(r, NP_INFO_ROWS, 0, &np);
	const char *v = value_of(r, n, "Signal");
	return want ? v && strcmp(v, want) == 0 : !v;
}

static void test_np_info_output(void) {
	CHECK(signal_is((ui_np_t){.factor = 1, .gain_db = -3}, "DSP, gain -3.0 dB"));
	CHECK(signal_is((ui_np_t){.factor = 1, .depth_bits = 16}, "Dithered to 16-bit"));
	CHECK(signal_is((ui_np_t){.factor = 1, .dsd = true, .dop = true}, "DoP"));
	CHECK(signal_is((ui_np_t){.factor = 1, .dsd = true, .bit_perfect = true}, "DSD as PCM"));
	CHECK(signal_is((ui_np_t){.factor = 1, .dsd = true, .gain_db = -3}, "DSD as PCM, DSP gain -3.0 dB"));
	/* over Bluetooth, or not open yet, bit-perfect is not claimed */
	CHECK(signal_is((ui_np_t){.factor = 1, .bit_perfect = true, .codec = "AAC"}, NULL));
	CHECK(signal_is((ui_np_t){.factor = 0, .bit_perfect = true}, NULL));
	static np_info_row_t r[NP_INFO_ROWS];
	ui_np_t np = {.factor = 2, .rate = 44100, .eq = "Warm"};
	size_t n = np_info_output(r, NP_INFO_ROWS, 0, &np);
	CHECK(row_is(r, n, "Upsampling", "88.2 kHz") && row_is(r, n, "Equalizer", "Warm"));
}

static bool size_is(uint64_t bytes, const char *want) {
	char out[32];
	cp_size_text(bytes, out, sizeof out);
	return strcmp(out, want) == 0;
}

static bool count_is(size_t n, const char *want) {
	char out[32];
	cp_count_text(n, out, sizeof out);
	return strcmp(out, want) == 0;
}

static void test_cp_texts(void) {
	/* free space is rounded down: never more than there is */
	CHECK(size_is(0, "0 MB") && size_is(999999999, "999 MB") && size_is(1000000000, "1.0 GB"));
	CHECK(size_is(9999999999, "9.9 GB") && size_is(10000000000, "10 GB") && size_is(186999999999, "186 GB"));
	CHECK(count_is(0, "0") && count_is(999, "999") && count_is(1000, "1,000"));
	CHECK(count_is(123456, "123,456") && count_is(1234567, "1,234,567"));
	/* a day with a little listening shows; one with none does not */
	CHECK(cp_bar_h(0, 100, 60) == 0 && cp_bar_h(5, 0, 60) == 0 && cp_bar_h(1, 100000, 60) == 4);
	CHECK(cp_bar_h(50, 100, 60) == 30 && cp_bar_h(100, 100, 60) == 60 && cp_bar_h(101, 100, 60) == 60);
}

void run_nptext_tests(void) {
	RUN(test_np_seek);
	RUN(test_np_format_label);
	RUN(test_np_chapters_line);
	RUN(test_np_info_file);
	RUN(test_np_info_output);
	RUN(test_cp_texts);
}
