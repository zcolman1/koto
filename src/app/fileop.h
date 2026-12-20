/* Folders' Delete (step 6e) and Files' Copy: counting, deleting and copying a file or a folder's whole tree, on a
 * worker thread (at nice 10, as the library scanner), one job at a time in the order asked. Nothing is followed: a
 * symlink is counted and deleted as itself (lstat, unlink), never what it points at, and a copy skips it. The
 * worker's results come back on an fd the main loop polls (fileop_event_fd), and fileop_poll hands them out on the
 * UI thread; everything but the walks themselves is the UI thread's. */
#ifndef R1_APP_FILEOP_H
#define R1_APP_FILEOP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define FILEOP_PATH_MAX 4096

typedef enum { FILEOP_COUNT, FILEOP_DELETE, FILEOP_COPY } fileop_kind_t;

typedef struct {
	fileop_kind_t kind;
	char path[FILEOP_PATH_MAX]; /* as asked (COPY: the source) */
	char dest[FILEOP_PATH_MAX]; /* COPY: the final path, dst_dir/<basename(path)> */
	size_t files;   /* COUNT: the files (anything but a folder) found; DELETE: those deleted; COPY: those copied */
	uint64_t bytes; /* COUNT: the regular files' sizes */
	size_t failed;  /* DELETE: the files that could not be deleted (a folder that could not be read or removed
					 * when nothing under it failed counts as one) */
	size_t files_total;   /* COPY: what a count of path found (a symlink among them, though a copy skips it) */
	uint64_t bytes_total; /* COPY: the regular files' sizes, as counted */
	uint64_t bytes_done;  /* COPY: the bytes written so far */
	bool progress;  /* COPY: a report on the way (the latest one only), not the end */
	bool cancelled; /* COPY: it ended because fileop_cancel_copy or fileop_shutdown stopped it */
	bool ok;        /* COUNT: path was there and every folder could be read; DELETE: failed == 0; COPY: it completed */
} fileop_result_t;

/* Starts the worker; true when it runs (already, or now). */
bool fileop_start(void);
/* Queues a job for path (absolute). False when not started, the path is empty or too long, or the queue (4) is
 * full. */
bool fileop_count(const char *path);
bool fileop_delete(const char *path);
/* Queues the copy of src (a file or a tree) to dst_dir/<basename(src)>. False when not started, the queue is full,
 * either path is not fileop_path_ok, or the final or temporary path does not fit FILEOP_PATH_MAX. The worker counts
 * src first (the totals), then posts progress results (at most every 250 ms) and the end. */
bool fileop_copy(const char *src, const char *dst_dir);
/* Cancels the copy of src (spelled as given to fileop_copy): the one running, which stops at its next chunk (its
 * temporary tree deleted), or else the oldest such copy queued, which ends cancelled when its turn comes, making
 * nothing. Either way its result has cancelled set. The other jobs are not touched, and with no copy of src running
 * or queued it does nothing (a later copy runs whole). */
void fileop_cancel_copy(const char *src);
/* A job queued or running (a count, a delete or a copy, until its result is handed in) works at path, under it or
 * above it: its path, or a copy's final or temporary path (paths compared lexically clean, as fileop_at_or_under).
 * False when not started. For a rename, which must not pull a tree from under a walk. */
bool fileop_busy_with(const char *path);
/* The fd for the main loop (readable while results wait); -1 before fileop_start. */
int fileop_event_fd(void);
/* The latest copy progress when there is one (a single slot: a newer report replaces one not handed out), else the
 * oldest result not handed out yet; false when there is none. */
bool fileop_poll(fileop_result_t *out);
/* Stops and joins the worker: a job running stops at its next entry (a delete leaves what it had not reached; a copy
 * stops at its next chunk and deletes its temporary tree), the queued ones and the results not handed out are
 * dropped. */
void fileop_shutdown(void);

/* The one spelling a path to delete may take: abs is root + "/" + rel, rel without trailing slashes and with no
 * empty, "." or ".." component (so "<root>//", "<root>/.", "<root>/a/.." and "<root>/a//b" are refused, as are the
 * root itself and anything not under it). out gets root + "/" + rel; false when abs is refused or does not fit. */
bool fileop_target(const char *root, const char *abs, char *out, size_t cap);
/* path is absolute, not "/", and (its trailing slashes aside) has no empty, "." or ".." component. */
bool fileop_path_ok(const char *path);

/* path, absolute, spelled lexically clean into out: repeated slashes as one, "." components dropped, ".." taking
 * the component before it away (never above "/"), no trailing slash. False when path is not absolute or out is too
 * small. */
bool fileop_clean_path(const char *path, char *out, size_t cap);
/* path is dir or under it, both compared lexically clean (fileop_clean_path); false when either cannot be (not
 * absolute, or longer than FILEOP_PATH_MAX). Allocates nothing (2 * FILEOP_PATH_MAX of stack), so it cannot fail. */
bool fileop_at_or_under(const char *path, const char *dir);

/* The walks the worker runs, depth first (synchronous; the tests call them), on a path fileop_path_ok accepts
 * (trailing slashes dropped): count is false for any other, delete deletes nothing and counts one failure. count:
 * false when path cannot be lstat'd or a folder under it cannot be read (what could be read is counted). delete:
 * unlink each file, rmdir each folder once emptied. */
bool fileop_count_tree(const char *path, size_t *files, uint64_t *bytes);
void fileop_delete_tree(const char *path, size_t *deleted, size_t *failed);

/* What a copy tells as it goes: the files and bytes done so far. False stops the copy. */
typedef bool (*fileop_progress_fn)(void *ud, size_t files_done, uint64_t bytes_done);
/* Copies src (a file or a tree, both paths fileop_path_ok) to dst_dir/<name>, name src's last component: into
 * dst_dir/.<name>.koto-copying first (any leftover by that name deleted before), folders made 0755, files written in
 * 256 KB chunks (every 1 MB synced and dropped from the page cache, in and out), each given the source's mtime
 * (futimens) and fsync'd before close; symlinks and other non-regular files are skipped. Then the temporary name is
 * renamed to dst_dir/<name> and dst_dir is synced. fn (may be NULL) is called after each
 * chunk and each file. False, the temporary tree deleted, on a false from fn (*cancelled true), or on any error, when
 * dst_dir/<name> exists already, or when dst_dir is src or under it (*cancelled false). *files and *bytes get what
 * was copied. Synchronous: the worker and the tests call it. */
bool fileop_copy_tree(const char *src, const char *dst_dir, fileop_progress_fn fn, void *ud, size_t *files,
					  uint64_t *bytes, bool *cancelled);

#endif
