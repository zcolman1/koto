#include "src/app/spcovers.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "src/core/bgprio.h"
#include "src/core/msgq.h"
#include "src/core/uigate.h"
#include "src/library/thumb.h"
#include "src/library/thumb_src.h"
#include "src/ui/thumbs.h"
#include "src/ui/ui.h"

#define JOBS_MAX 8
#define DONE_MAX 16
#define HAVE_MAX (SPCOVERS_MAX_SETS + 16)
#define FAILED_MAX 32
#define FAILED_MS 60000
#define SYNC_SETS 16      /* a sync once this many sets were written since the last, */
#define SYNC_IDLE_MS 3000 /* or once none was for this long */

typedef struct {
	char key[17]; /* "": stop */
	uint8_t *jpeg; /* the picture's bytes (len of them), or NULL: */
	size_t len;
	char *path;    /* its file in the directory, the job's to delete */
} job_t;

typedef struct {
	uint64_t id;    /* the 15 hex digits */
	int64_t mtime;
} set_t;

static struct {
	bool up;
	char *dir;
	pthread_t thread;
	msgq_t *jobs, *done;
	pthread_mutex_t mu; /* the sets, the failures and the busy keys */
	bool scanned;       /* have is whole: until then (the first moments) a key not in it is looked for on the card */
	set_t have[HAVE_MAX];
	size_t nhave, max_sets; /* SPCOVERS_MAX_SETS (R1_SPOTIFY_COVER_SETS lowers it for the host checks) */
	struct {
		uint64_t id, until_ms;
		bool bad; /* the picture itself can't be made (not an image, too large, damaged), not a passing failure */
	} failed[FAILED_MAX];
	size_t nfailed; /* the ring's fill, then it wraps at next_failed */
	size_t next_failed;
	uint64_t busy[JOBS_MAX + 2]; /* the keys queued or being made, from spcovers_want to the worker's finish */
	size_t nbusy;
	unsigned delay_ms; /* R1_SPOTIFY_COVER_DELAY_MS: the worker waits this long before each (host checks) */
	atomic_bool stopping; /* spcovers_shutdown: a PNG being decoded stops between its rows */
} sc;

static uint64_t now_ms(void) {
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u + 1;
}

/* The id of a key "S<15 hex>"; false for anything else. */
static bool key_id(const char *key, uint64_t *id) {
	if (!key || key[0] != 'S' || strlen(key) != 16) return false;
	for (int i = 1; i < 16; i++)
		if (!isxdigit((unsigned char)key[i])) return false;
	*id = strtoull(key + 1, NULL, 16);
	return true;
}

/* ---- the sets (under mu) ---------------------------------------------------------- */

static size_t have_find(uint64_t id) {
	for (size_t i = 0; i < sc.nhave; i++)
		if (sc.have[i].id == id) return i;
	return sc.nhave;
}

static void remove_set_files(uint64_t id) {
	char path[1100];
	thumb_path(path, sizeof path, sc.dir, id);
	unlink(path);
}

/* Room for one more set: the oldest by mtime beyond SPCOVERS_MAX_SETS - 1 are deleted. */
static void make_room(void) {
	while (sc.nhave >= sc.max_sets) {
		size_t oldest = 0;
		for (size_t i = 1; i < sc.nhave; i++)
			if (sc.have[i].mtime < sc.have[oldest].mtime) oldest = i;
		remove_set_files(sc.have[oldest].id);
		sc.have[oldest] = sc.have[--sc.nhave];
	}
}

static void have_add(uint64_t id) {
	size_t i = have_find(id);
	if (i == sc.nhave) {
		if (sc.nhave == HAVE_MAX) return;
		sc.nhave++;
	}
	sc.have[i] = (set_t){id, (int64_t)time(NULL)};
}

static bool busy_has(uint64_t id) {
	for (size_t i = 0; i < sc.nbusy; i++)
		if (sc.busy[i] == id) return true;
	return false;
}

static void busy_add(uint64_t id) {
	if (sc.nbusy < sizeof sc.busy / sizeof *sc.busy) sc.busy[sc.nbusy++] = id;
}

static void busy_remove(uint64_t id) {
	for (size_t i = 0; i < sc.nbusy; i++)
		if (sc.busy[i] == id) {
			sc.busy[i] = sc.busy[--sc.nbusy];
			return;
		}
}

/* "S<15 hex>.in": a picture spcovers_want_file took, its id. */
static bool in_file(const char *name, uint64_t *id) {
	char key[17];
	if (strlen(name) != 19 || strcmp(name + 16, ".in") != 0) return false;
	memcpy(key, name, 16);
	key[16] = '\0';
	return key_id(key, id);
}

/* The sets already in the directory (a file 0<15 hex>.r1c each), by their mtime; every other file (a .tmp or a .in a
 * crash left, an old set's .r1t files from before covers were packed: fetched again when shown) is removed, and a .r1c
 * of another length. The worker's first work, so that the start does not wait for the card: it writes no set
 * meanwhile, and a .in of this run is busy before it is there. */
static void scan_dir(void) {
	DIR *d = opendir(sc.dir);
	struct dirent *e;
	while (d && !atomic_load(&sc.stopping) && (e = readdir(d))) {
		if (e->d_name[0] == '.') continue;
		unsigned long long id;
		uint64_t in;
		char path[1100];
		struct stat st;
		snprintf(path, sizeof path, "%s/%s", sc.dir, e->d_name);
		uigate_wait(THUMB_GATE_MS);
		bool set = strlen(e->d_name) == 20 && strcmp(e->d_name + 16, ".r1c") == 0 && sscanf(e->d_name, "%16llx", &id) == 1 &&
				   stat(path, &st) == 0 && st.st_size == THUMB_FILE_BYTES;
		if (!set && !in_file(e->d_name, &in)) {
			unlink(path);
			continue;
		}
		pthread_mutex_lock(&sc.mu); /* (over a .in's unlink too: one of this run may be about to take its place) */
		if (set && sc.nhave < HAVE_MAX)
			sc.have[sc.nhave++] = (set_t){id, (int64_t)st.st_mtime};
		else if (set || !busy_has(in))
			unlink(path);
		pthread_mutex_unlock(&sc.mu);
	}
	if (d) closedir(d);

	/* What the last run wrote after its last sync may be there in part, if the power went: the newest are read whole
	 * (thumb_check deletes a damaged one; the loader would too, but then nothing asks for it again before the next
	 * start). */
	set_t newest[SYNC_SETS];
	size_t n = 0;
	for (size_t i = 0; i < sc.nhave; i++) { /* (only this thread changes have) */
		size_t at = n;
		while (at && newest[at - 1].mtime < sc.have[i].mtime) at--;
		if (at == SYNC_SETS) continue;
		if (n < SYNC_SETS) n++;
		memmove(&newest[at + 1], &newest[at], (n - 1 - at) * sizeof *newest);
		newest[at] = sc.have[i];
	}
	for (size_t i = 0; i < n && !atomic_load(&sc.stopping); i++) {
		char path[1100];
		thumb_path(path, sizeof path, sc.dir, newest[i].id);
		uigate_wait(THUMB_GATE_MS);
		if (thumb_check(path, NULL) || access(path, F_OK) == 0) continue; /* (there, but not to be read just now) */
		printf("covers: a damaged one removed\n");
		pthread_mutex_lock(&sc.mu);
		sc.have[have_find(newest[i].id)] = sc.have[sc.nhave - 1];
		sc.nhave--;
		pthread_mutex_unlock(&sc.mu);
	}
	pthread_mutex_lock(&sc.mu);
	sc.scanned = true;
	pthread_mutex_unlock(&sc.mu);
}

/* ---- the worker ------------------------------------------------------------------- */

static void fail(uint64_t id, bool bad);

/* thumb's messages for a picture that can't be made whatever is tried again (not an image, too large, damaged), as
 * against the card, the memory or a read failing, which may pass. */
static bool picture_bad(const char *err) {
	static const char *const bad[] = {"not an image", "too large", "cannot decode", "empty", "cut short"};
	for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++)
		if (strncmp(err, bad[i], strlen(bad[i])) == 0) return true;
	return false;
}

static void *worker(void *arg) {
	(void)arg;
	bgprio("covers");
	scan_dir();
	size_t unsynced = 0; /* sets written since the last sync: each has its sums, so none needs its own */
	job_t j;
	for (;;) {
		if (unsynced >= SYNC_SETS || !msgq_pop_wait(sc.jobs, &j, unsynced ? SYNC_IDLE_MS : -1)) {
			if (unsynced) thumb_sync(sc.dir, NULL);
			unsynced = 0;
			continue;
		}
		if (!j.key[0]) break;
		if (sc.delay_ms) usleep(sc.delay_ms * 1000u);
		uint64_t id = 0;
		bool ok = false;
		thumb_t t[THUMB_SIZES];
		char err[128] = "bad key";
		bool made = false;
		if (key_id(j.key, &id) && j.path) {
			int fd = open(j.path, O_RDONLY | O_CLOEXEC);
			struct stat st;
			if (fd < 0 || fstat(fd, &st) != 0)
				snprintf(err, sizeof err, "cannot open: %s", strerror(errno));
			else
				made = thumb_make_file(fd, 0, (uint64_t)st.st_size, sc.dir, &sc.stopping, t, NULL, err, sizeof err);
			if (fd >= 0) close(fd);
		} else if (key_id(j.key, &id)) {
			made = thumb_make(j.jpeg, j.len, t, err, sizeof err);
		}
		if (made) {
			pthread_mutex_lock(&sc.mu);
			if (have_find(id) == sc.nhave) make_room();
			pthread_mutex_unlock(&sc.mu);
			ok = thumb_write_set(sc.dir, id, t, NULL);
			unsynced += ok;
			if (!ok) snprintf(err, sizeof err, "cannot write: %s", strerror(errno));
			thumb_free(t);
		}
		free(j.jpeg);
		if (j.path) unlink(j.path);
		free(j.path);
		if (ok) {
			pthread_mutex_lock(&sc.mu);
			have_add(id);
			pthread_mutex_unlock(&sc.mu);
		} else {
			printf("covers: %s: %s\n", j.key, err); /* Spotify's, a podcast's or a station's */
			fail(id, !made && picture_bad(err));
		}
		pthread_mutex_lock(&sc.mu);
		busy_remove(id);
		pthread_mutex_unlock(&sc.mu);
		msgq_push(sc.done, &(char[17]){0}); /* the UI thread looks again (a failure too: it may drop a pending key) */
	}
	if (unsynced) thumb_sync(sc.dir, NULL);
	return NULL;
}

bool spcovers_start(const char *dir) {
	if (sc.up) spcovers_shutdown();
	if (mkdir(dir, 0755) != 0 && errno != EEXIST) {
		printf("covers: cannot make %s: %s\n", dir, strerror(errno));
		return false;
	}
	memset(&sc, 0, sizeof sc);
	sc.dir = strdup(dir);
	sc.max_sets = SPCOVERS_MAX_SETS;
	atomic_store(&sc.stopping, false);
	if (getenv("R1_SPOTIFY_COVER_DELAY_MS")) sc.delay_ms = (unsigned)atoi(getenv("R1_SPOTIFY_COVER_DELAY_MS"));
	const char *cap = getenv("R1_SPOTIFY_COVER_SETS");
	if (cap && atoi(cap) > 0 && (size_t)atoi(cap) < SPCOVERS_MAX_SETS) sc.max_sets = (size_t)atoi(cap);
	sc.jobs = msgq_create(sizeof(job_t), JOBS_MAX);
	sc.done = msgq_create(17, DONE_MAX);
	if (!sc.dir || !sc.jobs || !sc.done) goto fail;
	pthread_mutex_init(&sc.mu, NULL);
	if (pthread_create(&sc.thread, NULL, worker, NULL) != 0) {
		pthread_mutex_destroy(&sc.mu);
		goto fail;
	}
	sc.up = true;
	printf("covers: in %s (Spotify, podcasts, radio)\n", dir);
	return true;

fail:
	msgq_destroy(sc.jobs);
	msgq_destroy(sc.done);
	free(sc.dir);
	memset(&sc, 0, sizeof sc);
	return false;
}

void spcovers_want(const char *key, const uint8_t *jpeg, size_t len) {
	uint64_t id;
	if (!sc.up || !key_id(key, &id) || !jpeg || !len || spcovers_busy(key)) return;
	job_t j = {.len = len};
	snprintf(j.key, sizeof j.key, "%s", key);
	j.jpeg = malloc(len);
	if (!j.jpeg) return;
	memcpy(j.jpeg, jpeg, len);
	pthread_mutex_lock(&sc.mu);
	busy_add(id);
	pthread_mutex_unlock(&sc.mu);
	if (!msgq_push(sc.jobs, &j)) { /* full: asked for again at the next bind */
		free(j.jpeg);
		pthread_mutex_lock(&sc.mu);
		busy_remove(id);
		pthread_mutex_unlock(&sc.mu);
	}
}

bool spcovers_want_file(const char *key, const char *path) {
	uint64_t id;
	if (!sc.up || !key_id(key, &id) || spcovers_busy(key)) return false;
	job_t j = {.path = malloc(strlen(sc.dir) + 24)};
	if (!j.path) return false;
	snprintf(j.key, sizeof j.key, "%s", key);
	sprintf(j.path, "%s/%s.in", sc.dir, key); /* (scan_dir deletes one a crash left) */
	pthread_mutex_lock(&sc.mu);
	busy_add(id); /* (before the file is there: scan_dir leaves it) */
	pthread_mutex_unlock(&sc.mu);
	bool taken = rename(path, j.path) == 0;
	if (!taken) printf("covers: %s: cannot take %s: %s\n", key, path, strerror(errno));
	if (!taken || !msgq_push(sc.jobs, &j)) { /* full: asked for again at the next bind */
		if (taken) unlink(j.path);
		free(j.path);
		pthread_mutex_lock(&sc.mu);
		busy_remove(id);
		pthread_mutex_unlock(&sc.mu);
		return false;
	}
	return true;
}

bool spcovers_busy(const char *key) {
	uint64_t id;
	if (!sc.up || !key_id(key, &id)) return false;
	pthread_mutex_lock(&sc.mu);
	bool busy = busy_has(id);
	pthread_mutex_unlock(&sc.mu);
	return busy;
}

bool spcovers_have(const char *key) {
	uint64_t id;
	if (!sc.up || !key_id(key, &id)) return false;
	pthread_mutex_lock(&sc.mu);
	bool have = have_find(id) < sc.nhave, scanned = sc.scanned;
	pthread_mutex_unlock(&sc.mu);
	if (have || scanned) return have;
	char path[1100];
	thumb_path(path, sizeof path, sc.dir, id);
	return access(path, F_OK) == 0;
}

static void fail(uint64_t id, bool bad) {
	pthread_mutex_lock(&sc.mu);
	sc.failed[sc.next_failed].id = id;
	sc.failed[sc.next_failed].until_ms = now_ms() + FAILED_MS;
	sc.failed[sc.next_failed].bad = bad;
	sc.next_failed = (sc.next_failed + 1) % FAILED_MAX;
	if (sc.nfailed < FAILED_MAX) sc.nfailed++;
	pthread_mutex_unlock(&sc.mu);
}

void spcovers_fail(const char *key) {
	uint64_t id;
	if (!sc.up || !key_id(key, &id)) return;
	fail(id, false);
}

bool spcovers_unmakeable(const char *key) {
	uint64_t id;
	if (!sc.up || !key_id(key, &id)) return false;
	bool bad = false;
	pthread_mutex_lock(&sc.mu);
	for (size_t k = 1; k <= sc.nfailed; k++) { /* newest first: next_failed is the next to be written */
		size_t i = (sc.next_failed + FAILED_MAX - k) % FAILED_MAX;
		if (sc.failed[i].id == id) {
			bad = sc.failed[i].bad;
			break;
		}
	}
	pthread_mutex_unlock(&sc.mu);
	return bad;
}

bool spcovers_failed(const char *key) {
	uint64_t id;
	if (!sc.up) return true; /* no card: nothing can be made, so nothing is asked for */
	if (!key_id(key, &id)) return false;
	bool failed = false;
	uint64_t now = now_ms();
	pthread_mutex_lock(&sc.mu);
	for (size_t i = 0; i < sc.nfailed; i++)
		if (sc.failed[i].id == id && now < sc.failed[i].until_ms) failed = true;
	pthread_mutex_unlock(&sc.mu);
	return failed;
}

int spcovers_event_fd(void) {
	return sc.up ? msgq_fd(sc.done) : -1;
}

void spcovers_dispatch(void) {
	if (!sc.up) return;
	char k[17];
	bool any = false;
	while (msgq_pop(sc.done, k)) any = true;
	if (!any) return;
	thumbs_forget_failed(); /* a key that had no file may have one now */
	ui_spotify_changed();
}

void spcovers_shutdown(void) {
	if (!sc.up) return;
	job_t stop = {{0}, NULL, 0, NULL};
	atomic_store(&sc.stopping, true);
	while (!msgq_push(sc.jobs, &stop)) usleep(10000);
	pthread_join(sc.thread, NULL);
	job_t j;
	while (msgq_pop(sc.jobs, &j)) {
		free(j.jpeg);
		if (j.path) unlink(j.path);
		free(j.path);
	}
	msgq_destroy(sc.jobs);
	msgq_destroy(sc.done);
	pthread_mutex_destroy(&sc.mu);
	free(sc.dir);
	memset(&sc, 0, sizeof sc);
}
