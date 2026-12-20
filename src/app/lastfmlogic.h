/* The Last.fm rules that need no I/O: what an answer means for the plays, when a send may start, the batch r1net reads
 * on stdin, and the page's texts. Pure; unit-tested. */
#ifndef R1_APP_LASTFMLOGIC_H
#define R1_APP_LASTFMLOGIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "src/library/userdata.h"

#define LF_STDIN_MAX 60000 /* bytes of a send's stdin: under PODNET_STDIN_MAX (64 KB) with a margin */
#define LF_BATCH 50        /* plays in a batch */

/* What a scrobble's "ignored" code means. 0 is sent; 5 (daily limit) keeps the play; any other code is a play Last.fm
 * will not take, so it is dropped and counted as not accepted. */
typedef enum { LF_PLAY_SENT, LF_PLAY_REJECTED, LF_PLAY_DAILY_LIMIT } lf_play_t;
lf_play_t lf_play(int ignored);

/* What an r1net error line (its "error" and "detail" texts, detail "<code>: <message>" for "lastfm") means for the
 * batch of that many plays. Only STALE, REFUSED, NO_KEY and UNREACHABLE end the send, and every one keeps the plays.
 * Error 6 is a fault that can be one play: a batch of more than one is tried again one play at a time (SINGLY), a
 * batch of one is dropped (DROP_ONE). */
typedef enum {
	LF_NEXT_UNREACHABLE,
	LF_NEXT_STALE,
	LF_NEXT_REFUSED,
	LF_NEXT_NO_KEY,
	LF_NEXT_SINGLY,
	LF_NEXT_DROP_ONE
} lf_next_t;
lf_next_t lf_after_error(const char *error, const char *detail, size_t batch);

/* A send may start: plays wait, a session is good (not stale) and none runs. Automatic ones also need Wi-Fi connected
 * and no podcast download; "Send now" ignores those two. */
bool lf_may_start(bool automatic, bool waiting, bool session, bool stale, bool sending, bool connected,
	bool downloading);

/* The sign-in page's text for r1net's error: "Wrong username or password" (code 4), "No Wi-Fi"
 * (network), "Last.fm isn't set up on this build" (no_key), else "Couldn't reach Last.fm". */
const char *lf_signin_message(const char *error, const char *detail);
/* The text of a send that stopped: UNREACHABLE and REFUSED have one, NO_KEY has the sign-in's; "" for the others. */
const char *lf_problem_text(lf_next_t next);

/* A play's start time: now less the time listened, 0 when the clock is earlier than that. */
int64_t lf_started(int64_t now, uint64_t listened_ms);

/* The stdin of a lastfm-send job: the session key and a newline, then a JSON line per play
 * ({"id","artist","title","album","started","duration_s"}). Writes the session line and as many whole lines as fit
 * in cap (NUL included) and returns how many plays that is; 0 when the session line and one play do not. */
size_t lf_batch_json(const char *session, const ud_scrobble_t *rows, size_t n, char *out, size_t cap);

#endif
