/* A small LRU cache of fixed-size row pages in front of a paged query. Pure.
 * A pointer from rowcache_get stays valid until its page is evicted, so use
 * it before the next get. */
#ifndef R1_UI_ROWCACHE_H
#define R1_UI_ROWCACHE_H

#include <stddef.h>

/* Writes up to limit rows from offset into out; returns how many. */
typedef size_t (*rowcache_fetch)(void *ud, size_t offset, size_t limit, void *out);

typedef struct rowcache rowcache_t;

rowcache_t *rowcache_create(size_t row_size, size_t page_rows, size_t pages, rowcache_fetch, void *ud);
/* NULL past the fetched end. */
const void *rowcache_get(rowcache_t *, size_t index);
/* Prefetches one unaligned page starting at offset (for A-Z jumps so visible rows never straddle two pages). */
void rowcache_prime(rowcache_t *, size_t offset);
void rowcache_prime_n(rowcache_t *, size_t offset, size_t count);
void rowcache_clear(rowcache_t *);
void rowcache_destroy(rowcache_t *);

#endif
