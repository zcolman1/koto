#include "src/core/bgprio.h"
#include "src/core/msgq.h"
#include "src/core/utf8.h"
#include "src/decoders/mp4.h"
#include "src/decoders/tags.h"
#include "src/library/library.h"
#include "src/library/plfile.h"
#include "src/library/scanner.h"
#include "src/library/text.h"

#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define EVENT_CAPACITY 64
#define BATCH_FILES 200 /* candidates per transaction */
#define MAX_DEPTH 24	/* directory levels below the root */
#define WALK_PATH_CAP 4096
/* A track's absolute path must fit lib_track_t.path, a playlist's lib_playlist_t.path. */
#define TRACK_PATH_CAP sizeof(((lib_track_t *)0)->path)
#define PLAYLIST_PATH_CAP sizeof(((lib_playlist_t *)0)->path)

#define MSG_ROOT "library root not readable"
#define MSG_DAMAGED "library database damaged; rebuilt at next start"

/* STARTED, COVERS_DONE and the scan's end (DONE or FAILED) are held when the
 * queue is full, as the engine holds its events: the latest of each kind,
 * handed out oldest first once the queue is empty. The queue is full
 * whenever the first is held, so its fd is readable, and a reader that
 * drains until library_poll_event returns false always reaches them. */
enum { HELD_STARTED, HELD_COVERS, HELD_END, HELD_KINDS };

struct lib_scanner {
	library_t *lib;
	msgq_t *events;
	pthread_t thread;
	bool joinable;		  /* the library's thread only */
	atomic_bool running;  /* cleared by the scan thread before its last event */
	atomic_bool cancel;
	pthread_mutex_t held_mu; /* guards held, nheld, held_seq, preview and moves */
	lib_scan_preview_t preview;
	lib_moves_t moves; /* found moved, until library_scan_take_moves */
	struct {
		bool set;
		uint64_t seq;
		lib_event_t ev;
	} held[HELD_KINDS];
	int nheld;
	uint64_t held_seq;
};

/* Where a scan's time goes, summed per phase (the scan's own line on stdout). */
typedef enum {
	PH_LIST, /* readdir, sort, lstat, and the unreadable directories' marking */
	PH_CHECK,
	PH_TAGS,
	PH_PUT,
	PH_COMMIT, /* every commit and begin of the walk */
	PH_QUICK,  /* opening the writer, quick_check, the scan id, the re-key */
	PH_REMOVE,
	PH_GENRES,
	PH_COVERS,
	PH_CHECKPOINT, /* the checkpoint and closing the writer */
	PH_COUNT
} phase_t;

typedef enum { OUT_DONE, OUT_FAILED, OUT_CANCELLED } outcome_t;

/* One scan, owned by its thread. path holds the directory or file at hand;
 * its first root_len bytes are the root. */
typedef struct {
	lib_scanner_t *s;
	library_writer_t *w;
	uint32_t scan_id;
	int64_t t0;
	int64_t phase_ms[PH_COUNT];
	size_t covers_made;
	lib_covers_times_t covers_times; /* the covers phase's parts */
	lib_event_t totals;
	size_t batch;	  /* candidates in the open transaction */
	bool incomplete;  /* a directory could not be read: remove nothing */
	bool db_error;	  /* a write failed: stop */
	size_t root_len;
	char path[WALK_PATH_CAP];
} scan_t;

static int64_t now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return msgq_timespec_ms(ts);
}

/* Adds the time since start to a phase; returns now, for the next. */
static int64_t lap(scan_t *sc, phase_t ph, int64_t start) {
	int64_t t = now_ms();
	sc->phase_ms[ph] += t - start;
	return t;
}

void lib_scanner_emit(lib_scanner_t *s, const lib_event_t *ev) {
	pthread_mutex_lock(&s->held_mu);
	if (ev->type == LIB_SCAN_PROGRESS || ev->type == LIB_COVERS_PROGRESS) {
		if (s->nheld == 0)
			msgq_push(s->events, ev); /* dropped when full */
	} else if (s->nheld > 0 || !msgq_push(s->events, ev)) {
		int k = ev->type == LIB_SCAN_STARTED	? HELD_STARTED
				: ev->type == LIB_COVERS_DONE ? HELD_COVERS
											  : HELD_END;
		if (!s->held[k].set) {
			s->held[k].set = true;
			s->nheld++;
		}
		s->held[k].seq = s->held_seq++;
		s->held[k].ev = *ev;
	}
	pthread_mutex_unlock(&s->held_mu);
}

void lib_scanner_preview_album(lib_scanner_t *s, const char *artist, const char *album) {
	if (!artist[0] && !album[0]) return;
	pthread_mutex_lock(&s->held_mu);
	utf8_copy(s->preview.artist, sizeof s->preview.artist, artist);
	utf8_copy(s->preview.album, sizeof s->preview.album, album);
	pthread_mutex_unlock(&s->held_mu);
}

lib_scan_preview_t library_scan_preview(library_t *l) {
	lib_scanner_t *s = library_scanner(l);
	if (!s) return (lib_scan_preview_t){0};
	pthread_mutex_lock(&s->held_mu);
	lib_scan_preview_t preview = s->preview;
	pthread_mutex_unlock(&s->held_mu);
	return preview;
}

/* The scan's moves for the library's reader; m is empty after. */
static void give_moves(lib_scanner_t *s, lib_moves_t *m) {
	if (!m->n)
		return;
	printf("library: %zu files were renamed or moved\n", m->n);
	pthread_mutex_lock(&s->held_mu);
	library_moves_free(&s->moves);
	s->moves = *m;
	pthread_mutex_unlock(&s->held_mu);
	*m = (lib_moves_t){0};
}

bool library_scan_take_moves(library_t *l, lib_moves_t *out) {
	*out = (lib_moves_t){0};
	lib_scanner_t *s = library_scanner(l);
	if (!s)
		return false;
	pthread_mutex_lock(&s->held_mu);
	*out = s->moves;
	s->moves = (lib_moves_t){0};
	pthread_mutex_unlock(&s->held_mu);
	return out->n > 0;
}

/* An event with the totals so far. */
static void emit_totals(scan_t *sc, lib_event_type_t type, const char *message) {
	lib_event_t ev = sc->totals;
	ev.type = type;
	ev.ms = (uint64_t)(now_ms() - sc->t0);
	snprintf(ev.message, sizeof ev.message, "%s", message ? message : "");
	lib_scanner_emit(sc->s, &ev);
}

static bool cancelled(const scan_t *sc) {
	return atomic_load(&sc->s->cancel);
}

/* --- the walk ---------------------------------------------------------------- */

static int cmp_names(const void *a, const void *b) {
	return strcmp(*(char *const *)a, *(char *const *)b);
}

static void free_names(char **names, size_t n) {
	for (size_t i = 0; i < n; i++)
		free(names[i]);
	free(names);
}

/* The entries of the directory at path that are not skipped, sorted
 * bytewise, in *names (NULL when there are none). False on failure, with
 * errno set. */
static bool list_dir(const char *path, char ***names, size_t *count) {
	*names = NULL;
	*count = 0;
	DIR *d = opendir(path);
	if (!d)
		return false;
	char **v = NULL;
	size_t n = 0, cap = 0;
	int err = 0;
	for (;;) {
		errno = 0;
		struct dirent *de = readdir(d);
		if (!de) {
			err = errno;
			break;
		}
		if (lib_skipped_name(de->d_name))
			continue;
		if (n == cap) {
			size_t ncap = cap ? cap * 2 : 32;
			char **nv = realloc(v, ncap * sizeof *nv);
			if (!nv) {
				err = ENOMEM;
				break;
			}
			v = nv;
			cap = ncap;
		}
		if (!(v[n] = strdup(de->d_name))) {
			err = ENOMEM;
			break;
		}
		n++;
	}
	closedir(d);
	if (err) {
		free_names(v, n);
		errno = err;
		return false;
	}
	if (n > 1)
		qsort(v, n, sizeof *v, cmp_names);
	*names = v;
	*count = n;
	return true;
}

/* The path at hand relative to the root ("" for the root). */
static const char *rel_of(const scan_t *sc) {
	return sc->path[sc->root_len] ? sc->path + sc->root_len + 1 : "";
}

/* Closes the transaction after BATCH_FILES candidates and opens the next. */
static void count_candidate(scan_t *sc) {
	sc->totals.files++;
	pthread_mutex_lock(&sc->s->held_mu);
	sc->s->preview.files = sc->totals.files;
	pthread_mutex_unlock(&sc->s->held_mu);
	if (++sc->batch < BATCH_FILES)
		return;
	sc->batch = 0;
	int64_t t = now_ms();
	bool ok = library_writer_commit(sc->w) && library_writer_begin(sc->w);
	lap(sc, PH_COMMIT, t);
	if (!ok) {
		sc->db_error = true;
		return;
	}
	emit_totals(sc, LIB_SCAN_PROGRESS, NULL);
}

/* A .m3u or .m3u8 file (any case). */
static bool is_playlist(const char *path) {
	const char *dot = strrchr(path, '.');
	return dot && !strchr(dot, '/') && (strcasecmp(dot, ".m3u") == 0 || strcasecmp(dot, ".m3u8") == 0);
}

/* The playlist at sc->path: stored as seen (it is not a candidate). */
static void scan_playlist(scan_t *sc, const struct stat *st) {
	const char *rel = rel_of(sc);
	if (strlen(sc->path) >= PLAYLIST_PATH_CAP) {
		fprintf(stderr, "library: path too long: %s\n", rel);
		return;
	}
	int64_t t = now_ms();
	if (!library_writer_put_playlist(sc->w, rel, (int64_t)st->st_mtime, (int64_t)st->st_size, sc->scan_id))
		sc->db_error = true;
	lap(sc, PH_PUT, t);
}

/* A playlist's backup at sc->path (a save cut short by a power cut, plfile.h): the playlist is recovered, and stored
 * as seen when it is there (whether the listing had it or not). */
static bool scan_backup(scan_t *sc) {
	size_t n = strlen(sc->path), k = sizeof PL_BACKUP_SUFFIX - 1;
	if (n <= k || strcmp(sc->path + n - k, PL_BACKUP_SUFFIX) != 0)
		return false;
	sc->path[n - k] = '\0';
	struct stat st;
	if (is_playlist(sc->path) && plfile_recover(sc->path) && lstat(sc->path, &st) == 0 && S_ISREG(st.st_mode))
		scan_playlist(sc, &st);
	sc->path[n - k] = PL_BACKUP_SUFFIX[0];
	return true;
}

/* The regular file at sc->path. */
static void scan_file(scan_t *sc, const struct stat *st) {
	if (scan_backup(sc))
		return;
	if (is_playlist(sc->path)) {
		scan_playlist(sc, st);
		return;
	}
	if (media_kind_of(sc->path) == MEDIA_NONE)
		return;
	const char *rel = rel_of(sc);
	if (strlen(sc->path) >= TRACK_PATH_CAP) {
		fprintf(stderr, "library: path too long: %s\n", rel);
		sc->totals.failed++;
		count_candidate(sc);
		return;
	}
	int64_t t0 = now_ms();
	int unchanged = library_writer_check(sc->w, rel, (int64_t)st->st_mtime, (int64_t)st->st_size, sc->scan_id);
	if (unchanged == 0) {
		int stored = library_writer_has(sc->w, rel);
		t0 = lap(sc, PH_CHECK, t0);
		media_tags_t t;
		char err[128] = "";
		bool read = stored >= 0 && tags_read(sc->path, &t, err, sizeof err);
		if (stored >= 0)
			t0 = lap(sc, PH_TAGS, t0);
		if (stored < 0) {
			unchanged = -1;
		} else if (!read && strncmp(err, MP4_NO_AUDIO, sizeof MP4_NO_AUDIO - 1) == 0) {
			/* A video beside the music (an album's cover.mp4): not a failed track, and not logged at every scan. */
		} else if (!read) {
			fprintf(stderr, "library: %s: %s\n", rel, err);
			sc->totals.failed++;
		} else if (!library_writer_put(sc->w, rel, (int64_t)st->st_mtime, (int64_t)st->st_size, &t, sc->scan_id)) {
			lap(sc, PH_PUT, t0);
			unchanged = -1;
		} else {
			lap(sc, PH_PUT, t0);
			if (stored) sc->totals.updated++;
			else sc->totals.added++;
			lib_scanner_preview_album(sc->s, t.album_artist[0] ? t.album_artist : t.artist, t.album);
		}
	} else {
		lap(sc, PH_CHECK, t0);
	}
	if (unchanged < 0) {
		sc->db_error = true;
		return;
	}
	count_candidate(sc);
}

static bool stopped(const scan_t *sc) {
	return sc->db_error || cancelled(sc);
}

/* A directory that cannot be read keeps its tracks: they count as seen, and
 * the walk is incomplete, so nothing is removed. */
static void keep_unread(scan_t *sc, const char *why) {
	const char *rel = rel_of(sc);
	fprintf(stderr, "library: cannot read %s: %s; keeping its tracks\n", rel[0] ? rel : ".", why);
	sc->incomplete = true;
	int64_t t = now_ms();
	if (!library_writer_mark_seen_under(sc->w, rel, sc->scan_id))
		sc->db_error = true;
	lap(sc, PH_LIST, t);
}

static void walk_dir(scan_t *sc, size_t len, int depth, bool playlists_only);

/* The entries of the directory at sc->path (len bytes), depth levels below
 * the root. */
static void walk_entries(scan_t *sc, size_t len, int depth, char **names, size_t n, bool playlists_only) {
	bool put_here = false; /* a file of this directory was put */
	for (size_t i = 0; i < n && !stopped(sc); i++) {
		size_t nl = strlen(names[i]);
		if (len + 1 + nl >= sizeof sc->path) {
			fprintf(stderr, "library: path too long under %s: %s\n", rel_of(sc), names[i]);
			continue;
		}
		sc->path[len] = '/';
		memcpy(sc->path + len + 1, names[i], nl + 1);
		struct stat st;
		int64_t t = now_ms();
		int rc = lstat(sc->path, &st);
		lap(sc, PH_LIST, t);
		if (rc != 0) {
			/* Gone since the listing is fine; anything else is not knowing. */
			if (errno != ENOENT)
				keep_unread(sc, strerror(errno));
		} else if (S_ISDIR(st.st_mode)) {
			/* The card's Podcasts/ holds episodes (the podcast pages' own) and its Ambient/ ambient sounds (the
			 * Ambient page's), not music or books; the names compare as exFAT does. Deeper ones are folders
			 * like any. */
			bool own = depth == 0 && (strcasecmp(names[i], "Podcasts") == 0 || strcasecmp(names[i], "Ambient") == 0);
			if (depth < MAX_DEPTH && !own)
				walk_dir(sc, len + 1 + nl, depth + 1, playlists_only);
		} else if (S_ISREG(st.st_mode)) {
			if (playlists_only) {
				if (!scan_backup(sc) && is_playlist(sc->path))
					scan_playlist(sc, &st);
			} else {
				size_t puts = sc->totals.added + sc->totals.updated;
				scan_file(sc, &st);
				put_here = put_here || sc->totals.added + sc->totals.updated != puts;
			}
		}
		sc->path[len] = '\0';
	}
	/* The directory is done: an untagged file may now find the tagged files
	 * of its album (or have lost them). Also when the scan is stopped: it is
	 * an update in the open transaction, and removes nothing. */
	if (put_here && !sc->db_error) {
		int64_t t = now_ms();
		if (!library_writer_join_untagged(sc->w, rel_of(sc)))
			sc->db_error = true;
		lap(sc, PH_PUT, t);
	}
}

static void walk_dir(scan_t *sc, size_t len, int depth, bool playlists_only) {
	char **names;
	size_t n;
	int64_t t = now_ms();
	bool listed = list_dir(sc->path, &names, &n);
	lap(sc, PH_LIST, t);
	if (!listed) {
		keep_unread(sc, strerror(errno));
		return;
	}
	walk_entries(sc, len, depth, names, n, playlists_only);
	free_names(names, n);
}

/* True when parent contains child (or equals it), case-insensitive as on exFAT. */
static bool dir_contains(const char *parent, const char *child) {
	if (!parent[0])
		return true;
	if (!child[0])
		return false;
	size_t pn = strlen(parent);
	return strncasecmp(child, parent, pn) == 0 && (child[pn] == '\0' || child[pn] == '/');
}

/* Walks a configured relative subfolder under root (missing subfolder is skipped
 * cleanly without marking the walk incomplete). */
static void walk_configured_dir(scan_t *sc, const char *rel, bool playlists_only) {
	if (!rel || !rel[0] || stopped(sc))
		return;
	size_t rl = strlen(rel);
	if (sc->root_len + 1 + rl >= sizeof sc->path)
		return;
	sc->path[sc->root_len] = '/';
	memcpy(sc->path + sc->root_len + 1, rel, rl + 1);
	struct stat st;
	int64_t t = now_ms();
	int rc = lstat(sc->path, &st);
	lap(sc, PH_LIST, t);
	if (rc != 0) {
		if (errno != ENOENT)
			keep_unread(sc, strerror(errno));
		sc->path[sc->root_len] = '\0';
		return;
	}
	if (S_ISDIR(st.st_mode)) {
		int depth = 1;
		for (const char *p = rel; *p; p++)
			if (*p == '/')
				depth++;
		if (depth <= MAX_DEPTH)
			walk_dir(sc, sc->root_len + 1 + rl, depth, playlists_only);
	}
	sc->path[sc->root_len] = '\0';
}

/* --- the scan ------------------------------------------------------------------ */

static void make_marker(const char *db_path) {
	char *marker = malloc(strlen(db_path) + sizeof ".rebuild");
	if (!marker)
		return;
	sprintf(marker, "%s.rebuild", db_path);
	FILE *f = fopen(marker, "w");
	if (f)
		fclose(f);
	else
		fprintf(stderr, "library: cannot create %s: %s\n", marker, strerror(errno));
	free(marker);
}

static outcome_t fail(char *msg, size_t cap, const char *why) {
	snprintf(msg, cap, "%s", why);
	return OUT_FAILED;
}

/* The root's identity, to tell at the end that it is still the directory
 * the walk began in: a card unmounted mid-walk leaves the entries listed
 * before looking deleted (ENOENT), and its empty mount point readable. */
static bool root_id(const char *root, struct stat *st) {
	errno = 0;
	if (stat(root, st) == 0 && S_ISDIR(st->st_mode))
		return true;
	fprintf(stderr, "library: cannot read %s: %s\n", root, errno ? strerror(errno) : "not a directory");
	return false;
}

static outcome_t run(scan_t *sc, char *msg, size_t cap) {
	library_t *l = sc->s->lib;
	int64_t t = now_ms();
	sc->w = library_writer_open(l);
	if (!sc->w) {
		lap(sc, PH_QUICK, t);
		return fail(msg, cap, "cannot open the library database");
	}
	int ok = library_writer_quick_check(sc->w);
	t = lap(sc, PH_QUICK, t);
	if (ok == 0) {
		make_marker(library_db_path(l));
		return fail(msg, cap, MSG_DAMAGED);
	}
	if (ok < 0)
		return fail(msg, cap, "cannot check the library database");
	sc->scan_id = library_writer_new_scan_id(sc->w);
	t = lap(sc, PH_QUICK, t);
	if (!sc->scan_id)
		return fail(msg, cap, "cannot read the library database");
	/* The root is listed before anything is written. */
	const char *root = library_root(l);
	sc->root_len = strlen(root);
	if (sc->root_len >= sizeof sc->path)
		return fail(msg, cap, MSG_ROOT);
	memcpy(sc->path, root, sc->root_len + 1);
	char **names;
	size_t n;
	struct stat before, after;
	if (!root_id(root, &before))
		return fail(msg, cap, MSG_ROOT);
	bool listed = list_dir(sc->path, &names, &n);
	t = lap(sc, PH_LIST, t);
	if (!listed) {
		fprintf(stderr, "library: cannot read %s: %s\n", root, strerror(errno));
		return fail(msg, cap, MSG_ROOT);
	}
	/* The keys are made with one articles rule: the writer's. A database
	 * keyed with the other (the switch was turned, or the app stopped before
	 * a scan) is re-keyed before anything is put. */
	bool rekeyed = library_writer_rekey(sc->w, NULL);
	t = lap(sc, PH_QUICK, t);
	if (!rekeyed) {
		free_names(names, n);
		return fail(msg, cap, "cannot write the library database");
	}
	bool begun = library_writer_begin(sc->w);
	lap(sc, PH_COMMIT, t);
	if (!begun) {
		free_names(names, n);
		return fail(msg, cap, "cannot write the library database");
	}
	char mdir[LIB_DIR_MAX], bdir[LIB_DIR_MAX];
	lib_music_dir(mdir, sizeof mdir);
	lib_books_dir(bdir, sizeof bdir);
	if (!mdir[0]) {
		walk_entries(sc, sc->root_len, 0, names, n, false);
	} else {
		if (bdir[0] && dir_contains(bdir, mdir)) {
			walk_configured_dir(sc, bdir, false);
		} else {
			walk_configured_dir(sc, mdir, false);
			if (bdir[0] && !dir_contains(mdir, bdir))
				walk_configured_dir(sc, bdir, false);
		}
		if (!dir_contains(mdir, "Playlists") && (!bdir[0] || !dir_contains(bdir, "Playlists")))
			walk_configured_dir(sc, "Playlists", true);
	}
	free_names(names, n);

	/* A cancelled scan keeps what it has done, and removes nothing. On a
	 * write error the open transaction is rolled back as the writer closes. */
	t = now_ms();
	bool committed = !sc->db_error && library_writer_commit(sc->w);
	t = lap(sc, PH_COMMIT, t);
	if (!committed)
		return fail(msg, cap, "cannot write the library database");
	if (cancelled(sc))
		return OUT_CANCELLED;
	if (!root_id(root, &after) || after.st_dev != before.st_dev || after.st_ino != before.st_ino)
		return fail(msg, cap, MSG_ROOT);
	bool removed = true;
	/* Only a whole walk says what is gone. Not found out: the files start again with no history, as new ones. */
	lib_moves_t moves = {0};
	if (!sc->incomplete && sc->totals.added > 0)
		library_writer_find_moves(sc->w, sc->scan_id, &moves);
	if (sc->incomplete)
		fprintf(stderr, "library: the walk was incomplete; nothing removed\n");
	else if ((removed = library_writer_remove_unseen(sc->w, sc->scan_id, &sc->totals.removed)))
		library_writer_drop_old(sc->w); /* every track on the card is in again */
	if (removed)
		give_moves(sc->s, &moves);
	library_moves_free(&moves);
	t = lap(sc, PH_REMOVE, t);
	if (!removed)
		return fail(msg, cap, "cannot write the library database");
	/* Before the covers, which can take many minutes. Not done now: still due, at the next scan. */
	if (!library_writer_refresh_summary(sc->w))
		fprintf(stderr, "library: cannot make the summary\n");
	t = lap(sc, PH_GENRES, t);
	if (!sc->incomplete) {
		covers_outcome_t covers =
			lib_covers_pass(sc->s, sc->w, root, library_covers_dir(l), &sc->s->cancel, &sc->covers_made,
							&sc->covers_times);
		t = lap(sc, PH_COVERS, t);
		if (covers == COVERS_CANCELLED)
			return OUT_CANCELLED;
		if (covers == COVERS_FAILED)
			return fail(msg, cap, "cannot write the library database");
		library_writer_playlist_covers(sc->w, &sc->s->cancel);
		t = lap(sc, PH_COVERS, t);
		if (cancelled(sc))
			return OUT_CANCELLED;
	}
	/* The scan is done whether or not the UI let this finish. */
	library_writer_checkpoint(sc->w);
	lap(sc, PH_CHECKPOINT, t);
	return OUT_DONE;
}

static void print_timings(const scan_t *sc, uint64_t total_ms) {
	const int64_t *p = sc->phase_ms;
	printf("library: scan %llu ms: list+stat %lld, check %lld, tags %lld, put %lld, commit %lld, quick_check %lld, "
		   "remove %lld, genres %lld, covers %lld (%zu made), checkpoint %lld\n",
		   (unsigned long long)total_ms, (long long)p[PH_LIST], (long long)p[PH_CHECK], (long long)p[PH_TAGS],
		   (long long)p[PH_PUT], (long long)p[PH_COMMIT], (long long)p[PH_QUICK], (long long)p[PH_REMOVE], (long long)p[PH_GENRES],
		   (long long)p[PH_COVERS], sc->covers_made, (long long)p[PH_CHECKPOINT]);
	/* The covers phase's parts; other is the rest (its queries, the
	 * thumbnails checked, the orphans deleted). */
	const lib_covers_times_t *c = &sc->covers_times;
	int64_t part[6] = {c->read_us / 1000, c->thumb.decode_us / 1000, c->thumb.scale_us / 1000,
					   c->thumb.encode_us / 1000, c->thumb.write_us / 1000, c->thumb.sync_us / 1000};
	int64_t other = p[PH_COVERS] - part[0] - part[1] - part[2] - part[3] - part[4] - part[5];
	printf("library: covers %lld ms: read %lld, decode %lld, scale %lld, encode %lld, write %lld, fsync %lld (%d), "
		   "other %lld (%zu made)\n",
		   (long long)p[PH_COVERS], (long long)part[0], (long long)part[1], (long long)part[2], (long long)part[3],
		   (long long)part[4], (long long)part[5], c->thumb.syncs, (long long)(other > 0 ? other : 0), sc->covers_made);
	fflush(stdout);
}

static void *scan_main(void *arg) {
	lib_scanner_t *s = arg;
	bgprio("library");
	scan_t *sc = calloc(1, sizeof *sc);
	char msg[128] = "out of memory";
	outcome_t out = OUT_FAILED;
	lib_event_t end = {.type = LIB_SCAN_FAILED};
	if (sc) {
		sc->s = s;
		sc->t0 = now_ms();
		printf("library: scan started\n"); /* its end prints its timings */
		fflush(stdout);
		emit_totals(sc, LIB_SCAN_STARTED, NULL);
		out = run(sc, msg, sizeof msg);
		int64_t t = now_ms();
		library_writer_close(sc->w);
		lap(sc, PH_CHECKPOINT, t);
		end = sc->totals;
		end.type = out == OUT_DONE ? LIB_SCAN_DONE : LIB_SCAN_FAILED;
		end.ms = (uint64_t)(now_ms() - sc->t0);
		if (out != OUT_CANCELLED)
			print_timings(sc, end.ms);
		free(sc);
	} else {
		lib_event_t started = {.type = LIB_SCAN_STARTED};
		lib_scanner_emit(s, &started);
	}
	if (out == OUT_FAILED)
		snprintf(end.message, sizeof end.message, "%s", msg);
	/* Cleared first: a reader that sees the end can start the next scan. A
	 * cancelled scan (the library is closing) says nothing more. */
	atomic_store(&s->running, false);
	if (out != OUT_CANCELLED && !atomic_load(&s->cancel))
		lib_scanner_emit(s, &end);
	return NULL;
}

/* --- the API ----------------------------------------------------------------- */

lib_scanner_t *lib_scanner_create(library_t *l) {
	lib_scanner_t *s = calloc(1, sizeof *s);
	if (!s)
		return NULL;
	if (!(s->events = msgq_create(sizeof(lib_event_t), EVENT_CAPACITY))) {
		free(s);
		return NULL;
	}
	s->lib = l;
	atomic_init(&s->running, false);
	atomic_init(&s->cancel, false);
	pthread_mutex_init(&s->held_mu, NULL);
	return s;
}

void library_scan_stop(library_t *l) {
	lib_scanner_t *s = library_scanner(l);
	if (!s || !s->joinable)
		return;
	atomic_store(&s->cancel, true);
	pthread_join(s->thread, NULL);
	s->joinable = false;
}

void lib_scanner_destroy(lib_scanner_t *s) {
	if (!s)
		return;
	if (s->joinable) {
		atomic_store(&s->cancel, true);
		pthread_join(s->thread, NULL);
	}
	msgq_destroy(s->events);
	library_moves_free(&s->moves);
	pthread_mutex_destroy(&s->held_mu);
	free(s);
}

bool library_scan_start(library_t *l) {
	lib_scanner_t *s = library_scanner(l);
	if (!s || atomic_load(&s->running))
		return false;
	if (s->joinable) {
		pthread_join(s->thread, NULL);
		s->joinable = false;
	}
	pthread_mutex_lock(&s->held_mu);
	s->preview = (lib_scan_preview_t){0};
	pthread_mutex_unlock(&s->held_mu);
	atomic_store(&s->cancel, false);
	atomic_store(&s->running, true);
	if (pthread_create(&s->thread, NULL, scan_main, s) != 0) {
		atomic_store(&s->running, false);
		return false;
	}
	s->joinable = true;
	return true;
}

bool library_scan_running(library_t *l) {
	lib_scanner_t *s = library_scanner(l);
	return s && atomic_load(&s->running);
}

int library_event_fd(library_t *l) {
	lib_scanner_t *s = library_scanner(l);
	return s ? msgq_fd(s->events) : -1;
}

bool library_poll_event(library_t *l, lib_event_t *ev) {
	lib_scanner_t *s = library_scanner(l);
	if (!s || !ev)
		return false;
	if (msgq_pop(s->events, ev))
		return true;
	pthread_mutex_lock(&s->held_mu);
	int k = -1;
	for (int i = 0; i < HELD_KINDS; i++)
		if (s->held[i].set && (k < 0 || s->held[i].seq < s->held[k].seq))
			k = i;
	if (k >= 0) {
		*ev = s->held[k].ev;
		s->held[k].set = false;
		s->nheld--;
	}
	pthread_mutex_unlock(&s->held_mu);
	return k >= 0;
}
