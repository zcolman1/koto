#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "src/ui/libshuffle.h"
#include "test.h"

/* The album a track number belongs to, for counts. */
static size_t album_of(const size_t *counts, size_t n, size_t track) {
	size_t a = 0, base = 0;
	while (a < n && track >= base + counts[a]) base += counts[a++];
	return a;
}

static void test_album_blocks_every_track_once_and_contiguous(void) {
	const size_t counts[] = {3, 1, 5, 2, 4, 6, 1};
	enum { N = 7, TOTAL = 22 };
	for (uint32_t seed = 1; seed <= 20; seed++) {
		size_t out[TOTAL];
		CHECK(album_blocks(counts, N, seed, out) == TOTAL);
		bool seen[TOTAL] = {false};
		for (size_t i = 0; i < TOTAL; i++) {
			CHECK(out[i] < TOTAL && !seen[out[i]]);
			seen[out[i]] = true;
		}
		/* each album is one run, its tracks ascending */
		size_t i = 0;
		while (i < TOTAL) {
			size_t a = album_of(counts, N, out[i]);
			for (size_t k = 1; k < counts[a]; k++) {
				CHECK(i + k < TOTAL);
				CHECK(out[i + k] == out[i] + k);
			}
			i += counts[a];
		}
	}
}

/* Whole albums at random, stopping once their tracks reach the limit. */
static void test_albums_pick_stops_at_the_limit(void) {
	size_t counts[10] = {4, 4, 4, 4, 4, 4, 4, 4, 4, 4}, out[10];
	size_t n = albums_pick(counts, 10, 3, 10, out);
	CHECK(n == 3); /* 4 + 4 + 4 reaches 10 */
	bool seen[10] = {false};
	for (size_t i = 0; i < n; i++) {
		CHECK(out[i] < 10 && !seen[out[i]]);
		seen[out[i]] = true;
	}
	/* The limit is not reached: every album. */
	CHECK(albums_pick(counts, 10, 3, 1000, out) == 10);
	/* One album over the limit is still played. */
	size_t big[1] = {50};
	CHECK(albums_pick(big, 1, 3, 10, out) == 1 && out[0] == 0);
	CHECK(albums_pick(counts, 0, 3, 10, out) == 0);
	/* Another seed, other albums. */
	size_t a[10], b[10];
	albums_pick(counts, 10, 1, 10, a);
	bool differs = false;
	for (uint32_t seed = 2; seed < 12 && !differs; seed++) {
		albums_pick(counts, 10, seed, 10, b);
		differs = a[0] != b[0] || a[1] != b[1] || a[2] != b[2];
	}
	CHECK(differs);
}

static void test_album_blocks_seed_changes_order(void) {
	const size_t counts[] = {2, 2, 2, 2, 2, 2};
	size_t first[12], out[12];
	CHECK(album_blocks(counts, 6, 1, first) == 12);
	bool differs = false;
	for (uint32_t seed = 2; seed <= 10; seed++) {
		CHECK(album_blocks(counts, 6, seed, out) == 12);
		if (memcmp(first, out, sizeof out) != 0) differs = true;
	}
	CHECK(differs);
	size_t again[12];
	CHECK(album_blocks(counts, 6, 1, again) == 12);
	CHECK(memcmp(first, again, sizeof again) == 0);
}

static void test_album_blocks_small(void) {
	size_t out[4];
	const size_t one[] = {4};
	CHECK(album_blocks(one, 1, 7, out) == 4);
	for (size_t i = 0; i < 4; i++) CHECK(out[i] == i);
	CHECK(album_blocks(NULL, 0, 7, out) == 0);
	const size_t empty[] = {0, 3, 0};
	size_t o3[3];
	CHECK(album_blocks(empty, 3, 7, o3) == 3);
	CHECK(o3[0] == 0 && o3[1] == 1 && o3[2] == 2);
}

void run_libshuffle_tests(void) {
	RUN(test_album_blocks_every_track_once_and_contiguous);
	RUN(test_album_blocks_seed_changes_order);
	RUN(test_albums_pick_stops_at_the_limit);
	RUN(test_album_blocks_small);
}
