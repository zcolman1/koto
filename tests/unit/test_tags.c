#include "src/decoders/decoder.h"
#include "src/decoders/tags.h"
#include "src/core/utf8.h"
#include "src/library/lrc.h"
#include "test.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define FIX "build/fixtures/"

static double now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

static bool read_fix(const char *name, media_tags_t *t) {
	char err[128] = "";
	bool ok = tags_read(name, t, err, sizeof err);
	if (!ok)
		fprintf(stderr, "tags_read %s: %s\n", name, err);
	return ok;
}

/* Write n bytes to dir/name; the full path goes to path. */
static void write_file(const char *dir, const char *name, const void *data, size_t n, char *path, size_t cap) {
	snprintf(path, cap, "%s/%s", dir, name);
	FILE *f = fopen(path, "wb");
	CHECK(f != NULL);
	if (f) {
		CHECK(fwrite(data, 1, n, f) == n);
		fclose(f);
	}
}

static void test_media_kind_sniff(void) {
	/* The extension wins, in any case, and the file is not opened. */
	CHECK(media_kind_of(FIX "s16_48k.flac") == MEDIA_FLAC);
	CHECK(media_kind_of("/nonexistent/a.WAV") == MEDIA_WAV);
	CHECK(media_kind_of("/nonexistent/a.Mp3") == MEDIA_MP3);
	CHECK(media_kind_of("/nonexistent/a.m4a") == MEDIA_MP4);
	CHECK(media_kind_of("/nonexistent/a.M4B") == MEDIA_MP4);
	CHECK(media_kind_of("/nonexistent/a.aif") == MEDIA_AIFF);
	CHECK(media_kind_of("/nonexistent/a.AIFF") == MEDIA_AIFF);
	CHECK(media_kind_of("/nonexistent/a.aifc") == MEDIA_AIFF);
	/* No extension: the content decides. */
	CHECK(media_kind_of(FIX "noext_copy") == MEDIA_MP4);
	/* A skipped extension is NONE without being opened. */
	CHECK(media_kind_of("/nonexistent/notes.txt") == MEDIA_NONE);
	CHECK(media_kind_of("/nonexistent/x.JPG") == MEDIA_NONE);
	CHECK(media_kind_of("/nonexistent/library.db-wal") == MEDIA_NONE);
	/* Not there and nothing to go by. */
	CHECK(media_kind_of("/nonexistent/noext") == MEDIA_NONE);
	CHECK(media_kind_of(NULL) == MEDIA_NONE);

	/* Each signature, in files without an extension or with an unknown one. */
	char dir[] = "/tmp/r1sniffXXXXXX", path[128];
	CHECK(mkdtemp(dir) != NULL);
	static const uint8_t flac[12] = {'f', 'L', 'a', 'C', 0, 0, 0, 34};
	static const uint8_t id3[12] = {'I', 'D', '3', 4, 0, 0, 0, 0, 0, 10};
	/* MPEG-1 layer III, 128 kbit/s, 44100 Hz */
	static const uint8_t mpeg[12] = {0xFF, 0xFB, 0x90, 0x64};
	/* the same with a reserved rate, and a free-format bitrate */
	static const uint8_t bad_rate[12] = {0xFF, 0xFB, 0x9C, 0x64};
	static const uint8_t free_rate[12] = {0xFF, 0xFB, 0x00, 0x64};
	static const uint8_t riff[12] = {'R', 'I', 'F', 'F', 36, 0, 0, 0, 'W', 'A', 'V', 'E'};
	static const uint8_t avi[12] = {'R', 'I', 'F', 'F', 36, 0, 0, 0, 'A', 'V', 'I', ' '};
	static const uint8_t ftyp[12] = {0, 0, 0, 20, 'f', 't', 'y', 'p', 'M', '4', 'A', ' '};
	write_file(dir, "a", flac, sizeof flac, path, sizeof path);
	CHECK(media_kind_of(path) == MEDIA_FLAC);
	/* A tag or a frame header with nothing behind it proves nothing. */
	write_file(dir, "b.bin", id3, sizeof id3, path, sizeof path);
	CHECK(media_kind_of(path) == MEDIA_NONE);
	write_file(dir, "c", mpeg, sizeof mpeg, path, sizeof path);
	CHECK(media_kind_of(path) == MEDIA_NONE);
	write_file(dir, "d", bad_rate, sizeof bad_rate, path, sizeof path);
	CHECK(media_kind_of(path) == MEDIA_NONE);
	write_file(dir, "e", free_rate, sizeof free_rate, path, sizeof path);
	CHECK(media_kind_of(path) == MEDIA_NONE);
	write_file(dir, "f", riff, sizeof riff, path, sizeof path);
	CHECK(media_kind_of(path) == MEDIA_WAV);
	write_file(dir, "g", avi, sizeof avi, path, sizeof path);
	CHECK(media_kind_of(path) == MEDIA_NONE);
	write_file(dir, "h.mp4", ftyp, sizeof ftyp, path, sizeof path);
	CHECK(media_kind_of(path) == MEDIA_MP4);
	write_file(dir, "i", "fL", 2, path, sizeof path);
	CHECK(media_kind_of(path) == MEDIA_NONE);
	/* A skipped extension wins over the content. */
	write_file(dir, "j.png", flac, sizeof flac, path, sizeof path);
	CHECK(media_kind_of(path) == MEDIA_NONE);
	const char *names[] = {"a", "b.bin", "c", "d", "e", "f", "g", "h.mp4", "i", "j.png"};
	for (size_t k = 0; k < sizeof names / sizeof *names; k++) {
		snprintf(path, sizeof path, "%s/%s", dir, names[k]);
		unlink(path);
	}
	rmdir(dir);
}

/* Write pre (npre bytes) and then the start of the file src (at most max
 * bytes) to path. */
static void write_prefixed(const char *path, const void *pre, size_t npre, const char *src, size_t max) {
	FILE *in = fopen(src, "rb"), *out = fopen(path, "wb");
	CHECK(in != NULL && out != NULL);
	if (in && out) {
		char b[4096];
		CHECK(fwrite(pre, 1, npre, out) == npre);
		for (size_t n; max && (n = fread(b, 1, max < sizeof b ? max : sizeof b, in)) > 0; max -= n)
			CHECK(fwrite(b, 1, n, out) == n);
	}
	if (in) fclose(in);
	if (out) fclose(out);
}

/* An empty ID3v2.4 tag of 300 bytes, and two of them. */
#define ID3_LEN 310
static void make_id3(uint8_t b[2 * ID3_LEN]) {
	memset(b, 0, 2 * ID3_LEN);
	for (int k = 0; k < 2; k++)
		memcpy(b + k * ID3_LEN, "ID3\4\0\0\0\0\2\54", 10);
}

/* Every format without an extension is known, plays and has its facts read. */
static void test_sniffed_files_play(void) {
	uint8_t id3[2 * ID3_LEN];
	static uint8_t pad[ID3_LEN + 9000]; /* zeros, or a tag and then zeros */
	static const uint8_t zeros[9000];
	/* a QuickTime file with no 'ftyp' */
	static const uint8_t wide[8] = {0, 0, 0, 8, 'w', 'i', 'd', 'e'};
	make_id3(id3);
	memcpy(pad, id3, ID3_LEN);
	const struct {
		const char *src;
		const void *pre;
		size_t npre;
		media_kind_t kind;
	} c[] = {
		{FIX "s16_48k.flac", "", 0, MEDIA_FLAC},
		{FIX "s16_48k.flac", id3, ID3_LEN, MEDIA_FLAC},
		{FIX "tagged.flac", id3, 2 * ID3_LEN, MEDIA_FLAC},
		{FIX "tone.mp3", "", 0, MEDIA_MP3},
		{FIX "tone_noxing.mp3", "", 0, MEDIA_MP3},
		{FIX "tone_long_vbr.mp3", "", 0, MEDIA_MP3},
		{FIX "tagged_v23.mp3", "", 0, MEDIA_MP3},
		{FIX "tagged_v24.mp3", "", 0, MEDIA_MP3},
		{FIX "v1only.mp3", "", 0, MEDIA_MP3},
		{FIX "radio.mp3", "", 0, MEDIA_MP3},
		{FIX "v1only.mp3", zeros, sizeof zeros, MEDIA_MP3},
		{FIX "tone_noxing.mp3", pad, sizeof pad, MEDIA_MP3},
		{FIX "aac_44k.m4a", "", 0, MEDIA_MP4},
		{FIX "alac_s16_44k.m4a", "", 0, MEDIA_MP4},
		{FIX "vorbis_44k.ogg", "", 0, MEDIA_VORBIS},
		{FIX "opus_48k.opus", "", 0, MEDIA_OPUS},
		{FIX "s16_44k_4s.wav", "", 0, MEDIA_WAV},
		{FIX "s24_96k.wav", "", 0, MEDIA_WAV},
		{FIX "s16_44k.aiff", "", 0, MEDIA_AIFF},
		{FIX "s16_sowt.aifc", "", 0, MEDIA_AIFF},
		{FIX "dsd64_1k.dsf", "", 0, MEDIA_DSF},
		{FIX "dsd64_1k.dff", "", 0, MEDIA_DFF},
	};
	char dir[] = "/tmp/r1sniffpXXXXXX", path[128];
	CHECK(mkdtemp(dir) != NULL);
	snprintf(path, sizeof path, "%s/noext", dir);
	for (size_t k = 0; k < sizeof c / sizeof *c; k++) {
		write_prefixed(path, c[k].pre, c[k].npre, c[k].src, SIZE_MAX);
		media_kind_t got = media_kind_of(path);
		char err[128] = "";
		audio_format_t fmt = {0};
		static int32_t pcm[1000 * 8];
		decoder_t *d = decoder_open(path, &fmt, err, sizeof err);
		long n = d ? decoder_read(d, pcm, 1000) : -1;
		decoder_close(d);
		media_tags_t t;
		bool tags = tags_read(path, &t, err, sizeof err);
		bool ok = got == c[k].kind && n == 1000 && tags && t.duration_ms > 0;
		if (!ok)
			fprintf(stderr, "%s after %zu bytes: kind %d, read %ld, tags %d: %s\n", c[k].src, c[k].npre, (int)got, n, tags, err);
		CHECK(ok);
	}
	/* An ID3v2 tag before a FLAC moves nothing: a seek lands on the same
	 * sound. */
	const char *flacs[] = {FIX "s16_48k.flac", path};
	static int32_t at[2][500 * 8];
	write_prefixed(path, id3, 2 * ID3_LEN, flacs[0], SIZE_MAX);
	for (int k = 0; k < 2; k++) {
		decoder_t *d = decoder_open(flacs[k], NULL, NULL, 0);
		CHECK(d && decoder_seek(d, 20000) && decoder_read(d, at[k], 500) == 500);
		decoder_close(d);
	}
	CHECK(memcmp(at[0], at[1], sizeof at[0]) == 0);
	/* An MP4 whose 'ftyp' is another box: by its 'moov', wherever it is. */
	write_prefixed(path, "", 0, FIX "aac_44k.m4a", SIZE_MAX);
	FILE *f = fopen(path, "r+b");
	uint8_t h[4] = {0};
	CHECK(f && fread(h, 1, 4, f) == 4 && fseek(f, 4, SEEK_SET) == 0 && fwrite("free", 1, 4, f) == 4);
	if (f) fclose(f);
	CHECK(media_kind_of(path) == MEDIA_MP4);
	decoder_t *d = decoder_open(path, NULL, NULL, 0);
	CHECK(d != NULL);
	decoder_close(d);
	/* boxes that lead to no moov */
	write_file(dir, "noext", wide, sizeof wide, path, sizeof path);
	CHECK(media_kind_of(path) == MEDIA_NONE);
	unlink(path);
	rmdir(dir);
}

/* What only looks like music is not taken for it. */
static void test_sniff_refuses_other_data(void) {
	char dir[] = "/tmp/r1sniffnXXXXXX", path[128];
	CHECK(mkdtemp(dir) != NULL);
	uint8_t id3[2 * ID3_LEN];
	make_id3(id3);
	static uint8_t b[40000];

	/* UTF-16 text: its byte order mark and first letter make a frame header. */
	b[0] = 0xff, b[1] = 0xfe;
	for (size_t k = 2; k < sizeof b; k += 2)
		b[k] = (uint8_t)"Hello, world"[k / 2 % 12], b[k + 1] = 0;
	write_file(dir, "noext", b, sizeof b, path, sizeof path);
	CHECK(media_kind_of(path) == MEDIA_NONE);
	/* one byte over and over */
	static const uint8_t fill[] = {0, 0xff, 0xfb, 'I'};
	for (size_t k = 0; k < sizeof fill; k++) {
		memset(b, fill[k], sizeof b);
		write_file(dir, "noext", b, sizeof b, path, sizeof path);
		CHECK(media_kind_of(path) == MEDIA_NONE);
	}
	/* noise, alone, after a frame header and after a tag */
	uint32_t r = 12345;
	for (int k = 0; k < 150; k++) {
		for (size_t i = 0; i < sizeof b; i++)
			b[i] = (uint8_t)((r = r * 1664525u + 1013904223u) >> 24);
		if (k % 3 == 1)
			memcpy(b, "\xff\xfb\x90\x64", 4);
		else if (k % 3 == 2)
			memcpy(b, id3, ID3_LEN);
		write_file(dir, "noext", b, sizeof b, path, sizeof path);
		CHECK(media_kind_of(path) == MEDIA_NONE);
	}
	/* an MP3 stored in a zip; raw AAC, which koto plays only as a stream,
	 * alone and after a tag; and a tag longer than the file */
	write_prefixed(path, "PK\3\4\24\0\0\0\0\0song.mp3", 18, FIX "v1only.mp3", SIZE_MAX);
	CHECK(media_kind_of(path) == MEDIA_NONE);
	write_prefixed(path, "", 0, FIX "radio.aac", SIZE_MAX);
	CHECK(media_kind_of(path) == MEDIA_NONE);
	write_prefixed(path, id3, ID3_LEN, FIX "radio.aac", SIZE_MAX);
	CHECK(media_kind_of(path) == MEDIA_NONE);
	write_prefixed(path, "ID3\4\0\0\177\177\177\177", 10, FIX "tone_noxing.mp3", SIZE_MAX);
	CHECK(media_kind_of(path) == MEDIA_NONE);
	/* a phone's photo, in an MP4's boxes */
	write_file(dir, "noext", "\0\0\0\30ftypheic\0\0\0\0mif1heic", 24, path, sizeof path);
	CHECK(media_kind_of(path) == MEDIA_NONE);
	unlink(path);
	rmdir(dir);
}

static void test_media_kind_aiff_sniff(void) {
	char dir[] = "/tmp/r1aiffsnXXXXXX", path[128];
	CHECK(mkdtemp(dir) != NULL);
	static const uint8_t aiff[12] = {'F', 'O', 'R', 'M', 0, 0, 0, 4, 'A', 'I', 'F', 'F'};
	static const uint8_t aifc[12] = {'F', 'O', 'R', 'M', 0, 0, 0, 4, 'A', 'I', 'F', 'C'};
	static const uint8_t other[12] = {'F', 'O', 'R', 'M', 0, 0, 0, 4, '8', 'S', 'V', 'X'};
	write_file(dir, "a", aiff, sizeof aiff, path, sizeof path);
	CHECK(media_kind_of(path) == MEDIA_AIFF);
	write_file(dir, "b", aifc, sizeof aifc, path, sizeof path);
	CHECK(media_kind_of(path) == MEDIA_AIFF);
	write_file(dir, "c", other, sizeof other, path, sizeof path);
	CHECK(media_kind_of(path) == MEDIA_NONE);
	CHECK(media_kind_of(FIX "noext_aiff") == MEDIA_AIFF);
	const char *names[] = {"a", "b", "c"};
	for (size_t k = 0; k < 3; k++) {
		snprintf(path, sizeof path, "%s/%s", dir, names[k]);
		unlink(path);
	}
	rmdir(dir);
}

static void test_decoder_open_sniffs_extensionless(void) {
	char err[128] = "";
	audio_format_t fmt = {0};
	decoder_t *d = decoder_open(FIX "noext_copy", &fmt, err, sizeof err);
	CHECK(d != NULL);
	if (!d) {
		fprintf(stderr, "decoder_open noext_copy: %s\n", err);
		return;
	}
	CHECK(fmt.rate == 44100);
	CHECK(fmt.channels == 2);
	decoder_close(d);
}

static void test_decoder_open_missing_reports_errno(void) {
	/* A file that cannot be opened gives the system's reason, whatever its
	 * name; one that opens but is nothing we know is unsupported. */
	const char *paths[] = {FIX "does_not_exist", FIX "does_not_exist.ogg", FIX "does_not_exist.flac"};
	for (size_t k = 0; k < sizeof paths / sizeof *paths; k++) {
		char err[128] = "";
		audio_format_t fmt;
		decoder_t *d = decoder_open(paths[k], &fmt, err, sizeof err);
		CHECK(d == NULL);
		CHECK(strstr(err, "No such file") != NULL);
		if (d)
			decoder_close(d);
	}
	char err[128] = "";
	audio_format_t fmt;
	decoder_t *d = decoder_open("tests/fixtures/make_fixtures.sh", &fmt, err, sizeof err);
	CHECK(d == NULL);
	CHECK(strcmp(err, "unsupported file type") == 0);
	if (d)
		decoder_close(d);
}

static void test_tags_mp4_fields(void) {
	media_tags_t t;
	CHECK(read_fix(FIX "tagged.m4a", &t));
	CHECK(strcmp(t.title, "D\xC3\xA9j\xC3\xA0 Vu") == 0);
	CHECK(strcmp(t.artist, "Beyonc\xC3\xA9") == 0);
	CHECK(strcmp(t.album_artist, "Beyonc\xC3\xA9") == 0);
	CHECK(strcmp(t.album, "B'Day") == 0);
	CHECK(strcmp(t.genre, "R&B") == 0);
	CHECK(t.track == 3);
	CHECK(t.disc == 1);
	CHECK(t.year == 2006);
	CHECK(strcmp(t.codec, "AAC") == 0);
	CHECK(t.rate == 44100);
	CHECK(t.channels == 2);
	CHECK(t.bits == 0);
	CHECK(t.duration_ms >= 970 && t.duration_ms <= 1030);
	/* The audio's bitrate (ffprobe: 126221 bit/s), within 25%: the 34 KB cover
	 * is not counted, or 1 s of it would read as about 411 kbps. */
	CHECK(t.kbps >= 126 * 3 / 4 && t.kbps <= 126 * 5 / 4);
	CHECK(t.cover_length > 0);
	CHECK(strcmp(t.cover_mime, "image/jpeg") == 0);
	FILE *f = fopen(FIX "tagged.m4a", "rb");
	CHECK(f != NULL);
	if (f) {
		uint8_t soi[2] = {0};
		CHECK(fseeko(f, (off_t)t.cover_offset, SEEK_SET) == 0);
		CHECK(fread(soi, 1, 2, f) == 2);
		CHECK(soi[0] == 0xFF && soi[1] == 0xD8);
		/* the image ends with an EOI marker */
		uint8_t eoi[2] = {0};
		CHECK(fseeko(f, (off_t)(t.cover_offset + t.cover_length - 2), SEEK_SET) == 0);
		CHECK(fread(eoi, 1, 2, f) == 2);
		CHECK(eoi[0] == 0xFF && eoi[1] == 0xD9);
		fclose(f);
	}

	CHECK(read_fix(FIX "tagged_cjk.m4a", &t));
	CHECK(strcmp(t.artist, "\xE5\x91\xA8\xE6\x9D\xB0\xE4\xBC\xA6") == 0); /* 周杰伦 */
	CHECK(strcmp(t.title, "tagged_cjk") == 0);
	CHECK(t.cover_length == 0 && t.cover_offset == 0 && t.cover_mime[0] == '\0');
	CHECK(t.track == 0 && t.disc == 0 && t.year == 0);

	/* An extensionless copy reads the same. */
	CHECK(read_fix(FIX "noext_copy", &t));
	CHECK(strcmp(t.title, "D\xC3\xA9j\xC3\xA0 Vu") == 0);
}

static void test_tags_mp4_duration_matches_decoder(void) {
	const char *names[] = {"aac_44k.m4a",    "aac_22k.m4b",  "he_aac.m4a",       "aac_smpb.m4a",
						   "aac_notrim.m4a", "aac_frag.m4a", "aac_frag_moov.m4a"};
	for (size_t k = 0; k < sizeof names / sizeof *names; k++) {
		char path[256], err[128] = "";
		snprintf(path, sizeof path, FIX "%s", names[k]);
		audio_format_t fmt = {0};
		decoder_t *d = decoder_open(path, &fmt, err, sizeof err);
		CHECK(d != NULL);
		if (!d)
			continue;
		decoder_close(d);
		media_tags_t t;
		CHECK(read_fix(path, &t));
		uint64_t want = fmt.total_frames * 1000 / fmt.rate;
		uint64_t diff = t.duration_ms > want ? t.duration_ms - want : want - t.duration_ms;
		if (diff > 30)
			fprintf(stderr, "%s: tags %llu ms, decoder %llu ms\n", names[k], (unsigned long long)t.duration_ms,
					(unsigned long long)want);
		CHECK(diff <= 30);
		CHECK(t.rate == fmt.rate);
		CHECK(t.channels == fmt.channels);
	}
}

/* A fragmented file's mehd, when it has one, is its duration: its moofs,
 * spread through the file, are not read. */
static void test_tags_mp4_fragmented_mehd(void) {
	media_tags_t t;
	CHECK(read_fix(FIX "aac_frag_mehd.m4a", &t));
	CHECK(t.duration_ms == 1500);
	CHECK(t.rate == 44100 && t.channels == 2);
}

static void test_tags_mp4_skips_sample_tables(void) {
	media_tags_t t;
	double t0 = now_ms();
	CHECK(read_fix(FIX "big.m4b", &t));
	double ms = now_ms() - t0;
	CHECK(ms < 100);
	CHECK(t.rate == 22050);
	/* 1.6 M samples of 1024 frames at 22050 Hz */
	CHECK(t.duration_ms / 1000 == 1600000ull * 1024 / 22050);
}

static void test_tags_invalid_utf8_replaced(void) {
	media_tags_t t;
	CHECK(read_fix(FIX "badutf8.m4a", &t));
	CHECK(strcmp(t.title, "ab\xEF\xBF\xBD" "cd") == 0);
	CHECK(strcmp(t.artist, "Beyonc\xC3\xA9") == 0);
}

static void test_tags_title_falls_back_to_name(void) {
	media_tags_t t;
	CHECK(read_fix(FIX "aac_44k.m4a", &t));
	CHECK(strcmp(t.title, "aac_44k") == 0);
	CHECK(t.artist[0] == '\0' && t.album[0] == '\0');
	CHECK(t.cover_length == 0);
	CHECK(t.title_from_name);
	/* A title tag is not the file name's, even when it spells it. */
	CHECK(read_fix("build/fixtures/lib/Artist A/One/01.m4a", &t));
	CHECK(strcmp(t.title, "One 1") == 0 && !t.title_from_name);
}

static void test_tags_other_kinds_unsupported(void) {
	media_tags_t t;
	char err[128] = "";
	CHECK(!tags_read("tests/fixtures/make_fixtures.sh", &t, err, sizeof err));
	CHECK(strcmp(err, "unsupported") == 0);
	CHECK(!tags_read("/nonexistent/notes.txt", &t, err, sizeof err));
	CHECK(!tags_read(FIX "aac_nomoov.m4a", &t, err, sizeof err));
	CHECK(err[0] != '\0');
}

static void test_tags_id3v1_genre(void) {
	CHECK(strcmp(tags_id3v1_genre(0), "Blues") == 0);
	CHECK(strcmp(tags_id3v1_genre(14), "R&B") == 0);
	CHECK(strcmp(tags_id3v1_genre(79), "Hard Rock") == 0);
	CHECK(strcmp(tags_id3v1_genre(147), "Synthpop") == 0);
	CHECK(strcmp(tags_id3v1_genre(191), "Psybient") == 0);
	CHECK(tags_id3v1_genre(192) == NULL);
	CHECK(tags_id3v1_genre(255) == NULL);
}

/* The bytes at offset..offset+2 and at the end of the cover: a JPEG's SOI
 * and EOI markers. */
static void check_jpeg_cover(const char *path, const media_tags_t *t) {
	CHECK(t->cover_length > 4);
	CHECK(strcmp(t->cover_mime, "image/jpeg") == 0);
	FILE *f = fopen(path, "rb");
	CHECK(f != NULL);
	if (!f)
		return;
	uint8_t soi[2] = {0}, eoi[2] = {0};
	CHECK(fseeko(f, (off_t)t->cover_offset, SEEK_SET) == 0);
	CHECK(fread(soi, 1, 2, f) == 2);
	CHECK(soi[0] == 0xFF && soi[1] == 0xD8);
	CHECK(fseeko(f, (off_t)(t->cover_offset + t->cover_length - 2), SEEK_SET) == 0);
	CHECK(fread(eoi, 1, 2, f) == 2);
	CHECK(eoi[0] == 0xFF && eoi[1] == 0xD9);
	fclose(f);
}

/* This process's read bytes and read calls so far (/proc/self/io's rchar and
 * syscr). False where there is no such file. */
static bool proc_io(uint64_t *rchar, uint64_t *syscr) {
	char buf[512];
	FILE *f = fopen("/proc/self/io", "r");
	if (!f)
		return false;
	size_t n = fread(buf, 1, sizeof buf - 1, f);
	fclose(f);
	buf[n] = '\0';
	const char *r = strstr(buf, "rchar: "), *s = strstr(buf, "syscr: ");
	if (!r || !s)
		return false;
	*rchar = strtoull(r + 7, NULL, 10);
	*syscr = strtoull(s + 7, NULL, 10);
	return true;
}

/* A track laid out like the user's (moov first: a 35 KB stsz, then a 156 KB
 * cover in the middle of the ilst with tags after it) is read in a few small
 * reads: not its sample tables, not its cover, not its end, and not a whole
 * stdio buffer at each seek (glibc sizes that buffer by st_blksize, which an
 * exFAT card gives as its cluster, often 128 KiB). */
static void test_tags_mp4_reads_little(void) {
	media_tags_t t;
	uint64_t r0, c0, r1, c1, r2, c2;
	if (!proc_io(&r0, &c0) || !proc_io(&r1, &c1)) {
		fprintf(stderr, "test_tags_mp4_reads_little: no /proc/self/io, skipped\n");
		return;
	}
	CHECK(read_fix(FIX "layout.m4a", &t));
	CHECK(proc_io(&r2, &c2));
	/* (less what reading /proc/self/io itself costs) */
	uint64_t bytes = (r2 - r1) - (r1 - r0), calls = (c2 - c1) - (c1 - c0);
	/* (the 64: /proc/self/io's numbers may gain a digit) */
	CHECK(calls <= 4);
	CHECK(bytes <= 4 * 4096 + 64);
	if (calls > 4 || bytes > 4 * 4096 + 64)
		fprintf(stderr, "layout.m4a: %llu reads, %llu bytes\n", (unsigned long long)calls,
				(unsigned long long)bytes);

	CHECK(strcmp(t.title, "Fake Empire") == 0 && strcmp(t.artist, "The National") == 0);
	CHECK(strcmp(t.album, "Boxer") == 0 && t.year == 2007 && t.track == 1 && t.disc == 1);
	CHECK(strcmp(t.album_artist, "The National Band") == 0); /* after the cover */
	CHECK(t.cover_offset == 38819 + 8 + 8 + 8 && t.cover_length == 155851);
	CHECK(strcmp(t.cover_mime, "image/jpeg") == 0);
	CHECK(t.rate == 44100 && t.channels == 2 && strcmp(t.codec, "AAC") == 0);
	/* iTunSMPB: 8800 x 1024 frames less 2112 + 448, rounded */
	CHECK(t.duration_ms == ((8800ull * 1024 - 2560) * 1000 + 22050) / 44100);
	CHECK(t.kbps == (8400000ull - 155851) * 8 / t.duration_ms);
	check_jpeg_cover(FIX "layout.m4a", &t);
}

/* tone.mp3's length in ms, as ffprobe reports it (make_fixtures.sh). */
static long tone_len_ms(void) {
	long ms = -1;
	FILE *f = fopen(FIX "tone.mp3.len", "r");
	CHECK(f != NULL);
	if (f) {
		CHECK(fscanf(f, "%ld", &ms) == 1);
		fclose(f);
	}
	return ms;
}

static void test_tags_flac_fields(void) {
	media_tags_t t;
	CHECK(read_fix(FIX "tagged.flac", &t));
	CHECK(strcmp(t.title, "D\xC3\xA9j\xC3\xA0 Vu") == 0);
	CHECK(strcmp(t.artist, "Beyonc\xC3\xA9") == 0);
	CHECK(strcmp(t.album_artist, "Beyonc\xC3\xA9") == 0);
	CHECK(strcmp(t.album, "B'Day") == 0);
	CHECK(strcmp(t.genre, "R&B") == 0);
	CHECK(t.track == 3);
	CHECK(t.disc == 1);
	CHECK(t.year == 2006);
	CHECK(strcmp(t.codec, "FLAC") == 0);
	CHECK(t.rate == 44100);
	CHECK(t.channels == 2);
	CHECK(t.bits == 16);
	CHECK(t.duration_ms == 1000);
	CHECK(t.kbps == 0); /* lossless */
	/* The front cover (type 3), not the PNG before it. */
	check_jpeg_cover(FIX "tagged.flac", &t);

	/* Untagged: the name, and the depth of the source. */
	CHECK(read_fix(FIX "s24_44k.flac", &t));
	CHECK(strcmp(t.title, "s24_44k") == 0);
	CHECK(t.bits == 24);
	CHECK(t.duration_ms == 1300);
	CHECK(t.artist[0] == '\0' && t.cover_length == 0 && t.track == 0);
}

static void test_tags_id3_encodings(void) {
	media_tags_t t;
	/* v2.3: the artist in Latin-1, the title and album artist in UTF-16 with a BOM. */
	CHECK(read_fix(FIX "tagged_v23.mp3", &t));
	CHECK(strcmp(t.title, "D\xC3\xA9j\xC3\xA0 Vu") == 0);
	CHECK(strcmp(t.artist, "Beyonc\xC3\xA9") == 0);
	CHECK(strcmp(t.album_artist, "Beyonc\xC3\xA9") == 0);
	CHECK(strcmp(t.album, "B'Day") == 0);
	CHECK(strcmp(t.genre, "R&B") == 0);
	CHECK(t.track == 3);
	CHECK(t.disc == 1);
	CHECK(t.year == 2006);
	CHECK(strcmp(t.codec, "MP3") == 0);
	CHECK(t.rate == 44100);
	CHECK(t.channels == 2);
	CHECK(t.bits == 0);
	CHECK(t.duration_ms >= 940 && t.duration_ms <= 1060);
	/* 128 kbit/s, within 25%: the 34 KB cover is not counted. */
	CHECK(t.kbps >= 128 * 3 / 4 && t.kbps <= 128 * 5 / 4);
	check_jpeg_cover(FIX "tagged_v23.mp3", &t);

	/* v2.4: UTF-8, an artist alone. */
	CHECK(read_fix(FIX "tagged_v24.mp3", &t));
	CHECK(strcmp(t.artist, "\xE5\x91\xA8\xE6\x9D\xB0\xE4\xBC\xA6") == 0); /* 周杰伦 */
	CHECK(strcmp(t.title, "tagged_v24") == 0);
	CHECK(t.cover_length == 0 && t.cover_mime[0] == '\0');
	CHECK(t.track == 0 && t.year == 0 && t.genre[0] == '\0');
}

static void test_tags_id3v1_fallback(void) {
	media_tags_t t;
	CHECK(read_fix(FIX "v1only.mp3", &t));
	/* ffmpeg writes UTF-8 into ID3v1 (meant to be Latin-1): valid UTF-8 is
	 * taken as it is. */
	CHECK(strcmp(t.title, "D\xC3\xA9j\xC3\xA0 Vu") == 0);
	CHECK(strcmp(t.artist, "Beyonc\xC3\xA9") == 0);
	CHECK(strcmp(t.album, "B'Day") == 0);
	CHECK(strcmp(t.genre, "R&B") == 0); /* genre 14 */
	CHECK(t.track == 3);                /* ID3v1.1 */
	CHECK(t.year == 2006);
	CHECK(t.album_artist[0] == '\0' && t.disc == 0);
	CHECK(t.duration_ms >= 940 && t.duration_ms <= 1060);
}

static void test_tags_mp3_duration(void) {
	long want = tone_len_ms();
	media_tags_t t;
	/* From the Info header's frame count, less the LAME header's delay and padding. */
	CHECK(read_fix(FIX "tone.mp3", &t));
	long diff = labs((long)t.duration_ms - want);
	if (diff > 60)
		fprintf(stderr, "tone.mp3: tags %llu ms, ffprobe %ld ms\n", (unsigned long long)t.duration_ms, want);
	CHECK(diff <= 60);
	CHECK(t.kbps >= 192 * 3 / 4 && t.kbps <= 192 * 5 / 4);
	CHECK(strcmp(t.title, "tone") == 0);

	/* No Info header: the bitrate over the bytes, which counts
	 * the encoder delay and padding (40 frames of 1152: 1045 ms). */
	CHECK(read_fix(FIX "tone_noxing.mp3", &t));
	CHECK(t.duration_ms >= 1030 && t.duration_ms <= 1060);

	/* A minute of CBR: the Info header again. */
	CHECK(read_fix(FIX "tone_long.mp3", &t));
	CHECK(t.duration_ms >= 59940 && t.duration_ms <= 60060);

	/* A minute of VBR without a header: an estimate from places all over it. */
	CHECK(read_fix(FIX "tone_long_vbr_noxing.mp3", &t));
	if (t.duration_ms < 57000 || t.duration_ms > 63000)
		fprintf(stderr, "tone_long_vbr_noxing.mp3: %llu ms\n", (unsigned long long)t.duration_ms);
	CHECK(t.duration_ms >= 57000 && t.duration_ms <= 63000);
}

static void test_tags_wav(void) {
	media_tags_t t;
	CHECK(read_fix(FIX "s16_48k.wav", &t));
	CHECK(strcmp(t.codec, "WAV") == 0);
	CHECK(t.bits == 16);
	CHECK(t.rate == 48000);
	CHECK(t.channels == 2);
	CHECK(t.duration_ms == 1000);
	CHECK(t.kbps == 0);
	CHECK(strcmp(t.title, "s16_48k") == 0);
	CHECK(t.artist[0] == '\0' && t.cover_length == 0);
	CHECK(read_fix(FIX "s24_44k.wav", &t));
	CHECK(t.bits == 24);
}

static void test_tags_garbage_fails(void) {
	media_tags_t t;
	char err[128] = "";
	CHECK(!tags_read(FIX "garbage.flac", &t, err, sizeof err));
	CHECK(err[0] != '\0');
	CHECK(t.title[0] == '\0' && t.duration_ms == 0);
}

/* A copy of the first n bytes of fixture name in dir. */
static void write_head(const char *dir, const char *out, const char *name, size_t n, char *path, size_t cap) {
	uint8_t *buf = malloc(n);
	FILE *f = fopen(name, "rb");
	CHECK(buf && f);
	size_t got = buf && f ? fread(buf, 1, n, f) : 0;
	if (f)
		fclose(f);
	write_file(dir, out, buf, got, path, cap);
	free(buf);
}

static void test_tags_id3_truncated(void) {
	/* The second frame claims more bytes than its tag holds: it is not read
	 * (from the audio after the tag), the frame before it is. */
	media_tags_t t;
	CHECK(read_fix(FIX "id3_truncated.mp3", &t));
	CHECK(strcmp(t.title, "D\xC3\xA9j\xC3\xA0 Vu") == 0);
	CHECK(t.artist[0] == '\0' && t.album[0] == '\0');
	CHECK(t.duration_ms >= 940 && t.duration_ms <= 1060);

	/* A file cut inside its tag, in a text frame and in the cover: no audio. */
	char dir[] = "/tmp/r1id3XXXXXX", path[128], err[128];
	CHECK(mkdtemp(dir) != NULL);
	const size_t cuts[] = {40, 1000};
	for (size_t k = 0; k < sizeof cuts / sizeof *cuts; k++) {
		write_head(dir, "cut.mp3", FIX "tagged_v23.mp3", cuts[k], path, sizeof path);
		err[0] = '\0';
		CHECK(!tags_read(path, &t, err, sizeof err));
		CHECK(err[0] != '\0');
		unlink(path);
	}
	rmdir(dir);
}

static void test_tags_cover_past_eof_dropped(void) {
	/* A file cut 10 bytes into its cover never reports that cover: the
	 * readers refuse such a file today, and tags_read's clamp drops a cover
	 * that runs past the end should one ever get through (a regression
	 * guard: it passes with or without the clamp). */
	char dir[] = "/tmp/r1coverXXXXXX", path[128];
	CHECK(mkdtemp(dir) != NULL);
	const char *names[] = {FIX "tagged.m4a", FIX "tagged.flac"};
	for (size_t k = 0; k < sizeof names / sizeof *names; k++) {
		media_tags_t t;
		CHECK(read_fix(names[k], &t));
		CHECK(t.cover_length > 10);
		write_head(dir, "cut", names[k], (size_t)t.cover_offset + 10, path, sizeof path);
		char cut[160], err[128];
		snprintf(cut, sizeof cut, "%s%s", path, strrchr(names[k], '.'));
		CHECK(rename(path, cut) == 0);
		if (tags_read(cut, &t, err, sizeof err))
			CHECK(t.cover_length == 0 && t.cover_offset == 0 && t.cover_mime[0] == '\0');
		else
			CHECK(err[0] != '\0');
		unlink(cut);
	}
	rmdir(dir);
}

/* --- synthetic ID3v2 tags, ahead of tone.mp3's audio --------------------- */

typedef struct {
	uint8_t b[4096];
	size_t n;
} buf_t;

static void put(buf_t *b, const void *p, size_t n) {
	CHECK(b->n + n <= sizeof b->b);
	if (b->n + n <= sizeof b->b) {
		memcpy(b->b + b->n, p, n);
		b->n += n;
	}
}

/* ID3 unsynchronisation: a 0 after each FF that is followed by 111xxxxx or 0,
 * or ends the data. */
static void unsync(const uint8_t *in, size_t n, buf_t *out) {
	for (size_t i = 0; i < n; i++) {
		put(out, in + i, 1);
		if (in[i] == 0xFF && (i + 1 == n || in[i + 1] >= 0xE0 || in[i + 1] == 0))
			put(out, "", 1);
	}
}

/* A frame of version ver (2, 3, 4) with v2.4 format flags fl (written as
 * they are; with the unsynchronisation flag 0x02 the data is unsynchronised). */
static void frame(buf_t *b, int ver, const char *id, const void *data, size_t n, uint8_t fl) {
	buf_t body = {.n = 0};
	if (fl & 0x02)
		unsync(data, n, &body);
	else
		put(&body, data, n);
	size_t sz = body.n;
	if (ver == 2) {
		uint8_t h[6] = {(uint8_t)id[0], (uint8_t)id[1], (uint8_t)id[2], (uint8_t)(sz >> 16), (uint8_t)(sz >> 8), (uint8_t)sz};
		put(b, h, 6);
	} else {
		uint8_t h[10] = {(uint8_t)id[0], (uint8_t)id[1], (uint8_t)id[2], (uint8_t)id[3], 0, 0, 0, 0, 0, fl};
		if (ver == 4) {
			h[4] = sz >> 21 & 127, h[5] = sz >> 14 & 127, h[6] = sz >> 7 & 127, h[7] = sz & 127;
		} else {
			h[4] = (uint8_t)(sz >> 24), h[5] = (uint8_t)(sz >> 16), h[6] = (uint8_t)(sz >> 8), h[7] = (uint8_t)sz;
		}
		put(b, h, 10);
	}
	put(b, body.b, body.n);
}

/* dir/name: an ID3v2.<ver> header with flags, the body, then tone.mp3 after
 * its own (empty) tag. */
static void write_id3(const char *dir, const char *name, int ver, uint8_t flags, const buf_t *body, char *path,
					  size_t cap) {
	static uint8_t tone[64 * 1024];
	FILE *f = fopen(FIX "tone.mp3", "rb");
	CHECK(f != NULL);
	size_t tn = f ? fread(tone, 1, sizeof tone, f) : 0;
	if (f)
		fclose(f);
	CHECK(tn > 10 && tn < sizeof tone && memcmp(tone, "ID3", 3) == 0);
	size_t skip = 10 + ((size_t)tone[6] << 21 | tone[7] << 14 | tone[8] << 7 | tone[9]);
	static uint8_t file[sizeof tone + sizeof((buf_t *)0)->b + 10];
	size_t n = body->n;
	uint8_t h[10] = {'I', 'D', '3', (uint8_t)ver, 0, flags, n >> 21 & 127, n >> 14 & 127, n >> 7 & 127, n & 127};
	memcpy(file, h, 10);
	memcpy(file + 10, body->b, n);
	memcpy(file + 10 + n, tone + skip, tn - skip);
	write_file(dir, name, file, 10 + n + tn - skip, path, cap);
}

static const uint8_t FAKE_JPEG[] = {0xFF, 0xD8, 0xFF, 0xE0, 1, 2, 3, 0xFF, 0xD9};

static void test_tags_id3_synthetic(void) {
	char dir[] = "/tmp/r1id3XXXXXX", path[128];
	CHECK(mkdtemp(dir) != NULL);
	media_tags_t t;
	long tone = tone_len_ms();

	/* v2.2: three-letter frames, UTF-16 little-endian with a BOM, a genre
	 * "(14)", and a PIC with an image format in place of a MIME type. */
	buf_t b = {.n = 0};
	frame(&b, 2, "TT2", "\0Song", 5, 0);
	static const uint8_t tp1[] = {1, 0xFF, 0xFE, 'B', 0, 'e', 0, 'y', 0, 'o', 0, 'n', 0, 'c', 0, 0xE9, 0};
	frame(&b, 2, "TP1", tp1, sizeof tp1, 0);
	frame(&b, 2, "TCO", "\0(14)", 5, 0);
	frame(&b, 2, "TRK", "\0" "7", 2, 0);
	frame(&b, 2, "TYE", "\0" "1999", 5, 0);
	buf_t pic = {.n = 0};
	put(&pic, "\0JPG\3desc\0", 10);
	put(&pic, FAKE_JPEG, sizeof FAKE_JPEG);
	frame(&b, 2, "PIC", pic.b, pic.n, 0);
	put(&b, "\0\0\0\0\0\0\0\0", 8); /* padding */
	write_id3(dir, "v22.mp3", 2, 0, &b, path, sizeof path);
	CHECK(read_fix(path, &t));
	CHECK(strcmp(t.title, "Song") == 0);
	CHECK(strcmp(t.artist, "Beyonc\xC3\xA9") == 0);
	CHECK(strcmp(t.genre, "R&B") == 0);
	CHECK(t.track == 7 && t.year == 1999);
	CHECK(labs((long)t.duration_ms - tone) <= 60);
	check_jpeg_cover(path, &t);
	CHECK(t.cover_length == sizeof FAKE_JPEG);
	unlink(path);

	/* v2.3 unsynchronised as a whole, with an extended header: the text is
	 * read, the cover is not located. UTF-16 big-endian; genre "(17)". */
	b.n = 0;
	put(&b, "\0\0\0\6\0\0\0\0\0\0", 10); /* extended header: size 6, no CRC */
	frame(&b, 3, "TIT2", "\0\xFF\xE9t\xE9", 5, 0); /* ÿété */
	static const uint8_t tpe1[] = {2, 0x54, 0x68, 0, 0}; /* 周 */
	frame(&b, 3, "TPE1", tpe1, sizeof tpe1, 0);
	frame(&b, 3, "TCON", "\0(17)", 5, 0);
	frame(&b, 3, "TPOS", "\0" "2/3", 4, 0);
	pic.n = 0;
	put(&pic, "\0image/jpeg\0\3\0", 14);
	put(&pic, FAKE_JPEG, sizeof FAKE_JPEG);
	frame(&b, 3, "APIC", pic.b, pic.n, 0);
	buf_t u = {.n = 0};
	unsync(b.b, b.n, &u);
	CHECK(u.n > b.n); /* there was something to unsynchronise */
	write_id3(dir, "v23u.mp3", 3, 0xC0, &u, path, sizeof path);
	CHECK(read_fix(path, &t));
	CHECK(strcmp(t.title, "\xC3\xBF\xC3\xA9t\xC3\xA9") == 0);
	CHECK(strcmp(t.artist, "\xE5\x91\xA8") == 0);
	CHECK(strcmp(t.genre, "Rock") == 0);
	CHECK(t.disc == 2);
	CHECK(t.cover_length == 0 && t.cover_offset == 0 && t.cover_mime[0] == '\0');
	CHECK(labs((long)t.duration_ms - tone) <= 60);
	unlink(path);

	/* v2.4 with an extended header; a title unsynchronised by its own flag,
	 * a genre refined in text, a frame with a data length indicator. */
	b.n = 0;
	put(&b, "\0\0\0\6\1\0", 6); /* extended header: size 6 with itself, one flag byte */
	frame(&b, 4, "TIT2", "\0\xFF\xE9t\xE9", 5, 0x02);
	frame(&b, 4, "TCON", "\0(4)Eurodisco", 13, 0);
	frame(&b, 4, "TALB", "\0\0\0\4" "\3Abc", 8, 0x01);
	frame(&b, 4, "TDRC", "\3" "2001-02", 8, 0);
	pic.n = 0;
	put(&pic, "\3image/png\0\3\0", 13);
	static const uint8_t png[] = {0x89, 'P', 'N', 'G', 13, 10, 26, 10};
	put(&pic, png, sizeof png);
	frame(&b, 4, "APIC", pic.b, pic.n, 0);
	write_id3(dir, "v24.mp3", 4, 0x40, &b, path, sizeof path);
	CHECK(read_fix(path, &t));
	CHECK(strcmp(t.title, "\xC3\xBF\xC3\xA9t\xC3\xA9") == 0);
	CHECK(strcmp(t.genre, "Eurodisco") == 0);
	CHECK(strcmp(t.album, "Abc") == 0);
	CHECK(t.year == 2001);
	CHECK(strcmp(t.cover_mime, "image/png") == 0);
	CHECK(t.cover_length == sizeof png);
	FILE *f = fopen(path, "rb");
	uint8_t sig[8] = {0};
	CHECK(f && fseeko(f, (off_t)t.cover_offset, SEEK_SET) == 0 && fread(sig, 1, 8, f) == 8);
	CHECK(memcmp(sig, png, 8) == 0);
	if (f)
		fclose(f);
	unlink(path);

	/* A frame whose size runs past the tag's end, and one with a zero size. */
	b.n = 0;
	frame(&b, 3, "TIT2", "\0One", 4, 0);
	frame(&b, 3, "TALB", "", 0, 0);
	frame(&b, 3, "TPE1", "\0Two", 4, 0);
	b.b[b.n - 7] = 200; /* the low byte of TPE1's size: 4 becomes 200 */
	write_id3(dir, "past.mp3", 3, 0, &b, path, sizeof path);
	CHECK(read_fix(path, &t));
	CHECK(strcmp(t.title, "One") == 0);
	CHECK(t.album[0] == '\0' && t.artist[0] == '\0');
	unlink(path);
	rmdir(dir);
}

static void test_tags_dotfile_title(void) {
	/* A name that starts with a dot has no extension: the whole name is the
	 * title, and the content gives the kind. */
	char dir[] = "/tmp/r1dotXXXXXX", path[128];
	CHECK(mkdtemp(dir) != NULL);
	write_head(dir, ".mp3", FIX "tone.mp3", 1 << 20, path, sizeof path);
	CHECK(media_kind_of(path) == MEDIA_MP3);
	media_tags_t t;
	CHECK(read_fix(path, &t));
	CHECK(strcmp(t.title, ".mp3") == 0);
	unlink(path);
	rmdir(dir);
}

static void check_gain(const media_gain_t *g) {
	CHECK(fabsf(g->track_db - -6.02f) < 0.005f);
	CHECK(fabsf(g->track_peak - 0.5f) < 0.005f);
	CHECK(fabsf(g->album_db - -3.50f) < 0.005f);
	CHECK(fabsf(g->album_peak - 0.75f) < 0.005f);
}

static void test_tags_replaygain_flac(void) {
	media_tags_t t;
	CHECK(read_fix(FIX "rg_tagged.flac", &t));
	check_gain(&t.gain);
}
static void test_tags_replaygain_mp3(void) {
	media_tags_t t;
	CHECK(read_fix(FIX "rg_tagged.mp3", &t));
	check_gain(&t.gain);
}
static void test_tags_replaygain_m4a(void) {
	media_tags_t t;
	CHECK(read_fix(FIX "rg_tagged.m4a", &t));
	check_gain(&t.gain);
}
static void test_tags_replaygain_m4a_other_mean(void) {
	media_tags_t t;
	CHECK(read_fix(FIX "rg_hydrogen.m4a", &t));
	check_gain(&t.gain);
	media_gain_t g;
	CHECK(tags_read_gain(FIX "rg_hydrogen.m4a", &g));
	check_gain(&g);
}
static void test_tags_replaygain_absent_is_nan(void) {
	media_tags_t t;
	CHECK(read_fix(FIX "tagged.m4a", &t));
	CHECK(isnan(t.gain.track_db) && isnan(t.gain.track_peak));
	CHECK(isnan(t.gain.album_db) && isnan(t.gain.album_peak));
}
static void test_tags_aiff(void) {
	media_tags_t t;
	CHECK(read_fix(FIX "tagged.aiff", &t));
	CHECK(strcmp(t.title, "D\xC3\xA9j\xC3\xA0 Vu") == 0);
	CHECK(strcmp(t.artist, "Beyonc\xC3\xA9") == 0);
	CHECK(strcmp(t.album_artist, "Beyonc\xC3\xA9") == 0);
	CHECK(strcmp(t.album, "B'Day") == 0);
	CHECK(strcmp(t.genre, "R&B") == 0);
	CHECK(t.track == 3 && t.disc == 1 && t.year == 2006);
	CHECK(strcmp(t.codec, "AIFF") == 0);
	CHECK(t.rate == 44100 && t.channels == 2 && t.bits == 16);
	CHECK(t.duration_ms == 4000);
	CHECK(t.kbps == 0);
	check_gain(&t.gain);
	media_gain_t g;
	CHECK(tags_read_gain(FIX "tagged.aiff", &g));
	check_gain(&g);
	/* No ID3 chunk: the format alone, no gain, the title from the name. */
	CHECK(read_fix(FIX "s16_44k.aiff", &t));
	CHECK(strcmp(t.codec, "AIFF") == 0 && t.title_from_name);
	CHECK(isnan(t.gain.track_db));
	CHECK(tags_read_gain(FIX "s16_44k.aiff", &g) && isnan(g.track_db));
}
static void test_tags_rg_parse(void) {
	float v = 123;
	CHECK(tags_parse_rg_gain("+1.5 dB", &v) && fabsf(v - 1.5f) < 0.005f);
	CHECK(tags_parse_rg_gain("-6.2dB", &v) && fabsf(v + 6.2f) < 0.005f);
	CHECK(tags_parse_rg_gain(" 64 Db ", &v) && v == 64);
	CHECK(tags_parse_rg_gain("-64", &v) && v == -64);
	const char *bad[] = {"-6,2 dB", "abc", "-99 dB", "nan", "inf", "1 junk", "", "0x1p2", "64.001", "1e1"};
	for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
		v = 123;
		CHECK(!tags_parse_rg_gain(bad[i], &v));
		CHECK(v == 123);
	}
	CHECK(tags_parse_rg_peak("1.2", &v) && fabsf(v - 1.2f) < 0.005f);
	CHECK(tags_parse_rg_peak("16", &v) && v == 16);
	const char *peaks[] = {"0", "-1", "16.01", "nan", "1 dB", "1,2"};
	for (size_t i = 0; i < sizeof peaks / sizeof *peaks; i++)
		CHECK(!tags_parse_rg_peak(peaks[i], &v));
}
static void test_tags_read_gain_matches(void) {
	const char *paths[] = {FIX "rg_tagged.flac", FIX "rg_tagged.mp3", FIX "rg_tagged.m4a",
							 FIX "rg_hydrogen.m4a"};
	for (size_t i = 0; i < sizeof paths / sizeof *paths; i++) {
		media_tags_t t;
		media_gain_t g;
		CHECK(read_fix(paths[i], &t));
		CHECK(tags_read_gain(paths[i], &g));
		check_gain(&g);
		CHECK(g.track_db == t.gain.track_db && g.track_peak == t.gain.track_peak);
		CHECK(g.album_db == t.gain.album_db && g.album_peak == t.gain.album_peak);
	}
	media_gain_t g = {0};
	CHECK(tags_read_gain(FIX "tagged.m4a", &g));
	CHECK(isnan(g.track_db) && isnan(g.track_peak) && isnan(g.album_db) && isnan(g.album_peak));
	CHECK(!tags_read_gain("/nonexistent/missing.mp3", &g));
	CHECK(isnan(g.track_db) && isnan(g.track_peak) && isnan(g.album_db) && isnan(g.album_peak));
}

static void test_tags_gain_needs_no_audio(void) {
	const char *paths[] = {FIX "rg_only.flac", FIX "rg_only.mp3", FIX "rg_only.m4a"};
	for (size_t i = 0; i < sizeof paths / sizeof *paths; i++) {
		media_gain_t g;
		CHECK(tags_read_gain(paths[i], &g));
		check_gain(&g);
		media_tags_t t;
		char err[128];
		CHECK(!tags_read(paths[i], &t, err, sizeof err));
		CHECK(isnan(t.gain.track_db) && isnan(t.gain.track_peak) && isnan(t.gain.album_db) &&
			  isnan(t.gain.album_peak));
	}
}

static void test_tags_gain_id3_encodings(void) {
	char dir[] = "/tmp/r1rgXXXXXX", path[128];
	CHECK(mkdtemp(dir) != NULL);
	for (int enc = 0; enc < 4; enc++) {
		buf_t body = {.n = 0}, text = {.n = 0};
		uint8_t encoding = (uint8_t)enc;
		put(&text, &encoding, 1);
		bool le = enc == 1;
		if (le)
			put(&text, "\xff\xfe", 2);
		const char key[] = "replaygain_TRACK_gain";
		const char value[] = "-6.02 dB";
		for (size_t i = 0; i < sizeof key; i++) {
			uint8_t pair[] = {le ? key[i] : 0, le ? 0 : key[i]};
			if (enc == 1 || enc == 2)
				put(&text, pair, 2);
			else
				put(&text, key + i, 1);
		}
		for (size_t i = 0; i < sizeof value; i++) {
			uint8_t pair[] = {le ? value[i] : 0, le ? 0 : value[i]};
			if (enc == 1 || enc == 2)
				put(&text, pair, 2);
			else
				put(&text, value + i, 1);
		}
		frame(&body, enc < 2 ? 3 : 4, "TXXX", text.b, text.n, 0);
		write_id3(dir, "rg.mp3", enc < 2 ? 3 : 4, 0, &body, path, sizeof path);
		media_tags_t t;
		CHECK(read_fix(path, &t));
		CHECK(fabsf(t.gain.track_db + 6.02f) < 0.005f);
		CHECK(isnan(t.gain.track_peak) && isnan(t.gain.album_db) && isnan(t.gain.album_peak));
		unlink(path);
	}
	rmdir(dir);
}

#define LYR FIX "lyr/"

/* tags_read's has_lyrics for fixture name. */
static bool has_lyrics(const char *name) {
	media_tags_t t;
	return read_fix(name, &t) && t.has_lyrics;
}

/* tags_read_lyrics's text for name equals want (NULL: none). */
static bool lyrics_are(const char *name, const char *want) {
	char *text = (char *)"unset";
	bool ok = tags_read_lyrics(name, &text);
	bool same = want ? ok && text && strcmp(text, want) == 0 : !ok && text == NULL;
	if (!same)
		fprintf(stderr, "tags_read_lyrics %s: %s [%s]\n", name, ok ? "true" : "false", text ? text : "(null)");
	if (ok)
		free(text);
	return same;
}

static void test_has_lyrics(void) {
	CHECK(has_lyrics(LYR "plain.m4a"));
	CHECK(has_lyrics(LYR "plain.flac"));
	CHECK(has_lyrics(LYR "unsynced.flac"));
	CHECK(has_lyrics(LYR "utf16.mp3"));
	CHECK(has_lyrics(LYR "latin1.mp3"));
	CHECK(has_lyrics(LYR "plain.opus"));
	media_tags_t t;
	CHECK(read_fix(LYR "none.m4a", &t));
	CHECK(!t.has_lyrics);
	/* the tag's, not the .lrc's: tags_read does not look beside the file */
	CHECK(has_lyrics(LYR "side.m4a"));
	CHECK(read_fix(LYR "latin.m4a", &t));
	CHECK(!t.has_lyrics);
}

static void test_read_lyrics_tags(void) {
	const char *two = "First line\nSecond line";
	CHECK(lyrics_are(LYR "plain.m4a", two));
	CHECK(lyrics_are(LYR "plain.flac", two));
	CHECK(lyrics_are(LYR "unsynced.flac", two));
	CHECK(lyrics_are(LYR "plain.opus", two));
	CHECK(lyrics_are(LYR "utf16.mp3", "caf\xc3\xa9\n\xe5\x91\xa8\xe6\x9d\xb0\xe4\xbc\xa6"));
	CHECK(lyrics_are(LYR "latin1.mp3", "caf\xc3\xa9"));
	CHECK(lyrics_are(LYR "both.flac", two)); /* LYRICS over the UNSYNCEDLYRICS ahead of it */
	CHECK(lyrics_are(LYR "none.m4a", NULL));
	CHECK(lyrics_are("/nonexistent/x.m4a", NULL));
	CHECK(lyrics_are(NULL, NULL));
}

/* A FLAC's lyrics comment longer than the walk reads at once (LRC_MAX_BYTES and 1 KB): kept, cut to its first
 * LRC_MAX_BYTES on a whole character, as LYRICS and as UNSYNCEDLYRICS. plain.flac with its comment block replaced. */
static void test_read_lyrics_flac_long(void) {
	FILE *src = fopen(LYR "plain.flac", "rb");
	CHECK(src != NULL);
	if (!src)
		return;
	static uint8_t orig[1 << 19];
	size_t on = fread(orig, 1, sizeof orig, src);
	fclose(src);
	/* fLaC, STREAMINFO (to 42), its comment block (to 93), then the padding block and the audio */
	CHECK(on > 93 && on < sizeof orig && orig[42] == 4 && orig[93] == 0x81);
	enum { LINES = 5000, LINE = 16 }; /* 80 KB */
	static uint8_t file[sizeof orig + LINES * LINE + 64];
	char dir[] = "/tmp/r1flyrXXXXXX", path[128];
	CHECK(mkdtemp(dir) != NULL);
	const char *keys[] = {"LYRICS=", "UNSYNCEDLYRICS="};
	for (int k = 0; k < 2; k++) {
		size_t n = 0, klen = strlen(keys[k]);
		memcpy(file, orig, 42);
		n = 42 + 4;
		static const uint8_t counts[8] = {0, 0, 0, 0, 1, 0, 0, 0}; /* no vendor, one comment */
		memcpy(file + n, counts, 8);
		n += 8;
		uint32_t clen = (uint32_t)(klen + LINES * LINE);
		for (int b = 0; b < 4; b++)
			file[n++] = (uint8_t)(clen >> (8 * b));
		memcpy(file + n, keys[k], klen);
		n += klen;
		for (int i = 0; i < LINES; i++, n += LINE) {
			char line[LINE + 1];
			snprintf(line, sizeof line, "\xe5\x91\xa8\xe6\x9d\xb0\xe4\xbc\xa6 %05d\n", i);
			memcpy(file + n, line, LINE);
		}
		uint32_t blen = (uint32_t)(n - 46);
		file[42] = 4, file[43] = (uint8_t)(blen >> 16), file[44] = (uint8_t)(blen >> 8), file[45] = (uint8_t)blen;
		memcpy(file + n, orig + 93, on - 93);
		n += on - 93;
		write_file(dir, "long.flac", file, n, path, sizeof path);
		CHECK(has_lyrics(path));
		char *text = NULL;
		CHECK(tags_read_lyrics(path, &text) && text);
		if (text) {
			size_t len = strlen(text);
			CHECK(strncmp(text, "\xe5\x91\xa8\xe6\x9d\xb0\xe4\xbc\xa6 00000\n\xe5\x91\xa8", 17) == 0);
			CHECK(len > LRC_MAX_BYTES - LINE && len <= LRC_MAX_BYTES);
			CHECK(utf8_valid((const uint8_t *)text, len) && !strstr(text, "\xef\xbf\xbd"));
			free(text);
		}
		unlink(path);
	}
	rmdir(dir);
}

/* An MP3 in dir with a title and one USLT frame of ID3v2.<ver> (frame flags fl, as frame() writes them) whose body
 * is data: tags_read reads it, and its lyrics are want (NULL: none), has_lyrics agreeing. */
static void uslt_is(const char *dir, int ver, uint8_t fl, const void *data, size_t n, const char *want) {
	char path[128];
	buf_t b = {.n = 0};
	frame(&b, ver, "TIT2", "\0Song", 5, 0);
	size_t before = b.n;
	frame(&b, ver, "USLT", data, n, fl);
	if (fl & 0x02)
		CHECK(b.n - before > 10 + n); /* there was something to unsynchronise */
	write_id3(dir, "uslt.mp3", ver, 0, &b, path, sizeof path);
	media_tags_t t;
	CHECK(read_fix(path, &t));
	CHECK(strcmp(t.title, "Song") == 0);
	CHECK(t.has_lyrics == (want != NULL));
	CHECK(lyrics_are(path, want));
	unlink(path);
}

/* USLT bodies made by hand, for id3_lyrics's rarer paths. */
static void test_read_lyrics_uslt(void) {
	char dir[] = "/tmp/r1usltXXXXXX";
	CHECK(mkdtemp(dir) != NULL);
	const char *cafe = "caf\xc3\xa9";
	/* UTF-16 with no byte order mark at all: little-endian */
	static const uint8_t u16[] = {1, 'e', 'n', 'g', 0, 0, 'c', 0, 'a', 0, 'f', 0, 0xe9, 0};
	uslt_is(dir, 3, 0, u16, sizeof u16, cafe);
	/* UTF-16 text with no byte order mark of its own takes its descriptor's (big-endian) */
	static const uint8_t u16d[] = {1, 'e', 'n', 'g', 0xfe, 0xff, 0, 'd', 0, 0, 0, 'c', 0, 'a', 0, 'f', 0, 0xe9};
	uslt_is(dir, 3, 0, u16d, sizeof u16d, cafe);
	/* encoding 3, UTF-8 (a v2.4 encoding) */
	uslt_is(dir, 4, 0, "\3eng\0caf\xc3\xa9", 10, cafe);
	/* v2.4: the frame unsynchronised by its own flag, with a data length indicator ahead of the body */
	static const uint8_t dli[] = {0, 0, 0, 9, 0, 'e', 'n', 'g', 0, 0xff, 0xe9, 't', 0xe9};
	uslt_is(dir, 4, 0x03, dli, sizeof dli, "\xc3\xbf\xc3\xa9t\xc3\xa9");
	/* a descriptor with no end (Latin-1; UTF-16, even and odd): no lyrics, the rest of the tag still read */
	uslt_is(dir, 3, 0, "\0engdesc", 8, NULL);
	uslt_is(dir, 3, 0, "\1engd\0e\0", 8, NULL);
	uslt_is(dir, 3, 0, "\1engd\0e", 7, NULL);
	/* shorter than the encoding and the language */
	uslt_is(dir, 3, 0, "\0en", 3, NULL);
	uslt_is(dir, 3, 0, "\1", 1, NULL);
	rmdir(dir);
}

/* Copy the fixture src to dir/name; the full path goes to path. */
static void copy_fix(const char *src, const char *dir, const char *name, char *path, size_t cap) {
	FILE *f = fopen(src, "rb");
	CHECK(f != NULL);
	if (!f)
		return;
	static uint8_t buf[1 << 20];
	size_t n = fread(buf, 1, sizeof buf, f);
	fclose(f);
	write_file(dir, name, buf, n, path, cap);
}

static void test_read_lyrics_lrc(void) {
	/* the .lrc wins over the tag; Latin-1 is converted */
	CHECK(lyrics_are(LYR "side.m4a", "[00:00.50]one\n[00:01.50]two"));
	CHECK(lyrics_are(LYR "latin.m4a", "caf\xc3\xa9"));
	CHECK(tags_lrc_beside(LYR "latin.m4a") && !tags_lrc_beside(LYR "none.m4a") && !tags_lrc_beside(NULL));

	/* the extension in upper case, and a UTF-8 .lrc with a byte order mark */
	char dir[] = "/tmp/r1lyrXXXXXX", m4a[128], lrc[128];
	CHECK(mkdtemp(dir) != NULL);
	copy_fix(LYR "none.m4a", dir, "Song.m4a", m4a, sizeof m4a);
	CHECK(lyrics_are(m4a, NULL));
	CHECK(!tags_lrc_beside(m4a));
	write_file(dir, "Song.LRC", "[00:01]up", 9, lrc, sizeof lrc);
	CHECK(lyrics_are(m4a, "[00:01]up"));
	CHECK(tags_lrc_beside(m4a)); /* (found by the folder's look-through: /tmp is case-sensitive) */
	unlink(lrc);
	write_file(dir, "Song.Lrc", "\xef\xbb\xbf" "caf\xc3\xa9", 8, lrc, sizeof lrc);
	CHECK(lyrics_are(m4a, "caf\xc3\xa9"));
	unlink(lrc);
	/* UTF-16 with a byte order mark (Windows Notepad's "Unicode"), little- and big-endian: "[00:01]café 周" */
	static const uint8_t le[] = {0xff, 0xfe, '[', 0, '0', 0, '0', 0, ':', 0, '0', 0, '1', 0, ']', 0,
								 'c', 0, 'a', 0, 'f', 0, 0xe9, 0, ' ', 0, 0x68, 0x54, '\r', 0, '\n', 0};
	uint8_t be[sizeof le];
	for (size_t i = 0; i < sizeof le; i += 2)
		be[i] = le[i + 1], be[i + 1] = le[i];
	write_file(dir, "Song.lrc", le, sizeof le, lrc, sizeof lrc);
	CHECK(lyrics_are(m4a, "[00:01]caf\xc3\xa9 \xe5\x91\xa8"));
	unlink(lrc);
	write_file(dir, "Song.lrc", be, sizeof be, lrc, sizeof lrc);
	CHECK(lyrics_are(m4a, "[00:01]caf\xc3\xa9 \xe5\x91\xa8"));
	unlink(lrc);
	/* an empty .lrc leaves the tag's, as does one of whitespace alone or a UTF-16 one of only its byte order mark */
	char tagged[128];
	copy_fix(LYR "plain.m4a", dir, "t.m4a", tagged, sizeof tagged);
	write_file(dir, "t.lrc", "", 0, lrc, sizeof lrc);
	CHECK(lyrics_are(tagged, "First line\nSecond line"));
	CHECK(tags_lrc_beside(tagged)); /* (it is there, if empty) */
	unlink(lrc);
	write_file(dir, "t.lrc", " \r\n\t\n", 5, lrc, sizeof lrc);
	CHECK(lyrics_are(tagged, "First line\nSecond line"));
	unlink(lrc);
	write_file(dir, "t.lrc", "\xff\xfe \0\n\0", 6, lrc, sizeof lrc);
	CHECK(lyrics_are(tagged, "First line\nSecond line"));
	unlink(lrc);
	unlink(tagged);
	unlink(m4a);
	rmdir(dir);
}

static void test_read_lyrics_cap(void) {
	char dir[] = "/tmp/r1lyrcapXXXXXX", m4a[128], lrc[128];
	CHECK(mkdtemp(dir) != NULL);
	copy_fix(LYR "none.m4a", dir, "big.m4a", m4a, sizeof m4a);
	/* 200 KB of synced lines of 13 bytes, each with a two-byte character: after the 5-byte first line, the cut at
	 * 65536 bytes falls inside one (65531 = 13 * 5040 + 11), which must not make the text read as Latin-1 */
	size_t sz = 200 * 1024, o = 0;
	char *big = malloc(sz + 32);
	CHECK(big != NULL);
	if (!big)
		return;
	o += (size_t)sprintf(big, "[t:]\n");
	for (int i = 0; o < sz; i++)
		o += (size_t)sprintf(big + o, "[00:%02d]caf\xc3\xa9\n", i % 60);
	write_file(dir, "big.lrc", big, o, lrc, sizeof lrc);
	free(big);
	char *text = NULL;
	CHECK(tags_read_lyrics(m4a, &text));
	CHECK(text && strlen(text) <= LRC_MAX_BYTES);
	static const char head[] = "[t:]\n[00:00]caf\xc3\xa9\n";
	CHECK(text && strncmp(text, head, sizeof head - 1) == 0);
	free(text);
	unlink(lrc);
	unlink(m4a);
	rmdir(dir);
}

/* --- a book's series ------------------------------------------------------ */

#define SER FIX "series/"

static void check_series(const char *path, const char *name, const char *part) {
	media_tags_t t;
	CHECK(read_fix(path, &t));
	if (strcmp(t.series, name) != 0 || strcmp(t.series_part, part) != 0) {
		fprintf(stderr, "%s: series \"%s\" \"%s\", want \"%s\" \"%s\"\n", path, t.series, t.series_part, name, part);
		CHECK(!"series");
	}
}

static void test_tags_series_mp4(void) {
	check_series(SER "mvn.m4b", "The First Law", "2"); /* ©mvn + ©mvi over its ©grp */
	check_series(SER "free.m4b", "Malazan", "1.5");     /* freeform SERIES + series-part, two means */
	check_series(SER "grp.m4b", "The Heroes Set", "");  /* ©grp alone: a name, no number */
}

static void test_tags_series_vorbis(void) {
	check_series(SER "series.flac", "Dune", "2/5"); /* over its GROUPING */
	check_series(SER "movement.flac", "Mistborn", "3");
	check_series(SER "none.flac", "", "");
}

/* A TXXX of encoding 0: description, NUL, value. */
static void txxx(buf_t *b, int ver, const char *desc, const char *value) {
	buf_t body = {.n = 0};
	put(&body, "", 1);
	put(&body, desc, strlen(desc) + 1);
	put(&body, value, strlen(value));
	frame(b, ver, ver == 2 ? "TXX" : "TXXX", body.b, body.n, 0);
}

/* A text frame of encoding 0. */
static void text_frame(buf_t *b, int ver, const char *id, const char *value) {
	buf_t body = {.n = 0};
	put(&body, "", 1);
	put(&body, value, strlen(value));
	frame(b, ver, id, body.b, body.n, 0);
}

static void test_tags_series_id3(void) {
	char dir[] = "/tmp/r1serXXXXXX", path[128];
	CHECK(mkdtemp(dir) != NULL);
	buf_t b = {.n = 0};
	/* v2.4: the movement over a TIT1 met first */
	text_frame(&b, 4, "TIT1", "Grp");
	text_frame(&b, 4, "MVNM", "Wheel");
	text_frame(&b, 4, "MVIN", "4/14");
	write_id3(dir, "v24.mp3", 4, 0, &b, path, sizeof path);
	check_series(path, "Wheel", "4/14");
	unlink(path);
	/* v2.3: TXXX SERIES and series-part (any case) over a GRP1 */
	b.n = 0;
	txxx(&b, 3, "SERIES", "Expanse");
	txxx(&b, 3, "series-part", "7");
	text_frame(&b, 3, "GRP1", "x");
	write_id3(dir, "v23.mp3", 3, 0, &b, path, sizeof path);
	check_series(path, "Expanse", "7");
	unlink(path);
	/* v2.3: a TIT1 alone */
	b.n = 0;
	text_frame(&b, 3, "TIT1", "Only Group");
	write_id3(dir, "tit1.mp3", 3, 0, &b, path, sizeof path);
	check_series(path, "Only Group", "");
	unlink(path);
	/* v2.2: TXX SERIES */
	b.n = 0;
	txxx(&b, 2, "SERIES", "Old");
	write_id3(dir, "v22.mp3", 2, 0, &b, path, sizeof path);
	check_series(path, "Old", "");
	unlink(path);
	rmdir(dir);
}

#define NAME(t, r, s) tags_series_name(t, r, s, strlen(s))
#define PART(t, r, s) tags_series_part(t, r, s, strlen(s))

static void test_tags_series_priority(void) {
	media_tags_t t;
	/* grouping, then the movement: the movement wins */
	memset(&t, 0, sizeof t);
	NAME(&t, 2, "Group");
	NAME(&t, 0, "Movement");
	PART(&t, 0, "3");
	tags_series_finish(&t);
	CHECK(strcmp(t.series, "Movement") == 0 && strcmp(t.series_part, "3") == 0);
	/* the movement, then grouping: the movement is kept */
	memset(&t, 0, sizeof t);
	NAME(&t, 0, "Movement");
	NAME(&t, 2, "Group");
	tags_series_finish(&t);
	CHECK(strcmp(t.series, "Movement") == 0 && t.series_part[0] == '\0');
	/* a rank's first value wins; a part given before its name is kept */
	memset(&t, 0, sizeof t);
	PART(&t, 0, " 1.5 ");
	PART(&t, 0, "9");
	NAME(&t, 0, "First");
	NAME(&t, 0, "Second");
	tags_series_finish(&t);
	CHECK(strcmp(t.series, "First") == 0 && strcmp(t.series_part, "1.5") == 0);
	/* an empty rank-0 name falls through to rank 1, with rank 1's part */
	memset(&t, 0, sizeof t);
	NAME(&t, 0, "  ");
	PART(&t, 0, "4");
	NAME(&t, 1, "Rank One");
	PART(&t, 1, "2");
	tags_series_finish(&t);
	CHECK(strcmp(t.series, "Rank One") == 0 && strcmp(t.series_part, "2") == 0);
	/* a part with no name anywhere: nothing */
	memset(&t, 0, sizeof t);
	PART(&t, 0, "4");
	PART(&t, 3, "5");
	tags_series_finish(&t);
	CHECK(t.series[0] == '\0' && t.series_part[0] == '\0');
	/* a long part is cut on a character boundary: 30 bytes and a two-byte character */
	memset(&t, 0, sizeof t);
	NAME(&t, 1, "Long");
	PART(&t, 1, "123456789012345678901234567890\xc3\xa9");
	tags_series_finish(&t);
	CHECK(strcmp(t.series_part, "123456789012345678901234567890") == 0);
	/* out-of-range ranks are ignored */
	memset(&t, 0, sizeof t);
	NAME(&t, -1, "Below");
	NAME(&t, 4, "Above");
	tags_series_finish(&t);
	CHECK(t.series[0] == '\0');
}

#undef NAME
#undef PART

void run_tags_tests(void) {
	RUN(test_tags_gain_needs_no_audio);
	RUN(test_tags_gain_id3_encodings);
	RUN(test_tags_replaygain_flac);
	RUN(test_tags_replaygain_mp3);
	RUN(test_tags_replaygain_m4a);
	RUN(test_tags_replaygain_m4a_other_mean);
	RUN(test_tags_replaygain_absent_is_nan);
	RUN(test_tags_aiff);
	RUN(test_tags_rg_parse);
	RUN(test_tags_read_gain_matches);
	RUN(test_media_kind_sniff);
	RUN(test_sniffed_files_play);
	RUN(test_sniff_refuses_other_data);
	RUN(test_media_kind_aiff_sniff);
	RUN(test_decoder_open_sniffs_extensionless);
	RUN(test_decoder_open_missing_reports_errno);
	RUN(test_tags_mp4_fields);
	RUN(test_tags_mp4_duration_matches_decoder);
	RUN(test_tags_mp4_fragmented_mehd);
	RUN(test_tags_mp4_skips_sample_tables);
	RUN(test_tags_mp4_reads_little);
	RUN(test_tags_invalid_utf8_replaced);
	RUN(test_tags_title_falls_back_to_name);
	RUN(test_tags_other_kinds_unsupported);
	RUN(test_tags_id3v1_genre);
	RUN(test_tags_flac_fields);
	RUN(test_tags_id3_encodings);
	RUN(test_tags_id3v1_fallback);
	RUN(test_tags_mp3_duration);
	RUN(test_tags_wav);
	RUN(test_tags_garbage_fails);
	RUN(test_tags_id3_truncated);
	RUN(test_tags_cover_past_eof_dropped);
	RUN(test_tags_id3_synthetic);
	RUN(test_tags_dotfile_title);
	RUN(test_has_lyrics);
	RUN(test_read_lyrics_tags);
	RUN(test_read_lyrics_flac_long);
	RUN(test_read_lyrics_uslt);
	RUN(test_read_lyrics_lrc);
	RUN(test_read_lyrics_cap);
	RUN(test_tags_series_mp4);
	RUN(test_tags_series_vorbis);
	RUN(test_tags_series_id3);
	RUN(test_tags_series_priority);
}
