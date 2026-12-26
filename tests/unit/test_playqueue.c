#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "src/engine/playqueue.h"
#include "test.h"

static void test_linear_advance_to_end(void) {
	playqueue_t q;
	pq_init(&q, 3, 0);
	CHECK(pq_current(&q) == 0);
	CHECK(pq_advance(&q, false) == 1);
	CHECK(pq_advance(&q, false) == 2);
	CHECK(pq_advance(&q, false) == -1);
	CHECK(pq_current(&q) == 2); /* stays on the last track at the end */
	pq_free(&q);
}

static void test_repeat_all_wraps(void) {
	playqueue_t q;
	pq_init(&q, 3, 1);
	pq_set_repeat(&q, REPEAT_ALL);
	CHECK(pq_advance(&q, false) == 2);
	CHECK(pq_advance(&q, false) == 0);
	CHECK(pq_advance(&q, true) == 1);
	pq_free(&q);
}

static void test_repeat_one_natural_end_repeats_user_skip_moves(void) {
	playqueue_t q;
	pq_init(&q, 3, 1);
	pq_set_repeat(&q, REPEAT_ONE);
	CHECK(pq_advance(&q, false) == 1);
	CHECK(pq_advance(&q, false) == 1);
	CHECK(pq_advance(&q, true) == 2);
	CHECK(pq_current(&q) == 2);
	/* a user skip off the end under REPEAT_ONE still ends the queue */
	CHECK(pq_advance(&q, true) == -1);
	pq_free(&q);
}

static void test_back_at_start_stays_or_wraps(void) {
	playqueue_t q;
	pq_init(&q, 3, 1);
	CHECK(pq_back(&q) == 0);
	CHECK(pq_back(&q) == 0); /* REPEAT_OFF: stays at the first */
	CHECK(pq_current(&q) == 0);
	pq_set_repeat(&q, REPEAT_ALL);
	CHECK(pq_back(&q) == 2); /* REPEAT_ALL: wraps to the last */
	CHECK(pq_back(&q) == 1);
	pq_free(&q);
}

static void test_shuffle_keeps_current_and_is_permutation(void) {
	enum { N = 50 };
	playqueue_t q;
	char seen[N] = {0};
	pq_init(&q, N, 17);
	pq_set_shuffle(&q, true, 12345, SIZE_MAX);
	CHECK(pq_current(&q) == 17);
	seen[pq_current(&q)]++;
	for (int i = 1; i < N; i++) {
		long t = pq_advance(&q, false);
		CHECK(t >= 0 && t < N);
		if (t >= 0 && t < N) seen[t]++;
	}
	for (int i = 0; i < N; i++) CHECK(seen[i] == 1);
	CHECK(pq_advance(&q, false) == -1);
	/* the shuffled order is not just the natural one */
	int same = 0;
	for (size_t i = 0; i < N; i++) same += q.order[i] == (i + 17) % N;
	CHECK(same < N);
	pq_free(&q);
}

static void test_shuffle_off_restores_order(void) {
	playqueue_t q;
	pq_init(&q, 20, 2);
	pq_set_shuffle(&q, true, 7, SIZE_MAX);
	while (pq_current(&q) != 9) CHECK(pq_advance(&q, false) >= 0);
	pq_set_shuffle(&q, false, 0, SIZE_MAX);
	CHECK(pq_current(&q) == 9);
	CHECK(pq_advance(&q, false) == 10);
	CHECK(pq_back(&q) == 9);
	CHECK(pq_back(&q) == 8);
	pq_free(&q);
}

static void test_same_seed_same_order(void) {
	playqueue_t a, b, c;
	pq_init(&a, 30, 4);
	pq_init(&b, 30, 4);
	pq_init(&c, 30, 4);
	pq_set_shuffle(&a, true, 99, SIZE_MAX);
	pq_set_shuffle(&b, true, 99, SIZE_MAX);
	pq_set_shuffle(&c, true, 100, SIZE_MAX);
	int diff = 0;
	for (size_t i = 0; i < 30; i++) {
		CHECK(a.order[i] == b.order[i]);
		diff += a.order[i] != c.order[i];
	}
	CHECK(diff > 0);
	pq_free(&a);
	pq_free(&b);
	pq_free(&c);
}

static void test_seed_zero_still_shuffles(void) {
	playqueue_t q;
	pq_init(&q, 30, 0);
	pq_set_shuffle(&q, true, 0, SIZE_MAX);
	int moved = 0;
	for (size_t i = 0; i < 30; i++) moved += q.order[i] != i;
	CHECK(moved > 0);
	pq_free(&q);
}

static void test_repeat_all_wraps_in_shuffle(void) {
	playqueue_t q;
	pq_init(&q, 5, 3);
	pq_set_shuffle(&q, true, 1, SIZE_MAX);
	pq_set_repeat(&q, REPEAT_ALL);
	long first = pq_current(&q);
	for (int i = 0; i < 4; i++) CHECK(pq_advance(&q, false) >= 0);
	CHECK(pq_advance(&q, false) == first);
	pq_free(&q);
}

static void test_empty_queue(void) {
	playqueue_t q;
	pq_init(&q, 0, 0);
	CHECK(pq_current(&q) == 0); /* defined, never reads out of bounds */
	CHECK(pq_advance(&q, false) == -1);
	CHECK(pq_advance(&q, true) == -1);
	CHECK(pq_back(&q) == -1);
	pq_set_repeat(&q, REPEAT_ALL);
	CHECK(pq_advance(&q, false) == -1);
	CHECK(pq_back(&q) == -1);
	pq_set_shuffle(&q, true, 5, SIZE_MAX);
	CHECK(pq_advance(&q, true) == -1);
	pq_set_shuffle(&q, false, 0, SIZE_MAX);
	CHECK(pq_current(&q) == 0);
	pq_free(&q);
}

static void test_start_out_of_range_clamps(void) {
	playqueue_t q;
	pq_init(&q, 3, 99);
	CHECK(pq_current(&q) == 0);
	pq_free(&q);
}

/* q's order (and, when list is non-NULL, list) equal want[0..n-1], n == q->n. */
static bool order_is(const playqueue_t *q, const size_t *want, size_t n) {
	if (q->n != n) return false;
	for (size_t i = 0; i < n; i++)
		if (q->order[i] != want[i]) return false;
	return true;
}

static bool list_is(const playqueue_t *q, const size_t *want, size_t n) {
	if (q->n != n) return false;
	for (size_t i = 0; i < n; i++)
		if (q->list[i] != want[i]) return false;
	return true;
}

static void test_pq_list_starts_identity(void) {
	playqueue_t q;
	pq_init(&q, 5, 2);
	CHECK(order_is(&q, (size_t[]){0, 1, 2, 3, 4}, 5));
	CHECK(list_is(&q, (size_t[]){0, 1, 2, 3, 4}, 5));
	CHECK(q.pos == 2);
	pq_free(&q);
}

static void test_pq_shuffle_unedited_matches_old_order(void) {
	playqueue_t q;
	pq_init(&q, 8, 2);
	pq_set_shuffle(&q, true, 7, SIZE_MAX);
	/* What the implementation before list and anchors gave. */
	CHECK(order_is(&q, (size_t[]){2, 5, 7, 4, 6, 3, 1, 0}, 8));
	CHECK(q.pos == 0);
	CHECK(list_is(&q, (size_t[]){0, 1, 2, 3, 4, 5, 6, 7}, 8));
	pq_free(&q);
}

static void test_pq_shuffle_anchor(void) {
	playqueue_t q;
	pq_init(&q, 8, 2);
	pq_set_shuffle(&q, true, 7, 5);
	CHECK(q.order[0] == 5);
	CHECK(q.order[q.pos] == 2);
	CHECK(q.pos != 0);
	/* A track not in the queue anchors at the current one instead. */
	pq_set_shuffle(&q, true, 7, 8);
	CHECK(q.order[0] == 2 && q.pos == 0);
	pq_free(&q);
}

static void test_pq_jump(void) {
	playqueue_t q;
	pq_init(&q, 5, 0);
	CHECK(pq_jump(&q, 3));
	CHECK(q.pos == 3 && pq_current(&q) == 3);
	CHECK(!pq_jump(&q, 5));
	CHECK(q.pos == 3);
	CHECK(order_is(&q, (size_t[]){0, 1, 2, 3, 4}, 5));
	pq_free(&q);
}

static void test_pq_move_unshuffled(void) {
	playqueue_t q;
	pq_init(&q, 5, 1);
	CHECK(pq_move(&q, 3, 0));
	CHECK(order_is(&q, (size_t[]){3, 0, 1, 2, 4}, 5));
	CHECK(list_is(&q, (size_t[]){3, 0, 1, 2, 4}, 5));
	CHECK(q.pos == 2 && pq_current(&q) == 1);
	CHECK(pq_move(&q, 2, 4)); /* the current entry */
	CHECK(order_is(&q, (size_t[]){3, 0, 2, 4, 1}, 5));
	CHECK(list_is(&q, (size_t[]){3, 0, 2, 4, 1}, 5));
	CHECK(q.pos == 4 && pq_current(&q) == 1);
	CHECK(!pq_move(&q, 5, 0));
	CHECK(!pq_move(&q, 0, 5));
	CHECK(order_is(&q, (size_t[]){3, 0, 2, 4, 1}, 5));
	pq_free(&q);
}

static void test_pq_move_shuffled_keeps_list(void) {
	playqueue_t q;
	pq_init(&q, 5, 0);
	pq_set_shuffle(&q, true, 7, SIZE_MAX);
	size_t before[5];
	for (size_t i = 0; i < 5; i++) before[i] = q.order[i];
	size_t cur = pq_current(&q);
	CHECK(pq_move(&q, 4, 1));
	CHECK(order_is(&q, (size_t[]){before[0], before[4], before[1], before[2], before[3]}, 5));
	CHECK(list_is(&q, (size_t[]){0, 1, 2, 3, 4}, 5));
	CHECK(pq_current(&q) == cur);
	pq_set_shuffle(&q, false, 0, SIZE_MAX);
	CHECK(order_is(&q, (size_t[]){0, 1, 2, 3, 4}, 5));
	CHECK(pq_current(&q) == cur);
	pq_free(&q);
}

static void test_pq_remove(void) {
	playqueue_t q;
	pq_init(&q, 5, 2);
	CHECK(!pq_remove(&q, 2)); /* the current entry */
	CHECK(order_is(&q, (size_t[]){0, 1, 2, 3, 4}, 5));
	CHECK(pq_remove(&q, 0));
	CHECK(order_is(&q, (size_t[]){1, 2, 3, 4}, 4));
	CHECK(list_is(&q, (size_t[]){1, 2, 3, 4}, 4));
	CHECK(q.pos == 1 && pq_current(&q) == 2);
	CHECK(pq_remove(&q, 3));
	CHECK(order_is(&q, (size_t[]){1, 2, 3}, 3));
	CHECK(list_is(&q, (size_t[]){1, 2, 3}, 3));
	CHECK(!pq_remove(&q, 3));
	CHECK(pq_advance(&q, true) == 3);
	CHECK(pq_advance(&q, true) == -1);
	pq_free(&q);
}

static void test_pq_clear(void) {
	playqueue_t q;
	pq_init(&q, 6, 0);
	pq_set_shuffle(&q, true, 7, SIZE_MAX);
	CHECK(pq_jump(&q, 3));
	size_t cur = pq_current(&q);
	CHECK(pq_clear(&q));
	CHECK(q.n == 1 && q.pos == 0 && pq_current(&q) == cur && q.list[0] == cur);
	CHECK(!pq_clear(&q));
	CHECK(pq_insert(&q, 6, 2, 1)); /* grows again */
	pq_set_shuffle(&q, false, 0, SIZE_MAX);
	CHECK(order_is(&q, (size_t[]){cur, 6, 7}, 3));
	pq_free(&q);
	pq_init(&q, 0, 0);
	CHECK(!pq_clear(&q));
	pq_free(&q);
}

static void test_pq_remove_shuffled_then_off(void) {
	playqueue_t q;
	pq_init(&q, 6, 0);
	pq_set_shuffle(&q, true, 7, SIZE_MAX);
	size_t cur = pq_current(&q);
	size_t a = q.order[3], b = q.order[5];
	CHECK(pq_remove(&q, 5));
	CHECK(pq_remove(&q, 3));
	CHECK(q.n == 4 && pq_find(&q, a) == 4 && pq_find(&q, b) == 4);
	pq_set_shuffle(&q, false, 0, SIZE_MAX);
	size_t want[4], k = 0;
	for (size_t t = 0; t < 6; t++)
		if (t != a && t != b) want[k++] = t;
	CHECK(order_is(&q, want, 4));
	CHECK(list_is(&q, want, 4));
	CHECK(pq_current(&q) == cur);
	pq_free(&q);
}

static void test_pq_unshuffled_move_survives_shuffle_cycle(void) {
	playqueue_t q;
	pq_init(&q, 5, 0);
	CHECK(pq_move(&q, 4, 0));
	pq_set_shuffle(&q, true, 7, SIZE_MAX);
	pq_set_shuffle(&q, false, 0, SIZE_MAX);
	CHECK(order_is(&q, (size_t[]){4, 0, 1, 2, 3}, 5));
	CHECK(pq_current(&q) == 0);
	pq_free(&q);
}

static void test_pq_edits_queue_of_one(void) {
	playqueue_t q;
	pq_init(&q, 1, 0);
	CHECK(!pq_remove(&q, 0));
	CHECK(pq_move(&q, 0, 0));
	CHECK(pq_jump(&q, 0));
	CHECK(q.n == 1 && q.pos == 0 && pq_current(&q) == 0);
	pq_free(&q);
}

static void test_pq_repeat_all_after_remove(void) {
	playqueue_t q;
	pq_init(&q, 4, 0);
	pq_set_repeat(&q, REPEAT_ALL);
	CHECK(pq_remove(&q, 3));
	CHECK(pq_jump(&q, 2));
	CHECK(pq_advance(&q, false) == 0);
	CHECK(q.pos == 0);
	pq_free(&q);
}

static void test_pq_init_order(void) {
	playqueue_t q;
	CHECK(pq_init_order(&q, 3, (size_t[]){2, 0, 1}, 1));
	CHECK(pq_current(&q) == 0 && q.pos == 1);
	CHECK(q.shuffle);
	CHECK(order_is(&q, (size_t[]){2, 0, 1}, 3));
	CHECK(list_is(&q, (size_t[]){0, 1, 2}, 3));
	pq_set_shuffle(&q, false, 0, SIZE_MAX);
	CHECK(order_is(&q, (size_t[]){0, 1, 2}, 3) && pq_current(&q) == 0);
	pq_free(&q);

	CHECK(!pq_init_order(&q, 3, (size_t[]){0, 0, 1}, 0));
	CHECK(q.n == 0);
	pq_free(&q);
	CHECK(!pq_init_order(&q, 3, (size_t[]){0, 1, 3}, 0));
	CHECK(q.n == 0);
	pq_free(&q);
	CHECK(!pq_init_order(&q, 3, (size_t[]){0, 1, 2}, 3));
	CHECK(q.n == 0);
	CHECK(pq_advance(&q, true) == -1);
	pq_free(&q);
}

static void test_pq_find_and_copy(void) {
	playqueue_t q, c;
	pq_init(&q, 6, 1);
	pq_set_repeat(&q, REPEAT_ALL);
	pq_set_shuffle(&q, true, 7, 4);
	CHECK(pq_find(&q, 1) == q.pos);
	size_t gone = q.order[(q.pos + 1) % 6];
	CHECK(pq_remove(&q, (q.pos + 1) % 6));
	CHECK(pq_find(&q, gone) == q.n);
	CHECK(pq_find(&q, 99) == q.n);

	pq_copy(&c, &q);
	CHECK(c.n == q.n && c.pos == q.pos && c.repeat == q.repeat && c.shuffle == q.shuffle && c.seed == q.seed);
	CHECK(c.order != q.order && c.list != q.list);
	CHECK(order_is(&c, q.order, q.n));
	CHECK(list_is(&c, q.list, q.n));

	size_t qorder[6], qlist[6], qn = q.n, qpos = q.pos;
	for (size_t i = 0; i < qn; i++) qorder[i] = q.order[i], qlist[i] = q.list[i];
	size_t far = c.pos ? 0 : 1;
	CHECK(pq_remove(&c, far));
	CHECK(pq_move(&c, 0, c.n - 1));
	pq_set_shuffle(&c, false, 0, SIZE_MAX);
	CHECK(pq_jump(&c, 0));
	CHECK(q.n == qn && q.pos == qpos && q.shuffle);
	CHECK(order_is(&q, qorder, qn));
	CHECK(list_is(&q, qlist, qn));
	pq_free(&c);
	pq_free(&q);
}

/* Play next (pos + 1) and Add to queue (n), unshuffled: the list is the order. */
static void test_pq_insert_next_end(void) {
	playqueue_t q;
	pq_init(&q, 4, 1);
	CHECK(pq_insert(&q, 4, 2, q.pos + 1));
	CHECK(order_is(&q, (size_t[]){0, 1, 4, 5, 2, 3}, 6));
	CHECK(list_is(&q, (size_t[]){0, 1, 4, 5, 2, 3}, 6));
	CHECK(q.pos == 1 && pq_current(&q) == 1);
	CHECK(pq_insert(&q, 6, 1, q.n));
	CHECK(order_is(&q, (size_t[]){0, 1, 4, 5, 2, 3, 6}, 7));
	CHECK(pq_advance(&q, false) == 4);
	CHECK(pq_advance(&q, false) == 5);
	CHECK(pq_advance(&q, false) == 2);
	CHECK(pq_advance(&q, false) == 3);
	CHECK(pq_advance(&q, false) == 6);
	CHECK(pq_advance(&q, false) == -1);
	pq_free(&q);
}

/* At n is the end; at or before pos moves pos along, so the current track
 * stays current; past n, or nothing to insert, is refused. An empty queue
 * takes them as a whole queue, at its first. */
static void test_pq_insert_positions(void) {
	playqueue_t q;
	pq_init(&q, 3, 2);
	CHECK(pq_insert(&q, 3, 1, 3));
	CHECK(order_is(&q, (size_t[]){0, 1, 2, 3}, 4) && q.pos == 2);
	CHECK(pq_insert(&q, 4, 2, 0));
	CHECK(order_is(&q, (size_t[]){4, 5, 0, 1, 2, 3}, 6));
	CHECK(list_is(&q, (size_t[]){4, 5, 0, 1, 2, 3}, 6));
	CHECK(q.pos == 4 && pq_current(&q) == 2);
	CHECK(pq_insert(&q, 6, 1, 4)); /* at the current position: it stays current */
	CHECK(order_is(&q, (size_t[]){4, 5, 0, 1, 6, 2, 3}, 7) && pq_current(&q) == 2);
	CHECK(!pq_insert(&q, 7, 1, 8));
	CHECK(!pq_insert(&q, 7, 0, 2));
	CHECK(order_is(&q, (size_t[]){4, 5, 0, 1, 6, 2, 3}, 7) && pq_current(&q) == 2);
	pq_free(&q);

	pq_init(&q, 0, 0);
	CHECK(pq_insert(&q, 0, 3, 0));
	CHECK(order_is(&q, (size_t[]){0, 1, 2}, 3) && list_is(&q, (size_t[]){0, 1, 2}, 3));
	CHECK(q.pos == 0 && pq_current(&q) == 0 && pq_advance(&q, false) == 1);
	pq_free(&q);
}

/* Shuffled, they go exactly where asked in the order (not shuffled in), the
 * rest of the order as it was; in the list they follow the track before them
 * in the order (Play next: the current one), or end it (Add to queue), so
 * turning shuffle off keeps them there. */
static void test_pq_insert_shuffled(void) {
	playqueue_t q;
	pq_init(&q, 6, 2);
	pq_set_shuffle(&q, true, 7, SIZE_MAX);
	CHECK(pq_jump(&q, 3));
	size_t before[6], cur = pq_current(&q);
	for (size_t i = 0; i < 6; i++) before[i] = q.order[i];
	CHECK(pq_insert(&q, 6, 2, q.pos + 1));
	CHECK(q.n == 8 && q.shuffle && q.pos == 3 && pq_current(&q) == cur);
	CHECK(order_is(&q, (size_t[]){before[0], before[1], before[2], before[3], 6, 7, before[4], before[5]}, 8));
	size_t at = pq_find(&q, 6);
	CHECK(at == 4);
	size_t lat = 0;
	while (lat < q.n && q.list[lat] != cur) lat++;
	CHECK(lat + 2 < q.n && q.list[lat + 1] == 6 && q.list[lat + 2] == 7);
	CHECK(pq_insert(&q, 8, 1, q.n));
	CHECK(q.order[8] == 8 && q.list[8] == 8);
	pq_set_shuffle(&q, false, 0, SIZE_MAX);
	CHECK(pq_current(&q) == cur && q.order[q.pos + 1] == 6 && q.order[q.pos + 2] == 7 && q.order[8] == 8);
	pq_free(&q);
}

/* Review Focus 1: Play next while shuffled under REPEAT_ALL, from the last
 * position (the next advance wraps) and from the middle. The inserted tracks
 * come right after the current one, once, and the wrap does not reshuffle
 * them away: every cycle after plays each track once, the same order. */
static void test_pq_insert_shuffle_repeat(void) {
	for (size_t from = 4; from >= 2; from -= 2) {
		playqueue_t q;
		pq_init(&q, 5, 0);
		pq_set_repeat(&q, REPEAT_ALL);
		pq_set_shuffle(&q, true, 99, SIZE_MAX);
		CHECK(pq_jump(&q, from));
		size_t cur = pq_current(&q);
		CHECK(pq_insert(&q, 5, 2, q.pos + 1));
		CHECK(pq_current(&q) == cur);
		CHECK(pq_advance(&q, false) == 5);
		CHECK(pq_advance(&q, false) == 6);
		long cycle[7];
		for (int round = 0; round < 3; round++) {
			bool seen[7] = {false};
			/* From the track after the two to the same place again. */
			for (int k = 0; k < 7; k++) {
				long t = pq_advance(&q, false);
				CHECK(t >= 0 && t < 7 && !seen[t]);
				if (t >= 0 && t < 7) seen[t] = true;
				if (round == 0) cycle[k] = t;
				else CHECK(cycle[k] == t);
			}
		}
		CHECK(cycle[4] == (long)cur && cycle[5] == 5 && cycle[6] == 6);
		pq_free(&q);
	}
}

/* pq_peek names what pq_advance(false) returns and leaves q alone, whatever the repeat and shuffle. */
static void test_peek_matches_advance(void) {
	const repeat_t reps[] = {REPEAT_OFF, REPEAT_ONE, REPEAT_ALL};
	for (int r = 0; r < 3; r++) {
		for (int sh = 0; sh < 2; sh++) {
			for (size_t at = 0; at < 5; at++) {
				playqueue_t q, c;
				pq_init(&q, 5, at);
				if (sh) pq_set_shuffle(&q, true, 12345, SIZE_MAX);
				pq_set_repeat(&q, reps[r]);
				pq_jump(&q, at);
				playqueue_t before;
				pq_copy(&before, &q);
				long p = pq_peek(&q);
				CHECK(q.pos == before.pos && q.n == before.n);
				for (size_t i = 0; i < q.n; i++) CHECK(q.order[i] == before.order[i] && q.list[i] == before.list[i]);
				pq_copy(&c, &q);
				CHECK(p == pq_advance(&c, false));
				pq_free(&c);
				pq_free(&before);
				pq_free(&q);
			}
		}
	}
	playqueue_t e;
	pq_init(&e, 0, 0);
	CHECK(pq_peek(&e) == -1);
	pq_free(&e);
}

/* Play next lines tracks up in the order asked for, ahead of the rest, also after Previous; the end is not among them. */
static void test_pq_next_order(void) {
	playqueue_t q;
	pq_init(&q, 0, 0);
	CHECK(pq_next_pos(&q) == 0);
	CHECK(pq_insert_next(&q, 0, 1) && q.n == 1 && q.pos == 0);
	pq_free(&q);

	pq_init(&q, 4, 0);
	CHECK(pq_next_pos(&q) == 1);
	CHECK(pq_insert_next(&q, 4, 1) && pq_insert_next(&q, 5, 2));
	CHECK(order_is(&q, (size_t[]){0, 4, 5, 6, 1, 2, 3}, 7));
	CHECK(pq_advance(&q, false) == 4);
	CHECK(pq_back(&q) == 0); /* 4 is still to come: behind all three */
	CHECK(pq_insert_next(&q, 7, 1));
	CHECK(order_is(&q, (size_t[]){0, 4, 5, 6, 7, 1, 2, 3}, 8));
	CHECK(pq_jump(&q, 4) && pq_next_pos(&q) == 5); /* the last of them plays */
	CHECK(pq_jump(&q, 5) && pq_insert_next(&q, 8, 1)); /* past them: a new line */
	CHECK(order_is(&q, (size_t[]){0, 4, 5, 6, 7, 1, 8, 2, 3}, 9));
	CHECK(pq_jump(&q, 1) && pq_next_pos(&q) == 2); /* 8 is further on: not counted */
	pq_free(&q);

	pq_init(&q, 1, 0);
	CHECK(pq_insert_next(&q, 1, 1) && pq_insert(&q, 2, 1, q.n) && pq_insert_next(&q, 3, 1));
	CHECK(order_is(&q, (size_t[]){0, 1, 3, 2}, 4));
	pq_set_repeat(&q, REPEAT_ALL);
	CHECK(pq_jump(&q, 3) && pq_advance(&q, false) == 0 && pq_next_pos(&q) == 1); /* a wrap forgets */
	pq_free(&q);
}

/* The edits keep the line: removes, moves, clear and shuffle. */
static void test_pq_next_edits(void) {
	playqueue_t q, c;
	pq_init(&q, 5, 1);
	CHECK(pq_insert_next(&q, 5, 3));
	CHECK(order_is(&q, (size_t[]){0, 1, 5, 6, 7, 2, 3, 4}, 8) && pq_next_pos(&q) == 5);
	CHECK(pq_remove(&q, 0) && pq_next_pos(&q) == 4);
	CHECK(pq_remove(&q, 6) && pq_next_pos(&q) == 4);
	CHECK(pq_remove(&q, 2) && pq_next_pos(&q) == 3);
	CHECK(order_is(&q, (size_t[]){1, 5, 7, 2, 3}, 5));
	CHECK(pq_move(&q, 1, 2) && pq_next_pos(&q) == 3); /* within */
	CHECK(pq_move(&q, 4, 1) && pq_next_pos(&q) == 4); /* into */
	CHECK(order_is(&q, (size_t[]){1, 3, 7, 5, 2}, 5));
	CHECK(pq_move(&q, 2, 4) && pq_next_pos(&q) == 3); /* out */
	CHECK(pq_move(&q, 3, 3) && pq_next_pos(&q) == 3);
	CHECK(pq_move(&q, 1, 0) && q.pos == 1 && pq_next_pos(&q) == 3); /* before the current */
	CHECK(order_is(&q, (size_t[]){3, 1, 5, 2, 7}, 5));
	CHECK(pq_move_next(&q, 4) && order_is(&q, (size_t[]){3, 1, 5, 7, 2}, 5) && pq_next_pos(&q) == 4);
	CHECK(pq_move_next(&q, 2) && order_is(&q, (size_t[]){3, 1, 5, 7, 2}, 5)); /* lined up: stays */
	CHECK(pq_move_next(&q, 0) && order_is(&q, (size_t[]){1, 5, 7, 3, 2}, 5) && q.pos == 0 && pq_next_pos(&q) == 4);
	CHECK(!pq_move_next(&q, 0) && !pq_move_next(&q, 5));
	pq_copy(&c, &q);
	CHECK(pq_next_pos(&c) == 4);
	CHECK(pq_clear(&c) && pq_next_pos(&c) == 1);
	pq_free(&c);
	pq_set_shuffle(&q, true, 7, SIZE_MAX);
	CHECK(order_is(&q, (size_t[]){1, 5, 7, 3, 2}, 5) && pq_next_pos(&q) == 4);
	CHECK(pq_insert_next(&q, 8, 1) && pq_insert_next(&q, 9, 1));
	CHECK(order_is(&q, (size_t[]){1, 5, 7, 3, 8, 9, 2}, 7));
	pq_set_shuffle(&q, false, 0, SIZE_MAX);
	CHECK(order_is(&q, (size_t[]){1, 5, 7, 3, 8, 9, 2}, 7) && pq_next_pos(&q) == 6);
	CHECK(pq_jump(&q, 6) && pq_move_next(&q, 0) && pq_next_pos(&q) == q.pos + 2); /* a line of one, by a move */
	pq_free(&q);
}

/* Shuffle, on and off, keeps the tracks lined up and still to come next, in their order; those played are as any other. */
static void test_pq_next_shuffle(void) {
	playqueue_t q, c;
	pq_init(&q, 40, 10);
	CHECK(pq_insert_next(&q, 40, 3) && pq_move_next(&q, pq_find(&q, 30)));
	pq_copy(&c, &q);
	pq_set_shuffle(&q, true, 7, SIZE_MAX);
	CHECK(q.n == 43 && q.pos == 0 && pq_next_pos(&q) == 5);
	size_t line[] = {10, 40, 41, 42, 30};
	CHECK(memcmp(q.order, line, sizeof line) == 0);
	bool seen[43] = {false}, mixed = false;
	for (size_t i = 0; i < q.n; i++) {
		CHECK(q.order[i] < 43 && !seen[q.order[i]]);
		seen[q.order[i]] = true;
		if (i > 5 && q.order[i] < q.order[i - 1]) mixed = true;
	}
	CHECK(mixed);
	/* The anchor a track behind (the engine moved on first): the same order. */
	CHECK(pq_advance(&c, false) == 40);
	pq_set_shuffle(&c, true, 7, 10);
	CHECK(order_is(&c, q.order, q.n) && c.pos == 1 && pq_next_pos(&c) == 5);
	pq_free(&c);
	/* Again, from the second of them: 40 is mixed in with the rest. */
	CHECK(pq_jump(&q, 2));
	pq_set_shuffle(&q, true, 9, SIZE_MAX);
	CHECK(memcmp(q.order, line + 2, 3 * sizeof *line) == 0 && pq_next_pos(&q) == 3);
	/* Off: a track from elsewhere in the list lined up while shuffled stays next too. */
	CHECK(pq_move_next(&q, pq_find(&q, 5)));
	pq_set_shuffle(&q, false, 0, SIZE_MAX);
	size_t off[] = {10, 40, 41, 42, 30, 5, 11};
	CHECK(q.n == 43 && pq_current(&q) == 41 && memcmp(q.order + q.pos - 2, off, sizeof off) == 0);
	CHECK(list_is(&q, q.order, q.n) && pq_next_pos(&q) == q.pos + 4);
	/* Nothing left of them, and all of a queue lined up. */
	CHECK(pq_jump(&q, q.pos + 3));
	pq_set_shuffle(&q, true, 7, SIZE_MAX);
	CHECK(q.pos == 0 && pq_current(&q) == 5 && pq_next_pos(&q) == 1);
	pq_free(&q);
	pq_init(&q, 1, 0);
	CHECK(pq_insert_next(&q, 1, 3));
	pq_set_shuffle(&q, true, 7, SIZE_MAX);
	CHECK(order_is(&q, (size_t[]){0, 1, 2, 3}, 4) && pq_next_pos(&q) == 4);
	pq_free(&q);
}

/* Undo: a batch goes by its track numbers, wherever it is; the current track and the rest stay in order. */
static void test_pq_remove_tracks(void) {
	playqueue_t q;
	pq_init(&q, 5, 1);
	CHECK(pq_insert_next(&q, 5, 2) && pq_insert_next(&q, 7, 2) && pq_insert(&q, 9, 1, q.n));
	CHECK(order_is(&q, (size_t[]){0, 1, 5, 6, 7, 8, 2, 3, 4, 9}, 10));
	CHECK(pq_remove_tracks(&q, 7, 2) && pq_next_pos(&q) == 4); /* the earlier ones stay lined up */
	CHECK(order_is(&q, (size_t[]){0, 1, 5, 6, 2, 3, 4, 9}, 8) && list_is(&q, q.order, 8));
	CHECK(!pq_remove_tracks(&q, 7, 2) && !pq_remove_tracks(&q, 5, 0) && q.n == 8);
	CHECK(pq_move(&q, 3, 0) && q.pos == 2); /* 6 before the current track */
	CHECK(pq_remove_tracks(&q, 5, 2) && q.pos == 1 && pq_current(&q) == 1 && pq_next_pos(&q) == 2);
	CHECK(order_is(&q, (size_t[]){0, 1, 2, 3, 4, 9}, 6));
	pq_set_shuffle(&q, true, 7, SIZE_MAX);
	CHECK(pq_insert(&q, 10, 3, q.n) && pq_jump(&q, pq_find(&q, 11)));
	CHECK(pq_remove_tracks(&q, 10, 3) && q.n == 7 && pq_current(&q) == 11); /* the one playing stays */
	CHECK(!pq_remove_tracks(&q, 10, 3));
	pq_set_shuffle(&q, false, 0, SIZE_MAX);
	CHECK(pq_current(&q) == 11 && q.n == 7 && pq_find(&q, 10) == 7 && pq_find(&q, 12) == 7);
	pq_free(&q);
	pq_init(&q, 0, 0);
	CHECK(!pq_remove_tracks(&q, 0, 1));
	pq_free(&q);
}

void run_playqueue_tests(void) {
	RUN(test_pq_remove_tracks);
	RUN(test_pq_next_order);
	RUN(test_pq_next_edits);
	RUN(test_pq_next_shuffle);
	RUN(test_peek_matches_advance);
	RUN(test_linear_advance_to_end);
	RUN(test_repeat_all_wraps);
	RUN(test_repeat_one_natural_end_repeats_user_skip_moves);
	RUN(test_back_at_start_stays_or_wraps);
	RUN(test_shuffle_keeps_current_and_is_permutation);
	RUN(test_shuffle_off_restores_order);
	RUN(test_same_seed_same_order);
	RUN(test_seed_zero_still_shuffles);
	RUN(test_repeat_all_wraps_in_shuffle);
	RUN(test_empty_queue);
	RUN(test_start_out_of_range_clamps);
	RUN(test_pq_list_starts_identity);
	RUN(test_pq_shuffle_unedited_matches_old_order);
	RUN(test_pq_shuffle_anchor);
	RUN(test_pq_jump);
	RUN(test_pq_move_unshuffled);
	RUN(test_pq_move_shuffled_keeps_list);
	RUN(test_pq_remove);
	RUN(test_pq_clear);
	RUN(test_pq_remove_shuffled_then_off);
	RUN(test_pq_unshuffled_move_survives_shuffle_cycle);
	RUN(test_pq_edits_queue_of_one);
	RUN(test_pq_repeat_all_after_remove);
	RUN(test_pq_init_order);
	RUN(test_pq_find_and_copy);
	RUN(test_pq_insert_next_end);
	RUN(test_pq_insert_positions);
	RUN(test_pq_insert_shuffled);
	RUN(test_pq_insert_shuffle_repeat);
}
