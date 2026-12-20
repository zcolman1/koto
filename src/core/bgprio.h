#ifndef R1_CORE_BGPRIO_H
#define R1_CORE_BGPRIO_H

/* Where work stands on the R1's one core, most urgent first:
 *   normal, nice 0    the UI, bluealsa, and the engine while less than 150 ms of audio is queued
 *   batch, nice 0     a helper whose output is being listened to (bgprio_stream)
 *   batch, nice 10    the engine with 250 ms queued (engine_pace), the covers' loader, and background work (bgprio)
 * A batch thread never interrupts the running one when it wakes. Not lower than 10 for background work: it takes the
 * card's locks, which the engine's reads wait for, and has to get through them while the UI draws. */

/* The calling thread does background work (scans, cover making, copies): SCHED_BATCH, nice 10, the last of the normal
 * I/O priorities. who names it in the log if the kernel refuses. Where it uses the CPU for long, it waits between its
 * slices too (uigate_wait). */
void bgprio(const char *who);

/* The same for a child between fork and exec, whose every thread inherits it: system calls only, nothing logged. */
void bgprio_child(void);

/* For a child that feeds what plays (Spotify, a station), between fork and exec: an even share of the CPU, but the UI's
 * frames are not interrupted for it. */
void bgprio_stream(void);

#endif
