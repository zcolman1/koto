#ifndef R1_CORE_MSGQ_H
#define R1_CORE_MSGQ_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

/* Bounded FIFO of fixed-size items, safe for any number of producers and
 * consumers. Items are copied in and out by value. */
typedef struct msgq msgq_t;

/* NULL on allocation or eventfd failure. */
msgq_t *msgq_create(size_t item_size, size_t capacity);
void msgq_destroy(msgq_t *q);

/* Copies *item into the queue. Returns false when full; never blocks. */
bool msgq_push(msgq_t *q, const void *item);

/* Copies the oldest item to *item. Returns false when empty; never blocks. */
bool msgq_pop(msgq_t *q, void *item);

/* Like msgq_pop, but blocks on the queue's fd for up to timeout_ms
 * (-1 = forever). Returns false on timeout. */
bool msgq_pop_wait(msgq_t *q, void *item, int timeout_ms);

/* An eventfd that is readable exactly while the queue is non-empty; add it to
 * a poll set to wait for work. Do not read or write it; it is owned by the
 * queue. */
int msgq_fd(msgq_t *q);

/* Deadline arithmetic behind msgq_pop_wait, in 64-bit milliseconds because
 * CLOCK_MONOTONIC since boot overflows 32 bits after ~24.8 days. Exposed for
 * unit tests. */
int64_t msgq_timespec_ms(struct timespec ts);
int64_t msgq_ms_left(int64_t deadline_ms, int64_t now_ms); /* clamped at 0 */

#endif
