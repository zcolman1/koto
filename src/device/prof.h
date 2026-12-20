#ifndef R1_DEVICE_PROF_H
#define R1_DEVICE_PROF_H

#include <stdbool.h>

/* The UI's frame phase for the sampling profiler (prof.c, R1_PROFILE): 0 idle or other work,
 * 1 between the pan and the render's start (input, anims, row binds), 2 rendering, 3 the pan. */
extern volatile int prof_phase;
void prof_start(void);
void prof_poll(void); /* from the main loop: writes the samples after a SIGUSR2 */

#endif
