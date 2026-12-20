#include "src/ui/thumbs.h"

#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>

#include "src/core/msgq.h"
#include "src/library/thumb.h"
#include "src/ui/pxscale.h"
#include "src/ui/thumbcache.h"

#define CACHE_BYTES (1u << 20)
#define QUEUE_MAX 32
#define SCHED_BATCH_POLICY 3 /* SCHED_BATCH: <sched.h> gives the name only with _GNU_SOURCE */
#define LOADER_NICE 10
#define DONE_MAX 64 /* finished loads awaiting thumbs_dispatch */
#define MAX_SIZE 400
#define COLORS 64 /* more than the covers a page of a list and the songs around the playing one have */

typedef struct {
	char key[17];
	int size;
	uint32_t epoch; /* failed_epoch when its load began (busy and done only) */
} req_t;

typedef struct {
	req_t r;
	uint32_t gen; /* thumbs_forget drops the loads of an older one */
	bool ok;
	bool retry; /* failed for want of memory, not for the file */
	uint32_t color;
	uint16_t *px; /* malloc'd, size x size */
} done_t;

static struct {
	bool up;
	char *dir;
	char *sdir; /* the Spotify covers' (thumbs_set_spotify_dir); NULL: none */
	pthread_t thread;
	msgq_t *done;
	void (*ready)(void);
	/* The UI thread's alone. */
	thumbcache_t *cache;
	struct {
		char key[17];
		uint32_t color;
	} colors[COLORS]; /* a ring (thumbs_color) */
	size_t next_color;
	req_t *failed;
	size_t nfailed, capfailed;
	/* Shared with the thread, under mu. queue[nq - 1] is the newest and
	 * loads first; busy is the load in flight. */
	pthread_mutex_t mu;
	pthread_cond_t cv;
	req_t queue[QUEUE_MAX];
	size_t nq;
	req_t busy;
	uint32_t gen;
	uint32_t failed_epoch; /* thumbs_forget_failed counts it; a failure of an older epoch is stale */
	bool stop;
} t;

void (*thumbs_load_hook)(const char *key, int size);

static bool same(const req_t *a, const char *key, int size) {
	return a->size == size && strcmp(a->key, key) == 0;
}

/* On the R1's one CPU a thread woken for each row interrupts the UI drawing those rows: an A-Z drag lost two thirds of
 * its frames while covers loaded. A batch thread does not preempt when woken, and at this priority gets the UI's gaps,
 * of which a drag leaves over half the CPU: covers still come as fast as the UI lets them. */
static void yield_to_ui(void) {
	struct sched_param none = {.sched_priority = 0};
	if (sched_setscheduler(0, SCHED_BATCH_POLICY, &none) != 0 || setpriority(PRIO_PROCESS, 0, LOADER_NICE) != 0)
		fprintf(stderr, "thumbs: the loader keeps its priority: %s\n", strerror(errno));
}

/* Reads key's thumbnail of size into px (size x size) from dir (the covers'), or sdir for a Spotify key ("" none). */
static bool read_thumb(const char *key, int size, const char *sdir, uint16_t *px, uint32_t *color) {
	/* "S<15 hex>" is a Spotify cover: the file is 0<15 hex> in its directory. */
	char path[1024], hex[17];
	const char *dir = key[0] != 'S' ? t.dir : sdir[0] ? sdir : NULL;
	if (!dir) return false;
	snprintf(hex, sizeof hex, "%s", key);
	if (hex[0] == 'S') hex[0] = '0';
	thumb_path(path, sizeof path, dir, strtoull(hex, NULL, 16));
	if (thumb_read(path, size, px, color)) return true;
	/* A library cover not converted yet (from before covers were packed): its old file of that size. */
	if (key[0] == 'S') return false;
	thumb_old_path(path, sizeof path, dir, strtoull(hex, NULL, 16), size);
	return thumb_old_read(path, size, px, color);
}

/* read_thumb at any size up to the largest: one between the stored sizes (Cover Flow's 340 or 384 px centre) is read at the
 * next stored size up and scaled down here, so the UI thread only copies it. 1: read; 0: no such cover (or a damaged
 * one); -1: no memory, to be asked for again. */
static int read_any(const char *key, int size, const char *sdir, uint16_t *px, uint32_t *color) {
	int from = 0;
	for (int k = 0; k < THUMB_SIZES && !from; k++)
		if (thumb_sizes[k] >= size) from = thumb_sizes[k];
	if (!from) return 0;
	if (from == size) return read_thumb(key, size, sdir, px, color);
	uint16_t *big = malloc((size_t)from * (size_t)from * sizeof *big);
	if (!big) return -1;
	bool ok = read_thumb(key, from, sdir, big, color);
	if (ok) pxscale_565(big, from, px, size);
	free(big);
	return ok;
}

static void *loader(void *arg) {
	(void)arg;
	yield_to_ui();
	pthread_mutex_lock(&t.mu);
	while (!t.stop) {
		if (t.nq == 0) {
			pthread_cond_wait(&t.cv, &t.mu);
			continue;
		}
		done_t d = {.r = t.queue[--t.nq], .gen = t.gen};
		d.r.epoch = t.failed_epoch;
		t.busy = d.r;
		char sdir[1024]; /* copied under mu: thumbs_set_spotify_dir may replace it */
		snprintf(sdir, sizeof sdir, "%s", t.sdir ? t.sdir : "");
		pthread_mutex_unlock(&t.mu);
		if (thumbs_load_hook)
			thumbs_load_hook(d.r.key, d.r.size);

		d.px = malloc((size_t)d.r.size * (size_t)d.r.size * sizeof *d.px);
		int got = d.px ? read_any(d.r.key, d.r.size, sdir, d.px, &d.color) : -1;
		d.retry = got < 0;
		d.ok = got > 0;
		if (!d.ok) {
			free(d.px);
			d.px = NULL;
		}
		/* Full only when the UI thread stops dispatching: the load is lost
		 * and asked for again at the next bind. */
		if (!msgq_push(t.done, &d))
			free(d.px);

		pthread_mutex_lock(&t.mu);
		t.busy.key[0] = '\0';
	}
	pthread_mutex_unlock(&t.mu);
	return NULL;
}

bool thumbs_init(const char *covers_dir) {
	if (t.up)
		thumbs_shutdown();
	t.dir = strdup(covers_dir);
	t.cache = thumbcache_create(CACHE_BYTES);
	t.done = msgq_create(sizeof(done_t), DONE_MAX);
	if (!t.dir || !t.cache || !t.done)
		goto fail;
	pthread_mutex_init(&t.mu, NULL);
	pthread_cond_init(&t.cv, NULL);
	t.stop = false;
	if (pthread_create(&t.thread, NULL, loader, NULL) != 0) {
		pthread_cond_destroy(&t.cv);
		pthread_mutex_destroy(&t.mu);
		goto fail;
	}
	t.up = true;
	return true;

fail:
	fprintf(stderr, "thumbs: cannot start the loader\n");
	msgq_destroy(t.done);
	thumbcache_destroy(t.cache);
	free(t.dir);
	t.done = NULL;
	t.cache = NULL;
	t.dir = NULL;
	return false;
}

int thumbs_event_fd(void) {
	return t.up ? msgq_fd(t.done) : -1;
}

void thumbs_set_ready_cb(void (*ready)(void)) {
	t.ready = ready;
}

static bool failed(const char *key, int size) {
	for (size_t i = 0; i < t.nfailed; i++)
		if (same(&t.failed[i], key, size))
			return true;
	return false;
}

static void add_failed(const req_t *r) {
	if (t.nfailed == t.capfailed) {
		size_t cap = t.capfailed ? t.capfailed * 2 : 16;
		req_t *f = realloc(t.failed, cap * sizeof *f);
		if (!f)
			return; /* tried again at the next bind */
		t.failed = f;
		t.capfailed = cap;
	}
	t.failed[t.nfailed++] = *r;
}

uint32_t thumbs_color(const char *key) {
	for (size_t i = 0; key[0] && i < COLORS; i++)
		if (strcmp(t.colors[i].key, key) == 0) return t.colors[i].color;
	return 0;
}

static void keep_color(const char *key, uint32_t color) {
	if (key[0] != 'S' || thumbs_color(key)) return;
	snprintf(t.colors[t.next_color].key, sizeof t.colors[0].key, "%s", key);
	t.colors[t.next_color].color = color;
	t.next_color = (t.next_color + 1) % COLORS;
}

void thumbs_dispatch(void) {
	if (!t.up)
		return;
	done_t d;
	bool any = false;
	while (msgq_pop(t.done, &d)) {
		if (d.gen != t.gen) { /* t.gen is only written on this thread */
			free(d.px);
		} else if (d.ok) {
			keep_color(d.r.key, d.color);
			thumbcache_put(t.cache, d.r.key, d.r.size, d.px, d.color);
			any = true;
		} else if (!d.retry && d.r.epoch == t.failed_epoch) {
			add_failed(&d.r); /* an older epoch's failure may be stale: dropped, and asked for again */
		}
	}
	if (any && t.ready)
		t.ready();
}

static bool valid_key(const char *key) {
	size_t n = 0;
	for (; key[n]; n++)
		if (!((key[n] >= '0' && key[n] <= '9') || (key[n] >= 'a' && key[n] <= 'f') || (n == 0 && key[n] == 'S')))
			return false;
	return n == 16;
}

/* Queues key at size as the newest: moved there when already queued, left
 * alone while it loads, the oldest dropped when the queue is full. */
static void request(const char *key, int size) {
	pthread_mutex_lock(&t.mu);
	/* A load that began before thumbs_forget_failed may fail for a file that
	 * is there now: its key queues again. */
	if (!(same(&t.busy, key, size) && t.busy.epoch == t.failed_epoch)) {
		size_t i = 0;
		while (i < t.nq && !same(&t.queue[i], key, size))
			i++;
		if (i == t.nq && t.nq == QUEUE_MAX)
			i = 0; /* the oldest makes room */
		if (i < t.nq) {
			memmove(&t.queue[i], &t.queue[i + 1], (t.nq - i - 1) * sizeof *t.queue);
			t.nq--;
		}
		req_t *r = &t.queue[t.nq++];
		strcpy(r->key, key);
		r->size = size;
		pthread_cond_signal(&t.cv);
	}
	pthread_mutex_unlock(&t.mu);
}

bool thumbs_copy(const char *key, int size, uint16_t *px) {
	if (!t.up || size <= 0 || size > MAX_SIZE || !valid_key(key))
		return false;
	if (key[0] == 'S' && !t.sdir)
		return false; /* no Spotify directory: a placeholder, nothing to load */
	const uint16_t *p = thumbcache_get(t.cache, key, size, NULL);
	if (p) {
		memcpy(px, p, (size_t)size * (size_t)size * sizeof *px);
		return true;
	}
	if (!failed(key, size))
		request(key, size);
	return false;
}

const uint16_t *thumbs_cached(const char *key, int size) {
	if (!t.up || size <= 0 || size > MAX_SIZE || !valid_key(key))
		return NULL;
	if (key[0] == 'S' && !t.sdir)
		return NULL;
	return thumbcache_get(t.cache, key, size, NULL);
}

void thumbs_prefetch(const char *key, int size) {
	if (!t.up || size <= 0 || size > MAX_SIZE || !valid_key(key))
		return;
	if (key[0] == 'S' && !t.sdir)
		return;
	if (thumbcache_get(t.cache, key, size, NULL))
		return;
	if (!failed(key, size))
		request(key, size);
}

bool thumbs_load_now(const char *key, int size, uint16_t *px) {
	if (!t.up || size <= 0 || size > MAX_SIZE || !valid_key(key) || (key[0] == 'S' && !t.sdir))
		return false;
	const uint16_t *p = thumbcache_get(t.cache, key, size, NULL);
	if (p) {
		memcpy(px, p, (size_t)size * (size_t)size * sizeof *px);
		return true;
	}
	if (failed(key, size))
		return false;
	pthread_mutex_lock(&t.mu); /* the loader need not read it too */
	for (size_t i = 0; i < t.nq; i++)
		if (same(&t.queue[i], key, size)) {
			memmove(&t.queue[i], &t.queue[i + 1], (t.nq - i - 1) * sizeof *t.queue);
			t.nq--;
			break;
		}
	req_t r = {.epoch = t.failed_epoch, .size = size};
	pthread_mutex_unlock(&t.mu);
	snprintf(r.key, sizeof r.key, "%s", key);
	uint32_t color;
	int got = read_any(key, size, t.sdir ? t.sdir : "", px, &color); /* t.sdir: written on this thread only */
	if (got <= 0) {
		if (got == 0) add_failed(&r);
		return false;
	}
	keep_color(key, color);
	uint16_t *keep = malloc((size_t)size * (size_t)size * sizeof *keep);
	if (keep) {
		memcpy(keep, px, (size_t)size * (size_t)size * sizeof *keep);
		thumbcache_put(t.cache, key, size, keep, color);
	}
	return true;
}

bool thumbs_failed(const char *key, int size) {
	if (!t.up || size <= 0 || size > MAX_SIZE || !valid_key(key))
		return true;
	if (key[0] == 'S' && !t.sdir)
		return true;
	return failed(key, size);
}

void thumbs_set_spotify_dir(const char *dir) {
	if (!t.up)
		return;
	pthread_mutex_lock(&t.mu);
	free(t.sdir);
	t.sdir = dir ? strdup(dir) : NULL;
	pthread_mutex_unlock(&t.mu);
}

void thumbs_forget(void) {
	if (!t.up)
		return;
	pthread_mutex_lock(&t.mu);
	t.nq = 0;
	t.gen++;
	t.busy.key[0] = '\0'; /* its load is dropped: a new request must queue */
	pthread_mutex_unlock(&t.mu);
	thumbcache_clear(t.cache);
	t.nfailed = 0;
}

void thumbs_forget_failed(void) {
	if (!t.up)
		return;
	pthread_mutex_lock(&t.mu);
	t.failed_epoch++;
	pthread_mutex_unlock(&t.mu);
	t.nfailed = 0;
}

void thumbs_shutdown(void) {
	if (!t.up)
		return;
	pthread_mutex_lock(&t.mu);
	t.stop = true;
	pthread_cond_signal(&t.cv);
	pthread_mutex_unlock(&t.mu);
	pthread_join(t.thread, NULL);
	done_t d;
	while (msgq_pop(t.done, &d))
		free(d.px);
	msgq_destroy(t.done);
	thumbcache_destroy(t.cache);
	pthread_cond_destroy(&t.cv);
	pthread_mutex_destroy(&t.mu);
	free(t.dir);
	free(t.sdir);
	free(t.failed);
	void (*ready)(void) = t.ready;
	memset(&t, 0, sizeof t);
	t.ready = ready;
}
