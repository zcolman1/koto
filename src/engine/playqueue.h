#ifndef R1_ENGINE_PLAYQUEUE_H
#define R1_ENGINE_PLAYQUEUE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Play queue order. Pure logic: no I/O, no threads, no locking (each copy
 * has one owner). `order` maps queue positions to track indices and `pos` is
 * the current position in it. Every function is deterministic: the same calls
 * on equal queues give equal queues, so the engine and the app can apply the
 * same edits to their own copies and stay in step. */

typedef enum { REPEAT_OFF, REPEAT_ONE, REPEAT_ALL } repeat_t;

typedef struct {
	size_t n, pos;      /* entries in the queue; the current position in order */
	size_t next_at, next_end; /* the tracks lined up by Play next: positions [next_at, next_end) in order, kept once
	                           * played (Previous goes back into them); empty when equal */
	size_t *order;      /* play order: track indices */
	size_t *list;       /* the queue's own (unshuffled) order: the same tracks; == order when not shuffled */
	repeat_t repeat;
	bool shuffle;
	uint32_t seed;
} playqueue_t;

/* Queue of n tracks (indices 0..n-1) in natural order, positioned at track
 * `start` (clamped to 0 if out of range). n == 0 is an empty queue, as is a
 * queue whose arrays cannot be allocated. q is overwritten, not freed (so are
 * pq_init_order's q and pq_copy's dst): pq_free it first if it holds a queue. */
void pq_init(playqueue_t *q, size_t n, size_t start);
/* Track indices never change: a removed track is only absent. */
bool pq_init_order(playqueue_t *q, size_t n, const size_t *order, size_t pos); /* shuffled, list 0..n-1; false (q empty) unless order is a permutation of 0..n-1 and pos < n */
size_t pq_find(const playqueue_t *q, size_t track);   /* its position in order, or q->n */
bool pq_jump(playqueue_t *q, size_t pos);             /* false: pos >= n */
bool pq_move(playqueue_t *q, size_t from, size_t to); /* the entry ends at `to`; false: either >= n */
bool pq_remove(playqueue_t *q, size_t pos);           /* false: pos >= n or pos == q->pos */
/* The tracks first .. first+count-1 that are in the queue go, wherever they are, but for the current one, as
 * pq_remove of each. False: none went. */
bool pq_remove_tracks(playqueue_t *q, size_t first, size_t count);
bool pq_clear(playqueue_t *q);                        /* every entry but the current one goes; false: there is no other */
/* Tracks first .. first+count-1 (new indices: in neither array) enter the
 * order at `at` (pos + 1: next; n: the end), shuffled or not: they are not
 * shuffled in. In the list they follow the track before them in the order
 * (at its start for at == 0, its end for at == n), so that shuffle turned
 * off keeps them there. The current track stays current. False, q
 * unchanged: count == 0, at > n, or out of memory. */
bool pq_insert(playqueue_t *q, size_t first, size_t count, size_t at);
/* Where Play next puts a track: after the current one and the tracks lined up right behind it, so that several play
 * in the order they were asked for. Tracks lined up elsewhere (behind a jump, further on after a step back) do not
 * count. 0 on an empty queue. pq_insert_next is pq_insert there and pq_move_next pq_move, and what they place is
 * lined up; an entry lined up and still to come stays where it is. pq_set_shuffle keeps those still to come next;
 * pq_clear and a wrap under REPEAT_ALL forget what was lined up; pq_move takes entries in and out of it by where they
 * are put. */
size_t pq_next_pos(const playqueue_t *q);
bool pq_insert_next(playqueue_t *q, size_t first, size_t count);
bool pq_move_next(playqueue_t *q, size_t from); /* false: from >= n or from == q->pos */
void pq_copy(playqueue_t *dst, const playqueue_t *src); /* deep; dst empty when out of memory; dst == src: nothing */
void pq_free(playqueue_t *q);

/* The current track index. An empty queue has no track; this returns 0 then
 * (never reads out of bounds), so callers must check n themselves. */
size_t pq_current(const playqueue_t *q);

/* Moves to and returns the next track index, or -1 at the end (the position
 * is left on the last track). A track ending naturally (user=false) under
 * REPEAT_ONE gives the same track; a user skip always moves on. REPEAT_ALL
 * wraps. An empty queue returns -1. */
long pq_advance(playqueue_t *q, bool user);

/* The index pq_advance(q, false) would return, without moving; -1 at the end. */
long pq_peek(const playqueue_t *q);

/* Moves to and returns the previous track index. At the first entry it wraps
 * under REPEAT_ALL and otherwise stays on the first. Restarting the current
 * track after more than 3 s of playback is the engine's decision. An empty
 * queue returns -1. */
long pq_back(playqueue_t *q);

/* Keeps the current track current. Turning shuffle on puts track `first`
 * first (the current track when `first` is not in the queue, SIZE_MAX say),
 * the rest after it in list order, then orders those with a Fisher-Yates
 * shuffle driven by xorshift32 seeded with `seed` (0 is mapped to a fixed
 * non-zero constant). The same seed and inputs give the same order. Turning
 * it off sets the order to the list at the current track. `seed` and `first`
 * are ignored when turning off. Either way the tracks lined up by Play next and
 * still to come stay right behind the current one, in their order (turning it
 * off moves them there in the list too); out of memory, they are as any other. */
void pq_set_shuffle(playqueue_t *q, bool on, uint32_t seed, size_t first);

void pq_set_repeat(playqueue_t *q, repeat_t r);

#endif
