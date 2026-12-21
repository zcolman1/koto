#include "src/app/spotify.h"
#include "test.h"

#include <ctype.h>
#include <string.h>

#define MIN 60000u

static void test_sp_idle_stop_due(void) {
	uint64_t t0 = 1000;
	CHECK(!sp_idle_stop_due(t0, t0 + 5 * MIN - 1000, false, false)); /* 4:59 */
	CHECK(sp_idle_stop_due(t0, t0 + 5 * MIN, false, false));		   /* 5:00 */
	CHECK(sp_idle_stop_due(t0, t0 + 9 * MIN, false, false));
	CHECK(!sp_idle_stop_due(t0, t0 + 9 * MIN, true, false)); /* a page shows */
	CHECK(!sp_idle_stop_due(t0, t0 + 9 * MIN, false, true)); /* a Spotify track plays */
	CHECK(!sp_idle_stop_due(t0, t0 + 9 * MIN, true, true));
	CHECK(!sp_idle_stop_due(t0, t0, false, false)); /* just used */
}

static void test_sp_list_stale(void) {
	CHECK(!sp_list_stale(5000, 5000 + 10 * MIN - 1000)); /* 9:59 */
	CHECK(sp_list_stale(5000, 5000 + 10 * MIN));		  /* 10:00 */
	CHECK(sp_list_stale(5000, 5000 + 30 * MIN));
	CHECK(sp_list_stale(0, 2 * MIN)); /* made old (a refresh, a like) in the R1's first 10 minutes */
}

static void test_sp_refusal_streak(void) {
	CHECK(sp_refusal_streak(0, true) == 1);
	CHECK(sp_refusal_streak(1, true) == 2);
	CHECK(sp_refusal_streak(2, true) == 3);
	CHECK(sp_refusal_streak(2, false) == 0);
	CHECK(sp_refusal_streak(0, false) == 0);
}

static void test_sp_second_loss(void) {
	CHECK(sp_second_loss(10000, 10000 + 59000));
	CHECK(!sp_second_loss(10000, 10000 + 61000));
	CHECK(!sp_second_loss(0, 5000)); /* never lost before */
	CHECK(!sp_second_loss(0, 100000));
}

static void test_sp_meta_line(void) {
	sp_meta_t m;
	memset(&m, 0, sizeof m);
	strcpy(m.path, "spotify:track:0000000000000000000t01");
	strcpy(m.title, "A\tTitle\nwith tab");
	strcpy(m.artist, "Tester");
	strcpy(m.album, "Singles");
	strcpy(m.artist_id, "0000000000000000000r01");
	strcpy(m.album_id, "0000000000000000000a01");
	m.duration_ms = 3000;
	strcpy(m.cover, "a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1");
	char line[1024];
	size_t n = sp_meta_format(&m, line, sizeof line);
	CHECK(n > 0 && line[n - 1] == '\n');
	CHECK(n > 0 && memchr(line, '\n', n) == line + n - 1); /* the one newline is the end */
	line[n - 1] = '\0';
	sp_meta_t r;
	CHECK(sp_meta_parse(line, &r));
	CHECK(strcmp(r.path, m.path) == 0);
	CHECK(strcmp(r.title, "A Title with tab") == 0);
	CHECK(strcmp(r.artist, "Tester") == 0 && strcmp(r.album, "Singles") == 0);
	CHECK(r.duration_ms == 3000);
	CHECK(strcmp(r.cover, m.cover) == 0);
	CHECK(strcmp(r.album_id, m.album_id) == 0);
	CHECK(strcmp(r.artist_id, m.artist_id) == 0);
	char previous[] = "spotify:track:abc\tT\tA\tB\t1000\tcover\talbum";
	CHECK(sp_meta_parse(previous, &r) && !r.artist_id[0] && !strcmp(r.album_id, "album"));
	char old[] = "spotify:track:abc\tT\tA\tB\t1000\tcover";
	CHECK(sp_meta_parse(old, &r) && !r.album_id[0] && !strcmp(r.cover, "cover"));
	char small[16];
	CHECK(sp_meta_format(&m, small, sizeof small) == 0); /* no room: nothing */
	char bad1[] = "spotify:track:x\tonly\tthree";
	CHECK(!sp_meta_parse(bad1, &r));
	char bad2[] = "/music/a.flac\tT\tA\tB\t1000\t";
	CHECK(!sp_meta_parse(bad2, &r)); /* not a Spotify path */
	char empty_cover[] = "spotify:track:abc\tT\tA\tB\t1000\t";
	CHECK(sp_meta_parse(empty_cover, &r) && r.cover[0] == '\0' && r.duration_ms == 1000);
}

static void test_sp_cache_evict(void) {
	size_t sizes[4] = {3000, 2000, 1500, 0};
	uint64_t used[4] = {5, 1, 9, 0};
	bool ev[4];
	CHECK(!sp_cache_evict(sizes, used, 4, 4, 6500, ev)); /* 6500 fits */
	/* over by 500: the least recently used (slot 1) goes first, and only it */
	CHECK(sp_cache_evict(sizes, used, 4, 4, 6000, ev));
	CHECK(!ev[0] && ev[1] && !ev[2] && !ev[3]);
	/* the list just filled (slot 1) is kept even when it is the oldest: the next oldest goes */
	CHECK(sp_cache_evict(sizes, used, 4, 1, 4000, ev));
	CHECK(ev[0] && !ev[1] && !ev[2]);
	/* one list over the budget stays alone */
	size_t big[3] = {7000, 100, 100};
	uint64_t u2[3] = {1, 2, 3};
	CHECK(sp_cache_evict(big, u2, 3, 0, 6000, ev));
	CHECK(!ev[0] && ev[1] && ev[2]);
	CHECK(!sp_cache_evict(big, u2, 1, 0, 6000, ev) && !ev[0]); /* alone: nothing to free */
}

static void test_spotify_path(void) {
	CHECK(spotify_path("spotify:track:0000000000000000000t01"));
	CHECK(!spotify_path("/data/mnt/sd_0/a.flac"));
	CHECK(!spotify_path("spotify:album:x"));
	CHECK(spotify_path("tidal:track:77"));
	CHECK(!spotify_path(NULL));
}

static void test_sp_cover_key(void) {
	/* Spotify's image ids share their first 16 digits (the kind: 300 px album covers here) */
	char a[17], b[17], c[17];
	sp_cover_key("ab67616d00001e02c6b31d9de8df2fe2a1a2e6c4", a);
	sp_cover_key("ab67616d00001e0279f9dfa59a6f2a3f8fa2ecb1", b);
	sp_cover_key("AB67616D00001E02C6B31D9DE8DF2FE2A1A2E6C4", c);
	CHECK(a[0] == 'S' && strlen(a) == 16 && b[0] == 'S' && strlen(b) == 16);
	CHECK(strcmp(a, b) != 0);
	CHECK(strcmp(a, c) == 0); /* case does not matter */
	for (int i = 1; i < 16; i++) CHECK(isxdigit((unsigned char)a[i]) && !isupper((unsigned char)a[i]));
	sp_cover_key("ab67616d", a);
	CHECK(a[0] == '\0');
	sp_cover_key(NULL, a);
	CHECK(a[0] == '\0');
}

void run_spotify_tests(void) {
	RUN(test_sp_idle_stop_due);
	RUN(test_sp_list_stale);
	RUN(test_sp_refusal_streak);
	RUN(test_sp_second_loss);
	RUN(test_sp_meta_line);
	RUN(test_sp_cache_evict);
	RUN(test_spotify_path);
	RUN(test_sp_cover_key);
}
