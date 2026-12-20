#ifndef R1_ENGINE_OUTPUT_ROUTER_H
#define R1_ENGINE_OUTPUT_ROUTER_H

#include <stdbool.h>

#include "src/engine/output.h"

/* One output_t in front of two: the DAC and Bluetooth. Every op goes to the
 * output last opened (the DAC until then), so the engine moves between them
 * by closing and opening again (CMD_REOPEN). The router owns both and
 * destroys them with itself. bt may be NULL (the DAC is then always used).
 * NULL on allocation failure (dac and bt are then not destroyed). */
output_t *output_router_create(output_t *dac, output_t *bt);

/* Picks the output the next open uses (bt: Bluetooth). From any thread.
 * Leaving Bluetooth (a switch to the DAC, a disconnect), the app first
 * clears its device (output_bt_set_device(bt, NULL, 0)) so that an open
 * still retrying ends at once, then targets the DAC and posts CMD_REOPEN. */
void output_router_target(output_t *router, bool bt);

#endif
