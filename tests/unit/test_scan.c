#include "src/decoders/decoder.h"
#include "src/library/library.h"
#include "src/library/plfile.h"
#include "src/library/scanner.h"
#include "src/library/text.h"
#include "src/library/thumb.h"
#include "src/library/userdata.h"
#include "test.h"
#include "third_party/sqlite/sqlite3.h"

#include <dirent.h>
#include <fcntl.h>
#include <inttypes.h>
#include <poll.h>
#include <semaphore.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* What takes a version-12 database back to 11, and a version-11 one back to 10 (its trigger aside), for a test that
 * makes an older one from today's (UNDO_12 first). */
#define UNDO_12                                                                                              \
	"DROP INDEX tracks_book_series; DROP INDEX tracks_book_author; ALTER TABLE tracks DROP COLUMN series;"   \
	" ALTER TABLE tracks DROP COLUMN series_part; ALTER TABLE tracks DROP COLUMN series_key;"                \
	" ALTER TABLE tracks DROP COLUMN author_key; ALTER TABLE tracks DROP COLUMN series_num;"
#define UNDO_11 "DROP INDEX artists_tracks; DROP INDEX artists_albums; DROP INDEX tracks_length; DROP INDEX albums_length;" \
	" ALTER TABLE artists DROP COLUMN tracks; ALTER TABLE artists DROP COLUMN albums;"

#define FIXTURE_LIB "build/fixtures/lib"
#define GENERATED 450

/* A library under a fresh temporary directory: the root <dir>/lib (a copy of
 * the fixture tree, or empty) and the database <dir>/state/library.db. */
typedef struct {
	char dir[64], root[96], db[128];
} env_t;

static bool copy_file(const char *src, const char *dst) {
	FILE *in = fopen(src, "rb"), *out = fopen(dst, "wb");
	bool ok = in && out;
	char buf[8192];
	size_t n;
	while (ok && (n = fread(buf, 1, sizeof buf, in)) > 0)
		ok = fwrite(buf, 1, n, out) == n;
	ok = ok && !ferror(in);
	if (in)
		fclose(in);
	if (out && fclose(out) != 0)
		ok = false;
	return ok;
}

/* Copies the directories and regular files under src (hidden ones too). */
static bool copy_tree(const char *src, const char *dst) {
	if (mkdir(dst, 0755) != 0)
		return false;
	DIR *d = opendir(src);
	if (!d)
		return false;
	bool ok = true;
	struct dirent *de;
	while (ok && (de = readdir(d))) {
		if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0)
			continue;
		char s[1024], t[1024];
		snprintf(s, sizeof s, "%s/%s", src, de->d_name);
		snprintf(t, sizeof t, "%s/%s", dst, de->d_name);
		struct stat st;
		if (lstat(s, &st) != 0)
			ok = false;
		else if (S_ISDIR(st.st_mode))
			ok = copy_tree(s, t);
		else if (S_ISREG(st.st_mode))
			ok = copy_file(s, t);
	}
	closedir(d);
	return ok;
}

static void env_init(env_t *e, bool fixture) {
	strcpy(e->dir, "/tmp/r1scanXXXXXX");
	CHECK(mkdtemp(e->dir) != NULL);
	snprintf(e->root, sizeof e->root, "%s/lib", e->dir);
	snprintf(e->db, sizeof e->db, "%s/state/library.db", e->dir);
	if (fixture)
		CHECK(copy_tree(FIXTURE_LIB, e->root));
	else
		CHECK(mkdir(e->root, 0755) == 0);
}

static void rm_rf(const char *path) {
	chmod(path, 0755);
	DIR *d = opendir(path);
	if (!d) {
		unlink(path);
		return;
	}
	struct dirent *de;
	while ((de = readdir(d))) {
		if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
		char child[512];
		snprintf(child, sizeof child, "%s/%s", path, de->d_name);
		struct stat st;
		if (lstat(child, &st) == 0 && S_ISDIR(st.st_mode)) rm_rf(child);
		else unlink(child);
	}
	closedir(d);
	rmdir(path);
}

static void env_free(env_t *e) {
	rm_rf(e->dir);
}

static library_t *env_open(env_t *e) {
	char err[256] = "";
	library_t *l = library_open(e->root, e->db, err, sizeof err);
	if (!l)
		fprintf(stderr, "library_open: %s\n", err);
	CHECK(l != NULL);
	return l;
}

static void path_in(const env_t *e, const char *rel, char *out, size_t cap) {
	snprintf(out, cap, "%s/%s", e->root, rel);
}

typedef struct {
	lib_event_t end;	/* DONE or FAILED */
	lib_event_t covers; /* COVERS_DONE */
	bool got_end, got_covers;
	size_t started, progress, covers_progress;
	lib_event_t first_cp; /* the first COVERS_PROGRESS */
	size_t cp_total_wrong;	/* COVERS_PROGRESS with a total other than COVERS_DONE's */
	size_t cp_with_added;	/* COVERS_PROGRESS that report a set made */
	size_t other_totals;	/* events other than the cover events with a total */
} scan_result_t;

/* The events of a started scan, up to its DONE or FAILED (60 s at most). */
static scan_result_t wait_scan(library_t *l) {
	scan_result_t r;
	memset(&r, 0, sizeof r);
	int64_t deadline = test_now_ms() + 60000;
	struct pollfd p = {.fd = library_event_fd(l), .events = POLLIN};
	while (!r.got_end && test_now_ms() < deadline) {
		poll(&p, 1, 1000);
		lib_event_t ev;
		while (!r.got_end && library_poll_event(l, &ev)) {
			if (ev.type != LIB_COVERS_PROGRESS && ev.type != LIB_COVERS_DONE)
				r.other_totals += ev.total != 0;
			if (ev.type == LIB_SCAN_STARTED) {
				r.started++;
			} else if (ev.type == LIB_SCAN_PROGRESS) {
				CHECK(r.started == 1 && !r.covers_progress && !r.got_covers);
				r.progress++;
			} else if (ev.type == LIB_COVERS_PROGRESS) {
				CHECK(r.started == 1 && !r.got_covers);
				if (!r.covers_progress)
					r.first_cp = ev;
				r.covers_progress++;
				r.cp_with_added += ev.added > 0;
			} else if (ev.type == LIB_COVERS_DONE) {
				CHECK(r.started == 1 && !r.got_covers);
				r.covers = ev;
				r.got_covers = true;
			} else {
				CHECK(r.started == 1);
				CHECK(ev.type == LIB_SCAN_DONE || ev.type == LIB_SCAN_FAILED);
				r.end = ev;
				r.got_end = true;
			}
		}
	}
	CHECK(r.got_end);
	return r;
}

static scan_result_t scan(library_t *l) {
	bool started = library_scan_start(l);
	CHECK(started);
	if (!started) {
		scan_result_t r;
		memset(&r, 0, sizeof r);
		return r;
	}
	return wait_scan(l);
}

static bool done(const scan_result_t *r) {
	if (r->got_end && r->end.type == LIB_SCAN_FAILED)
		fprintf(stderr, "scan failed: %s\n", r->end.message);
	return r->got_end && r->end.type == LIB_SCAN_DONE;
}

static bool counts_are(library_t *l, size_t albums, size_t artists, size_t tracks, size_t books) {
	lib_counts_t c;
	library_counts(l, &c);
	if (c.albums == albums && c.artists == artists && c.tracks == tracks && c.books == books)
		return true;
	fprintf(stderr, "counts: albums %zu artists %zu tracks %zu books %zu\n", c.albums, c.artists, c.tracks, c.books);
	return false;
}

/* True when an album has this title (and, unless NULL, this artist). */
static bool has_album(library_t *l, const char *title, const char *artist) {
	lib_album_t a[32];
	size_t n = library_albums(l, NULL, 0, 32, a);
	for (size_t i = 0; i < n; i++)
		if (strcmp(a[i].title, title) == 0 && (!artist || strcmp(a[i].artist, artist) == 0))
			return true;
	return false;
}

static bool indexed(library_t *l, const env_t *e, const char *rel) {
	char path[512];
	path_in(e, rel, path, sizeof path);
	lib_track_t t;
	return library_track_by_path(l, path, &t);
}

/* A video beside the music (an MP4 whose moov has no sound track, as an album's cover.mp4): neither a track nor a
 * failure, so the scan does not log it every time. */
static void test_scan_video_is_not_a_failure(void) {
	env_t e;
	env_init(&e, false);
	uint8_t mp4[16 + 8 + 108];
	memset(mp4, 0, sizeof mp4);
	memcpy(mp4, "\0\0\0\x10" "ftypisom\0\0\x02\0", 16);
	memcpy(mp4 + 16, "\0\0\0\x74" "moov" "\0\0\0\x6c" "mvhd", 16); /* moov 116, its mvhd 108 (version 0) */
	mp4[16 + 16 + 15] = 0x10;                                              /* the timescale: 4096 */
	char path[512];
	path_in(&e, "cover.mp4", path, sizeof path);
	FILE *f = fopen(path, "wb");
	CHECK(f && fwrite(mp4, 1, sizeof mp4, f) == sizeof mp4);
	if (f)
		fclose(f);
	library_t *l = env_open(&e);
	if (l) {
		scan_result_t r = scan(l);
		CHECK(done(&r));
		CHECK(r.end.added == 0 && r.end.failed == 0);
		CHECK(!indexed(l, &e, "cover.mp4"));
		library_close(l);
	}
	env_free(&e);
}

static void test_scan_fixture_tree(void) {
	env_t e;
	env_init(&e, true);
	library_t *l = env_open(&e);
	if (l) {
		scan_result_t r = scan(l);
		CHECK(done(&r));
		CHECK(r.end.files == 16); /* 11 tracks (including ReplayGain), 4 book files and garbage.flac */
		CHECK(r.end.added == 15);
		CHECK(r.end.updated == 0);
		CHECK(r.end.removed == 0);
		CHECK(r.end.failed == 1);
		CHECK(counts_are(l, 8, 8, 11, 4));

		static const char *const want[] = {"10cc",	  "Artist A",		"Artist B", "The Beatles",
										   "Étienne", "Unknown artist", "X",		"Y"};
		lib_artist_t a[16];
		size_t n = library_artists(l, NULL, 0, 16, a);
		CHECK(n == 8);
		for (size_t i = 0; i < n && i < 8; i++) {
			if (strcmp(a[i].name, want[i]) != 0) {
				fprintf(stderr, "artist %zu: %s, want %s\n", i, a[i].name, want[i]);
				CHECK(strcmp(a[i].name, want[i]) == 0);
			}
		}
		CHECK(has_album(l, "One", "Artist A"));
		CHECK(has_album(l, "One", "Artist B"));
		CHECK(has_album(l, "Hits", "Various Artists"));
		CHECK(has_album(l, "Mojibake", "Unknown artist"));
		CHECK(has_album(l, "Untagged", "Unknown artist"));
		CHECK(!indexed(l, &e, ".hidden/x.m4a"));
		CHECK(!indexed(l, &e, "Mojibake/cover.jpg"));
		CHECK(!indexed(l, &e, "Mojibake/notes.txt"));
		CHECK(!indexed(l, &e, "broken/garbage.flac"));
		CHECK(indexed(l, &e, "Audiobooks/Book/book2.m4b"));
	}
	library_close(l);
	env_free(&e);
}

static void test_scan_incremental(void) {
	env_t e;
	env_init(&e, true);
	library_t *l = env_open(&e);
	if (l) {
		scan_result_t r = scan(l);
		CHECK(done(&r) && r.end.added == 15);

		r = scan(l);
		CHECK(done(&r));
		CHECK(r.end.files == 16 && r.end.added == 0 && r.end.updated == 0 && r.end.removed == 0);

		char path[512], other[512];
		path_in(&e, "Artist A/One/01.m4a", path, sizeof path);
		struct timespec times[2] = {{.tv_sec = 1000000000}, {.tv_sec = 1000000000}};
		CHECK(utimensat(AT_FDCWD, path, times, 0) == 0);
		r = scan(l);
		CHECK(done(&r));
		CHECK(r.end.added == 0 && r.end.updated == 1 && r.end.removed == 0);

		/* The last track of its album: the album and its artist go too. */
		path_in(&e, "Artist B/One/01.m4a", path, sizeof path);
		CHECK(unlink(path) == 0);
		r = scan(l);
		CHECK(done(&r));
		CHECK(r.end.added == 0 && r.end.updated == 0 && r.end.removed == 1);
		CHECK(counts_are(l, 7, 7, 10, 4));
		CHECK(!has_album(l, "One", "Artist B"));

		path_in(&e, "Artist A/One/02.m4a", path, sizeof path);
		path_in(&e, "Artist A/One/03.m4a", other, sizeof other);
		CHECK(copy_file(path, other));
		r = scan(l);
		CHECK(done(&r));
		CHECK(r.end.added == 1 && r.end.updated == 0 && r.end.removed == 0);
		CHECK(counts_are(l, 7, 7, 11, 4));
	}
	library_close(l);
	env_free(&e);
}

static void test_scan_sniffs_extensionless(void) {
	env_t e;
	env_init(&e, true);
	library_t *l = env_open(&e);
	if (l) {
		scan_result_t r = scan(l);
		CHECK(done(&r));
		char path[512];
		path_in(&e, "Mojibake/track5", path, sizeof path);
		lib_track_t t;
		CHECK(library_track_by_path(l, path, &t));
		CHECK(strcmp(t.path, path) == 0);
		CHECK(strcmp(t.title, "track5") == 0);
		CHECK(t.duration_ms > 0);
		audio_format_t fmt;
		char err[128] = "";
		decoder_t *d = decoder_open(t.path, &fmt, err, sizeof err);
		CHECK(d != NULL);
		if (d)
			decoder_close(d);
	}
	library_close(l);
	env_free(&e);
}

/* Raw AAC files that an older koto passed over join an existing library at the next scan, with no change to them: what
 * is not a candidate leaves no trace. A .aac that is an MP4 is one still. */
static void test_scan_adds_raw_aac(void) {
	env_t e;
	env_init(&e, false);
	char path[512];
	snprintf(path, sizeof path, "%s/a.mp3", e.root);
	CHECK(copy_file("build/fixtures/tone.mp3", path));
	library_t *l = env_open(&e);
	if (l) {
		scan_result_t r = scan(l);
		CHECK(done(&r));
		const char *from[] = {"build/fixtures/radio.aac", "build/fixtures/radio_he.aac", "build/fixtures/aac_44k.m4a"};
		const char *to[] = {"lc.aac", "he.aac", "mp4.aac"};
		for (int i = 0; i < 3; i++) {
			snprintf(path, sizeof path, "%s/%s", e.root, to[i]);
			CHECK(copy_file(from[i], path));
		}
		r = scan(l);
		CHECK(done(&r) && r.end.added == 3 && r.end.failed == 0);
		lib_track_t t;
		path_in(&e, "he.aac", path, sizeof path);
		CHECK(library_track_by_path(l, path, &t) && strcmp(t.title, "he") == 0);
		CHECK(t.duration_ms >= 2000 && t.duration_ms < 2250);
		CHECK(indexed(l, &e, "lc.aac") && indexed(l, &e, "mp4.aac"));
		r = scan(l);
		CHECK(done(&r) && r.end.added == 0 && r.end.updated == 0);
	}
	library_close(l);
	env_free(&e);
}

/* The card's Podcasts/ is not the library's (the podcast pages' own); a deeper folder of that name is. */
static void test_scan_skips_root_podcasts(void) {
	env_t e;
	env_init(&e, false);
	char dir[512], cmd[1200];
	snprintf(cmd, sizeof cmd, "mkdir -p '%s/Podcasts/Show' '%s/Music/Podcasts' '%s/podcasts'", e.root, e.root, e.root);
	CHECK(system(cmd) == 0);
	const char *rel[] = {"Podcasts/Show/x.mp3", "podcasts/z.mp3", "Music/Podcasts/y.mp3"};
	for (int i = 0; i < 3; i++) {
		snprintf(dir, sizeof dir, "%s/%s", e.root, rel[i]);
		CHECK(copy_file("build/fixtures/tone.mp3", dir));
	}
	library_t *l = env_open(&e);
	if (l) {
		scan_result_t r = scan(l);
		CHECK(done(&r));
		CHECK(!indexed(l, &e, rel[0]));
		CHECK(!indexed(l, &e, rel[1]));
		CHECK(indexed(l, &e, rel[2]));
	}
	library_close(l);
	env_free(&e);
}

/* The card's Ambient/ holds ambient sounds (the Ambient page's own), in any case; a deeper folder of that name is the
 * library's. */
static void test_scan_skips_root_ambient(void) {
	env_t e;
	env_init(&e, false);
	char dir[512], cmd[1200];
	snprintf(cmd, sizeof cmd, "mkdir -p '%s/ambient' '%s/Music/Ambient'", e.root, e.root);
	CHECK(system(cmd) == 0);
	const char *rel[] = {"ambient/r.flac", "Music/Ambient/y.flac"};
	for (int i = 0; i < 2; i++) {
		snprintf(dir, sizeof dir, "%s/%s", e.root, rel[i]);
		CHECK(copy_file("build/fixtures/album_1.flac", dir));
	}
	library_t *l = env_open(&e);
	if (l) {
		scan_result_t r = scan(l);
		CHECK(done(&r));
		CHECK(!indexed(l, &e, rel[0]));
		CHECK(indexed(l, &e, rel[1]));
	}
	library_close(l);
	env_free(&e);
}

static void test_scan_missing_root_keeps_index(void) {
	env_t e;
	env_init(&e, true);
	library_t *l = env_open(&e);
	if (l) {
		scan_result_t r = scan(l);
		CHECK(done(&r));
		char away[128];
		snprintf(away, sizeof away, "%s.away", e.root);
		CHECK(rename(e.root, away) == 0);
		r = scan(l);
		CHECK(r.got_end && r.end.type == LIB_SCAN_FAILED);
		CHECK(strcmp(r.end.message, "library root not readable") == 0);
		CHECK(r.end.removed == 0);
		CHECK(counts_are(l, 8, 8, 11, 4));
		CHECK(rename(away, e.root) == 0);
		/* Back again: nothing to do. */
		r = scan(l);
		CHECK(done(&r) && r.end.added == 0 && r.end.removed == 0);
	}
	library_close(l);
	env_free(&e);
}

static void test_scan_unreadable_dir_keeps_its_tracks(void) {
	if (geteuid() == 0) {
		fprintf(stderr, "test_scan_unreadable_dir_keeps_its_tracks: skipped as root\n");
		return;
	}
	env_t e;
	env_init(&e, true);
	library_t *l = env_open(&e);
	char dir[128];
	path_in(&e, "Artist B", dir, sizeof dir);
	if (l) {
		scan_result_t r = scan(l);
		CHECK(done(&r));
		CHECK(chmod(dir, 0) == 0);
		/* A file gone elsewhere is not removed either: the walk was incomplete. */
		char path[512];
		path_in(&e, "10cc/Greatest/01.m4a", path, sizeof path);
		CHECK(unlink(path) == 0);
		r = scan(l);
		CHECK(done(&r));
		CHECK(r.end.removed == 0);
		CHECK(has_album(l, "One", "Artist B"));
		CHECK(counts_are(l, 8, 8, 11, 4));
	}
	chmod(dir, 0755);
	library_close(l);
	env_free(&e);
}

/* A WAV file of one frame. */
static void make_wav(const char *path) {
	static const unsigned char wav[48] = {
		'R', 'I', 'F', 'F', 40, 0, 0, 0, 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ', 16, 0, 0, 0, 1, 0, 2, 0,
		0x44, 0xac, 0, 0, 0x10, 0xb1, 0x02, 0, 4, 0, 16, 0, 'd', 'a', 't', 'a', 4, 0, 0, 0, 0, 0, 0, 0,
	};
	FILE *f = fopen(path, "wb");
	CHECK(f != NULL);
	if (f) {
		CHECK(fwrite(wav, 1, sizeof wav, f) == sizeof wav);
		fclose(f);
	}
}

/* n WAV files of one frame each, in <root>/gen. */
static void make_wavs(const env_t *e, int n) {
	char dir[128];
	path_in(e, "gen", dir, sizeof dir);
	CHECK(mkdir(dir, 0755) == 0);
	for (int i = 0; i < n; i++) {
		char path[192];
		snprintf(path, sizeof path, "%s/%03d.wav", dir, i);
		make_wav(path);
	}
}

/* Smaller than the first commit batch. A second, empty scan must not
 * inherit the previous count or the album shown during cover generation. */
static void test_scan_preview(void) {
	env_t e;
	env_init(&e, false);
	char path[512];
	path_in(&e, "01.flac", path, sizeof path);
	CHECK(copy_file(FIXTURE_LIB "/The Beatles/Abbey Road/01.flac", path));
	library_t *l = env_open(&e);
	if (l) {
		scan_result_t r = scan(l);
		CHECK(done(&r) && r.progress == 0);
		lib_scan_preview_t preview = library_scan_preview(l);
		CHECK(preview.files == 1);
		CHECK(strcmp(preview.artist, "The Beatles") == 0);
		CHECK(strcmp(preview.album, "Abbey Road") == 0);
		CHECK(unlink(path) == 0);
		r = scan(l);
		CHECK(done(&r));
		preview = library_scan_preview(l);
		CHECK(!preview.files && !preview.artist[0] && !preview.album[0]);
	}
	library_close(l);
	env_free(&e);
}

static void test_scan_progress_and_batches(void) {
	env_t e;
	env_init(&e, false);
	make_wavs(&e, GENERATED);
	library_t *l = env_open(&e);
	if (l) {
		CHECK(library_scan_start(l));
		CHECK(!library_scan_start(l)); /* one at a time */
		scan_result_t r = wait_scan(l);
		CHECK(done(&r));
		CHECK(r.started == 1);
		CHECK(r.progress >= 2);
		CHECK(r.end.files == GENERATED && r.end.added == GENERATED && r.end.failed == 0);
		CHECK(counts_are(l, 1, 1, GENERATED, 0));
		/* A finished scan can be followed by another. */
		r = scan(l);
		CHECK(done(&r) && r.end.added == 0 && r.end.files == GENERATED);
	}
	library_close(l);
	env_free(&e);
}

/* The card is unmounted while a scan of an indexed tree runs: the root
 * becomes the empty, readable mount point the device leaves behind. The files
 * listed before it went (lstat then says ENOENT) are not removed, and the
 * scan fails. */
static void test_scan_root_gone_midway_keeps_index(void) {
	env_t e;
	env_init(&e, false);
	make_wavs(&e, GENERATED);
	library_t *l = env_open(&e);
	if (l) {
		scan_result_t r = scan(l);
		CHECK(done(&r) && r.end.added == GENERATED);
		/* Every file changed, so the re-scan reads and puts each one: the
		 * 250 files after the first PROGRESS take far longer than the swap. */
		for (int i = 0; i < GENERATED; i++) {
			char path[192];
			snprintf(path, sizeof path, "%s/gen/%03d.wav", e.root, i);
			struct timespec times[2] = {{.tv_sec = 1000000000}, {.tv_sec = 1000000000}};
			CHECK(utimensat(AT_FDCWD, path, times, 0) == 0);
		}
		char away[128];
		snprintf(away, sizeof away, "%s.away", e.root);
		/* Gone after the first PROGRESS: the rest of gen/ is listed already. */
		CHECK(library_scan_start(l));
		bool moved = false, made = false, ended = false;
		size_t progress_after = 0;
		int64_t deadline = test_now_ms() + 60000;
		struct pollfd p = {.fd = library_event_fd(l), .events = POLLIN};
		lib_event_t ev;
		memset(&ev, 0, sizeof ev);
		while (!ended && test_now_ms() < deadline) {
			poll(&p, 1, 1000);
			while (!ended && library_poll_event(l, &ev)) {
				if (ev.type == LIB_SCAN_PROGRESS && moved)
					progress_after++;
				if (ev.type == LIB_SCAN_PROGRESS && !moved) {
					moved = rename(e.root, away) == 0;
					made = moved && mkdir(e.root, 0755) == 0;
				}
				ended = ev.type == LIB_SCAN_DONE || ev.type == LIB_SCAN_FAILED;
			}
		}
		CHECK(ended && moved && made);
		/* DONE here means the swap came after the walk (the test proved
		 * nothing) or the swap went unnoticed. */
		CHECK(ev.type == LIB_SCAN_FAILED);
		CHECK(strcmp(ev.message, "library root not readable") == 0);
		CHECK(ev.removed == 0);
		CHECK(progress_after == 0); /* the rest of gen/ was gone */
		CHECK(counts_are(l, 1, 1, GENERATED, 0));
		if (made)
			CHECK(rmdir(e.root) == 0);
		if (moved)
			CHECK(rename(away, e.root) == 0);
		/* Back again: the 250 not reached are read now, nothing removed. */
		r = scan(l);
		CHECK(done(&r) && r.end.removed == 0 && r.end.added == 0);
		CHECK(counts_are(l, 1, 1, GENERATED, 0));
	}
	library_close(l);
	env_free(&e);
}

static void test_scan_cancel_on_close(void) {
	env_t e;
	env_init(&e, false);
	make_wavs(&e, GENERATED);
	library_t *l = env_open(&e);
	if (l) {
		CHECK(library_scan_start(l));
		int64_t t0 = test_now_ms();
		library_close(l);
		int64_t took = test_now_ms() - t0;
		if (took >= 2000)
			fprintf(stderr, "library_close took %lld ms\n", (long long)took);
		CHECK(took < 2000);
		/* What the cancelled scan left is usable. */
		l = env_open(&e);
		if (l) {
			scan_result_t r = scan(l);
			CHECK(done(&r) && r.end.removed == 0);
			CHECK(counts_are(l, 1, 1, GENERATED, 0));
			library_close(l);
		}
	}
	env_free(&e);
}

static void test_scan_damaged_db_recovers(void) {
	env_t e;
	env_init(&e, true);
	library_t *l = env_open(&e);
	if (l) {
		scan_result_t r = scan(l);
		CHECK(done(&r));
	}
	library_close(l);

	int fd = open(e.db, O_WRONLY);
	CHECK(fd >= 0);
	struct stat st;
	CHECK(fd >= 0 && fstat(fd, &st) == 0 && st.st_size >= 8192);
	if (fd >= 0) {
		unsigned char ff[4096];
		memset(ff, 0xFF, sizeof ff);
		CHECK(pwrite(fd, ff, sizeof ff, 4096) == (ssize_t)sizeof ff);
		close(fd);
	}

	char marker[160];
	snprintf(marker, sizeof marker, "%s.rebuild", e.db);
	l = env_open(&e);
	if (l) {
		/* Either the open rebuilt it, or the scan finds the damage. */
		scan_result_t r = scan(l);
		CHECK(r.got_end);
		if (r.got_end && r.end.type == LIB_SCAN_FAILED) {
			CHECK(strcmp(r.end.message, "library database damaged; rebuilt at next start") == 0);
			CHECK(access(marker, F_OK) == 0);
		} else {
			/* Everything added again: the open rebuilt it. */
			CHECK(done(&r) && r.end.added == 15);
		}
	}
	library_close(l);
	l = env_open(&e);
	if (l) {
		CHECK(access(marker, F_OK) != 0);
		scan_result_t r = scan(l);
		CHECK(done(&r));
		CHECK(counts_are(l, 8, 8, 11, 4));
	}
	library_close(l);
	env_free(&e);
}

/* --- covers ------------------------------------------------------------------ */

/* The album with this title (and, unless NULL, this artist). */
static bool find_album(library_t *l, const char *title, const char *artist, lib_album_t *out) {
	static lib_album_t a[96];
	size_t n = library_albums(l, NULL, 0, 96, a);
	for (size_t i = 0; i < n; i++) {
		if (strcmp(a[i].title, title) == 0 && (!artist || strcmp(a[i].artist, artist) == 0)) {
			*out = a[i];
			return true;
		}
	}
	fprintf(stderr, "no album %s\n", title);
	return false;
}

/* The albums with a cover. */
static size_t albums_with_cover(library_t *l) {
	static lib_album_t a[96];
	size_t n = library_albums(l, NULL, 0, 96, a), with = 0;
	for (size_t i = 0; i < n; i++)
		with += a[i].cover[0] != '\0';
	return with;
}

/* The cover_state of the album with this title (and, unless NULL, this
 * artist), or -1. */
static int cover_state(const env_t *e, const char *title, const char *artist) {
	sqlite3 *db = NULL;
	sqlite3_stmt *s = NULL;
	int state = -1;
	if (sqlite3_open_v2(e->db, &db, SQLITE_OPEN_READONLY, NULL) == SQLITE_OK &&
		sqlite3_prepare_v2(db, "SELECT cover_state FROM albums WHERE title = ?1 AND (?2 IS NULL OR artist = ?2)", -1,
						   &s, NULL) == SQLITE_OK) {
		sqlite3_bind_text(s, 1, title, -1, SQLITE_STATIC);
		if (artist)
			sqlite3_bind_text(s, 2, artist, -1, SQLITE_STATIC);
		if (sqlite3_step(s) == SQLITE_ROW)
			state = sqlite3_column_int(s, 0);
	}
	sqlite3_finalize(s);
	sqlite3_close(db);
	return state;
}

/* True when the four thumbnails of key (16 hex digits) can be read; the
 * colour of the 64 px one goes to *color. */
static bool has_thumbs(library_t *l, const char *key, uint32_t *color) {
	bool ok = strlen(key) == 16;
	char path[512];
	thumb_path(path, sizeof path, library_covers_dir(l), strtoull(key, NULL, 16));
	for (int k = 0; ok && k < THUMB_SIZES; k++)
		ok = thumb_read(path, thumb_sizes[k], NULL, k == 0 ? color : NULL);
	return ok;
}

/* The files in dir whose names end with suffix. */
static size_t count_files(const char *dir, const char *suffix) {
	DIR *d = opendir(dir);
	if (!d)
		return 0;
	size_t n = 0, sl = strlen(suffix);
	struct dirent *de;
	while ((de = readdir(d))) {
		size_t nl = strlen(de->d_name);
		n += nl > sl && strcmp(de->d_name + nl - sl, suffix) == 0;
	}
	closedir(d);
	return n;
}

static void key_hex(uint64_t key, char out[17]) {
	snprintf(out, 17, "%016" PRIx64, key);
}

static void test_scan_makes_covers(void) {
	env_t e;
	env_init(&e, true);
	library_t *l = env_open(&e);
	if (l) {
		scan_result_t r = scan(l);
		CHECK(done(&r) && r.got_covers);
		CHECK(r.covers.files == 11); /* the 8 albums, and the books' 3 */
		CHECK(r.covers.added == 3 && r.covers.failed == 1);

		/* Embedded: the first track's (disc, number, path) cover. */
		lib_album_t a;
		uint32_t color = 0;
		char path[512], want[17];
		media_tags_t t;
		struct stat st;
		char err[128];
		path_in(&e, "Artist A/One/01.m4a", path, sizeof path);
		CHECK(tags_read(path, &t, err, sizeof err) && t.cover_length > 0 && stat(path, &st) == 0);
		key_hex(thumb_key("Artist A/One/01.m4a", t.cover_offset, t.cover_length, st.st_mtime, st.st_size), want);
		CHECK(find_album(l, "One", "Artist A", &a) && strcmp(a.cover, want) == 0);
		CHECK(has_thumbs(l, a.cover, &color) && color == a.color && a.color != 0);
		CHECK(cover_state(&e, "One", "Artist A") == 1);
		lib_album_t b;
		CHECK(library_album(l, a.id, &b) && strcmp(b.cover, a.cover) == 0 && b.color == a.color);

		CHECK(find_album(l, "Abbey Road", NULL, &b) && b.cover[0] && strcmp(b.cover, a.cover) != 0);
		CHECK(has_thumbs(l, b.cover, &color) && color == b.color);

		/* A folder image: cover.jpg beside the album's first track. */
		path_in(&e, "Mojibake/cover.jpg", path, sizeof path);
		CHECK(stat(path, &st) == 0);
		key_hex(thumb_key("Mojibake/cover.jpg", 0, 0, st.st_mtime, st.st_size), want);
		CHECK(find_album(l, "Mojibake", NULL, &a) && strcmp(a.cover, want) == 0);
		CHECK(has_thumbs(l, a.cover, &color) && color == a.color);

		/* None, and a garbage folder.jpg. */
		CHECK(find_album(l, "Hits", NULL, &a) && a.cover[0] == '\0' && a.color == 0);
		CHECK(cover_state(&e, "Hits", NULL) == 2);
		CHECK(find_album(l, "One", "Artist B", &a) && a.cover[0] == '\0');
		CHECK(cover_state(&e, "One", "Artist B") == 2);
		CHECK(find_album(l, "Untagged", NULL, &a) && a.cover[0] == '\0' && a.color == 0);
		CHECK(cover_state(&e, "Untagged", NULL) == 3);
		CHECK(albums_with_cover(l) == 3);
		CHECK(count_files(library_covers_dir(l), ".r1c") == 3);
		CHECK(count_files(library_covers_dir(l), ".tmp") == 0);
	}
	library_close(l);
	env_free(&e);
}

/* Books: the fixture's Book (part1.m4a, part2.mp3), Book 2 (book2.m4b) and Chaptered (chaptered.m4b). */
static void test_scan_fixture_books(void) {
	env_t e;
	env_init(&e, true);
	library_t *l = env_open(&e);
	if (l) {
		scan_result_t r = scan(l);
		CHECK(done(&r));
		CHECK(library_book_count(l) == 3);
		lib_book_t b[4];
		CHECK(library_books(l, 0, 4, b) == 3);
		CHECK(strcmp(b[0].title, "Book") == 0 && strcmp(b[0].key, "Audiobooks/Book/part1.m4a") == 0);
		CHECK(b[0].files == 2 && b[0].author[0] == '\0' && b[0].cover[0] == '\0');
		CHECK(strcmp(b[1].title, "Book 2") == 0 && strcmp(b[1].key, "Audiobooks/Book/book2.m4b") == 0 && b[1].files == 1);
		CHECK(strcmp(b[2].title, "Chaptered") == 0 && strcmp(b[2].key, "Audiobooks/Chaptered/chaptered.m4b") == 0);

		lib_track_query_t q = {.scope = LIB_TRACKS_BOOK, .id = b[0].album_id};
		lib_track_t t[4];
		CHECK(library_track_count(l, &q) == 2 && library_tracks(l, &q, 0, 4, t) == 2);
		CHECK(strcmp(t[0].title, "Part 1") == 0 && strcmp(t[1].title, "Part 2") == 0 && t[1].number == 2);
		CHECK(b[0].duration_ms == t[0].duration_ms + t[1].duration_ms && t[0].duration_ms > 0);
		char path[512], rel[512];
		path_in(&e, "Audiobooks/Book/part1.m4a", path, sizeof path);
		CHECK(strcmp(t[0].path, path) == 0);
		CHECK(library_rel(l, t[1].path, rel, sizeof rel) && strcmp(rel, "Audiobooks/Book/part2.mp3") == 0);
		char **paths;
		CHECK(library_track_paths(l, &q, &paths) == 2 && strcmp(paths[1], t[1].path) == 0);
		library_free_paths(paths, 2);

		lib_book_t one;
		CHECK(library_book_by_key(l, b[0].key, &one) && one.album_id == b[0].album_id && one.files == 2);
		CHECK(library_book_by_key(l, "Audiobooks/Book/book2.m4b", &one) && strcmp(one.title, "Book 2") == 0);
		CHECK(!library_book_by_key(l, "Audiobooks/Book/part2.mp3", &one)); /* not a first file */
		CHECK(!library_book_by_key(l, "Artist A/One/01.m4a", &one));		 /* not a book */
		CHECK(!library_book_by_key(l, "nothing", &one));

		CHECK(!library_rel(l, "/elsewhere/x.m4a", rel, sizeof rel));
		CHECK(!library_rel(l, e.root, rel, sizeof rel));
		CHECK(!library_rel(l, path, rel, 8)); /* does not fit */
		CHECK(strcmp(library_root(l), e.root) == 0);
	}
	library_close(l);
	env_free(&e);
}

/* A book takes its cover from its first book track's folder image. */
static void test_scan_book_covers(void) {
	env_t e;
	env_init(&e, true);
	char src[512], dst[512];
	path_in(&e, "Mojibake/cover.jpg", src, sizeof src);
	path_in(&e, "Audiobooks/Book/cover.jpg", dst, sizeof dst);
	CHECK(copy_file(src, dst));
	library_t *l = env_open(&e);
	if (l) {
		scan_result_t r = scan(l);
		CHECK(done(&r) && r.got_covers);
		lib_book_t b[4];
		CHECK(library_books(l, 0, 4, b) == 3);
		struct stat st;
		char want[17];
		CHECK(stat(dst, &st) == 0);
		key_hex(thumb_key("Audiobooks/Book/cover.jpg", 0, 0, st.st_mtime, st.st_size), want);
		uint32_t color = 0;
		CHECK(strcmp(b[0].cover, want) == 0 && has_thumbs(l, b[0].cover, &color) && color != 0);
		CHECK(strcmp(b[1].cover, want) == 0);
		lib_book_t one;
		CHECK(library_book_by_key(l, b[0].key, &one) && strcmp(one.cover, want) == 0);
		lib_album_t a;
		CHECK(find_album(l, "Mojibake", NULL, &a) && a.cover[0]);
	}
	library_close(l);
	env_free(&e);
}

static void make_dir(const env_t *e, const char *rel) {
	char path[512];
	path_in(e, rel, path, sizeof path);
	CHECK(mkdir(path, 0755) == 0);
}

/* Copies a fixture file to a new name under the library root. */
static void copy_fixture(const env_t *e, const char *from, const char *to) {
	char src[512], dst[512];
	snprintf(src, sizeof src, "%s/%s", FIXTURE_LIB, from);
	path_in(e, to, dst, sizeof dst);
	CHECK(copy_file(src, dst));
}

/* The tracks of the album with this title, in disc, number order. */
static size_t album_tracks(library_t *l, const char *title, const char *artist, lib_track_t *out, size_t cap) {
	lib_album_t a;
	if (!find_album(l, title, artist, &a))
		return 0;
	lib_track_query_t q = {.scope = LIB_TRACKS_ALBUM, .id = a.id};
	return library_tracks(l, &q, 0, cap, out);
}

static void test_scan_untagged_joins_folder_album(void) {
	env_t e;
	env_init(&e, false);
	/* X: three tagged tracks of album One, and an untagged file after them. */
	make_dir(&e, "X");
	copy_fixture(&e, "Artist A/One/01.m4a", "X/01 - a.m4a");
	copy_fixture(&e, "Artist A/One/02.m4a", "X/02 - b.m4a");
	copy_fixture(&e, "Artist A/One/02.m4a", "X/03 - c.m4a");
	copy_fixture(&e, "Mojibake/track5", "X/05 - zz");
	/* Y: the untagged file sorts before its tagged siblings (album Hits). */
	make_dir(&e, "Y");
	copy_fixture(&e, "Compilations/Hits/01.m4a", "Y/10 a.m4a");
	copy_fixture(&e, "Compilations/Hits/02.m4a", "Y/11 b.m4a");
	copy_fixture(&e, "Mojibake/track5", "Y/  7. first");
	/* Z: tagged tracks of two albums, so the untagged file keeps the folder's. */
	make_dir(&e, "Z");
	copy_fixture(&e, "Artist A/One/01.m4a", "Z/01.m4a");
	copy_fixture(&e, "Artist B/One/01.m4a", "Z/02.m4a");
	copy_fixture(&e, "Mojibake/track5", "Z/05 - zz");
	/* W: alone, then joined by a tagged file added later. */
	make_dir(&e, "W");
	copy_fixture(&e, "Mojibake/track5", "W/03 lone");
	library_t *l = env_open(&e);
	if (l) {
		scan_result_t r = scan(l);
		CHECK(done(&r) && r.end.files == 11);

		lib_track_t t[8];
		/* X: One by Artist A, with the untagged file as number 5. */
		lib_album_t a;
		CHECK(find_album(l, "One", "Artist A", &a) && a.tracks == 5); /* X's 4 and Z's first */
		CHECK(album_tracks(l, "One", "Artist A", t, 8) >= 4);
		size_t n = album_tracks(l, "One", "Artist A", t, 8);
		bool found = false;
		for (size_t i = 0; i < n; i++)
			if (strstr(t[i].path, "X/05 - zz")) {
				found = true;
				CHECK(t[i].number == 5 && strcmp(t[i].title, "05 - zz") == 0);
				CHECK(strcmp(t[i].artist, "Artist A") == 0); /* the artist it is filed under */
			}
		CHECK(found);
		/* The untagged file does not add an artist to the album. */
		CHECK(strcmp(a.artist, "Artist A") == 0);
		CHECK(!has_album(l, "X", NULL));

		/* Y: it was stored before its siblings; the folder's recheck moves it. */
		CHECK(find_album(l, "Hits", NULL, &a) && a.tracks == 3 && strcmp(a.artist, "Various Artists") == 0);
		n = album_tracks(l, "Hits", NULL, t, 8);
		CHECK(n == 3);
		found = false;
		for (size_t i = 0; i < n; i++)
			if (strstr(t[i].path, "Y/  7. first")) {
				found = true;
				CHECK(t[i].number == 7);
				CHECK(strcmp(t[i].artist, "Unknown artist") == 0);
			}
		CHECK(found);
		CHECK(!has_album(l, "Y", NULL));

		/* Z: two albums, so its own. */
		CHECK(find_album(l, "Z", "Unknown artist", &a) && a.tracks == 1);
		n = album_tracks(l, "Z", NULL, t, 8);
		CHECK(n == 1 && t[0].number == 0 && strstr(t[0].path, "Z/05 - zz"));
		CHECK(find_album(l, "One", "Artist B", &a) && a.tracks == 1);

		/* W: alone, its folder's. */
		CHECK(find_album(l, "W", "Unknown artist", &a) && a.tracks == 1);

		/* Nothing changes when scanned again. */
		r = scan(l);
		CHECK(done(&r) && r.end.added == 0 && r.end.updated == 0);
		CHECK(find_album(l, "W", NULL, &a));

		/* A tagged file joins W later: the untagged one, unchanged, follows it. */
		copy_fixture(&e, "Artist A/One/01.m4a", "W/01 tagged.m4a");
		r = scan(l);
		CHECK(done(&r) && r.end.added == 1 && r.end.updated == 0);
		CHECK(!has_album(l, "W", NULL));
		CHECK(find_album(l, "One", "Artist A", &a) && a.tracks == 7);
	}
	library_close(l);
	env_free(&e);
}

/* The kinds step 2c-ii added are indexed by the first scan (D8), labelled by
 * lib_format, and an all-DSD album reads "DSD64" (D14). */
static void test_scan_indexes_new_kinds(void) {
	env_t e;
	env_init(&e, false);
	make_dir(&e, "A");
	make_dir(&e, "D");
	char dst[512];
	path_in(&e, "A/01 alac.m4a", dst, sizeof dst);
	CHECK(copy_file("build/fixtures/alac_s24_96k.m4a", dst));
	path_in(&e, "D/01 one.dsf", dst, sizeof dst);
	CHECK(copy_file("build/fixtures/dsd64_1k.dsf", dst));
	path_in(&e, "D/02 two.dsf", dst, sizeof dst);
	CHECK(copy_file("build/fixtures/dsd64_1k.dsf", dst));
	library_t *l = env_open(&e);
	if (l) {
		scan_result_t r = scan(l);
		CHECK(done(&r) && r.end.files == 3 && r.end.added == 3);
		lib_track_t t[4];
		CHECK(album_tracks(l, "A", NULL, t, 4) == 1 && strcmp(t[0].format, "ALAC 24/96") == 0);
		lib_album_t a;
		CHECK(find_album(l, "D", NULL, &a) && a.tracks == 2 && strcmp(a.format, "DSD64") == 0);
		size_t n = album_tracks(l, "D", NULL, t, 4);
		CHECK(n == 2);
		for (size_t i = 0; i < n; i++)
			CHECK(strcmp(t[i].format, "DSD64") == 0);
	}
	library_close(l);
	env_free(&e);
}

/* A database made before untagged files joined their folder's album (3b-i,
 * version 3) holds such a file in its folder's own album, numbered 0, and
 * unchanged files are not re-read: the migration to 4 has them re-read, so
 * the next scan joins it to its tagged siblings' album with its number. */
static void test_scan_untagged_joins_after_v3_migration(void) {
	env_t e;
	env_init(&e, false);
	make_dir(&e, "X");
	copy_fixture(&e, "Artist A/One/01.m4a", "X/01 - a.m4a");
	copy_fixture(&e, "Artist A/One/02.m4a", "X/02 - b.m4a");
	copy_fixture(&e, "Mojibake/track5", "X/05 - zz");
	library_t *l = env_open(&e);
	if (l) {
		scan_result_t r = scan(l);
		CHECK(done(&r) && r.end.files == 3);
		library_close(l);
	}

	/* As 3b-i stored it: in album X by Unknown artist, number 0; then back to
	 * version 3 (no playlists table). */
	char identity[512];
	lib_album_identity("", "", "X", identity, sizeof identity);
	sqlite3 *db = NULL;
	sqlite3_stmt *s = NULL;
	CHECK(sqlite3_open(e.db, &db) == SQLITE_OK);
	CHECK(sqlite3_exec(db, "INSERT OR IGNORE INTO artists(name, name_key) VALUES('Unknown artist', 'unknown artist')",
					   NULL, NULL, NULL) == SQLITE_OK);
	CHECK(sqlite3_prepare_v2(db, "INSERT INTO albums(identity, title, title_key, tracks) VALUES(?1, 'X', 'x', 1)", -1,
							 &s, NULL) == SQLITE_OK);
	sqlite3_bind_text(s, 1, identity, -1, SQLITE_STATIC);
	CHECK(sqlite3_step(s) == SQLITE_DONE);
	sqlite3_finalize(s);
	CHECK(sqlite3_exec(
			  db,
			  "UPDATE tracks SET album_id = (SELECT id FROM albums WHERE title = 'X'),"
			  " artist_id = (SELECT id FROM artists WHERE name = 'Unknown artist'), number = 0"
			  " WHERE path = 'X/05 - zz';"
			  "UPDATE albums SET tracks = 2 WHERE title = 'One';" UNDO_12 UNDO_11
			  "DROP TRIGGER tracks_summary_insert; DROP TRIGGER tracks_summary_delete; DROP TRIGGER tracks_summary_update;"
			  " DROP TABLE genres; DROP TABLE track_marks;"
			  "DROP TABLE meta; DROP INDEX playlists_name_key; DROP TABLE playlists;"
			  " ALTER TABLE tracks DROP COLUMN rg_track_gain; ALTER TABLE tracks DROP COLUMN rg_track_peak;"
			  " ALTER TABLE tracks DROP COLUMN rg_album_gain; ALTER TABLE tracks DROP COLUMN rg_album_peak;"
			  " PRAGMA user_version = 3",
			  NULL, NULL, NULL) == SQLITE_OK);
	sqlite3_close(db);

	l = env_open(&e);
	if (l) {
		CHECK(has_album(l, "X", NULL));
		scan_result_t r = scan(l);
		CHECK(done(&r) && r.end.added == 0 && r.end.updated == 3); /* v5 re-reads every track */
		lib_album_t a;
		CHECK(find_album(l, "One", "Artist A", &a) && a.tracks == 3);
		lib_track_t t[8];
		size_t n = album_tracks(l, "One", "Artist A", t, 8);
		bool found = false;
		for (size_t i = 0; i < n; i++)
			if (strstr(t[i].path, "X/05 - zz")) {
				found = true;
				CHECK(t[i].number == 5);
			}
		CHECK(found);
		CHECK(!has_album(l, "X", NULL));
		/* Re-read once: the next scan finds it unchanged. */
		r = scan(l);
		CHECK(done(&r) && r.end.added == 0 && r.end.updated == 0);
		library_close(l);
	}
	env_free(&e);
}

/* A folder path far over 256 bytes: the untagged file stays in the folder's
 * one album, whichever way it is looked up. */
static void test_scan_untagged_long_folder(void) {
	env_t e;
	env_init(&e, false);
	char dir[400] = "", rel[512];
	for (int i = 0; i < 6; i++) {
		char part[64];
		snprintf(part, sizeof part, "%sd%d_%0*d", i ? "/" : "", i, 50, 0);
		strcat(dir, part);
		make_dir(&e, dir);
	}
	CHECK(strlen(dir) > 300);
	/* Two albums of tagged files, so the untagged one joins neither. */
	snprintf(rel, sizeof rel, "%s/01.m4a", dir);
	copy_fixture(&e, "Compilations/Hits/01.m4a", rel);
	snprintf(rel, sizeof rel, "%s/02.m4a", dir);
	copy_fixture(&e, "10cc/Greatest/01.m4a", rel);
	snprintf(rel, sizeof rel, "%s/05 - zz", dir);
	copy_fixture(&e, "Mojibake/track5", rel);
	library_t *l = env_open(&e);
	if (l) {
		scan_result_t r = scan(l);
		CHECK(done(&r) && r.end.files == 3);
		const char *name = strrchr(dir, '/') + 1;
		lib_album_t al[8];
		size_t n = library_albums(l, NULL, 0, 8, al), same = 0;
		for (size_t i = 0; i < n; i++)
			same += strcmp(al[i].title, name) == 0;
		CHECK(n == 3 && same == 1);
		CHECK(find_album(l, name, NULL, &al[0]) && al[0].tracks == 1);
		/* Its identity is the whole folder path, not a cut one. */
		sqlite3 *db = NULL;
		sqlite3_stmt *st = NULL;
		int64_t len = 0;
		if (sqlite3_open_v2(e.db, &db, SQLITE_OPEN_READONLY, NULL) == SQLITE_OK &&
			sqlite3_prepare_v2(db, "SELECT max(length(identity)) FROM albums WHERE title = ?1", -1, &st, NULL) ==
				SQLITE_OK) {
			sqlite3_bind_text(st, 1, name, -1, SQLITE_STATIC);
			if (sqlite3_step(st) == SQLITE_ROW)
				len = sqlite3_column_int64(st, 0);
		}
		sqlite3_finalize(st);
		sqlite3_close(db);
		CHECK(len > 300);
	}
	library_close(l);
	env_free(&e);
}

/* An album of books alone takes the first book track's embedded cover, else
 * its folder image. */
static void test_scan_book_embedded_cover(void) {
	env_t e;
	env_init(&e, true);
	make_dir(&e, "Audiobooks/Emb");
	copy_fixture(&e, "The Beatles/Abbey Road/01.flac", "Audiobooks/Emb/ch1.flac");
	copy_fixture(&e, "Mojibake/cover.jpg", "Audiobooks/Emb/cover.jpg");
	library_t *l = env_open(&e);
	if (l) {
		scan_result_t r = scan(l);
		CHECK(done(&r));
		char path[512], want[17];
		media_tags_t t;
		struct stat st;
		char err[128];
		path_in(&e, "Audiobooks/Emb/ch1.flac", path, sizeof path);
		CHECK(tags_read(path, &t, err, sizeof err) && t.cover_length > 0 && stat(path, &st) == 0);
		key_hex(thumb_key("Audiobooks/Emb/ch1.flac", t.cover_offset, t.cover_length, st.st_mtime, st.st_size), want);
		lib_book_t one;
		CHECK(library_book_by_key(l, "Audiobooks/Emb/ch1.flac", &one));
		CHECK(strcmp(one.title, "Abbey Road") == 0 && strcmp(one.cover, want) == 0);
		CHECK(has_thumbs(l, one.cover, NULL));
	}
	library_close(l);
	env_free(&e);
}

/* An MP3 at rel (root-relative) of the album Mixed, by Various, with this title and track number and, unless NULL, the
 * image as its embedded cover. */
static void make_mp3(const env_t *e, const char *rel, const char *title, int number, const uint8_t *image, size_t len) {
	char path[512], num[8];
	path_in(e, rel, path, sizeof path);
	snprintf(num, sizeof num, "%d", number);
	const struct {
		const char *id, *text;
	} tags[] = {{"TIT2", title}, {"TPE1", "Various"}, {"TALB", "Mixed"}, {"TRCK", num}};
	size_t cap = len + 512, n = 10;
	uint8_t *b = calloc(1, cap);
	CHECK(b != NULL);
	if (!b)
		return;
	for (size_t i = 0; i < sizeof tags / sizeof *tags; i++) {
		size_t tl = strlen(tags[i].text) + 1; /* the encoding's byte (0: Latin-1), then the text */
		memcpy(b + n, tags[i].id, 4);
		b[n + 7] = (uint8_t)tl;
		memcpy(b + n + 11, tags[i].text, tl - 1);
		n += 10 + tl;
	}
	if (image) {
		static const char head[] = "\0image/jpeg\0\3"; /* and the empty description's NUL, the literal's own */
		size_t fl = sizeof head + len;
		memcpy(b + n, "APIC", 4);
		for (int i = 0; i < 4; i++)
			b[n + 4 + i] = (uint8_t)(fl >> (24 - 8 * i));
		memcpy(b + n + 10, head, sizeof head);
		memcpy(b + n + 10 + sizeof head, image, len);
		n += 10 + fl;
	}
	memcpy(b, "ID3\3\0\0", 6);
	for (int i = 0; i < 4; i++)
		b[6 + i] = (uint8_t)((n - 10) >> (21 - 7 * i) & 0x7f);
	FILE *in = fopen("build/fixtures/tone.mp3", "rb"), *out = fopen(path, "wb");
	CHECK(in && out);
	if (in && out) {
		uint8_t buf[4096];
		size_t got;
		CHECK(fwrite(b, 1, n, out) == n && fseek(in, 20, SEEK_SET) == 0); /* past the fixture's own empty tag */
		while ((got = fread(buf, 1, sizeof buf, in)) > 0)
			CHECK(fwrite(buf, 1, got, out) == got);
	}
	if (in)
		fclose(in);
	if (out)
		CHECK(fclose(out) == 0);
	free(b);
}

/* The file at path, malloc'd; *len gets its size. */
static uint8_t *whole_file(const char *path, size_t *len) {
	struct stat st;
	FILE *f = fopen(path, "rb");
	*len = !f || fstat(fileno(f), &st) != 0 ? 0 : (size_t)st.st_size;
	uint8_t *b = *len ? malloc(*len) : NULL;
	CHECK(b && fread(b, 1, *len, f) == *len);
	if (f)
		fclose(f);
	return b;
}

/* An album whose songs have covers of their own: each song shows its image, one without shows the album's, one that
 * cannot be decoded too; all of it follows the files as they change. */
static void test_scan_song_covers(void) {
	env_t e;
	env_init(&e, false);
	make_dir(&e, "M");
	size_t main_len, other_len;
	uint8_t *main_art = whole_file(FIXTURE_LIB "/Mojibake/cover.jpg", &main_len);
	uint8_t *other = whole_file("build/fixtures/covers/solid.jpg", &other_len);
	CHECK(main_len != other_len);
	size_t bad_len;
	uint8_t *bad = whole_file(FIXTURE_LIB "/Untagged/folder.jpg", &bad_len);
	make_mp3(&e, "M/a.mp3", "A", 1, main_art, main_len);
	make_mp3(&e, "M/b.mp3", "B", 2, other, other_len);
	make_mp3(&e, "M/c.mp3", "C", 3, main_art, main_len);
	make_mp3(&e, "M/d.mp3", "D", 4, NULL, 0);
	make_mp3(&e, "M/e.mp3", "E", 5, other, other_len);
	make_mp3(&e, "M/f.mp3", "F", 6, bad, bad_len);
	library_t *l = env_open(&e);
	if (l) {
		scan_result_t r = scan(l);
		CHECK(done(&r) && r.got_covers && r.covers.files == 1 && r.covers.added == 2 && r.covers.failed == 1);
		lib_album_t al;
		lib_track_t t[8], one;
		uint32_t color = 0;
		CHECK(find_album(l, "Mixed", NULL, &al) && album_tracks(l, "Mixed", NULL, t, 8) == 6);
		CHECK(al.cover[0] && strcmp(t[0].cover, al.cover) == 0 && t[0].color == al.color);
		CHECK(t[1].cover[0] && strcmp(t[1].cover, al.cover) != 0); /* its own */
		CHECK(has_thumbs(l, t[1].cover, &color) && color == t[1].color && color != al.color);
		CHECK(strcmp(t[2].cover, al.cover) == 0);
		CHECK(strcmp(t[3].cover, al.cover) == 0); /* none embedded */
		CHECK(strcmp(t[4].cover, t[1].cover) == 0); /* the same image: made once */
		CHECK(strcmp(t[5].cover, al.cover) == 0 && t[5].color == al.color); /* refused */
		CHECK(library_track_by_path(l, t[1].path, &one) && strcmp(one.cover, t[1].cover) == 0);
		CHECK(count_files(library_covers_dir(l), ".r1c") == 2);

		/* Nothing changed: nothing made, and the refused one is not tried again. */
		r = scan(l);
		CHECK(done(&r) && r.got_covers && r.covers.added == 0 && r.covers.failed == 0);
		CHECK(count_files(library_covers_dir(l), ".r1c") == 2);

		/* Refused before covers of its kind could be read: tried once more. */
		sqlite3 *db = NULL;
		CHECK(sqlite3_open(e.db, &db) == SQLITE_OK);
		CHECK(sqlite3_exec(db, "UPDATE meta SET value = 0 WHERE name = 'cover_gen'", NULL, NULL, NULL) == SQLITE_OK);
		sqlite3_close(db);
		r = scan(l);
		CHECK(done(&r) && r.covers.added == 0 && r.covers.failed == 1);
		r = scan(l);
		CHECK(done(&r) && r.covers.failed == 0);

		/* Its file gone (as an older koto leaves it): made again. */
		char path[512];
		thumb_path(path, sizeof path, library_covers_dir(l), strtoull(t[1].cover, NULL, 16));
		CHECK(unlink(path) == 0);
		r = scan(l);
		CHECK(done(&r) && r.covers.added == 1 && has_thumbs(l, t[1].cover, &color));

		/* The songs with the album's image go: another becomes the album's, and no song has one of its own. */
		char p[512];
		const char *gone[] = {"M/a.mp3", "M/c.mp3", "M/f.mp3"};
		for (int i = 0; i < 3; i++) {
			path_in(&e, gone[i], p, sizeof p);
			CHECK(unlink(p) == 0);
		}
		r = scan(l);
		CHECK(done(&r) && r.got_covers && find_album(l, "Mixed", NULL, &al));
		CHECK(album_tracks(l, "Mixed", NULL, t, 8) == 3);
		for (int i = 0; i < 3; i++)
			CHECK(al.cover[0] && strcmp(t[i].cover, al.cover) == 0 && t[i].color == al.color);
		CHECK(count_files(library_covers_dir(l), ".r1c") == 1);
	}
	library_close(l);
	free(main_art);
	free(other);
	free(bad);
	env_free(&e);
}

/* The key of the image file at rel. */
static void image_key(const env_t *e, const char *rel, char want[17]) {
	char path[512];
	struct stat st;
	path_in(e, rel, path, sizeof path);
	want[0] = '\0';
	CHECK(stat(path, &st) == 0);
	key_hex(thumb_key(rel, 0, 0, st.st_mtime, st.st_size), want);
}

/* A folder's cover, folder or front image is the cover of the album and of all its songs, whatever they embed. One of
 * another name is used only when nothing is embedded. One refused leaves the embedded ones, and is not tried again. */
static void test_scan_folder_image_first(void) {
	env_t e;
	env_init(&e, false);
	make_dir(&e, "M");
	size_t one_len, two_len;
	uint8_t *one = whole_file(FIXTURE_LIB "/Mojibake/cover.jpg", &one_len);
	uint8_t *two = whole_file("build/fixtures/covers/solid.jpg", &two_len);
	make_mp3(&e, "M/a.mp3", "A", 1, one, one_len);
	make_mp3(&e, "M/b.mp3", "B", 2, one, one_len);
	char art[512], p[512], want[17];
	path_in(&e, "M/Cover.JPG", art, sizeof art);
	CHECK(copy_file("build/fixtures/covers/gray600.jpg", art));
	library_t *l = env_open(&e);
	if (l) {
		lib_album_t al;
		lib_track_t t[8];
		scan_result_t r = scan(l);
		CHECK(done(&r) && r.covers.added == 1 && r.covers.failed == 0);
		image_key(&e, "M/Cover.JPG", want);
		CHECK(find_album(l, "Mixed", NULL, &al) && strcmp(al.cover, want) == 0);
		CHECK(album_tracks(l, "Mixed", NULL, t, 8) == 2);
		CHECK(strcmp(t[0].cover, want) == 0 && strcmp(t[1].cover, want) == 0);
		CHECK(count_files(library_covers_dir(l), ".r1c") == 1);
		r = scan(l);
		CHECK(done(&r) && r.covers.added == 0);

		/* Another song, with another image: it shows the folder's too. */
		make_mp3(&e, "M/c.mp3", "C", 3, two, two_len);
		r = scan(l);
		CHECK(done(&r) && r.covers.added == 0 && album_tracks(l, "Mixed", NULL, t, 8) == 3);
		for (int i = 0; i < 3; i++)
			CHECK(strcmp(t[i].cover, want) == 0);
		CHECK(count_files(library_covers_dir(l), ".r1c") == 1);

		/* Under another name it is no cover, the only image or not: each song has its own. */
		path_in(&e, "M/scan 1.JPG", p, sizeof p);
		CHECK(rename(art, p) == 0);
		r = scan(l);
		CHECK(done(&r) && r.covers.added == 2 && find_album(l, "Mixed", NULL, &al) && strcmp(al.cover, want) != 0);
		CHECK(album_tracks(l, "Mixed", NULL, t, 8) == 3);
		CHECK(strcmp(t[0].cover, al.cover) == 0 && strcmp(t[1].cover, al.cover) == 0);
		CHECK(t[2].cover[0] && strcmp(t[2].cover, al.cover) != 0);
		CHECK(count_files(library_covers_dir(l), ".r1c") == 2);
		CHECK(unlink(p) == 0);

		/* The folder's is the same file as one song's (the unreleased songs): every song shows it, none its own. */
		path_in(&e, "M/cover.jpg", p, sizeof p);
		CHECK(copy_file("build/fixtures/covers/solid.jpg", p));
		r = scan(l);
		image_key(&e, "M/cover.jpg", want);
		CHECK(done(&r) && find_album(l, "Mixed", NULL, &al) && strcmp(al.cover, want) == 0);
		CHECK(album_tracks(l, "Mixed", NULL, t, 8) == 3);
		for (int i = 0; i < 3; i++)
			CHECK(strcmp(t[i].cover, want) == 0);
		CHECK(count_files(library_covers_dir(l), ".r1c") == 1);

		/* It cannot be shown: each song has its own again. */
		CHECK(copy_file(FIXTURE_LIB "/Untagged/folder.jpg", p));
		r = scan(l);
		CHECK(done(&r) && r.covers.failed == 1 && r.covers.added == 2);
		CHECK(album_tracks(l, "Mixed", NULL, t, 8) == 3 && t[0].cover[0] && t[2].cover[0]);
		CHECK(strcmp(t[0].cover, t[2].cover) != 0);
		CHECK(copy_file("build/fixtures/covers/solid.jpg", p));
		r = scan(l);
		image_key(&e, "M/cover.jpg", want);
		CHECK(done(&r) && album_tracks(l, "Mixed", NULL, t, 8) == 3 && strcmp(t[0].cover, want) == 0);

		/* One image throughout again. */
		path_in(&e, "M/c.mp3", p, sizeof p);
		CHECK(unlink(p) == 0);
		r = scan(l);
		CHECK(done(&r) && album_tracks(l, "Mixed", NULL, t, 8) == 2);
		CHECK(strcmp(t[0].cover, want) == 0 && strcmp(t[1].cover, want) == 0);
		CHECK(count_files(library_covers_dir(l), ".r1c") == 1);

		/* The folder's image cannot be shown: the embedded one, tried once. */
		path_in(&e, "M/cover.jpg", p, sizeof p);
		CHECK(copy_file(FIXTURE_LIB "/Untagged/folder.jpg", p));
		struct timespec old[2] = {{.tv_sec = 1000000000}, {.tv_sec = 1000000000}}; /* not the one refused above */
		CHECK(utimensat(AT_FDCWD, p, old, 0) == 0);
		r = scan(l);
		CHECK(done(&r) && r.covers.failed == 1 && find_album(l, "Mixed", NULL, &al));
		CHECK(cover_state(&e, "Mixed", NULL) == 1 && has_thumbs(l, al.cover, NULL));
		CHECK(album_tracks(l, "Mixed", NULL, t, 8) == 2 && strcmp(t[0].cover, al.cover) == 0);
		r = scan(l);
		CHECK(done(&r) && r.covers.failed == 0 && r.covers.added == 0 && cover_state(&e, "Mixed", NULL) == 1);

		/* Several images of other names: which is the cover is not known. */
		CHECK(unlink(p) == 0);
		path_in(&e, "M/back.jpg", p, sizeof p);
		CHECK(copy_file("build/fixtures/covers/c600.jpg", p));
		path_in(&e, "M/inside.png", p, sizeof p);
		CHECK(copy_file("build/fixtures/covers/c600.jpg", p));
		char before[17];
		snprintf(before, sizeof before, "%s", al.cover);
		r = scan(l);
		CHECK(done(&r) && find_album(l, "Mixed", NULL, &al) && strcmp(al.cover, before) == 0);

		/* The only image, of any name, where nothing is embedded. */
		CHECK(unlink(p) == 0);
		make_mp3(&e, "M/a.mp3", "A", 1, NULL, 0);
		make_mp3(&e, "M/b.mp3", "B", 2, NULL, 0);
		r = scan(l);
		image_key(&e, "M/back.jpg", want);
		CHECK(done(&r) && find_album(l, "Mixed", NULL, &al) && strcmp(al.cover, want) == 0);
	}
	library_close(l);
	free(one);
	free(two);
	env_free(&e);
}

/* The album keeps the embedded cover it has while its folder's image cannot be had: refused, refused once more, not
 * read, or not written. */
static void test_scan_folder_image_falls_back(void) {
	env_t e;
	env_init(&e, false);
	make_dir(&e, "M");
	size_t len;
	uint8_t *art = whole_file("build/fixtures/covers/solid.jpg", &len);
	make_mp3(&e, "M/a.mp3", "A", 1, art, len);
	char p[512], embedded[17], want[17];
	path_in(&e, "M/cover.jpg", p, sizeof p);
	library_t *l = env_open(&e);
	if (l) {
		lib_album_t al;
		scan_result_t r = scan(l);
		CHECK(done(&r) && r.covers.added == 1 && find_album(l, "Mixed", NULL, &al));
		snprintf(embedded, sizeof embedded, "%s", al.cover);
#define KEPT() \
	(cover_state(&e, "Mixed", NULL) == 1 && find_album(l, "Mixed", NULL, &al) && strcmp(al.cover, embedded) == 0 && \
	 has_thumbs(l, embedded, NULL))
		CHECK(KEPT());

		CHECK(copy_file(FIXTURE_LIB "/Untagged/folder.jpg", p));
		r = scan(l);
		CHECK(done(&r) && r.covers.failed == 1 && r.covers.added == 0);
		CHECK(KEPT());
		sqlite3 *db = NULL;
		CHECK(sqlite3_open(e.db, &db) == SQLITE_OK);
		CHECK(sqlite3_exec(db, "UPDATE meta SET value = 0 WHERE name = 'cover_gen'", NULL, NULL, NULL) == SQLITE_OK);
		sqlite3_close(db);
		r = scan(l);
		CHECK(done(&r) && r.covers.failed == 1 && r.covers.added == 0);
		CHECK(KEPT());

		CHECK(unlink(p) == 0 && copy_file("build/fixtures/covers/gray600.jpg", p));
		if (geteuid() != 0) {
			CHECK(chmod(p, 0) == 0);
			for (int i = 0; i < 2; i++) {
				r = scan(l);
				CHECK(done(&r) && r.covers.added == 0);
				CHECK(KEPT());
			}
			CHECK(chmod(p, 0644) == 0);
			CHECK(chmod(library_covers_dir(l), 0555) == 0);
			r = scan(l);
			CHECK(done(&r) && r.covers.added == 0);
			CHECK(KEPT());
			CHECK(chmod(library_covers_dir(l), 0755) == 0);
		}
#undef KEPT
		r = scan(l);
		image_key(&e, "M/cover.jpg", want);
		CHECK(done(&r) && r.covers.added == 1 && find_album(l, "Mixed", NULL, &al) && strcmp(al.cover, want) == 0);
		CHECK(count_files(library_covers_dir(l), ".r1c") == 1);
	}
	library_close(l);
	free(art);
	env_free(&e);
}

/* An image in a folder of several albums is not taken for the cover of those with embedded ones. */
static void test_scan_folder_image_shared(void) {
	env_t e;
	env_init(&e, false);
	make_dir(&e, "M");
	size_t len;
	uint8_t *art = whole_file(FIXTURE_LIB "/Mojibake/cover.jpg", &len);
	make_mp3(&e, "M/a.mp3", "A", 1, art, len);
	copy_fixture(&e, "Artist B/One/01.m4a", "M/other.m4a"); /* another album, with no cover of its own */
	char p[512], want[17];
	path_in(&e, "M/cover.jpg", p, sizeof p);
	CHECK(copy_file("build/fixtures/covers/solid.jpg", p));
	library_t *l = env_open(&e);
	if (l) {
		lib_album_t al;
		scan_result_t r = scan(l);
		image_key(&e, "M/cover.jpg", want);
		CHECK(done(&r) && find_album(l, "Mixed", NULL, &al) && al.cover[0] && strcmp(al.cover, want) != 0);
		CHECK(find_album(l, "One", "Artist B", &al) && strcmp(al.cover, want) == 0);
	}
	library_close(l);
	free(art);
	env_free(&e);
}

/* A library without the songs' covers (another koto made it, and the card has no room for the table) still opens and
 * reads: here an index of that name stands in the way of the table, so it cannot be made. */
static void test_scan_song_covers_older_library(void) {
	env_t e;
	env_init(&e, true);
	library_t *l = env_open(&e);
	if (l) {
		scan_result_t r = scan(l);
		CHECK(done(&r));
	}
	library_close(l);
	sqlite3 *db = NULL;
	CHECK(sqlite3_open(e.db, &db) == SQLITE_OK);
	CHECK(sqlite3_exec(db, "DROP TABLE song_covers", NULL, NULL, NULL) == SQLITE_OK);
	sqlite3_close(db);
	l = env_open(&e); /* made again, the library kept */
	if (l) {
		CHECK(albums_with_cover(l) == 3);
		scan_result_t r = scan(l);
		CHECK(done(&r) && r.end.added == 0 && r.covers.added == 0);
	}
	library_close(l);
	CHECK(sqlite3_open(e.db, &db) == SQLITE_OK);
	CHECK(sqlite3_exec(db, "DROP TABLE song_covers; CREATE INDEX song_covers ON tracks(size)", NULL, NULL, NULL) == SQLITE_OK);
	sqlite3_close(db);
	l = env_open(&e);
	CHECK(l != NULL);
	if (l) {
		lib_album_t a;
		lib_track_t t[8];
		CHECK(albums_with_cover(l) == 3 && find_album(l, "One", "Artist A", &a));
		CHECK(album_tracks(l, "One", "Artist A", t, 8) > 0 && strcmp(t[0].cover, a.cover) == 0);
		scan_result_t r = scan(l);
		CHECK(done(&r) && r.got_covers);
	}
	library_close(l);
	env_free(&e);
}

static void test_scan_covers_skip_unchanged(void) {
	env_t e;
	env_init(&e, true);
	library_t *l = env_open(&e);
	if (l) {
		scan_result_t r = scan(l);
		CHECK(done(&r) && r.got_covers && r.covers.added == 3);
		lib_album_t before, after;
		CHECK(find_album(l, "One", "Artist A", &before));
		r = scan(l);
		CHECK(done(&r) && r.got_covers);
		CHECK(r.covers.files == 11 && r.covers.added == 0);
		CHECK(find_album(l, "One", "Artist A", &after) && strcmp(after.cover, before.cover) == 0);
		CHECK(albums_with_cover(l) == 3);
	}
	library_close(l);
	env_free(&e);
}

static void test_scan_covers_reuse_files_after_rebuild(void) {
	env_t e;
	env_init(&e, true);
	library_t *l = env_open(&e);
	lib_album_t before, after;
	if (l) {
		scan_result_t r = scan(l);
		CHECK(done(&r) && r.got_covers && r.covers.added == 3);
		CHECK(find_album(l, "One", "Artist A", &before));
	}
	library_close(l);
	static const char *const suffixes[] = {"", "-wal", "-shm"};
	for (int i = 0; i < 3; i++) {
		char p[160];
		snprintf(p, sizeof p, "%s%s", e.db, suffixes[i]);
		unlink(p);
	}
	CHECK(access(e.db, F_OK) != 0);
	l = env_open(&e);
	if (l) {
		scan_result_t r = scan(l);
		CHECK(done(&r) && r.end.added == 15 && r.got_covers);
		CHECK(r.covers.added == 0 && r.covers.failed == 1);
		CHECK(find_album(l, "One", "Artist A", &after) && strcmp(after.cover, before.cover) == 0);
		CHECK(after.color == before.color);
		CHECK(albums_with_cover(l) == 3);
	}
	library_close(l);
	env_free(&e);
}

static void test_scan_covers_failed_not_retried(void) {
	env_t e;
	env_init(&e, true);
	library_t *l = env_open(&e);
	if (l) {
		scan_result_t r = scan(l);
		CHECK(done(&r) && r.got_covers && r.covers.failed == 1);
		CHECK(cover_state(&e, "Untagged", NULL) == 3);
		r = scan(l);
		CHECK(done(&r) && r.got_covers && r.covers.failed == 0 && r.covers.added == 0);
		CHECK(cover_state(&e, "Untagged", NULL) == 3);
	}
	library_close(l);
	env_free(&e);
}

/* A cover refused under a version-9 database gets one more try: it is still
 * refused here, and then left alone. */
static void test_scan_covers_failed_retried_once_after_migration(void) {
	env_t e;
	env_init(&e, true);
	library_t *l = env_open(&e);
	if (l) {
		scan_result_t r = scan(l);
		CHECK(done(&r) && r.got_covers && r.covers.failed == 1);
		library_close(l);
		sqlite3 *db = NULL;
		CHECK(sqlite3_open(e.db, &db) == SQLITE_OK);
		CHECK(sqlite3_exec(db, UNDO_12 UNDO_11 "PRAGMA user_version = 9", NULL, NULL, NULL) == SQLITE_OK);
		sqlite3_close(db);
		l = env_open(&e);
	}
	if (l) {
		CHECK(cover_state(&e, "Untagged", NULL) == 0); /* migrated, not built again */
		scan_result_t r = scan(l);
		CHECK(done(&r) && r.got_covers && r.covers.failed == 1);
		CHECK(cover_state(&e, "Untagged", NULL) == 3);
		r = scan(l);
		CHECK(done(&r) && r.got_covers && r.covers.failed == 0);
		CHECK(cover_state(&e, "Untagged", NULL) == 3);
	}
	library_close(l);
	env_free(&e);
}

/* A file under the covers directory. */
static void covers_file(library_t *l, const char *name, char *out, size_t cap) {
	snprintf(out, cap, "%s/%s", library_covers_dir(l), name);
}

static void test_scan_covers_removes_orphans(void) {
	env_t e;
	env_init(&e, true);
	library_t *l = env_open(&e);
	if (l) {
		scan_result_t r = scan(l);
		CHECK(done(&r) && r.got_covers);
		lib_album_t one, abbey;
		CHECK(find_album(l, "One", "Artist A", &one) && find_album(l, "Abbey Road", NULL, &abbey));
		char stray[512], tmp[512], other[512], path[512];
		covers_file(l, "0123456789abcdef.r1c", stray, sizeof stray);
		covers_file(l, "0123456789abcdef.r1c.tmp", tmp, sizeof tmp);
		covers_file(l, "notes.txt", other, sizeof other);
		CHECK(copy_file("build/fixtures/lib/Mojibake/notes.txt", stray));
		CHECK(copy_file("build/fixtures/lib/Mojibake/notes.txt", tmp));
		CHECK(copy_file("build/fixtures/lib/Mojibake/notes.txt", other));
		/* Abbey Road goes: its thumbnails are orphans too. */
		path_in(&e, "The Beatles/Abbey Road/01.flac", path, sizeof path);
		CHECK(unlink(path) == 0);
		r = scan(l);
		CHECK(done(&r) && r.end.removed == 1 && r.got_covers);
		CHECK(access(stray, F_OK) != 0);
		CHECK(access(tmp, F_OK) != 0);
		CHECK(access(other, F_OK) == 0); /* not a thumbnail */
		uint32_t color;
		CHECK(!has_thumbs(l, abbey.cover, &color));
		CHECK(has_thumbs(l, one.cover, &color));
		CHECK(count_files(library_covers_dir(l), ".r1c") == 2);
	}
	library_close(l);
	env_free(&e);
}

/* The file changed after its tags were read: the cover the index points at
 * runs past its end. The bytes read short, and the album gets no cover. */
/* Thumbnails deleted from the card (the covers folder cleared, or one
 * cover's file lost) are made again at the next scan, though the source is
 * unchanged. */
static void test_scan_covers_remade_when_files_missing(void) {
	env_t e;
	env_init(&e, true);
	library_t *l = env_open(&e);
	if (l) {
		scan_result_t r = scan(l);
		CHECK(done(&r) && r.got_covers && r.covers.added == 3);
		lib_album_t a;
		CHECK(find_album(l, "One", "Artist A", &a) && a.cover[0]);
		char name[64], path[512];
		snprintf(name, sizeof name, "%s.r1c", a.cover);
		covers_file(l, name, path, sizeof path);
		CHECK(unlink(path) == 0);
		r = scan(l);
		CHECK(done(&r) && r.got_covers && r.covers.added == 1);
		uint32_t color = 0;
		CHECK(has_thumbs(l, a.cover, &color) && color == a.color);

		/* The whole folder emptied. */
		DIR *d = opendir(library_covers_dir(l));
		struct dirent *de;
		while (d && (de = readdir(d))) {
			if (de->d_name[0] == '.')
				continue;
			covers_file(l, de->d_name, path, sizeof path);
			CHECK(unlink(path) == 0);
		}
		if (d)
			closedir(d);
		r = scan(l);
		CHECK(done(&r) && r.got_covers && r.covers.added == 3);
		CHECK(count_files(library_covers_dir(l), ".r1c") == 3);
		r = scan(l);
		CHECK(done(&r) && r.got_covers && r.covers.added == 0);
	}
	library_close(l);
	env_free(&e);
}

/* Turns every .r1c in the covers directory back into the four .r1t files a
 * library had before covers were packed (the pictures as stored). */
static void to_old_sets(library_t *l) {
	const char *dir = library_covers_dir(l);
	DIR *d = opendir(dir);
	struct dirent *de;
	static uint16_t px[400 * 400];
	while (d && (de = readdir(d))) {
		size_t nl = strlen(de->d_name);
		if (nl != 20 || strcmp(de->d_name + 16, ".r1c") != 0)
			continue;
		uint64_t key = strtoull(de->d_name, NULL, 16);
		char r1c[512], old[512];
		thumb_path(r1c, sizeof r1c, dir, key);
		for (int k = 0; k < THUMB_SIZES; k++) {
			thumb_t t = {thumb_sizes[k], 0, px};
			CHECK(thumb_read(r1c, t.size, px, &t.color));
			thumb_old_path(old, sizeof old, dir, key, t.size);
			CHECK(thumb_old_write(old, &t));
		}
		CHECK(unlink(r1c) == 0);
	}
	if (d)
		closedir(d);
}

/* A library from before covers were packed: its sets are converted, not made
 * again from their sources (Mojibake's cover.jpg is zeros now, with its old
 * size and mtime, so the key holds but a decode would fail). */
static void test_scan_covers_convert_old_sets(void) {
	env_t e;
	env_init(&e, true);
	library_t *l = env_open(&e);
	if (l) {
		scan_result_t r = scan(l);
		CHECK(done(&r) && r.got_covers && r.covers.added == 3);
		lib_album_t before, after;
		CHECK(find_album(l, "Mojibake", NULL, &before) && before.cover[0]);
		to_old_sets(l);
		CHECK(count_files(library_covers_dir(l), ".r1c") == 0);
		CHECK(count_files(library_covers_dir(l), ".r1t") == 3 * THUMB_SIZES);
		char path[512];
		struct stat st;
		path_in(&e, "Mojibake/cover.jpg", path, sizeof path);
		CHECK(stat(path, &st) == 0);
		uint8_t *zeros = calloc(1, (size_t)st.st_size);
		FILE *f = fopen(path, "wb");
		CHECK(zeros && f && fwrite(zeros, 1, (size_t)st.st_size, f) == (size_t)st.st_size);
		if (f)
			fclose(f);
		free(zeros);
		const struct timespec times[2] = {st.st_atim, st.st_mtim};
		CHECK(utimensat(AT_FDCWD, path, times, 0) == 0);

		r = scan(l);
		CHECK(done(&r) && r.got_covers);
		CHECK(r.covers.added == 3 && r.covers.failed == 0);
		CHECK(count_files(library_covers_dir(l), ".r1c") == 3);
		CHECK(count_files(library_covers_dir(l), ".r1t") == 0);
		CHECK(cover_state(&e, "Mojibake", NULL) == 1);
		uint32_t color = 0;
		CHECK(find_album(l, "Mojibake", NULL, &after) && strcmp(after.cover, before.cover) == 0);
		CHECK(after.color == before.color && has_thumbs(l, after.cover, &color) && color == before.color);
	}
	library_close(l);
	env_free(&e);
}

/* A key with both its .r1c and old files (a crash between a conversion's
 * rename and its deletes), and old files of a key no album uses: the .r1c
 * stands, nothing is made, and the .r1t go at the pass's end. */
static void test_scan_covers_both_formats(void) {
	env_t e;
	env_init(&e, true);
	library_t *l = env_open(&e);
	if (l) {
		scan_result_t r = scan(l);
		CHECK(done(&r) && r.got_covers && r.covers.added == 3);
		lib_album_t a;
		CHECK(find_album(l, "One", "Artist A", &a) && a.cover[0]);
		static uint16_t px[400 * 400];
		const uint64_t keys[2] = {strtoull(a.cover, NULL, 16), 0xaa};
		for (int i = 0; i < 2; i++)
			for (int k = 0; k < THUMB_SIZES; k++) {
				char old[512];
				thumb_t t = {thumb_sizes[k], 0x010203, px};
				thumb_old_path(old, sizeof old, library_covers_dir(l), keys[i], t.size);
				CHECK(thumb_old_write(old, &t));
			}
		r = scan(l);
		CHECK(done(&r) && r.got_covers && r.covers.added == 0);
		CHECK(count_files(library_covers_dir(l), ".r1c") == 3);
		CHECK(count_files(library_covers_dir(l), ".r1t") == 0);
		uint32_t color = 0;
		CHECK(has_thumbs(l, a.cover, &color) && color == a.color);
	}
	library_close(l);
	env_free(&e);
}

/* The card takes no more during a conversion: the pass stops as for any
 * write it cannot make, every old file stays, and every album keeps its
 * cover and colour (the loader still shows the old files). */
static void test_scan_covers_convert_write_fails(void) {
	if (getuid() == 0)
		return; /* (root writes to a read-only directory) */
	env_t e;
	env_init(&e, true);
	library_t *l = env_open(&e);
	if (l) {
		scan_result_t r = scan(l);
		CHECK(done(&r) && r.got_covers && r.covers.added == 3);
		to_old_sets(l);
		CHECK(chmod(library_covers_dir(l), 0555) == 0);
		r = scan(l);
		CHECK(done(&r) && r.got_covers);
		CHECK(r.covers.added == 0 && r.covers.failed == 0);
		CHECK(count_files(library_covers_dir(l), ".r1t") == 3 * THUMB_SIZES);
		CHECK(count_files(library_covers_dir(l), ".r1c") == 0);
		CHECK(albums_with_cover(l) == 3);
		static const char *const titles[] = {"One", "Abbey Road", "Mojibake"};
		for (int i = 0; i < 3; i++) {
			lib_album_t a;
			CHECK(find_album(l, titles[i], i == 0 ? "Artist A" : NULL, &a) && a.cover[0] && a.color != 0);
			CHECK(cover_state(&e, titles[i], i == 0 ? "Artist A" : NULL) == 1);
		}
		CHECK(chmod(library_covers_dir(l), 0755) == 0);
		r = scan(l);
		CHECK(done(&r) && r.got_covers && r.covers.added == 3);
		CHECK(count_files(library_covers_dir(l), ".r1t") == 0);
	}
	library_close(l);
	env_free(&e);
}

static void test_scan_covers_short_read_fails(void) {
	env_t e;
	env_init(&e, false);
	char dir[128], path[192];
	path_in(&e, "Cut", dir, sizeof dir);
	CHECK(mkdir(dir, 0755) == 0);
	snprintf(path, sizeof path, "%s/01.wav", dir);
	make_wav(path);
	struct stat st;
	CHECK(stat(path, &st) == 0 && st.st_size == 48);
	library_t *l = env_open(&e);
	library_writer_t *w = l ? library_writer_open(l) : NULL;
	CHECK(w != NULL);
	if (w) {
		/* Stored with the file's mtime and size: the scan does not read it again. */
		media_tags_t t;
		memset(&t, 0, sizeof t);
		t.gain = media_gain_unknown();
		strcpy(t.title, "01");
		strcpy(t.album, "Cut");
		strcpy(t.codec, "WAV");
		t.bits = 16;
		t.rate = 44100;
		t.channels = 2;
		t.cover_offset = 44;
		t.cover_length = 4096;
		CHECK(library_writer_put(w, "Cut/01.wav", st.st_mtime, st.st_size, &t, 1));
		library_writer_close(w);
		scan_result_t r = scan(l);
		CHECK(done(&r) && r.end.updated == 0 && r.end.added == 0 && r.got_covers);
		CHECK(r.covers.files == 1 && r.covers.failed == 1 && r.covers.added == 0);
		CHECK(cover_state(&e, "Cut", NULL) == 3);
		CHECK(count_files(library_covers_dir(l), ".r1c") == 0);
	}
	library_close(l);
	env_free(&e);
}

/* PNG covers past the old 1,000,000-pixel limit: a 1600 x 1600 cover.png,
 * and the same PNG embedded in a track (stored with its offset, as the tags
 * would give it): both read from their files as they decode, and made. */
static void test_scan_covers_big_png(void) {
	env_t e;
	env_init(&e, false);
	char dir[128], path[192];
	path_in(&e, "Folder", dir, sizeof dir);
	CHECK(mkdir(dir, 0755) == 0);
	snprintf(path, sizeof path, "%s/01.wav", dir);
	make_wav(path);
	snprintf(path, sizeof path, "%s/cover.png", dir);
	CHECK(copy_file("build/fixtures/covers/big1600.png", path));
	path_in(&e, "Embedded", dir, sizeof dir);
	CHECK(mkdir(dir, 0755) == 0);
	snprintf(path, sizeof path, "%s/01.wav", dir);
	make_wav(path);
	FILE *png = fopen("build/fixtures/covers/big1600.png", "rb"), *out = fopen(path, "ab");
	char buf[8192];
	size_t n, png_len = 0;
	while (png && out && (n = fread(buf, 1, sizeof buf, png)) > 0)
		png_len += fwrite(buf, 1, n, out);
	CHECK(png && out && png_len > 0);
	if (png)
		fclose(png);
	if (out)
		fclose(out);
	struct stat st;
	CHECK(stat(path, &st) == 0 && st.st_size == 48 + (off_t)png_len);
	library_t *l = env_open(&e);
	library_writer_t *w = l ? library_writer_open(l) : NULL;
	CHECK(w != NULL);
	if (w) {
		media_tags_t t;
		memset(&t, 0, sizeof t);
		t.gain = media_gain_unknown();
		strcpy(t.title, "01");
		strcpy(t.album, "Embedded");
		strcpy(t.codec, "WAV");
		t.bits = 16;
		t.rate = 44100;
		t.channels = 2;
		t.cover_offset = 48;
		t.cover_length = (uint32_t)png_len;
		CHECK(library_writer_put(w, "Embedded/01.wav", st.st_mtime, st.st_size, &t, 1));
		library_writer_close(w);
		scan_result_t r = scan(l);
		CHECK(done(&r) && r.got_covers);
		CHECK(r.covers.files == 2 && r.covers.added == 2 && r.covers.failed == 0);
		CHECK(cover_state(&e, "Embedded", NULL) == 1 && cover_state(&e, "Folder", NULL) == 1);
		CHECK(count_files(library_covers_dir(l), ".r1c") == 2);
	}
	library_close(l);
	env_free(&e);
}

/* n albums under the root, c00, c01..., each one WAV file and a folder.jpg. */
static void make_cover_albums(const env_t *e, int n) {
	for (int i = 0; i < n; i++) {
		char dir[128], path[192];
		snprintf(dir, sizeof dir, "%s/c%02d", e->root, i);
		CHECK(mkdir(dir, 0755) == 0);
		snprintf(path, sizeof path, "%s/a.wav", dir);
		make_wav(path);
		snprintf(path, sizeof path, "%s/folder.jpg", dir);
		CHECK(copy_file("build/fixtures/covers/solid.jpg", path));
	}
}

/* The key of the folder.jpg of album c<i>. */
static uint64_t folder_key(const env_t *e, int i) {
	char rel[32], path[192];
	snprintf(rel, sizeof rel, "c%02d/folder.jpg", i);
	path_in(e, rel, path, sizeof path);
	struct stat st;
	CHECK(stat(path, &st) == 0);
	return thumb_key(rel, 0, 0, st.st_mtime, st.st_size);
}

/* Folder covers named .jpeg, in any case, are found; .jpg goes before .jpeg
 * of the same name, cover before folder before front, and any JPEG before a
 * PNG. */
static void test_scan_covers_jpeg_names(void) {
	static const struct {
		const char *album, *best, *other;
	} cases[] = {
		{"j0", "cover.jpeg", NULL},
		{"j1", "FOLDER.JPEG", NULL},
		{"j2", "Front.Jpeg", NULL},
		{"j3", "cover.jpg", "cover.jpeg"},
		{"j4", "cover.jpeg", "folder.jpg"},
		{"j5", "folder.jpg", "folder.jpeg"},
		{"j6", "folder.jpeg", "front.jpg"},
		{"j7", "front.jpg", "front.jpeg"},
		{"j8", "front.jpeg", "cover.png"},
	};
	enum { N = sizeof cases / sizeof *cases };
	env_t e;
	env_init(&e, false);
	for (int i = 0; i < N; i++) {
		char dir[128], path[192];
		path_in(&e, cases[i].album, dir, sizeof dir);
		CHECK(mkdir(dir, 0755) == 0);
		snprintf(path, sizeof path, "%s/a.wav", dir);
		make_wav(path);
		snprintf(path, sizeof path, "%s/%s", dir, cases[i].best);
		CHECK(copy_file("build/fixtures/covers/solid.jpg", path));
		if (cases[i].other) {
			snprintf(path, sizeof path, "%s/%s", dir, cases[i].other);
			CHECK(copy_file("build/fixtures/covers/solid.jpg", path));
		}
	}
	library_t *l = env_open(&e);
	if (l) {
		scan_result_t r = scan(l);
		CHECK(done(&r) && r.got_covers);
		CHECK(r.covers.files == N && r.covers.added == N && r.covers.failed == 0);
		for (int i = 0; i < N; i++) {
			char rel[32], path[192], want[17];
			struct stat st;
			lib_album_t a;
			uint32_t color = 0;
			snprintf(rel, sizeof rel, "%s/%s", cases[i].album, cases[i].best);
			path_in(&e, rel, path, sizeof path);
			CHECK(stat(path, &st) == 0);
			key_hex(thumb_key(rel, 0, 0, st.st_mtime, st.st_size), want);
			CHECK(find_album(l, cases[i].album, NULL, &a) && strcmp(a.cover, want) == 0);
			CHECK(has_thumbs(l, want, &color) && color == a.color);
			CHECK(cover_state(&e, cases[i].album, NULL) == 1);
		}
		CHECK(count_files(library_covers_dir(l), ".r1c") == N);
	}
	library_close(l);
	env_free(&e);
}

/* A thumbnail cannot be written (a directory stands at its path, so its
 * rename fails, as root too): the album stays pending and is not counted as
 * failed, the pass ends there (the next album is not tried, orphans are
 * kept), and the next scan makes both. */
static void test_scan_covers_write_failure_retried(void) {
	env_t e;
	env_init(&e, false);
	make_cover_albums(&e, 2);
	library_t *l = env_open(&e);
	if (l) {
		char obstacle[512], stray[512];
		CHECK(mkdir(library_covers_dir(l), 0755) == 0);
		thumb_path(obstacle, sizeof obstacle, library_covers_dir(l), folder_key(&e, 0));
		CHECK(mkdir(obstacle, 0755) == 0);
		covers_file(l, "0123456789abcdef.r1c", stray, sizeof stray);
		CHECK(copy_file("build/fixtures/lib/Mojibake/notes.txt", stray));
		scan_result_t r = scan(l);
		CHECK(done(&r) && r.got_covers);
		CHECK(r.covers.files == 1 && r.covers.added == 0 && r.covers.failed == 0);
		CHECK(cover_state(&e, "c00", NULL) == 0 && cover_state(&e, "c01", NULL) == 0);
		CHECK(albums_with_cover(l) == 0);
		CHECK(access(stray, F_OK) == 0);
		CHECK(count_files(library_covers_dir(l), ".tmp") == 0);

		CHECK(rmdir(obstacle) == 0);
		r = scan(l);
		CHECK(done(&r) && r.got_covers);
		CHECK(r.covers.files == 2 && r.covers.added == 2 && r.covers.failed == 0);
		CHECK(cover_state(&e, "c00", NULL) == 1 && cover_state(&e, "c01", NULL) == 1);
		CHECK(albums_with_cover(l) == 2);
		CHECK(access(stray, F_OK) != 0);
	}
	library_close(l);
	env_free(&e);
}

/* The covers directory cannot be made (a file is in its place): the pass is
 * skipped, COVERS_DONE still comes, and the next scan makes the cover. */
static void test_scan_covers_dir_not_made(void) {
	env_t e;
	env_init(&e, false);
	make_cover_albums(&e, 1);
	library_t *l = env_open(&e);
	if (l) {
		CHECK(copy_file("build/fixtures/lib/Mojibake/notes.txt", library_covers_dir(l)));
		scan_result_t r = scan(l);
		CHECK(done(&r) && r.got_covers);
		CHECK(r.covers.files == 0 && r.covers.added == 0 && r.covers.failed == 0);
		CHECK(cover_state(&e, "c00", NULL) == 0);
		CHECK(unlink(library_covers_dir(l)) == 0);
		r = scan(l);
		CHECK(done(&r) && r.got_covers && r.covers.added == 1);
		CHECK(albums_with_cover(l) == 1);
	}
	library_close(l);
	env_free(&e);
}

/* The cover events carry the number of albums the pass will check: the first
 * COVERS_PROGRESS (nothing checked yet) and the last agree with COVERS_DONE,
 * the other events carry none. A scan that makes nothing sends no event that
 * reports a set made, so the UI (which shows "Adding covers" once added > 0)
 * stays on "Indexing". */
static void test_scan_cover_events_carry_total(void) {
	env_t e;
	env_init(&e, false);
	make_cover_albums(&e, 3);
	library_t *l = env_open(&e);
	if (l) {
		scan_result_t r = scan(l);
		CHECK(done(&r) && r.got_covers);
		CHECK(r.covers.files == 3 && r.covers.added == 3 && r.covers.total == 3);
		CHECK(r.covers_progress >= 1);
		CHECK(r.first_cp.files == 0 && r.first_cp.added == 0 && r.first_cp.total == 3);
		CHECK(r.cp_with_added >= 1); /* a set made is reported when it is made, not 20 albums later */
		CHECK(r.other_totals == 0);

		r = scan(l);
		CHECK(done(&r) && r.got_covers);
		CHECK(r.covers.files == 3 && r.covers.added == 0 && r.covers.total == 3);
		CHECK(r.cp_with_added == 0);
		CHECK(r.other_totals == 0);
	}
	library_close(l);
	env_free(&e);
}

#define COVER_ALBUMS 30

static sem_t hook_reached;

/* Holds the pass after its first COVERS_PROGRESS until it is cancelled. */
static void hold_until_cancelled(const atomic_bool *cancel) {
	sem_post(&hook_reached);
	int64_t deadline = test_now_ms() + 10000;
	while (!atomic_load(cancel) && test_now_ms() < deadline) {
		struct timespec ms = {.tv_nsec = 1000000};
		nanosleep(&ms, NULL);
	}
}

/* library_close while the cover pass runs (held after its first 20
 * albums): the thumbnails made are whole, none is left half-written, and
 * the next scan makes the rest. */
static void test_scan_cancel_during_covers_leaves_no_tmp(void) {
	env_t e;
	env_init(&e, false);
	make_cover_albums(&e, COVER_ALBUMS);
	char covers[160];
	CHECK(sem_init(&hook_reached, 0, 0) == 0);
	lib_covers_progress_hook = hold_until_cancelled;
	library_t *l = env_open(&e);
	if (l) {
		snprintf(covers, sizeof covers, "%s", library_covers_dir(l));
		CHECK(library_scan_start(l));
		struct timespec until;
		clock_gettime(CLOCK_REALTIME, &until);
		until.tv_sec += 60;
		CHECK(sem_timedwait(&hook_reached, &until) == 0);
		int64_t t0 = test_now_ms();
		library_close(l);
		lib_covers_progress_hook = NULL;
		CHECK(test_now_ms() - t0 < 2000);
		CHECK(count_files(covers, ".tmp") == 0);
		CHECK(count_files(covers, ".r1c") == 20);

		l = env_open(&e);
		if (l) {
			scan_result_t r = scan(l);
			CHECK(done(&r) && r.got_covers);
			CHECK(r.covers.files == COVER_ALBUMS && r.covers.failed == 0);
			CHECK(r.covers.added == COVER_ALBUMS - 20);
			CHECK(r.covers_progress >= 1);
			CHECK(albums_with_cover(l) == COVER_ALBUMS);
			CHECK(count_files(covers, ".tmp") == 0);
			CHECK(count_files(covers, ".r1c") == COVER_ALBUMS);
		}
	}
	lib_covers_progress_hook = NULL;
	sem_destroy(&hook_reached);
	library_close(l);
	env_free(&e);
}

#define MANY_SONGS 25

static int batches;
static void count_batches(const atomic_bool *cancel) {
	(void)cancel;
	batches++;
}

/* One album of loose songs, each with an image of its own: their covers are committed and reported in batches, as albums
 * are, so a pass cut short in the album keeps what it made and the next makes only the rest. */
static void test_scan_many_song_covers(void) {
	env_t e;
	env_init(&e, false);
	make_dir(&e, "M");
	size_t len;
	uint8_t *solid = whole_file("build/fixtures/covers/solid.jpg", &len);
	uint8_t *art = calloc(1, len + MANY_SONGS);
	CHECK(art != NULL);
	if (art)
		memcpy(art, solid, len);
	for (int i = 0; art && i < MANY_SONGS; i++) {
		char rel[32];
		snprintf(rel, sizeof rel, "M/%02d.mp3", i);
		make_mp3(&e, rel, rel, i + 1, art, len + (size_t)i); /* the bytes after the image are passed over */
	}
	char covers[160];
	CHECK(sem_init(&hook_reached, 0, 0) == 0);
	lib_covers_progress_hook = hold_until_cancelled;
	library_t *l = env_open(&e);
	if (l) {
		snprintf(covers, sizeof covers, "%s", library_covers_dir(l));
		CHECK(library_scan_start(l));
		struct timespec until;
		clock_gettime(CLOCK_REALTIME, &until);
		until.tv_sec += 60;
		CHECK(sem_timedwait(&hook_reached, &until) == 0);
		CHECK(count_files(covers, ".r1c") == 21); /* the album's, and a batch of songs' */
		library_close(l);
		lib_covers_progress_hook = NULL;
		CHECK(count_files(covers, ".tmp") == 0);
		l = env_open(&e);
		if (l) {
			static lib_track_t t[MANY_SONGS];
			CHECK(album_tracks(l, "Mixed", NULL, t, MANY_SONGS) == MANY_SONGS);
			CHECK(t[20].cover[0] && strcmp(t[20].cover, t[0].cover) != 0); /* committed */
			CHECK(strcmp(t[21].cover, t[0].cover) == 0);
			scan_result_t r = scan(l);
			CHECK(done(&r) && r.covers.files == 1 && r.covers.failed == 0 && r.covers.added == MANY_SONGS - 21);
			CHECK(album_tracks(l, "Mixed", NULL, t, MANY_SONGS) == MANY_SONGS);
			for (int i = 1; i < MANY_SONGS; i++)
				CHECK(strcmp(t[i].cover, t[i - 1].cover) != 0 && has_thumbs(l, t[i].cover, NULL));
			CHECK(count_files(covers, ".r1c") == MANY_SONGS);
			/* The queue's lookup and the background reader agree. */
			const char *paths[2] = {t[3].path, t[4].path};
			lib_track_brief_t b[2];
			bool found[2] = {false, false};
			library_tracks_brief(l, paths, 2, b, found);
			CHECK(found[0] && found[1] && strcmp(b[0].cover, t[3].cover) == 0 && strcmp(b[1].cover, t[4].cover) == 0);
			library_t *rd = library_reader(l);
			lib_track_t one;
			CHECK(rd && library_track_by_path(rd, t[4].path, &one) && strcmp(one.cover, t[4].cover) == 0);
			library_close(rd);
			/* Their rows gone and their files there (an index made again): in batches too. */
			sqlite3 *db = NULL;
			CHECK(sqlite3_open(e.db, &db) == SQLITE_OK);
			CHECK(sqlite3_exec(db, "DELETE FROM song_covers; UPDATE albums SET cover_src = '', cover_state = 0", NULL, NULL,
							   NULL) == SQLITE_OK);
			sqlite3_close(db);
			batches = 0;
			lib_covers_progress_hook = count_batches;
			r = scan(l);
			CHECK(done(&r) && r.covers.added == 0 && batches == 1);
			CHECK(album_tracks(l, "Mixed", NULL, t, MANY_SONGS) == MANY_SONGS);
			CHECK(strcmp(t[MANY_SONGS - 1].cover, t[0].cover) != 0);
			/* Nothing to do: nothing counted. */
			batches = 0;
			r = scan(l);
			CHECK(done(&r) && batches == 0);
		}
	}
	lib_covers_progress_hook = NULL;
	sem_destroy(&hook_reached);
	library_close(l);
	free(art);
	free(solid);
	env_free(&e);
}

/* The scan's writer has the library set aside for a rebuild attached: its songs' covers are not taken for the new
 * library's when that has none. */
static void test_scan_song_covers_beside_old(void) {
	env_t e;
	env_init(&e, true);
	library_t *l = env_open(&e);
	if (l) {
		scan_result_t r = scan(l);
		CHECK(done(&r));
	}
	library_close(l);
	sqlite3 *db = NULL;
	CHECK(sqlite3_open(e.db, &db) == SQLITE_OK);
	CHECK(sqlite3_exec(db, "PRAGMA user_version = 99", NULL, NULL, NULL) == SQLITE_OK);
	sqlite3_close(db);
	l = env_open(&e);
	if (l) {
		CHECK(sqlite3_open(e.db, &db) == SQLITE_OK);
		CHECK(sqlite3_exec(db, "DROP TABLE song_covers", NULL, NULL, NULL) == SQLITE_OK);
		sqlite3_close(db);
		scan_result_t r = scan(l);
		CHECK(done(&r) && r.got_covers && r.end.added == 15);
	}
	library_close(l);
	env_free(&e);
}

/* A rebuild (here a later build's database, after a downgrade) sets the old one aside; the scan that fills the new
 * one gives each track the added it had (Recently added keeps its order), then removes it. One set aside that
 * cannot be read only means new addeds. A second rebuild before a full scan keeps the first one's set-aside file. */
static int64_t gain_db_int(const char *path, const char *sql);
static void test_scan_rebuild_keeps_added(void) {
	for (int variant = 0; variant < 3; variant++) {
		env_t e;
		env_init(&e, true);
		library_t *l = env_open(&e);
		if (l) {
			scan_result_t r = scan(l);
			CHECK(done(&r) && r.end.added == 15);
		}
		library_close(l);
		sqlite3 *db = NULL;
		CHECK(sqlite3_open(e.db, &db) == SQLITE_OK);
		CHECK(sqlite3_exec(db, "UPDATE tracks SET added = 1000000 + 10 * id; PRAGMA user_version = 13", NULL, NULL,
						   NULL) == SQLITE_OK);
		int64_t want = gain_db_int(e.db, "SELECT sum(added * length(path)) FROM tracks");
		sqlite3_close(db);
		char old[200];
		snprintf(old, sizeof old, "%s.old", e.db);

		l = env_open(&e);
		CHECK(l != NULL && access(old, F_OK) == 0);
		CHECK(gain_db_int(e.db, "SELECT count(*) FROM tracks") == 0);
		if (variant == 2) { /* rebuilt again before a scan: the half-built one goes, the set-aside one stays */
			library_close(l);
			CHECK(sqlite3_open(e.db, &db) == SQLITE_OK);
			CHECK(sqlite3_exec(db, "PRAGMA user_version = 13", NULL, NULL, NULL) == SQLITE_OK);
			sqlite3_close(db);
			l = env_open(&e);
			CHECK(l != NULL && access(old, F_OK) == 0);
			CHECK(gain_db_int(old, "SELECT sum(added * length(path)) FROM tracks") == want);
		}
		if (variant == 1) { /* not a database */
			FILE *f = fopen(old, "w");
			CHECK(f && fputs("not a database at all, not even close to one", f) >= 0 && fclose(f) == 0);
		}
		if (l) {
			scan_result_t r = scan(l);
			CHECK(done(&r) && r.end.added == 15);
			CHECK(counts_are(l, 8, 8, 11, 4));
		}
		library_close(l);
		CHECK(access(old, F_OK) != 0);
		int64_t got = gain_db_int(e.db, "SELECT sum(added * length(path)) FROM tracks");
		int64_t low = gain_db_int(e.db, "SELECT min(added) FROM tracks");
		if (variant != 1)
			CHECK(got == want && low > 1000000 && low < 1000000 + 10 * 100);
		else
			CHECK(low > 1700000000);
		env_free(&e);
	}
}

/* playlists/mix.m3u8 is listed by its name; once deleted, a scan removes it. A
 * playlist under a directory that cannot be read is kept. */
static void test_scan_playlists(void) {
	env_t e;
	env_init(&e, true);
	library_t *l = env_open(&e);
	char path[512], dir[128];
	path_in(&e, "playlists/mix.m3u8", path, sizeof path);
	path_in(&e, "playlists", dir, sizeof dir);
	if (l) {
		scan_result_t r = scan(l);
		CHECK(done(&r));
		CHECK(r.end.files == 16 && r.end.added == 15); /* a playlist is not a track */
		CHECK(counts_are(l, 8, 8, 11, 4));
		lib_playlist_t p[4];
		CHECK(library_playlist_count(l) == 1);
		CHECK(library_playlists(l, 0, 4, p) == 1);
		CHECK(strcmp(p[0].name, "mix") == 0 && strcmp(p[0].path, path) == 0);
		r = scan(l);
		CHECK(done(&r) && library_playlist_count(l) == 1);

		if (geteuid() != 0) {
			CHECK(chmod(dir, 0) == 0);
			r = scan(l);
			CHECK(done(&r) && library_playlist_count(l) == 1);
			CHECK(chmod(dir, 0755) == 0);
		}

		/* A save cut short by a power cut left the old file as its backup only: the scan puts it back, and lists it.
		 * A backup beside its playlist (the save was done) goes. */
		char bak[540];
		snprintf(bak, sizeof bak, "%s" PL_BACKUP_SUFFIX, path);
		CHECK(rename(path, bak) == 0);
		r = scan(l);
		CHECK(done(&r) && library_playlist_count(l) == 1);
		CHECK(access(path, F_OK) == 0 && access(bak, F_OK) != 0);
		FILE *f = fopen(bak, "w");
		CHECK(f && fputs("old\n", f) >= 0 && fclose(f) == 0);
		r = scan(l);
		CHECK(done(&r) && library_playlist_count(l) == 1);
		CHECK(access(path, F_OK) == 0 && access(bak, F_OK) != 0);

		CHECK(unlink(path) == 0);
		r = scan(l);
		CHECK(done(&r));
		CHECK(r.end.removed == 0);
		CHECK(library_playlist_count(l) == 0 && library_playlists(l, 0, 4, p) == 0);
		CHECK(counts_are(l, 8, 8, 11, 4));
	}
	chmod(dir, 0755);
	library_close(l);
	env_free(&e);
}

/* Raw database assertions catch missing binds and NAN stored as a real value. */
static int64_t gain_db_int(const char *path, const char *sql) {
	sqlite3 *db = NULL;
	sqlite3_stmt *q = NULL;
	int64_t v = -999;
	CHECK(sqlite3_open(path, &db) == SQLITE_OK);
	CHECK(sqlite3_prepare_v2(db, sql, -1, &q, NULL) == SQLITE_OK);
	if (q && sqlite3_step(q) == SQLITE_ROW)
		v = sqlite3_column_int64(q, 0);
	else
		CHECK(false);
	sqlite3_finalize(q);
	sqlite3_close(db);
	return v;
}
static void check_gain_columns(const env_t *e, const char *rel) {
	char sql[512];
	snprintf(sql, sizeof sql,
			 "SELECT abs(rg_track_gain + 6.02) < 0.005 AND abs(rg_track_peak - 0.5) < 0.005"
			 " AND abs(rg_album_gain + 3.50) < 0.005 AND abs(rg_album_peak - 0.75) < 0.005 FROM tracks WHERE "
			 "path = '%s'",
			 rel);
	CHECK(gain_db_int(e->db, sql) == 1);
}
static void test_library_stores_replaygain(void) {
	env_t e;
	env_init(&e, true);
	library_t *l = env_open(&e);
	if (l) {
		scan_result_t r = scan(l);
		CHECK(done(&r));
		check_gain_columns(&e, "Untagged/rg_tagged.flac");
		CHECK(gain_db_int(e.db, "SELECT rg_track_gain IS NULL AND rg_track_peak IS NULL AND"
								" rg_album_gain IS NULL AND rg_album_peak IS NULL FROM tracks WHERE path = "
								"'Untagged/song.wav'") == 1);
	}
	library_close(l);
	env_free(&e);
}

/* Literal shipped version-4 schema: no production migration builders. */
static const char gain_schema4_sql[] =
	"CREATE TABLE artists(id INTEGER PRIMARY KEY, name TEXT NOT NULL UNIQUE, name_key TEXT NOT NULL);"
	"CREATE TABLE albums("
	" id INTEGER PRIMARY KEY, identity TEXT NOT NULL UNIQUE, title TEXT NOT NULL, title_key TEXT NOT NULL,"
	" artist TEXT NOT NULL DEFAULT '', artist_key TEXT NOT NULL DEFAULT '', artist_id INTEGER,"
	" year INTEGER NOT NULL DEFAULT 0, tracks INTEGER NOT NULL DEFAULT 0, duration_ms INTEGER NOT NULL "
	"DEFAULT 0,"
	" format TEXT NOT NULL DEFAULT '');"
	"CREATE TABLE tracks("
	" id INTEGER PRIMARY KEY, path TEXT NOT NULL UNIQUE, folder TEXT NOT NULL, mtime INTEGER NOT NULL,"
	" size INTEGER NOT NULL, title TEXT NOT NULL, artist TEXT NOT NULL, album_artist TEXT NOT NULL,"
	" album TEXT NOT NULL, genre TEXT NOT NULL, disc INTEGER NOT NULL, number INTEGER NOT NULL,"
	" year INTEGER NOT NULL, duration_ms INTEGER NOT NULL, rate INTEGER NOT NULL, bits INTEGER NOT NULL,"
	" channels INTEGER NOT NULL, codec TEXT NOT NULL, kbps INTEGER NOT NULL, is_book INTEGER NOT NULL,"
	" cover_offset INTEGER NOT NULL, cover_length INTEGER NOT NULL, cover_mime TEXT NOT NULL,"
	" title_key TEXT NOT NULL, album_id INTEGER NOT NULL, artist_id INTEGER NOT NULL, seen INTEGER NOT NULL);"
	"CREATE INDEX tracks_title_key ON tracks(title_key, path);"
	"CREATE INDEX tracks_album_id ON tracks(album_id);"
	"CREATE INDEX tracks_artist_id ON tracks(artist_id);"
	"CREATE INDEX tracks_seen ON tracks(seen);"
	"CREATE INDEX albums_title_key ON albums(title_key, artist_key);"
	"CREATE INDEX artists_name_key ON artists(name_key);"
	"ALTER TABLE tracks ADD COLUMN added INTEGER NOT NULL DEFAULT 0;"
	"ALTER TABLE tracks ADD COLUMN genre_key TEXT NOT NULL DEFAULT '';"
	"ALTER TABLE albums ADD COLUMN added INTEGER NOT NULL DEFAULT 0;"
	"ALTER TABLE albums ADD COLUMN cover_src TEXT NOT NULL DEFAULT '';"
	"ALTER TABLE albums ADD COLUMN cover_state INTEGER NOT NULL DEFAULT 0;"
	"ALTER TABLE albums ADD COLUMN color INTEGER NOT NULL DEFAULT 0;"
	"CREATE INDEX tracks_genre_key ON tracks(genre_key);"
	"CREATE INDEX tracks_book_title ON tracks(is_book, title_key, path);"
	"CREATE INDEX albums_added ON albums(added DESC, title_key);"
	"CREATE INDEX albums_year ON albums((year = 0), year DESC, title_key);"
	"CREATE INDEX albums_artist_year ON albums(artist_key, year, title_key);"
	"CREATE TABLE playlists(id INTEGER PRIMARY KEY, path TEXT NOT NULL UNIQUE, name TEXT NOT NULL,"
	" name_key TEXT NOT NULL, mtime INTEGER NOT NULL, size INTEGER NOT NULL, seen INTEGER NOT NULL);"
	"CREATE INDEX playlists_name_key ON playlists(name_key, path);"
	"PRAGMA user_version = 4;";

static void check_gain_user_rows(userdata_t *ud) {
	CHECK(gain_db_int(userdata_path(ud),
					  "SELECT count(*) FROM favourites WHERE path = 'rg_tagged.flac' AND added = 100") == 1);
	CHECK(userdata_is_favourite(ud, "rg_tagged.flac"));
	userdata_book_t b;
	CHECK(userdata_book_get(ud, "rg_tagged.flac", &b));
	CHECK(strcmp(b.file, "rg_tagged.flac") == 0 && b.pos_ms == 123 && b.paused_at == 456 &&
		  b.played_at == 789 && !b.finished);
}
static void test_library_migrates_step3_db(void) {
	env_t e;
	env_init(&e, false);
	char path[256], state[128];
	path_in(&e, "rg_tagged.flac", path, sizeof path);
	CHECK(copy_file("build/fixtures/rg_tagged.flac", path));
	path_in(&e, "saved.m3u8", path, sizeof path);
	FILE *f = fopen(path, "wb");
	CHECK(f != NULL);
	if (f) {
		fputs("rg_tagged.flac\n", f);
		fclose(f);
	}
	struct stat st;
	CHECK(stat(path, &st) == 0);
	snprintf(state, sizeof state, "%s/state", e.dir);
	CHECK(mkdir(state, 0755) == 0);
	sqlite3 *db = NULL;
	CHECK(sqlite3_open(e.db, &db) == SQLITE_OK);
	CHECK(sqlite3_exec(db, gain_schema4_sql, NULL, NULL, NULL) == SQLITE_OK);
	CHECK(sqlite3_exec(db,
					   "INSERT INTO artists VALUES(41, 'Unknown artist', 'unknown artist');"
					   "INSERT INTO albums(id,identity,title,title_key,artist,artist_key,artist_id,tracks)"
					   " VALUES(42,'f' || char(31) || '' || char(31) || '', 'Library','library','Unknown "
					   "artist','unknown artist',41,1);"
					   "INSERT INTO tracks "
					   "VALUES(43,'rg_tagged.flac','',123,100,'rg_tagged','','','','',0,0,0,500,44100,16,2,"
					   " 'FLAC',0,0,0,0,'','rg_tagged',42,41,1,123,'');",
					   NULL, NULL, NULL) == SQLITE_OK);
	sqlite3_stmt *q = NULL;
	CHECK(sqlite3_prepare_v2(db, "INSERT INTO playlists VALUES(44,'saved.m3u8','saved','saved',?1,?2,1)", -1,
							 &q, NULL) == SQLITE_OK);
	sqlite3_bind_int64(q, 1, st.st_mtime);
	sqlite3_bind_int64(q, 2, st.st_size);
	CHECK(sqlite3_step(q) == SQLITE_DONE);
	sqlite3_finalize(q);
	sqlite3_close(db);
	userdata_t *ud = userdata_open(state, NULL);
	CHECK(ud != NULL);
	CHECK(userdata_set_favourite(ud, "rg_tagged.flac", true, 100));
	userdata_book_t b = {.file = "rg_tagged.flac", .pos_ms = 123, .paused_at = 456, .played_at = 789};
	CHECK(userdata_book_put(ud, "rg_tagged.flac", &b));
	library_t *l = env_open(&e);
	if (l) {
		CHECK(gain_db_int(e.db, "PRAGMA user_version") == 12);
		CHECK(gain_db_int(e.db, "SELECT album_id FROM tracks WHERE id = 43") == 42);
		CHECK(gain_db_int(e.db, "SELECT id FROM albums") == 42);
		CHECK(gain_db_int(e.db, "SELECT id FROM playlists") == 44);
		CHECK(gain_db_int(e.db, "SELECT mtime FROM tracks WHERE id = 43") == -1);
		CHECK(gain_db_int(e.db, "SELECT added FROM tracks WHERE id = 43") == 123);
		CHECK(gain_db_int(e.db,
						  "SELECT rg_track_gain IS NULL AND rg_track_peak IS NULL AND"
						  " rg_album_gain IS NULL AND rg_album_peak IS NULL FROM tracks WHERE id = 43") == 1);
		check_gain_user_rows(ud);
		scan_result_t r = scan(l);
		CHECK(done(&r) && r.end.updated == 1 && r.end.added == 0 && r.end.removed == 0);
		CHECK(gain_db_int(e.db, "SELECT id FROM tracks WHERE path = 'rg_tagged.flac'") == 43);
		CHECK(gain_db_int(e.db, "SELECT id FROM playlists") == 44);
		CHECK(gain_db_int(e.db, "SELECT album_id FROM tracks WHERE id = 43") == 42);
		CHECK(gain_db_int(e.db, "SELECT added FROM tracks WHERE id = 43") == 123);
		check_gain_columns(&e, "rg_tagged.flac");
		check_gain_user_rows(ud);
		r = scan(l);
		CHECK(done(&r) && r.end.updated == 0 && r.end.added == 0);
	}
	library_close(l);
	userdata_close(ud);
	env_free(&e);
}

/* Configured music_dir and books_dir: only those folders (plus Playlists/*.m3u8) are scanned,
 * books_dir classifies tracks as books, and changing books_dir reclassifies on rescan. */
static void test_scan_configured_dirs(void) {
	env_t e;
	env_init(&e, false);
	char dst[512], cmd[1500];
	snprintf(cmd, sizeof cmd, "mkdir -p '%s/Music/Pop' '%s/Books/Novel' '%s/Other' '%s/Playlists'", e.root, e.root,
			 e.root, e.root);
	CHECK(system(cmd) == 0);
	snprintf(dst, sizeof dst, "%s/Music/Pop/a.flac", e.root);
	CHECK(copy_file("build/fixtures/album_1.flac", dst));
	snprintf(dst, sizeof dst, "%s/Books/Novel/b.mp3", e.root);
	CHECK(copy_file("build/fixtures/tone.mp3", dst));
	snprintf(dst, sizeof dst, "%s/Other/c.flac", e.root);
	CHECK(copy_file("build/fixtures/album_2.flac", dst));
	snprintf(dst, sizeof dst, "%s/Playlists/Mix.m3u8", e.root);
	FILE *f = fopen(dst, "w");
	CHECK(f != NULL);
	if (f) {
		fputs("#EXTM3U\n../Music/Pop/a.flac\n", f);
		fclose(f);
	}

	lib_set_music_dir("Music");
	lib_set_books_dir("Books");
	library_t *l = env_open(&e);
	if (l) {
		scan_result_t r = scan(l);
		CHECK(done(&r));
		lib_counts_t c;
		library_counts(l, &c);
		CHECK(c.tracks == 1);
		CHECK(c.books == 1);
		CHECK(library_playlist_count(l) == 1);
		CHECK(indexed(l, &e, "Music/Pop/a.flac"));
		CHECK(indexed(l, &e, "Books/Novel/b.mp3"));
		CHECK(!indexed(l, &e, "Other/c.flac"));

		/* Switch back to whole card and default Audiobooks folder: Books/ becomes music, Other/ appears. */
		lib_set_music_dir("");
		lib_set_books_dir("Audiobooks");
		r = scan(l);
		CHECK(done(&r));
		library_counts(l, &c);
		CHECK(c.tracks == 3);
		CHECK(c.books == 0);
		CHECK(indexed(l, &e, "Other/c.flac"));
	}
	lib_set_music_dir("");
	lib_set_books_dir("Audiobooks");
	library_close(l);
	env_free(&e);
}

void run_scan_tests(void) {
	RUN(test_library_stores_replaygain);
	RUN(test_library_migrates_step3_db);
	RUN(test_scan_playlists);
	RUN(test_scan_rebuild_keeps_added);
	RUN(test_scan_fixture_tree);
	RUN(test_scan_video_is_not_a_failure);
	RUN(test_scan_incremental);
	RUN(test_scan_sniffs_extensionless);
	RUN(test_scan_adds_raw_aac);
	RUN(test_scan_skips_root_podcasts);
	RUN(test_scan_skips_root_ambient);
	RUN(test_scan_configured_dirs);
	RUN(test_scan_missing_root_keeps_index);
	RUN(test_scan_unreadable_dir_keeps_its_tracks);
	RUN(test_scan_preview);
	RUN(test_scan_progress_and_batches);
	RUN(test_scan_root_gone_midway_keeps_index);
	RUN(test_scan_cancel_on_close);
	RUN(test_scan_damaged_db_recovers);
	RUN(test_scan_makes_covers);
	RUN(test_scan_fixture_books);
	RUN(test_scan_book_covers);
	RUN(test_scan_untagged_joins_folder_album);
	RUN(test_scan_indexes_new_kinds);
	RUN(test_scan_untagged_long_folder);
	RUN(test_scan_untagged_joins_after_v3_migration);
	RUN(test_scan_book_embedded_cover);
	RUN(test_scan_song_covers);
	RUN(test_scan_folder_image_first);
	RUN(test_scan_folder_image_falls_back);
	RUN(test_scan_folder_image_shared);
	RUN(test_scan_song_covers_older_library);
	RUN(test_scan_covers_skip_unchanged);
	RUN(test_scan_covers_reuse_files_after_rebuild);
	RUN(test_scan_covers_failed_not_retried);
	RUN(test_scan_covers_failed_retried_once_after_migration);
	RUN(test_scan_covers_removes_orphans);
	RUN(test_scan_covers_remade_when_files_missing);
	RUN(test_scan_covers_convert_old_sets);
	RUN(test_scan_covers_both_formats);
	RUN(test_scan_covers_convert_write_fails);
	RUN(test_scan_covers_short_read_fails);
	RUN(test_scan_covers_big_png);
	RUN(test_scan_covers_jpeg_names);
	RUN(test_scan_covers_write_failure_retried);
	RUN(test_scan_covers_dir_not_made);
	RUN(test_scan_cover_events_carry_total);
	RUN(test_scan_cancel_during_covers_leaves_no_tmp);
	RUN(test_scan_many_song_covers);
	RUN(test_scan_song_covers_beside_old);
}
