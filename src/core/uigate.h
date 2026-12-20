#ifndef R1_CORE_UIGATE_H
#define R1_CORE_UIGATE_H

#include <stdbool.h>

/* The UI thread's frame, for background work that can wait its turn (one core: whatever runs
 * while a frame is drawn makes it late). The UI marks itself busy while it handles LVGL's timers
 * (input, row binds, rendering) and idle while it sleeps (the pan's vsync wait, the main loop's
 * poll). A worker with time in hand calls uigate_wait before a slice of work: it returns at once
 * when the UI is idle, else when the UI next goes idle or after max_ms, whichever is first.
 * Nothing marks busy on the host's tests, so there it never waits. */
void uigate_busy(bool busy);
void uigate_wait(int max_ms);

/* Diagnostics for the frame log (R1_FRAMELOG=1): a worker notes each slice of work it did
 * (CLOCK_MONOTONIC ms, and the thread's CPU time over it), and uigate_overlap sums the CPU time
 * noted between a and b, assuming it was spread evenly over its slice. */
extern bool uigate_logging; /* set by the frame log: notes are taken only then */
void uigate_note(double start_ms, double end_ms, double cpu_ms);
double uigate_overlap(double a, double b);

#endif
