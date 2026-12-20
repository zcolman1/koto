#include "src/app/fileop.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "src/core/bgprio.h"
#include "src/core/fsutil.h"
#include "src/core/msgq.h"
#include "src/core/uigate.h"

#define JOBS_MAX 4
#define RESULTS_MAX 8
#define DEPTH_MAX 64 /* folders deeper than this are not entered (the scanner stops at 24) */
#define CHUNK (256 * 1024)
#define FLUSH_BYTES (1024 * 1024) /* a file's written bytes synced and dropped from the page cache this often */
#define GATE_MS 30 /* the longest a copy's chunk waits for the UI's frame to end */
#define PROGRESS_MS 250
#define TEMP_SUFFIX ".koto-copying"

typedef struct {
	int kind; /* a fileop_kind_t, -1: stop */
	unsigned id; /* COPY: its number (copies.waiting) */
	unsigned seq; /* its number in jobs (below) */
	char path[FILEOP_PATH_MAX];
	char dir[FILEOP_PATH_MAX]; /* COPY: dst_dir */
} job_t;

/* The fd fileop_event_fd gives out is efd, not the results queue's own: it stands for the queue and the progress
 * slot together. The worker writes it after it pushes a result or fills the slot; fileop_poll drains it only when it
 * finds neither, then looks once more, so a result posted meanwhile is either found or leaves efd readable. */
static struct {
	bool up;
	pthread_t thread;
	msgq_t *jobs, *results;
	int efd;
	pthread_mutex_t lock; /* the progress slot, and copies (below) */
	bool has_progress;
	fileop_result_t progress;
} fo = {.efd = -1, .lock = PTHREAD_MUTEX_INITIALIZER};

static atomic_bool stopping;    /* fileop_shutdown: the walk running ends at its next entry */
static atomic_bool cancel_copy; /* the copy running ends at its next chunk (copies.running's cancel) */

/* Which copy a cancel is for: the one whose source it names, running or queued. Each COPY job has a number; those
 * queued and not started yet wait here, oldest first, each with its source and its own cancel, which the worker takes
 * over as cancel_copy when it starts that job. The UI thread adds (before the push, so the worker always finds its job
 * here) and cancels; the worker takes them in order. Under fo.lock. */
static struct {
	struct {
		unsigned id;
		bool cancelled;
		char src[FILEOP_PATH_MAX];
	} waiting[JOBS_MAX];
	size_t n;
	unsigned running;                 /* the copy running's number; 0: none */
	char running_src[FILEOP_PATH_MAX]; /* its source */
	unsigned next;                    /* the last number given */
} copies;

/* Every job queued or running, oldest first, with the paths it works on: fileop_busy_with asks. The UI thread adds
 * one before its push (so the worker always finds its job here) and fileop_busy_with reads them; the worker drops
 * each once its result is handed in. Under fo.lock. */
static struct {
	struct {
		unsigned seq;
		int kind;
		char path[FILEOP_PATH_MAX];
		char dir[FILEOP_PATH_MAX]; /* COPY: dst_dir */
	} v[JOBS_MAX + 1];
	size_t n;
	unsigned next;
} held;

/* ---- the walks ------------------------------------------------------------------ */

/* The names in a folder but . and .., read whole before any is touched (nothing is deleted under a readdir), in a
 * malloc'd array of malloc'd strings. False when it cannot be opened or read. */
static bool list_dir(const char *path, char ***names, size_t *n) {
	*names = NULL;
	*n = 0;
	DIR *d = opendir(path);
	if (!d) return false;
	size_t cap = 0;
	bool ok = true;
	struct dirent *e;
	errno = 0;
	while ((e = readdir(d))) {
		if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
		if (*n == cap) {
			size_t ncap = cap ? cap * 2 : 16;
			char **nn = realloc(*names, ncap * sizeof *nn);
			if (!nn) {
				ok = false;
				break;
			}
			*names = nn;
			cap = ncap;
		}
		if (!((*names)[*n] = strdup(e->d_name))) {
			ok = false;
			break;
		}
		(*n)++;
		errno = 0;
	}
	if (ok && errno != 0) ok = false; /* readdir's error */
	closedir(d);
	return ok;
}

static void free_names(char **names, size_t n) {
	for (size_t i = 0; i < n; i++) free(names[i]);
	free(names);
}

/* buf (cap FILEOP_PATH_MAX) holds a path of len bytes: name appended after a '/', or false when it does not fit. */
static bool append(char *buf, size_t len, const char *name) {
	size_t k = strlen(name);
	if (len + 1 + k >= FILEOP_PATH_MAX) return false;
	buf[len] = '/';
	memcpy(buf + len + 1, name, k + 1);
	return true;
}

static bool count_at(char *buf, size_t len, int depth, size_t *files, uint64_t *bytes) {
	struct stat st;
	if (lstat(buf, &st) != 0) return false;
	if (!S_ISDIR(st.st_mode)) {
		(*files)++;
		if (S_ISREG(st.st_mode)) *bytes += (uint64_t)st.st_size;
		return true;
	}
	char **names = NULL;
	size_t n = 0;
	if (depth >= DEPTH_MAX || !list_dir(buf, &names, &n)) {
		free_names(names, n);
		return false;
	}
	bool ok = true;
	for (size_t i = 0; i < n && !atomic_load(&stopping); i++) {
		if (!append(buf, len, names[i])) {
			ok = false;
			continue;
		}
		if (!count_at(buf, len + 1 + strlen(names[i]), depth + 1, files, bytes)) ok = false;
		buf[len] = '\0';
	}
	free_names(names, n);
	return ok;
}

/* What is gone already (ENOENT) is neither deleted nor failed. stoppable: fileop_shutdown ends it at its next entry
 * (a copy's temporary tree is deleted whole regardless). */
static void delete_at(char *buf, size_t len, int depth, bool stoppable, size_t *deleted, size_t *failed) {
	struct stat st;
	if (lstat(buf, &st) != 0) {
		if (errno != ENOENT) (*failed)++;
		return;
	}
	if (!S_ISDIR(st.st_mode)) {
		if (unlink(buf) == 0)
			(*deleted)++;
		else if (errno != ENOENT)
			(*failed)++;
		return;
	}
	char **names = NULL;
	size_t n = 0;
	size_t failed_before = *failed;
	if (depth < DEPTH_MAX && !list_dir(buf, &names, &n)) {
		free_names(names, n); /* unreadable: what it holds stays */
		names = NULL;
		n = 0;
	}
	for (size_t i = 0; i < n; i++) {
		if (stoppable && atomic_load(&stopping)) {
			free_names(names, n);
			return;
		}
		if (!append(buf, len, names[i])) {
			(*failed)++;
			continue;
		}
		delete_at(buf, len + 1 + strlen(names[i]), depth + 1, stoppable, deleted, failed);
		buf[len] = '\0';
	}
	free_names(names, n);
	/* A folder that stays for its own sake (unreadable, or rmdir refused) counts once; one holding a failure is
	 * already told. */
	if (rmdir(buf) != 0 && errno != ENOENT && *failed == failed_before) (*failed)++;
}

/* ---- the spellings refused -------------------------------------------------------- */

/* s[0..n) is one or more components joined by single slashes, none of them "." or "..". */
static bool components_ok(const char *s, size_t n) {
	if (n == 0) return false;
	for (size_t i = 0; i < n;) {
		size_t k = i;
		while (k < n && s[k] != '/') k++;
		size_t len = k - i;
		if (len == 0 || (len == 1 && s[i] == '.') || (len == 2 && s[i] == '.' && s[i + 1] == '.')) return false;
		i = k + 1;
		if (k < n && i == n) return false; /* a slash last: an empty component */
	}
	return true;
}

static size_t trimmed(const char *s) {
	size_t n = strlen(s);
	while (n > 0 && s[n - 1] == '/') n--;
	return n;
}

bool fileop_path_ok(const char *path) {
	if (!path || path[0] != '/') return false;
	size_t n = trimmed(path);
	return n >= 2 && n < FILEOP_PATH_MAX && components_ok(path + 1, n - 1);
}

bool fileop_target(const char *root, const char *abs, char *out, size_t cap) {
	if (!root || !abs || !out || cap == 0 || !fileop_path_ok(root)) return false;
	size_t rn = trimmed(root);
	if (strncmp(abs, root, rn) != 0 || abs[rn] != '/') return false;
	const char *rel = abs + rn + 1;
	size_t n = trimmed(rel);
	if (!components_ok(rel, n) || rn + 1 + n >= cap) return false;
	memcpy(out, root, rn);
	out[rn] = '/';
	memcpy(out + rn + 1, rel, n);
	out[rn + 1 + n] = '\0';
	return true;
}

bool fileop_clean_path(const char *path, char *out, size_t cap) {
	if (!path || path[0] != '/' || !out || cap < 2) return false;
	size_t n = 0; /* out[0..n) is the clean path so far, "" for "/" */
	for (const char *p = path; *p;) {
		while (*p == '/') p++;
		const char *e = p;
		while (*e && *e != '/') e++;
		size_t len = (size_t)(e - p);
		if (len == 0 || (len == 1 && p[0] == '.')) {
			/* nothing */
		} else if (len == 2 && p[0] == '.' && p[1] == '.') {
			while (n > 0 && out[n - 1] != '/') n--;
			if (n > 0) n--; /* its slash */
		} else {
			if (n + 1 + len >= cap) return false;
			out[n] = '/';
			memcpy(out + n + 1, p, len);
			n += 1 + len;
		}
		p = e;
	}
	if (n == 0) out[n++] = '/';
	out[n] = '\0';
	return true;
}

/* On the stack, not malloc'd: an allocation that failed would answer false, and the playing check would then let a
 * delete of the playing folder through. */
bool fileop_at_or_under(const char *path, const char *dir) {
	char a[FILEOP_PATH_MAX], b[FILEOP_PATH_MAX];
	if (!fileop_clean_path(path, a, sizeof a) || !fileop_clean_path(dir, b, sizeof b)) return false;
	size_t n = strlen(b);
	if (n == 1) return true; /* "/" holds everything */
	return strncmp(a, b, n) == 0 && (a[n] == '\0' || a[n] == '/');
}

/* A malloc'd FILEOP_PATH_MAX buffer holding path without its trailing slashes; NULL when fileop_path_ok refuses
 * it. */
static char *walk_buf(const char *path) {
	if (!fileop_path_ok(path)) {
		fprintf(stderr, "fileop: refused path %s\n", path ? path : "(null)");
		return NULL;
	}
	char *buf = malloc(FILEOP_PATH_MAX);
	if (buf) {
		size_t n = trimmed(path);
		memcpy(buf, path, n);
		buf[n] = '\0';
	}
	return buf;
}

bool fileop_count_tree(const char *path, size_t *files, uint64_t *bytes) {
	*files = 0;
	*bytes = 0;
	char *buf = walk_buf(path);
	if (!buf) return false;
	bool ok = count_at(buf, strlen(buf), 0, files, bytes);
	free(buf);
	return ok;
}

void fileop_delete_tree(const char *path, size_t *deleted, size_t *failed) {
	*deleted = 0;
	*failed = 0;
	char *buf = walk_buf(path);
	if (!buf) {
		*failed = 1;
		return;
	}
	delete_at(buf, strlen(buf), 0, true, deleted, failed);
	free(buf);
}

/* ---- the copy -------------------------------------------------------------------- */

typedef struct {
	fileop_progress_fn fn;
	void *ud;
	unsigned char *chunk; /* CHUNK bytes */
	size_t files;
	uint64_t bytes;
	bool cancelled;
} copy_t;

/* fn's say: false (cancelled set) when it says stop. */
static bool told(copy_t *c) {
	if (c->fn && !c->fn(c->ud, c->files, c->bytes)) {
		c->cancelled = true;
		return false;
	}
	return true;
}

static bool write_all(int fd, const unsigned char *b, size_t n) {
	while (n > 0) {
		ssize_t k = write(fd, b, n);
		if (k < 0 && errno == EINTR) continue;
		if (k <= 0) return false;
		b += k;
		n -= (size_t)k;
	}
	return true;
}

/* The bytes [from, to) of a copy dropped from the page cache, in and out (out's written already: dirty pages stay).
 * That failing is no error. */
static void drop_cached(int in, int out, off_t from, off_t to) {
	if (to <= from) return;
	posix_fadvise(in, from, to - from, POSIX_FADV_DONTNEED);
	posix_fadvise(out, from, to - from, POSIX_FADV_DONTNEED);
}

/* out's bytes since *flushed synced, then those bytes of both files dropped from the page cache: a big copy never
 * holds more than FLUSH_BYTES of dirty pages (on the R1, exFAT let dirty pages outgrow writeback until the kernel
 * killed the app; device notes, "Scaled JPEG covers"), and what it read does not push out what plays. */
static bool flush(int in, int out, const char *dst, off_t *flushed, off_t at) {
	if (fdatasync(out) != 0) {
		fprintf(stderr, "fileop: cannot sync %s: %s\n", dst, strerror(errno));
		return false;
	}
	drop_cached(in, out, *flushed, at);
	*flushed = at;
	return true;
}

/* The regular file src (st its lstat) to the new file dst, chunk by chunk: every FLUSH_BYTES synced and dropped from
 * the page cache (flush), and the whole fsync'd before close. */
static bool copy_file(const char *src, const struct stat *st, const char *dst, copy_t *c) {
	int in = open(src, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	if (in < 0) {
		fprintf(stderr, "fileop: cannot open %s: %s\n", src, strerror(errno));
		return false;
	}
	int out = open(dst, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
	if (out < 0) {
		fprintf(stderr, "fileop: cannot create %s: %s\n", dst, strerror(errno));
		close(in);
		return false;
	}
	bool ok = true;
	off_t flushed = 0, at = 0; /* what was synced and dropped so far, what was written */
	for (;;) {
		uigate_wait(GATE_MS); /* a chunk is ms of copying and of the card's locks: not in a frame */
		ssize_t k = read(in, c->chunk, CHUNK);
		if (k < 0 && errno == EINTR) continue;
		if (k < 0) {
			fprintf(stderr, "fileop: cannot read %s: %s\n", src, strerror(errno));
			ok = false;
			break;
		}
		if (k == 0) break;
		if (!write_all(out, c->chunk, (size_t)k)) {
			fprintf(stderr, "fileop: cannot write %s: %s\n", dst, strerror(errno));
			ok = false;
			break;
		}
		c->bytes += (uint64_t)k;
		at += k;
		if (at - flushed >= FLUSH_BYTES && !flush(in, out, dst, &flushed, at)) {
			ok = false;
			break;
		}
		if (!told(c)) {
			ok = false;
			break;
		}
	}
	if (ok) {
		struct timespec times[2] = {st->st_atim, st->st_mtim};
		if (futimens(out, times) != 0 || fsync(out) != 0) {
			fprintf(stderr, "fileop: cannot finish %s: %s\n", dst, strerror(errno));
			ok = false;
		}
	}
	drop_cached(in, out, flushed, at); /* the tail: synced by the fsync (or the copy goes) */
	close(in);
	if (close(out) != 0 && ok) {
		fprintf(stderr, "fileop: cannot close %s: %s\n", dst, strerror(errno));
		ok = false;
	}
	if (!ok) return false;
	c->files++;
	return told(c);
}

/* src[0..slen) to dst[0..dlen) (both FILEOP_PATH_MAX buffers), depth first; false at the first error or stop. */
static bool copy_at(char *src, size_t slen, char *dst, size_t dlen, int depth, copy_t *c) {
	struct stat st;
	if (lstat(src, &st) != 0) {
		fprintf(stderr, "fileop: cannot stat %s: %s\n", src, strerror(errno));
		return false;
	}
	if (S_ISREG(st.st_mode)) return copy_file(src, &st, dst, c);
	if (!S_ISDIR(st.st_mode)) return true; /* a symlink, a device, a fifo: skipped */
	if (depth >= DEPTH_MAX) {
		fprintf(stderr, "fileop: too deep to copy %s\n", src);
		return false;
	}
	if (mkdir(dst, 0755) != 0) {
		fprintf(stderr, "fileop: cannot make %s: %s\n", dst, strerror(errno));
		return false;
	}
	char **names = NULL;
	size_t n = 0;
	if (!list_dir(src, &names, &n)) {
		fprintf(stderr, "fileop: cannot read %s\n", src);
		free_names(names, n);
		return false;
	}
	bool ok = true;
	for (size_t i = 0; i < n && ok; i++) {
		if (!append(src, slen, names[i]) || !append(dst, dlen, names[i])) {
			fprintf(stderr, "fileop: path too long under %s\n", src);
			ok = false;
			break;
		}
		size_t k = 1 + strlen(names[i]);
		ok = copy_at(src, slen + k, dst, dlen + k, depth + 1, c);
		src[slen] = '\0';
		dst[dlen] = '\0';
	}
	free_names(names, n);
	return ok;
}

/* The paths of a copy of src into dst_dir (fileop_path_ok both), each in a FILEOP_PATH_MAX buffer: from is src
 * without its trailing slashes, final dst_dir/<name> and temp dst_dir/.<name>.koto-copying; false when one does not
 * fit. */
static bool copy_names(const char *src, const char *dst_dir, char *from, char *final, char *temp) {
	if (!fileop_path_ok(src) || !fileop_path_ok(dst_dir)) return false;
	size_t sn = trimmed(src), dn = trimmed(dst_dir);
	const char *name = src + sn;
	while (name > src && name[-1] != '/') name--;
	size_t nn = (size_t)(src + sn - name);
	if (dn + 1 + nn >= FILEOP_PATH_MAX || dn + 2 + nn + strlen(TEMP_SUFFIX) >= FILEOP_PATH_MAX) return false;
	memcpy(from, src, sn);
	from[sn] = '\0';
	snprintf(final, FILEOP_PATH_MAX, "%.*s/%.*s", (int)dn, dst_dir, (int)nn, name);
	snprintf(temp, FILEOP_PATH_MAX, "%.*s/.%.*s%s", (int)dn, dst_dir, (int)nn, name, TEMP_SUFFIX);
	return true;
}

static void delete_temp(char *temp) {
	struct stat st;
	if (lstat(temp, &st) != 0) return;
	size_t deleted = 0, failed = 0;
	delete_at(temp, strlen(temp), 0, false, &deleted, &failed);
	if (failed) fprintf(stderr, "fileop: %zu left in %s\n", failed, temp);
}

bool fileop_copy_tree(const char *src, const char *dst_dir, fileop_progress_fn fn, void *ud, size_t *files,
					  uint64_t *bytes, bool *cancelled) {
	*files = 0;
	*bytes = 0;
	*cancelled = false;
	char *final = malloc(FILEOP_PATH_MAX), *temp = malloc(FILEOP_PATH_MAX), *from = malloc(FILEOP_PATH_MAX);
	copy_t c = {.fn = fn, .ud = ud, .chunk = malloc(CHUNK)};
	bool ok = false;
	struct stat st;
	if (!final || !temp || !from || !c.chunk) {
		fprintf(stderr, "fileop: out of memory to copy\n");
	} else if (!copy_names(src, dst_dir, from, final, temp)) {
		fprintf(stderr, "fileop: refused copy %s to %s\n", src ? src : "(null)", dst_dir ? dst_dir : "(null)");
	} else if (fileop_at_or_under(dst_dir, src)) {
		fprintf(stderr, "fileop: cannot copy %s into itself\n", src);
	} else if (lstat(from, &st) != 0 || !(S_ISREG(st.st_mode) || S_ISDIR(st.st_mode))) {
		fprintf(stderr, "fileop: not a file or a folder to copy: %s\n", from); /* a symlink among them */
	} else if (lstat(final, &st) == 0) {
		fprintf(stderr, "fileop: %s is there already\n", final);
	} else {
		delete_temp(temp);
		ok = copy_at(from, strlen(from), temp, strlen(temp), 0, &c);
		if (ok && lstat(final, &st) == 0) {
			fprintf(stderr, "fileop: %s is there already\n", final);
			ok = false;
		}
		if (ok && rename(temp, final) != 0) {
			fprintf(stderr, "fileop: cannot rename %s: %s\n", temp, strerror(errno));
			ok = false;
		}
		if (ok) fs_sync_dir(dst_dir); /* the copy's name survives a power cut */
		if (!ok) delete_temp(temp);
	}
	*files = c.files;
	*bytes = c.bytes;
	*cancelled = c.cancelled;
	free(final);
	free(temp);
	free(from);
	free(c.chunk);
	return ok;
}

/* ---- the worker ------------------------------------------------------------------ */

static void signal_fd(void) {
	uint64_t one = 1;
	ssize_t k = write(fo.efd, &one, sizeof one);
	(void)k;
}

static int64_t now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* The copy running: its result so far, and when progress was last posted. */
static struct {
	fileop_result_t r;
	int64_t posted_ms;
} cp;

static void post_progress(void) {
	pthread_mutex_lock(&fo.lock);
	fo.progress = cp.r;
	fo.progress.progress = true;
	fo.has_progress = true;
	pthread_mutex_unlock(&fo.lock);
	signal_fd();
	cp.posted_ms = now_ms();
}

static bool on_copy_progress(void *ud, size_t files_done, uint64_t bytes_done) {
	(void)ud;
	if (atomic_load(&cancel_copy) || atomic_load(&stopping)) return false;
	cp.r.files = files_done;
	cp.r.bytes_done = bytes_done;
	if (now_ms() - cp.posted_ms >= PROGRESS_MS) post_progress();
	return true;
}

/* The copy numbered id starts: its own cancel (one aimed at it while it waited) becomes cancel_copy. True when it
 * was cancelled already. */
static bool copy_starts(unsigned id) {
	pthread_mutex_lock(&fo.lock);
	bool cancelled = false;
	size_t k = 0;
	while (k < copies.n && copies.waiting[k].id != id) k++;
	if (k < copies.n) { /* the oldest (k is 0): the jobs come in the order queued */
		cancelled = copies.waiting[k].cancelled;
		memcpy(copies.running_src, copies.waiting[k].src, sizeof copies.running_src);
		memmove(copies.waiting, copies.waiting + k + 1, (copies.n - k - 1) * sizeof *copies.waiting);
		copies.n -= k + 1;
	}
	copies.running = id;
	atomic_store(&cancel_copy, cancelled);
	pthread_mutex_unlock(&fo.lock);
	return cancelled;
}

static void copy_ends(void) {
	pthread_mutex_lock(&fo.lock);
	copies.running = 0;
	copies.running_src[0] = '\0';
	atomic_store(&cancel_copy, false);
	pthread_mutex_unlock(&fo.lock);
}

/* A COPY job into cp.r: the count (totals, posted as the first progress), then the copy. One cancelled before it
 * started ends at once, cancelled, having made nothing. */
static void run_copy(const job_t *j) {
	bool cancelled = copy_starts(j->id);
	static char from[FILEOP_PATH_MAX], temp[FILEOP_PATH_MAX];
	if (!copy_names(j->path, j->dir, from, cp.r.dest, temp)) { /* fileop_copy let it through: not seen */
		copy_ends();
		return;
	}
	if (cancelled) {
		cp.r.cancelled = true;
		copy_ends();
		printf("fileop: copy %s to %s: cancelled before it started\n", j->path, cp.r.dest);
		return;
	}
	uint64_t bytes = 0;
	fileop_count_tree(j->path, &cp.r.files_total, &bytes); /* a failure shows in the copy */
	cp.r.bytes_total = bytes;
	post_progress();
	cp.r.ok = fileop_copy_tree(j->path, j->dir, on_copy_progress, NULL, &cp.r.files, &cp.r.bytes_done,
							   &cp.r.cancelled);
	copy_ends();
	/* A progress report not handed out yet would only come after its own end: dropped. */
	pthread_mutex_lock(&fo.lock);
	fo.has_progress = false;
	pthread_mutex_unlock(&fo.lock);
	printf("fileop: copy %s to %s: %s, %zu files\n", j->path, cp.r.dest,
		   cp.r.ok ? "done" : cp.r.cancelled ? "cancelled" : "failed", cp.r.files);
}

/* The job numbered seq leaves held (it ended, or was never queued). */
static void held_drop(unsigned seq) {
	pthread_mutex_lock(&fo.lock);
	for (size_t k = 0; k < held.n; k++)
		if (held.v[k].seq == seq) {
			memmove(held.v + k, held.v + k + 1, (held.n - k - 1) * sizeof *held.v);
			held.n--;
			break;
		}
	pthread_mutex_unlock(&fo.lock);
}

static void *worker(void *arg) {
	(void)arg;
	bgprio("fileop"); /* a copy or a delete never starves the UI or the engine of the one core */
	static job_t j;               /* 8 KB: off the worker's stack */
	fileop_result_t *r = &cp.r;   /* each job's result is built here */
	while (msgq_pop_wait(fo.jobs, &j, -1)) {
		if (j.kind < 0) break;
		memset(r, 0, sizeof *r);
		r->kind = (fileop_kind_t)j.kind;
		memcpy(r->path, j.path, sizeof r->path);
		if (r->kind == FILEOP_COUNT) {
			r->ok = fileop_count_tree(j.path, &r->files, &r->bytes);
		} else if (r->kind == FILEOP_COPY) {
			run_copy(&j);
		} else {
			fileop_delete_tree(j.path, &r->files, &r->failed);
			r->ok = r->failed == 0;
			printf("fileop: deleted %s: %zu files, %zu failed\n", j.path, r->files, r->failed);
		}
		while (!msgq_push(fo.results, r) && !atomic_load(&stopping)) usleep(10000);
		held_drop(j.seq);
		signal_fd();
	}
	return NULL;
}

bool fileop_start(void) {
	if (fo.up) return true;
	atomic_store(&stopping, false);
	atomic_store(&cancel_copy, false);
	fo.has_progress = false;
	copies.n = 0;
	copies.running = 0;
	held.n = 0;
	fo.jobs = msgq_create(sizeof(job_t), JOBS_MAX);
	fo.results = msgq_create(sizeof(fileop_result_t), RESULTS_MAX);
	fo.efd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
	if (!fo.jobs || !fo.results || fo.efd < 0 || pthread_create(&fo.thread, NULL, worker, NULL) != 0) {
		msgq_destroy(fo.jobs);
		msgq_destroy(fo.results);
		if (fo.efd >= 0) close(fo.efd);
		fo.jobs = fo.results = NULL;
		fo.efd = -1;
		fprintf(stderr, "fileop: cannot start the worker\n");
		return false;
	}
	fo.up = true;
	return true;
}

static bool queue(fileop_kind_t kind, const char *path, const char *dir) {
	if (!fo.up || !path || !path[0] || strlen(path) >= FILEOP_PATH_MAX) return false;
	if (dir && strlen(dir) >= FILEOP_PATH_MAX) return false;
	static job_t j;
	memset(&j, 0, sizeof j);
	j.kind = (int)kind;
	strcpy(j.path, path);
	if (dir) strcpy(j.dir, dir);
	bool copy = kind == FILEOP_COPY;
	pthread_mutex_lock(&fo.lock);
	/* Always room (the job queue holds JOBS_MAX, and one runs), unless that is full. */
	bool room = held.n < JOBS_MAX + 1 && (!copy || copies.n < JOBS_MAX);
	if (room) {
		if (++held.next == 0) held.next = 1;
		j.seq = held.next;
		held.v[held.n].seq = j.seq;
		held.v[held.n].kind = (int)kind;
		strcpy(held.v[held.n].path, j.path);
		strcpy(held.v[held.n].dir, j.dir);
		held.n++;
	}
	if (room && copy) {
		if (++copies.next == 0) copies.next = 1; /* 0 is none */
		j.id = copies.next;
		copies.waiting[copies.n].id = j.id;
		copies.waiting[copies.n].cancelled = false;
		strcpy(copies.waiting[copies.n].src, j.path);
		copies.n++;
	}
	pthread_mutex_unlock(&fo.lock);
	if (!room) return false;
	if (msgq_push(fo.jobs, &j)) return true;
	pthread_mutex_lock(&fo.lock); /* not queued: its entries, the newest, go (the worker never sees it) */
	if (copy && copies.n && copies.waiting[copies.n - 1].id == j.id) copies.n--;
	pthread_mutex_unlock(&fo.lock);
	held_drop(j.seq);
	return false;
}

/* a is b, under it, or above it (lexically clean, as fileop_at_or_under). */
static bool overlaps(const char *a, const char *b) {
	return fileop_at_or_under(a, b) || fileop_at_or_under(b, a);
}

bool fileop_busy_with(const char *path) {
	if (!fo.up || !path) return false;
	static char from[FILEOP_PATH_MAX], final[FILEOP_PATH_MAX], temp[FILEOP_PATH_MAX]; /* the UI thread's */
	bool busy = false;
	pthread_mutex_lock(&fo.lock);
	for (size_t k = 0; k < held.n && !busy; k++) {
		busy = overlaps(path, held.v[k].path);
		if (!busy && held.v[k].kind == FILEOP_COPY && copy_names(held.v[k].path, held.v[k].dir, from, final, temp))
			busy = overlaps(path, final) || overlaps(path, temp);
	}
	pthread_mutex_unlock(&fo.lock);
	return busy;
}

bool fileop_count(const char *path) {
	return queue(FILEOP_COUNT, path, NULL);
}

bool fileop_delete(const char *path) {
	return queue(FILEOP_DELETE, path, NULL);
}

bool fileop_copy(const char *src, const char *dst_dir) {
	static char from[FILEOP_PATH_MAX], final[FILEOP_PATH_MAX], temp[FILEOP_PATH_MAX]; /* the UI thread's */
	return fo.up && copy_names(src, dst_dir, from, final, temp) && queue(FILEOP_COPY, src, dst_dir);
}

void fileop_cancel_copy(const char *src) {
	if (!fo.up || !src) return;
	pthread_mutex_lock(&fo.lock);
	if (copies.running && strcmp(copies.running_src, src) == 0) {
		atomic_store(&cancel_copy, true);
	} else {
		for (size_t k = 0; k < copies.n; k++)
			if (!copies.waiting[k].cancelled && strcmp(copies.waiting[k].src, src) == 0) {
				copies.waiting[k].cancelled = true;
				break;
			}
	}
	pthread_mutex_unlock(&fo.lock);
}

int fileop_event_fd(void) {
	return fo.up ? fo.efd : -1;
}

/* The progress slot first, then the queue. */
static bool take(fileop_result_t *out) {
	pthread_mutex_lock(&fo.lock);
	bool got = fo.has_progress;
	if (got) {
		*out = fo.progress;
		fo.has_progress = false;
	}
	pthread_mutex_unlock(&fo.lock);
	return got || msgq_pop(fo.results, out);
}

bool fileop_poll(fileop_result_t *out) {
	if (!fo.up) return false;
	if (take(out)) return true;
	uint64_t n;
	ssize_t k = read(fo.efd, &n, sizeof n); /* nothing waits: efd goes quiet, then one more look */
	(void)k;
	return take(out);
}

void fileop_shutdown(void) {
	if (!fo.up) return;
	atomic_store(&stopping, true); /* a copy running stops at its next chunk too */
	static job_t stop = {.kind = -1};
	static job_t drop;
	while (!msgq_push(fo.jobs, &stop)) {
		msgq_pop(fo.jobs, &drop); /* the queued jobs are dropped anyway */
	}
	pthread_join(fo.thread, NULL);
	msgq_destroy(fo.jobs);
	msgq_destroy(fo.results);
	close(fo.efd);
	fo.jobs = fo.results = NULL;
	fo.efd = -1;
	fo.has_progress = false;
	copies.n = 0;
	copies.running = 0;
	held.n = 0;
	fo.up = false;
	atomic_store(&stopping, false); /* the synchronous walks work again */
}
