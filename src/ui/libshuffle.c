#include "src/ui/libshuffle.h"

#include <stdlib.h>

/* xorshift32; a zero seed would stick at zero. */
static uint32_t next(uint32_t *s) {
	uint32_t x = *s ? *s : 0x9E3779B9u;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	return *s = x;
}

size_t albums_pick(const size_t *counts, size_t n_albums, uint32_t seed, size_t max, size_t *out) {
	for (size_t i = 0; i < n_albums; i++) out[i] = i;
	uint32_t s = seed;
	next(&s); /* a small seed's first draw is still small */
	size_t n = 0, tracks = 0;
	while (n < n_albums && tracks < max) { /* Fisher-Yates, as far as it needs to go */
		size_t j = n + next(&s) % (n_albums - n), t = out[n];
		out[n] = out[j];
		out[j] = t;
		tracks += counts[out[n++]];
	}
	return n;
}

size_t album_blocks(const size_t *counts, size_t n_albums, uint32_t seed, size_t *out) {
	if (!n_albums) return 0;
	size_t *order = malloc(n_albums * sizeof *order), *first = malloc(n_albums * sizeof *first);
	if (!order || !first) {
		free(order);
		free(first);
		return 0;
	}
	size_t base = 0;
	for (size_t i = 0; i < n_albums; i++) {
		order[i] = i;
		first[i] = base;
		base += counts[i];
	}
	uint32_t s = seed;
	next(&s); /* a small seed's first draw is still small */
	for (size_t i = n_albums; i > 1; i--) { /* Fisher-Yates */
		size_t j = next(&s) % i, t = order[i - 1];
		order[i - 1] = order[j];
		order[j] = t;
	}
	size_t n = 0;
	for (size_t i = 0; i < n_albums; i++)
		for (size_t k = 0; k < counts[order[i]]; k++) out[n++] = first[order[i]] + k;
	free(order);
	free(first);
	return n;
}
