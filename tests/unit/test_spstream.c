/* fopencookie, for a logging source. */
#define _GNU_SOURCE
#include "src/app/spstream.h"
#include "src/core/spproto.h"
#include "src/decoders/decoder.h"
#include "src/decoders/source.h"
#include "src/decoders/tags.h"
#include "test.h"

#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define FIX "build/fixtures/"
#define BLOCK 32768

static int64_t now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void sleep_ms(int ms) {
	struct timespec ts = {ms / 1000, (long)(ms % 1000) * 1000000L};
	nanosleep(&ts, NULL);
}

/* A fake helper on the other end of a socketpair: it answers OPEN, READ and
 * CLOSE from a fixture's bytes, as the plan's protocol says, and logs what
 * it was asked. */
#define MAX_LOG 4096
typedef struct {
	int fds[2]; /* [0] the client's (attached), [1] the fake's */
	pthread_t th;
	uint8_t *data;
	size_t size;
	const char *open_err;  /* the OPEN's ERR code, or NULL to answer OK */
	const char *gain[4];   /* the OPEN's track_db, track_peak, album_db, album_peak */
	atomic_bool stall;     /* read requests but answer none */
	atomic_bool stall_close; /* answer no CLOSE */
	atomic_int reads, spans, too_long, stalled, opens, closes;
	char open_id[64];
	uint8_t rx[1 << 16];   /* the fake thread's own */
	pthread_mutex_t mu;    /* guards the READ offsets log */
	uint64_t offsets[MAX_LOG];
	int nlog;
} fake_t;

/* The fixture and what the fake answers OPEN with, set before it starts. */
typedef struct {
	const char *open_err;
	const char *gain[4];
} fake_cfg_t;

static void reply(fake_t *s, uint8_t type, uint32_t id, const void *p, size_t len) {
	uint8_t *out = malloc(len + SP_HEADER);
	size_t n = out ? sp_encode(out, len + SP_HEADER, type, id, p, len) : 0;
	for (size_t off = 0; off < n;) {
		ssize_t w = send(s->fds[1], out + off, n - off, MSG_NOSIGNAL);
		if (w <= 0) break;
		off += (size_t)w;
	}
	free(out);
}

static void reply_fields(fake_t *s, uint8_t type, uint32_t id, const char *const *fields, size_t n) {
	uint8_t out[512];
	size_t len = sp_encode_fields(out, sizeof out, type, id, fields, n);
	if (len) send(s->fds[1], out, len, MSG_NOSIGNAL);
}

static void handle(fake_t *s, const sp_frame_t *f) {
	const char *st[4];
	size_t ln[4];
	size_t nf = sp_fields(f->payload, f->len, st, ln, 4);
	if (f->type == SP_OPEN) {
		atomic_fetch_add(&s->opens, 1);
		snprintf(s->open_id, sizeof s->open_id, "%.*s", nf ? (int)ln[0] : 0, nf ? st[0] : "");
		if (s->open_err) {
			const char *err[] = {s->open_err, "no"};
			reply_fields(s, SP_ERR, f->id, err, 2);
			return;
		}
		char size[24];
		snprintf(size, sizeof size, "%zu", s->size);
		const char *ok[] = {"5", size, "320", s->gain[0] ? s->gain[0] : "", s->gain[1] ? s->gain[1] : "",
							s->gain[2] ? s->gain[2] : "", s->gain[3] ? s->gain[3] : ""};
		reply_fields(s, SP_OK, f->id, ok, 7);
	} else if (f->type == SP_READ && nf == 3) {
		char num[32];
		snprintf(num, sizeof num, "%.*s", (int)ln[1], st[1]);
		size_t off = strtoull(num, NULL, 10);
		snprintf(num, sizeof num, "%.*s", (int)ln[2], st[2]);
		size_t len = strtoull(num, NULL, 10);
		atomic_fetch_add(&s->reads, 1);
		pthread_mutex_lock(&s->mu);
		if (s->nlog < MAX_LOG) s->offsets[s->nlog++] = off;
		pthread_mutex_unlock(&s->mu);
		if (len && off / BLOCK != (off + len - 1) / BLOCK) atomic_fetch_add(&s->spans, 1);
		if (len > BLOCK) atomic_fetch_add(&s->too_long, 1);
		if (atomic_load(&s->stall)) {
			atomic_fetch_add(&s->stalled, 1);
			return;
		}
		size_t n = off >= s->size ? 0 : (len < s->size - off ? len : s->size - off);
		reply(s, SP_OK, f->id, s->data + (off < s->size ? off : 0), n);
	} else if (f->type == SP_CLOSE) {
		atomic_fetch_add(&s->closes, 1);
		if (!atomic_load(&s->stall_close)) reply(s, SP_OK, f->id, NULL, 0);
	} else {
		const char *err[] = {"bad_request", "?"};
		reply_fields(s, SP_ERR, f->id, err, 2);
	}
}

static void *fake_main(void *arg) {
	fake_t *s = arg;
	uint8_t *buf = s->rx;
	size_t have = 0;
	for (;;) {
		ssize_t r = recv(s->fds[1], buf + have, sizeof s->rx - have, 0);
		if (r <= 0) break; /* the client shut the channel down */
		have += (size_t)r;
		sp_frame_t f;
		int used;
		while ((used = sp_decode(buf, have, &f)) > 0) {
			handle(s, &f);
			memmove(buf, buf + used, have - (size_t)used);
			have -= (size_t)used;
		}
		if (used < 0) break;
	}
	return NULL;
}

static uint8_t *read_file(const char *path, size_t *size) {
	FILE *f = fopen(path, "rb");
	if (!f) return NULL;
	fseek(f, 0, SEEK_END);
	long n = ftell(f);
	fseek(f, 0, SEEK_SET);
	uint8_t *p = malloc((size_t)n);
	if (p && fread(p, 1, (size_t)n, f) != (size_t)n) {
		free(p);
		p = NULL;
	}
	fclose(f);
	*size = (size_t)n;
	return p;
}

/* Starts a fake serving `fixture` (answering OPEN as cfg says, NULL: OK
 * with no gain) and attaches its channel, with spstream as the decoders'
 * source. */
static bool fake_start_cfg(fake_t *s, const char *fixture, const fake_cfg_t *cfg) {
	memset(s, 0, sizeof *s);
	pthread_mutex_init(&s->mu, NULL);
	if (cfg) {
		s->open_err = cfg->open_err;
		memcpy(s->gain, cfg->gain, sizeof s->gain);
	}
	s->data = read_file(fixture, &s->size);
	if (!s->data || socketpair(AF_UNIX, SOCK_STREAM, 0, s->fds) != 0) return false;
	if (pthread_create(&s->th, NULL, fake_main, s) != 0) return false;
	decoder_add_source(spstream_source(SVC_SPOTIFY));
	spstream_attach(SVC_SPOTIFY, s->fds[0]);
	return true;
}

static bool fake_start(fake_t *s, const char *fixture) {
	return fake_start_cfg(s, fixture, NULL);
}

/* Forgets the READs logged so far. */
static void fake_clear_log(fake_t *s) {
	pthread_mutex_lock(&s->mu);
	s->nlog = 0;
	pthread_mutex_unlock(&s->mu);
}

static void fake_stop(fake_t *s) {
	spstream_detach(SVC_SPOTIFY);
	close(s->fds[0]);
	pthread_join(s->th, NULL);
	close(s->fds[1]);
	free(s->data);
	pthread_mutex_destroy(&s->mu);
	decoder_add_source(NULL);
}

typedef struct {
	int32_t *pcm;
	long frames;
} pcm_t;

/* Reads d to its end (or a failure). */
static pcm_t read_all(decoder_t *d) {
	pcm_t r = {0};
	long cap = 0;
	for (;;) {
		if (r.frames + 4096 > cap) {
			cap = cap ? cap * 2 : 1 << 16;
			r.pcm = realloc(r.pcm, (size_t)cap * 2 * sizeof(int32_t));
		}
		long n = decoder_read(d, r.pcm + r.frames * 2, 4096);
		if (n <= 0) break;
		r.frames += n;
	}
	return r;
}

static pcm_t decode_file(const char *path) {
	char err[128];
	audio_format_t fmt;
	decoder_t *d = decoder_open(path, &fmt, err, sizeof err);
	pcm_t r = {0};
	if (!d) return r;
	r = read_all(d);
	decoder_close(d);
	return r;
}

static decoder_t *open_track(audio_format_t *fmt, bool *lost, char *err, size_t errlen) {
	return decoder_open_ex("spotify:track:x", fmt, lost, err, errlen);
}

/* The streamed track decodes to exactly the file's frames. */
static void test_spstream_reads_whole_file(void) {
	fake_t s;
	CHECK(fake_start(&s, FIX "vorbis_20s.ogg"));
	pcm_t want = decode_file(FIX "vorbis_20s.ogg");
	audio_format_t fmt;
	bool lost = true;
	char err[128] = "";
	decoder_t *d = open_track(&fmt, &lost, err, sizeof err);
	CHECK(d != NULL && !lost);
	CHECK(strcmp(s.open_id, "x") == 0);
	if (d) {
		CHECK(fmt.rate == 44100 && fmt.channels == 2 && fmt.total_frames == (uint64_t)want.frames);
		pcm_t got = read_all(d);
		CHECK(want.frames == 44100 * 20);
		CHECK(got.frames == want.frames);
		CHECK(got.pcm && want.pcm && memcmp(got.pcm, want.pcm, (size_t)want.frames * 2 * sizeof(int32_t)) == 0);
		CHECK(!decoder_lost(d));
		free(got.pcm);
		decoder_close(d);
		CHECK(atomic_load(&s.closes) == 1);
	}
	free(want.pcm);
	fake_stop(&s);
}

/* A seek lands where the file's decoder does, forwards and back. */
static void test_spstream_seek_matches(void) {
	fake_t s;
	CHECK(fake_start(&s, FIX "vorbis_20s.ogg"));
	pcm_t want = decode_file(FIX "vorbis_20s.ogg");
	audio_format_t fmt;
	char err[128];
	decoder_t *d = open_track(&fmt, NULL, err, sizeof err);
	CHECK(d != NULL && want.pcm);
	static int32_t buf[4096 * 2];
	static const long at[] = {88200, 1000, 44100 * 15 + 77, 0};
	for (size_t k = 0; d && want.pcm && k < sizeof at / sizeof *at; k++) {
		CHECK(decoder_seek(d, (uint64_t)at[k]));
		CHECK(decoder_read(d, buf, 4096) == 4096);
		CHECK(memcmp(buf, want.pcm + at[k] * 2, sizeof buf) == 0);
	}
	if (d) decoder_close(d);
	free(want.pcm);
	fake_stop(&s);
}

/* No READ asks across a 32 KiB block boundary, nor for more than a block,
 * through the open, a whole read and seeks. */
static void test_spstream_requests_within_blocks(void) {
	static const char *const files[] = {FIX "vorbis_20s.ogg", FIX "tagged.ogg"};
	for (int i = 0; i < 2; i++) {
		fake_t s;
		CHECK(fake_start(&s, files[i]));
		audio_format_t fmt;
		char err[128];
		decoder_t *d = open_track(&fmt, NULL, err, sizeof err);
		CHECK(d != NULL);
		if (d) {
			pcm_t got = read_all(d);
			CHECK(got.frames > 0);
			free(got.pcm);
			CHECK(decoder_seek(d, fmt.total_frames / 2));
			CHECK(decoder_seek(d, 10));
			static int32_t buf[4096 * 2];
			CHECK(decoder_read(d, buf, 4096) == 4096);
			decoder_close(d);
		}
		CHECK(s.size > BLOCK);
		CHECK(atomic_load(&s.reads) > 2);
		CHECK(atomic_load(&s.spans) == 0);
		CHECK(atomic_load(&s.too_long) == 0);
		fake_stop(&s);
	}
}

/* A refused or unplayable track fails as a track (skipped), not as lost. */
static void test_spstream_refused(void) {
	static const char *const codes[] = {"refused", "unplayable"};
	for (int i = 0; i < 2; i++) {
		fake_t s;
		fake_cfg_t cfg = {.open_err = codes[i]};
		CHECK(fake_start_cfg(&s, FIX "vorbis_44k.ogg", &cfg));
		audio_format_t fmt;
		bool lost = true;
		char err[128] = "";
		char want[64];
		snprintf(want, sizeof want, "spotify: %s", codes[i]);
		CHECK(open_track(&fmt, &lost, err, sizeof err) == NULL);
		CHECK(!lost);
		CHECK(strcmp(err, want) == 0);
		fake_stop(&s);
	}
	/* signed_out, offline and rejected (the saved sign-in no longer works,
	 * for the rest of that helper's life) and not_premium (which is told apart
	 * for its toast): lost, so the queue pauses rather
	 * than skipping every track. */
	static const char *const gone[] = {"offline", "signed_out", "rejected", "not_premium"};
	for (int i = 0; i < 4; i++) {
		fake_t s;
		fake_cfg_t cfg = {.open_err = gone[i]};
		CHECK(fake_start_cfg(&s, FIX "vorbis_44k.ogg", &cfg));
		audio_format_t fmt;
		bool lost = false;
		char err[128] = "";
		CHECK(open_track(&fmt, &lost, err, sizeof err) == NULL);
		CHECK(lost);
		CHECK(spstream_no_premium(SVC_SPOTIFY) == (i == 3));
		fake_stop(&s);
	}
}

/* With no helper, an open fails lost at once. */
static void test_spstream_open_lost(void) {
	decoder_add_source(spstream_source(SVC_SPOTIFY));
	spstream_attach(SVC_SPOTIFY, -1);
	audio_format_t fmt;
	bool lost = false;
	char err[128] = "";
	int64_t t0 = now_ms();
	CHECK(open_track(&fmt, &lost, err, sizeof err) == NULL);
	CHECK(now_ms() - t0 < 50);
	CHECK(lost && err[0]);
	decoder_add_source(NULL);
}

/* A helper that stops answering: the read fails lost once the limit passes
 * (R1_SPOTIFY_READ_MS here, 200 ms; 1.5 s with the network away), not 10 s later. */
static void read_limit(bool away, int64_t ms) {
	if (!away) setenv("R1_SPOTIFY_READ_MS", "200", 1);
	spstream_set_away(SVC_SPOTIFY, away);
	fake_t s;
	CHECK(fake_start(&s, FIX "vorbis_20s.ogg"));
	audio_format_t fmt;
	char err[128];
	decoder_t *d = open_track(&fmt, NULL, err, sizeof err);
	CHECK(d != NULL);
	if (d) {
		static int32_t buf[4096 * 2];
		CHECK(decoder_read(d, buf, 4096) == 4096);
		atomic_store(&s.stall, true);
		long n;
		int64_t longest = 0;
		int64_t t0 = now_ms();
		do {
			int64_t t = now_ms();
			n = decoder_read(d, buf, 4096);
			if (now_ms() - t > longest) longest = now_ms() - t;
		} while (n > 0 && now_ms() - t0 < 5000);
		CHECK(n == -1);
		CHECK(decoder_lost(d));
		CHECK(atomic_load(&s.stalled) >= 1);
		CHECK(longest >= ms - 50 && longest <= ms + 200);
		decoder_close(d);
	}
	fake_stop(&s);
	spstream_set_away(SVC_SPOTIFY, false);
	unsetenv("R1_SPOTIFY_READ_MS");
}

static void test_spstream_read_limit(void) {
	read_limit(false, 200);
	read_limit(true, 1500);
}

typedef struct {
	decoder_t *d;
	long result;
	int64_t done_ms;
	atomic_bool done;
} reader_t;

static void *reader_main(void *arg) {
	reader_t *r = arg;
	static int32_t buf[4096 * 2];
	long n;
	do n = decoder_read(r->d, buf, 4096);
	while (n > 0);
	r->result = n;
	r->done_ms = now_ms();
	atomic_store(&r->done, true);
	return NULL;
}

/* Review Focus 4: the helper goes while the engine thread is blocked in a
 * READ: the detach makes it return lost at once (well within the 10 s
 * limit), and the stream stays lost on the next channel. */
static void test_spstream_channel_closed(void) {
	unsetenv("R1_SPOTIFY_READ_MS");
	fake_t s;
	CHECK(fake_start(&s, FIX "vorbis_20s.ogg"));
	audio_format_t fmt;
	char err[128];
	decoder_t *d = open_track(&fmt, NULL, err, sizeof err);
	CHECK(d != NULL);
	if (!d) {
		fake_stop(&s);
		return;
	}
	atomic_store(&s.stall, true);
	reader_t r = {.d = d};
	atomic_init(&r.done, false);
	pthread_t th;
	CHECK(pthread_create(&th, NULL, reader_main, &r) == 0);
	for (int i = 0; i < 200 && atomic_load(&s.stalled) == 0; i++) sleep_ms(10);
	CHECK(atomic_load(&s.stalled) == 1);
	sleep_ms(30); /* in poll */
	CHECK(!atomic_load(&r.done));
	int64_t t0 = now_ms();
	spstream_detach(SVC_SPOTIFY);
	int64_t detach_ms = now_ms() - t0;
	pthread_join(th, NULL);
	CHECK(detach_ms <= 50);
	CHECK(r.done_ms - t0 <= 50);
	CHECK(r.result == -1);
	CHECK(decoder_lost(d));

	/* A new helper: the old stream is of the earlier channel, so still lost,
	 * and asks it nothing. */
	fake_t s2;
	CHECK(fake_start(&s2, FIX "vorbis_20s.ogg"));
	static int32_t buf[4096 * 2];
	bool moved = decoder_seek(d, 44100 * 10);
	long n = 1;
	while (moved && n > 0) n = decoder_read(d, buf, 4096); /* what stdio still holds, then the channel */
	CHECK(!moved || n == -1);
	CHECK(decoder_lost(d));
	CHECK(atomic_load(&s2.reads) == 0);
	decoder_close(d);
	CHECK(atomic_load(&s2.closes) == 0);
	fake_stop(&s2);

	close(s.fds[0]);
	pthread_join(s.th, NULL);
	close(s.fds[1]);
	free(s.data);
	pthread_mutex_destroy(&s.mu);
}

/* The engine's ReplayGain read of a streamed track takes the OPEN's values;
 * the empty ones are unknown. The badge's kbps is the OPEN's too. */
static void test_spstream_gain(void) {
	fake_t s;
	fake_cfg_t cfg = {.gain = {"-6.5", "0.98", "", ""}};
	CHECK(fake_start_cfg(&s, FIX "vorbis_44k.ogg", &cfg));
	media_gain_t g;
	CHECK(!tags_read_gain("spotify:track:gain", &g)); /* not opened yet */
	CHECK(spstream_kbps("spotify:track:gain") == 0);
	audio_format_t fmt;
	char err[128];
	decoder_t *d = decoder_open_ex("spotify:track:gain", &fmt, NULL, err, sizeof err);
	CHECK(d != NULL);
	CHECK(tags_read_gain("spotify:track:gain", &g));
	CHECK(fabsf(g.track_db - -6.5f) < 1e-6f && fabsf(g.track_peak - 0.98f) < 1e-6f);
	CHECK(isnan(g.album_db) && isnan(g.album_peak));
	CHECK(spstream_kbps("spotify:track:gain") == 320);
	CHECK(spstream_kbps("spotify:track:y") == 0);
	CHECK(!tags_read_gain("spotify:track:y", &g) && isnan(g.track_db));
	if (d) decoder_close(d);
	fake_stop(&s);
}

/* A far seek asks for each block it reads once, from the block's start: a
 * handful of READs (stb_vorbis's search touches a few blocks), never the
 * same block again and again (glibc's fseek on a cookie FILE drops its
 * buffer and reads again from the boundary below the target, even inside
 * it: spstream keeps the last blocks), and never a 256 KiB one first (a
 * source's stdio buffer is one block: buffer_sizes). */
static void test_spstream_far_seek_few_reads(void) {
	fake_t s;
	CHECK(fake_start(&s, FIX "vorbis_20s.ogg"));
	CHECK(s.size > 400 * 1024);
	audio_format_t fmt;
	char err[128];
	decoder_t *d = open_track(&fmt, NULL, err, sizeof err);
	CHECK(d != NULL);
	static int32_t buf[4096 * 2];
	if (d) {
		CHECK(decoder_read(d, buf, 4096) == 4096);
		static const uint64_t at[] = {44100 * 15, 44100 * 12 + 5, 44100 * 18, 44100 * 18 + 3000};
		for (int k = 0; k < 4; k++) {
			fake_clear_log(&s);
			CHECK(decoder_seek(d, at[k]));
			CHECK(decoder_read(d, buf, 1024) == 1024);
			pthread_mutex_lock(&s.mu);
			CHECK(s.nlog <= 4);
			if (k == 3) CHECK(s.nlog <= 1); /* a seek near the last one: its blocks are kept */
			for (int i = 0; i < s.nlog; i++) {
				CHECK(s.offsets[i] % BLOCK == 0);
				for (int m = 0; m < i; m++) CHECK(s.offsets[m] != s.offsets[i]);
			}
			pthread_mutex_unlock(&s.mu);
		}
		decoder_close(d);
	}
	fake_stop(&s);
}

/* A source whose streams log the largest read stdio asks of them. */
static size_t asked_max;
static ssize_t log_read(void *cookie, char *b, size_t n) {
	if (n > asked_max) asked_max = n;
	return (ssize_t)fread(b, 1, n, cookie);
}
static int log_seek(void *cookie, off64_t *off, int whence) {
	if (fseeko(cookie, *off, whence) != 0) return -1;
	*off = ftello(cookie);
	return 0;
}
static int log_close(void *cookie) {
	return fclose(cookie);
}
static FILE *log_open_file(const char *path) {
	FILE *f = fopen(path, "rb");
	cookie_io_functions_t io = {.read = log_read, .seek = log_seek, .close = log_close};
	FILE *c = f ? fopencookie(f, "rb", io) : NULL;
	if (f && !c) fclose(f);
	return c;
}
static FILE *log_open(const char *path, bool *lost, char *err, size_t errlen) {
	(void)err, (void)errlen;
	*lost = false;
	return log_open_file(path + strlen("log:"));
}
static bool log_lost(FILE *f) {
	(void)f;
	return false;
}

/* A source's streams get its buf_bytes of stdio buffer (spstream's: one
 * 32 KiB block); one with none, and a file, keep the 256 KiB. */
static void test_spstream_buffer_sizes(void) {
	CHECK(spstream_source(SVC_SPOTIFY)->buf_bytes == BLOCK);
	decoder_source_t src = {.prefix = "log:", .open = log_open, .lost = log_lost, .buf_bytes = BLOCK};
	static const size_t want[] = {BLOCK, 64 * 1024};
	audio_format_t fmt;
	char err[128];
	for (int k = 0; k < 2; k++) {
		src.buf_bytes = k ? 0 : BLOCK;
		decoder_add_source(&src);
		asked_max = 0;
		decoder_t *d = decoder_open_ex("log:" FIX "vorbis_20s.ogg", &fmt, NULL, err, sizeof err);
		CHECK(d != NULL);
		if (d) {
			pcm_t got = read_all(d);
			CHECK(got.frames == 44100 * 20);
			free(got.pcm);
			decoder_close(d);
		}
		CHECK(asked_max == want[k]);
		decoder_add_source(NULL);
	}
	/* A file of its own (decoder_open_stream): 64 KiB. */
	asked_max = 0;
	FILE *f = log_open_file(FIX "vorbis_20s.ogg");
	decoder_t *d = f ? decoder_open_stream(f, "x.ogg", &fmt, err, sizeof err) : NULL;
	CHECK(d != NULL);
	if (d) {
		static int32_t buf[4096 * 2];
		CHECK(decoder_read(d, buf, 4096) == 4096);
		decoder_close(d);
	}
	CHECK(asked_max == 64 * 1024);
}

/* A CLOSE the helper does not answer holds the engine thread 1 s at most,
 * not the 10 s limit, and the channel goes on (its late reply skipped). */
static void test_spstream_close_waits_little(void) {
	unsetenv("R1_SPOTIFY_READ_MS");
	fake_t s;
	CHECK(fake_start(&s, FIX "vorbis_44k.ogg"));
	audio_format_t fmt;
	char err[128];
	decoder_t *d = open_track(&fmt, NULL, err, sizeof err);
	CHECK(d != NULL);
	if (d) {
		atomic_store(&s.stall_close, true);
		int64_t t0 = now_ms();
		decoder_close(d);
		int64_t took = now_ms() - t0;
		CHECK(took >= 900 && took <= 1300);
		CHECK(atomic_load(&s.closes) == 1);
		atomic_store(&s.stall_close, false);
		d = open_track(&fmt, NULL, err, sizeof err);
		CHECK(d != NULL);
		if (d) decoder_close(d);
		CHECK(atomic_load(&s.closes) == 2);
	}
	fake_stop(&s);
}

void run_spstream_tests(void) {
	RUN(test_spstream_reads_whole_file);
	RUN(test_spstream_seek_matches);
	RUN(test_spstream_requests_within_blocks);
	RUN(test_spstream_refused);
	RUN(test_spstream_open_lost);
	RUN(test_spstream_read_limit);
	RUN(test_spstream_channel_closed);
	RUN(test_spstream_gain);
	RUN(test_spstream_far_seek_few_reads);
	RUN(test_spstream_buffer_sizes);
	RUN(test_spstream_close_waits_little);
}
