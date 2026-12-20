#ifndef R1_DEVICE_POWER_H
#define R1_DEVICE_POWER_H

#include <stdbool.h>
#include <stdint.h>

typedef enum { SUSPEND_SLEPT, SUSPEND_REFUSED, SUSPEND_UNAVAILABLE } suspend_result_t;

/* Writes "mem" to /sys/power/state; returns when the system has resumed.
 * *slept_ms (if not NULL) is the CLOCK_BOOTTIME difference across the write.
 * SUSPEND_REFUSED: the write failed (errno and, if readable,
 * /sys/kernel/debug/suspend_stats are logged). Host: R1_FAKE_SUSPEND=<ms> gives
 * SUSPEND_SLEPT with that value at once, else SUSPEND_UNAVAILABLE. */
suspend_result_t power_suspend(uint32_t *slept_ms);
/* Target: /sys/power/state lists mem. Host: R1_FAKE_SUSPEND is set. */
bool power_suspend_available(void);
/* Runs /sbin/reboot or /sbin/poweroff as a child (busybox's only signal init). On its exit 0
 * SIGTERM and SIGINT go back to their default action and it blocks in pause() until init's
 * shutdown kills the process, so the pid lives through rcK and the unmounts; it returns
 * false only when the child failed (logged).
 * Host: prints "power: would power off|reboot" and returns true (R1_FAKE_REBOOT_FAIL=1: prints
 * "power: cannot reboot (fake)" and returns false). The result: true means it is on its way. */
bool power_exec(bool reboot);

#endif
