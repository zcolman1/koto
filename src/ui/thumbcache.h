/* An LRU cache of thumbnail pixels (RGB565, size x size) keyed by the cover
 * key and the size, bounded by the bytes of pixels it holds. Pure. */
#ifndef R1_UI_THUMBCACHE_H
#define R1_UI_THUMBCACHE_H

#include <stddef.h>
#include <stdint.h>

typedef struct thumbcache thumbcache_t;

thumbcache_t *thumbcache_create(size_t max_bytes);
/* The pixels (valid until the next put, clear or destroy) and their colour
 * (when color is not NULL); NULL if absent. Marks the entry used. */
const uint16_t *thumbcache_get(thumbcache_t *, const char *key, int size, uint32_t *color);
/* Takes ownership of px (size * size pixels): replaces an entry of the same
 * key and size, then evicts the least recently used until it fits. One larger
 * than the whole cache is freed, not kept. */
void thumbcache_put(thumbcache_t *, const char *key, int size, uint16_t *px, uint32_t color);
/* The bytes of pixels held. */
size_t thumbcache_bytes(const thumbcache_t *);
void thumbcache_clear(thumbcache_t *);
void thumbcache_destroy(thumbcache_t *);

#endif
