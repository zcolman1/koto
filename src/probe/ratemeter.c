#include "ratemeter.h"

#define WINDOW_MS 1000u

void ratemeter_add(ratemeter_t *r, uint32_t now_ms) {
	uint32_t elapsed = now_ms - r->window_start_ms;
	if (elapsed >= WINDOW_MS) {
		/* The window that just ended is only a "last second" if it directly
		 * precedes now; after a longer gap the last full second was idle. */
		r->last_rate = elapsed < 2 * WINDOW_MS ? r->count : 0;
		r->window_start_ms = now_ms;
		r->count = 0;
	}
	r->count++;
}

uint32_t ratemeter_rate(const ratemeter_t *r, uint32_t now_ms) {
	uint32_t elapsed = now_ms - r->window_start_ms;
	if (elapsed >= 2 * WINDOW_MS) return 0;       /* the last full second saw nothing */
	if (elapsed >= WINDOW_MS) return r->count;    /* the open window has just completed */
	return r->last_rate;
}
