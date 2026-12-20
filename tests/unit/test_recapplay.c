#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "src/library/library.h"
#include "src/library/userdata.h"
#include "src/ui/recapplay.h"
#include "tests/unit/test.h"

typedef struct {
	char dir[64], root[96], db[128], udir[96], pl[256];
	library_t *lib;
	userdata_t *ud;
} env_t;

static void touch(const env_t *e, const char *rel) {
	char p[256];
	snprintf(p, sizeof p, "%s/%s", e->root, rel);
	FILE *f = fopen(p, "wb");
	CHECK(f != NULL);
	if (f) {
		fputs("x", f);
		fclose(f);
	}
}

static void log_play(env_t *e, const char *rel, int times) {
	ud_play_t lg;
	memset(&lg, 0, sizeof lg);
	strcpy(lg.day, "2026-10-15");
	snprintf(lg.title, sizeof lg.title, "%s", rel);
	strcpy(lg.artist, "A");
	strcpy(lg.album, "B");
	strcpy(lg.album_identity, "B");
	lg.duration_ms = 1000;
	for (int i = 0; i < times; i++) CHECK(userdata_played(e->ud, rel, 1792000000 + i, &lg));
}

static void env_init(env_t *e) {
	strcpy(e->dir, "/tmp/r1rpXXXXXX");
	CHECK(mkdtemp(e->dir) != NULL);
	snprintf(e->root, sizeof e->root, "%s/Music", e->dir);
	snprintf(e->db, sizeof e->db, "%s/state/library.db", e->dir);
	snprintf(e->udir, sizeof e->udir, "%s/ud", e->dir);
	snprintf(e->pl, sizeof e->pl, "%s/Playlists/Top 100 \xC2\xB7 October 2026.m3u8", e->root);
	CHECK(mkdir(e->root, 0755) == 0);
	touch(e, "a.flac");
	touch(e, "b.flac");
	touch(e, "c.flac");
	char err[256] = "";
	e->lib = library_open(e->root, e->db, err, sizeof err);
	CHECK(e->lib != NULL);
	bool r = true;
	e->ud = userdata_open(e->udir, &r);
	CHECK(e->ud != NULL);
	log_play(e, "a.flac", 1);
	log_play(e, "b.flac", 3);
	log_play(e, "c.flac", 2);
}

static void env_free(env_t *e) {
	userdata_close(e->ud);
	library_close(e->lib);
	char cmd[128];
	snprintf(cmd, sizeof cmd, "rm -rf '%s'", e->dir);
	CHECK(system(cmd) == 0);
}

static char *slurp(const char *path) {
	FILE *f = fopen(path, "rb");
	if (!f) return NULL;
	char *buf = calloc(1, 4096);
	size_t n = fread(buf, 1, 4095, f);
	buf[n] = '\0';
	fclose(f);
	return buf;
}

/* The order of the entries' first letters: "bca" */
static void letters(const char *text, char *out) {
	size_t k = 0;
	for (const char *l = strstr(text, "\n../"); l; l = strstr(l + 1, "\n../")) out[k++] = l[4];
	out[k] = '\0';
}

static const recap_period_t OCT = {2026, 10};

static void test_recap_playlist_made(void) {
	env_t e;
	env_init(&e);
	int64_t id = -1;
	CHECK(recap_make_playlist(e.lib, e.ud, OCT, &id) == RECAP_PL_MADE);
	CHECK(id != 0);
	char *t = slurp(e.pl);
	CHECK(t != NULL);
	if (t) {
		char o[8];
		letters(t, o);
		CHECK(strcmp(o, "bca") == 0);
	}
	free(t);
	env_free(&e);
}

static void test_recap_playlist_skips_missing(void) {
	env_t e;
	env_init(&e);
	char p[256];
	snprintf(p, sizeof p, "%s/c.flac", e.root);
	CHECK(unlink(p) == 0);
	int64_t id = -1;
	CHECK(recap_make_playlist(e.lib, e.ud, OCT, &id) == RECAP_PL_MADE);
	char *t = slurp(e.pl);
	CHECK(t != NULL);
	if (t) {
		char o[8];
		letters(t, o);
		CHECK(strcmp(o, "ba") == 0);
	}
	free(t);
	env_free(&e);
}

static void test_recap_playlist_exists(void) {
	env_t e;
	env_init(&e);
	int64_t id = -1;
	CHECK(recap_make_playlist(e.lib, e.ud, OCT, &id) == RECAP_PL_MADE);
	char *before = slurp(e.pl);
	log_play(&e, "a.flac", 10); /* the ranking changes; the copy does not */
	int64_t id2 = -1;
	CHECK(recap_make_playlist(e.lib, e.ud, OCT, &id2) == RECAP_PL_EXISTS);
	char *after = slurp(e.pl);
	CHECK(before && after && strcmp(before, after) == 0);
	free(before);
	free(after);
	env_free(&e);
}

static void test_recap_playlist_empty(void) {
	env_t e;
	env_init(&e);
	const char *names[3] = {"a", "b", "c"};
	for (int i = 0; i < 3; i++) {
		char p[256];
		snprintf(p, sizeof p, "%s/%s.flac", e.root, names[i]);
		CHECK(unlink(p) == 0);
	}
	int64_t id = -1;
	CHECK(recap_make_playlist(e.lib, e.ud, OCT, &id) == RECAP_PL_EMPTY);
	CHECK(access(e.pl, F_OK) != 0);
	env_free(&e);
}

void run_recapplay_tests(void) {
	RUN(test_recap_playlist_made);
	RUN(test_recap_playlist_skips_missing);
	RUN(test_recap_playlist_exists);
	RUN(test_recap_playlist_empty);
}
