#define _GNU_SOURCE
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "src/app/state.h"
#include "src/core/prefs.h"
#include "tests/unit/test.h"

/* dir must hold at least sizeof "/tmp/r1stateXXXXXX"; it is reset first, so
 * it can be called again after remove_dir. */
static void make_dir(char *dir) {
	strcpy(dir, "/tmp/r1stateXXXXXX");
	CHECK(mkdtemp(dir) != NULL);
}

static void remove_dir(const char *dir) {
	char cmd[600];
	snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir);
	CHECK(system(cmd) == 0);
}

static void write_file(const char *dir, const char *name, const void *data, size_t n) {
	char p[600];
	snprintf(p, sizeof p, "%s/%s", dir, name);
	FILE *f = fopen(p, "wb");
	CHECK(f != NULL);
	if (!f) return;
	CHECK(fwrite(data, 1, n, f) == n);
	fclose(f);
}

static void write_text(const char *dir, const char *name, const char *text) {
	write_file(dir, name, text, strlen(text));
}

static char *read_text(const char *dir, const char *name) {
	char p[600];
	snprintf(p, sizeof p, "%s/%s", dir, name);
	FILE *f = fopen(p, "rb");
	if (!f) return NULL;
	char *buf = calloc(1, 65536);
	size_t got = buf ? fread(buf, 1, 65535, f) : 0;
	(void)got;
	fclose(f);
	return buf;
}

/* A valid file with `count` and the paths given (so tests can corrupt one part). */
static const char *VALID =
	"r1player-state 1\n"
	"folder=/mnt/Music/Book\n"
	"index=1\n"
	"position_ms=61000\n"
	"shuffle=1\n"
	"seed=12345\n"
	"shuffle_first=2\n"
	"repeat=2\n"
	"volume=15\n"
	"count=3\n"
	"path=/mnt/Music/Book/a.m4b\n"
	"path=/mnt/Music/Book/b.m4b\n"
	"path=/mnt/Music/Book/c.m4b\n"
	"end\n";

static app_state_t sample(char *paths[], size_t n) {
	app_state_t s;
	memset(&s, 0, sizeof s);
	snprintf(s.folder, sizeof s.folder, "/mnt/Mu sic/Bücher");
	s.paths = paths;
	s.n = n;
	s.index = 1;
	s.position_ms = 3723456;
	s.shuffle = true;
	s.seed = 4000000000u;
	s.shuffle_first = 2;
	s.repeat = 2;
	s.volume = 37;
	return s;
}

static void test_state_roundtrip(void) {
	char dir[64];
	make_dir(dir);
	char a[] = "/mnt/Mu sic/Bücher/01 Prólogo – naïve.m4b";
	char b[] = "/mnt/Mu sic/Bücher/02 日本語のタイトル.flac";
	char c[] = "/mnt/Mu sic/Bücher/  leading and trailing  .mp3";
	char *paths[] = {a, b, c};
	app_state_t s = sample(paths, 3);
	CHECK(state_save(dir, &s));

	app_state_t r;
	CHECK(state_load(dir, &r));
	CHECK(strcmp(r.folder, s.folder) == 0);
	CHECK(r.n == 3);
	if (r.n == 3) {
		CHECK(strcmp(r.paths[0], a) == 0);
		CHECK(strcmp(r.paths[1], b) == 0);
		CHECK(strcmp(r.paths[2], c) == 0);
	}
	CHECK(r.index == 1);
	CHECK(r.position_ms == 3723456);
	CHECK(r.shuffle == true);
	CHECK(r.seed == 4000000000u);
	CHECK(r.shuffle_first == 2);
	CHECK(r.repeat == 2);
	CHECK(r.volume == 37);
	state_free(&r);
	CHECK(r.paths == NULL && r.n == 0);

	/* The same file loads again after a second save (replace, not append). */
	s.index = 2;
	s.shuffle = false;
	s.seed = 0;
	s.shuffle_first = 0;
	CHECK(state_save(dir, &s));
	CHECK(state_load(dir, &r));
	CHECK(r.index == 2 && !r.shuffle && r.seed == 0);
	state_free(&r);

	/* An empty queue: volume only. */
	app_state_t e;
	memset(&e, 0, sizeof e);
	e.volume = 15;
	CHECK(state_save(dir, &e));
	CHECK(state_load(dir, &r));
	CHECK(r.n == 0 && r.paths == NULL && r.volume == 15 && r.folder[0] == '\0');
	state_free(&r);

	/* The directory is created, with missing parents. */
	char sub[600];
	snprintf(sub, sizeof sub, "%s/x/y", dir);
	CHECK(state_save(sub, &e));
	CHECK(state_load(sub, &r));
	state_free(&r);

	remove_dir(dir);
}

static void test_state_ignores_garbage_and_partial(void) {
	char dir[64];
	make_dir(dir);
	app_state_t r;

	/* Nothing there. */
	CHECK(!state_load(dir, &r));
	CHECK(r.n == 0 && r.paths == NULL && r.volume == 0);

	/* The valid text loads (so the failures below are about the corruption). */
	write_text(dir, "state", VALID);
	CHECK(state_load(dir, &r));
	CHECK(r.n == 3 && r.index == 1 && r.position_ms == 61000 && r.shuffle_first == 2);
	state_free(&r);

	/* Random bytes. */
	unsigned char junk[4096];
	unsigned x = 12345;
	for (size_t i = 0; i < sizeof junk; i++) {
		x = x * 1103515245u + 12345u;
		junk[i] = (unsigned char)(x >> 16);
	}
	write_file(dir, "state", junk, sizeof junk);
	memset(&r, 0xAA, sizeof r);
	CHECK(!state_load(dir, &r));
	CHECK(r.n == 0 && r.paths == NULL && r.volume == 0 && r.folder[0] == '\0');

	/* Cut before `end`, at every length. */
	size_t len = strlen(VALID);
	size_t end_at = len - strlen("end\n");
	for (size_t cut = 0; cut < len; cut++) {
		char *part = strndup(VALID, cut);
		write_text(dir, "state", part);
		free(part);
		bool ok = state_load(dir, &r);
		if (cut < end_at + 3) { /* anything missing the final "end" */
			CHECK(!ok);
		}
		if (ok) state_free(&r);
	}

	/* Wrong header. */
	const char *bad_header = "r1player-state 2\n" "folder=/x\n" "index=0\n" "position_ms=0\n" "shuffle=0\n" "seed=0\n"
							 "shuffle_first=0\n" "repeat=0\n" "volume=10\n" "count=0\n" "end\n";
	write_text(dir, "state", bad_header);
	CHECK(!state_load(dir, &r));
	const char *good_header = "r1player-state 1\n" "folder=/x\n" "index=0\n" "position_ms=0\n" "shuffle=0\n" "seed=0\n"
							  "shuffle_first=0\n" "repeat=0\n" "volume=10\n" "count=0\n" "end\n";
	write_text(dir, "state", good_header);
	CHECK(state_load(dir, &r));
	state_free(&r);

	/* count 3 with two paths, and count 2 with three. */
	const char *few = "r1player-state 1\nfolder=/x\nindex=0\nposition_ms=0\nshuffle=0\nseed=0\nshuffle_first=0\n"
					  "repeat=0\nvolume=10\ncount=3\npath=/x/a.mp3\npath=/x/b.mp3\nend\n";
	write_text(dir, "state", few);
	CHECK(!state_load(dir, &r));
	const char *many = "r1player-state 1\nfolder=/x\nindex=0\nposition_ms=0\nshuffle=0\nseed=0\nshuffle_first=0\n"
					   "repeat=0\nvolume=10\ncount=2\npath=/x/a.mp3\npath=/x/b.mp3\npath=/x/c.mp3\nend\n";
	write_text(dir, "state", many);
	CHECK(!state_load(dir, &r));

	/* Text after `end`. */
	char *tail = NULL;
	CHECK(asprintf(&tail, "%sgarbage\n", VALID) > 0);
	write_text(dir, "state", tail);
	CHECK(!state_load(dir, &r));
	free(tail);

	/* Out-of-range index and shuffle_first for the queue. */
	const char *bad_index = "r1player-state 1\nfolder=/x\nindex=2\nposition_ms=0\nshuffle=0\nseed=0\nshuffle_first=0\n"
							"repeat=0\nvolume=10\ncount=2\npath=/x/a.mp3\npath=/x/b.mp3\nend\n";
	write_text(dir, "state", bad_index);
	CHECK(!state_load(dir, &r));
	const char *bad_first = "r1player-state 1\nfolder=/x\nindex=0\nposition_ms=0\nshuffle=1\nseed=5\nshuffle_first=2\n"
							"repeat=0\nvolume=10\ncount=2\npath=/x/a.mp3\npath=/x/b.mp3\nend\n";
	write_text(dir, "state", bad_first);
	CHECK(!state_load(dir, &r));

	/* A leftover state.tmp beside a valid state: the valid one loads. */
	remove_dir(dir);
	make_dir(dir);
	write_text(dir, "state", VALID);
	write_text(dir, "state.tmp", "r1player-state 1\nfolder=/half\nindex=0\npos");
	CHECK(state_load(dir, &r));
	CHECK(strcmp(r.folder, "/mnt/Music/Book") == 0 && r.n == 3);
	state_free(&r);

	remove_dir(dir);
}

static void test_state_save_is_atomic_on_rename_failure(void) {
	char dir[64];
	make_dir(dir);
	char a[] = "/x/a.mp3";
	char *paths[] = {a};
	app_state_t s;
	memset(&s, 0, sizeof s);
	snprintf(s.folder, sizeof s.folder, "/x");
	s.paths = paths;
	s.n = 1;
	s.volume = 20;
	CHECK(state_save(dir, &s));

	/* Turn <dir>/state into a directory holding the "old content": rename of
	 * a file onto a directory fails. */
	char state[600], marker[700];
	snprintf(state, sizeof state, "%s/state", dir);
	CHECK(unlink(state) == 0);
	CHECK(mkdir(state, 0700) == 0);
	snprintf(marker, sizeof marker, "%s/old", state);
	FILE *f = fopen(marker, "w");
	CHECK(f != NULL);
	if (f) {
		fputs("old content", f);
		fclose(f);
	}

	s.volume = 99;
	CHECK(!state_save(dir, &s));
	char *old = read_text(state, "old");
	CHECK(old && strcmp(old, "old content") == 0);
	free(old);
	struct stat st;
	CHECK(stat(state, &st) == 0 && S_ISDIR(st.st_mode));
	char tmp[600];
	snprintf(tmp, sizeof tmp, "%s/state.tmp", dir);
	CHECK(stat(tmp, &st) != 0); /* the failed attempt cleaned up */

	/* A state file that is intact stays loadable after a failed save elsewhere. */
	remove_dir(dir);
	make_dir(dir);
	CHECK(state_save(dir, &s));
	app_state_t r;
	CHECK(state_load(dir, &r) && r.volume == 99);
	state_free(&r);
	s.volume = 101; /* invalid input must not touch the file either */
	CHECK(!state_save(dir, &s));
	CHECK(state_load(dir, &r) && r.volume == 99);
	state_free(&r);

	remove_dir(dir);
}

static void test_state_volume_range(void) {
	char dir[64];
	make_dir(dir);
	app_state_t r;
	const char *fmt = "r1player-state 1\nfolder=\nindex=0\nposition_ms=0\nshuffle=0\nseed=0\nshuffle_first=0\n"
					  "repeat=0\nvolume=%s\ncount=0\nend\n";
	static const struct { const char *v; bool ok; } cases[] = {
		{"0", true}, {"100", true}, {"101", false}, {"-1", false}, {"", false}, {"abc", false}, {"15x", false}, {"99999999999999999999", false}};
	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
		char *text = NULL;
		CHECK(asprintf(&text, fmt, cases[i].v) > 0);
		write_text(dir, "state", text);
		free(text);
		bool ok = state_load(dir, &r);
		CHECK(ok == cases[i].ok);
		if (ok) state_free(&r);
	}

	/* Repeat, shuffle, seed ranges. */
	const char *fmt2 = "r1player-state 1\nfolder=\nindex=0\nposition_ms=0\nshuffle=%s\nseed=%s\nshuffle_first=0\n"
					   "repeat=%s\nvolume=15\ncount=0\nend\n";
	static const struct { const char *shuffle, *seed, *repeat; bool ok; } c2[] = {
		{"1", "4294967295", "2", true}, {"2", "0", "0", false}, {"0", "4294967296", "0", false}, {"0", "0", "3", false}, {"0", "0", "-1", false}};
	for (size_t i = 0; i < sizeof c2 / sizeof c2[0]; i++) {
		char *text = NULL;
		CHECK(asprintf(&text, fmt2, c2[i].shuffle, c2[i].seed, c2[i].repeat) > 0);
		write_text(dir, "state", text);
		free(text);
		bool ok = state_load(dir, &r);
		CHECK(ok == c2[i].ok);
		if (ok) state_free(&r);
	}

	/* Saving an out-of-range value is refused. */
	app_state_t s;
	memset(&s, 0, sizeof s);
	s.volume = 101;
	CHECK(!state_save(dir, &s));
	s.volume = 15;
	s.repeat = 3;
	CHECK(!state_save(dir, &s));

	remove_dir(dir);
}

static void test_state_skips_paths_with_newlines(void) {
	char dir[64];
	make_dir(dir);
	char a[] = "/x/a.mp3", b[] = "/x/b\nb.mp3", c[] = "/x/c.mp3", d[] = "/x/d.mp3";
	char *paths[] = {a, b, c, d};
	app_state_t s;
	memset(&s, 0, sizeof s);
	snprintf(s.folder, sizeof s.folder, "/x");
	s.paths = paths;
	s.n = 4;
	s.index = 2; /* c: moves to 1 */
	s.shuffle = true;
	s.seed = 7;
	s.shuffle_first = 3; /* d: moves to 2 */
	s.volume = 15;
	CHECK(state_save(dir, &s));
	app_state_t r;
	CHECK(state_load(dir, &r));
	CHECK(r.n == 3);
	if (r.n == 3) CHECK(strcmp(r.paths[1], c) == 0 && strcmp(r.paths[2], d) == 0);
	CHECK(r.index == 1 && r.shuffle_first == 2);
	state_free(&r);

	/* The current track itself unsaveable: the next one, from its start. */
	s.index = 1;
	s.position_ms = 5000;
	CHECK(state_save(dir, &s));
	CHECK(state_load(dir, &r));
	CHECK(r.index == 1 && r.position_ms == 0 && strcmp(r.paths[1], c) == 0);
	state_free(&r);

	/* A folder with a newline cannot be saved. */
	snprintf(s.folder, sizeof s.folder, "/x\ny");
	CHECK(!state_save(dir, &s));

	remove_dir(dir);
}

static void test_state_pick_keeps_the_loaded_queue(void) {
	char dir[64];
	make_dir(dir);
	char a[] = "/x/a.m4b", b[] = "/x/b.m4b", c[] = "/x/c.m4b";
	char *loaded_paths[] = {a, b, c};
	app_state_t loaded = sample(loaded_paths, 3);
	loaded.volume = 20;
	char d[] = "/y/d.mp3";
	char *live_paths[] = {d};
	app_state_t live;
	memset(&live, 0, sizeof live);
	snprintf(live.folder, sizeof live.folder, "/y");
	live.paths = live_paths;
	live.n = 1;
	live.volume = 1;
	app_state_t out;

	/* Nothing queued this session: the loaded queue, with the current volume. */
	state_pick(NULL, &loaded, 55, &out);
	CHECK(out.n == 3 && out.paths == loaded_paths && out.volume == 55);
	CHECK(strcmp(out.folder, loaded.folder) == 0 && out.index == 1 && out.position_ms == 3723456);
	CHECK(out.shuffle && out.seed == 4000000000u && out.shuffle_first == 2 && out.repeat == 2);
	CHECK(loaded.volume == 20); /* the loaded copy is not touched */
	CHECK(state_save(dir, &out));
	app_state_t r;
	CHECK(state_load(dir, &r));
	CHECK(r.n == 3 && r.index == 1 && r.position_ms == 3723456 && r.volume == 55 && strcmp(r.paths[2], c) == 0);
	state_free(&r);

	/* A queue played this session wins. */
	state_pick(&live, &loaded, 55, &out);
	CHECK(out.n == 1 && out.paths == live_paths && out.volume == 55 && strcmp(out.folder, "/y") == 0);

	/* No queue anywhere (or an empty loaded one): volume only. */
	state_pick(NULL, NULL, 15, &out);
	CHECK(out.n == 0 && out.paths == NULL && out.volume == 15 && out.folder[0] == '\0');
	app_state_t none;
	memset(&none, 0, sizeof none);
	state_pick(NULL, &none, 16, &out);
	CHECK(out.n == 0 && out.volume == 16);
	CHECK(state_save(dir, &out));

	remove_dir(dir);
}

/* The origin is opaque text after the folder line; the line is left out when
 * empty or when the text has a newline, and a file without it loads as none. */
static void test_state_origin_roundtrip(void) {
	char dir[64];
	make_dir(dir);
	char a[] = "/lib/a.flac", b[] = "/lib/b.flac", c[] = "/lib/c.flac";
	char *paths[] = {a, b, c};
	app_state_t s = sample(paths, 3);
	snprintf(s.origin, sizeof s.origin, "album 42 ");
	CHECK(state_save(dir, &s));
	char *text = read_text(dir, "state");
	CHECK(text && strstr(text, "\nfolder=/mnt/Mu sic/Bücher\norigin=album 42 \n"));
	free(text);
	app_state_t r;
	CHECK(state_load(dir, &r));
	CHECK(strcmp(r.origin, "album 42 ") == 0);
	state_free(&r);
	remove_dir(dir);
}

static void test_state_origin_absent(void) {
	char dir[64];
	make_dir(dir);
	write_text(dir, "state", VALID);
	app_state_t r;
	CHECK(state_load(dir, &r));
	CHECK(r.origin[0] == '\0');
	state_free(&r);
	remove_dir(dir);
}

static void test_state_origin_newline(void) {
	char dir[64];
	make_dir(dir);
	char a[] = "/lib/a.flac", b[] = "/lib/b.flac", c[] = "/lib/c.flac";
	char *paths[] = {a, b, c};
	app_state_t s = sample(paths, 3);
	snprintf(s.origin, sizeof s.origin, "search 0 10a\nb");
	CHECK(state_save(dir, &s));
	app_state_t r;
	CHECK(state_load(dir, &r));
	CHECK(r.origin[0] == '\0');
	state_free(&r);
	remove_dir(dir);
}

/* A book queue records its key (the relative path of the book's first
 * file); the line is left out for any other queue, and a file without it
 * (written before books) loads as not a book. */
static void test_state_book_key(void) {
	char dir[64];
	make_dir(dir);
	char a[] = "/lib/Audiobooks/Book/part1.m4a", b[] = "/lib/Audiobooks/Book/part2.mp3";
	char *paths[] = {a, b};
	app_state_t s = sample(paths, 2);
	s.shuffle_first = 1;
	snprintf(s.book, sizeof s.book, "Audiobooks/Book/part1.m4a");
	CHECK(state_save(dir, &s));
	char *text = read_text(dir, "state");
	CHECK(text && strstr(text, "\nfolder=/mnt/Mu sic/Bücher\nbook=Audiobooks/Book/part1.m4a\nindex=1\n"));
	free(text);
	app_state_t r;
	CHECK(state_load(dir, &r));
	CHECK(strcmp(r.book, "Audiobooks/Book/part1.m4a") == 0);
	CHECK(r.n == 2 && r.index == 1 && r.position_ms == 3723456 && strcmp(r.folder, s.folder) == 0);
	state_free(&r);
	CHECK(r.book[0] == '\0');

	/* state_pick keeps the key of the queue it picks. */
	app_state_t out;
	state_pick(NULL, &s, 20, &out);
	CHECK(strcmp(out.book, s.book) == 0);
	state_pick(&s, NULL, 20, &out);
	CHECK(strcmp(out.book, s.book) == 0);
	state_pick(NULL, NULL, 20, &out);
	CHECK(out.book[0] == '\0');

	/* Not a book: no line. */
	s.book[0] = '\0';
	CHECK(state_save(dir, &s));
	text = read_text(dir, "state");
	CHECK(text && !strstr(text, "book="));
	free(text);
	CHECK(state_load(dir, &r));
	CHECK(r.book[0] == '\0' && r.n == 2);
	state_free(&r);

	/* A file from before books (no line), and one with an empty line. */
	write_text(dir, "state", VALID);
	memset(&r, 0xAA, sizeof r);
	CHECK(state_load(dir, &r));
	CHECK(r.book[0] == '\0' && r.n == 3 && r.index == 1);
	state_free(&r);
	write_text(dir, "state", "r1player-state 1\nfolder=/x\nbook=\nindex=0\nposition_ms=0\nshuffle=0\nseed=0\n"
							 "shuffle_first=0\nrepeat=0\nvolume=10\ncount=1\npath=/x/a.mp3\nend\n");
	CHECK(state_load(dir, &r));
	CHECK(r.book[0] == '\0' && r.n == 1);
	state_free(&r);
	/* The line belongs after folder: anywhere else the file is invalid. */
	write_text(dir, "state", "r1player-state 1\nfolder=/x\nindex=0\nbook=x/a.mp3\nposition_ms=0\nshuffle=0\nseed=0\n"
							 "shuffle_first=0\nrepeat=0\nvolume=10\ncount=1\npath=/x/a.mp3\nend\n");
	CHECK(!state_load(dir, &r));
	/* A key too long for the field is invalid too. */
	char *longer = NULL;
	CHECK(asprintf(&longer, "r1player-state 1\nfolder=/x\nbook=%0600d\nindex=0\nposition_ms=0\nshuffle=0\nseed=0\n"
							"shuffle_first=0\nrepeat=0\nvolume=10\ncount=1\npath=/x/a.mp3\nend\n", 0) > 0);
	write_text(dir, "state", longer);
	free(longer);
	CHECK(!state_load(dir, &r));

	/* A key with a newline cannot be written: the queue is saved as not a book. */
	snprintf(s.book, sizeof s.book, "Audiobooks/x\ny.mp3");
	CHECK(state_save(dir, &s));
	CHECK(state_load(dir, &r));
	CHECK(r.book[0] == '\0' && r.n == 2);
	state_free(&r);

	remove_dir(dir);
}

/* ---- the play order ------------------------------------------------------ */

/* The text before the order line, for a shuffled file of count 3. */
#define SHUFFLED3 "r1player-state 1\nfolder=/x\nindex=1\nposition_ms=0\nshuffle=1\nseed=5\nshuffle_first=2\n" \
				  "repeat=0\nvolume=10\ncount=3\npath=/x/a.mp3\npath=/x/b.mp3\npath=/x/c.mp3\n"

static void test_state_order_roundtrip(void) {
	char dir[64];
	make_dir(dir);
	char a[] = "/x/a.mp3", b[] = "/x/b.mp3", c[] = "/x/c.mp3", d[] = "/x/d.mp3";
	char *paths[] = {a, b, c, d};
	size_t order[] = {3, 0, 2, 1};
	app_state_t s = sample(paths, 4);
	s.shuffle_first = 3;
	s.order = order;
	CHECK(state_save(dir, &s));
	char *text = read_text(dir, "state");
	CHECK(text && strstr(text, "\npath=/x/d.mp3\norder=3,0,2,1\nend\n"));
	free(text);
	app_state_t r;
	CHECK(state_load(dir, &r));
	CHECK(r.n == 4 && r.shuffle && r.order != NULL);
	if (r.order) {
		for (size_t i = 0; i < 4; i++) CHECK(r.order[i] == order[i]);
	}
	state_free(&r);
	CHECK(r.order == NULL);

	/* Not shuffled: no order line, whatever s.order holds. */
	s.shuffle = false;
	CHECK(state_save(dir, &s));
	text = read_text(dir, "state");
	CHECK(text && !strstr(text, "order="));
	free(text);
	CHECK(state_load(dir, &r));
	CHECK(r.order == NULL && !r.shuffle);
	state_free(&r);

	/* A path that cannot be saved leaves the order, renumbered to the paths kept. */
	char bad[] = "/x/b\nb.mp3";
	paths[1] = bad;
	s.shuffle = true;
	s.index = 0;
	CHECK(state_save(dir, &s));
	text = read_text(dir, "state");
	CHECK(text && strstr(text, "\ncount=3\n") && strstr(text, "\norder=2,0,1\nend\n"));
	free(text);
	CHECK(state_load(dir, &r));
	CHECK(r.n == 3 && r.order && r.order[0] == 2 && r.order[1] == 0 && r.order[2] == 1);
	CHECK(r.shuffle_first == 2);
	state_free(&r);

	/* An order that is not a permutation is not saved. */
	paths[1] = b;
	order[1] = 3;
	CHECK(!state_save(dir, &s));

	remove_dir(dir);
}

/* A file from before the order line (tests/host/check_state_keep.sh's) loads
 * with no order: the seed rebuilds it. */
static void test_state_order_absent_loads_null(void) {
	char dir[64];
	make_dir(dir);
	write_text(dir, "state",
			   "r1player-state 1\nfolder=/fix\nindex=1\nposition_ms=500\nshuffle=1\nseed=77\nshuffle_first=1\n"
			   "repeat=2\nvolume=30\ncount=3\npath=/fix/album_1.flac\npath=/fix/album_2.flac\n"
			   "path=/fix/album_3.flac\nend\n");
	app_state_t r;
	memset(&r, 0xAA, sizeof r);
	CHECK(state_load(dir, &r));
	CHECK(r.n == 3 && r.shuffle && r.seed == 77 && r.shuffle_first == 1 && r.order == NULL);
	state_free(&r);
	remove_dir(dir);
}

static void test_state_order_bad_refused(void) {
	char dir[64];
	make_dir(dir);
	app_state_t r;
	/* The good one first, so the failures below are about the line. */
	write_text(dir, "state", SHUFFLED3 "order=2,0,1\nend\n");
	CHECK(state_load(dir, &r));
	CHECK(r.order && r.order[0] == 2 && r.order[1] == 0 && r.order[2] == 1);
	state_free(&r);

	const char *bad[] = {
		"order=0,0,1\n", /* a repeat */
		"order=0,1\n",	 /* too few */
		"order=0,1,3\n", /* out of range */
		"order=0,1,2,0\n", "order=\n", "order=0,,1\n", "order=0,1,2,\n", "order=0, 1,2\n", "order=+0,1,2\n",
		"order=0,1,99999999999999999999999\n",
	};
	for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
		char *text = NULL;
		CHECK(asprintf(&text, SHUFFLED3 "%send\n", bad[i]) > 0);
		write_text(dir, "state", text);
		free(text);
		memset(&r, 0xAA, sizeof r);
		bool ok = state_load(dir, &r);
		CHECK(!ok);
		if (ok) {
			fprintf(stderr, "loaded: %s", bad[i]);
			state_free(&r);
		} else {
			CHECK(r.order == NULL && r.paths == NULL);
		}
	}

	/* Only a shuffled queue has one, and only before `end`. */
	write_text(dir, "state", "r1player-state 1\nfolder=/x\nindex=0\nposition_ms=0\nshuffle=0\nseed=0\nshuffle_first=0\n"
							 "repeat=0\nvolume=10\ncount=2\npath=/x/a.mp3\npath=/x/b.mp3\norder=1,0\nend\n");
	CHECK(!state_load(dir, &r));
	write_text(dir, "state", SHUFFLED3 "end\norder=2,0,1\n");
	CHECK(!state_load(dir, &r));

	remove_dir(dir);
}

static bool same_path(const char *a, const char *b) {
	return a && b && strcmp(a, b) == 0;
}

static void test_state_from_queue_compacts(void) {
	char a[] = "/q/a", b[] = "/q/b", c[] = "/q/c", d[] = "/q/d", e[] = "/q/e", f[] = "/q/f";
	char *paths[] = {a, b, c, d, e, f};
	playqueue_t q;
	pq_init(&q, 6, 0);
	pq_set_shuffle(&q, true, 7, 0);
	pq_jump(&q, 2);
	size_t cur = pq_current(&q);
	CHECK(cur != 1 && cur != 4); /* seed 7's order puts neither third */
	CHECK(pq_remove(&q, pq_find(&q, 1)));
	CHECK(pq_remove(&q, pq_find(&q, 4)));
	CHECK(pq_move(&q, 3, 0));
	CHECK(pq_current(&q) == cur);

	app_state_t s;
	memset(&s, 0, sizeof s);
	s.position_ms = 4000;
	CHECK(state_from_queue(&s, paths, &q, cur));
	CHECK(s.n == 4);
	if (s.n == 4) {
		/* The list order, without the removed tracks. */
		CHECK(s.paths[0] == a && s.paths[1] == c && s.paths[2] == d && s.paths[3] == f);
		CHECK(s.index < 4 && s.paths[s.index] == paths[cur]);
		CHECK(s.position_ms == 4000);
		CHECK(s.shuffle && s.seed == 7 && s.order);
		/* Walking the saved order gives the queue's play order. */
		for (size_t i = 0; s.order && i < 4; i++)
			CHECK(s.order[i] < 4 && same_path(s.paths[s.order[i]], paths[q.order[i]]));
		CHECK(s.order && s.shuffle_first == s.order[0]);
	}

	/* It saves, and loads back as the same queue. */
	char dir[64];
	make_dir(dir);
	s.volume = 20;
	CHECK(state_save(dir, &s));
	app_state_t r;
	CHECK(state_load(dir, &r));
	CHECK(r.n == 4 && r.order && r.index == s.index);
	for (size_t i = 0; r.order && i < 4; i++) CHECK(same_path(r.paths[r.order[i]], paths[q.order[i]]));
	state_free(&r);
	remove_dir(dir);
	state_queue_free(&s);
	CHECK(s.paths == NULL && s.order == NULL && s.n == 0);

	/* A current track no longer in the queue: the queue's own current one,
	 * from its start. */
	s.position_ms = 4000;
	CHECK(state_from_queue(&s, paths, &q, 1));
	CHECK(s.n == 4 && s.paths[s.index] == paths[cur] && s.position_ms == 0);
	state_queue_free(&s);

	/* An empty queue has nothing to save. */
	playqueue_t empty;
	pq_init(&empty, 0, 0);
	CHECK(!state_from_queue(&s, paths, &empty, 0));
	CHECK(s.paths == NULL && s.order == NULL && s.n == 0);
	pq_free(&q);
}

static void test_state_from_queue_unshuffled_move(void) {
	char a[] = "/q/a", b[] = "/q/b", c[] = "/q/c", d[] = "/q/d";
	char *paths[] = {a, b, c, d};
	playqueue_t q;
	pq_init(&q, 4, 0);
	CHECK(pq_move(&q, 3, 0));
	app_state_t s;
	memset(&s, 0, sizeof s);
	s.seed = 9;
	s.shuffle_first = 3;
	CHECK(state_from_queue(&s, paths, &q, 0));
	CHECK(s.n == 4 && s.order == NULL && !s.shuffle && s.shuffle_first == 0);
	if (s.n == 4) CHECK(s.paths[0] == d && s.paths[1] == a && s.paths[2] == b && s.paths[3] == c);
	CHECK(s.index == 1);
	state_queue_free(&s);
	pq_free(&q);
}

/* Loads dir and returns the position read (UINT64_MAX when the state does not load). */
static uint64_t loaded_position(const char *dir) {
	app_state_t r;
	if (!state_load(dir, &r)) return UINT64_MAX;
	uint64_t ms = r.position_ms;
	state_free(&r);
	return ms;
}

static void test_state_position_roundtrip(void) {
	char dir[64];
	make_dir(dir);
	char a[] = "/m/a.flac", b[] = "/m/b.flac", c[] = "/m/c.flac";
	char *paths[] = {a, b, c};
	app_state_t s = sample(paths, 3); /* index 1 at 3723456 */
	CHECK(state_save(dir, &s));
	CHECK(state_save_position(dir, 1, b, 3753456, 37));
	app_state_t r;
	CHECK(state_load(dir, &r));
	CHECK(r.position_ms == 3753456); /* the newer place */
	CHECK(r.index == 1 && r.n == 3 && r.volume == 37); /* the rest is the state's */
	state_free(&r);
	/* A later one replaces it. */
	CHECK(state_save_position(dir, 1, b, 3783456, 37));
	CHECK(loaded_position(dir) == 3783456);
	/* A full save holds the place itself: the position file goes. */
	s.position_ms = 1000;
	CHECK(state_save(dir, &s));
	CHECK(loaded_position(dir) == 1000);
	char *left = read_text(dir, "position");
	CHECK(left == NULL);
	free(left);
	/* Not written: an empty path or one with a newline. */
	char nl[] = "/m/b\n.flac";
	CHECK(!state_save_position(dir, 1, "", 5, 37));
	CHECK(!state_save_position(dir, 1, nl, 5, 37));
	CHECK(loaded_position(dir) == 1000);
	remove_dir(dir);
}

/* A position file that cannot be removed (here a directory) fails the full save before the state is
 * written: the old state stays, still with the place written for it. */
static void test_state_save_fails_when_position_stays(void) {
	char dir[64];
	make_dir(dir);
	char a[] = "/m/a.flac", b[] = "/m/b.flac", c[] = "/m/c.flac";
	char *paths[] = {a, b, c};
	app_state_t s = sample(paths, 3); /* index 1 at 3723456, volume 37 */
	CHECK(state_save(dir, &s));
	char position[600], inside[700];
	snprintf(position, sizeof position, "%s/position", dir);
	CHECK(mkdir(position, 0700) == 0);
	snprintf(inside, sizeof inside, "%s/x", position);
	FILE *f = fopen(inside, "w");
	CHECK(f != NULL);
	if (f) fclose(f);

	s.volume = 80;
	s.position_ms = 1000;
	CHECK(!state_save(dir, &s));
	app_state_t r;
	CHECK(state_load(dir, &r));
	CHECK(r.volume == 37 && r.position_ms == 3723456); /* the old state, whole */
	state_free(&r);
	struct stat st;
	CHECK(stat(position, &st) == 0 && S_ISDIR(st.st_mode));
	char tmp[600];
	snprintf(tmp, sizeof tmp, "%s/state.tmp", dir);
	CHECK(stat(tmp, &st) != 0); /* nothing begun */
	remove_dir(dir);
}

static void test_state_position_stale_ignored(void) {
	char dir[64];
	make_dir(dir);
	char a[] = "/m/a.flac", b[] = "/m/b.flac", c[] = "/m/c.flac";
	char *paths[] = {a, b, c};
	app_state_t s = sample(paths, 3); /* index 1 at 3723456 */
	CHECK(state_save(dir, &s));
	/* The same index of another queue. */
	CHECK(state_save_position(dir, 1, "/other/b.flac", 5000, 80));
	app_state_t r;
	CHECK(state_load(dir, &r));
	CHECK(r.index == 1 && r.position_ms == 3723456 && r.volume == 37);
	state_free(&r);
	/* An index beyond the queue. */
	CHECK(state_save_position(dir, 7, b, 5000, 80));
	CHECK(loaded_position(dir) == 3723456);
	remove_dir(dir);
}

/* A track change writes the place only: the file's track, not the state's, is the one to resume. */
static void test_state_position_moves_to_another_track(void) {
	char dir[64];
	make_dir(dir);
	char a[] = "/m/a.flac", b[] = "/m/b.flac", c[] = "/m/c.flac";
	char *paths[] = {a, b, c};
	app_state_t s = sample(paths, 3); /* index 1 at 3723456 */
	CHECK(state_save(dir, &s));
	CHECK(state_save_position(dir, 2, c, 5000, 37));
	app_state_t r;
	CHECK(state_load(dir, &r));
	CHECK(r.index == 2 && r.position_ms == 5000 && r.n == 3 && r.shuffle_first == 2);
	state_free(&r);
	remove_dir(dir);
}

/* A volume change writes the place only too; a file from before the line leaves the state's. */
static void test_state_position_volume(void) {
	char dir[64];
	make_dir(dir);
	char a[] = "/m/a.flac", b[] = "/m/b.flac", c[] = "/m/c.flac";
	char *paths[] = {a, b, c};
	app_state_t s = sample(paths, 3); /* index 1, volume 37 */
	CHECK(state_save(dir, &s));
	CHECK(state_save_position(dir, 1, b, 5000, 80));
	app_state_t r;
	CHECK(state_load(dir, &r));
	CHECK(r.volume == 80 && r.position_ms == 5000);
	state_free(&r);

	write_text(dir, "position", "r1player-position 1\nindex=2\npath=/m/c.flac\nposition_ms=6000\nend\n");
	CHECK(state_load(dir, &r));
	CHECK(r.volume == 37 && r.index == 2 && r.position_ms == 6000);
	state_free(&r);

	/* Out of range: the whole file is damaged. */
	write_text(dir, "position", "r1player-position 1\nindex=2\npath=/m/c.flac\nposition_ms=6000\nvolume=101\nend\n");
	CHECK(state_load(dir, &r));
	CHECK(r.volume == 37 && r.index == 1 && r.position_ms == 3723456);
	state_free(&r);
	remove_dir(dir);
}

/* Equal keys say the state file needs no rewrite: every field it holds but the place and the volume counts. */
static void test_state_queue_key(void) {
	char a[] = "/m/a.flac", b[] = "/m/b.flac", c[] = "/m/c.flac", d[] = "/m/d.flac", nl[] = "/m/b\n.flac";
	char *paths[] = {a, b, c};
	size_t order[] = {2, 0, 1}, other[] = {2, 1, 0};
	app_state_t base = sample(paths, 3);
	base.order = order;
	uint32_t key = state_queue_key(&base);
	CHECK(key != 0);

	app_state_t s = base;
	s.index = 2;
	s.position_ms = 1;
	s.volume = 80;
	CHECK(state_queue_key(&s) == key); /* the place and the volume */

	s = base; snprintf(s.folder, sizeof s.folder, "/other"); CHECK(state_queue_key(&s) != key);
	s = base; snprintf(s.origin, sizeof s.origin, "albums"); CHECK(state_queue_key(&s) != key);
	s = base; snprintf(s.book, sizeof s.book, "x/a.m4b"); CHECK(state_queue_key(&s) != key);
	s = base; s.n = 2; CHECK(state_queue_key(&s) != key);
	s = base; s.shuffle = false; CHECK(state_queue_key(&s) != key);
	s = base; s.seed = 1; CHECK(state_queue_key(&s) != key);
	s = base; s.shuffle_first = 1; CHECK(state_queue_key(&s) != key);
	s = base; s.repeat = 0; CHECK(state_queue_key(&s) != key);
	s = base; s.order = NULL; CHECK(state_queue_key(&s) != key);
	s = base; s.order = other; CHECK(state_queue_key(&s) != key);

	char *changed[] = {a, d, c};
	s = base; s.paths = changed; CHECK(state_queue_key(&s) != key);
	/* The same strings run together another way are another list. */
	char x1[] = "/m/ab", x2[] = "c", y1[] = "/m/a", y2[] = "bc";
	char *xs[] = {x1, x2}, *ys[] = {y1, y2};
	app_state_t px = sample(xs, 2), py = sample(ys, 2);
	CHECK(state_queue_key(&px) != state_queue_key(&py));
	/* A path the file leaves out renumbers it: no key, so no place-only save. */
	char *with_nl[] = {a, nl, c};
	s = base; s.paths = with_nl; CHECK(state_queue_key(&s) == 0);
}

static void test_state_position_missing_or_damaged_ignored(void) {
	char dir[64];
	make_dir(dir);
	char a[] = "/m/a.flac", b[] = "/m/b.flac", c[] = "/m/c.flac";
	char *paths[] = {a, b, c};
	app_state_t s = sample(paths, 3); /* index 1 at 3723456 */
	CHECK(state_save(dir, &s));
	CHECK(loaded_position(dir) == 3723456); /* none */
	static const char *const damaged[] = {
		"",
		"garbage\n",
		"r1player-position 2\nindex=1\npath=/m/b.flac\nposition_ms=5000\nend\n",  /* another format */
		"r1player-position 1\nindex=1\npath=/m/b.flac\nposition_ms=5000\n",       /* no end */
		"r1player-position 1\nindex=1\npath=/m/b.flac\nposition_ms=50",          /* cut short */
		"r1player-position 1\nindex=1\npath=/m/b.flac\nposition_ms=-5\nend\n",   /* not a number */
		"r1player-position 1\nindex=1\npath=/m/b.flac\nposition_ms=5x\nend\n",
		"r1player-position 1\nindex=1\nposition_ms=5000\nend\n",                 /* no path */
		"r1player-position 1\npath=/m/b.flac\nindex=1\nposition_ms=5000\nend\n", /* out of order */
		"r1player-position 1\nindex=1\npath=/m/b.flac\nposition_ms=5000\nend\nmore\n",
	};
	for (size_t i = 0; i < sizeof damaged / sizeof *damaged; i++) {
		write_text(dir, "position", damaged[i]);
		CHECK(loaded_position(dir) == 3723456);
	}
	/* The same, whole: it applies (so the cases above fail on their damage). */
	write_text(dir, "position", "r1player-position 1\nindex=1\npath=/m/b.flac\nposition_ms=5000\nend\n");
	CHECK(loaded_position(dir) == 5000);
	/* A damaged state file is refused, position file or not. */
	write_text(dir, "state", "r1player-state 1\n");
	CHECK(loaded_position(dir) == UINT64_MAX);
	remove_dir(dir);
}

/* The writer thread leaves what state_save_position leaves, and says when it could not. */
static void test_state_writer_same_file(void) {
	char dir[64], other[64];
	make_dir(dir);
	make_dir(other);
	CHECK(!state_save_position_async(dir, 1, "/m/b.flac", 5, 37)); /* no thread yet: the caller writes */
	CHECK(state_writer_start());
	CHECK(state_save_position_async(dir, 1, "/m/b.flac", 5000, 37));
	CHECK(state_save_position_async(dir, 1, "/m/b.flac", 3753456, 37)); /* the newer one is what ends up there */
	state_writer_wait();
	CHECK(state_save_position(other, 1, "/m/b.flac", 3753456, 37));
	char *got = read_text(dir, "position"), *want = read_text(other, "position");
	CHECK(got && want && strcmp(got, want) == 0);
	free(got);
	free(want);
	CHECK(!state_writer_failed());
	/* What state_save_position refuses is not queued. */
	CHECK(!state_save_position_async(dir, 1, "", 5, 37));
	CHECK(!state_save_position_async(dir, 1, "/m/b\n.flac", 5, 37));
	/* A write that fails is told, once. */
	char gone[80];
	snprintf(gone, sizeof gone, "%s/no/such/dir", dir);
	CHECK(state_save_position_async(gone, 1, "/m/b.flac", 5, 37));
	state_writer_wait();
	CHECK(state_writer_failed());
	CHECK(!state_writer_failed());
	/* The stop writes what is queued. */
	CHECK(state_save_position_async(dir, 1, "/m/b.flac", 42, 37));
	state_writer_stop();
	got = read_text(dir, "position");
	CHECK(got && strstr(got, "position_ms=42\n"));
	free(got);
	CHECK(!state_save_position_async(dir, 1, "/m/b.flac", 5, 37)); /* stopped */
	state_writer_wait(); /* returns */
	remove_dir(dir);
	remove_dir(other);
}

/* A whole state by the thread is the file state_save leaves (s gone meanwhile), a place queued after it lands after it,
 * and one queued before it goes: the new state holds its own. */
static void test_state_writer_whole_state(void) {
	char dir[64], other[64];
	make_dir(dir);
	make_dir(other);
	char a[] = "/m/a.flac", b[] = "/m/b\n.flac", c[] = "/m/c.flac";
	char *paths[] = {a, b, c};
	size_t order[] = {2, 1, 0};
	app_state_t s = {.folder = "F", .origin = "o:1", .paths = paths, .n = 3, .index = 2, .position_ms = 9000,
					 .shuffle = true, .seed = 7, .shuffle_first = 2, .repeat = 2, .volume = 12, .order = order};
	CHECK(!state_save_async(dir, &s)); /* no thread */
	CHECK(state_save(other, &s));
	CHECK(state_writer_start());
	CHECK(state_save_position_async(dir, 0, "/m/old.flac", 1, 1));
	CHECK(state_save_async(dir, &s));
	a[3] = c[3] = 'x'; /* the caller's own again */
	state_writer_wait();
	a[3] = 'a', c[3] = 'c';
	char *got = read_text(dir, "state"), *want = read_text(other, "state");
	CHECK(got && want && strcmp(got, want) == 0);
	free(got);
	free(want);
	CHECK(loaded_position(dir) == 9000);
	CHECK(state_save_async(dir, &s));
	CHECK(state_save_position_async(dir, 1, "/m/c.flac", 9500, 12)); /* numbered as in the file, without b */
	state_writer_wait();
	CHECK(loaded_position(dir) == 9500);
	CHECK(!state_writer_failed());
	/* A state that cannot be written: told, and a place of it is not left behind. */
	char gone[80], blocked[80];
	snprintf(gone, sizeof gone, "%s/f", dir);
	snprintf(blocked, sizeof blocked, "%s/state.tmp", gone);
	CHECK(mkdir(gone, 0755) == 0 && mkdir(blocked, 0755) == 0);
	CHECK(state_save_async(gone, &s));
	state_writer_wait();
	CHECK(state_writer_failed());
	/* What state_save refuses is refused here; the stop writes what is queued. */
	s.volume = 101;
	CHECK(!state_save_async(dir, &s));
	s.volume = 13;
	CHECK(state_save_async(dir, &s));
	state_writer_stop();
	got = read_text(dir, "state");
	CHECK(got && strstr(got, "volume=13\n"));
	free(got);
	CHECK(!state_save_async(dir, &s));
	remove_dir(dir);
	remove_dir(other);
}

/* settings.ini through the thread: a run of sets is there within two seconds, and the stop writes what waits. */
static void test_state_writer_prefs(void) {
	char dir[64];
	make_dir(dir);
	CHECK(prefs_load(dir));
	CHECK(state_writer_start());
	CHECK(prefs_defer(state_writer_prefs));
	for (int i = 0; i <= 100; i++) {
		char v[8];
		snprintf(v, sizeof v, "%d", i);
		CHECK(prefs_set("level", v));
	}
	char *got = NULL;
	for (int i = 0; i < 200 && !got; i++) {
		usleep(10000);
		got = read_text(dir, "settings.ini");
	}
	CHECK(got && strcmp(got, "level=100\n") == 0);
	free(got);
	CHECK(prefs_set("level", "5"));
	state_writer_stop();
	got = read_text(dir, "settings.ini");
	CHECK(got && strcmp(got, "level=5\n") == 0);
	free(got);
	CHECK(prefs_set("level", "6")); /* the thread gone: written here */
	got = read_text(dir, "settings.ini");
	CHECK(got && strcmp(got, "level=6\n") == 0);
	free(got);
	CHECK(prefs_defer(NULL));
	CHECK(prefs_load("/proc/r1prefs-cannot-be-made/sub"));
	remove_dir(dir);
}

void run_state_tests(void) {
	RUN(test_state_pick_keeps_the_loaded_queue);
	RUN(test_state_roundtrip);
	RUN(test_state_ignores_garbage_and_partial);
	RUN(test_state_save_is_atomic_on_rename_failure);
	RUN(test_state_volume_range);
	RUN(test_state_skips_paths_with_newlines);
	RUN(test_state_book_key);
	RUN(test_state_origin_roundtrip);
	RUN(test_state_origin_absent);
	RUN(test_state_origin_newline);
	RUN(test_state_order_roundtrip);
	RUN(test_state_order_absent_loads_null);
	RUN(test_state_order_bad_refused);
	RUN(test_state_from_queue_compacts);
	RUN(test_state_from_queue_unshuffled_move);
	RUN(test_state_position_roundtrip);
	RUN(test_state_save_fails_when_position_stays);
	RUN(test_state_position_stale_ignored);
	RUN(test_state_position_moves_to_another_track);
	RUN(test_state_position_volume);
	RUN(test_state_queue_key);
	RUN(test_state_position_missing_or_damaged_ignored);
	RUN(test_state_writer_same_file);
	RUN(test_state_writer_whole_state);
	RUN(test_state_writer_prefs);
}
