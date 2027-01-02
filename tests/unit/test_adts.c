#define _GNU_SOURCE /* fopencookie */
#include "src/decoders/decoder.h"
#include "src/decoders/source.h"
#include "src/decoders/tags.h"
#include "test.h"

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Raw AAC (ADTS) files: src/decoders/dec_adts.c with a file, and its tags. The fixtures are test_decoders.c's live
 * streams: radio.aac (AAC-LC, 20 s, 44.1 kHz stereo) and radio_he.aac (HE-AAC, 2 s, core rate 22,050 Hz). The damaged
 * and tagged ones are made here from their frames. */

#define FIX "build/fixtures/"
#define MAX_BYTES (12u << 20)

typedef struct {
	uint8_t *b;
	size_t n;
} bytes_t;

static char dir[] = "/tmp/r1adtsXXXXXX";

static const char *tmp_path(const char *name) {
	static char path[128];
	snprintf(path, sizeof path, "%s/%s", dir, name);
	return path;
}

static bytes_t load(const char *name) {
	char path[256];
	snprintf(path, sizeof path, FIX "%s", name);
	bytes_t d = {malloc(MAX_BYTES), 0};
	FILE *f = fopen(path, "rb");
	CHECK(f != NULL && d.b != NULL);
	if (f && d.b)
		d.n = fread(d.b, 1, MAX_BYTES, f);
	if (f)
		fclose(f);
	return d;
}

static void add(bytes_t *d, const void *p, size_t n) {
	CHECK(d->n + n <= MAX_BYTES);
	if (d->n + n > MAX_BYTES)
		return;
	memcpy(d->b + d->n, p, n);
	d->n += n;
}

static void save(const char *name, const bytes_t *d) {
	FILE *f = fopen(tmp_path(name), "wb");
	CHECK(f && fwrite(d->b, 1, d->n, f) == d->n);
	if (f)
		fclose(f);
}

static size_t frame_len(const uint8_t *h) {
	return (size_t)(h[3] & 3) << 11 | (size_t)h[4] << 3 | h[5] >> 5;
}

/* The offset of frame k of a clean stream (its end, when k is its frame count). */
static size_t frame_at(const bytes_t *d, int k) {
	size_t at = 0;
	while (k-- > 0 && at + 7 <= d->n)
		at += frame_len(d->b + at);
	return at;
}

static int frame_count(const bytes_t *d) {
	int k = 0;
	for (size_t at = 0; at + 7 <= d->n; at += frame_len(d->b + at))
		k++;
	return k;
}

typedef struct {
	int32_t *pcm; /* stereo */
	long frames;
	int errors;
	audio_format_t fmt;
	bool ok;
} pcm_t;

static pcm_t decode_from(decoder_t *d, audio_format_t fmt) {
	pcm_t r = {.fmt = fmt, .ok = d != NULL};
	long cap = 0, n;
	while (d && fmt.channels == 2) {
		if (r.frames + 4096 > cap) {
			cap = cap ? cap * 2 : 1 << 18;
			r.pcm = realloc(r.pcm, (size_t)cap * 2 * sizeof *r.pcm);
		}
		n = decoder_read(d, r.pcm + r.frames * 2, 4096);
		if (n < 0)
			r.errors++;
		if (n <= 0)
			break;
		r.frames += n;
	}
	decoder_close(d);
	return r;
}

static pcm_t decode_path(const char *path) {
	char err[128] = "";
	audio_format_t fmt = {0};
	decoder_t *d = decoder_open(path, &fmt, err, sizeof err);
	if (!d)
		fprintf(stderr, "%s: %s\n", path, err);
	return decode_from(d, fmt);
}

static double rms_diff(const int32_t *a, const int32_t *b, long frames) {
	double sum = 0;
	for (long i = 0; i < frames * 2; i++) {
		double e = ((double)a[i] - (double)b[i]) / 2147483648.0;
		sum += e * e;
	}
	return sqrt(sum / (double)(frames * 2));
}

/* A seek to `at` in d reads on as `whole` does from there: closer than
 * noise. (Bit for bit it is not always: the noise bands of the AAC's are made
 * up by a generator whose state is the whole past's.) */
static void check_lands(decoder_t *d, const pcm_t *whole, uint64_t at, const char *what) {
	static int32_t buf[8192 * 2];
	CHECK(decoder_seek(d, at));
	long got = 0, n;
	while (got < 8192 && (n = decoder_read(d, buf + got * 2, 8192 - got)) > 0)
		got += n;
	long want = whole->frames - (long)at < 8192 ? whole->frames - (long)at : 8192;
	double e = got == want && want > 0 ? rms_diff(buf, whole->pcm + at * 2, want) : 0;
	if (got != want || e >= 1e-3)
		fprintf(stderr, "%s: seek to %llu: %ld frames (want %ld), rms diff %g\n", what, (unsigned long long)at, got, want, e);
	CHECK(got == want && e < 1e-3);
}

/* The file at path plays to its length and seeks exactly, forwards, backwards and at its ends. */
static pcm_t check_seeks(const char *path) {
	pcm_t w = decode_path(path);
	CHECK(w.ok && w.errors == 0 && w.fmt.total_frames == (uint64_t)w.frames);
	char err[128];
	audio_format_t fmt;
	decoder_t *d = decoder_open(path, &fmt, err, sizeof err);
	CHECK(d != NULL);
	if (d && w.frames > 30000) {
		uint64_t end = (uint64_t)w.frames;
		const uint64_t at[] = {end / 2, 0, 1, 1023, 1024, 2048, 4097, 10000, end / 2 + 1, end - 10000, end - 2048,
							   end - 1, end / 3, end / 4 + 7, 3000, 0};
		for (size_t k = 0; k < sizeof at / sizeof *at; k++)
			check_lands(d, &w, at[k], path);
		int32_t s[2];
		CHECK(decoder_seek(d, end) && decoder_read(d, s, 1) == 0);
		CHECK(!decoder_seek(d, end + 1));
		check_lands(d, &w, 5000, path);
	}
	decoder_close(d);
	return w;
}

static FILE *live_open(const char *path, bool *lost, char *err, size_t errlen) {
	(void)err, (void)errlen;
	*lost = false;
	char name[256];
	snprintf(name, sizeof name, FIX "%s", path + strlen("adtslive:"));
	return fopen(name, "rb");
}

static bool live_lost(FILE *f) {
	return ferror(f) != 0;
}

static media_kind_t live_kind(FILE *f) {
	(void)f;
	return MEDIA_ADTS;
}

/* A file is, sample for sample, what the same bytes are from a station, where
 * fdk finds the frames by itself; and the station still has no length. */
static void test_adts_file_is_the_stream(void) {
	static const decoder_source_t src = {
		.prefix = "adtslive:", .live = true, .open = live_open, .lost = live_lost, .kind = live_kind};
	const char *names[] = {"radio.aac", "radio_he.aac"};
	for (size_t k = 0; k < 2; k++) {
		char path[256], err[128];
		audio_format_t fmt = {0};
		decoder_add_source(&src);
		snprintf(path, sizeof path, "adtslive:%s", names[k]);
		decoder_t *d = decoder_open(path, &fmt, err, sizeof err);
		CHECK(d && fmt.total_frames == 0 && !decoder_seek(d, 0));
		pcm_t live = decode_from(d, fmt);
		decoder_add_source(NULL);
		snprintf(path, sizeof path, FIX "%s", names[k]);
		pcm_t file = decode_path(path);
		CHECK(live.frames > 0 && live.frames == file.frames && live.fmt.rate == file.fmt.rate);
		CHECK(live.frames == file.frames && memcmp(live.pcm, file.pcm, (size_t)live.frames * 2 * sizeof *live.pcm) == 0);
		free(live.pcm);
		free(file.pcm);
	}
}

static void test_adts_seeks(void) {
	pcm_t w = check_seeks(FIX "radio.aac");
	CHECK(w.fmt.rate == 44100 && w.fmt.channels == 2 && w.fmt.bits == 16);
	bytes_t s = load("radio.aac");
	CHECK(w.frames == frame_count(&s) * 1024L);
	free(s.b);
	free(w.pcm);
}

/* HE-AAC: 2,048 frames at twice the headers' rate for each of theirs, in line with ffmpeg's decode. */
static void test_adts_he_seeks(void) {
	pcm_t w = check_seeks(FIX "radio_he.aac"), ref = decode_path(FIX "he_aac_ref.wav");
	CHECK(w.fmt.rate == 44100 && w.fmt.channels == 2);
	bytes_t s = load("radio_he.aac");
	CHECK(w.frames == frame_count(&s) * 2048L);
	long n = w.frames < ref.frames ? w.frames : ref.frames;
	CHECK(n > 88200 && rms_diff(w.pcm, ref.pcm, n) < 1e-3);
	free(s.b);
	free(w.pcm);
	free(ref.pcm);
}

static void put_text(uint8_t **p, const char *id, const char *text) {
	size_t n = strlen(text) + 1;
	memcpy(*p, id, 4);
	(*p)[4] = (*p)[5] = (*p)[6] = (*p)[8] = (*p)[9] = (*p)[10] = 0;
	(*p)[7] = (uint8_t)n;
	memcpy(*p + 11, text, n - 1);
	*p += 10 + n;
}

/* An ID3v2.3 tag with a title, an artist and lyrics, then padding (zeros), 300 bytes in all. */
static void add_id3(bytes_t *d) {
	uint8_t t[300] = {'I', 'D', '3', 3, 0, 0, 0, 0, 290 >> 7, 290 & 0x7f}, *p = t + 10;
	put_text(&p, "TIT2", "Title");
	put_text(&p, "TPE1", "Artist");
	put_text(&p, "TALB", "Album");
	static const uint8_t uslt[] = {'U', 'S', 'L', 'T', 0, 0, 0, 8, 0, 0, 0, 'e', 'n', 'g', 0, 'L', 'a', '!'};
	memcpy(p, uslt, sizeof uslt);
	add(d, t, sizeof t);
}

static void add_id3v1(bytes_t *d, const char *title) {
	uint8_t t[128] = "TAG";
	memcpy(t + 3, title, strlen(title));
	t[127] = 255;
	add(d, t, sizeof t);
}

static void test_adts_tags(void) {
	static const struct {
		const char *name;
		uint64_t ms;
		uint32_t kbps_min, kbps_max;
	} c[] = {{"radio.aac", 20000, 100, 145}, {"radio_he.aac", 2000, 40, 60}};
	for (size_t k = 0; k < 2; k++) {
		char path[256], err[128] = "";
		snprintf(path, sizeof path, FIX "%s", c[k].name);
		media_tags_t t;
		CHECK(tags_read(path, &t, err, sizeof err));
		CHECK(strcmp(t.codec, "AAC") == 0 && t.rate == 44100 && t.channels == 2 && t.bits == 0);
		CHECK(t.duration_ms >= c[k].ms && t.duration_ms < c[k].ms + 250);
		CHECK(t.kbps >= c[k].kbps_min && t.kbps <= c[k].kbps_max);
		CHECK(t.title_from_name && strncmp(t.title, "radio", 5) == 0);
		pcm_t w = decode_path(path);
		CHECK(t.duration_ms == (uint64_t)w.frames * 1000 / 44100);
		free(w.pcm);
	}
	/* An ID3v2 tag before, and an ID3v1 after, which adds nothing to it. */
	bytes_t s = load("radio.aac"), d = {malloc(MAX_BYTES), 0};
	pcm_t plain = decode_path(FIX "radio.aac");
	add_id3(&d);
	add(&d, s.b, s.n);
	add_id3v1(&d, "Old");
	save("tagged.aac", &d);
	media_tags_t t;
	char err[128], *text = NULL;
	CHECK(tags_read(tmp_path("tagged.aac"), &t, err, sizeof err));
	CHECK(strcmp(t.title, "Title") == 0 && strcmp(t.artist, "Artist") == 0 && strcmp(t.album, "Album") == 0);
	CHECK(t.has_lyrics && t.duration_ms == (uint64_t)plain.frames * 1000 / 44100);
	CHECK(tags_read_lyrics(tmp_path("tagged.aac"), &text) && text && strcmp(text, "La!") == 0);
	free(text);
	media_gain_t g;
	CHECK(tags_read_gain(tmp_path("tagged.aac"), &g) && isnan(g.track_db));
	pcm_t w = check_seeks(tmp_path("tagged.aac"));
	CHECK(w.frames == plain.frames && memcmp(w.pcm, plain.pcm, (size_t)w.frames * 2 * sizeof *w.pcm) == 0);
	free(w.pcm);
	/* ID3v1 alone. */
	d.n = 0;
	add(&d, s.b, s.n);
	add_id3v1(&d, "Old");
	save("v1.aac", &d);
	CHECK(tags_read(tmp_path("v1.aac"), &t, err, sizeof err) && strcmp(t.title, "Old") == 0);
	w = decode_path(tmp_path("v1.aac"));
	CHECK(w.frames == plain.frames && w.errors == 0);
	free(w.pcm);
	free(plain.pcm);
	free(s.b);
	free(d.b);
}

/* What the name and the contents say between them. */
static void test_adts_kinds(void) {
	CHECK(media_kind_of(FIX "radio.aac") == MEDIA_ADTS && decoder_supported_path("/x/A.AAC"));
	bytes_t d = load("radio.aac");
	save("noext", &d);
	CHECK(media_kind_of(tmp_path("noext")) == MEDIA_ADTS);
	free(d.b);
	static const struct {
		const char *src;
		media_kind_t kind;
	} c[] = {{"aac_44k.m4a", MEDIA_MP4}, {"alac_s16_44k.m4a", MEDIA_MP4}, {"tone.mp3", MEDIA_MP3}};
	for (size_t k = 0; k < sizeof c / sizeof *c; k++) {
		char path[256];
		d = load(c[k].src);
		save("other.aac", &d);
		free(d.b);
		CHECK(media_kind_of(tmp_path("other.aac")) == c[k].kind);
		snprintf(path, sizeof path, FIX "%s", c[k].src);
		pcm_t a = decode_path(path), b = decode_path(tmp_path("other.aac"));
		CHECK(a.frames > 0 && a.frames == b.frames && a.fmt.total_frames == b.fmt.total_frames);
		free(a.pcm);
		free(b.pcm);
	}
	/* Nothing AAC in it: the name's kind, which then does not open. */
	d = load("garbage.ogg");
	save("garbage.aac", &d);
	d.n = 0;
	save("empty.aac", &d);
	free(d.b);
	const char *bad[] = {"garbage.aac", "empty.aac"};
	for (size_t k = 0; k < 2; k++) {
		char err[128] = "";
		media_tags_t t;
		audio_format_t fmt;
		CHECK(media_kind_of(tmp_path(bad[k])) == MEDIA_ADTS);
		CHECK(decoder_open(tmp_path(bad[k]), &fmt, err, sizeof err) == NULL && strcmp(err, "not a valid AAC stream") == 0);
		CHECK(!tags_read(tmp_path(bad[k]), &t, err, sizeof err));
	}
}

/* The samples of `whole` from frame `from` and of `w` from `at`, n of them, agree. */
static void check_same(const pcm_t *w, long at, const pcm_t *whole, long from, long n, const char *what) {
	bool there = at + n <= w->frames && from + n <= whole->frames;
	double e = there ? rms_diff(w->pcm + at * 2, whole->pcm + from * 2, n) : 1;
	if (e >= 1e-3)
		fprintf(stderr, "%s: rms diff %g at %ld\n", what, e, at);
	CHECK(e < 1e-3);
}

/* Junk before, between and after the frames takes no time; a frame cut short,
 * at the end or part way, is left out. */
static void test_adts_damage(void) {
	bytes_t s = load("radio.aac"), d = {malloc(MAX_BYTES), 0};
	pcm_t plain = decode_path(FIX "radio.aac");
	int frames = frame_count(&s);
	size_t mid = frame_at(&s, 400);
	/* Junk with sync words in it, at both the sizes a window has to cope with. */
	static uint8_t junk[200000];
	uint32_t r = 7;
	for (size_t k = 0; k < sizeof junk; k++)
		junk[k] = (uint8_t)((r = r * 1664525u + 1013904223u) >> 24);
	for (size_t k = 50; k + 7 < sizeof junk; k += 997)
		memcpy(junk + k, s.b, 7);
	const size_t sizes[] = {1, 300, sizeof junk};
	for (size_t k = 0; k < 3; k++) {
		d.n = 0;
		add(&d, junk, k == 2 ? 20000 : sizes[k]);
		add(&d, s.b, mid);
		add(&d, junk, sizes[k]);
		add(&d, s.b + mid, s.n - mid);
		add(&d, "APETAGEX", 8);
		add(&d, junk, sizes[k]);
		save("junk.aac", &d);
		pcm_t w = check_seeks(tmp_path("junk.aac"));
		CHECK(w.frames == plain.frames);
		check_same(&w, 0, &plain, 0, plain.frames, "junk");
		free(w.pcm);
	}
	/* A file cut in its last frame, and (a recording) started inside one. */
	d.n = 0;
	add(&d, s.b, frame_at(&s, 500) + 100);
	save("cut.aac", &d);
	pcm_t w = check_seeks(tmp_path("cut.aac"));
	CHECK(w.frames == 500 * 1024);
	free(w.pcm);
	d.n = 0;
	add(&d, s.b + frame_at(&s, 100) + 50, s.n - frame_at(&s, 100) - 50);
	save("joined.aac", &d);
	w = check_seeks(tmp_path("joined.aac"));
	CHECK(w.frames == (frames - 101) * 1024L);
	check_same(&w, 2048, &plain, 103 * 1024, 50000, "joined");
	free(w.pcm);
	/* Bytes lost from the middle of a frame: that one goes. */
	d.n = 0;
	add(&d, s.b, mid + 60);
	add(&d, s.b + frame_at(&s, 401), s.n - frame_at(&s, 401));
	save("lost.aac", &d);
	w = check_seeks(tmp_path("lost.aac"));
	CHECK(w.frames == (frames - 1) * 1024L);
	check_same(&w, 410 * 1024, &plain, 411 * 1024, 50000, "lost");
	free(w.pcm);
	/* A frame whose data is wrong keeps its time, wherever it is. */
	for (int k = 0; k < 2; k++) {
		int bad = k ? 400 : 0;
		d.n = 0;
		add(&d, s.b, s.n);
		for (int j = bad; j < bad + 3; j++) {
			size_t at = frame_at(&s, j);
			memset(d.b + at + 7, 0xff, frame_len(s.b + at) - 7);
		}
		save("bad.aac", &d);
		w = decode_path(tmp_path("bad.aac"));
		CHECK(w.frames == plain.frames && w.errors == 0 && w.fmt.total_frames == (uint64_t)w.frames);
		char err[128];
		audio_format_t fmt;
		decoder_t *dec = decoder_open(tmp_path("bad.aac"), &fmt, err, sizeof err);
		check_lands(dec, &w, 500 * 1024 + 9, "past bad data");
		check_lands(dec, &w, (uint64_t)(bad + 10) * 1024, "after bad data");
		CHECK(decoder_seek(dec, 0));
		check_lands(dec, &w, 0, "from the start");
		decoder_close(dec);
		check_same(&w, (bad + 10) * 1024, &plain, (bad + 10) * 1024, 50000, "bad data");
		free(w.pcm);
	}
	free(plain.pcm);
	free(s.b);
	free(d.b);
}

/* Frames of several raw data blocks, 1 to 4 by turns: the same sound as with one each. */
static void test_adts_blocks(void) {
	bytes_t s = load("radio.aac"), d = {malloc(MAX_BYTES), 0};
	pcm_t plain = decode_path(FIX "radio.aac");
	int frames = frame_count(&s);
	for (int k = 0, n = 1; k < frames; k += n, n = n % 4 + 1) {
		if (n > frames - k)
			n = frames - k;
		size_t from = frame_at(&s, k), to = frame_at(&s, k + n), bytes = to - from - 7 * (size_t)(n - 1);
		uint8_t h[7];
		CHECK(s.b[from + 1] & 1); /* no CRC */
		memcpy(h, s.b + from, 7);
		h[3] = (uint8_t)((h[3] & ~3) | bytes >> 11);
		h[4] = (uint8_t)(bytes >> 3);
		h[5] = (uint8_t)((h[5] & 31) | (bytes & 7) << 5);
		h[6] = (uint8_t)((h[6] & ~3) | (n - 1));
		add(&d, h, 7);
		for (int j = k; j < k + n; j++) {
			size_t at = frame_at(&s, j);
			add(&d, s.b + at + 7, frame_len(s.b + at) - 7);
		}
	}
	save("blocks.aac", &d);
	pcm_t w = check_seeks(tmp_path("blocks.aac"));
	CHECK(w.frames == plain.frames && memcmp(w.pcm, plain.pcm, (size_t)w.frames * 2 * sizeof *w.pcm) == 0);
	free(w.pcm);
	free(plain.pcm);
	free(s.b);
	free(d.b);
}

/* A file written over is indexed anew, not taken for the one before. */
static void test_adts_kept_index_is_the_files(void) {
	bytes_t s = load("radio.aac");
	save("again.aac", &s);
	pcm_t a = decode_path(tmp_path("again.aac")), b = decode_path(tmp_path("again.aac"));
	CHECK(a.frames == b.frames && a.fmt.total_frames == b.fmt.total_frames);
	s.n = frame_at(&s, 300);
	save("again.aac", &s);
	pcm_t c = decode_path(tmp_path("again.aac"));
	CHECK(c.frames == 300 * 1024 && c.fmt.total_frames == 300 * 1024);
	free(a.pcm);
	free(b.pcm);
	free(c.pcm);
	free(s.b);
}

/* A file in memory that counts what is read of it, and can fail from a byte on. */
typedef struct {
	const bytes_t *d;
	size_t pos, count, bad;
} mem_t;

static ssize_t mem_read(void *cookie, char *buf, size_t n) {
	mem_t *m = cookie;
	if (m->pos >= m->bad) {
		errno = EIO;
		return -1;
	}
	size_t end = m->d->n < m->bad ? m->d->n : m->bad;
	n = m->pos + n > end ? (end > m->pos ? end - m->pos : 0) : n;
	memcpy(buf, m->d->b + m->pos, n);
	m->pos += n;
	m->count += n;
	return (ssize_t)n;
}

static int mem_seek(void *cookie, off64_t *off, int whence) {
	mem_t *m = cookie;
	*off += whence == SEEK_SET ? 0 : whence == SEEK_CUR ? (off64_t)m->pos : (off64_t)m->d->n;
	m->pos = (size_t)*off;
	return 0;
}

static decoder_t *mem_open(mem_t *m, audio_format_t *fmt) {
	FILE *f = fopencookie(m, "rb", (cookie_io_functions_t){.read = mem_read, .seek = mem_seek});
	char err[128];
	return f ? decoder_open_stream(f, "mem.aac", fmt, err, sizeof err) : NULL;
}

/* A long file (its index thinned): the open reads it once, a seek a few
 * windows of it. */
static void test_adts_long_file_seeks_read_little(void) {
	bytes_t s = load("radio.aac"), d = {malloc(MAX_BYTES), 0};
	for (int k = 0; k < 11; k++)
		add(&d, s.b, s.n);
	mem_t m = {.d = &d, .bad = SIZE_MAX};
	audio_format_t fmt;
	decoder_t *dec = mem_open(&m, &fmt);
	CHECK(dec != NULL && fmt.total_frames == (uint64_t)frame_count(&d) * 1024 && fmt.total_frames / 1024 > 2 * 4096);
	CHECK(m.count < d.n + 300000);
	pcm_t w = decode_from(mem_open(&(mem_t){.d = &d, .bad = SIZE_MAX}, &fmt), fmt);
	CHECK((uint64_t)w.frames == fmt.total_frames);
	for (int k = 0; dec && k < 40; k++) {
		uint64_t at = (uint64_t)(k * 7919 % 40) * (fmt.total_frames / 40) + (uint64_t)k * 31;
		size_t before = m.count;
		check_lands(dec, &w, at, "long");
		CHECK(m.count - before < 300000);
	}
	decoder_close(dec);
	/* A card that fails: no length from half a walk, and one -1 from a read. */
	m = (mem_t){.d = &d, .bad = d.n / 2};
	CHECK(mem_open(&m, &fmt) == NULL);
	m = (mem_t){.d = &d, .bad = SIZE_MAX};
	dec = mem_open(&m, &fmt);
	CHECK(dec != NULL);
	if (dec) {
		m.bad = d.n / 2;
		int32_t buf[2];
		CHECK(!decoder_seek(dec, fmt.total_frames - 5000));
		CHECK(decoder_seek(dec, 1000) && decoder_read(dec, buf, 1) == 1);
		pcm_t part = decode_from(dec, fmt);
		CHECK(part.errors == 1 && part.frames > w.frames * 2 / 5 && part.frames < w.frames * 3 / 5);
		free(part.pcm);
	}
	free(w.pcm);
	free(s.b);
	free(d.b);
}

/* As check_lands, for a seek that may also read no more than `most` bytes. */
static void check_lands_reading(decoder_t *d, mem_t *m, size_t most, const pcm_t *whole, uint64_t at) {
	size_t before = m->count;
	check_lands(d, whole, at, "very long");
	if (m->count - before >= most)
		fprintf(stderr, "seek to %llu read %zu\n", (unsigned long long)at, m->count - before);
	CHECK(m->count - before < most);
}

/* A file too long to walk at the open: its length is an estimate, made from
 * part of it, and everything else is exact. */
static void test_adts_very_long_file_opens_fast(void) {
	bytes_t s = load("radio.aac"), d = {malloc(MAX_BYTES), 0};
	while (d.n < (9u << 20))
		add(&d, s.b, s.n);
	uint64_t frames = (uint64_t)frame_count(&d) * 1024;
	audio_format_t fmt;
	mem_t m = {.d = &d, .bad = SIZE_MAX};
	decoder_t *dec = mem_open(&m, &fmt);
	CHECK(dec != NULL && fmt.total_estimated && m.count < 5000000);
	CHECK(fmt.total_frames > frames - frames / 200 && fmt.total_frames < frames + frames / 200);
	pcm_t w = decode_from(mem_open(&(mem_t){.d = &d, .bad = SIZE_MAX}, &fmt), fmt);
	CHECK((uint64_t)w.frames == frames && w.errors == 0);
	if (dec) {
		/* Forwards it reads to the target; back, where it has been, little. */
		check_lands_reading(dec, &m, d.n / 3 + 400000, &w, frames / 3 + 77);
		check_lands_reading(dec, &m, 400000, &w, frames / 4 + 5);
		check_lands_reading(dec, &m, 400000, &w, 0);
		check_lands_reading(dec, &m, d.n / 3 + 400000, &w, frames * 2 / 3 + 1);
		/* Past the end, which is not known yet and then is: the end. */
		int32_t b[2];
		CHECK(decoder_seek(dec, frames + 5000000) && decoder_read(dec, b, 1) == 0);
		CHECK(decoder_seek(dec, frames + 1) && decoder_read(dec, b, 1) == 0);
		CHECK(decoder_seek(dec, UINT64_MAX) && decoder_read(dec, b, 1) == 0);
		check_lands_reading(dec, &m, 400000, &w, frames - 1);
		check_lands_reading(dec, &m, 400000, &w, frames / 2);
	}
	decoder_close(dec);
	/* A card that fails part way: a seek past there fails, one before does not. */
	m = (mem_t){.d = &d, .bad = SIZE_MAX};
	dec = mem_open(&m, &fmt);
	CHECK(dec != NULL);
	if (dec) {
		m.bad = d.n / 2;
		CHECK(!decoder_seek(dec, frames * 3 / 4));
		check_lands(dec, &w, frames / 4, "before the bad part");
		m.bad = SIZE_MAX;
		check_lands(dec, &w, frames * 3 / 4, "read again");
	}
	decoder_close(dec);
	/* Played or walked to its end, the file's next open knows the length. */
	save("vlong.aac", &d);
	dec = decoder_open(tmp_path("vlong.aac"), &fmt, NULL, 0);
	CHECK(dec && fmt.total_estimated && decoder_seek(dec, frames + 1000000));
	decoder_close(dec);
	dec = decoder_open(tmp_path("vlong.aac"), &fmt, NULL, 0);
	CHECK(dec && !fmt.total_estimated && fmt.total_frames == frames);
	CHECK(dec && !decoder_seek(dec, frames + 1) && decoder_seek(dec, frames));
	decoder_close(dec);
	free(w.pcm);
	free(s.b);
	free(d.b);
}

/* Frames of s's with another header: its rate's index, or its channels. */
static void add_as(bytes_t *d, const bytes_t *s, int from, int n, int rate_index, int channels) {
	for (int k = from; k < from + n; k++) {
		size_t at = frame_at(s, k), bytes = frame_len(s->b + at), to = d->n;
		add(d, s->b + at, bytes);
		if (rate_index >= 0)
			d->b[to + 2] = (uint8_t)((d->b[to + 2] & ~0x3c) | rate_index << 2);
		if (channels >= 0)
			d->b[to + 3] = (uint8_t)((d->b[to + 3] & ~0xc0) | channels << 6);
	}
}

static long loudest(const pcm_t *w, long from, long n) {
	long most = 0;
	for (long k = from * 2; k < (from + n) * 2 && k < w->frames * 2; k++)
		most = labs((long)w->pcm[k]) > most ? labs((long)w->pcm[k]) : most;
	return most;
}

/* Formats joined in one file: the longest is the output's, wherever it is, and
 * the others keep their time. */
static void test_adts_formats_joined(void) {
	bytes_t s = load("radio.aac"), he = load("radio_he.aac"), d = {malloc(MAX_BYTES), 0};
	pcm_t plain = decode_path(FIX "radio.aac"), low = decode_path(FIX "radio_he.aac");
	int nhe = frame_count(&he);
	/* HE-AAC before AAC-LC, and after it: both play, at the one rate. */
	add(&d, he.b, he.n);
	add(&d, s.b, s.n);
	add(&d, he.b, he.n);
	save("joined2.aac", &d);
	pcm_t w = check_seeks(tmp_path("joined2.aac"));
	CHECK(w.fmt.rate == 44100 && w.frames == plain.frames + 2L * nhe * 2048);
	check_same(&w, 0, &low, 0, low.frames, "he first");
	check_same(&w, low.frames, &plain, 0, plain.frames, "lc after");
	check_same(&w, low.frames + plain.frames, &low, 0, low.frames, "he last");
	free(w.pcm);
	/* Another rate (100 frames at 48 kHz between 44.1's) is silence of its length. */
	d.n = 0;
	add_as(&d, &s, 0, 300, -1, -1);
	add_as(&d, &s, 300, 100, 3, -1);
	add_as(&d, &s, 400, 300, -1, -1);
	save("joined2.aac", &d);
	w = check_seeks(tmp_path("joined2.aac"));
	long gap = (long)(100LL * 1024 * 44100 / 48000);
	CHECK(w.frames == 600 * 1024 + gap);
	check_same(&w, 0, &plain, 0, 300 * 1024, "before");
	CHECK(loudest(&w, 300 * 1024, gap) == 0);
	check_same(&w, 302 * 1024 + gap, &plain, 402 * 1024, 298 * 1024, "after");
	free(w.pcm);
	free(plain.pcm);
	free(low.pcm);
	free(s.b);
	free(he.b);
	free(d.b);
}

/* A mono part and a stereo one, as a station that changes its stream leaves
 * them: whichever is longer, both are heard. */
static void test_adts_mono_and_stereo(void) {
	bytes_t st = load("radio.aac"), mono = load("radio_mono.aac"), d = {malloc(MAX_BYTES), 0};
	pcm_t plain = decode_path(FIX "radio.aac");
	long nm = frame_count(&mono) * 1024L;
	add(&d, mono.b, mono.n);
	add(&d, st.b, st.n);
	save("joined2.aac", &d);
	pcm_t w = check_seeks(tmp_path("joined2.aac"));
	CHECK(w.fmt.channels == 2 && w.frames == nm + plain.frames);
	CHECK(loudest(&w, 0, nm) > 1 << 27);
	for (long k = 0; k < nm; k += 101)
		CHECK(w.pcm[k * 2] == w.pcm[k * 2 + 1]);
	check_same(&w, nm, &plain, 0, plain.frames, "stereo after mono");
	free(w.pcm);
	d.n = 0;
	add(&d, mono.b, mono.n);
	add(&d, st.b, frame_at(&st, 40));
	save("joined2.aac", &d);
	audio_format_t fmt;
	static int32_t b[4096];
	decoder_t *dec = decoder_open(tmp_path("joined2.aac"), &fmt, NULL, 0);
	CHECK(dec && fmt.channels == 1 && fmt.total_frames == (uint64_t)nm + 40 * 1024);
	CHECK(dec && decoder_seek(dec, (uint64_t)nm + 20 * 1024) && decoder_read(dec, b, 4096) == 4096);
	int32_t most = 0;
	for (int k = 0; k < 4096; k++)
		most = b[k] > most ? b[k] : most;
	CHECK(most > 1 << 27);
	decoder_close(dec);
	free(plain.pcm);
	free(st.b);
	free(mono.b);
	free(d.b);
}

/* A card that fails at once is not a bad file. */
static void test_adts_read_error_is_said(void) {
	bytes_t d = load("radio.aac");
	const size_t bad[] = {0, 65536};
	for (size_t k = 0; k < 2; k++) {
		mem_t m = {.d = &d, .bad = bad[k]};
		FILE *f = fopencookie(&m, "rb", (cookie_io_functions_t){.read = mem_read, .seek = mem_seek});
		char err[128] = "";
		audio_format_t fmt;
		CHECK(f && decoder_open_stream(f, "mem.aac", &fmt, err, sizeof err) == NULL && strcmp(err, strerror(EIO)) == 0);
	}
	free(d.b);
}

/* The tags alone: no format, and so no walk over the file. */
static void test_adts_text_tags(void) {
	bytes_t s = load("radio.aac"), d = {malloc(MAX_BYTES), 0};
	add_id3(&d);
	add(&d, s.b, s.n);
	save("tagged.aac", &d);
	media_tags_t t;
	CHECK(tags_read_text(tmp_path("tagged.aac"), &t, NULL, 0));
	CHECK(strcmp(t.title, "Title") == 0 && t.has_lyrics && t.rate == 0 && t.duration_ms == 0);
	CHECK(tags_read_text(FIX "radio.aac", &t, NULL, 0) && t.title_from_name && strcmp(t.title, "radio") == 0);
	CHECK(tags_read_text(FIX "tone.mp3", &t, NULL, 0) && t.duration_ms > 0);
	free(s.b);
	free(d.b);
}

void run_adts_tests(void) {
	CHECK(mkdtemp(dir) != NULL);
	RUN(test_adts_file_is_the_stream);
	RUN(test_adts_seeks);
	RUN(test_adts_he_seeks);
	RUN(test_adts_tags);
	RUN(test_adts_kinds);
	RUN(test_adts_damage);
	RUN(test_adts_blocks);
	RUN(test_adts_kept_index_is_the_files);
	RUN(test_adts_long_file_seeks_read_little);
	RUN(test_adts_very_long_file_opens_fast);
	RUN(test_adts_formats_joined);
	RUN(test_adts_mono_and_stereo);
	RUN(test_adts_read_error_is_said);
	RUN(test_adts_text_tags);
	static const char *const made[] = {"tagged.aac", "v1.aac",	   "noext",	   "other.aac", "garbage.aac", "empty.aac", "junk.aac",
									   "cut.aac",	 "joined.aac", "lost.aac", "bad.aac",	"blocks.aac",  "again.aac",
									   "vlong.aac",	 "joined2.aac"};
	for (size_t k = 0; k < sizeof made / sizeof *made; k++)
		unlink(tmp_path(made[k]));
	rmdir(dir);
}
