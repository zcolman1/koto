/* radiostream.c: the radio's source over a pipe (attach, open once, kind from the head, lost at the pipe's end and at
 * a detach, forward seeks), and a live MP3 through the decoders over it. */
#include "src/app/radiostream.h"
#include "src/decoders/decoder.h"
#include "src/decoders/source.h"
#include "src/decoders/tags.h"
#include "test.h"

#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define FIX "build/fixtures/"

static int64_t now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void put(int fd, const void *p, size_t n) {
	const uint8_t *b = p;
	while (n) {
		ssize_t w = write(fd, b, n);
		if (w <= 0) return;
		b += w;
		n -= (size_t)w;
	}
}

static FILE *open_path(const char *path, bool *lost) {
	char err[64] = "";
	*lost = false;
	return radiostream_source()->open(path, lost, err, sizeof err);
}

static void test_nothing_attached(void) {
	bool lost;
	int64_t t0 = now_ms();
	CHECK(open_path("radio:a", &lost) == NULL && lost);
	CHECK(now_ms() - t0 < 100); /* at once, never waiting */
}

static void test_open_once_and_kind(void) {
	int fds[2];
	CHECK(radiostream_pipe(fds));
	const char page[] = "OggS\0\2junkjunkjunkjunkjunkjunk\x01OpusHead and the rest";
	put(fds[1], page, sizeof page);
	put(fds[1], "MORE", 4);
	radiostream_attach(fds[0], "radio:a", "ogg", 1);
	bool lost;
	CHECK(open_path("radio:b", &lost) == NULL && lost); /* another station's path */
	FILE *f = open_path("radio:a", &lost);
	CHECK(f && !lost);
	CHECK(open_path("radio:a", &lost) == NULL && lost); /* taken already */
	if (!f) return;
	CHECK(radiostream_source()->kind(f) == MEDIA_OPUS);
	char got[sizeof page + 4];
	CHECK(fread(got, 1, sizeof got, f) == sizeof got);
	CHECK(memcmp(got, page, sizeof page) == 0 && memcmp(got + sizeof page, "MORE", 4) == 0);
	/* The pipe's end is a lost source, an error on the FILE: never a clean end. */
	close(fds[1]);
	char c;
	CHECK(fread(&c, 1, 1, f) == 0 && ferror(f) && radiostream_source()->lost(f));
	fclose(f);
	radiostream_detach();
	close(fds[0]);
}

/* A Vorbis head is no shorter than KIND_HEAD: kind does not wait for more. */
#define PAD64 "................................................................"

static void test_kinds(void) {
	static const struct {
		const char *format, *head;
		media_kind_t kind;
	} cases[] = {{"mp3", "ID3", MEDIA_MP3}, {"aac", "\xff\xf1", MEDIA_ADTS}, {"ogg", "OggS\x01vorbis" PAD64, MEDIA_VORBIS},
				 {"flac", "fLaC", MEDIA_NONE}};
	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
		int fds[2];
		CHECK(radiostream_pipe(fds));
		put(fds[1], cases[i].head, strlen(cases[i].head));
		radiostream_attach(fds[0], "radio:k", cases[i].format, 10 + (unsigned)i);
		bool lost;
		FILE *f = open_path("radio:k", &lost);
		CHECK(f != NULL);
		if (f) {
			CHECK(radiostream_source()->kind(f) == cases[i].kind);
			fclose(f);
		}
		radiostream_detach();
		close(fds[0]);
		close(fds[1]);
	}
}

static const char opus_page[] = "OggS\0\2junkjunkjunkjunkjunkjunk\x01OpusHead and the rest of its first page....";

static void *opus_writer(void *p) {
	int fd = *(int *)p;
	struct timespec d = {0, 150 * 1000000};
	nanosleep(&d, NULL);
	put(fd, opus_page, 20); /* in two pieces */
	nanosleep(&d, NULL);
	put(fd, opus_page + 20, sizeof opus_page - 20);
	return NULL;
}

/* An Opus station attached before its first bytes came (the attach does not wait): kind waits for enough of them on
 * the engine thread, and they are still read in order. */
static void test_kind_waits_for_ogg_head(void) {
	int fds[2];
	CHECK(radiostream_pipe(fds));
	radiostream_attach(fds[0], "radio:late", "ogg", 30);
	bool lost;
	FILE *f = open_path("radio:late", &lost);
	CHECK(f != NULL);
	pthread_t w;
	pthread_create(&w, NULL, opus_writer, &fds[1]);
	if (f) {
		int64_t t0 = now_ms();
		CHECK(radiostream_source()->kind(f) == MEDIA_OPUS);
		CHECK(now_ms() - t0 < 2000);
		pthread_join(w, NULL);
		char got[sizeof opus_page];
		CHECK(fread(got, 1, sizeof got, f) == sizeof got && memcmp(got, opus_page, sizeof got) == 0);
		fclose(f);
	} else {
		pthread_join(w, NULL);
	}
	radiostream_detach();
	close(fds[0]);
	close(fds[1]);
}

typedef struct {
	FILE *f;
	size_t got;
	bool error;
	int64_t ms;
} reader_t;

static void *reader(void *p) {
	reader_t *r = p;
	char buf[64];
	int64_t t0 = now_ms();
	r->got = fread(buf, 1, sizeof buf, r->f);
	r->error = ferror(r->f) != 0;
	r->ms = now_ms() - t0;
	return NULL;
}

static void *late_writer(void *ud) {
	struct timespec ts = {1, 0};
	nanosleep(&ts, NULL);
	put(*(int *)ud, "late", 4);
	return NULL;
}

/* The attach (on the UI thread) never waits for a station that has sent nothing yet, even on a blocking pipe. */
static void test_attach_never_waits(void) {
	int fds[2];
	CHECK(pipe(fds) == 0); /* blocking, unlike radiostream_pipe's */
	pthread_t th;
	pthread_create(&th, NULL, late_writer, &fds[1]); /* a regression waits 1 s here, not for ever */
	int64_t t0 = now_ms();
	radiostream_attach(fds[0], "radio:w", "mp3", 25);
	CHECK(now_ms() - t0 < 500);
	radiostream_detach();
	pthread_join(th, NULL);
	close(fds[0]);
	close(fds[1]);
}

/* A read blocked on the pipe returns lost at a detach, at once. */
static void test_detach_wakes(void) {
	int fds[2];
	CHECK(radiostream_pipe(fds));
	radiostream_attach(fds[0], "radio:d", "mp3", 20);
	bool lost;
	FILE *f = open_path("radio:d", &lost);
	CHECK(f != NULL);
	if (!f) return;
	setvbuf(f, NULL, _IONBF, 0);
	reader_t r = {.f = f};
	pthread_t th;
	pthread_create(&th, NULL, reader, &r);
	struct timespec ts = {0, 200 * 1000000L};
	nanosleep(&ts, NULL);
	radiostream_detach(); /* waits for the read to leave */
	pthread_join(th, NULL);
	CHECK(r.got == 0 && r.error && r.ms < 1000);
	CHECK(radiostream_source()->lost(f));
	fclose(f);
	close(fds[0]);
	close(fds[1]);
}

/* Seeks go forward only, by reading. */
static void test_seeks(void) {
	int fds[2];
	CHECK(radiostream_pipe(fds));
	char data[300];
	for (size_t i = 0; i < sizeof data; i++) data[i] = (char)i;
	put(fds[1], data, sizeof data);
	radiostream_attach(fds[0], "radio:s", "mp3", 30);
	bool lost;
	FILE *f = open_path("radio:s", &lost);
	CHECK(f != NULL);
	if (!f) return;
	setvbuf(f, NULL, _IONBF, 0);
	CHECK(fseeko(f, 100, SEEK_CUR) == 0 && ftello(f) == 100);
	CHECK(fgetc(f) == 100);
	CHECK(fseeko(f, 200, SEEK_SET) == 0 && fgetc(f) == 200);
	CHECK(fseeko(f, 10, SEEK_SET) != 0);  /* back */
	CHECK(fseeko(f, 0, SEEK_END) != 0);   /* no end */
	CHECK(!radiostream_source()->lost(f)); /* a refused seek is not the source going */
	fclose(f);
	radiostream_detach();
	close(fds[0]);
	close(fds[1]);
}

typedef struct {
	int fd;
	uint8_t *data;
	size_t len;
} feeder_t;

static void *feeder(void *p) {
	feeder_t *fd = p;
	for (size_t at = 0; at < fd->len; at += 4096) put(fd->fd, fd->data + at, fd->len - at < 4096 ? fd->len - at : 4096);
	close(fd->fd);
	return NULL;
}

/* A live MP3 decodes from the pipe; the pipe's end is lost, not the track's end. */
static void test_live_mp3(void) {
	FILE *src = fopen(FIX "radio.mp3", "rb");
	CHECK(src != NULL);
	if (!src) return;
	static uint8_t data[1 << 20];
	size_t len = fread(data, 1, sizeof data, src);
	fclose(src);
	int fds[2];
	CHECK(radiostream_pipe(fds));
	put(fds[1], data, 4096); /* the first bytes, as at the attach */
	radiostream_attach(fds[0], "radio:m", "mp3", 40);
	feeder_t fd = {.fd = fds[1], .data = data + 4096, .len = len - 4096};
	pthread_t th;
	pthread_create(&th, NULL, feeder, &fd);
	decoder_add_source(NULL);
	decoder_add_source(radiostream_source());
	audio_format_t fmt;
	bool lost = false;
	char err[128] = "";
	decoder_t *d = decoder_open_ex("radio:m", &fmt, &lost, err, sizeof err);
	CHECK(d && !lost);
	if (d) {
		CHECK(decoder_live(d) && fmt.total_frames == 0 && fmt.rate == 44100);
		CHECK(!decoder_seek(d, 1000) && !decoder_lost(d));
		static int32_t buf[4096 * 2];
		uint64_t frames = 0;
		long n;
		while ((n = decoder_read(d, buf, 4096)) > 0) frames += (uint64_t)n;
		CHECK(n == -1 && decoder_lost(d));
		CHECK(frames > 44100 * 15); /* most of the 20 s came */
		decoder_close(d);
	}
	pthread_join(th, NULL);
	radiostream_detach();
	close(fds[0]);
	decoder_add_source(NULL);
}

/* A station's next song in another layout (mono after stereo) while its stream goes on: the decoder cannot carry on,
 * and that is a failure, -1, with the source not lost (the engine's "read error", a drop for radio.c): never the
 * track's clean end, which would move the queue on to the next station. */
static void test_live_undecodable_song_fails(void) {
	static uint8_t data[64 * 1024];
	size_t len = 0;
	const char *names[] = {FIX "radio.ogg", FIX "vorbis_mono.ogg", FIX "radio.ogg", FIX "vorbis_mono.ogg"};
	for (size_t i = 0; i < 4; i++) {
		FILE *src = fopen(names[i], "rb");
		CHECK(src != NULL);
		if (!src) return;
		len += fread(data + len, 1, sizeof data - len, src);
		fclose(src);
	}
	int fds[2];
	CHECK(radiostream_pipe(fds));
	put(fds[1], data, len); /* all of it: the write end stays open, as radio-play's does */
	radiostream_attach(fds[0], "radio:v", "ogg", 41);
	decoder_add_source(NULL);
	decoder_add_source(radiostream_source());
	audio_format_t fmt;
	bool lost = false;
	char err[128] = "";
	decoder_t *d = decoder_open_ex("radio:v", &fmt, &lost, err, sizeof err);
	CHECK(d && !lost);
	if (d) {
		CHECK(fmt.channels == 2);
		static int32_t buf[4096 * 2];
		uint64_t frames = 0;
		long n;
		while ((n = decoder_read(d, buf, 4096)) > 0) frames += (uint64_t)n;
		CHECK(n == -1 && !decoder_lost(d));
		CHECK(frames == 44100 * 4); /* the first song, whole */
		CHECK(decoder_read(d, buf, 4096) == 0);
		decoder_close(d);
	}
	radiostream_detach();
	close(fds[0]);
	close(fds[1]);
	decoder_add_source(NULL);
}

void run_radiostream_tests(void) {
	RUN(test_nothing_attached);
	RUN(test_open_once_and_kind);
	RUN(test_kinds);
	RUN(test_kind_waits_for_ogg_head);
	RUN(test_attach_never_waits);
	RUN(test_detach_wakes);
	RUN(test_seeks);
	RUN(test_live_mp3);
	RUN(test_live_undecodable_song_fails);
}
