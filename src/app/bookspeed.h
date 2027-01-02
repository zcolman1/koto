#ifndef R1_APP_BOOKSPEED_H
#define R1_APP_BOOKSPEED_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* A book's playback speed, in hundredths (100 = 1x): the saved preference,
 * the +/- steps, its label, and the merge that keeps a held key from sending
 * the engine a new speed on every repeat. Pure: no I/O and no clock of its
 * own. */

#define BOOKSPEED_MIN 50
#define BOOKSPEED_MAX 300
#define BOOKSPEED_STEP 5
#define BOOKSPEED_MERGE_MS 150

int bookspeed_parse(const char *pref);           /* valid → value; else 100 */
int bookspeed_step(int x100, int dir);           /* ±5, clamped */
void bookspeed_format(char *out, size_t cap, int x100); /* "1×", "1.2×", "1.25×" (no trailing zeros) */

/* How far a skip goes, in seconds, from its preference (book.forward_s, book.back_s): one of bookspeed_skips; anything
 * else, NULL too, is as it comes: 30 forward, 15 back. */
#define BOOKSPEED_SKIPS 7
extern const int bookspeed_skips[BOOKSPEED_SKIPS]; /* 5, 10, 15, 30, 45, 60, 90 */
int bookspeed_skip_s(const char *pref, bool forward);

typedef struct { int pending; uint64_t last_sent_ms; bool have_pending; bool sent_once; } bookspeed_merge_t;

/* A new value at now: true = send x100 now (no send within the last BOOKSPEED_MERGE_MS); false = held as pending. */
bool bookspeed_offer(bookspeed_merge_t *m, int x100, uint64_t now_ms);
/* Later: true with *x100 = the pending value once BOOKSPEED_MERGE_MS has passed since the last send. */
bool bookspeed_due(bookspeed_merge_t *m, uint64_t now_ms, int *x100);

#endif
