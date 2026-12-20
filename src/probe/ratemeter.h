#ifndef R1_PROBE_RATEMETER_H
#define R1_PROBE_RATEMETER_H

#include <stdint.h>

/* Counts events in consecutive one-second windows. */
typedef struct {
	uint32_t window_start_ms, count, last_rate;
} ratemeter_t;

void ratemeter_add(ratemeter_t *r, uint32_t now_ms);

/* Events in the last completed 1000 ms window as of now_ms; 0 if that window
 * was idle. */
uint32_t ratemeter_rate(const ratemeter_t *r, uint32_t now_ms);

#endif
