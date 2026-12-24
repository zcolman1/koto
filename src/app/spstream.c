/* fopencookie */
#define _GNU_SOURCE
#include "src/app/spstream.h"

#include "src/core/spproto.h"

#include <errno.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>

/* The helper's block: a READ never asks across one, and the stream's stdio
 * buffer is one (buf_bytes), so that a seek asks for the target's block
 * alone (glibc's fseek reads from the buffer-sized boundary below it). */
#define BLOCK_BYTES 32768
#define LIMIT_MS 10000
#define AWAY_LIMIT_MS 1500 /* with the network away (spstream_set_away) */
/* CLOSE's: its OK is only waited for so the channel stays one request at a
 * time (a later reply is skipped by its id anyway). */
#define CLOSE_LIMIT_MS 1000
/* Opens remembered for gain and kbps (the track playing, the next, a reload). */
#define RECENT 4
#define MOOT_MS 100 /* how often an open that waits asks whether it is still wanted */
#define RX_MIN (64 * 1024)

/* The READ replies a stream keeps. glibc's fseek on a cookie FILE always
 * drops its buffer and reads again from the block boundary below the target,
 * even for a target inside the buffer, and stb_vorbis's seeks and scans
 * fseek to and fro within a few pages: without these, one decoder seek asks
 * for the same block over and over. Four: a seek's search touches a few. */
#define CACHED 4

/* A READ's reply: [start, start + len) of the stream. */
typedef struct {
	uint64_t start;
	size_t len; /* 0: empty */
	uint64_t used;
	uint8_t *data; /* BLOCK_BYTES, allocated at its first use */
} cached_t;

/* One open stream: a FILE's cookie. */
typedef struct stream {
	struct chan *c;   /* its service's channel */
	FILE *file;
	char handle[24];
	uint64_t size, pos;
	unsigned gen;     /* the channel's it was opened on */
	atomic_bool lost; /* a request failed because the source went */
	cached_t cache[CACHED];
	uint64_t uses;    /* for the cache's least recently used */
	struct stream *next;
} stream_t;

typedef struct {
	char path[96];
	int kbps;
	media_gain_t gain;
} recent_t;

/* A service's channel and its streams.
 * io_mu: one exchange (request and reply) at a time on the channel, held by
 * the engine thread across its poll; detach waits on it after the shutdown.
 * It guards rx, next_id and broken. st_mu guards fd, gen, streams and
 * recent, and is never held across I/O. */
typedef struct chan {
	const char *log; /* what its log lines and errors start with */
	pthread_mutex_t io_mu, st_mu;
	int fd;
	unsigned gen;
	stream_t *streams;
	recent_t recent[RECENT];
	int recent_next;

	uint8_t *rx; /* bytes received and not yet taken */
	size_t rx_len, rx_cap;
	size_t rx_taken; /* the last reply's frame, dropped at the next exchange */
	uint32_t next_id;
	bool broken; /* a malformed frame: out of step until the next attach */
	atomic_bool no_premium; /* the last OPEN was refused for the account: not_premium */
	atomic_bool away; /* spstream_set_away */
} chan_t;

static chan_t chans[SVC_COUNT] = {
	[SVC_SPOTIFY] = {.log = "spotify", .io_mu = PTHREAD_MUTEX_INITIALIZER, .st_mu = PTHREAD_MUTEX_INITIALIZER, .fd = -1},
	[SVC_TIDAL] = {.log = "tidal", .io_mu = PTHREAD_MUTEX_INITIALIZER, .st_mu = PTHREAD_MUTEX_INITIALIZER, .fd = -1},
};

static bool (*open_moot)(void);

typedef enum { X_OK, X_ERR, X_LOST } xres_t;

static int64_t now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* How long a request waits for its reply: $R1_SPOTIFY_READ_MS (for checks),
 * else 10 s; less with the network away. */
static int limit_ms(const chan_t *c) {
	const char *v = getenv("R1_SPOTIFY_READ_MS");
	long ms = v ? strtol(v, NULL, 10) : 0;
	int limit = ms > 0 && ms <= LIMIT_MS * 10 ? (int)ms : LIMIT_MS;
	return atomic_load(&c->away) && limit > AWAY_LIMIT_MS ? AWAY_LIMIT_MS : limit;
}

/* Room in c->rx for `need` bytes in all. */
static bool rx_reserve(chan_t *c, size_t need) {
	if (need <= c->rx_cap) return true;
	size_t cap = c->rx_cap ? c->rx_cap : RX_MIN;
	while (cap < need) cap *= 2;
	uint8_t *p = realloc(c->rx, cap);
	if (!p) return false;
	c->rx = p;
	c->rx_cap = cap;
	return true;
}

static void rx_drop(chan_t *c, size_t n) {
	if (!n) return;
	memmove(c->rx, c->rx + n, c->rx_len - n);
	c->rx_len -= n;
}

/* Sends a request of n text fields on the channel of generation g and waits
 * for the reply with its id, at most `limit` ms; io_mu is held. X_OK and X_ERR give the reply in
 * *rep (its payload in c->rx, valid until the next exchange). X_LOST: no channel,
 * one of a later generation, closed or c->broken, the limit passed, or an OPEN no longer wanted (spstream_set_moot). Replies
 * to earlier requests (one that timed out) are skipped. */
static xres_t exchange(chan_t *c, unsigned g, uint8_t type, const char *const *fields, size_t n, int limit, sp_frame_t *rep) {
	pthread_mutex_lock(&c->st_mu);
	int fd = g == c->gen ? c->fd : -1;
	pthread_mutex_unlock(&c->st_mu);
	if (fd < 0 || c->broken) return X_LOST;
	rx_drop(c, c->rx_taken);
	c->rx_taken = 0;
	if (++c->next_id == 0) c->next_id = 1; /* 0 is for events */
	uint32_t id = c->next_id;
	uint8_t req[256];
	size_t len = sp_encode_fields(req, sizeof req, type, id, fields, n);
	if (!len) return X_LOST; /* not reachable: a handle and two numbers, or a track id */
	for (size_t off = 0; off < len;) {
		ssize_t w = send(fd, req + off, len - off, MSG_NOSIGNAL);
		if (w < 0 && errno == EINTR) continue;
		if (w <= 0) {
			fprintf(stderr, "%s: stream channel closed\n", c->log);
			return X_LOST;
		}
		off += (size_t)w;
	}
	int64_t deadline = now_ms() + limit;
	for (;;) {
		int used = sp_decode(c->rx, c->rx_len, rep);
		if (used < 0) {
			fprintf(stderr, "%s: stream channel out of step\n", c->log);
			c->broken = true;
			return X_LOST;
		}
		if (used > 0) {
			if (rep->id == id) {
				c->rx_taken = (size_t)used;
				return rep->type == SP_OK ? X_OK : X_ERR;
			}
			rx_drop(c, (size_t)used); /* a late reply to an earlier request */
			continue;
		}
		/* Room for the whole frame once its length is known. */
		size_t need = c->rx_len + 4096;
		if (c->rx_len >= 4) {
			size_t whole = 4 + ((size_t)c->rx[0] | (size_t)c->rx[1] << 8 | (size_t)c->rx[2] << 16 | (size_t)c->rx[3] << 24);
			if (whole > need) need = whole;
		}
		if (!rx_reserve(c, need)) return X_LOST;
		int64_t left = deadline - now_ms();
		if (left <= 0) {
			fprintf(stderr, "%s: stream: no reply in %d ms\n", c->log, limit);
			return X_LOST;
		}
		bool ask = type == SP_OPEN && open_moot;
		if (ask && open_moot()) {
			fprintf(stderr, "%s: stream: an open given up, no longer wanted\n", c->log);
			return X_LOST;
		}
		struct pollfd p = {.fd = fd, .events = POLLIN};
		int r = poll(&p, 1, (int)(ask && left > MOOT_MS ? MOOT_MS : left));
		if (r < 0 && errno == EINTR) continue;
		if (r == 0) continue; /* the deadline, next time round */
		ssize_t got = r > 0 ? recv(fd, c->rx + c->rx_len, c->rx_cap - c->rx_len, 0) : -1;
		if (got < 0 && (errno == EINTR || errno == EAGAIN)) continue;
		if (got <= 0) {
			fprintf(stderr, "%s: stream channel closed\n", c->log);
			return X_LOST;
		}
		c->rx_len += (size_t)got;
	}
}

/* An ERR reply's code, as a NUL-terminated copy. */
static void err_code(const sp_frame_t *rep, char *code, size_t cap) {
	const char *st[1];
	size_t ln[1];
	sp_fields(rep->payload, rep->len, st, ln, 1);
	snprintf(code, cap, "%.*s", (int)ln[0], st[0]);
}

/* The codes that mean the source is gone, not the track: rejected (the saved
 * sign-in no longer works) holds for the rest of that helper's life, and
 * not_premium for every track, so they must pause the queue, not skip every
 * track of it. */
static bool code_lost(const char *code) {
	return strcmp(code, "offline") == 0 || strcmp(code, "signed_out") == 0 || strcmp(code, "rejected") == 0 ||
		   strcmp(code, "not_premium") == 0;
}

/* READs the rest of the block at s->pos (at most) into a cache slot: the
 * least recently used. NULL on a failure, s->lost set when the source went. */
static cached_t *fetch(stream_t *s) {
	chan_t *c = s->c;
	cached_t *slot = &s->cache[0];
	for (int i = 1; i < CACHED; i++)
		if (s->cache[i].used < slot->used) slot = &s->cache[i];
	if (!slot->data && !(slot->data = malloc(BLOCK_BYTES))) return NULL;
	slot->len = 0;
	uint64_t want = BLOCK_BYTES - s->pos % BLOCK_BYTES;
	if (want > s->size - s->pos) want = s->size - s->pos;
	char off[24], len[24];
	snprintf(off, sizeof off, "%llu", (unsigned long long)s->pos);
	snprintf(len, sizeof len, "%llu", (unsigned long long)want);
	const char *fields[] = {s->handle, off, len};
	ssize_t got = -1;
	pthread_mutex_lock(&c->io_mu);
	sp_frame_t rep;
	xres_t r = exchange(c, s->gen, SP_READ, fields, 3, limit_ms(c), &rep);
	if (r == X_OK && rep.len > 0 && rep.len <= want) {
		memcpy(slot->data, rep.payload, rep.len);
		slot->start = s->pos;
		slot->len = rep.len;
		got = (ssize_t)rep.len;
	} else if (r == X_OK) {
		fprintf(stderr, "%s: READ of %llu at %llu gave %zu bytes\n", c->log, (unsigned long long)want,
				(unsigned long long)s->pos, rep.len);
	} else if (r == X_ERR) {
		char code[32];
		err_code(&rep, code, sizeof code);
		if (code_lost(code))
			atomic_store(&s->lost, true);
		else
			fprintf(stderr, "%s: READ failed: %s\n", c->log, code);
	} else {
		atomic_store(&s->lost, true);
	}
	pthread_mutex_unlock(&c->io_mu);
	return got > 0 ? slot : NULL;
}

/* From the cache, else one READ of the rest of the block (the helper's
 * block: a READ never asks across one). */
static ssize_t stream_read(void *cookie, char *buf, size_t n) {
	stream_t *s = cookie;
	chan_t *c = s->c;
	pthread_mutex_lock(&c->st_mu);
	if (s->gen != c->gen) atomic_store(&s->lost, true); /* of an earlier channel */
	pthread_mutex_unlock(&c->st_mu);
	if (atomic_load(&s->lost)) {
		errno = EIO;
		return -1;
	}
	if (s->pos >= s->size || n == 0) return 0;
	cached_t *hit = NULL;
	for (int i = 0; i < CACHED && !hit; i++)
		if (s->cache[i].len && s->pos >= s->cache[i].start && s->pos - s->cache[i].start < s->cache[i].len)
			hit = &s->cache[i];
	if (!hit && !(hit = fetch(s))) {
		errno = EIO;
		return -1;
	}
	hit->used = ++s->uses;
	size_t at = (size_t)(s->pos - hit->start);
	size_t k = hit->len - at < n ? hit->len - at : n;
	memcpy(buf, hit->data + at, k);
	s->pos += k;
	return (ssize_t)k;
}

/* Local: the next read asks from there. */
static int stream_seek(void *cookie, off64_t *offset, int whence) {
	stream_t *s = cookie;
	int64_t base = whence == SEEK_SET ? 0 : whence == SEEK_CUR ? (int64_t)s->pos : whence == SEEK_END ? (int64_t)s->size : -1;
	if (base < 0 || (*offset < 0 && -*offset > base)) {
		errno = EINVAL;
		return -1;
	}
	s->pos = (uint64_t)(base + *offset);
	*offset = (off64_t)s->pos;
	return 0;
}

/* Sends CLOSE (unless the stream is lost: its channel or the network is
 * gone), waiting at most 1 s for its OK, ignoring a failure. */
static int stream_close(void *cookie) {
	stream_t *s = cookie;
	chan_t *c = s->c;
	pthread_mutex_lock(&c->st_mu);
	for (stream_t **p = &c->streams; *p; p = &(*p)->next)
		if (*p == s) {
			*p = s->next;
			break;
		}
	pthread_mutex_unlock(&c->st_mu);
	if (!atomic_load(&s->lost)) {
		const char *fields[] = {s->handle};
		sp_frame_t rep;
		pthread_mutex_lock(&c->io_mu);
		int limit = limit_ms(c);
		exchange(c, s->gen, SP_CLOSE, fields, 1, limit < CLOSE_LIMIT_MS ? limit : CLOSE_LIMIT_MS, &rep);
		pthread_mutex_unlock(&c->io_mu);
	}
	for (int i = 0; i < CACHED; i++) free(s->cache[i].data);
	free(s);
	return 0;
}

/* A field as a NUL-terminated copy in v (cap bytes); false when it does not
 * fit. */
static bool field_str(const char *p, size_t len, char *v, size_t cap) {
	if (len >= cap) return false;
	memcpy(v, p, len);
	v[len] = '\0';
	return true;
}

/* A gain field: empty (unknown) or not a number is NAN. */
static float gain_field(const char *p, size_t len) {
	char v[32], *end;
	if (!len || !field_str(p, len, v, sizeof v)) return NAN;
	float f = strtof(v, &end);
	return *end || !isfinite(f) ? NAN : f;
}

static void remember(chan_t *c, const char *path, int kbps, const media_gain_t *g) {
	pthread_mutex_lock(&c->st_mu);
	int at = -1;
	for (int i = 0; i < RECENT; i++)
		if (strcmp(c->recent[i].path, path) == 0) at = i;
	if (at < 0) {
		at = c->recent_next;
		c->recent_next = (c->recent_next + 1) % RECENT;
	}
	snprintf(c->recent[at].path, sizeof c->recent[at].path, "%s", path);
	c->recent[at].kbps = kbps;
	c->recent[at].gain = *g;
	pthread_mutex_unlock(&c->st_mu);
}

static void set_err(char *err, size_t errlen, const char *msg) {
	if (err && errlen) snprintf(err, errlen, "%s", msg);
}

static FILE *source_open(const char *path, bool *lost, char *err, size_t errlen) {
	*lost = false;
	sp_service_t svc = sp_service_of(path);
	if (svc == SVC_COUNT || strlen(path) >= sizeof chans[0].recent[0].path) {
		set_err(err, errlen, "not a track");
		return NULL;
	}
	chan_t *c = &chans[svc];
	const char *fields[] = {path + strlen(sp_track_prefix(svc))};
	stream_t *s = calloc(1, sizeof *s);
	if (!s) {
		set_err(err, errlen, "out of memory");
		return NULL;
	}
	atomic_init(&s->lost, false);
	s->c = c;
	int kbps = 0;
	media_gain_t gain = media_gain_unknown();
	pthread_mutex_lock(&c->io_mu);
	pthread_mutex_lock(&c->st_mu);
	s->gen = c->gen; /* the channel attached now: an attach waits for io_mu */
	pthread_mutex_unlock(&c->st_mu);
	sp_frame_t rep;
	xres_t r = exchange(c, s->gen, SP_OPEN, fields, 1, limit_ms(c), &rep);
	atomic_store(&c->no_premium, false);
	bool ok = false;
	char msg[48];
	if (r == X_LOST) {
		*lost = true;
		snprintf(msg, sizeof msg, "%s: no connection", c->log);
		set_err(err, errlen, msg);
	} else if (r == X_ERR) {
		char code[32];
		err_code(&rep, code, sizeof code);
		*lost = code_lost(code);
		atomic_store(&c->no_premium, strcmp(code, "not_premium") == 0);
		snprintf(msg, sizeof msg, "%s: %s", c->log, code);
		set_err(err, errlen, msg);
	} else {
		const char *st[7];
		size_t ln[7];
		size_t nf = sp_fields(rep.payload, rep.len, st, ln, 7);
		char size[24], rate[8] = "", *end;
		if (nf >= 3 && ln[0] && ln[1] && field_str(st[0], ln[0], s->handle, sizeof s->handle) &&
			field_str(st[1], ln[1], size, sizeof size)) {
			s->size = strtoull(size, &end, 10);
			ok = !*end;
			if (field_str(st[2], ln[2], rate, sizeof rate)) kbps = (int)strtol(rate, NULL, 10);
			float *v[] = {&gain.track_db, &gain.track_peak, &gain.album_db, &gain.album_peak};
			for (size_t i = 0; i < 4 && 3 + i < nf; i++) *v[i] = gain_field(st[3 + i], ln[3 + i]);
		}
		if (!ok) {
			fprintf(stderr, "%s: OPEN reply not understood\n", c->log);
			snprintf(msg, sizeof msg, "%s: bad reply", c->log);
			set_err(err, errlen, msg);
		}
	}
	pthread_mutex_unlock(&c->io_mu);
	cookie_io_functions_t io = {.read = stream_read, .seek = stream_seek, .close = stream_close};
	FILE *f = ok ? fopencookie(s, "rb", io) : NULL;
	if (!f) {
		if (ok) set_err(err, errlen, "out of memory");
		free(s); /* (an opened handle the helper keeps is dropped with its LRU) */
		return NULL;
	}
	s->file = f;
	pthread_mutex_lock(&c->st_mu);
	s->next = c->streams;
	c->streams = s;
	pthread_mutex_unlock(&c->st_mu);
	remember(c, path, kbps, &gain);
	return f;
}

static bool source_lost(FILE *f) {
	bool lost = false;
	for (chan_t *c = chans; c < chans + SVC_COUNT; c++) {
		pthread_mutex_lock(&c->st_mu);
		for (stream_t *s = c->streams; s; s = s->next)
			if (s->file == f) lost = atomic_load(&s->lost);
		pthread_mutex_unlock(&c->st_mu);
	}
	return lost;
}

static bool source_gain(const char *path, media_gain_t *g) {
	bool found = false;
	sp_service_t svc = sp_service_of(path);
	if (svc == SVC_COUNT) return false;
	chan_t *c = &chans[svc];
	pthread_mutex_lock(&c->st_mu);
	for (int i = 0; i < RECENT; i++)
		if (c->recent[i].path[0] && strcmp(c->recent[i].path, path) == 0) {
			*g = c->recent[i].gain;
			found = true;
		}
	pthread_mutex_unlock(&c->st_mu);
	return found;
}

/* TIDAL's files: FLAC, or AAC in an MP4. */
static media_kind_t tidal_kind(FILE *f) {
	char head[8] = "";
	size_t n = fread(head, 1, sizeof head, f);
	if (fseek(f, 0, SEEK_SET) != 0) return MEDIA_NONE;
	if (n >= 4 && memcmp(head, "fLaC", 4) == 0) return MEDIA_FLAC;
	if (n == 8 && memcmp(head + 4, "ftyp", 4) == 0) return MEDIA_MP4;
	return MEDIA_NONE;
}

static const decoder_source_t sources[SVC_COUNT] = {
	[SVC_SPOTIFY] = {.prefix = "spotify:", .open = source_open, .lost = source_lost, .gain = source_gain, .buf_bytes = BLOCK_BYTES},
	[SVC_TIDAL] = {.prefix = "tidal:", .open = source_open, .kind = tidal_kind, .lost = source_lost, .gain = source_gain,
				   .buf_bytes = BLOCK_BYTES},
};

const decoder_source_t *spstream_source(sp_service_t svc) {
	return &sources[svc];
}

int spstream_kbps(const char *path) {
	int kbps = 0;
	sp_service_t svc = sp_service_of(path);
	if (svc == SVC_COUNT) return 0;
	chan_t *c = &chans[svc];
	pthread_mutex_lock(&c->st_mu);
	for (int i = 0; i < RECENT; i++)
		if (c->recent[i].path[0] && strcmp(c->recent[i].path, path) == 0) kbps = c->recent[i].kbps;
	pthread_mutex_unlock(&c->st_mu);
	return kbps;
}

bool spstream_no_premium(sp_service_t svc) {
	return atomic_load(&chans[svc].no_premium);
}

void spstream_set_moot(bool (*moot)(void)) {
	open_moot = moot;
}

void spstream_set_away(sp_service_t svc, bool away) {
	atomic_store(&chans[svc].away, away);
}

void spstream_detach(sp_service_t svc) {
	chan_t *c = &chans[svc];
	pthread_mutex_lock(&c->st_mu);
	int fd = c->fd;
	c->fd = -1;
	c->gen++; /* every stream of it is lost from here, and asks it nothing */
	pthread_mutex_unlock(&c->st_mu);
	if (fd < 0) return;
	shutdown(fd, SHUT_RDWR); /* a read blocked in poll wakes, and finds it closed */
	/* That read has returned once its exchange lets io_mu go: nothing uses fd
	 * after this. */
	pthread_mutex_lock(&c->io_mu);
	pthread_mutex_unlock(&c->io_mu);
}

void spstream_attach(sp_service_t svc, int fd) {
	chan_t *c = &chans[svc];
	spstream_detach(svc);
	pthread_mutex_lock(&c->io_mu);
	c->rx_len = c->rx_taken = 0;
	c->broken = false;
	pthread_mutex_lock(&c->st_mu);
	c->fd = fd;
	c->gen++;
	pthread_mutex_unlock(&c->st_mu);
	pthread_mutex_unlock(&c->io_mu);
}
