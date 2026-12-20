/* fopencookie, F_SETPIPE_SZ */
#define _GNU_SOURCE
#include "src/app/radiostream.h"

#include "src/app/radiologic.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <time.h>
#include <unistd.h>

#define PREFIX "radio:"
#define PIPE_BYTES (256 * 1024)
#define HEAD_MAX 512
#define POLL_MS 16000      /* r1net gives up after 15 s without bytes: its error line comes first */
#define BUF_BYTES 32768    /* the stream's stdio buffer: read in order, it needs no file's 256 KiB */
#define SKIP_BYTES 4096
#define KIND_HEAD 64       /* an Ogg stream's head that shows Opus: "OpusHead" at byte 28 of its first page */
#define KIND_WAIT_MS 3000  /* the longest kind waits for that much of a station slow to start */

/* One open stream: a FILE's cookie. */
typedef struct rstream {
	FILE *file;
	unsigned gen;      /* the attach it was opened on */
	int fd;
	char format[8];
	uint8_t head[HEAD_MAX];
	size_t head_len, head_at;
	uint64_t pos;      /* bytes handed out */
	atomic_bool lost;
	struct rstream *next;
} rstream_t;

/* io_mu: held by a read across its poll and read(2); detach waits on it. st_mu guards the attach and the streams,
 * and is never held across I/O that waits. */
static pthread_mutex_t io_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t st_mu = PTHREAD_MUTEX_INITIALIZER;
static int att_fd = -1;
static bool attached, taken;
static unsigned att_gen;
static char att_path[64], att_format[8];
static uint8_t att_head[HEAD_MAX];
static size_t att_head_len;
static int wake_fd = -1; /* an eventfd: a detach wakes a read polling the pipe */
static rstream_t *streams;

bool radiostream_pipe(int fds[2]) {
	if (pipe2(fds, O_CLOEXEC) < 0) return false;
	if (fcntl(fds[0], F_SETPIPE_SZ, PIPE_BYTES) < 0) fprintf(stderr, "radio: pipe stays small: %s\n", strerror(errno));
	fcntl(fds[0], F_SETFL, fcntl(fds[0], F_GETFL) | O_NONBLOCK);
	return true;
}

/* Whether s's attach is still the one there. */
static bool current(const rstream_t *s) {
	pthread_mutex_lock(&st_mu);
	bool ok = attached && att_gen == s->gen;
	pthread_mutex_unlock(&st_mu);
	return ok;
}

static ssize_t lose(rstream_t *s, const char *why) {
	if (!atomic_exchange(&s->lost, true) && why) fprintf(stderr, "radio: stream lost: %s\n", why);
	errno = EIO;
	return -1;
}

static ssize_t stream_read(void *cookie, char *buf, size_t n) {
	rstream_t *s = cookie;
	if (atomic_load(&s->lost)) return lose(s, NULL);
	if (n == 0) return 0;
	if (s->head_at < s->head_len) {
		size_t k = s->head_len - s->head_at < n ? s->head_len - s->head_at : n;
		memcpy(buf, s->head + s->head_at, k);
		s->head_at += k;
		s->pos += k;
		return (ssize_t)k;
	}
	pthread_mutex_lock(&io_mu);
	ssize_t got = -1;
	const char *why = NULL;
	for (;;) {
		if (!current(s)) {
			why = NULL; /* detached: the app knows why */
			break;
		}
		struct pollfd p[2] = {{.fd = s->fd, .events = POLLIN}, {.fd = wake_fd, .events = POLLIN}};
		int r = poll(p, wake_fd >= 0 ? 2 : 1, POLL_MS);
		if (r < 0 && errno == EINTR) continue;
		if (r < 0) {
			why = strerror(errno);
			break;
		}
		if (r == 0) {
			why = "no audio in 16 s";
			break;
		}
		if (wake_fd >= 0 && (p[1].revents & POLLIN)) {
			uint64_t v;
			(void)!read(wake_fd, &v, sizeof v); /* cleared: whether it was for this attach is looked at above */
			continue;
		}
		ssize_t k = read(s->fd, buf, n);
		if (k < 0 && (errno == EINTR || errno == EAGAIN)) continue;
		if (k < 0) why = strerror(errno);
		else if (k == 0) why = "the pipe closed";
		else got = k;
		break;
	}
	pthread_mutex_unlock(&io_mu);
	if (got < 0) return lose(s, why);
	s->pos += (uint64_t)got;
	return got;
}

/* Forward only: the bytes up to the place are read and dropped. */
static int stream_seek(void *cookie, off64_t *offset, int whence) {
	rstream_t *s = cookie;
	int64_t to = whence == SEEK_CUR ? (int64_t)s->pos + *offset : whence == SEEK_SET ? *offset : -1;
	if (to < (int64_t)s->pos) {
		errno = EINVAL;
		return -1;
	}
	char skip[SKIP_BYTES];
	while ((int64_t)s->pos < to) {
		int64_t left = to - (int64_t)s->pos;
		if (stream_read(s, skip, left < (int64_t)sizeof skip ? (size_t)left : sizeof skip) < 0) return -1;
	}
	*offset = (off64_t)s->pos;
	return 0;
}

static int stream_close(void *cookie) {
	rstream_t *s = cookie;
	pthread_mutex_lock(&st_mu);
	for (rstream_t **p = &streams; *p; p = &(*p)->next)
		if (*p == s) {
			*p = s->next;
			break;
		}
	pthread_mutex_unlock(&st_mu);
	free(s); /* the fd is radio.c's */
	return 0;
}

static void set_err(char *err, size_t errlen, const char *msg) {
	if (err && errlen) snprintf(err, errlen, "%s", msg);
}

static FILE *source_open(const char *path, bool *lost, char *err, size_t errlen) {
	*lost = false;
	rstream_t *s = calloc(1, sizeof *s);
	if (!s) {
		set_err(err, errlen, "out of memory");
		return NULL;
	}
	atomic_init(&s->lost, false);
	pthread_mutex_lock(&st_mu);
	bool ok = attached && !taken && strcmp(path, att_path) == 0;
	if (ok) {
		taken = true;
		s->gen = att_gen;
		s->fd = att_fd;
		memcpy(s->format, att_format, sizeof s->format);
		memcpy(s->head, att_head, att_head_len);
		s->head_len = att_head_len;
	}
	pthread_mutex_unlock(&st_mu);
	if (!ok) {
		free(s);
		*lost = true;
		set_err(err, errlen, "radio: no stream");
		return NULL;
	}
	cookie_io_functions_t io = {.read = stream_read, .seek = stream_seek, .close = stream_close};
	FILE *f = fopencookie(s, "rb", io);
	if (!f) {
		free(s);
		set_err(err, errlen, "out of memory");
		return NULL;
	}
	s->file = f;
	pthread_mutex_lock(&st_mu);
	s->next = streams;
	streams = s;
	pthread_mutex_unlock(&st_mu);
	return f;
}

static rstream_t *find(FILE *f) {
	rstream_t *s = streams;
	while (s && s->file != f) s = s->next;
	return s;
}

static bool source_lost(FILE *f) {
	pthread_mutex_lock(&st_mu);
	rstream_t *s = find(f);
	bool lost = s && atomic_load(&s->lost);
	pthread_mutex_unlock(&st_mu);
	return lost;
}

static int64_t now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* Engine thread, before the stream's first read: s's head topped up from the pipe to KIND_HEAD bytes, waiting at most
 * KIND_WAIT_MS (attach takes only what is there, maybe nothing). A detach, an error or the pipe's end stops it: the
 * reads find out. */
static void head_top_up(rstream_t *s) {
	int64_t until = now_ms() + KIND_WAIT_MS;
	pthread_mutex_lock(&io_mu);
	while (s->head_len < KIND_HEAD && current(s)) {
		int64_t left = until - now_ms();
		if (left <= 0) break;
		struct pollfd p[2] = {{.fd = s->fd, .events = POLLIN}, {.fd = wake_fd, .events = POLLIN}};
		int r = poll(p, wake_fd >= 0 ? 2 : 1, (int)left);
		if (r < 0 && errno == EINTR) continue;
		if (r <= 0) break;
		if (wake_fd >= 0 && (p[1].revents & POLLIN)) {
			uint64_t v;
			(void)!read(wake_fd, &v, sizeof v); /* (as in stream_read) */
			continue;
		}
		ssize_t k = read(s->fd, s->head + s->head_len, HEAD_MAX - s->head_len);
		if (k < 0 && (errno == EINTR || errno == EAGAIN)) continue;
		if (k <= 0) break;
		s->head_len += (size_t)k;
	}
	pthread_mutex_unlock(&io_mu);
}

/* From the head attach took off the pipe; an Ogg stream's topped up when it is too short to tell Opus from Vorbis. */
static media_kind_t source_kind(FILE *f) {
	pthread_mutex_lock(&st_mu);
	rstream_t *s = find(f);
	pthread_mutex_unlock(&st_mu);
	/* (s is the engine's own until it closes f, on this thread) */
	radio_codec_t c = s ? radio_kind(s->format, s->head, s->head_len) : RADIO_CODEC_NONE;
	if (c == RADIO_CODEC_VORBIS && s->pos == 0 && s->head_len < KIND_HEAD) {
		head_top_up(s);
		c = radio_kind(s->format, s->head, s->head_len);
	}
	switch (c) {
	case RADIO_CODEC_MP3: return MEDIA_MP3;
	case RADIO_CODEC_ADTS: return MEDIA_ADTS;
	case RADIO_CODEC_VORBIS: return MEDIA_VORBIS;
	case RADIO_CODEC_OPUS: return MEDIA_OPUS;
	case RADIO_CODEC_NONE: break;
	}
	return MEDIA_NONE;
}

static const decoder_source_t source = {.prefix = PREFIX,
										.live = true,
										.open = source_open,
										.kind = source_kind,
										.lost = source_lost,
										.buf_bytes = BUF_BYTES};

const decoder_source_t *radiostream_source(void) {
	return &source;
}

void radiostream_detach(void) {
	pthread_mutex_lock(&st_mu);
	bool was = attached;
	attached = false;
	att_fd = -1;
	pthread_mutex_unlock(&st_mu);
	if (!was) return;
	uint64_t one = 1;
	if (wake_fd >= 0 && write(wake_fd, &one, sizeof one) < 0) fprintf(stderr, "radio: cannot wake the reader\n");
	/* A read blocked in poll has returned once it lets io_mu go: nothing uses the fd after this. */
	pthread_mutex_lock(&io_mu);
	pthread_mutex_unlock(&io_mu);
}

void radiostream_attach(int fd, const char *path, const char *format, unsigned gen) {
	radiostream_detach();
	pthread_mutex_lock(&io_mu); /* no read runs: the wake is cleared for this attach */
	if (wake_fd < 0) wake_fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
	uint64_t v;
	if (wake_fd >= 0) (void)!read(wake_fd, &v, sizeof v); /* a wake left by the detach before */
	pthread_mutex_lock(&st_mu);
	att_fd = fd;
	att_gen = gen;
	attached = fd >= 0;
	taken = false;
	snprintf(att_path, sizeof att_path, "%s", path ? path : "");
	snprintf(att_format, sizeof att_format, "%s", format ? format : "");
	/* The head only from what is there: this runs on the UI thread, and a station may have sent nothing yet (the attach
	 * after READY_WAIT_MS). A pipe with data (or at its end) answers read at once with what it holds. */
	struct pollfd p = {.fd = fd, .events = POLLIN};
	ssize_t k = fd >= 0 && poll(&p, 1, 0) == 1 && (p.revents & (POLLIN | POLLHUP)) ? read(fd, att_head, sizeof att_head)
																				   : -1;
	att_head_len = k > 0 ? (size_t)k : 0;
	pthread_mutex_unlock(&st_mu);
	pthread_mutex_unlock(&io_mu);
}
