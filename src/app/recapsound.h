/* The recap's music (spec 2026-11-08 recap music): the glue between the stories, the player, Ambient and the engine,
 * on the UI thread. It owns the rules (recapsnd.h) and carries out what they return: the music paused at the open
 * and resumed at the close (player_pause, player_resume: not transports), Ambient's voice lent and given back
 * (ambient_lend, ambient_return), and each card's snippet sent to the engine's ambient voice (AMB_FILE at 0 dB, from
 * recapsnd_window of the track's length, fading in over 1 s; an off fades over 0.5 s, 1 s at the close). In the DAC
 * modes, or with no engine, it does nothing. Each snippet sent and each off is logged ("recap sound: <rel> from <start>
 * ms", "recap sound: off"). Nothing it plays goes through the music's queue: no play, listening time or scrobble. */
#ifndef R1_APP_RECAPSOUND_H
#define R1_APP_RECAPSOUND_H

#include <stdbool.h>

#include "src/engine/engine.h"

/* engine NULL: no audio (every call does nothing). */
void recapsound_init(engine_t *engine);
/* The stories opened: the music paused if it is playing or about to, and Ambient's voice lent. */
void recapsound_begin(void);
/* The card's song (relative to the card root). False, with the rules told nothing, when it is not playable (not a
 * regular file under the root, DSD, not in the library) or the stories' music is not active; true otherwise, whether
 * or not it is sent (the same song sounding plays on; a stopped snippet stays stopped). */
bool recapsound_play(const char *rel);
/* The card has no playable song: a snippet sounding fades out. */
void recapsound_quiet(void);
/* The play key while the stories are open: the snippet stops, or starts again. */
void recapsound_toggle(void);
/* The stories closed: Ambient's voice back (its own sound fading in again if its switch is on), the snippet off
 * otherwise, the music resumed if it was playing at the open and nothing changed that since. */
void recapsound_end(void);
/* Between a begin that was available and its end: the skips belong to the stories. */
bool recapsound_active(void);
/* Active, and the music has not started some other way since the open: the play key is the snippet's. Once it has,
 * the play key is the music's again (to pause what started). */
bool recapsound_owns_play_key(void);
/* player.c's EV_STATE (each one) and, while the voice is lent, ambient.c's EV_AMBIENT. */
void recapsound_event(const engine_event_t *ev);
/* The snippet off at once, stopped (the play key restarts it), and the close does not resume the music: the sleep
 * timer's fire or its end with the queue, a Bluetooth device or Bluetooth itself lost by itself. Wherever the output
 * is. */
void recapsound_off_now(void);
/* The wired headphones were unplugged: recapsound_off_now, unless the output is Bluetooth. */
void recapsound_jack_out(void);

#endif
