#include "src/ui/thumbcache.h"

#include <stdlib.h>
#include <string.h>

/* A plain array: at 2 MiB it holds at most 256 thumbnails of 64 px, so a
 * linear search per row bound costs nothing next to drawing it. */
typedef struct {
	char key[17];
	int size;
	uint16_t *px;
	uint32_t color;
	uint64_t used; /* the tick of the last get or put */
} entry_t;

struct thumbcache {
	entry_t *e;
	size_t n, cap;
	size_t bytes, max_bytes;
	uint64_t tick;
};

static size_t px_bytes(int size) {
	return (size_t)size * (size_t)size * sizeof(uint16_t);
}

thumbcache_t *thumbcache_create(size_t max_bytes) {
	thumbcache_t *c = calloc(1, sizeof *c);
	if (c)
		c->max_bytes = max_bytes;
	return c;
}

static entry_t *find(thumbcache_t *c, const char *key, int size) {
	for (size_t i = 0; i < c->n; i++)
		if (c->e[i].size == size && strcmp(c->e[i].key, key) == 0)
			return &c->e[i];
	return NULL;
}

/* Frees entry i; the last entry takes its place. */
static void drop(thumbcache_t *c, size_t i) {
	c->bytes -= px_bytes(c->e[i].size);
	free(c->e[i].px);
	c->e[i] = c->e[--c->n];
}

const uint16_t *thumbcache_get(thumbcache_t *c, const char *key, int size, uint32_t *color) {
	entry_t *e = find(c, key, size);
	if (!e)
		return NULL;
	e->used = ++c->tick;
	if (color)
		*color = e->color;
	return e->px;
}

void thumbcache_put(thumbcache_t *c, const char *key, int size, uint16_t *px, uint32_t color) {
	size_t b = px_bytes(size);
	entry_t *old = find(c, key, size);
	if (old)
		drop(c, (size_t)(old - c->e));
	if (b > c->max_bytes || strlen(key) >= sizeof c->e->key) {
		free(px);
		return;
	}
	while (c->bytes + b > c->max_bytes) {
		size_t lru = 0;
		for (size_t i = 1; i < c->n; i++)
			if (c->e[i].used < c->e[lru].used)
				lru = i;
		drop(c, lru);
	}
	if (c->n == c->cap) {
		size_t cap = c->cap ? c->cap * 2 : 32;
		entry_t *e = realloc(c->e, cap * sizeof *e);
		if (!e) {
			free(px);
			return;
		}
		c->e = e;
		c->cap = cap;
	}
	entry_t *e = &c->e[c->n++];
	strcpy(e->key, key);
	e->size = size;
	e->px = px;
	e->color = color;
	e->used = ++c->tick;
	c->bytes += b;
}

size_t thumbcache_bytes(const thumbcache_t *c) {
	return c->bytes;
}

void thumbcache_clear(thumbcache_t *c) {
	while (c->n)
		drop(c, c->n - 1);
}

void thumbcache_destroy(thumbcache_t *c) {
	if (!c)
		return;
	thumbcache_clear(c);
	free(c->e);
	free(c);
}
