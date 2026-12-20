#include "src/app/state.h"

#include "src/core/fsutil.h"
#include "src/core/prefs.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define STATE_HEADER "r1player-state 1"
#define POSITION_HEADER "r1player-position 1"
#define MAX_PATHS 1000000 /* a sanity bound on a file we did not write */
#define ORDER_DIGITS 10 /* of a place in the order line: size_t is 32 bits on the R1, and no queue comes near 1e10 */

static bool valid_values(const app_state_t *s) {
	if (s->volume < 0 || s->volume > 100) return false;
	if (s->repeat < 0 || s->repeat > 2) return false; /* repeat_t */
	if (s->n == 0) return s->index == 0 && s->shuffle_first == 0;
	return s->index < s->n && s->shuffle_first < s->n;
}

/* Whether a holds each of 0..n-1 once (n > 0). False when out of memory. */
static bool is_permutation(const size_t *a, size_t n) {
	bool *seen = calloc(n, sizeof *seen);
	bool ok = seen != NULL;
	for (size_t i = 0; ok && i < n; i++) {
		ok = a[i] < n && !seen[a[i]];
		if (ok) seen[a[i]] = true;
	}
	free(seen);
	return ok;
}

/* The state file's text (state.h), malloc'd at once at a size that is enough. NULL on an invalid s (state_save) or
 * out of memory. */
static char *state_text(const app_state_t *s, size_t *len) {
	if (!s || !valid_values(s) || strchr(s->folder, '\n')) return NULL;
	bool with_order = s->shuffle && s->order && s->n > 0;
	if (with_order && !is_permutation(s->order, s->n)) return NULL;
	/* Paths with a newline are dropped; the saved index, shuffle_first and
	 * order follow the entries that remain (renum: each one's new number). */
	size_t *renum = with_order ? malloc(s->n * sizeof *renum) : NULL;
	if (with_order && !renum) return NULL;
	size_t kept = 0, index = 0, first = 0, room = 512 + sizeof s->folder + sizeof s->origin + sizeof s->book;
	for (size_t i = 0; i < s->n; i++) {
		if (i == s->index) index = kept;
		if (i == s->shuffle_first) first = kept;
		size_t l = strcspn(s->paths[i], "\n");
		bool keep = !s->paths[i][l];
		if (renum) renum[i] = keep ? kept : SIZE_MAX;
		if (!keep) continue;
		kept++;
		room += sizeof "path=\n" - 1 + l + (with_order ? ORDER_DIGITS + 1 : 0);
	}
	uint64_t position_ms = s->position_ms;
	if (s->n > 0 && strchr(s->paths[s->index], '\n')) position_ms = 0;
	if (kept == 0) index = first = 0;
	else {
		if (index >= kept) index = kept - 1;
		if (first >= kept) first = kept - 1;
	}
	char *text = malloc(room), *at = text;
	if (!text) {
		free(renum);
		return NULL;
	}
	at += sprintf(at, STATE_HEADER "\nfolder=%s\n", s->folder);
	if (s->origin[0] && !strchr(s->origin, '\n')) at += sprintf(at, "origin=%s\n", s->origin);
	/* Only a book queue has the line; a key that cannot be written (a
	 * newline) leaves the queue saved as not a book. */
	if (s->book[0] && !strchr(s->book, '\n')) at += sprintf(at, "book=%s\n", s->book);
	at += sprintf(at, "index=%zu\nposition_ms=%llu\nshuffle=%d\nseed=%lu\nshuffle_first=%zu\nrepeat=%d\nvolume=%d\ncount=%zu\n",
				  index, (unsigned long long)position_ms, s->shuffle ? 1 : 0, (unsigned long)s->seed, first, s->repeat,
				  s->volume, kept);
	for (size_t i = 0; i < s->n; i++) {
		size_t l = strcspn(s->paths[i], "\n");
		if (s->paths[i][l]) continue;
		memcpy(at, "path=", 5);
		memcpy(at + 5, s->paths[i], l);
		at[5 + l] = '\n';
		at += 6 + l;
	}
	if (with_order && kept > 0) {
		/* The entries whose path is kept, renumbered. */
		at += sprintf(at, "order=");
		const char *sep = "";
		for (size_t i = 0; i < s->n; i++) {
			if (renum[s->order[i]] == SIZE_MAX) continue;
			at += sprintf(at, "%s%zu", sep, renum[s->order[i]]);
			sep = ",";
		}
		*at++ = '\n';
	}
	free(renum);
	at += sprintf(at, "end\n");
	*len = (size_t)(at - text);
	return text;
}

/* text to tmp, fsynced, then renamed to final. */
static bool put_file(const char *tmp, const char *final, const char *text, size_t len) {
	FILE *f = fopen(tmp, "we"); /* e: a helper started meanwhile does not keep it open */
	if (!f) return false;
	bool ok = fwrite(text, 1, len, f) == len && fflush(f) == 0 && fsync(fileno(f)) == 0;
	ok = fclose(f) == 0 && ok;
	if (ok && rename(tmp, final) != 0) ok = false;
	if (!ok) unlink(tmp);
	return ok;
}

static bool put_state(const char *dir, const char *text, size_t len) {
	char tmp[1100], final[1100], position[1100];
	if (!fs_make_dirs(dir) || snprintf(tmp, sizeof tmp, "%s/state.tmp", dir) >= (int)sizeof tmp ||
		snprintf(final, sizeof final, "%s/state", dir) >= (int)sizeof final ||
		snprintf(position, sizeof position, "%s/position", dir) >= (int)sizeof position)
		return false;
	/* Before the new state: a crash between leaves the old state, with no place newer than its own. One
	 * that cannot be removed fails the save, so the old state stays with the place written for it. */
	if (unlink(position) != 0 && errno != ENOENT) {
		fprintf(stderr, "state: cannot remove %s\n", position);
		return false;
	}
	if (!put_file(tmp, final, text, len)) return false;
	fs_sync_dir(dir);
	return true;
}

bool state_save(const char *dir, const app_state_t *s) {
	size_t len;
	char *text = dir ? state_text(s, &len) : NULL;
	bool ok = text && put_state(dir, text, len);
	free(text);
	return ok;
}

/* FNV-1a, 32 bits: a 64-bit multiply is slow on the R1, and this runs over every path at every save. */
static uint32_t hash_bytes(uint32_t h, const void *data, size_t n) {
	const unsigned char *p = data;
	for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 16777619u;
	return h;
}

/* With its terminator: "ab","c" is not "a","bc". */
static uint32_t hash_text(uint32_t h, const char *text) {
	return hash_bytes(h, text, strlen(text) + 1);
}

uint32_t state_queue_key(const app_state_t *s) {
	uint32_t h = 2166136261u;
	h = hash_text(h, s->folder);
	h = hash_text(h, s->origin);
	h = hash_text(h, s->book);
	const uint32_t values[] = {(uint32_t)s->n, s->shuffle, s->seed, (uint32_t)s->shuffle_first,
							   (uint32_t)s->repeat, s->order != NULL};
	h = hash_bytes(h, values, sizeof values);
	for (size_t i = 0; i < s->n; i++) {
		if (strchr(s->paths[i], '\n')) return 0;
		h = hash_text(h, s->paths[i]);
	}
	if (s->order) h = hash_bytes(h, s->order, s->n * sizeof *s->order);
	return h ? h : 1;
}

bool state_save_position(const char *dir, size_t index, const char *path, uint64_t position_ms, int volume) {
	char tmp[1100], final[1100];
	if (!dir || !path || !*path || strchr(path, '\n') ||
		snprintf(tmp, sizeof tmp, "%s/position.tmp", dir) >= (int)sizeof tmp ||
		snprintf(final, sizeof final, "%s/position", dir) >= (int)sizeof final)
		return false;
	char text[PATH_MAX + 160];
	int len = snprintf(text, sizeof text, POSITION_HEADER "\nindex=%zu\npath=%s\nposition_ms=%llu\nvolume=%d\nend\n",
					   index, path, (unsigned long long)position_ms, volume);
	return len < (int)sizeof text && put_file(tmp, final, text, (size_t)len);
}

/* ---- the writer thread --------------------------------------------------- */

#define SCHED_BATCH_POLICY 3 /* SCHED_BATCH: <sched.h> gives the name only with _GNU_SOURCE */
#define WRITER_NICE 10

#define PREFS_WAIT_MS 500 /* from a setting's change to its write: those that follow within it go in the same one */

static struct {
	pthread_mutex_t mu;
	pthread_cond_t wake, done; /* something is queued, or stop; the thread is idle */
	pthread_t thread;
	bool conds; /* wake and done are made (wake on the monotonic clock: the R1's date is set while it runs) */
	bool up, stop, busy, failed;
	char dir[1024];
	char *state; /* a whole state's text, owned; NULL: none queued. Written before the place, which is of it */
	size_t state_len;
	bool pending; /* the place below is queued */
	char path[PATH_MAX];
	size_t index;
	uint64_t position_ms;
	int volume;
	long prefs_wait_ms; /* PREFS_WAIT_MS; a host check's R1_PREFS_WAIT_MS, so that only an exit's flush writes */
	bool prefs; /* settings.ini is behind: written at prefs_at */
	struct timespec prefs_at;
} wr = {.mu = PTHREAD_MUTEX_INITIALIZER};

static bool reached(const struct timespec *at) {
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	return now.tv_sec > at->tv_sec || (now.tv_sec == at->tv_sec && now.tv_nsec >= at->tv_nsec);
}

static void *writer(void *arg) {
	(void)arg;
	struct sched_param none = {.sched_priority = 0};
	if (sched_setscheduler(0, SCHED_BATCH_POLICY, &none) != 0 || setpriority(PRIO_PROCESS, 0, WRITER_NICE) != 0)
		fprintf(stderr, "state: the writer keeps its priority: %s\n", strerror(errno));
	char dir[sizeof wr.dir], path[sizeof wr.path];
	pthread_mutex_lock(&wr.mu);
	for (;;) {
		if (wr.state) {
			char *text = wr.state;
			size_t len = wr.state_len;
			wr.state = NULL;
			memcpy(dir, wr.dir, sizeof dir);
			wr.busy = true;
			pthread_mutex_unlock(&wr.mu);
			bool ok = put_state(dir, text, len);
			free(text);
			pthread_mutex_lock(&wr.mu);
			wr.busy = false;
			if (!ok) {
				wr.failed = true;
				if (!wr.state) wr.pending = false; /* a place in the state that was not written */
			}
		} else if (wr.pending) {
			memcpy(dir, wr.dir, sizeof dir);
			memcpy(path, wr.path, sizeof path);
			size_t index = wr.index;
			uint64_t ms = wr.position_ms;
			int volume = wr.volume;
			wr.pending = false;
			wr.busy = true;
			pthread_mutex_unlock(&wr.mu);
			bool ok = state_save_position(dir, index, path, ms, volume);
			pthread_mutex_lock(&wr.mu);
			wr.busy = false;
			if (!ok) wr.failed = true;
		} else if (wr.prefs && (wr.stop || reached(&wr.prefs_at))) {
			wr.prefs = false;
			pthread_mutex_unlock(&wr.mu);
			prefs_flush(); /* a failure is logged; it is tried again at the next change and at the exit */
			pthread_mutex_lock(&wr.mu);
		} else if (wr.stop) {
			break;
		} else if (wr.prefs) {
			pthread_cond_timedwait(&wr.wake, &wr.mu, &wr.prefs_at);
		} else {
			pthread_cond_wait(&wr.wake, &wr.mu);
		}
		if (!wr.state && !wr.pending) pthread_cond_broadcast(&wr.done);
	}
	pthread_mutex_unlock(&wr.mu);
	return NULL;
}

bool state_writer_start(void) {
	pthread_mutex_lock(&wr.mu);
	if (!wr.conds) {
		pthread_condattr_t mono;
		pthread_condattr_init(&mono);
		pthread_condattr_setclock(&mono, CLOCK_MONOTONIC);
		wr.conds = pthread_cond_init(&wr.wake, &mono) == 0 && pthread_cond_init(&wr.done, NULL) == 0;
		pthread_condattr_destroy(&mono);
	}
	if (wr.conds && !wr.up) {
		const char *e = getenv("R1_PREFS_WAIT_MS");
		wr.prefs_wait_ms = e && *e ? strtol(e, NULL, 10) : PREFS_WAIT_MS;
		wr.stop = false;
		wr.up = pthread_create(&wr.thread, NULL, writer, NULL) == 0;
	}
	bool up = wr.up;
	pthread_mutex_unlock(&wr.mu);
	return up;
}

bool state_save_position_async(const char *dir, size_t index, const char *path, uint64_t position_ms, int volume) {
	if (!dir || !path || !*path || strchr(path, '\n') || strlen(dir) >= sizeof wr.dir || strlen(path) >= sizeof wr.path)
		return false;
	pthread_mutex_lock(&wr.mu);
	bool up = wr.up && !wr.stop;
	if (up) {
		snprintf(wr.dir, sizeof wr.dir, "%s", dir);
		snprintf(wr.path, sizeof wr.path, "%s", path);
		wr.index = index;
		wr.position_ms = position_ms;
		wr.volume = volume;
		wr.pending = true;
		pthread_cond_signal(&wr.wake);
	}
	pthread_mutex_unlock(&wr.mu);
	return up;
}

bool state_save_async(const char *dir, const app_state_t *s) {
	if (!dir || strlen(dir) >= sizeof wr.dir) return false;
	size_t len;
	char *text = state_text(s, &len);
	if (!text) return false;
	pthread_mutex_lock(&wr.mu);
	bool up = wr.up && !wr.stop;
	char *old = NULL;
	if (up) {
		old = wr.state;
		snprintf(wr.dir, sizeof wr.dir, "%s", dir);
		wr.state = text;
		wr.state_len = len;
		wr.pending = false; /* the new state holds the place itself */
		pthread_cond_signal(&wr.wake);
	}
	pthread_mutex_unlock(&wr.mu);
	free(up ? old : text);
	return up;
}

void state_writer_prefs(void) {
	pthread_mutex_lock(&wr.mu);
	bool up = wr.up && !wr.stop;
	if (up && !wr.prefs) { /* from the first change: a run of them does not put the write off */
		clock_gettime(CLOCK_MONOTONIC, &wr.prefs_at);
		wr.prefs_at.tv_sec += wr.prefs_wait_ms / 1000;
		wr.prefs_at.tv_nsec += wr.prefs_wait_ms % 1000 * 1000000L;
		if (wr.prefs_at.tv_nsec >= 1000000000L) {
			wr.prefs_at.tv_nsec -= 1000000000L;
			wr.prefs_at.tv_sec++;
		}
		wr.prefs = true;
		pthread_cond_signal(&wr.wake);
	}
	pthread_mutex_unlock(&wr.mu);
	if (!up) prefs_flush();
}

void state_writer_wait(void) {
	pthread_mutex_lock(&wr.mu);
	while (wr.up && (wr.state || wr.pending || wr.busy)) pthread_cond_wait(&wr.done, &wr.mu);
	pthread_mutex_unlock(&wr.mu);
}

bool state_writer_failed(void) {
	pthread_mutex_lock(&wr.mu);
	bool failed = wr.failed;
	wr.failed = false;
	pthread_mutex_unlock(&wr.mu);
	return failed;
}

void state_writer_stop(void) {
	pthread_mutex_lock(&wr.mu);
	bool up = wr.up;
	wr.stop = true;
	if (up) pthread_cond_signal(&wr.wake);
	pthread_mutex_unlock(&wr.mu);
	if (!up) return;
	pthread_join(wr.thread, NULL);
	pthread_mutex_lock(&wr.mu);
	wr.up = false;
	pthread_cond_broadcast(&wr.done);
	pthread_mutex_unlock(&wr.mu);
}

void state_free(app_state_t *s) {
	for (size_t i = 0; i < s->n; i++) free(s->paths[i]);
	free(s->paths);
	free(s->order);
	memset(s, 0, sizeof *s);
}

void state_pick(const app_state_t *live, const app_state_t *loaded, int volume, app_state_t *out) {
	if (live && live->n > 0) *out = *live;
	else if (loaded && loaded->n > 0) *out = *loaded;
	else memset(out, 0, sizeof *out);
	out->volume = volume;
}

/* ---- the live queue ------------------------------------------------------ */

/* The fields state_from_queue sets, emptied. */
static void clear_queue(app_state_t *s) {
	s->paths = NULL;
	s->order = NULL;
	s->n = s->index = s->shuffle_first = 0;
	s->shuffle = false;
	s->seed = 0;
}

void state_queue_free(app_state_t *s) {
	free(s->paths);
	free(s->order);
	clear_queue(s);
}

bool state_from_queue(app_state_t *s, char *const *paths, const playqueue_t *q, size_t current) {
	clear_queue(s); /* overwritten, not freed */
	if (!q || q->n == 0) return false;
	/* where[t]: the list position of track t (tracks run up to the largest
	 * index in the list; removed ones leave gaps). */
	size_t top = 0;
	for (size_t i = 0; i < q->n; i++)
		if (q->list[i] > top) top = q->list[i];
	size_t *where = malloc((top + 1) * sizeof *where);
	s->paths = malloc(q->n * sizeof *s->paths);
	s->order = q->shuffle ? malloc(q->n * sizeof *s->order) : NULL;
	if (!where || !s->paths || (q->shuffle && !s->order)) {
		free(where);
		state_queue_free(s);
		return false;
	}
	for (size_t t = 0; t <= top; t++) where[t] = SIZE_MAX;
	for (size_t i = 0; i < q->n; i++) {
		where[q->list[i]] = i;
		s->paths[i] = paths[q->list[i]];
	}
	s->n = q->n;
	if (current <= top && where[current] != SIZE_MAX) {
		s->index = where[current];
	} else {
		s->index = where[pq_current(q)];
		s->position_ms = 0; /* it was the missing track's */
	}
	s->shuffle = q->shuffle;
	s->seed = q->seed;
	if (q->shuffle) {
		for (size_t i = 0; i < q->n; i++) s->order[i] = where[q->order[i]];
		s->shuffle_first = s->order[0];
	}
	free(where);
	return true;
}

/* ---- load ---------------------------------------------------------------- */

/* Digits only, no sign or whitespace, within [0, max]. */
static bool parse_u64(const char *text, uint64_t max, uint64_t *out) {
	if (!*text) return false;
	for (const char *p = text; *p; p++) {
		if (*p < '0' || *p > '9') return false;
	}
	errno = 0;
	unsigned long long v = strtoull(text, NULL, 10);
	if (errno != 0 || v > max) return false;
	*out = v;
	return true;
}

/* Reads one line without its newline into *line. Rejects embedded NULs. */
static bool next_line(FILE *f, char **line, size_t *cap) {
	ssize_t len = getline(line, cap, f);
	if (len <= 0) return false;
	if ((size_t)len != strlen(*line)) return false;
	if ((*line)[len - 1] == '\n') (*line)[len - 1] = '\0';
	return true;
}

/* The value of a "key=value" line when the key matches. */
static const char *value_of(const char *line, const char *key) {
	size_t k = strlen(key);
	if (strncmp(line, key, k) != 0 || line[k] != '=') return NULL;
	return line + k + 1;
}

static bool num_of(const char *line, const char *key, uint64_t max, uint64_t *out) {
	const char *v = value_of(line, key);
	return v && parse_u64(v, max, out);
}

static bool read_num(FILE *f, char **line, size_t *cap, const char *key, uint64_t max, uint64_t *out) {
	return next_line(f, line, cap) && num_of(*line, key, max, out);
}

/* "p0,p1,...": exactly n decimal values (digits only), a permutation of
 * 0..n-1. NULL when it is not one, or out of memory. */
static size_t *parse_order(const char *text, size_t n) {
	size_t *order = malloc(n * sizeof *order);
	bool *seen = calloc(n, sizeof *seen);
	bool ok = order && seen;
	const char *p = text;
	for (size_t i = 0; ok && i < n; i++) {
		if (i > 0) ok = *p++ == ',';
		ok = ok && *p >= '0' && *p <= '9';
		size_t v = 0;
		while (ok && *p >= '0' && *p <= '9') {
			v = v * 10 + (size_t)(*p++ - '0');
			ok = v < n; /* also stops before it could overflow */
		}
		ok = ok && !seen[v];
		if (ok) {
			seen[v] = true;
			order[i] = v;
		}
	}
	ok = ok && *p == '\0';
	free(seen);
	if (!ok) {
		free(order);
		return NULL;
	}
	return order;
}

/* <dir>/position over r's index, position_ms and volume, when it is whole and
 * was written for r (the path at its index); anything else leaves r as it is. */
static void load_position(const char *dir, app_state_t *r) {
	char path[1100];
	if (r->n == 0 || snprintf(path, sizeof path, "%s/position", dir) >= (int)sizeof path) return;
	FILE *f = fopen(path, "r");
	if (!f) return;
	char *line = NULL;
	size_t cap = 0;
	uint64_t index = 0, position = 0, volume = (uint64_t)r->volume;
	bool ok = next_line(f, &line, &cap) && strcmp(line, POSITION_HEADER) == 0 &&
			  read_num(f, &line, &cap, "index", SIZE_MAX, &index) && index < r->n && next_line(f, &line, &cap);
	const char *p = ok ? value_of(line, "path") : NULL;
	ok = p && strcmp(p, r->paths[index]) == 0 && read_num(f, &line, &cap, "position_ms", UINT64_MAX, &position) &&
		 next_line(f, &line, &cap);
	/* A file from before the volume line: the state's stands. */
	if (ok && value_of(line, "volume")) ok = num_of(line, "volume", 100, &volume) && next_line(f, &line, &cap);
	ok = ok && strcmp(line, "end") == 0 && getline(&line, &cap, f) < 0;
	free(line);
	fclose(f);
	if (ok) {
		r->index = index;
		r->position_ms = position;
		r->volume = (int)volume;
	}
}

bool state_load(const char *dir, app_state_t *s) {
	memset(s, 0, sizeof *s);
	char path[1100];
	if (snprintf(path, sizeof path, "%s/state", dir) >= (int)sizeof path) return false;
	FILE *f = fopen(path, "r");
	if (!f) return false;

	app_state_t r;
	memset(&r, 0, sizeof r);
	char *line = NULL;
	size_t cap = 0;
	uint64_t index, position, shuffle, seed, first, repeat, volume, count;
	bool ok = next_line(f, &line, &cap) && strcmp(line, STATE_HEADER) == 0;
	if (ok) {
		ok = next_line(f, &line, &cap);
		const char *folder = ok ? value_of(line, "folder") : NULL;
		ok = folder && strlen(folder) < sizeof r.folder;
		if (ok) memcpy(r.folder, folder, strlen(folder) + 1);
	}
	/* An optional origin line (absent before step 6a), an optional book
	 * line (absent in files from before books, empty for any other queue),
	 * then the index. */
	ok = ok && next_line(f, &line, &cap);
	const char *origin = ok ? value_of(line, "origin") : NULL;
	if (origin) {
		ok = strlen(origin) < sizeof r.origin;
		if (ok) memcpy(r.origin, origin, strlen(origin) + 1);
		ok = ok && next_line(f, &line, &cap);
	}
	const char *book = ok ? value_of(line, "book") : NULL;
	if (book) {
		ok = strlen(book) < sizeof r.book;
		if (ok) memcpy(r.book, book, strlen(book) + 1);
		ok = ok && next_line(f, &line, &cap);
	}
	ok = ok && num_of(line, "index", SIZE_MAX, &index) &&
		 read_num(f, &line, &cap, "position_ms", UINT64_MAX, &position) &&
		 read_num(f, &line, &cap, "shuffle", 1, &shuffle) && read_num(f, &line, &cap, "seed", UINT32_MAX, &seed) &&
		 read_num(f, &line, &cap, "shuffle_first", SIZE_MAX, &first) &&
		 read_num(f, &line, &cap, "repeat", 2, &repeat) && read_num(f, &line, &cap, "volume", 100, &volume) &&
		 read_num(f, &line, &cap, "count", MAX_PATHS, &count);
	if (ok) {
		r.index = index;
		r.position_ms = position;
		r.shuffle = shuffle != 0;
		r.seed = (uint32_t)seed;
		r.shuffle_first = first;
		r.repeat = (int)repeat;
		r.volume = (int)volume;
		/* Grow with what is actually read, not with the claimed count. */
		size_t room = 0;
		while (ok && r.n < count) {
			ok = next_line(f, &line, &cap);
			const char *p = ok ? value_of(line, "path") : NULL;
			ok = p && *p;
			if (ok && r.n == room) {
				room = room ? room * 2 : 64;
				char **grown = realloc(r.paths, room * sizeof *grown);
				if (!grown) ok = false;
				else r.paths = grown;
			}
			if (ok && !(r.paths[r.n] = strdup(p))) ok = false;
			if (ok) r.n++;
		}
		/* A shuffled queue's order, when known, then `end`. */
		ok = ok && next_line(f, &line, &cap);
		const char *order = ok ? value_of(line, "order") : NULL;
		if (order) {
			ok = r.shuffle && r.n > 0 && (r.order = parse_order(order, r.n)) != NULL;
			ok = ok && next_line(f, &line, &cap);
		}
		ok = ok && strcmp(line, "end") == 0;
		/* Nothing may follow `end`. */
		ok = ok && getline(&line, &cap, f) < 0;
		ok = ok && valid_values(&r);
	}
	free(line);
	fclose(f);
	if (!ok) {
		state_free(&r);
		return false;
	}
	load_position(dir, &r);
	*s = r;
	return true;
}
