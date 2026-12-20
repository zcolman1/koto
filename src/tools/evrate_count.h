#ifndef R1_TOOLS_EVRATE_COUNT_H
#define R1_TOOLS_EVRATE_COUNT_H

#include <linux/input.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "src/probe/ratemeter.h"

/* Counts SYN_REPORT events per second. Times are milliseconds since the start
 * of the run; events are placed in the whole second they arrived in, so the
 * windows line up with the one-second ticks. */
typedef struct {
	ratemeter_t meter;
} evrate_t;

/* True for the EV_SYN/SYN_REPORT event that ends one touch report. */
bool evrate_is_report(const struct input_event *ev);

/* Counts ev if it is a report, arriving at t_ms. */
void evrate_feed(evrate_t *e, const struct input_event *ev, int64_t t_ms);

/* Reports in the second that ended at tick_ms (a multiple of 1000). */
uint32_t evrate_second(const evrate_t *e, int64_t tick_ms);

/* Reads struct input_event records from fd, blocking in poll until the next
 * one-second tick or more data, and prints "reports=<n>" to out once per
 * second for `seconds` seconds. now_ms is a monotonic clock in milliseconds.
 * Returns 0 when done, -1 if fd fails or reaches end of file first. */
int evrate_run(int fd, int seconds, int64_t (*now_ms)(void), FILE *out);

#endif
