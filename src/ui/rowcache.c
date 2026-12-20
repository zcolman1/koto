#include "src/ui/rowcache.h"

#include <stdint.h>
#include <stdlib.h>

/* Global LRU cap across all screens' rowcaches: at most 2 screens are visible
 * at once (during a swipe preview), each needing at most 4 pages. Keeping 8
 * pages globally bounds total rowcache memory to ~250 KiB instead of holding
 * ~1.3 MiB for every hidden screen at boot. */
#define GLOBAL_ROW_LIMIT 256 /* 8 pages of 32: the pages are 8, 16 or 32 rows */

typedef struct {
	size_t page_no;
	size_t rows;    /* fetched rows (may be short at the end) */
	uint64_t stamp; /* 0: slot unused */
	uint64_t gstamp;
	char *data;     /* allocated lazily on fetch, freed on clear or global eviction */
} page_t;

struct rowcache {
	size_t row_size, page_rows, npages;
	rowcache_fetch fetch;
	void *ud;
	uint64_t clock;
	page_t *pages;
	/* One unaligned jump slot (rowcache_prime / rowcache_prime_n) so A-Z jumps cover the visible window in one fetch. */
	size_t prime_start, prime_rows, prime_cap;
	char *prime_data;
	struct rowcache *next;
};

static rowcache_t *all_caches;
static size_t live_rows;
static uint64_t global_clock;

static void free_page(const rowcache_t *c, page_t *p) {
	if (p->data) {
		free(p->data);
		p->data = NULL;
		live_rows -= c->page_rows;
	}
	p->stamp = 0;
	p->gstamp = 0;
}

/* Evicts the oldest allocated page from another cache (or, if none, from c)
 * so total allocated pages stay within GLOBAL_PAGE_LIMIT. */
static void evict_global(rowcache_t *prefer_not) {
	page_t *victim_other = NULL, *victim_any = NULL;
	rowcache_t *co = NULL, *ca = NULL;
	for (rowcache_t *rc = all_caches; rc; rc = rc->next) {
		for (size_t i = 0; i < rc->npages; i++) {
			page_t *p = &rc->pages[i];
			if (!p->data) continue;
			if (!victim_any || p->gstamp < victim_any->gstamp) victim_any = p, ca = rc;
			if (rc != prefer_not && (!victim_other || p->gstamp < victim_other->gstamp))
				victim_other = p, co = rc;
		}
	}
	page_t *v = victim_other ? victim_other : victim_any;
	if (v) free_page(victim_other ? co : ca, v);
}

rowcache_t *rowcache_create(size_t row_size, size_t page_rows, size_t pages, rowcache_fetch fetch, void *ud) {
	if (!row_size || !page_rows || !pages || !fetch)
		return NULL;
	rowcache_t *c = calloc(1, sizeof *c);
	if (!c)
		return NULL;
	c->row_size = row_size;
	c->page_rows = page_rows;
	c->npages = pages;
	c->fetch = fetch;
	c->ud = ud;
	c->pages = calloc(pages, sizeof *c->pages);
	if (!c->pages) {
		free(c);
		return NULL;
	}
	c->next = all_caches;
	all_caches = c;
	return c;
}

void rowcache_prime_n(rowcache_t *c, size_t offset, size_t count) {
	if (!c || !count)
		return;
	if (c->prime_rows && offset >= c->prime_start && offset + count <= c->prime_start + c->prime_rows)
		return;
	/* If an aligned cached page already covers the entire primed window, skip fetching. */
	size_t no = offset / c->page_rows;
	if (offset % c->page_rows == 0 && count <= c->page_rows) {
		for (size_t i = 0; i < c->npages; i++) {
			if (c->pages[i].stamp && c->pages[i].page_no == no)
				return;
		}
	}
	if (count > c->prime_cap) {
		char *p = realloc(c->prime_data, c->row_size * count);
		if (!p)
			return;
		c->prime_data = p;
		c->prime_cap = count;
	}
	size_t got = c->fetch(c->ud, offset, count, c->prime_data);
	c->prime_start = offset;
	c->prime_rows = got < count ? got : count;
}

void rowcache_prime(rowcache_t *c, size_t offset) {
	if (c)
		rowcache_prime_n(c, offset, c->page_rows);
}

const void *rowcache_get(rowcache_t *c, size_t index) {
	if (c->prime_rows && index >= c->prime_start && index < c->prime_start + c->prime_rows)
		return c->prime_data + (index - c->prime_start) * c->row_size;
	size_t no = index / c->page_rows, in = index % c->page_rows;
	page_t *hit = NULL, *victim = &c->pages[0];
	for (size_t i = 0; i < c->npages; i++) {
		page_t *p = &c->pages[i];
		if (p->stamp && p->data && p->page_no == no) {
			hit = p;
			break;
		}
		if (!p->stamp || (victim->stamp && p->stamp < victim->stamp))
			victim = p;
	}
	if (!hit) {
		hit = victim;
		if (!hit->data) {
			while (live_rows && live_rows + c->page_rows > GLOBAL_ROW_LIMIT)
				evict_global(c);
			hit->data = malloc(c->row_size * c->page_rows);
			if (!hit->data) {
				hit->stamp = 0;
				return NULL;
			}
			live_rows += c->page_rows;
		}
		size_t got = c->fetch(c->ud, no * c->page_rows, c->page_rows, hit->data);
		hit->rows = got < c->page_rows ? got : c->page_rows;
		hit->page_no = no;
		if (!got) {
			/* A failed fetch looks like the end of the data: leave the slot
			 * free so the next get asks again. */
			free_page(c, hit);
			return NULL;
		}
	}
	hit->stamp = ++c->clock;
	hit->gstamp = ++global_clock;
	return in < hit->rows ? hit->data + in * c->row_size : NULL;
}

void rowcache_clear(rowcache_t *c) {
	for (size_t i = 0; i < c->npages; i++)
		free_page(c, &c->pages[i]);
	free(c->prime_data);
	c->prime_data = NULL;
	c->prime_rows = c->prime_cap = 0;
}

void rowcache_destroy(rowcache_t *c) {
	if (!c)
		return;
	rowcache_clear(c);
	for (rowcache_t **pp = &all_caches; *pp; pp = &(*pp)->next) {
		if (*pp == c) {
			*pp = c->next;
			break;
		}
	}
	free(c->pages);
	free(c->prime_data);
	free(c);
}
