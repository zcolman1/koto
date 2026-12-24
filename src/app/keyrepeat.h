#ifndef R1_APP_KEYREPEAT_H
#define R1_APP_KEYREPEAT_H

#include <stdint.h>

#include "src/device/keys.h"

/* A held side key that changes the volume repeats: the press steps once (the caller does that),
 * the first repeat comes KEYREPEAT_DELAY_MS after the press, then one every
 * KEYREPEAT_EVERY_MS until the release. Pure: times are CLOCK_MONOTONIC ms. */

#define KEYREPEAT_DELAY_MS 250u
#define KEYREPEAT_EVERY_MS 40u

typedef struct {
	key_action_t key;    /* the key held */
	key_action_t action; /* what it does; KEY_ACT_NONE: idle */
	uint64_t next_at;
} keyrepeat_t; /* zeroed: idle */

/* The key, held, did a: VOL_UP and VOL_DOWN arm the repeat (the last one wins); anything else stops it. */
void keyrepeat_press(keyrepeat_t *r, key_action_t key, key_action_t a, uint64_t now);
/* A release stops the repeat only if it is the key repeating. */
void keyrepeat_release(keyrepeat_t *r, key_action_t key);
void keyrepeat_stop(keyrepeat_t *r);
/* When to call keyrepeat_take; UINT64_MAX when idle. */
uint64_t keyrepeat_deadline(const keyrepeat_t *r);
/* The action due at now, or KEY_ACT_NONE; then next_at moves KEYREPEAT_EVERY_MS on, and to
 * now + KEYREPEAT_EVERY_MS if that is already past (a late timer gives one step, never a burst). */
key_action_t keyrepeat_take(keyrepeat_t *r, uint64_t now);

#endif
