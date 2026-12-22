#include "src/engine/playqueue.h"

#include <stdlib.h>
#include <string.h>

#define PQ_DEFAULT_SEED 0x9E3779B9u /* xorshift32 is stuck at 0, so seed 0 maps here */

static uint32_t xorshift32(uint32_t *s) {
	uint32_t x = *s;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	return *s = x;
}

void pq_init(playqueue_t *q, size_t n, size_t start) {
	q->n = n;
	q->pos = 0;
	q->order = n ? malloc(n * sizeof *q->order) : NULL;
	q->list = n ? malloc(n * sizeof *q->list) : NULL;
	if (!q->order || !q->list) { /* empty, also if malloc failed */
		free(q->order);
		free(q->list);
		q->order = q->list = NULL;
		q->n = 0;
	}
	q->repeat = REPEAT_OFF;
	q->shuffle = false;
	q->seed = 0;
	for (size_t i = 0; i < q->n; i++) q->order[i] = q->list[i] = i;
	if (start < q->n) q->pos = start;
}

bool pq_init_order(playqueue_t *q, size_t n, const size_t *order, size_t pos) {
	pq_init(q, n, 0);
	bool ok = q->n && pos < n;
	/* list is 0..n-1 here, so it marks the tracks seen: SIZE_MAX once seen. */
	for (size_t i = 0; ok && i < n; i++) {
		ok = order[i] < n && q->list[order[i]] != SIZE_MAX;
		if (ok) q->list[order[i]] = SIZE_MAX;
	}
	if (!ok) {
		pq_free(q);
		return false;
	}
	for (size_t i = 0; i < n; i++) {
		q->order[i] = order[i];
		q->list[i] = i;
	}
	q->pos = pos;
	q->shuffle = true;
	return true;
}

void pq_free(playqueue_t *q) {
	free(q->order);
	free(q->list);
	q->order = q->list = NULL;
	q->n = q->pos = 0;
}

size_t pq_current(const playqueue_t *q) {
	return q->n ? q->order[q->pos] : 0;
}

long pq_advance(playqueue_t *q, bool user) {
	if (q->n == 0) return -1;
	if (!user && q->repeat == REPEAT_ONE) return (long)q->order[q->pos];
	if (q->pos + 1 < q->n) {
		q->pos++;
	} else if (q->repeat == REPEAT_ALL) {
		q->pos = 0;
	} else {
		return -1;
	}
	return (long)q->order[q->pos];
}

long pq_peek(const playqueue_t *q) {
	if (q->n == 0) return -1;
	if (q->repeat == REPEAT_ONE) return (long)q->order[q->pos];
	if (q->pos + 1 < q->n) return (long)q->order[q->pos + 1];
	return q->repeat == REPEAT_ALL ? (long)q->order[0] : -1;
}

long pq_back(playqueue_t *q) {
	if (q->n == 0) return -1;
	if (q->pos > 0) {
		q->pos--;
	} else if (q->repeat == REPEAT_ALL) {
		q->pos = q->n - 1;
	}
	return (long)q->order[q->pos];
}

/* Position of track in a (an array of n), or n. */
static size_t find_in(const size_t *a, size_t n, size_t track) {
	size_t i = 0;
	while (i < n && a[i] != track) i++;
	return i;
}

/* Moves a[from] to a[to], shifting the entries between. */
static void move_in(size_t *a, size_t from, size_t to) {
	size_t t = a[from];
	if (from < to) {
		for (size_t i = from; i < to; i++) a[i] = a[i + 1];
	} else {
		for (size_t i = from; i > to; i--) a[i] = a[i - 1];
	}
	a[to] = t;
}

/* Drops a[at] from a (of n entries), shifting the later ones down. */
static void remove_in(size_t *a, size_t n, size_t at) {
	for (size_t i = at; i + 1 < n; i++) a[i] = a[i + 1];
}

size_t pq_find(const playqueue_t *q, size_t track) {
	return find_in(q->order, q->n, track);
}

bool pq_jump(playqueue_t *q, size_t pos) {
	if (pos >= q->n) return false;
	q->pos = pos;
	return true;
}

bool pq_move(playqueue_t *q, size_t from, size_t to) {
	if (from >= q->n || to >= q->n) return false;
	if (!q->shuffle) move_in(q->list, from, to); /* the list is the order */
	move_in(q->order, from, to);
	if (q->pos == from) {
		q->pos = to;
	} else if (from < q->pos && to >= q->pos) {
		q->pos--;
	} else if (from > q->pos && to <= q->pos) {
		q->pos++;
	}
	return true;
}

bool pq_remove(playqueue_t *q, size_t pos) {
	if (pos >= q->n || pos == q->pos) return false;
	remove_in(q->list, q->n, find_in(q->list, q->n, q->order[pos]));
	remove_in(q->order, q->n, pos);
	q->n--;
	if (q->pos > pos) q->pos--;
	return true;
}

bool pq_clear(playqueue_t *q) {
	if (q->n < 2) return false;
	q->order[0] = q->list[0] = q->order[q->pos];
	q->n = 1;
	q->pos = 0;
	return true;
}

/* Opens count entries at `at` in a (of n entries, room for n + count), the
 * tracks first .. first+count-1 in them. */
static void insert_in(size_t *a, size_t n, size_t at, size_t first, size_t count) {
	memmove(a + at + count, a + at, (n - at) * sizeof *a);
	for (size_t i = 0; i < count; i++) a[at + i] = first + i;
}

bool pq_insert(playqueue_t *q, size_t first, size_t count, size_t at) {
	if (count == 0 || at > q->n || count > SIZE_MAX / sizeof *q->order - q->n) return false;
	size_t n = q->n + count;
	/* Grown one at a time: a failure leaves the queue as it was (the array
	 * that did grow is only larger than it needs). */
	size_t *order = realloc(q->order, n * sizeof *order);
	if (!order) return false;
	q->order = order;
	size_t *list = realloc(q->list, n * sizeof *list);
	if (!list) return false;
	q->list = list;
	size_t lat = at == q->n ? q->n : at == 0 ? 0 : find_in(q->list, q->n, q->order[at - 1]) + 1;
	insert_in(q->order, q->n, at, first, count);
	insert_in(q->list, q->n, lat, first, count);
	if (q->n && at <= q->pos) q->pos += count;
	q->n = n;
	return true;
}

void pq_copy(playqueue_t *dst, const playqueue_t *src) {
	if (dst == src) return;
	*dst = *src;
	dst->order = dst->list = NULL;
	if (src->n) {
		dst->order = malloc(src->n * sizeof *dst->order);
		dst->list = malloc(src->n * sizeof *dst->list);
	}
	if (!dst->order || !dst->list) { /* empty, also if malloc failed */
		free(dst->order);
		free(dst->list);
		dst->order = dst->list = NULL;
		dst->n = dst->pos = 0;
		return;
	}
	memcpy(dst->order, src->order, src->n * sizeof *dst->order);
	memcpy(dst->list, src->list, src->n * sizeof *dst->list);
}

void pq_set_shuffle(playqueue_t *q, bool on, uint32_t seed, size_t first) {
	if (q->n == 0) {
		q->shuffle = on;
		return;
	}
	size_t cur = q->order[q->pos];
	if (!on) {
		memcpy(q->order, q->list, q->n * sizeof *q->order);
		q->pos = pq_find(q, cur);
		q->shuffle = false;
		return;
	}
	q->shuffle = true;
	q->seed = seed ? seed : PQ_DEFAULT_SEED;
	if (find_in(q->list, q->n, first) == q->n) first = cur;
	/* The anchor first, every other track after it in list order, then
	 * Fisher-Yates over the rest. */
	q->order[0] = first;
	size_t k = 1;
	for (size_t i = 0; i < q->n; i++)
		if (q->list[i] != first) q->order[k++] = q->list[i];
	uint32_t s = q->seed;
	for (size_t i = q->n - 1; i > 1; i--) {
		size_t j = 1 + xorshift32(&s) % i; /* 1..i */
		size_t t = q->order[i];
		q->order[i] = q->order[j];
		q->order[j] = t;
	}
	q->pos = pq_find(q, cur);
}

void pq_set_repeat(playqueue_t *q, repeat_t r) {
	q->repeat = r;
}
