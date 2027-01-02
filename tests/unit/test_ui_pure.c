#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>

#include "src/app/defaults.h"
#include "src/ui/cptiles.h"
#include "src/ui/locklogic.h"
#include "src/core/lang.h"
#include "src/core/utf8.h"
#include "src/engine/playqueue.h"
#include "src/library/thumb.h"
#include "src/ui/azstrip.h"
#include "src/ui/cplogic.h"
#include "src/ui/aaline.h"
#include "src/ui/eqcurve.h"
#include "src/ui/eqtape.h"
#include "src/ui/bookprog.h"
#include "src/ui/fmt.h"
#include "src/ui/groups.h"
#include "src/ui/hilite.h"
#include "src/ui/setfind.h"
#include "src/ui/setmatch.h"
#include "src/ui/hub.h"
#include "src/ui/mosaic.h"
#include "src/ui/navstack.h"
#include "src/ui/origin.h"
#include "src/ui/overscroll.h"
#include "src/ui/pagebg.h"
#include "src/ui/nplogic.h"
#include "src/ui/npprof.h"
#include "src/core/prefs.h"
#include "src/ui/palette.h"
#include "src/ui/theme.h"
#include "src/ui/fsmath.h"
#include "src/ui/pxscale.h"
#include "src/ui/recapwall.h"
#include "src/ui/rowcache.h"
#include "src/ui/thumbcache.h"
#include "src/ui/thumbs.h"
#include "src/ui/vwindow.h"
#include "test.h"

static void test_navstack(void) {
	navstack_t s;
	navstack_init(&s, 1);
	CHECK(s.depth == 1 && navstack_top(&s)->screen == 1);
	/* back at Home stays at Home and leaves the stack unchanged */
	CHECK(navstack_back(&s)->screen == 1 && s.depth == 1);

	navstack_push(&s, (nav_entry_t){.screen = 2, .arg = 20, .scroll_y = 5});
	navstack_push(&s, (nav_entry_t){.screen = 3, .arg = 30, .scroll_y = 6});
	CHECK(s.depth == 3 && navstack_top(&s)->screen == 3 && navstack_top(&s)->arg == 30);
	navstack_top(&s)->scroll_y = 99;
	CHECK(s.e[2].scroll_y == 99);
	const nav_entry_t *b = navstack_back(&s);
	CHECK(b->screen == 2 && b->arg == 20 && b->scroll_y == 5 && s.depth == 2);
	navstack_push(&s, (nav_entry_t){.screen = 4, .arg = 40});
	CHECK(navstack_home(&s)->screen == 1 && s.depth == 1);

	/* overflow keeps Home, drops the entry above it, keeps the newest */
	navstack_init(&s, 1);
	for (int i = 2; i <= NAV_MAX + 2; i++)
		navstack_push(&s, (nav_entry_t){.screen = i, .arg = i * 10});
	CHECK(s.depth == NAV_MAX);
	CHECK(s.e[0].screen == 1);
	CHECK(s.e[1].screen == 4); /* 2 and 3 were dropped as 9 and 10 came in */
	CHECK(s.e[NAV_MAX - 1].screen == NAV_MAX + 2);
	CHECK(navstack_top(&s)->screen == NAV_MAX + 2);
}

static void test_navstack_forward_history(void) {
	navstack_t s;
	navstack_init(&s, 1);
	nav_entry_t a = {.screen = 2, .arg = 20, .scroll_y = 120, .has_state = true};
	strcpy(a.state, "/Music/A");
	navstack_push(&s, a);
	navstack_push(&s, (nav_entry_t){.screen = 3, .arg = 30, .scroll_y = 640});
	CHECK(s.count == 3);
	CHECK(navstack_back(&s)->screen == 2 && s.count == 3);
	CHECK(navstack_forward(&s)->screen == 3 && navstack_top(&s)->scroll_y == 640);
	CHECK(navstack_forward(&s)->screen == 3 && s.depth == 3);
	navstack_back(&s);
	navstack_back(&s);
	CHECK(s.depth == 1 && s.count == 3);
	CHECK(navstack_forward(&s)->arg == 20 && strcmp(navstack_top(&s)->state, "/Music/A") == 0);
	/* A new route after Back invalidates the old forward branch. */
	navstack_push(&s, (nav_entry_t){.screen = 4});
	CHECK(s.count == 3 && navstack_forward(&s)->screen == 4);
	navstack_home(&s);
	CHECK(s.depth == 1 && s.count == 1 && navstack_forward(&s)->screen == 1);
}

/* A jump's drop: every entry of the two screens up to the current one leaves, Home stays, the order of the rest is
 * kept and Forward is gone. */
static void test_navstack_drop(void) {
	navstack_t s;
	navstack_init(&s, 1);
	int seq[] = {5, 2, 6, 2, 5, 7};
	for (size_t i = 0; i < sizeof seq / sizeof seq[0]; i++) navstack_push(&s, (nav_entry_t){.screen = seq[i], .arg = (intptr_t)i});
	navstack_back(&s); /* 7 is Forward now */
	navstack_drop(&s, 5, 6); /* two screens of one kind (the two folder levels) */
	CHECK(s.depth == 3 && s.count == 3);
	CHECK(s.e[0].screen == 1 && s.e[1].screen == 2 && s.e[1].arg == 1 && s.e[2].screen == 2 && s.e[2].arg == 3);
	navstack_drop(&s, 2, 2); /* the current one goes too */
	CHECK(s.depth == 1 && s.count == 1 && navstack_top(&s)->screen == 1);
	navstack_drop(&s, 1, 1); /* Home is pinned */
	CHECK(s.depth == 1 && s.e[0].screen == 1);
}

static void test_fsmath(void) {
	fs_thumb_t t = fs_thumb(600, 6000, 0, 600, 48);
	CHECK(t.y == 0 && t.len == 60);
	t = fs_thumb(600, 6000, 5400, 600, 48);
	CHECK(t.y == 540 && t.len == 60);
	t = fs_thumb(600, 6000, 2700, 600, 48);
	CHECK(t.y == 270 && t.len == 60);
	t = fs_thumb(600, 600000, 0, 600, 48);
	CHECK(t.len == 48);
	t = fs_thumb(600, 600000, 599400, 600, 48);
	CHECK(t.y == 552 && t.len == 48);
	t = fs_thumb(600, 500, 0, 600, 48);
	CHECK(t.y == 0 && t.len == 600);
	t = fs_thumb(600, 6000, 99999, 600, 48);
	CHECK(t.y == 540 && t.len == 60);
	t = fs_thumb(600, 6000, -99999, 600, 48);
	CHECK(t.y == 0);
	CHECK(fs_scroll_for(30, 600, 60, 600, 6000) == 0);
	CHECK(fs_scroll_for(570, 600, 60, 600, 6000) == 5400);
	CHECK(fs_scroll_for(300, 600, 60, 600, 6000) == 2700);
	CHECK(fs_scroll_for(-50, 600, 60, 600, 6000) == 0);
	CHECK(fs_scroll_for(900, 600, 60, 600, 6000) == 5400);
	CHECK(fs_scroll_for(10, 600, 600, 600, 500) == 0);
	/* A press on the thumb, off its centre: no move until the finger does, then the thumb's own pace. */
	CHECK(fs_scroll_moved(2713, 0, 600, 60, 600, 6000) == 2713);
	CHECK(fs_scroll_moved(2700, 10, 600, 60, 600, 6000) == 2800);
	CHECK(fs_scroll_moved(2700, -10, 600, 60, 600, 6000) == 2600);
	CHECK(fs_scroll_moved(2700, 9999, 600, 60, 600, 6000) == 5400);
	CHECK(fs_scroll_moved(2700, -9999, 600, 60, 600, 6000) == 0);
	CHECK(fs_scroll_moved(0, 50, 600, 600, 600, 500) == 0);
	CHECK(!fs_shown(false, 600, 1800));
	CHECK(fs_shown(false, 600, 1801));
	CHECK(fs_shown(true, 600, 1200));
	CHECK(!fs_shown(true, 600, 1199));
	CHECK(fs_shown(true, 600, 1500));
	CHECK(!fs_shown(false, 600, 1500));
	CHECK(!fs_shown(true, 600, 0));
}

/* The end of a list: the stretch gives less the further it goes and never the whole dimension; the spring runs a
 * flick out and back, and brings a list let go out there back without passing the edge. */
static void test_overscroll(void) {
	const float d = 350; /* half a list's height, as the drag uses */
	CHECK(overscroll_band(0, d) == 0 && overscroll_band(-5, d) == 0);
	float prev = 0, step_prev = 1e9f;
	for (int pull = 50; pull <= 2000; pull += 50) {
		float o = overscroll_band((float)pull, d);
		CHECK(o > prev && o < d && o < pull);
		CHECK(o - prev < step_prev); /* each 50 px of pull gives less than the one before */
		step_prev = o - prev;
		prev = o;
		CHECK(fabsf(overscroll_unband(o, d) - (float)pull) < 0.5f);
	}
	CHECK(fabsf(overscroll_band(300, d) - 81) < 1); /* "drag past less": a 300 px pull shows about 81 */
	/* A flick reaching the edge: out, a peak, back to the edge within half a second; never past it inward. */
	float v, peak = 0, peak_t = 0;
	for (float t = 0; t <= 500; t += 4) {
		float o = overscroll_spring(0, 2, t, &v);
		CHECK(o >= 0);
		if (o > peak) {
			peak = o;
			peak_t = t;
		}
	}
	CHECK(peak > 30 && peak < 60 && peak_t > 40 && peak_t < 100);
	CHECK(overscroll_spring(0, 2, 500, &v) < 1);
	/* Let go 80 px out, still: straight back, never through the edge. */
	float last = 80;
	for (float t = 4; t <= 500; t += 4) {
		float o = overscroll_spring(80, 0, t, &v);
		CHECK(o >= 0 && o < last && v < 0);
		last = o;
	}
	CHECK(last < 1);
	/* Flicked hard back in from out there: it goes through the edge (the throw carries on into the list). */
	CHECK(overscroll_spring(40, -4, 60, &v) < 0 && v < 0);
}

static void test_vwindow(void) {
	vwindow_t w = vwindow_of(0, 624, 0, 80, 1000, 10);
	CHECK(w.first == 0 && w.count == 10);
	w = vwindow_of(40000, 624, 0, 80, 1000, 10);
	CHECK(w.first == 500 && w.count == 10);
	w = vwindow_of(79999, 624, 0, 80, 1000, 10); /* past the end clamps */
	CHECK(w.first == 990 && w.count == 10);
	w = vwindow_of(100000, 624, 0, 80, 1000, 10);
	CHECK(w.first == 990 && w.count == 10);
	/* the header scrolls away first */
	w = vwindow_of(80, 624, 80, 80, 1000, 10);
	CHECK(w.first == 0);
	w = vwindow_of(80 + 160, 624, 80, 80, 1000, 10);
	CHECK(w.first == 2);
	w = vwindow_of(40, 624, 80, 80, 1000, 10);
	CHECK(w.first == 0);
	w = vwindow_of(-20, 624, 0, 80, 1000, 10);
	CHECK(w.first == 0);
	/* fewer rows than the pool */
	w = vwindow_of(500, 624, 0, 80, 4, 10);
	CHECK(w.first == 0 && w.count == 4);
	w = vwindow_of(0, 624, 80, 80, 0, 10);
	CHECK(w.first == 0 && w.count == 0);
}

typedef struct {
	int fetches;
	size_t total, last_offset;
} src_t;

static size_t fetch_ints(void *ud, size_t offset, size_t limit, void *out) {
	src_t *s = ud;
	s->fetches++;
	s->last_offset = offset;
	size_t got = 0;
	for (int *p = out; got < limit && offset + got < s->total; got++)
		p[got] = (int)(offset + got) * 3;
	return got;
}

static void test_rowcache(void) {
	src_t s = {0, 100, 0};
	rowcache_t *c = rowcache_create(sizeof(int), 32, 4, fetch_ints, &s);
	CHECK(c != NULL);
	for (size_t i = 0; i < 32; i++) {
		const int *p = rowcache_get(c, i);
		CHECK(p && *p == (int)i * 3);
	}
	CHECK(s.fetches == 1); /* one fetch per page */
	CHECK(rowcache_get(c, 40) && s.fetches == 2);
	CHECK(rowcache_get(c, 70) && s.fetches == 3);
	/* the last page is short: 96..99 */
	const int *p = rowcache_get(c, 99);
	CHECK(p && *p == 297 && s.fetches == 4);
	CHECK(rowcache_get(c, 100) == NULL && rowcache_get(c, 127) == NULL);
	CHECK(s.fetches == 4); /* the short page is cached, not refetched */
	/* all four pages (0, 1, 2, 3) are cached */
	rowcache_get(c, 0);
	rowcache_get(c, 40);
	rowcache_get(c, 70);
	rowcache_get(c, 99);
	CHECK(s.fetches == 4);
	/* a fifth page evicts the least recently used: page 0 was used before 1.. */
	s.total = 200;
	rowcache_get(c, 150); /* page 4 */
	CHECK(s.fetches == 5 && s.last_offset == 128);
	rowcache_get(c, 40);
	rowcache_get(c, 70);
	rowcache_get(c, 99);
	CHECK(s.fetches == 5); /* 1, 2, 3 still cached */
	rowcache_get(c, 0);
	CHECK(s.fetches == 6 && s.last_offset == 0); /* page 0 was the one evicted */
	rowcache_clear(c);
	rowcache_get(c, 40);
	CHECK(s.fetches == 7);
	rowcache_destroy(c);
}

/* A page whose fetch returned nothing is not cached: the next get retries. */
static void test_rowcache_empty_fetch(void) {
	src_t s = {0, 0, 0};
	rowcache_t *c = rowcache_create(sizeof(int), 32, 2, fetch_ints, &s);
	CHECK(rowcache_get(c, 5) == NULL && s.fetches == 1);
	s.total = 100;
	const int *p = rowcache_get(c, 5);
	CHECK(s.fetches == 2 && p && *p == 15);
	/* An empty fetch into a full cache does not leave the evicted page's data under its number. */
	rowcache_get(c, 40);
	s.total = 0;
	CHECK(rowcache_get(c, 70) == NULL);
	CHECK(rowcache_get(c, 5) != NULL || s.fetches > 3);
	s.total = 100;
	p = rowcache_get(c, 5);
	CHECK(p && *p == 15);
	rowcache_destroy(c);
}

static void test_rowcache_prime_n(void) {
	src_t s = {0, 100, 0};
	rowcache_t *c = rowcache_create(sizeof(int), 8, 2, fetch_ints, &s);
	CHECK(c != NULL);
	rowcache_prime_n(c, 13, 10);
	CHECK(s.fetches == 1 && s.last_offset == 13);
	for (size_t i = 13; i < 23; i++) {
		const int *p = rowcache_get(c, i);
		CHECK(p && *p == (int)i * 3);
	}
	CHECK(s.fetches == 1); /* entire unaligned 10-row window served from prime slot */
	rowcache_clear(c);
	const int *p = rowcache_get(c, 13);
	CHECK(p && *p == 39 && s.fetches == 2 && s.last_offset == 8); /* aligned fetch after clear */
	rowcache_destroy(c);
}

/* Across multiple caches, a global page budget evicts the oldest pages from other
 * caches first so hidden screens do not hold memory while the active one keeps all 4. */
static void test_rowcache_global_evict(void) {
	src_t sa = {0, 200, 0}, sb = {0, 200, 0}, sc = {0, 200, 0};
	rowcache_t *a = rowcache_create(sizeof(int), 32, 4, fetch_ints, &sa);
	rowcache_t *b = rowcache_create(sizeof(int), 32, 4, fetch_ints, &sb);
	rowcache_t *c = rowcache_create(sizeof(int), 32, 4, fetch_ints, &sc);
	CHECK(a && b && c);
	for (size_t p = 0; p < 4; p++) CHECK(rowcache_get(a, p * 32) != NULL);
	for (size_t p = 0; p < 4; p++) CHECK(rowcache_get(b, p * 32) != NULL);
	CHECK(sa.fetches == 4 && sb.fetches == 4);
	/* Loading 4 pages into c evicts a's 4 oldest pages; b and c stay cached. */
	for (size_t p = 0; p < 4; p++) CHECK(rowcache_get(c, p * 32) != NULL);
	CHECK(sc.fetches == 4);
	for (size_t p = 0; p < 4; p++) CHECK(rowcache_get(b, p * 32) != NULL);
	for (size_t p = 0; p < 4; p++) CHECK(rowcache_get(c, p * 32) != NULL);
	CHECK(sb.fetches == 4 && sc.fetches == 4);
	/* Page 0 of a was evicted and must refetch. */
	const int *v = rowcache_get(a, 5);
	CHECK(v && *v == 15 && sa.fetches == 5);
	rowcache_destroy(a);
	rowcache_destroy(b);
	rowcache_destroy(c);
}

static void test_fmt_counts(void) {
	char b[64];
	fmt_tracks(b, sizeof b, 5104);
	CHECK(strcmp(b, "5,104 tracks") == 0);
	fmt_tracks(b, sizeof b, 1);
	CHECK(strcmp(b, "1 track") == 0);
	fmt_albums(b, sizeof b, 999);
	CHECK(strcmp(b, "999 albums") == 0);
	fmt_songs(b, sizeof b, 0);
	CHECK(strcmp(b, "0 songs") == 0);
	fmt_episodes(b, sizeof b, 1234567);
	CHECK(strcmp(b, "1,234,567 episodes") == 0);
	np_queue_line(b, sizeof b, 1204, 6120000, true);
	CHECK(strcmp(b, "1,204 tracks \xc2\xb7 1 h 42 min") == 0);
	hub_library_line(b, sizeof b, 1396, 5104);
	CHECK(strcmp(b, "1,396 albums \xc2\xb7 5,104 tracks") == 0);
}

/* The equalizer's scales: every step is a place of its own on the tape, wide enough to stop at, and the way from one
 * end to the other and back is by the same steps. */
/* A column's ink, in pixels. */
static float aaline_column(const uint8_t *px, int w, int h, int x) {
	int sum = 0;
	for (int y = 0; y < h; y++) sum += px[y * w + x];
	return (float)sum / 255;
}

static void test_aaline(void) {
	enum { W = 40, H = 20 };
	uint8_t px[W * H];
	aaline_mask_t m = {px, W, H, W};
	/* A level line has its width in ink at any place between two rows, and its middle there. */
	for (int k = 0; k <= 10; k++) {
		float at = 9 + (float)k / 10, y[4] = {at, at, at, at}, mid = 0;
		memset(px, 0, sizeof px);
		aaline_curve(&m, y, 4, 5, 34, 3);
		CHECK(fabsf(aaline_column(px, W, H, 20) - 3) < 0.03f);
		for (int r = 0; r < H; r++) mid += (float)(r * px[r * W + 20]) / 255 / 3;
		CHECK(fabsf(mid - at) < 0.05f);
		CHECK(aaline_column(px, W, H, 2) == 0 && aaline_column(px, W, H, 37) == 0); /* past its round ends */
	}
	/* A slope moves its ink a little each column: no steps, no bumps. */
	float slope[5] = {5, 6, 7, 8, 9}, last = 0;
	memset(px, 0, sizeof px);
	aaline_curve(&m, slope, 5, 0, W - 1, 3);
	for (int x = 3; x < W - 3; x++) {
		float ink = aaline_column(px, W, H, x), mid = 0;
		for (int r = 0; r < H; r++) mid += (float)(r * px[r * W + x]) / 255 / ink;
		CHECK(fabsf(ink - 3) < 0.1f);
		CHECK(x == 3 || (mid - last > 0.03f && mid - last < 0.18f)); /* 4 rows in 39 columns */
		last = mid;
	}
	/* The area from the line to the level, either way; under the line it changes nothing. */
	float up[2] = {4.5f, 4.5f};
	memset(px, 0, sizeof px);
	aaline_fill(&m, up, 2, 5, 34, 10, 51);
	CHECK(px[7 * W + 20] == 51 && px[3 * W + 20] == 0 && px[12 * W + 20] == 0 && px[7 * W + 4] == 0 && px[7 * W + 35] == 0);
	CHECK(px[10 * W + 20] > 20 && px[10 * W + 20] < 31); /* half of the level's own row */
	memset(px, 0, sizeof px);
	aaline_fill(&m, (float[]){15, 15}, 2, 5, 34, 10, 51);
	CHECK(px[12 * W + 20] == 51 && px[8 * W + 20] == 0);
	memset(px, 255, sizeof px);
	aaline_fill(&m, up, 2, 5, 34, 10, 51);
	CHECK(px[7 * W + 20] == 255);
	/* Past the mask on every side: cut there (the sanitizer looks on). */
	aaline_curve(&m, (float[]){-30, 50, -30}, 3, -10, W + 10, 5);
	aaline_fill(&m, (float[]){-30, 50, -30}, 3, -10, W + 10, 60, 51);
}

static void test_eqtape_scales(void) {
	static const eqtape_scale_t all[] = {EQTAPE_HALF_DB, EQTAPE_GAIN, EQTAPE_HZ, EQTAPE_Q};
	for (size_t i = 0; i < sizeof all / sizeof all[0]; i++) {
		eqtape_scale_t s = all[i];
		int lo = eqtape_lo(s), hi = eqtape_hi(s), steps = 0;
		CHECK(eqtape_x(s, lo) == 0 && eqtape_at(s, 0) == lo && eqtape_at(s, eqtape_x(s, hi)) == hi);
		CHECK(eqtape_at(s, -500) == lo && eqtape_at(s, eqtape_x(s, hi) + 500) == hi);
		CHECK(eqtape_move(s, lo, -1) == lo && eqtape_move(s, hi, 1) == hi);
		for (int v = lo, next; v < hi; v = next, steps++) {
			next = eqtape_move(s, v, 1);
			CHECK(next > v && eqtape_move(s, next, -1) == v);
			CHECK(eqtape_at(s, eqtape_x(s, next)) == next && eqtape_x(s, next) > eqtape_x(s, v));
		}
		CHECK(eqtape_move(s, lo, steps) == hi && eqtape_move(s, hi, -steps) == lo);
		for (int32_t x = 1, last = lo; x <= eqtape_x(s, hi); x++) {
			CHECK(eqtape_at(s, x) >= last);
			last = eqtape_at(s, x);
		}
	}
	CHECK(eqtape_x(EQTAPE_GAIN, 0) - eqtape_x(EQTAPE_GAIN, -10) == EQTAPE_DB);
	CHECK(eqtape_x(EQTAPE_HZ, 2000) - eqtape_x(EQTAPE_HZ, 1000) == EQTAPE_OCTAVE);
}

/* From a typed or imported value the first step is to a round one; graphic bands stay on half dB. */
static void test_eqtape_off_step(void) {
	CHECK(eqtape_move(EQTAPE_HZ, 3370, 1) == 3400 && eqtape_move(EQTAPE_HZ, 3370, -1) == 3350);
	CHECK(eqtape_move(EQTAPE_HZ, 1000, 1) == 1020 && eqtape_move(EQTAPE_HZ, 1000, -1) == 990);
	CHECK(eqtape_move(EQTAPE_Q, 141, 1) == 142 && eqtape_move(EQTAPE_Q, 141, -1) == 140);
	CHECK(eqtape_move(EQTAPE_GAIN, -39, 1) == -38 && eqtape_move(EQTAPE_GAIN, -1, 2) == 1);
	CHECK(eqtape_move(EQTAPE_HALF_DB, -5, 1) == 0 && eqtape_move(EQTAPE_HALF_DB, 0, -3) == -15);
}

/* A drag stops at 0 dB from either side, whatever the finger's speed, and goes on from there after EQTAPE_HOLD px. */
static void test_eqtape_hold(void) {
	int32_t zero = eqtape_x(EQTAPE_GAIN, 0), hi = eqtape_x(EQTAPE_GAIN, 120);
	for (int dir = -1; dir <= 1; dir += 2) {
		eqtape_hold_t h = {0};
		int32_t pos = eqtape_drag(EQTAPE_GAIN, zero - 10 * dir, 7 * dir, &h);
		CHECK(pos == zero - 3 * dir && !h.on);
		pos = eqtape_drag(EQTAPE_GAIN, pos, 3 * dir, &h); /* right onto it */
		CHECK(pos == zero && h.on);
		pos = eqtape_drag(EQTAPE_GAIN, pos, (EQTAPE_HOLD - 1) * dir, &h);
		CHECK(pos == zero && h.on);
		pos = eqtape_drag(EQTAPE_GAIN, pos, 4 * dir, &h);
		CHECK(pos == zero + 3 * dir && !h.on);
		pos = eqtape_drag(EQTAPE_GAIN, pos, -5 * dir, &h); /* back: it stops again, and lets go on the side it came from too */
		CHECK(pos == zero && h.on);
		pos = eqtape_drag(EQTAPE_GAIN, pos, (EQTAPE_HOLD + 7) * dir, &h);
		CHECK(pos == zero + 5 * dir && !h.on);
		/* a fast move past it loses the hold's px, no more */
		pos = eqtape_drag(EQTAPE_GAIN, zero - 50 * dir, 200 * dir, &h);
		CHECK(pos == zero + (150 - EQTAPE_HOLD) * dir && !h.on);
		/* begun at 0 dB */
		CHECK(eqtape_drag(EQTAPE_GAIN, zero, 2 * dir, &h) == zero + 2 * dir && !h.on);
	}
	eqtape_hold_t h = {0};
	CHECK(eqtape_drag(EQTAPE_GAIN, 10, -50, &h) == 0 && eqtape_drag(EQTAPE_GAIN, hi - 10, 50, &h) == hi);
	CHECK(eqtape_drag(EQTAPE_HZ, 10, 90, &h) == 100 && !h.on);
}

static void test_eq_fmt_short(void) {
	static const struct {
		int hz;
		const char *text;
	} hz[] = {{31, "31"}, {999, "999"}, {1000, "1k"}, {3370, "3.37k"}, {3374, "3.37k"}, {9994, "9.99k"}, {9996, "10k"}, {12345, "12.3k"}, {20000, "20k"}};
	char b[24];
	for (size_t i = 0; i < sizeof hz / sizeof hz[0]; i++) {
		eq_fmt_hz_short(hz[i].hz, b, sizeof b);
		CHECK(strcmp(b, hz[i].text) == 0);
	}
	eq_fmt_gain_short(-39, b, sizeof b);
	CHECK(strcmp(b, "\xe2\x88\x92" "3.9") == 0);
	eq_fmt_gain_short(0, b, sizeof b);
	CHECK(strcmp(b, "0") == 0);
	eq_fmt_gain(55, b, sizeof b);
	CHECK(strcmp(b, "+5.5 dB") == 0);
	eq_fmt_hz(12345, b, sizeof b);
	CHECK(strcmp(b, "12.345 kHz") == 0);
}

static void test_fmt_book_title(void) {
	static const struct {
		const char *in, *out; /* out NULL: returned as is */
	} t[] = {
		{"American Gods (Unabridged)", "American Gods"},
		{"The Last Light: The Wandering Inn, Book 5 (unabridged) ", "The Last Light: The Wandering Inn, Book 5"},
		{"Dune [UNABRIDGED]", "Dune"},
		{"Dune(Unabridged)", "Dune"},
		{"Dune ( Unabridged )", "Dune"},
		{"Dune [ Unabridged ]", "Dune"},
		{"Dune (Abridged)", NULL},
		{"Dune (Unabridged]", NULL},
		{"(Unabridged) Dune", NULL},
		{"Dune Unabridged", NULL},
		{"(Unabridged)", NULL},
		{" (Unabridged)", NULL},
		{"", NULL},
		{"The Sandman", NULL},
	};
	char buf[128];
	CHECK(fmt_book_title(NULL, buf, sizeof buf) == NULL);
	for (size_t i = 0; i < sizeof t / sizeof *t; i++) {
		const char *r = fmt_book_title(t[i].in, buf, sizeof buf);
		CHECK(t[i].out ? strcmp(r, t[i].out) == 0 : r == t[i].in);
	}
	char small[5];
	CHECK(strcmp(fmt_book_title("American Gods (Unabridged)", small, sizeof small), "Amer") == 0);
	/* Truncating a multi-byte UTF-8 title cuts on a character boundary, never mid-sequence. */
	char utf8_small[9];
	const char *cut = fmt_book_title("Les Mis\xc3\xa9rables (Unabridged)", utf8_small, sizeof utf8_small);
	CHECK(cut == utf8_small && strcmp(cut, "Les Mis") == 0 && utf8_valid((const uint8_t *)cut, strlen(cut)));
	CHECK(strcmp(fmt_book_title("Dune (Unabridged)", NULL, 0), "Dune (Unabridged)") == 0);
}

static void test_fmt_lines_and_truncation(void) {
	char b[64];
	/* Empty artist omits the leading separator instead of printing " · 2019 · 12 tracks". */
	lib_album_t a = {.year = 2019, .tracks = 12, .duration_ms = 2892000};
	fmt_album_line(b, sizeof b, &a);
	CHECK(strcmp(b, "2019 \xc2\xb7 12 tracks") == 0);
	a.year = 0;
	a.tracks = 1;
	fmt_album_line(b, sizeof b, &a);
	CHECK(strcmp(b, "1 track") == 0);
	/* Tight buffers never leave a dangling middle-dot, trailing space or trailing newline. */
	snprintf(a.artist, sizeof a.artist, "Radiohead");
	a.year = 2019;
	a.tracks = 12;
	snprintf(a.format, sizeof a.format, "FLAC");
	for (size_t cap = 10; cap <= 14; cap++) {
		char tight[16];
		fmt_album_line(tight, cap, &a);
		CHECK(strcmp(tight, "Radiohead") == 0 && utf8_valid((const uint8_t *)tight, strlen(tight)));
	}
	for (size_t cap = 5; cap <= 9; cap++) {
		char tight[16];
		fmt_group_line(tight, cap, &a);
		CHECK(strcmp(tight, "2019") == 0 && utf8_valid((const uint8_t *)tight, strlen(tight)));
	}
	char meta_tight[27];
	fmt_album_meta(meta_tight, sizeof meta_tight, &a);
	CHECK(strcmp(meta_tight, "2019 \xc2\xb7 12 tracks \xc2\xb7 48:12") == 0);
	/* Stopping on truncation never omits a middle field to squeeze a shorter later separator in. */
	char meta_mid[20];
	fmt_album_meta(meta_mid, sizeof meta_mid, &a);
	CHECK(strcmp(meta_mid, "2019 \xc2\xb7 12 tracks") == 0);
	/* Truncating a count at a thousands boundary never leaves a trailing comma. */
	char c3[3];
	fmt_count(c3, sizeof c3, 1000);
	CHECK(strcmp(c3, "1") == 0);
	/* Truncating translated UTF-8 strings stays valid UTF-8. */
	CHECK(lang_set("pseudo"));
	for (size_t cap = 1; cap <= 16; cap++) {
		char tight[20];
		fmt_listen(tight, cap, 0);
		CHECK(utf8_valid((const uint8_t *)tight, strlen(tight)));
		fmt_minutes(tight, cap, 12 * 60000);
		CHECK(utf8_valid((const uint8_t *)tight, strlen(tight)));
		fmt_left(tight, cap, 12 * 60000);
		CHECK(utf8_valid((const uint8_t *)tight, strlen(tight)));
		fmt_tracks(tight, cap, 5);
		CHECK(utf8_valid((const uint8_t *)tight, strlen(tight)));
		fmt_year(tight, cap, 0);
		CHECK(utf8_valid((const uint8_t *)tight, strlen(tight)));
		const char *ch = fmt_shown_name("Chapter 3", tight, cap);
		CHECK(ch == tight && utf8_valid((const uint8_t *)ch, strlen(ch)));
	}
	CHECK(lang_set("en"));
}

static void test_fmt_shown_name(void) {
	char buf[64], want[64], pseudo[64];
	static const char *const fixed[] = {UNKNOWN_ARTIST, VARIOUS_ARTISTS, VARIOUS_AUTHORS};
	CHECK(fmt_shown_name(NULL, buf, sizeof buf) == NULL);
	CHECK(lang_set("pseudo"));
	for (size_t i = 0; i < 3; i++) {
		const char *r = fmt_shown_name(fixed[i], buf, sizeof buf);
		CHECK(strcmp(r, fixed[i]) != 0);
		CHECK(strcmp(r, tr(fixed[i])) == 0);
		CHECK(strstr(r, "\xc2\xab") != NULL); /* the pseudo form is bracketed */
	}
	const char *r = fmt_shown_name("Chapter 3", buf, sizeof buf);
	snprintf(pseudo, sizeof pseudo, "%s", tr("Chapter %zu"));
	snprintf(want, sizeof want, pseudo, (size_t)3);
	CHECK(r == buf && strcmp(r, want) == 0 && strcmp(r, "Chapter 3") != 0);
	const char *same[] = {"Chapter 3b", "Chapter 03", "Chapter ", "Abbey Road"};
	for (size_t i = 0; i < 4; i++) CHECK(fmt_shown_name(same[i], buf, sizeof buf) == same[i]);
	CHECK(lang_set("en"));
	for (size_t i = 0; i < 3; i++) CHECK(strcmp(fmt_shown_name(fixed[i], buf, sizeof buf), fixed[i]) == 0);
	CHECK(fmt_shown_name("Chapter 3", buf, sizeof buf) == buf && strcmp(buf, "Chapter 3") == 0);
	CHECK(fmt_shown_name("Abbey Road", buf, sizeof buf) != buf);
}

/* size x size pixels of value v, malloc'd. */
static uint16_t *pixels(int size, uint16_t v) {
	uint16_t *px = malloc((size_t)size * size * sizeof *px);
	for (int i = 0; px && i < size * size; i++)
		px[i] = v;
	return px;
}

#define PX64 (64 * 64 * 2)

static void test_thumbcache_lru_evicts_oldest(void) {
	thumbcache_t *c = thumbcache_create(2 * PX64);
	uint32_t color = 0;
	thumbcache_put(c, "a", 64, pixels(64, 1), 0x111111);
	thumbcache_put(c, "b", 64, pixels(64, 2), 0x222222);
	const uint16_t *p = thumbcache_get(c, "a", 64, &color);
	CHECK(p && p[0] == 1 && color == 0x111111);
	thumbcache_put(c, "c", 64, pixels(64, 3), 0x333333);
	CHECK(thumbcache_get(c, "b", 64, &color) == NULL);
	p = thumbcache_get(c, "a", 64, NULL);
	CHECK(p && p[64 * 64 - 1] == 1);
	p = thumbcache_get(c, "c", 64, &color);
	CHECK(p && p[0] == 3 && color == 0x333333);
	/* the size is part of the key */
	CHECK(thumbcache_get(c, "a", 160, NULL) == NULL);
	CHECK(thumbcache_bytes(c) == 2 * PX64);
	thumbcache_clear(c);
	CHECK(thumbcache_get(c, "a", 64, NULL) == NULL && thumbcache_bytes(c) == 0);
	thumbcache_destroy(c);
}

static void test_thumbcache_bytes_cap(void) {
	size_t cap = 220 * 220 * 2 + 2 * PX64;
	thumbcache_t *c = thumbcache_create(cap);
	const char *keys[] = {"a", "b", "c", "d"};
	for (int i = 0; i < 4; i++) {
		thumbcache_put(c, keys[i], 64, pixels(64, (uint16_t)i), 0);
		CHECK(thumbcache_bytes(c) <= cap);
	}
	thumbcache_put(c, "big", 220, pixels(220, 9), 0);
	CHECK(thumbcache_bytes(c) <= cap);
	/* the two oldest made room; the newest two stay */
	CHECK(thumbcache_get(c, "a", 64, NULL) == NULL);
	CHECK(thumbcache_get(c, "b", 64, NULL) == NULL);
	CHECK(thumbcache_get(c, "c", 64, NULL) != NULL);
	CHECK(thumbcache_get(c, "d", 64, NULL) != NULL);
	const uint16_t *p = thumbcache_get(c, "big", 220, NULL);
	CHECK(p && p[220 * 220 - 1] == 9);
	CHECK(thumbcache_bytes(c) == cap);
	/* one larger than the whole cache is not kept, and evicts nothing */
	thumbcache_put(c, "huge", 400, pixels(400, 1), 0);
	CHECK(thumbcache_get(c, "huge", 400, NULL) == NULL);
	CHECK(thumbcache_get(c, "big", 220, NULL) != NULL && thumbcache_bytes(c) == cap);
	thumbcache_destroy(c);
}

static void test_thumbcache_replace_same_key(void) {
	thumbcache_t *c = thumbcache_create(4 * PX64);
	uint32_t color = 0;
	thumbcache_put(c, "a", 64, pixels(64, 1), 0x010101);
	thumbcache_put(c, "a", 64, pixels(64, 2), 0x020202);
	CHECK(thumbcache_bytes(c) == PX64);
	const uint16_t *p = thumbcache_get(c, "a", 64, &color);
	CHECK(p && p[0] == 2 && p[64 * 64 - 1] == 2 && color == 0x020202);
	thumbcache_destroy(c);
}

static int ready_calls;
static void on_ready(void) {
	ready_calls++;
}

static bool fd_readable(int fd, int timeout_ms) {
	struct pollfd p = {.fd = fd, .events = POLLIN};
	return poll(&p, 1, timeout_ms) == 1 && (p.revents & POLLIN);
}

static void test_thumbs_load_roundtrip(void) {
	char dir[] = "/tmp/r1thumbsXXXXXX";
	CHECK(mkdtemp(dir) != NULL);
	uint16_t want[64 * 64];
	for (int i = 0; i < 64 * 64; i++)
		want[i] = (uint16_t)(i * 7);
	thumb_t t = {64, 0x123456, want};
	char path[512];
	thumb_path(path, sizeof path, dir, 0x0123456789abcdefull);
	CHECK(thumb_write_test(dir, 0x0123456789abcdefull, &t));

	CHECK(thumbs_init(dir));
	ready_calls = 0;
	thumbs_set_ready_cb(on_ready);
	uint16_t got[64 * 64];
	CHECK(!thumbs_copy("0123456789abcdef", 64, got));
	CHECK(fd_readable(thumbs_event_fd(), 60000));
	thumbs_dispatch();
	CHECK(ready_calls == 1);
	memset(got, 0, sizeof got);
	CHECK(thumbs_copy("0123456789abcdef", 64, got));
	CHECK(memcmp(got, want, sizeof got) == 0);
	/* forget empties the cache: thumbs_cached does not queue, thumbs_prefetch does */
	thumbs_forget();
	CHECK(thumbs_cached("0123456789abcdef", 64) == NULL);
	CHECK(!fd_readable(thumbs_event_fd(), 50));
	thumbs_prefetch("0123456789abcdef", 64);
	CHECK(fd_readable(thumbs_event_fd(), 60000));
	thumbs_dispatch();
	const uint16_t *p = thumbs_cached("0123456789abcdef", 64);
	CHECK(ready_calls == 2 && p != NULL && memcmp(p, want, sizeof want) == 0);
	CHECK(thumbs_cached("not-a-key", 64) == NULL);
	CHECK(thumbs_copy("0123456789abcdef", 64, got));
	thumbs_shutdown();
	unlink(path);
	rmdir(dir);
}

/* The loads the loader takes, in order, and a gate that holds it inside a
 * load (busy) until opened. */
static struct {
	pthread_mutex_t mu;
	pthread_cond_t cv;
	char keys[64][17];
	int n;
	bool closed;
} rec = {.mu = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER};

static void record_load(const char *key, int size) {
	(void)size;
	pthread_mutex_lock(&rec.mu);
	if (rec.n < 64)
		snprintf(rec.keys[rec.n], sizeof rec.keys[0], "%s", key);
	rec.n++;
	pthread_cond_broadcast(&rec.cv);
	while (rec.closed)
		pthread_cond_wait(&rec.cv, &rec.mu);
	pthread_mutex_unlock(&rec.mu);
}

static void rec_start(bool closed) {
	pthread_mutex_lock(&rec.mu);
	rec.n = 0;
	rec.closed = closed;
	pthread_mutex_unlock(&rec.mu);
	thumbs_load_hook = record_load;
}

static void rec_open(void) {
	pthread_mutex_lock(&rec.mu);
	rec.closed = false;
	pthread_cond_broadcast(&rec.cv);
	pthread_mutex_unlock(&rec.mu);
}

/* Waits until n loads were taken (a minute at most: a hang is told apart from a busy computer). */
static bool rec_wait(int n) {
	struct timespec dl;
	clock_gettime(CLOCK_REALTIME, &dl);
	dl.tv_sec += 60;
	pthread_mutex_lock(&rec.mu);
	int rc = 0;
	while (rec.n < n && rc == 0)
		rc = pthread_cond_timedwait(&rec.cv, &rec.mu, &dl);
	bool ok = rec.n >= n;
	pthread_mutex_unlock(&rec.mu);
	return ok;
}

static void key_of(char k[17], int i) {
	snprintf(k, 17, "%016x", i);
}

/* A size between the stored ones (Cover Flow's 340) is read at the next one up and scaled down on the loader thread,
 * both queued and read now; one past the largest never loads. */
static void test_thumbs_between_sizes(void) {
	char dir[] = "/tmp/r1thumbsXXXXXX";
	CHECK(mkdtemp(dir) != NULL);
	static uint16_t big[400 * 400], want[340 * 340], got[340 * 340];
	for (int i = 0; i < 400 * 400; i++)
		big[i] = (uint16_t)(i * 13 + (i / 400) * 977);
	thumb_t t = {400, 0x445566, big};
	char path[512];
	thumb_path(path, sizeof path, dir, 0x3ull);
	CHECK(thumb_write_test(dir, 0x3ull, &t));
	CHECK(thumbs_init(dir));
	CHECK(thumbs_load_now("0000000000000003", 400, big)); /* as stored: packed, so not quite what was written */
	pxscale_565(big, 400, want, 340);
	thumbs_forget();
	thumbs_prefetch("0000000000000003", 340);
	CHECK(fd_readable(thumbs_event_fd(), 60000));
	thumbs_dispatch();
	const uint16_t *p = thumbs_cached("0000000000000003", 340);
	CHECK(p && memcmp(p, want, sizeof want) == 0);
	CHECK(!thumbs_failed("0000000000000003", 340));
	thumbs_forget();
	CHECK(thumbs_load_now("0000000000000003", 340, got) && memcmp(got, want, sizeof want) == 0);
	CHECK(thumbs_failed("0000000000000003", 401));
	thumbs_shutdown();
	unlink(path);
	rmdir(dir);
}

static void test_thumbs_missing_file_not_requeued(void) {
	char dir[] = "/tmp/r1thumbsXXXXXX";
	CHECK(mkdtemp(dir) != NULL);
	CHECK(thumbs_init(dir));
	ready_calls = 0;
	thumbs_set_ready_cb(on_ready);
	uint16_t got[64 * 64];
	rec_start(false);
	CHECK(!thumbs_failed("00000000000000aa", 64));
	CHECK(!thumbs_copy("00000000000000aa", 64, got));
	CHECK(fd_readable(thumbs_event_fd(), 60000));
	thumbs_dispatch();
	CHECK(thumbs_failed("00000000000000aa", 64) && !thumbs_failed("00000000000000aa", 160));
	CHECK(thumbs_failed("S00000000000000a", 64) && thumbs_failed("not a key", 64)); /* no Spotify directory */
	CHECK(!thumbs_copy("00000000000000aa", 64, got));
	/* Held in another load, the loader would take aa (newest) before the
	 * sentinel bb if it had been queued. */
	rec_start(true);
	CHECK(!thumbs_copy("00000000000000cc", 64, got));
	CHECK(rec_wait(1));
	CHECK(!thumbs_copy("00000000000000bb", 64, got));
	CHECK(!thumbs_copy("00000000000000aa", 64, got));
	rec_open();
	CHECK(rec_wait(2));
	CHECK(strcmp(rec.keys[1], "00000000000000bb") == 0);
	thumbs_dispatch();
	CHECK(ready_calls == 0);
	thumbs_shutdown();
	thumbs_load_hook = NULL;
	rmdir(dir);
}

/* A library from before covers were packed: with no .r1c, the size's old
 * .r1t is shown; once the .r1c is there (the conversion), it is read. */
static void test_thumbs_old_file_fallback(void) {
	char dir[] = "/tmp/r1thumbsXXXXXX";
	CHECK(mkdtemp(dir) != NULL);
	uint16_t old_px[64 * 64], new_px[64 * 64], got[64 * 64];
	for (int i = 0; i < 64 * 64; i++) {
		old_px[i] = (uint16_t)(i * 11);
		new_px[i] = (uint16_t)(i * 13 + 1);
	}
	thumb_t old = {64, 0x111111, old_px}, packed = {64, 0x222222, new_px};
	char path[512], r1c[512];
	thumb_old_path(path, sizeof path, dir, 0x44ull, 64);
	CHECK(thumb_old_write(path, &old));
	CHECK(thumbs_init(dir));
	thumbs_set_ready_cb(on_ready);
	CHECK(!thumbs_copy("0000000000000044", 64, got));
	CHECK(fd_readable(thumbs_event_fd(), 60000));
	thumbs_dispatch();
	CHECK(thumbs_copy("0000000000000044", 64, got) && memcmp(got, old_px, sizeof got) == 0);

	CHECK(thumb_write_test(dir, 0x44ull, &packed));
	thumbs_forget();
	CHECK(!thumbs_copy("0000000000000044", 64, got));
	CHECK(fd_readable(thumbs_event_fd(), 60000));
	thumbs_dispatch();
	CHECK(thumbs_copy("0000000000000044", 64, got) && memcmp(got, new_px, sizeof got) == 0);
	thumbs_shutdown();
	unlink(path);
	thumb_path(r1c, sizeof r1c, dir, 0x44ull);
	unlink(r1c);
	rmdir(dir);
}

static void wall_tint(uint16_t *px, int32_t stride, int32_t w, int32_t h) {
	for (int32_t y = 0; y < h; y++)
		for (int32_t x = 0; x < w; x++) px[y * stride + x] ^= 0x0841;
}

/* Until b1's load ends and a2's fails (no file), dispatching what comes in. */
static void wall_wait_loads(void) {
	uint16_t got[160 * 160];
	for (int k = 0; k < 50 && !(thumbs_failed("00000000000000a2", 160) && thumbs_copy("00000000000000b1", 160, got)); k++)
		if (fd_readable(thumbs_event_fd(), 200)) thumbs_dispatch();
}

/* The cover wall pastes only the tiles whose thumbnails came in since (the same pixels as drawing it whole), changes
 * nothing when none did, and stops waiting for a cover that never comes. */
static void test_recapwall_incremental(void) {
	char dir[] = "/tmp/r1thumbsXXXXXX", path[512];
	CHECK(mkdtemp(dir) != NULL);
	static uint16_t px[160 * 160], a[96 * 80], b[96 * 80];
	for (int i = 0; i < 160 * 160; i++) px[i] = (uint16_t)(i * 13 + 7);
	thumb_t t = {160, 0x123456, px};
	CHECK(thumb_write_test(dir, 0xb1ull, &t));
	thumb_path(path, sizeof path, dir, 0xb1ull);
	CHECK(thumbs_init(dir));
	thumbs_set_ready_cb(NULL);
	for (int shade = 0; shade < 2; shade++) {
		recapwall_t wl = {.w = 96, .h = 80, .tile = 40, .cols = 2, .x0 = 8, .y0 = -10, .ntiles = 4, .fill = 0x39E7,
			.shade = shade ? RECAPWALL_STORIES : RECAPWALL_HERO, .tint = shade ? wall_tint : NULL};
		for (int i = 0; i < 4; i++) snprintf(wl.keys[i], sizeof wl.keys[i], "%s", i % 2 ? "00000000000000a2" : "00000000000000b1");
		recapwall_rect_t r = {0};
		thumbs_forget(); /* nothing cached, nothing failed */
		CHECK(!recapwall_draw(&wl, a) && wl.missing[0] && wl.missing[1]);
		memcpy(b, a, sizeof a);
		CHECK(recapwall_update(&wl, a, &r) == 0 && memcmp(a, b, sizeof a) == 0); /* nothing came: nothing changes */
		wall_wait_loads();
		CHECK(recapwall_update(&wl, a, &r) == 2 && recapwall_complete(&wl)); /* b1's two tiles; a2 is never coming */
		CHECK(recapwall_update(&wl, a, &r) == 0);
		recapwall_t whole = wl;
		CHECK(recapwall_draw(&whole, b) && memcmp(a, b, sizeof a) == 0);
	}
	thumbs_shutdown();
	unlink(path);
	rmdir(dir);
}

/* A thumbnail made after its load failed (the cover pass remade a missing
 * file) loads once the failed loads are forgotten; the cache is kept. */
static void test_thumbs_forget_failed_retries(void) {
	char dir[] = "/tmp/r1thumbsXXXXXX";
	CHECK(mkdtemp(dir) != NULL);
	uint16_t px[64 * 64];
	for (int i = 0; i < 64 * 64; i++)
		px[i] = 5;
	thumb_t t = {64, 0x050505, px};
	char kept[512], made[512];
	thumb_path(kept, sizeof kept, dir, 0x11ull);
	thumb_path(made, sizeof made, dir, 0x22ull);
	CHECK(thumb_write_test(dir, 0x11ull, &t));
	CHECK(thumbs_init(dir));
	thumbs_set_ready_cb(on_ready);
	uint16_t got[64 * 64];
	CHECK(!thumbs_copy("0000000000000011", 64, got));
	CHECK(!thumbs_copy("0000000000000022", 64, got)); /* no file yet */
	for (int i = 0; i < 2 && fd_readable(thumbs_event_fd(), 2000); i++)
		thumbs_dispatch();
	CHECK(thumbs_copy("0000000000000011", 64, got));
	CHECK(!thumbs_copy("0000000000000022", 64, got)); /* remembered: not queued */
	CHECK(thumb_write_test(dir, 0x22ull, &t));
	CHECK(!thumbs_copy("0000000000000022", 64, got));
	thumbs_forget_failed();
	CHECK(!thumbs_copy("0000000000000022", 64, got)); /* queued now */
	CHECK(fd_readable(thumbs_event_fd(), 60000));
	thumbs_dispatch();
	CHECK(thumbs_copy("0000000000000022", 64, got) && got[0] == 5);
	CHECK(thumbs_copy("0000000000000011", 64, got)); /* still cached */
	thumbs_shutdown();
	unlink(kept);
	unlink(made);
	rmdir(dir);
}

/* At most 32 queued, the oldest dropped; newest first; a repeat moves to
 * newest; the load in flight is not queued again. */
static void test_thumbs_queue_contract(void) {
	char dir[] = "/tmp/r1thumbsXXXXXX";
	CHECK(mkdtemp(dir) != NULL);
	CHECK(thumbs_init(dir));
	uint16_t px[64 * 64];
	char k[17];
	rec_start(true);
	key_of(k, 100);
	thumbs_copy(k, 64, px);
	CHECK(rec_wait(1)); /* 100 in flight */
	for (int i = 1; i <= 33; i++) {
		key_of(k, i);
		thumbs_copy(k, 64, px);
	}
	key_of(k, 5);
	thumbs_copy(k, 64, px);
	key_of(k, 100);
	thumbs_copy(k, 64, px);
	rec_open();
	CHECK(rec_wait(33));
	/* 100, then 5, then 33 down to 2 without 5; 1 was dropped */
	int want[33] = {100, 5};
	for (int i = 33, j = 2; i >= 2; i--)
		if (i != 5)
			want[j++] = i;
	for (int j = 0; j < 33; j++) {
		key_of(k, want[j]);
		CHECK(strcmp(rec.keys[j], k) == 0);
	}
	thumbs_shutdown();
	thumbs_load_hook = NULL;
	rmdir(dir);
}

/* The loader must not interrupt the UI: a row's request woke it at once, on the R1's one CPU, 100 times in 0.3 s of an
 * A-Z drag. It runs in the UI's gaps, as a batch thread at a lower priority. */
static int loader_policy = -1, loader_nice = -100;
static void record_priority(const char *key, int size) {
	(void)key;
	(void)size;
	pthread_mutex_lock(&rec.mu);
	loader_policy = sched_getscheduler(0);
	loader_nice = getpriority(PRIO_PROCESS, 0);
	rec.n++;
	pthread_cond_broadcast(&rec.cv);
	pthread_mutex_unlock(&rec.mu);
}

static void test_thumbs_loader_yields_to_the_ui(void) {
	char dir[] = "/tmp/r1thumbsXXXXXX";
	CHECK(mkdtemp(dir) != NULL);
	CHECK(thumbs_init(dir));
	rec.n = 0;
	rec.closed = false;
	thumbs_load_hook = record_priority;
	uint16_t px[64 * 64];
	char k[17];
	key_of(k, 7);
	thumbs_copy(k, 64, px);
	CHECK(rec_wait(1));
	CHECK(loader_policy == 3); /* SCHED_BATCH */
	CHECK(loader_nice == 10);
	CHECK(sched_getscheduler(0) == 0 && getpriority(PRIO_PROCESS, 0) == 0); /* this thread, the UI's, as it was */
	thumbs_shutdown();
	thumbs_load_hook = NULL;
	rmdir(dir);
}

/* A load in flight during thumbs_forget is dropped, and the thumbnail is
 * loaded again when asked for. */
static void test_thumbs_forget_in_flight(void) {
	char dir[] = "/tmp/r1thumbsXXXXXX";
	CHECK(mkdtemp(dir) != NULL);
	uint16_t want[64 * 64];
	for (int i = 0; i < 64 * 64; i++)
		want[i] = (uint16_t)(i * 3);
	thumb_t t = {64, 0x445566, want};
	char path[512];
	thumb_path(path, sizeof path, dir, 0x00000000000000ddull);
	CHECK(thumb_write_test(dir, 0x00000000000000ddull, &t));
	CHECK(thumbs_init(dir));
	ready_calls = 0;
	thumbs_set_ready_cb(on_ready);
	uint16_t got[64 * 64];
	rec_start(true);
	CHECK(!thumbs_copy("00000000000000dd", 64, got));
	CHECK(rec_wait(1));
	thumbs_forget();
	CHECK(!thumbs_copy("00000000000000dd", 64, got));
	rec_open();
	for (int tries = 0; tries < 20 && ready_calls == 0; tries++)
		if (fd_readable(thumbs_event_fd(), 100))
			thumbs_dispatch();
	CHECK(ready_calls == 1 && rec.n == 2);
	CHECK(thumbs_copy("00000000000000dd", 64, got) && memcmp(got, want, sizeof got) == 0);
	thumbs_shutdown();
	thumbs_load_hook = NULL;
	unlink(path);
	rmdir(dir);
}

/* Makes the thumbnail when the second load starts (the first one found no file). */
static const char *make_dir; /* NULL: nothing to make */
static uint64_t make_key;
static const thumb_t *make_thumb;

static void record_and_make(const char *key, int size) {
	record_load(key, size);
	pthread_mutex_lock(&rec.mu);
	int n = rec.n;
	pthread_mutex_unlock(&rec.mu);
	if (n == 2 && make_dir)
		thumb_write_test(make_dir, make_key, make_thumb);
}

/* A load in flight when thumbs_forget_failed runs fails for a file that is
 * there now: its failure is dropped, and a request for the key loads again. */
static void test_thumbs_forget_failed_in_flight(void) {
	char dir[] = "/tmp/r1thumbsXXXXXX";
	CHECK(mkdtemp(dir) != NULL);
	uint16_t px[64 * 64];
	for (int i = 0; i < 64 * 64; i++)
		px[i] = 9;
	thumb_t t = {64, 0x090909, px};
	char path[512];
	thumb_path(path, sizeof path, dir, 0x33ull);
	make_dir = dir;
	make_key = 0x33ull;
	make_thumb = &t;
	CHECK(thumbs_init(dir));
	ready_calls = 0;
	thumbs_set_ready_cb(on_ready);
	uint16_t got[64 * 64];
	rec_start(true);
	thumbs_load_hook = record_and_make;
	CHECK(!thumbs_copy("0000000000000033", 64, got));
	CHECK(rec_wait(1)); /* in flight, and the file is missing */
	thumbs_forget_failed();
	CHECK(!thumbs_copy("0000000000000033", 64, got)); /* queued again, not skipped as busy */
	rec_open();
	for (int tries = 0; tries < 40 && ready_calls == 0; tries++)
		if (fd_readable(thumbs_event_fd(), 100))
			thumbs_dispatch();
	CHECK(ready_calls == 1 && rec.n == 2);
	CHECK(thumbs_copy("0000000000000033", 64, got) && got[0] == 9);
	thumbs_shutdown();
	thumbs_load_hook = NULL;
	make_dir = NULL;
	unlink(path);
	rmdir(dir);
}

static uint16_t rgb565(int r, int g, int b) {
	return (uint16_t)(r << 11 | g << 5 | b);
}

static void test_pxscale_565(void) {
	/* the same size is a copy */
	uint16_t src[4 * 4], dst[4 * 4];
	for (int i = 0; i < 16; i++) src[i] = (uint16_t)(i * 4099);
	pxscale_565(src, 4, dst, 4);
	CHECK(memcmp(src, dst, sizeof src) == 0);
	/* 2:1 averages each 2 x 2 block per channel, rounding half up */
	const uint16_t two[4] = {rgb565(0, 0, 0), rgb565(31, 63, 31), rgb565(2, 4, 6), rgb565(4, 8, 10)};
	uint16_t one;
	pxscale_565(two, 2, &one, 1);
	CHECK(one == rgb565(9, 19, 12)); /* 37/4, 75/4, 47/4 */
	/* 3 -> 2: output 0 takes pixel 0 and half of 1, output 1 half of 1 and 2 */
	const uint16_t row3[9] = {rgb565(30, 0, 0), rgb565(0, 0, 0), rgb565(0, 0, 30),
	                          rgb565(30, 0, 0), rgb565(0, 0, 0), rgb565(0, 0, 30),
	                          rgb565(30, 0, 0), rgb565(0, 0, 0), rgb565(0, 0, 30)};
	uint16_t row2[4];
	pxscale_565(row3, 3, row2, 2);
	CHECK(row2[0] == rgb565(20, 0, 0) && row2[1] == rgb565(0, 0, 20));
	CHECK(row2[2] == row2[0] && row2[3] == row2[1]);
	/* a flat cover stays exactly flat at the grid's sizes, every channel extreme too */
	static uint16_t big[220 * 220], small[206 * 206];
	const uint16_t flats[] = {rgb565(17, 41, 5), 0xffff, 0};
	for (size_t f = 0; f < sizeof flats / sizeof *flats; f++) {
		for (int i = 0; i < 220 * 220; i++) big[i] = flats[f];
		pxscale_565(big, 220, small, 206);
		bool flat = true;
		for (int i = 0; i < 206 * 206; i++) flat = flat && small[i] == flats[f];
		CHECK(flat);
	}
	/* a left/right split keeps its sides and blends only the column on the seam */
	for (int y = 0; y < 220; y++)
		for (int x = 0; x < 220; x++) big[y * 220 + x] = x < 109 ? 0 : 0xffff;
	pxscale_565(big, 220, small, 206);
	CHECK(small[0] == 0 && small[101] == 0 && small[103] == 0xffff && small[205] == 0xffff);
	CHECK(small[102] != 0 && small[102] != 0xffff && small[205 * 206 + 102] == small[102]);
}

static bool near_565(uint16_t a, uint16_t b) {
	int d[3] = {(a >> 11) - (b >> 11), (a >> 5 & 63) - (b >> 5 & 63), (a & 31) - (b & 31)};
	for (int k = 0; k < 3; k++)
		if (d[k] < -1 || d[k] > 1) return false;
	return true;
}

/* Rounded corners are baked into the pixels: outside the arc is the background, inside is the
 * cover, the edge blends; the four corners mirror each other. */
static void test_round_corners(void) {
	static uint16_t px[64 * 64];
	for (int i = 0; i < 64 * 64; i++) px[i] = 0xffff;
	pxscale_round_565(px, 64, 8, 0x0000, 0x0000);
	CHECK(px[0] == 0x0000);
	CHECK(px[63] == 0x0000);
	CHECK(px[64 * 63] == 0x0000);
	CHECK(px[64 * 63 + 63] == 0x0000);
	CHECK(px[64 * 32 + 32] == 0xffff);
	CHECK(px[64 * 8 + 8] == 0xffff);
	CHECK(px[64 * 7 + 7] == 0xffff); /* just inside the arc */
	CHECK(px[64 * 32] == 0xffff && px[32] == 0xffff); /* the edges between the corners are untouched */
	/* the arc's edge is blended: some pixel of the first row is neither colour */
	bool blended = false;
	for (int x = 0; x < 8; x++) blended = blended || (px[x] != 0x0000 && px[x] != 0xffff);
	CHECK(blended);
	bool mirrored = true;
	for (int y = 0; y < 64; y++)
		for (int x = 0; x < 32; x++) {
			mirrored = mirrored && near_565(px[y * 64 + x], px[y * 64 + 63 - x]);
			mirrored = mirrored && near_565(px[y * 64 + x], px[(63 - y) * 64 + x]);
			mirrored = mirrored && near_565(px[y * 64 + x], px[y + x * 64]); /* the diagonal too */
		}
	CHECK(mirrored);

	/* the top corners blend to bg_top, the bottom ones to bg_bottom */
	const uint16_t top = rgb565(31, 0, 0), bottom = rgb565(0, 0, 31);
	for (int i = 0; i < 64 * 64; i++) px[i] = 0xffff;
	pxscale_round_565(px, 64, 8, top, bottom);
	CHECK(px[0] == top && px[63] == top && px[64 * 63] == bottom && px[64 * 63 + 63] == bottom);
	/* a radius past half the size is held to it; 0 changes nothing */
	uint16_t tiny[4 * 4];
	for (int i = 0; i < 16; i++) tiny[i] = 0xffff;
	pxscale_round_565(tiny, 4, 0, 0, 0);
	bool same = true;
	for (int i = 0; i < 16; i++) same = same && tiny[i] == 0xffff;
	CHECK(same);
	uint16_t half[4 * 4];
	for (int i = 0; i < 16; i++) half[i] = 0xffff;
	pxscale_round_565(tiny, 4, 100, 0, 0);
	pxscale_round_565(half, 4, 2, 0, 0);
	CHECK(memcmp(tiny, half, sizeof tiny) == 0);
	CHECK(tiny[0] != 0xffff && tiny[0] == tiny[3] && tiny[0] == tiny[12] && tiny[0] == tiny[15]);
}

/* Every radius's edge is its own however the kept ones come and go (four are kept, none past 32): each corner pixel is
 * white over black by the share of 8 x 8 samples inside the arc. */
static void test_round_corners_every_radius(void) {
	enum { N = 80 };
	static uint16_t px[N * N];
	bool same = true;
	for (int turn = 0; turn < 3 * 40; turn++) {
		const int r = turn % 3 == 2 ? 8 : 1 + turn * 7 % 40; /* one on every third turn, as a list's beside a morph's */
		for (int i = 0; i < N * N; i++) px[i] = 0xffff;
		pxscale_round_565(px, N, r, 0x0000, 0x0000);
		for (int y = 0; y < r; y++)
			for (int x = 0; x < r; x++) {
				int in = 0;
				for (int s = 0; s < 64; s++) {
					int dx = 16 * r - 2 * (8 * x + s % 8) - 1, dy = 16 * r - 2 * (8 * y + s / 8) - 1;
					in += dx * dx + dy * dy <= 256 * r * r;
				}
				uint16_t want = rgb565((31 * in + 32) >> 6, (63 * in + 32) >> 6, (31 * in + 32) >> 6);
				same = same && px[y * N + x] == want && px[(N - 1 - y) * N + N - 1 - x] == want;
			}
	}
	CHECK(same);
}

/* A background by position: green's level is the column and blue's the row. */
static uint16_t corner_bg(int x, int y, void *ud) {
	(void)ud;
	return rgb565(0, x, y % 32);
}

/* On a background that varies, each corner takes the colour behind that pixel, and matches the flat bake's shape. */
static void test_round_corners_over(void) {
	static uint16_t px[64 * 64], flat[64 * 64];
	for (int i = 0; i < 64 * 64; i++) px[i] = 0xffff;
	pxscale_round_565_over(px, 64, 8, corner_bg, NULL);
	CHECK(px[0] == corner_bg(0, 0, NULL) && px[63] == corner_bg(63, 0, NULL));
	CHECK(px[64 * 63] == corner_bg(0, 63, NULL) && px[64 * 63 + 63] == corner_bg(63, 63, NULL));
	CHECK(px[64 * 32 + 32] == 0xffff && px[32] == 0xffff && px[64 * 32] == 0xffff);
	/* the same pixels are touched as with a flat colour */
	for (int i = 0; i < 64 * 64; i++) flat[i] = 0xffff;
	pxscale_round_565(flat, 64, 8, 0x0000, 0x0000);
	bool same = true;
	for (int i = 0; i < 64 * 64; i++) same = same && (px[i] == 0xffff) == (flat[i] == 0xffff);
	CHECK(same);
	/* 0 changes nothing */
	for (int i = 0; i < 64 * 64; i++) px[i] = 0xffff;
	pxscale_round_565_over(px, 64, 0, corner_bg, NULL);
	CHECK(px[0] == 0xffff);
}

static void test_azstrip_letter_at(void) {
	static const char labelled[10] = {'#', 'a', 'd', 'g', 'j', 'm', 'p', 's', 'v', 'z'};
	const int32_t heights[3] = {270, 528, 608};
	for (int i = 0; i < 3; i++) {
		int32_t h = heights[i];
		for (int k = 0; k < 10; k++) /* each label's centre is its letter */
			CHECK(azstrip_letter_at(h * (2 * k + 1) / 20, h) == labelled[k]);
		CHECK(azstrip_letter_at(0, h) == '#' && azstrip_letter_at(h - 1, h) == 'z');
		CHECK(azstrip_letter_at(-5, h) == '#' && azstrip_letter_at(h + 5, h) == 'z');
		bool seen[27] = {false};
		int prev = 0;
		for (int32_t y = 0; y < h; y++) {
			char c = azstrip_letter_at(y, h);
			CHECK(c == '#' || (c >= 'a' && c <= 'z'));
			int band = c == '#' ? 0 : c - 'a' + 1;
			CHECK(band >= prev); /* never back as y grows */
			prev = band;
			seen[band] = true;
		}
		for (int b = 0; b < 27; b++)
			CHECK(seen[b]);
		/* between A's and D's centres: a, b, c, d in that order, nothing else */
		const char want[4] = {'a', 'b', 'c', 'd'};
		int at = 0;
		for (int32_t y = h * 3 / 20; y <= h * 5 / 20; y++) {
			char c = azstrip_letter_at(y, h);
			if (at < 3 && c != want[at]) at++;
			CHECK(c == want[at]);
		}
		CHECK(at == 3);
	}
	CHECK(azstrip_letter_at(5, 0) == '#');
}

/* An artist's albums as header rows with their tracks under them. */
static void test_ui_group_index(void) {
	const size_t counts[3] = {2, 0, 3};
	const unsigned char first[3] = {'a', 'b', 'c'};
	groups_t g;
	CHECK(groups_build(&g, counts, first, 3));
	CHECK(groups_rows(&g) == 7 && groups_count(&g) == 2);
	size_t group, offset;
	CHECK(groups_locate(&g, 0, &group, &offset) && group == 0);
	CHECK(!groups_locate(&g, 1, &group, &offset) && group == 0 && offset == 0);
	CHECK(!groups_locate(&g, 2, &group, &offset) && group == 0 && offset == 1);
	CHECK(groups_locate(&g, 3, &group, &offset) && group == 2); /* the empty group is skipped */
	CHECK(!groups_locate(&g, 4, &group, &offset) && group == 2 && offset == 0);
	CHECK(!groups_locate(&g, 6, &group, &offset) && group == 2 && offset == 2);
	/* the play position of a track row: tracks before it, never counting headers */
	CHECK(groups_track_index(&g, 1) == 0 && groups_track_index(&g, 2) == 1);
	CHECK(groups_track_index(&g, 4) == 2 && groups_track_index(&g, 6) == 4);
	/* a letter lands on the header of the first group at or after it */
	CHECK(groups_row_of_letter(&g, '#') == 0 && groups_row_of_letter(&g, 'a') == 0);
	CHECK(groups_row_of_letter(&g, 'b') == 3 && groups_row_of_letter(&g, 'c') == 3);
	CHECK(groups_row_of_letter(&g, 'd') == 3); /* past the last: the last header */
	groups_free(&g);
	/* nothing at all */
	CHECK(groups_build(&g, counts, first, 0) && groups_rows(&g) == 0 && groups_row_of_letter(&g, 'm') == 0);
	groups_free(&g);
}

static void test_ui_book_progress(void) {
	const uint64_t dur[] = {100000, 200000, 300000};
	const char *rels[] = {"b/1.m4a", "b/2.m4a", "b/3.m4a"};
	userdata_book_t sv = {.pos_ms = 50000};
	uint64_t done, total;
	snprintf(sv.file, sizeof sv.file, "b/2.m4a");
	bookprog_compute(dur, rels, 3, &sv, &done, &total);
	CHECK(done == 150000 && total == 600000);
	/* a position past the file's end counts the file, no more */
	sv.pos_ms = 999000;
	bookprog_compute(dur, rels, 3, &sv, &done, &total);
	CHECK(done == 300000 && total == 600000);
	/* a saved file that is not among the files, or no saved place: nothing done */
	snprintf(sv.file, sizeof sv.file, "b/gone.m4a");
	bookprog_compute(dur, rels, 3, &sv, &done, &total);
	CHECK(done == 0 && total == 600000);
	bookprog_compute(dur, rels, 3, NULL, &done, &total);
	CHECK(done == 0 && total == 600000);
	/* finished is all of it, wherever the place was left */
	sv.finished = true;
	bookprog_compute(dur, rels, 3, &sv, &done, &total);
	CHECK(done == 600000 && total == 600000);
	/* the line under a title */
	char b[96];
	sv = (userdata_book_t){.pos_ms = 50000};
	snprintf(sv.file, sizeof sv.file, "b/2.m4a");
	bookprog_line(b, sizeof b, "Ann", 150000, 600000, &sv);
	CHECK(strcmp(b, "Ann \xc2\xb7 8 min left") == 0);
	bookprog_line(b, sizeof b, "Ann", 0, 600000, NULL);
	CHECK(strcmp(b, "Ann \xc2\xb7 10 min") == 0);
	/* a length not known: the author alone */
	bookprog_line(b, sizeof b, "Ann", 0, 0, NULL);
	CHECK(strcmp(b, "Ann") == 0);
	bookprog_left_short(b, sizeof b, 60000, 60000 + 3 * 3600000, false);
	CHECK(strcmp(b, "3 h left") == 0);
	bookprog_left_short(b, sizeof b, 0, 11520000, false);
	CHECK(strcmp(b, "3 h 12 min left") == 0);
	bookprog_left_short(b, sizeof b, 600000, 600000, false); /* at its very end, not marked finished */
	CHECK(strcmp(b, "1 min left") == 0);
	bookprog_left_short(b, sizeof b, 0, 0, false);
	CHECK(b[0] == 0);
	sv.finished = true;
	sv.played_at = time(NULL);
	char when[32], want[64];
	bookprog_finished(when, sizeof when, sv.played_at, sv.played_at);
	snprintf(want, sizeof want, "Ann \xc2\xb7 %s", when);
	bookprog_line(b, sizeof b, "Ann", 600000, 600000, &sv);
	CHECK(strcmp(b, want) == 0 && strncmp(b, "Ann \xc2\xb7 Finished ", 16) == 0);
	/* a place saved at 0 ms reads like no place: the total, not "left" (card and row agree) */
	sv = (userdata_book_t){.pos_ms = 0};
	bookprog_time(b, sizeof b, 0, 600000, &sv);
	CHECK(strcmp(b, "10 min") == 0);
	bookprog_line(b, sizeof b, "", 0, 600000, NULL);
	CHECK(strcmp(b, "10 min") == 0);
}

/* The finished date, local (TZ=UTC here): the year only when it is not now's. */
static void test_bookprog_finished(void) {
	const char *old = getenv("TZ");
	char *saved = old ? strdup(old) : NULL;
	setenv("TZ", "UTC0", 1);
	tzset();
	char b[32];
	bookprog_finished(b, sizeof b, 1791806400, 1793318400); /* 2026-10-12 12:00, now 2026-10-30 */
	CHECK(strcmp(b, "Finished 12 Oct") == 0);
	bookprog_finished(b, sizeof b, 1740960000, 1793318400); /* 2025-03-03 */
	CHECK(strcmp(b, "Finished 3 Mar 2025") == 0);
	CHECK(bookprog_year_start(1761782400) == 1735689600); /* 2025-10-30 -> 2025-01-01 00:00 */
	CHECK(bookprog_year_start(1735689600) == 1735689600);
	if (saved) setenv("TZ", saved, 1);
	else unsetenv("TZ");
	free(saved);
	tzset();
}

static void test_np_tint(void) {
	CHECK(np_tint(0xff0000, APPEARANCE_DARK) == 0x720000); /* 45 % of the dominant colour over dark's black bg */
	CHECK(np_tint(0, APPEARANCE_DARK) == 0x000000);
	CHECK(np_tint(0xff0000, APPEARANCE_LIGHT) == 0xFFB2B2); /* 30 % of it over light's white bg */
	CHECK(np_tint(0, APPEARANCE_LIGHT) == 0xFFFFFF);
}

static double mini_lin(double c) {
	return c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4);
}

/* rgb's WCAG luminance at the RGB565 level below (up 0) or above (up 1) each channel: the two the dither shows. */
static double mini_lum(uint32_t rgb, int up) {
	double l[3];
	for (int k = 0; k < 3; k++) {
		uint32_t c = rgb >> (16 - 8 * k) & 255, m = k == 1 ? 63 : 31, v = (c * m + (up ? 254u : 0u)) / 255;
		l[k] = mini_lin((double)v / m);
	}
	return 0.2126 * l[0] + 0.7152 * l[1] + 0.0722 * l[2];
}

/* The mini player's flat colour keeps both lines readable over any dominant colour, and leaves alone one that
 * already is. */
/* The worst contrast of a tint function's colour, over a sweep of dominant colours, for text and the second colour. */
static double tint_worst(uint32_t (*tint)(uint32_t, appearance_t), appearance_t a, uint32_t second) {
	const palette_t *p = palette_get(a, ACCENT_DEFAULT);
	const double fg[2] = {mini_lum(p->text, 0), mini_lum(second, 0)};
	double worst = 99;
	for (uint32_t r = 0; r < 256; r += 17)
		for (uint32_t g = 0; g < 256; g += 17)
			for (uint32_t b = 0; b < 256; b += 17) {
				uint32_t c = tint(r << 16 | g << 8 | b, a);
				for (int up = 0; up < 2; up++)
					for (int t = 0; t < 2; t++) {
						double bg = mini_lum(c, up), x = fg[t] > bg ? (fg[t] + 0.05) / (bg + 0.05) : (bg + 0.05) / (fg[t] + 0.05);
						if (x < worst) worst = x;
					}
			}
	return worst;
}

static void test_np_mini_tint(void) {
	for (int a = APPEARANCE_DARK; a <= APPEARANCE_LIGHT; a++)
		CHECK(tint_worst(np_mini_tint, (appearance_t)a, palette_get((appearance_t)a, ACCENT_DEFAULT)->mini_line) >= 4.5);
	CHECK(np_mini_tint(0x802020, APPEARANCE_DARK) == np_tint(0x802020, APPEARANCE_DARK));
	CHECK(np_mini_tint(0xffffff, APPEARANCE_DARK) != np_tint(0xffffff, APPEARANCE_DARK)); /* pale: darkened */
}

/* Now Playing's tint (the gradient's top, the flat colour) keeps text and text_dim readable over any dominant colour. */
static void test_np_page_tint(void) {
	for (int a = APPEARANCE_DARK; a <= APPEARANCE_LIGHT; a++)
		CHECK(tint_worst(np_page_tint, (appearance_t)a, palette_get((appearance_t)a, ACCENT_DEFAULT)->text_dim) >= 4.5);
	CHECK(np_page_tint(0x401010, APPEARANCE_DARK) == np_tint(0x401010, APPEARANCE_DARK)); /* already readable */
	CHECK(np_page_tint(0, APPEARANCE_LIGHT) == np_tint(0, APPEARANCE_LIGHT));             /* no cover: bg */
	/* Now Playing's own: text and np_dim */
	for (int a = APPEARANCE_DARK; a <= APPEARANCE_LIGHT; a++)
		CHECK(tint_worst(np_player_tint, (appearance_t)a, palette_get((appearance_t)a, ACCENT_DEFAULT)->np_dim) >= 4.5);
}

/* The bounds: dark only caps, light only floors, and each keeps text_dim at NP_BLUR_CONTRAST. */
static void test_np_page_lum(void) {
	double lo, hi;
	np_page_lum(APPEARANCE_DARK, &lo, &hi);
	CHECK(lo == 0 && hi > 0.03 && hi < 0.07);
	np_page_lum(APPEARANCE_LIGHT, &lo, &hi);
	CHECK(hi == 1 && lo > 0.5 && lo < 0.7);
	/* Now Playing's: the same in dark; in light, np_dim lets the page go darker, while greys keep np_page_lum's */
	double plo, phi;
	np_player_lum(APPEARANCE_DARK, &plo, &phi);
	np_page_lum(APPEARANCE_DARK, &lo, &hi);
	CHECK(plo == lo && phi == hi && np_player_grey_lum(APPEARANCE_DARK) == 0);
	np_player_lum(APPEARANCE_LIGHT, &plo, &phi);
	np_page_lum(APPEARANCE_LIGHT, &lo, &hi);
	CHECK(phi == 1 && plo > 0.2 && plo < lo - 0.15);
	CHECK(np_player_grey_lum(APPEARANCE_LIGHT) == lo);
	for (int b = 0; b < 4; b++) CHECK(np_player_keep(b, APPEARANCE_DARK) == np_blur_keep(b, APPEARANCE_DARK));
	CHECK(np_player_keep(1, APPEARANCE_LIGHT) > np_blur_keep(1, APPEARANCE_LIGHT));
}

/* ---- Now Playing's look and its profiles (npprof) ------------------------------------------------- */

/* prefs in a fresh directory of its own; the path goes to dir. */
static void fresh_prefs(char dir[32]) {
	snprintf(dir, 32, "/tmp/r1npprofXXXXXX");
	CHECK(mkdtemp(dir) != NULL);
	CHECK(prefs_load(dir));
}

static void drop_prefs(const char *dir) {
	char p[64];
	snprintf(p, sizeof p, "%s/settings.ini", dir);
	unlink(p);
	rmdir(dir);
}

static np_look_t look_of(np_bg_t bg, bool refl, int strength, int fade, int reach) {
	np_look_t l = {bg, refl, strength, fade, reach, false, {0}};
	np_look_defaults(&l);
	return l;
}

static void test_install_defaults(void) {
	char dir[32];
	fresh_prefs(dir);
	CHECK(prefs_load_with_defaults(dir, install_defaults));
	np_look_t look;
	np_look_read(&look);
	CHECK(look.bg == NP_BG_BLUR && look.reflection && !look.floor);
	CHECK(look.strength == 50 && look.fade == 150 && look.reach == 100);
	CHECK(look.set[NP_SET_BLUR_STRENGTH] == 75 && look.set[NP_SET_BLUR_SOFT] == 3 &&
	      look.set[NP_SET_BLUR_COLOUR] == 150);
	CHECK(pagebg_bg() == NP_BG_BLUR && pagebg_reach() == PAGEBG_REACH_PAGE);
	CHECK(!strcmp(prefs_get("ui.mini", ""), "same"));
	CHECK(azstrip_autohide());
	CHECK(!strcmp(prefs_get("nav.hero_morph", ""), "0"));
	CHECK(!strcmp(prefs_get("ui.volume_size", ""), "50"));
	lock_prefs_t lock;
	lock_prefs_read(&lock);
	CHECK(!lock.on && lock.font == LOCK_FONT_BOLD);
	cpt_order_t tiles;
	cpt_parse(prefs_get("cpanel.tiles_order", ""), 8, &tiles);
	CHECK(tiles.n == 8 && tiles.ids[6] == CPT_SHUFFLE && tiles.ids[7] == CPT_REPEAT);
	cpw_order_t widgets;
	cpw_parse(prefs_get("cpanel.widgets", NULL), &widgets);
	CHECK(widgets.n == 2 && widgets.ids[0] == CPW_RECENT && widgets.ids[1] == CPW_LISTENING);
	CHECK(!strcmp(prefs_get("cpanel.full", ""), "1") && !strcmp(prefs_get("cpanel.slider", ""), "bar"));
	CHECK(!strcmp(prefs_get("cpanel.volume", ""), "0"));
	CHECK(!strcmp(prefs_get("power.indicator_lights", ""), "0"));

	CHECK(prefs_set("np.reflection", "0"));
	CHECK(prefs_load_with_defaults(dir, install_defaults));
	np_look_read(&look);
	CHECK(!look.reflection && look.bg == NP_BG_BLUR);
	drop_prefs(dir);

	/* A pre-existing install keeps its implicit choices, too. */
	fresh_prefs(dir);
	CHECK(prefs_set("setup.done", "1"));
	CHECK(prefs_load_with_defaults(dir, install_defaults));
	CHECK(!prefs_get("ui.np", NULL) && !prefs_get("lock.on", NULL));
	drop_prefs(dir);
}

/* Unset: the gradient, no reflection (40 %, a 1.25 fade, all the room below the cover, when it is turned on). Out of
 * range: the default. */
static void test_np_look_defaults(void) {
	char dir[32];
	fresh_prefs(dir);
	np_look_t l, want = look_of(NP_BG_GRADIENT, false, 40, 125, 100);
	np_look_read(&l);
	CHECK(np_look_equal(&l, &want));
	np_look_t mine = look_of(NP_BG_MESH, true, 31, 150, 60);
	np_look_write(&mine);
	np_look_read(&l);
	CHECK(np_look_equal(&l, &mine));
	CHECK(strcmp(prefs_get("ui.np", NULL), "mesh") == 0);
	CHECK(!l.floor); /* below the cover, unset */
	mine.floor = true;
	CHECK(!np_look_equal(&l, &mine)); /* a look of its own */
	np_look_write(&mine);
	np_look_read(&l);
	CHECK(l.floor && np_look_equal(&l, &mine));
	CHECK(strcmp(prefs_get("np.refl.floor", NULL), "1") == 0);
	prefs_set("np.refl.strength", "33"); /* any value in range */
	np_look_read(&l);
	CHECK(l.strength == 33);
	prefs_set("np.refl.strength", "70");
	prefs_set("np.refl.fade", "99");
	prefs_set("np.refl.reach", "20");
	np_look_read(&l);
	CHECK(l.strength == NP_REFL_STRENGTH_DEF && l.fade == NP_REFL_FADE_DEF && l.reach == NP_REFL_REACH_DEF);
	drop_prefs(dir);
}

/* Settings saved before the sliders: the reflection's length in pixels (of the room below the cover) becomes a reach,
 * and each old choice digit the value it now is. */
static void test_np_look_migrates(void) {
	static const struct {
		const char *length;
		int reach;
	} lens[] = {{"bottom", 100}, {"300", 89}, {"175", 52}, {"50", NP_REFL_REACH_LO}, {"garbage", 100}};
	for (size_t i = 0; i < sizeof lens / sizeof lens[0]; i++) {
		char dir[32];
		fresh_prefs(dir);
		prefs_set("np.refl.length", lens[i].length);
		np_look_t l;
		np_look_read(&l);
		CHECK(l.reach == lens[i].reach);
		drop_prefs(dir);
	}
	char dir[32];
	fresh_prefs(dir);
	prefs_set("np.blur.soft", "2");   /* the third choice: 12 passes */
	prefs_set("np.mesh.bright", "0"); /* Dim */
	prefs_set("np.mesh.blend", "x");  /* not a choice: the default */
	prefs_set("np.duo.contrast", "9");
	np_look_t l;
	np_look_read(&l);
	CHECK(l.set[NP_SET_BLUR_SOFT] == 12 && l.set[NP_SET_MESH_STRENGTH] == 29);
	CHECK(l.set[NP_SET_MESH_BLEND] == np_sets[NP_SET_MESH_BLEND].def);
	CHECK(l.set[NP_SET_DUO_CONTRAST] == np_sets[NP_SET_DUO_CONTRAST].def);
	prefs_set("np.blur.softness", "5"); /* the new key wins */
	np_look_read(&l);
	CHECK(l.set[NP_SET_BLUR_SOFT] == 5);
	drop_prefs(dir);
}

/* Saved by name: a name used before (in any case) is saved over; at most NP_PROF_MAX; a deletion moves the rest up. */
/* The lock's look: unset, its own blur (not Now Playing's gradient); its own keys, never Now Playing's; "np" follows
 * Now Playing's, without the reflection, its own settings kept for when it stops following. */
static void test_lock_look(void) {
	char dir[32];
	fresh_prefs(dir);
	np_look_t l, np = look_of(NP_BG_MESH, true, 31, 150, 60);
	np.set[NP_SET_MESH_BLEND] = 80;
	np_look_write(&np);
	CHECK(!lock_look_read(&l));
	CHECK(l.bg == NP_BG_BLUR && !l.reflection && l.set[NP_SET_MESH_BLEND] == np_sets[NP_SET_MESH_BLEND].def);
	np_look_t mine = l;
	mine.bg = NP_BG_DUOTONE;
	mine.set[NP_SET_DUO_CONTRAST] = 90;
	mine.set[NP_SET_MESH_BLEND] = 10; /* another background's: not saved */
	lock_look_write(&mine, false);
	CHECK(!lock_look_read(&l));
	CHECK(l.bg == NP_BG_DUOTONE && l.set[NP_SET_DUO_CONTRAST] == 90);
	CHECK(l.set[NP_SET_MESH_BLEND] == np_sets[NP_SET_MESH_BLEND].def);
	CHECK(strcmp(prefs_get("lock.bg", ""), "duotone") == 0 && strcmp(prefs_get("lock.duo.con", ""), "90") == 0);
	np_look_t n;
	np_look_read(&n);
	CHECK(np_look_equal(&n, &np)); /* Now Playing's untouched */
	lock_look_shown(&l);
	CHECK(l.bg == NP_BG_DUOTONE);
	lock_look_write(&mine, true); /* follow Now Playing's */
	CHECK(lock_look_read(&l) && l.bg == NP_BG_BLUR && l.set[NP_SET_DUO_CONTRAST] == 90);
	lock_look_shown(&l);
	CHECK(l.bg == NP_BG_MESH && !l.reflection && l.set[NP_SET_MESH_BLEND] == 80);
	prefs_set("lock.bg", "nonsense");
	CHECK(!lock_look_read(&l) && l.bg == NP_BG_BLUR);
	drop_prefs(dir);
}

static void test_np_prof_save_delete(void) {
	char dir[32], name[NP_PROF_NAME_MAX + 1];
	fresh_prefs(dir);
	CHECK(np_prof_count() == 0);
	np_look_t a = look_of(NP_BG_BLUR, true, 40, 125, 100), b = look_of(NP_BG_DUOTONE, false, 25, 100, 45), got;
	CHECK(np_prof_save(&a, "Night"));
	CHECK(np_prof_save(&b, "Vivid; bright"));
	CHECK(np_prof_count() == 2);
	CHECK(np_prof_get(1, &got, name, sizeof name) && np_look_equal(&got, &b) && strcmp(name, "Vivid; bright") == 0);
	CHECK(np_prof_save(&b, "night")); /* over Night, under its new name */
	CHECK(np_prof_count() == 2);
	CHECK(np_prof_get(0, &got, name, sizeof name) && np_look_equal(&got, &b) && strcmp(name, "night") == 0);
	CHECK(!np_prof_save(&a, ""));
	CHECK(!np_prof_save(&a, "A name far longer than twenty-four bytes"));
	for (int i = 2; i < NP_PROF_MAX; i++) {
		char n[16];
		snprintf(n, sizeof n, "P%d", i);
		CHECK(np_prof_save(&a, n));
	}
	CHECK(np_prof_count() == NP_PROF_MAX);
	CHECK(!np_prof_save(&a, "One more")); /* full */
	CHECK(np_prof_save(&a, "P3"));        /* but a name used before is saved over */
	np_prof_delete(0);
	CHECK(np_prof_count() == NP_PROF_MAX - 1);
	CHECK(np_prof_get(0, &got, name, sizeof name) && strcmp(name, "Vivid; bright") == 0);
	CHECK(!np_prof_get(NP_PROF_MAX - 1, &got, name, sizeof name));
	prefs_set("np.prof.0", "garbage");
	CHECK(!np_prof_get(0, &got, name, sizeof name));
	drop_prefs(dir);
}

/* The position is saved in a profile, and one saved before there was a position reads as below the cover. */
static void test_np_prof_floor(void) {
	char dir[32], name[NP_PROF_NAME_MAX + 1];
	fresh_prefs(dir);
	np_look_t a = look_of(NP_BG_BLUR, true, 31, 150, 60), got;
	a.floor = true;
	CHECK(np_prof_save(&a, "On; the floor"));
	CHECK(np_prof_get(0, &got, name, sizeof name) && got.floor && np_look_equal(&got, &a));
	CHECK(strcmp(name, "On; the floor") == 0);
	prefs_set("np.prof.1", "1;mesh;1;40;125;bottom;0;Older; one");
	np_look_t old = look_of(NP_BG_MESH, true, 40, 125, 100);
	CHECK(np_prof_get(1, &got, name, sizeof name) && !got.floor && np_look_equal(&got, &old));
	CHECK(strcmp(name, "Older; one") == 0);
	CHECK(np_prof_count() == 2);
	CHECK(np_prof_next(&a) == 1); /* the two are different looks */
	old.floor = true;
	CHECK(np_prof_next(&old) == 0); /* the older one, on the floor, is neither */
	prefs_set("np.prof.0", "2;mesh;1;1;40");
	CHECK(!np_prof_get(0, &got, name, sizeof name)); /* cut short */
	drop_prefs(dir);
}

/* Unset, every background's settings are today's look, and a value out of range reads as the default. */
static void test_np_sets_defaults(void) {
	char dir[32];
	fresh_prefs(dir);
	np_look_t l;
	np_look_read(&l);
	for (int i = 0; i < NP_SET_COUNT; i++) CHECK(l.set[i] == np_sets[i].def);
	CHECK(np_look_value(&l, NP_SET_GRAD_STRENGTH) == 100 && np_look_value(&l, NP_SET_GRAD_LENGTH) == 800);
	CHECK(np_blur_keep(np_look_value(&l, NP_SET_BLUR_STRENGTH), APPEARANCE_DARK) == NP_BLUR_KEEP_DARK);
	CHECK(np_blur_keep(np_look_value(&l, NP_SET_MESH_STRENGTH), APPEARANCE_LIGHT) == NP_BLUR_KEEP_LIGHT);
	CHECK(np_rgb_mix(0x102030, 0xA0B0C0, 100) == 0xA0B0C0); /* full strength: the colour itself */
	prefs_set("np.blur.softness", "13");
	prefs_set("np.mesh.spread", "x");
	np_look_read(&l);
	CHECK(l.set[NP_SET_BLUR_SOFT] == np_sets[NP_SET_BLUR_SOFT].def && l.set[NP_SET_MESH_BLEND] == np_sets[NP_SET_MESH_BLEND].def);
	drop_prefs(dir);
}

/* Each background keeps its own: saving one look leaves the others' settings, and only its own make looks differ. */
static void test_np_sets_per_background(void) {
	char dir[32];
	fresh_prefs(dir);
	np_look_t mesh = look_of(NP_BG_MESH, false, 40, 125, 100), got;
	mesh.set[NP_SET_MESH_BLEND] = 80;
	np_look_write(&mesh);
	np_look_t blur = look_of(NP_BG_BLUR, false, 40, 125, 100);
	blur.set[NP_SET_BLUR_SOFT] = 7;
	blur.set[NP_SET_MESH_BLEND] = 10; /* not this background's: not saved */
	np_look_write(&blur);
	np_look_read(&got);
	CHECK(got.bg == NP_BG_BLUR && got.set[NP_SET_BLUR_SOFT] == 7);
	CHECK(got.set[NP_SET_MESH_BLEND] == 80);
	np_look_t other = blur;
	other.set[NP_SET_MESH_COLOUR] = 0;
	CHECK(np_look_equal(&blur, &other)); /* another background's: the same look */
	other.set[NP_SET_BLUR_COLOUR] = 150;
	CHECK(!np_look_equal(&blur, &other));
	drop_prefs(dir);
}

/* A profile keeps the settings; one saved before them reads with the defaults, one with choice digits as their values.
 * Using it leaves other backgrounds'. */
static void test_np_prof_sets(void) {
	char dir[32], name[NP_PROF_NAME_MAX + 1];
	fresh_prefs(dir);
	np_look_t a = look_of(NP_BG_DUOTONE, true, 31, 150, 60), got;
	a.floor = true;
	a.set[NP_SET_DUO_CONTRAST] = 90;
	a.set[NP_SET_DUO_STRENGTH] = 75;
	CHECK(np_prof_save(&a, "12;34 a; name"));
	CHECK(np_prof_get(0, &got, name, sizeof name) && np_look_equal(&got, &a));
	CHECK(got.set[NP_SET_DUO_CONTRAST] == 90 && strcmp(name, "12;34 a; name") == 0);
	prefs_set("np.prof.1", "2;mesh;1;1;40;125;bottom;0;Older; one");
	np_look_t old = look_of(NP_BG_MESH, true, 40, 125, 100);
	old.floor = true;
	CHECK(np_prof_get(1, &got, name, sizeof name) && np_look_equal(&got, &old) && strcmp(name, "Older; one") == 0);
	prefs_set("np.prof.2", "3;mesh;1;1;40;125;bottom;0;99;Cut short"); /* digits missing or out of range: the defaults */
	CHECK(np_prof_get(2, &got, name, sizeof name) && got.set[NP_SET_GRAD_STRENGTH] == np_sets[NP_SET_GRAD_STRENGTH].def);
	CHECK(got.set[NP_SET_MESH_BLEND] == np_sets[NP_SET_MESH_BLEND].def && strcmp(name, "Cut short") == 0);
	prefs_set("np.prof.3", "3;blur;1;0;40;125;168;0;0010;Digits"); /* old choices: 50 %, 50 %, Normal, the least */
	CHECK(np_prof_get(3, &got, name, sizeof name) && got.reach == 50 && got.set[NP_SET_GRAD_STRENGTH] == 50);
	CHECK(got.set[NP_SET_BLUR_STRENGTH] == 50 && got.set[NP_SET_BLUR_SOFT] == 1);
	prefs_set("np.prof.4", "4;blur;1;0;35;180;70;0;50,60,999;Four"); /* the rest, and one out of range: the defaults */
	CHECK(np_prof_get(4, &got, name, sizeof name) && got.reach == 70 && got.strength == 35 && got.fade == 180);
	CHECK(got.set[NP_SET_GRAD_STRENGTH] == 50 && got.set[NP_SET_GRAD_LENGTH] == 60);
	CHECK(got.set[NP_SET_BLUR_STRENGTH] == np_sets[NP_SET_BLUR_STRENGTH].def && strcmp(name, "Four") == 0);
	np_look_t mine = look_of(NP_BG_BLUR, false, 40, 125, 100);
	mine.set[NP_SET_BLUR_SOFT] = 7;
	np_look_write(&mine);
	CHECK(np_prof_get(0, &got, name, sizeof name));
	np_look_write(&got); /* the profile, on another background */
	np_look_read(&got);
	CHECK(got.bg == NP_BG_DUOTONE && got.set[NP_SET_DUO_CONTRAST] == 90 && got.set[NP_SET_BLUR_SOFT] == 7);
	drop_prefs(dir);
}

/* The badge's cycle: the profile after the one the look is now, the first when it is none of them; -1 with none. */
static void test_np_prof_next(void) {
	char dir[32];
	fresh_prefs(dir);
	np_look_t a = look_of(NP_BG_BLUR, true, 40, 125, 100), b = look_of(NP_BG_MESH, false, 40, 125, 100),
			  c = look_of(NP_BG_PLAIN, true, 50, 200, 74), other = look_of(NP_BG_COLOUR, false, 40, 125, 100);
	CHECK(np_prof_next(&a) == -1);
	CHECK(np_prof_save(&a, "A") && np_prof_save(&b, "B") && np_prof_save(&c, "C"));
	CHECK(np_prof_next(&a) == 1);
	CHECK(np_prof_next(&b) == 2);
	CHECK(np_prof_next(&c) == 0);
	CHECK(np_prof_next(&other) == 0);
	drop_prefs(dir);
}

static void test_np_bg_parse(void) {
	for (int t = 0; t < NP_BG_COUNT; t++)
		CHECK(np_bg_parse(np_bg_name((np_bg_t)t)) == (np_bg_t)t);
	CHECK(np_bg_parse(NULL) == NP_BG_GRADIENT);
	CHECK(np_bg_parse("nonsense") == NP_BG_GRADIENT);
	CHECK(np_bg_parse("duotone") == NP_BG_DUOTONE && np_bg_parse("mesh") == NP_BG_MESH);
	CHECK(strcmp(np_bg_name(NP_BG_DUOTONE), "duotone") == 0 && strcmp(np_bg_name(NP_BG_MESH), "mesh") == 0);
	CHECK(NP_BG_COUNT == 6);
}

static void test_np_gradient(void) {
	uint16_t px[4 * 10];
	np_gradient(px, 4, 10, 0xff0000, 0, 2, 8);
	for (int i = 0; i < 8; i++) CHECK(px[i] == 0xF800);
	for (int i = 32; i < 40; i++) CHECK(px[i] == 0);
	int sum = 0;
	for (int i = 20; i < 24; i++) sum += px[i] >> 11;
	CHECK(sum >= 4 * 13 && sum <= 4 * 17);
}

/* The straightforward per-pixel form np_gradient replaced; its output must not change. */
static void ref_gradient(uint16_t *px, int w, int h, uint32_t top, uint32_t bottom, int y0, int y1) {
	static const uint8_t bayer[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};
	static const int shifts[3] = {16, 8, 0};
	static const int maxv[3] = {31, 63, 31};
	int64_t span = y1 - y0 > 0 ? y1 - y0 : 1;
	for (int y = 0; y < h; y++) {
		int64_t d = y <= y0 ? 0 : y >= y1 ? span : y - y0;
		for (int x = 0; x < w; x++) {
			int thr = bayer[y & 3][x & 3];
			uint32_t out[3];
			for (int c = 0; c < 3; c++) {
				int64_t a = (top >> shifts[c]) & 0xff, b = (bottom >> shifts[c]) & 0xff;
				int64_t v = (a * (span - d) + b * d) * maxv[c] * 32;
				int64_t step = 255 * span * 32;
				int64_t q = (v + step * (2 * thr + 1) / 32) / step;
				out[c] = (uint32_t)(q > maxv[c] ? maxv[c] : q);
			}
			px[y * w + x] = (uint16_t)(out[0] << 11 | out[1] << 5 | out[2]);
		}
	}
}

static void test_np_gradient_matches_reference(void) {
	static const struct { int w, h, y0, y1; uint32_t top, bottom; } cases[] = {
		{480, 530, 25, 530, 0x720000, 0x000000}, /* the Now Playing call */
		{7, 13, 2, 11, 0x123456, 0xfedcba},  /* a width not a multiple of 4 */
		{5, 9, 4, 4, 0xffffff, 0x000000},     /* an empty span */
		{3, 6, 0, 6, 0x00ff00, 0x0000ff},
	};
	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
		size_t n = (size_t)cases[i].w * (size_t)cases[i].h;
		uint16_t *a = malloc(n * sizeof *a), *r = malloc(n * sizeof *r);
		CHECK(a && r);
		if (!a || !r) {
			free(a);
			free(r);
			return;
		}
		np_gradient(a, cases[i].w, cases[i].h, cases[i].top, cases[i].bottom, cases[i].y0, cases[i].y1);
		ref_gradient(r, cases[i].w, cases[i].h, cases[i].top, cases[i].bottom, cases[i].y0, cases[i].y1);
		CHECK(memcmp(a, r, n * sizeof *a) == 0);
		free(a);
		free(r);
	}
}

static void test_cp_slider(void) {
	/* volume: 0..100 over 448 px, 40 px at the least */
	CHECK(cp_fill_w(0, 0, 100, CP_TRACK_W, CP_FILL_MIN) == 0);
	CHECK(cp_fill_w(1, 0, 100, CP_TRACK_W, CP_FILL_MIN) == 44);
	CHECK(cp_fill_w(15, 0, 100, CP_TRACK_W, CP_FILL_MIN) == 101);
	CHECK(cp_fill_w(100, 0, 100, CP_TRACK_W, CP_FILL_MIN) == 448);
	CHECK(cp_fill_w(-3, 0, 100, CP_TRACK_W, CP_FILL_MIN) == 0);
	CHECK(cp_fill_w(120, 0, 100, CP_TRACK_W, CP_FILL_MIN) == 448);
	CHECK(cp_drag_value(15, 0, 0, 100, CP_TRACK_W, CP_FILL_MIN) == 15);
	CHECK(cp_drag_value(15, 2, 0, 100, CP_TRACK_W, CP_FILL_MIN) == 15);
	CHECK(cp_drag_value(15, 3, 0, 100, CP_TRACK_W, CP_FILL_MIN) == 16);
	CHECK(cp_drag_value(15, 41, 0, 100, CP_TRACK_W, CP_FILL_MIN) == 25);
	CHECK(cp_drag_value(15, -41, 0, 100, CP_TRACK_W, CP_FILL_MIN) == 5);
	CHECK(cp_drag_value(15, -1000, 0, 100, CP_TRACK_W, CP_FILL_MIN) == 0);
	CHECK(cp_drag_value(95, 100, 0, 100, CP_TRACK_W, CP_FILL_MIN) == 100);
	/* brightness: 5..100 */
	CHECK(cp_fill_w(5, 5, 100, CP_TRACK_W, CP_FILL_MIN) == 0);
	CHECK(cp_fill_w(6, 5, 100, CP_TRACK_W, CP_FILL_MIN) == 44);
	CHECK(cp_drag_value(50, 43, 5, 100, CP_TRACK_W, CP_FILL_MIN) == 60);
	/* the fill under the finger moves with it, between the value's steps */
	CHECK(cp_drag_fill_w(15, 0, 0, 100, CP_TRACK_W, CP_FILL_MIN) == cp_fill_w(15, 0, 100, CP_TRACK_W, CP_FILL_MIN));
	CHECK(cp_drag_fill_w(15, 2, 0, 100, CP_TRACK_W, CP_FILL_MIN) == cp_fill_w(15, 0, 100, CP_TRACK_W, CP_FILL_MIN) + 2);
	CHECK(cp_drag_fill_w(15, 1000, 0, 100, CP_TRACK_W, CP_FILL_MIN) == CP_TRACK_W);
	CHECK(cp_drag_fill_w(1, -1, 0, 100, CP_TRACK_W, CP_FILL_MIN) == 43);     /* the value still 1 */
	CHECK(cp_drag_fill_w(1, -3, 0, 100, CP_TRACK_W, CP_FILL_MIN) == 0);      /* down to lo: no fill */
	CHECK(cp_drag_fill_w(0, -5, 0, 100, CP_TRACK_W, 0) == 0);                /* the line: no narrowest */
	CHECK(cp_drag_fill_w(0, 3, 0, 100, CP_TRACK_W, 0) == 3);
}

/* The log slider and the growing step. */
/* A value sheet's typed entry: the number read in the value's units, and the value as it would be typed. */
static void test_sheet_typed(void) {
	int v = 0;
	CHECK(sheet_typed_value("5.5", 2, -24, 24, &v) == SHEET_TYPED_OK && v == 11);
	CHECK(sheet_typed_value("5.3", 2, -24, 24, &v) == SHEET_TYPED_OK && v == 11); /* to the half dB */
	CHECK(sheet_typed_value("-12", 2, -24, 24, &v) == SHEET_TYPED_OK && v == -24);
	CHECK(sheet_typed_value("12.3", 2, -24, 24, &v) == SHEET_TYPED_RANGE);
	CHECK(sheet_typed_value(" 0.707 ", 100, 10, 1000, &v) == SHEET_TYPED_OK && v == 71);
	CHECK(sheet_typed_value(".5", 100, 10, 1000, &v) == SHEET_TYPED_OK && v == 50);
	CHECK(sheet_typed_value("+1000", 1, 20, 20000, &v) == SHEET_TYPED_OK && v == 1000);
	CHECK(sheet_typed_value("19.6", 1, 20, 20000, &v) == SHEET_TYPED_OK && v == 20);
	CHECK(sheet_typed_value("-0.25", 10, -120, 120, &v) == SHEET_TYPED_OK && v == -3); /* half away from zero */
	CHECK(sheet_typed_value("99999999999999", 1, 20, 20000, &v) == SHEET_TYPED_RANGE);
	CHECK(sheet_typed_value("19", 1, 20, 20000, &v) == SHEET_TYPED_RANGE);
	v = 7;
	CHECK(sheet_typed_value("", 1, 20, 20000, &v) == SHEET_TYPED_BAD && v == 7);
	CHECK(sheet_typed_value("-", 1, -5, 5, &v) == SHEET_TYPED_BAD);
	CHECK(sheet_typed_value(".", 1, -5, 5, &v) == SHEET_TYPED_BAD);
	CHECK(sheet_typed_value("1.2.3", 10, -120, 120, &v) == SHEET_TYPED_BAD);
	CHECK(sheet_typed_value("1-", 10, -120, 120, &v) == SHEET_TYPED_BAD);
	CHECK(sheet_typed_value(NULL, 10, -120, 120, &v) == SHEET_TYPED_BAD);
	char t[16];
	sheet_typed_text(11, 2, t, sizeof t);
	CHECK(strcmp(t, "5.5") == 0);
	sheet_typed_text(-24, 2, t, sizeof t);
	CHECK(strcmp(t, "-12") == 0);
	sheet_typed_text(70, 100, t, sizeof t);
	CHECK(strcmp(t, "0.7") == 0);
	sheet_typed_text(-3, 10, t, sizeof t);
	CHECK(strcmp(t, "-0.3") == 0);
	sheet_typed_text(12500, 1, t, sizeof t);
	CHECK(strcmp(t, "12500") == 0);
	sheet_typed_text(0, 10, t, sizeof t);
	CHECK(strcmp(t, "0") == 0);
}

/* The drop-down with widgets: CP_WIDGET_SPACE under the tiles' labels (not the 30 there is without), then a row of
 * CP_WIDGET_ROW_H a widget, while it stays at most CP_DROP_MAX. */
static void test_cp_drop_fit(void) {
	int32_t h;
	CHECK(CP_WIDGET_SPACE == 16 && CP_WIDGET_ROW_H == 122 && CP_DROP_MAX == 716);
	CHECK(cp_drop_fit(1, false, 2, &h) == 2 && h == 610);
	CHECK(cp_drop_fit(1, false, 1, &h) == 1 && h == 488);
	CHECK(cp_drop_fit(1, false, 3, &h) == 2 && h == 610); /* a third: 732 */
	CHECK(cp_drop_fit(2, false, 2, &h) == 1 && h == 618);
	CHECK(cp_drop_fit(3, false, 2, &h) == 0 && h == 640);
	CHECK(cp_drop_fit(1, true, 3, &h) == 2 && h == 618);
	CHECK(cp_drop_fit(2, true, 1, &h) == 1 && h == 626);
	CHECK(cp_drop_fit(3, true, 1, &h) == 0 && h == 648);
	CHECK(cp_drop_fit(2, false, 0, &h) == 0 && h == 510);
}

/* cpanel.bg: the mini player's three, in its order; unset or damaged is the blur. */
static void test_cp_bg(void) {
	CHECK(cp_bg_parse(NULL) == CP_BG_BLUR && cp_bg_parse("") == CP_BG_BLUR && cp_bg_parse("x") == CP_BG_BLUR);
	CHECK(cp_bg_parse("blur") == CP_BG_BLUR);
	CHECK(cp_bg_parse("colour") == CP_BG_COLOUR);
	CHECK(cp_bg_parse("plain") == CP_BG_PLAIN);
	for (int t = 0; t < CP_BG_COUNT; t++) CHECK(cp_bg_parse(cp_bg_name((cp_bg_t)t)) == (cp_bg_t)t);
}

/* The widgets between the tiles' labels (from) and the bottom hairline (to): each a cell from its hairline to the
 * next, its caption and content (CP_WIDGET_BLOCK) centred with the same pad over and under, at least CP_WIDGET_PAD;
 * as many as fit; the space over the first hairline as the pad, the odd pixels to it. y: each one's hairline. */
static void test_cp_widgets_spread(void) {
	int32_t y[4], cell;
	CHECK(CP_WIDGET_BLOCK == 96 && CP_WIDGET_PAD == 13 && CP_WIDGET_ROW_H == 122);
	CHECK(cp_widgets_spread(2, 300, 692, y, &cell) == 2);
	CHECK(cell == 176 && y[0] == 340 && y[1] == 516); /* pad 40: over the first, and in each cell */
	CHECK(cp_widgets_spread(3, 300, 692, y, &cell) == 3);
	CHECK(cell == 124 && y[0] == 320 && y[1] == 444 && y[2] == 568); /* pad 14, 6 px over: 20 */
	CHECK(cp_widgets_spread(4, 300, 692, y, &cell) == 3);    /* a fourth would leave a pad of 0 */
	CHECK(cp_widgets_spread(2, 0, 260, y, &cell) == 2);      /* the drop-down's: CP_WIDGET_ROW_H cells */
	CHECK(cell == 122 && y[0] == 16 && y[1] == 138);
	CHECK(cp_widgets_spread(1, 0, 138, y, &cell) == 1 && cell == 124 && y[0] == 14);
	CHECK(cp_widgets_spread(1, 0, 135, y, &cell) == 1 && cell == 122 && y[0] == 13);
	CHECK(cp_widgets_spread(1, 0, 134, y, &cell) == 0);
	CHECK(cp_widgets_spread(0, 300, 692, y, &cell) == 0);
	CHECK(cp_widgets_spread(2, 600, 500, y, &cell) == 0);    /* no room at all */
}

static void test_cp_log_slider(void) {
	CHECK(cp_value_at_log(0, 20, 20000, CP_TRACK_W, CP_FILL_MIN) == 20);
	CHECK(cp_value_at_log(CP_TRACK_W, 20, 20000, CP_TRACK_W, CP_FILL_MIN) == 20000);
	int m = cp_value_at_log(CP_TRACK_W / 2, 20, 20000, CP_TRACK_W, CP_FILL_MIN);
	CHECK(m >= 630 && m <= 634);
	m = cp_value_at_log(CP_TRACK_W / 2, 10, 1000, CP_TRACK_W, CP_FILL_MIN);
	CHECK(m >= 99 && m <= 101);
	int worst = 0;
	for (int32_t x = CP_FILL_MIN / 2; x <= CP_TRACK_W - CP_FILL_MIN / 2; x++) {
		int d = cp_pos_log(cp_value_at_log(x, 20, 20000, CP_TRACK_W, CP_FILL_MIN), 20, 20000, CP_TRACK_W, CP_FILL_MIN) - x;
		if (d < 0) d = -d;
		if (d > worst) worst = d;
	}
	CHECK(worst <= 1);
	CHECK(cp_fill_w_log(20, 20, 20000, CP_TRACK_W, CP_FILL_MIN) == 0);
	int32_t fw = cp_fill_w_log(632, 20, 20000, CP_TRACK_W, CP_FILL_MIN); /* the first paint at the middle */
	CHECK(fw >= CP_TRACK_W / 2 - 3 && fw <= CP_TRACK_W / 2 + CP_FILL_MIN / 2 + 3);
	CHECK(cp_fill_w_log(20000, 20, 20000, CP_TRACK_W, CP_FILL_MIN) == CP_TRACK_W);
	CHECK(cp_value_at_log(200, 0, 100, CP_TRACK_W, CP_FILL_MIN) == cp_value_at(200, 0, 100, CP_TRACK_W, CP_FILL_MIN));
	CHECK(sheet_grow_step(0, 20, 20000) == 1);
	CHECK(sheet_grow_step(1999, 20, 20000) == 1);
	CHECK(sheet_grow_step(2000, 20, 20000) == 10);
	CHECK(sheet_grow_step(4000, 20, 20000) == 100);
	CHECK(sheet_grow_step(6000, 20, 20000) == 1000);
	CHECK(sheet_grow_step(6000, 10, 1000) == 99);
}

/* The Sound sheet's slider: the value under the finger, and the fill from zero (lo, or a centre). */
static void test_cp_value_slider(void) {
	int32_t x, w;
	CHECK(cp_value_at(0, 1, 100, CP_TRACK_W, CP_FILL_MIN) == 1);
	CHECK(cp_value_at(20, 1, 100, CP_TRACK_W, CP_FILL_MIN) == 1);
	CHECK(cp_value_at(224, 1, 100, CP_TRACK_W, CP_FILL_MIN) == 51);
	CHECK(cp_value_at(448, 1, 100, CP_TRACK_W, CP_FILL_MIN) == 100);
	CHECK(cp_value_at(224, -20, 20, CP_TRACK_W, CP_FILL_MIN) == 0);
	CHECK(cp_value_at(245, -20, 20, CP_TRACK_W, CP_FILL_MIN) == 2);
	CHECK(cp_value_at(-50, -20, 20, CP_TRACK_W, CP_FILL_MIN) == -20);
	cp_span(50, 1, 1, 100, CP_TRACK_W, CP_FILL_MIN, &x, &w); /* from lo: as cp_fill_w */
	CHECK(x == 0 && w == cp_fill_w(50, 1, 100, CP_TRACK_W, CP_FILL_MIN));
	cp_span(1, 1, 1, 100, CP_TRACK_W, CP_FILL_MIN, &x, &w);
	CHECK(w == 0);
	cp_span(0, 0, -20, 20, CP_TRACK_W, CP_FILL_MIN, &x, &w);
	CHECK(w == 0);
	cp_span(2, 0, -20, 20, CP_TRACK_W, CP_FILL_MIN, &x, &w);
	CHECK(x == 224 && w == 40);
	cp_span(20, 0, -20, 20, CP_TRACK_W, CP_FILL_MIN, &x, &w);
	CHECK(x == 224 && w == 224);
	cp_span(-20, 0, -20, 20, CP_TRACK_W, CP_FILL_MIN, &x, &w);
	CHECK(x == 0 && w == 224);
	cp_span(-1, 0, -20, 20, CP_TRACK_W, CP_FILL_MIN, &x, &w); /* at least min_w, ending at the centre */
	CHECK(x == 184 && w == 40);
}

/* The Info rows as one string: "[HEADING]" for a heading, "Label=value" for a pair, joined by "|". */
static const char *info_joined(const np_info_row_t *rows, size_t n) {
	static char b[2048];
	size_t at = 0;
	b[0] = '\0';
	for (size_t i = 0; i < n && at < sizeof b; i++) {
		int w = rows[i].label[0] ? snprintf(b + at, sizeof b - at, "%s%s=%s", i ? "|" : "", rows[i].label, rows[i].value)
		                         : snprintf(b + at, sizeof b - at, "%s[%s]", i ? "|" : "", rows[i].value);
		if (w > 0) at += (size_t)w;
	}
	return b;
}

static void test_np_drag_map(void) {
	static const size_t a[5] = {0, 2, 3, 1, 4}, b[5] = {3, 0, 1, 2, 4};
	for (size_t i = 0; i < 5; i++) {
		CHECK(np_drag_map(i, 1, 3) == a[i]);
		CHECK(np_drag_map(i, 3, 0) == b[i]);
		CHECK(np_drag_map(i, 2, 2) == i);
	}
}

/* Every drag among the rows (the queue without the playing track) puts the track at the row it was dropped at. */
static void test_np_queue_rows(void) {
	enum { N = 6 };
	for (size_t cur = 0; cur <= N; cur++) {
		size_t at = cur == N ? SIZE_MAX : cur, rows = cur == N ? N : N - 1;
		for (size_t from = 0; from < rows; from++)
			for (size_t to = 0; to < rows; to++) {
				if (from == to) continue;
				playqueue_t q;
				pq_init(&q, N, cur == N ? 0 : cur);
				size_t track = q.order[np_queue_pos(from, at)], playing = pq_current(&q);
				CHECK(pq_move(&q, np_queue_pos(from, at), np_queue_drop(from, to, at)));
				size_t now = cur == N ? SIZE_MAX : q.pos;
				CHECK(cur == N || pq_current(&q) == playing);
				CHECK(q.order[np_queue_pos(to, now)] == track);
				pq_free(&q);
			}
	}
	/* Dropped between the last played and the first to come, it is to come. */
	CHECK(np_queue_drop(4, 2, 2) == 3 && np_queue_drop(0, 1, 2) == 2);
}

static void test_np_drop_slot_and_autoscroll(void) {
	CHECK(np_drop_slot(-5, 100, 6) == 0);
	CHECK(np_drop_slot(250, 100, 6) == 2);
	CHECK(np_drop_slot(9999, 100, 6) == 5);
	CHECK(np_autoscroll(400, 80, 704) == 0);
	CHECK(np_autoscroll(80, 80, 704) == -24);
	CHECK(np_autoscroll(704, 80, 704) == 24);
	CHECK(np_autoscroll(120, 80, 704) == -12);
}

static void test_np_skip_to(void) {
	CHECK(np_skip_to(0, 0, REPEAT_ALL, 1, false) == SIZE_MAX);
	CHECK(np_skip_to(0, 3, REPEAT_OFF, -1, false) == SIZE_MAX);
	CHECK(np_skip_to(2, 3, REPEAT_OFF, 1, false) == SIZE_MAX);
	CHECK(np_skip_to(1, 3, REPEAT_ONE, 1, false) == 2);
	CHECK(np_skip_to(1, 3, REPEAT_ONE, -1, false) == 0);
	CHECK(np_skip_to(0, 3, REPEAT_ALL, -1, false) == 2);
	CHECK(np_skip_to(2, 3, REPEAT_ALL, 1, false) == 0);
	CHECK(np_skip_to(0, 3, REPEAT_OFF, -1, true) == 2);
	CHECK(np_skip_to(0, 1, REPEAT_OFF, 1, true) == SIZE_MAX);
}

static void test_np_up_next(void) {
	CHECK(np_queue_remaining(0, 5) == 4);
	CHECK(np_queue_remaining(3, 5) == 1);
	CHECK(np_queue_remaining(4, 5) == 0);
	CHECK(np_queue_remaining(0, 1) == 0);
	CHECK(np_queue_remaining(SIZE_MAX, 5) == 5);
	CHECK(np_queue_remaining(SIZE_MAX, 0) == 0);

	CHECK(strcmp(np_queue_last_text(REPEAT_OFF, false), "Last track") == 0);
	CHECK(strcmp(np_queue_last_text(REPEAT_ALL, false), "Repeats from the start") == 0);
	CHECK(strcmp(np_queue_last_text(REPEAT_ONE, false), "Repeating this track") == 0);
	CHECK(strcmp(np_queue_last_text(REPEAT_ONE, true), "Last station") == 0);

	CHECK(np_up_next(2, 5, REPEAT_OFF) == 3);
	CHECK(np_up_next(2, 5, REPEAT_ALL) == 3);
	CHECK(np_up_next(2, 5, REPEAT_ONE) == 2);
	CHECK(np_up_next(4, 5, REPEAT_OFF) == SIZE_MAX);
	CHECK(np_up_next(4, 5, REPEAT_ALL) == 0);
	CHECK(np_up_next(4, 5, REPEAT_ONE) == 4);
	CHECK(np_up_next(0, 0, REPEAT_ALL) == SIZE_MAX);
	CHECK(np_up_next(5, 5, REPEAT_OFF) == SIZE_MAX);
	CHECK(np_up_next(0, 1, REPEAT_ALL) == 0);
}

static void test_np_title_scroll(void) {
	/* 120 px past its line: 2 s still at the start, 2 s to scroll, 2 s still at the end */
	CHECK(np_title_round_ms(120) == 2 * NP_TITLE_WAIT_MS + 120 * 1000 / NP_TITLE_SPEED);
	CHECK(np_title_x(0, 120) == 0);
	CHECK(np_title_x(NP_TITLE_WAIT_MS - 1, 120) == 0);
	int32_t scroll = 120 * 1000 / NP_TITLE_SPEED;
	CHECK(np_title_x(NP_TITLE_WAIT_MS + scroll / 2, 120) == -60);
	CHECK(np_title_x(NP_TITLE_WAIT_MS + scroll, 120) == -120);
	CHECK(np_title_x((int32_t)np_title_round_ms(120), 120) == -120); /* still at its end; the next round is at 0 */
	int32_t last = 1; /* only ever leftwards within a round */
	for (int32_t t = 0; t <= (int32_t)np_title_round_ms(120); t += 7) {
		int32_t x = np_title_x(t, 120);
		CHECK(x <= last || last == 1);
		CHECK(x <= 0 && x >= -120);
		last = x;
	}
	CHECK(np_title_x(5000, 0) == 0); /* a title that fits never moves */
}

static void test_hilite_find(void) {
	size_t st = 99, n = 99;
	CHECK(hilite_find("Fuße", "se", &st, &n) && st == 2 && n == 3);
	CHECK(hilite_find("Æon", "eon", &st, &n) && st == 0 && n == 4);
	CHECK(hilite_find("Kai Moreno", "mor", &st, &n) && st == 4 && n == 3);
	CHECK(hilite_find("Caf\xc3\xa9 del Mar", "cafe", &st, &n) && st == 0 && n == 5); /* the e acute is 2 bytes */
	CHECK(hilite_find("Caf\xc3\xa9 del Mar", "caf\xc3\xa9", &st, &n) && st == 0 && n == 5);
	CHECK(hilite_find("Fu\xc3\x9f" "e", "ss", &st, &n) && st == 2 && n == 2); /* one character folds to two bytes */
	CHECK(hilite_find("Fu\xc3\x9f" "e", "s", &st, &n) && st == 2 && n == 2); /* a match that ends inside the folded character */
	CHECK(hilite_find("a\xc3\xa9" "b", "eb", &st, &n) && st == 1 && n == 3); /* a match across characters */
	CHECK(hilite_find("Kai Moreno", "  MOR ", &st, &n) && st == 4 && n == 3); /* case and spaces around the query */
	CHECK(hilite_find("Kai Moreno", "i m", &st, &n) && st == 2 && n == 3); /* a space inside it counts */
	CHECK(hilite_find("\xe6\x97\xa5\xe6\x9c\xac" "x", "x", &st, &n) && st == 6 && n == 1); /* other scripts are copied whole */
	CHECK(!hilite_find("ABC", "", &st, &n));
	CHECK(!hilite_find("ABC", "  ", &st, &n));
	CHECK(!hilite_find("Track #1", "track", &st, &n)); /* '#' would be read as a colour command */
	CHECK(!hilite_find("Alpha", "zz", &st, &n));
	CHECK(!hilite_find("Alpha", "alphas", &st, &n));
	CHECK(!hilite_find("", "a", &st, &n));
	CHECK(!hilite_find(NULL, "a", &st, &n));
	CHECK(!hilite_find("Alpha", NULL, &st, &n));
}

static void test_hilite_markup(void) {
	char out[64];
	hilite_markup(out, sizeof out, "Kai Moreno", 4, 3, 0x9C86FF);
	CHECK(strcmp(out, "Kai #9C86FF Mor#eno") == 0);
	hilite_markup(out, sizeof out, "Moreno", 0, 6, 0x00ff0a);
	CHECK(strcmp(out, "#00FF0A Moreno#") == 0);
	/* Cut to fit: 7 bytes and the NUL. */
	memset(out, 'x', sizeof out);
	hilite_markup(out, 8, "Kai Moreno", 4, 3, 0x9C86FF);
	CHECK(strcmp(out, "Kai #9C") == 0);
	/* Never inside a UTF-8 sequence: the text is four 2-byte characters, then a match of nothing. */
	hilite_markup(out, 7, "\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9", 8, 0, 0x9C86FF);
	CHECK(strcmp(out, "\xc3\xa9\xc3\xa9\xc3\xa9") == 0); /* 6 bytes fit, so three characters */
	hilite_markup(out, 6, "\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9", 8, 0, 0x9C86FF);
	CHECK(strcmp(out, "\xc3\xa9\xc3\xa9") == 0); /* 5 bytes: the third character would end at 6 */
	hilite_markup(out, 9, "Kai\xc3\xa9" "b", 5, 1, 0x9C86FF);
	CHECK(strcmp(out, "Kai\xc3\xa9#9C") == 0);
	hilite_markup(out, 1, "abc", 0, 1, 0x112233);
	CHECK(out[0] == '\0');
	/* A range past the end is clamped. */
	hilite_markup(out, sizeof out, "abc", 2, 9, 0x112233);
	CHECK(strcmp(out, "ab#112233 c#") == 0);
}

static void test_origin_is(void) {
	CHECK(origin_is("album 42 ", SCR_ALBUM, 42, NULL));
	CHECK(!origin_is("album 42 ", SCR_ALBUM, 4, NULL) && !origin_is("album 42 ", SCR_ARTIST, 42, NULL));
	CHECK(origin_is("artist 5 Low Roar\x1fg", SCR_ARTIST, 5, NULL)); /* whichever view it was in */
	CHECK(!origin_is("", SCR_PLAYLIST, 0, NULL) && origin_is("playlist 0 ", SCR_PLAYLIST, 0, NULL));
	/* A service's list is known by its key, in either copy of the page. */
	const char *sp = "sp_list 0 album:ab\x1f" "0123\x1f" "Title";
	CHECK(origin_is(sp, SCR_SP_LIST, 0, "album:ab") && origin_is(sp, SCR_SP_LIST2, 0, "album:ab"));
	CHECK(!origin_is(sp, SCR_SP_LIST, 0, "album:a") && !origin_is(sp, SCR_SP_LIST, 0, "album:abc") && !origin_is(sp, SCR_SP_LIST, 0, ""));
}

static void test_origin_parse(void) {
	screen_id_t id;
	intptr_t arg;
	const char *state;
	CHECK(origin_parse("album 42 ", &id, &arg, &state));
	CHECK(id == SCR_ALBUM && arg == 42 && strcmp(state, "") == 0);
	CHECK(origin_parse("folders 3 /data/mnt/sd_0/Music", &id, &arg, &state));
	CHECK(id == SCR_FOLDERS && arg == 3 && strcmp(state, "/data/mnt/sd_0/Music") == 0);
	CHECK(origin_parse("search 0 10abc def", &id, &arg, &state));
	CHECK(id == SCR_SEARCH && arg == 0 && strcmp(state, "10abc def") == 0);
	CHECK(origin_parse("sp_search 1 00abc\x1f" "abc", &id, &arg, &state));
	CHECK(id == SCR_SP_SEARCH && arg == 1 && strcmp(state, "00abc\x1f" "abc") == 0);
	CHECK(!origin_parse("", &id, &arg, &state));
	CHECK(!origin_parse("nope 1 x", &id, &arg, &state));
	CHECK(!origin_parse("album", &id, &arg, &state));
}

static void test_pagebg_parse(void) {
	CHECK(pagebg_bg_parse(NULL) == NP_BG_GRADIENT);
	CHECK(pagebg_bg_parse("nonsense") == NP_BG_GRADIENT);
	for (int t = 0; t < NP_BG_COUNT; t++) CHECK(pagebg_bg_parse(np_bg_name((np_bg_t)t)) == (np_bg_t)t);
	CHECK(pagebg_reach_parse(NULL) == PAGEBG_REACH_HEADER);
	CHECK(pagebg_reach_parse("x") == PAGEBG_REACH_HEADER);
	CHECK(pagebg_reach_parse("page") == PAGEBG_REACH_PAGE);
	for (int r = 0; r < PAGEBG_REACH_COUNT; r++) CHECK(pagebg_reach_parse(pagebg_reach_name((pagebg_reach_t)r)) == (pagebg_reach_t)r);
	CHECK(strcmp(pagebg_reach_label(PAGEBG_REACH_PAGE), "Whole page") == 0);
	CHECK(strcmp(pagebg_reach_label(PAGEBG_REACH_HEADER), "Header") == 0);
}

static int pagebg_sum(const uint16_t *row) {
	return ((row[0] >> 11) & 31) + ((row[0] >> 5) & 63) + (row[0] & 31);
}

static void test_pagebg_paint(void) {
	static uint16_t buf[PAGEBG_W * PAGEBG_H], dark[PAGEBG_W * PAGEBG_H];
	static uint16_t thumb[160 * 160];
	for (int i = 0; i < 160 * 160; i++) thumb[i] = 0x07E0;
	for (int i = 0; i < PAGEBG_W * PAGEBG_H; i++) buf[i] = 0x1234;
	CHECK(!pagebg_paint(buf, NP_BG_PLAIN, PAGEBG_REACH_PAGE, 418, thumb, 0x3E537D, 0, APPEARANCE_DARK));
	bool same = true;
	for (int i = 0; i < PAGEBG_W * PAGEBG_H; i++) same = same && buf[i] == 0x1234;
	CHECK(same);
	for (int t = 0; t < NP_BG_COUNT; t++) {
		if (t == NP_BG_PLAIN) continue;
		CHECK(pagebg_paint(buf, (np_bg_t)t, PAGEBG_REACH_HEADER, 418, thumb, 0x3E537D, 0, APPEARANCE_DARK));
		bool black = true;
		for (int i = 418 * PAGEBG_W; i < PAGEBG_W * PAGEBG_H; i++) black = black && buf[i] == 0;
		CHECK(black);
	}
	/* Cover colour: one colour, the tint, all the way down the whole page; the header's solid until a short blend. */
	uint32_t tint = np_page_tint(0x3E537D, APPEARANCE_DARK);
	CHECK(pagebg_paint(buf, NP_BG_COLOUR, PAGEBG_REACH_PAGE, 418, NULL, 0x3E537D, 0, APPEARANCE_DARK));
	CHECK(memcmp(buf + 799 * PAGEBG_W, buf + 3 * PAGEBG_W, 2 * PAGEBG_W) == 0);
	CHECK(memcmp(buf + 300 * PAGEBG_W, buf, 2 * PAGEBG_W) == 0);
	CHECK(pagebg_paint(dark, NP_BG_COLOUR, PAGEBG_REACH_HEADER, 418, NULL, 0x3E537D, 0, APPEARANCE_DARK));
	/* The header's: the tint itself to the row before fade_y (row 417, at the dither's phase of row 1), then the page
	 * colour (black) from it: a sharp edge, no blend. */
	CHECK(memcmp(dark + 417 * PAGEBG_W, buf + 1 * PAGEBG_W, 2 * PAGEBG_W) == 0);
	bool after = true;
	for (int i = 418 * PAGEBG_W; i < 419 * PAGEBG_W; i++) after = after && dark[i] == 0;
	CHECK(after);
	/* Gradient: the full tint at the top (not the colour look's mix of it), down to the page colour, at 560 on the
	 * whole page and at the fade row on the header. */
	CHECK(pagebg_paint(dark, NP_BG_GRADIENT, PAGEBG_REACH_PAGE, 418, NULL, 0x3E537D, 0, APPEARANCE_DARK));
	uint32_t mean, top;
	double max;
	pagebg_measure(buf, 0, 4, &tint, &max);
	pagebg_measure(dark, 0, 4, &top, &max);
	for (int k = 0; k < 24; k += 8) CHECK(abs((int)(top >> k & 255) - (int)(tint >> k & 255)) <= 8);
	CHECK(pagebg_sum(dark + 300 * PAGEBG_W) < pagebg_sum(dark) && pagebg_sum(dark + 500 * PAGEBG_W) < pagebg_sum(dark + 300 * PAGEBG_W));
	pagebg_measure(dark, PAGEBG_GRAD_END, PAGEBG_H, &mean, &max);
	CHECK(mean == 0);
	CHECK(pagebg_paint(dark, NP_BG_GRADIENT, PAGEBG_REACH_HEADER, 418, NULL, 0x3E537D, 0, APPEARANCE_DARK));
	pagebg_measure(dark, 418, PAGEBG_H, &mean, &max);
	CHECK(mean == 0 && pagebg_sum(dark + 400 * PAGEBG_W) < pagebg_sum(dark + 200 * PAGEBG_W));
	CHECK(pagebg_paint(buf, NP_BG_BLUR, PAGEBG_REACH_PAGE, 418, NULL, 0x3E537D, 0, APPEARANCE_DARK));
	CHECK(!pagebg_paint(buf, NP_BG_BLUR, PAGEBG_REACH_PAGE, 418, NULL, 0, 0, APPEARANCE_DARK));
	CHECK(pagebg_paint(dark, NP_BG_BLUR, PAGEBG_REACH_PAGE, 418, thumb, 0x3E537D, 0, APPEARANCE_DARK));
	CHECK(pagebg_paint(buf, NP_BG_BLUR, PAGEBG_REACH_PAGE, 418, thumb, 0x3E537D, 0xFFFFFF, APPEARANCE_LIGHT));
	CHECK(pagebg_sum(buf + 100 * PAGEBG_W) > pagebg_sum(dark + 100 * PAGEBG_W));
}

/* The doubles pagebg's mean and brightest were measured with before pagebg_measure (every pixel's luminance from
 * double tables): the reference the integer one must match. */
static void pagebg_measure_double(const uint16_t *px, int y0, int y1, uint32_t *mean, double *max_lum) {
	static double t5[32], t6[64];
	for (int v = 0; v < 64; v++) {
		double c = v / 63.0;
		t6[v] = c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4);
		if (v < 32) {
			c = v / 31.0;
			t5[v] = c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4);
		}
	}
	uint64_t r = 0, g = 0, b = 0, n = 0;
	double max = 0;
	for (int y = y0; y < y1; y++)
		for (int x = 0; x < PAGEBG_W; x++) {
			uint16_t p = px[(size_t)y * PAGEBG_W + x];
			uint32_t pr = p >> 11, pg = (p >> 5) & 63, pb = p & 31;
			r += pr << 3 | pr >> 2;
			g += pg << 2 | pg >> 4;
			b += pb << 3 | pb >> 2;
			n++;
			double l = 0.2126 * t5[pr] + 0.7152 * t6[pg] + 0.0722 * t5[pb];
			if (l > max) max = l;
		}
	*mean = n ? (uint32_t)((r / n) << 16 | (g / n) << 8 | (b / n)) : 0;
	*max_lum = max;
}

/* pagebg_measure (integers) gives the same mean as the doubles did, and the same brightest within 1e-6 (its tables
 * are rounded to 2^-24), on a few frames: a blurred cover, a gradient, noise, flat white and flat black, over the
 * whole page's rows and the header's. */
static void test_pagebg_measure(void) {
	static uint16_t buf[PAGEBG_W * PAGEBG_H], thumb[160 * 160];
	for (int y = 0; y < 160; y++)
		for (int x = 0; x < 160; x++)
			thumb[y * 160 + x] = (uint16_t)((x / 5) << 11 | (y * 63 / 159) << 5 | ((x + y) / 10 & 31));
	uint32_t seed = 12345;
	for (int frame = 0; frame < 5; frame++) {
		if (frame == 0) CHECK(pagebg_paint(buf, NP_BG_BLUR, PAGEBG_REACH_PAGE, 418, thumb, 0x3E537D, 0, APPEARANCE_DARK));
		if (frame == 1)
			CHECK(pagebg_paint(buf, NP_BG_GRADIENT, PAGEBG_REACH_PAGE, 418, NULL, 0xC02818, 0xFFFFFF, APPEARANCE_LIGHT));
		for (int i = 0; frame >= 2 && i < PAGEBG_W * PAGEBG_H; i++) {
			seed = seed * 1103515245u + 12345u;
			buf[i] = frame == 2 ? (uint16_t)(seed >> 16) : frame == 3 ? 0xFFFF : 0;
		}
		for (int y1 = 418; y1 <= PAGEBG_H; y1 += PAGEBG_H - 418) {
			uint32_t mean, want_mean;
			double max, want_max;
			pagebg_measure(buf, 50, y1, &mean, &max);
			pagebg_measure_double(buf, 50, y1, &want_mean, &want_max);
			CHECK(mean == want_mean);
			CHECK(fabs(max - want_max) < 1e-6);
			if (frame == 3) CHECK(fabs(max - 1.0) < 1e-6 && mean == 0xFFFFFF);
			if (frame == 4) CHECK(max == 0 && mean == 0);
		}
	}
	uint32_t mean = 1;
	double max = 1;
	pagebg_measure(buf, 50, 50, &mean, &max); /* no rows */
	CHECK(mean == 0 && max == 0);
}

/* Of rows y0..y1 of a page, the mean of each channel's level over each 4-row block (the dither's period, so its
 * pattern averages out): blocks of channel k at out[k][i]. */
static int pagebg_blocks(const uint16_t *buf, int y0, int y1, double out[3][PAGEBG_H / 4]) {
	int n = 0;
	for (int y = y0; y + 4 <= y1; y += 4, n++)
		for (int k = 0; k < 3; k++) {
			uint32_t sum = 0;
			for (int r = y; r < y + 4; r++)
				for (int x = 0; x < PAGEBG_W; x++) {
					uint16_t p = buf[(size_t)r * PAGEBG_W + x];
					sum += k == 0 ? p >> 11 : k == 1 ? (p >> 5) & 63 : p & 31;
				}
			out[k][n] = sum / (4.0 * PAGEBG_W);
		}
	return n;
}

/* The whole page's darkening and the header's fade change smoothly, row on row: over their rows no channel stays the
 * same for two 4-row blocks (8 rows) and then steps by half a level or more, and nowhere does it step a whole level
 * from one block to the next while it darkens (a plain flat 565 level held, then the next: the bands seen on the R1).
 * A flat cover, in both appearances. */
static void test_pagebg_smooth(void) {
	static uint16_t buf[PAGEBG_W * PAGEBG_H], thumb[160 * 160];
	static double blocks[3][PAGEBG_H / 4];
	static const uint16_t covers[] = {0xC618, 0x5AEB, 0xA145};
	for (size_t c = 0; c < sizeof covers / sizeof covers[0]; c++)
		for (int a = 0; a < 2; a++)
			for (int reach = 0; reach < PAGEBG_REACH_COUNT; reach++) {
				for (int i = 0; i < 160 * 160; i++) thumb[i] = covers[c];
				uint32_t bg = a ? 0xFFFFFF : 0;
				CHECK(pagebg_paint(buf, NP_BG_BLUR, (pagebg_reach_t)reach, 418, thumb, 0x3E537D, bg,
					a ? APPEARANCE_LIGHT : APPEARANCE_DARK));
				int y0 = reach == PAGEBG_REACH_PAGE ? PAGEBG_DARKEN_FROM : 418 - PAGEBG_FADE_LEN;
				int y1 = reach == PAGEBG_REACH_PAGE ? PAGEBG_H : 418;
				int n = pagebg_blocks(buf, y0, y1, blocks);
				bool smooth = true;
				for (int k = 0; k < 3; k++)
					for (int i = 1; i + 1 < n; i++) {
						double step = fabs(blocks[k][i + 1] - blocks[k][i]);
						if (step >= 1.0 && reach == PAGEBG_REACH_PAGE) smooth = false;
						if (blocks[k][i - 1] == blocks[k][i] && step >= 0.5) smooth = false;
						if (!smooth) {
							printf("    cover %04X %s %s: channel %d, rows %d..: %.3f %.3f %.3f\n", covers[c],
								a ? "light" : "dark", reach ? "header" : "page", k, y0 + 4 * (i - 1), blocks[k][i - 1],
								blocks[k][i], blocks[k][i + 1]);
							k = 3;
							break;
						}
					}
				CHECK(smooth);
			}
	/* Gradient's ramp, both reaches and appearances: no block steps a whole level, none holds then steps half. */
	for (int a = 0; a < 2; a++)
		for (int reach = 0; reach < PAGEBG_REACH_COUNT; reach++) {
			uint32_t bg = a ? 0xFFFFFF : 0;
			CHECK(pagebg_paint(buf, NP_BG_GRADIENT, (pagebg_reach_t)reach, 418, NULL, 0xC02818, bg,
				a ? APPEARANCE_LIGHT : APPEARANCE_DARK));
			int n = pagebg_blocks(buf, 0, reach == PAGEBG_REACH_PAGE ? PAGEBG_GRAD_END : 418, blocks);
			bool smooth = true;
			for (int k = 0; k < 3; k++)
				for (int i = 1; i + 1 < n; i++) {
					double step = fabs(blocks[k][i + 1] - blocks[k][i]);
					if (step >= 1.0 || (blocks[k][i - 1] == blocks[k][i] && step >= 0.5)) smooth = false;
				}
			CHECK(smooth);
		}
}

static setmatch_rank_t set_rank(const char *name, const char *words, const char *query) {
	return setmatch_rank(&(setmatch_t){name, words, NULL}, query);
}

static void test_setmatch_rank(void) {
	CHECK(set_rank("Sleep after", NULL, "sle") == SETMATCH_START);
	CHECK(set_rank("Sleep after", NULL, "SLEEP A") == SETMATCH_START); /* any case, and across a space */
	CHECK(set_rank("Sleep after", NULL, "af") == SETMATCH_WORD);
	CHECK(set_rank("Sleep after", NULL, "ft") == SETMATCH_INSIDE);
	CHECK(set_rank("Sleep after", NULL, "x") == SETMATCH_NONE);
	CHECK(set_rank("Banana an", NULL, "an") == SETMATCH_WORD); /* the best place, not the first */
	CHECK(set_rank("Wi-Fi", NULL, "fi") == SETMATCH_WORD && set_rank("24-hour clock", NULL, "24") == SETMATCH_START);
	CHECK(set_rank("\u201cNew\u201d albums", NULL, "new") == SETMATCH_START); /* past the opening quote */
	CHECK(set_rank("Sort without \u201cThe\u201d", NULL, "the") == SETMATCH_WORD);
	/* Spaces at the ends are ignored; nothing matches nothing. */
	CHECK(set_rank("Sound", NULL, "  sou ") == SETMATCH_START);
	CHECK(set_rank("Sound", "audio", "") == SETMATCH_NONE && set_rank("Sound", "audio", "   ") == SETMATCH_NONE);
	CHECK(set_rank(NULL, "audio", "audio") == SETMATCH_NONE && set_rank("", "", "a") == SETMATCH_NONE);
}

static void test_setmatch_accents(void) {
	CHECK(set_rank("\u00c9cran de verrouillage", NULL, "ecr") == SETMATCH_START);
	CHECK(set_rank("\u00c9cran de verrouillage", NULL, "\u00e9CRAN") == SETMATCH_START);
	CHECK(set_rank("Ekran", NULL, "\u00e9k") == SETMATCH_START); /* either way round */
	CHECK(set_rank("Lautst\u00e4rke", NULL, "starke") == SETMATCH_INSIDE);
	CHECK(set_rank("R\u00e9glages", "\u00e9galiseur, son", "egal") == SETMATCH_WORDS);
	/* Other scripts are matched as they are written. */
	CHECK(set_rank("\u042d\u043a\u0440\u0430\u043d \u0431\u043b\u043e\u043a\u0438\u0440\u043e\u0432\u043a\u0438", NULL, "\u0431\u043b\u043e") == SETMATCH_WORD);
	CHECK(set_rank("\u042d\u043a\u0440\u0430\u043d", NULL, "\u043a\u0440") == SETMATCH_INSIDE);
	CHECK(set_rank("\u753b\u9762\u306e\u660e\u308b\u3055", NULL, "\u753b\u9762") == SETMATCH_START);
	CHECK(set_rank("\u753b\u9762\u306e\u660e\u308b\u3055", NULL, "\u660e") == SETMATCH_INSIDE);
	CHECK(set_rank("\u753b\u9762", NULL, "\u97f3") == SETMATCH_NONE);
}

static void test_setmatch_words(void) {
	const char *words = "usb debugging, led, colour";
	CHECK(set_rank("ADB", words, "led") == SETMATCH_WORDS && set_rank("ADB", words, "debug") == SETMATCH_WORDS);
	CHECK(set_rank("ADB", words, "bug") == SETMATCH_WORDS); /* inside a word: three letters */
	CHECK(set_rank("ADB", words, "ug") == SETMATCH_NONE);
	CHECK(set_rank("Colour", words, "colour") == SETMATCH_START); /* the name first */
	setmatch_t section = {"Style", NULL, "Mini player"};
	CHECK(setmatch_rank(&section, "mini") == SETMATCH_WORDS);
	/* Several words: in any order, as well as the worst of them, and all of them. */
	CHECK(set_rank("Sleep after", NULL, "after sleep") == SETMATCH_WORD);
	CHECK(set_rank("Sleep after", "standby", "standby sl") == SETMATCH_WORDS);
	CHECK(set_rank("Sleep after", "standby", "sleep never") == SETMATCH_NONE);
	CHECK(setmatch_rank(&section, "style player") == SETMATCH_WORDS);
	/* A short word that is inside the name by chance can still start one of the words. */
	CHECK(set_rank("Crossfade", "fade, gapless", "crossfade fa") == SETMATCH_WORDS);
	CHECK(set_rank("Crossfade", "gapless", "crossfade fa") == SETMATCH_NONE);
	/* Letters are counted, not bytes: two Cyrillic ones are too few, one of Chinese is a word. */
	CHECK(set_rank("ADB", "\u044d\u043a\u0440\u0430\u043d", "\u043a\u0440") == SETMATCH_NONE);
	CHECK(set_rank("ADB", "\u044d\u043a\u0440\u0430\u043d", "\u043a\u0440\u0430") == SETMATCH_WORDS);
	CHECK(set_rank("ADB", "\u753b\u9762", "\u9762") == SETMATCH_WORDS);
}

static void test_setmatch_find(void) {
	const setmatch_t items[] = {{"Night mode", "screen", NULL}, {"Lock screen", NULL, NULL}, {"Touchscreen", NULL, NULL},
		{"Screen timeout", NULL, NULL}, {NULL, "screen", NULL}, {"Sound", NULL, NULL}, {"Screen calibration", NULL, NULL}};
	uint8_t out[SETMATCH_MAX];
	size_t n = setmatch_find(items, 7, "screen", out);
	CHECK(n == 5);
	CHECK(out[0] == 3 && out[1] == 6); /* as good as each other: in their order */
	CHECK(out[2] == 1 && out[3] == 2 && out[4] == 0);
	CHECK(setmatch_find(items, 7, "screen t", out) == 2 && out[0] == 3 && out[1] == 2); /* not the t of "calibration" */
	CHECK(setmatch_find(items, 7, "", out) == 0 && setmatch_find(items, 7, "zzz", out) == 0 && setmatch_find(items, 0, "s", out) == 0);
}

static int set_reads;
static bool set_ready;
static void set_read(void) {
	set_reads++;
	set_ready = true;
}
static bool set_there(int id) {
	return id == 0 && set_ready;
}

/* What pages share is read once, also when the first of them has no need of it (Settings and Power). */
static void test_setfind_refresh(void) {
	uint8_t out[SETMATCH_MAX];
	char key[SETFIND_KEY_CAP];
	setfind_page(&(setfind_page_t){.page = SCR_SETTINGS, .title = "Settings", .read = set_read});
	setfind_page(&(setfind_page_t){.page = SCR_SET_POWER, .title = "Power", .there = set_there, .read = set_read});
	setfind_page(&(setfind_page_t){.page = SCR_COLOUR, .title = "Colour", .there = set_there, .read = set_read});
	setfind_add(&(setfind_row_t){.page = SCR_SET_POWER, .id = 0, .name = "Sleep when idle"});
	setfind_add(&(setfind_row_t){.page = SCR_SET_POWER, .id = 1, .name = "Sleep after"});
	setfind_add(&(setfind_row_t){.page = SCR_SET_POWER, .id = 0, .name = "Power"}); /* as its page: left out */
	setfind_refresh();
	CHECK(set_reads == 1);
	CHECK(setfind_search("sleep", out) == 1 && strcmp(setfind_name(out[0]), "Sleep when idle") == 0);
	CHECK(setfind_there(0) && !setfind_there(1) && !setfind_there(2));
	setfind_key(0, key);
	CHECK(strlen(key) == SETFIND_KEY_CAP - 1 && setfind_by_key(key) == 0);
	setfind_key(1, key);
	CHECK(setfind_by_key(key) == SIZE_MAX); /* not there now */
}

void run_ui_pure_tests(void) {
	RUN(test_setfind_refresh);
	RUN(test_setmatch_rank);
	RUN(test_setmatch_accents);
	RUN(test_setmatch_words);
	RUN(test_setmatch_find);
	RUN(test_origin_parse);
	RUN(test_origin_is);
	RUN(test_np_tint);
	RUN(test_np_mini_tint);
	RUN(test_np_page_tint);
	RUN(test_np_page_lum);
	RUN(test_np_bg_parse);
	RUN(test_install_defaults);
	RUN(test_np_look_defaults);
	RUN(test_np_look_migrates);
	RUN(test_lock_look);
	RUN(test_np_prof_save_delete);
	RUN(test_np_prof_floor);
	RUN(test_np_prof_next);
	RUN(test_np_sets_defaults);
	RUN(test_np_sets_per_background);
	RUN(test_np_prof_sets);
	RUN(test_np_gradient);
	RUN(test_np_gradient_matches_reference);
	RUN(test_cp_slider);
	RUN(test_cp_value_slider);
	RUN(test_cp_widgets_spread);
	RUN(test_cp_drop_fit);
	RUN(test_cp_bg);
	RUN(test_cp_log_slider);
	RUN(test_sheet_typed);
	RUN(test_np_drag_map);
	RUN(test_np_queue_rows);
	RUN(test_np_drop_slot_and_autoscroll);
	RUN(test_pagebg_parse);
	RUN(test_pagebg_paint);
	RUN(test_pagebg_measure);
	RUN(test_pagebg_smooth);
	RUN(test_ui_book_progress);
	RUN(test_pxscale_565);
	RUN(test_round_corners);
	RUN(test_round_corners_every_radius);
	RUN(test_round_corners_over);
	RUN(test_azstrip_letter_at);
	RUN(test_thumbcache_lru_evicts_oldest);
	RUN(test_thumbcache_bytes_cap);
	RUN(test_thumbcache_replace_same_key);
	RUN(test_thumbs_load_roundtrip);
	RUN(test_thumbs_between_sizes);
	RUN(test_thumbs_old_file_fallback);
	RUN(test_thumbs_missing_file_not_requeued);
	RUN(test_recapwall_incremental);
	RUN(test_thumbs_queue_contract);
	RUN(test_thumbs_forget_in_flight);
	RUN(test_thumbs_forget_failed_retries);
	RUN(test_thumbs_forget_failed_in_flight);
	RUN(test_thumbs_loader_yields_to_the_ui);
	RUN(test_navstack);
	RUN(test_navstack_forward_history);
	RUN(test_navstack_drop);
	RUN(test_ui_group_index);
	RUN(test_fsmath);
	RUN(test_overscroll);
	RUN(test_vwindow);
	RUN(test_rowcache);
	RUN(test_rowcache_empty_fetch);
	RUN(test_rowcache_prime_n);
	RUN(test_rowcache_global_evict);
	RUN(test_bookprog_finished);
	RUN(test_np_skip_to);
	RUN(test_np_up_next);
	RUN(test_np_title_scroll);
	RUN(test_hilite_find);
	RUN(test_hilite_markup);
	RUN(test_fmt_counts);
	RUN(test_eqtape_scales);
	RUN(test_eqtape_off_step);
	RUN(test_eqtape_hold);
	RUN(test_aaline);
	RUN(test_eq_fmt_short);
	RUN(test_fmt_book_title);
	RUN(test_fmt_lines_and_truncation);
	RUN(test_fmt_shown_name);
}
