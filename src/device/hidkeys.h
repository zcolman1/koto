#ifndef R1_HIDKEYS_H
#define R1_HIDKEYS_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* USB media keys (HID consumer control: Volume Up, Volume Down, Play/Pause, Next, Previous)
 * through FunctionFS, for the DAC mode in both volume modes. The function (functions/ffs.hid)
 * has its FunctionFS mounted at ffs_dir before hidkeys_start and is bound after it. Step 5d's
 * probe: a PC and a phone both took the keys. R1_HID_FAKE=<file> (host checks): no FunctionFS,
 * no thread; each press appends its word ("up", "down", "playpause", "next", "prev") and a
 * newline to the file. */
typedef struct hidkeys hidkeys_t;

/* The report's bits, in this order: Volume Increment (bit 0), Volume Decrement, Play/Pause,
 * Scan Next Track, Scan Previous Track (bit 4). */
typedef enum { HIDKEY_VOL_UP, HIDKEY_VOL_DOWN, HIDKEY_PLAYPAUSE, HIDKEY_NEXT, HIDKEY_PREV } hidkeys_key_t;

/* Writes the descriptors and strings to <ffs_dir>/ep0 and starts the ep0 thread (BIND,
 * UNBIND, ENABLE opens ep1, DISABLE, SUSPEND, RESUME, SETUP) and the press thread. Installs a
 * do-nothing SIGUSR2 handler (no SA_RESTART): the stop's kick to a press blocked on ep1. NULL on
 * failure. */
hidkeys_t *hidkeys_start(const char *ffs_dir);

/* The key queued for the press thread (its bit, then the release 30 ms later), so the caller
 * never waits for the host, which takes a report only when it polls the endpoint (never while
 * asleep). False while the host has not enabled the function or has suspended the bus, or when
 * QUEUE_MAX (3) presses already wait: dropped. One caller at a time. */
bool hidkeys_press(hidkeys_t *h, hidkeys_key_t key);
/* The key's word, as R1_HID_FAKE logs it and the app's log names it; "?" out of range. */
const char *hidkeys_key_word(hidkeys_key_t key);

/* Ends the press thread (a write blocked on ep1 is interrupted) and the ep0 thread, then closes
 * ep1 and ep0. Bounded however the host behaves. NULL is fine. */
void hidkeys_stop(hidkeys_t *h);

/* The ep0 descriptors blob (FunctionFS v2, full and high speed), for the tests: copies it to
 * out and returns its size, or 0 when cap is too small. */
size_t hidkeys_descriptors(uint8_t *out, size_t cap);
/* The HID report descriptor, for the tests: as hidkeys_descriptors. */
size_t hidkeys_report_descriptor(uint8_t *out, size_t cap);

#endif
