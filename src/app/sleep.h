/* The sleep timer's glue: one timer for music and books, between the pure
 * sleeptimer and the player (player.h's sleep calls) and book.c (the chapter
 * playing). Everything runs on the UI thread. */
#ifndef R1_APP_SLEEP_H
#define R1_APP_SLEEP_H

#include <stdbool.h>

#include "src/device/keys.h"
#include "src/ui/ui.h"

/* Called by player.c. */
/* After each state, track, position and ambient event (any queue, after
 * book_position): the place read afresh and the timer ticks; once the engine
 * has stopped after a fire's pause and ambient is off, the user's level back. */
void sleep_event(void);
/* The queue ended (EV_QUEUE_END): an end-of-queue timer stops, the level
 * back; a book's queue stops any timer (the book played to its end). A
 * minutes timer on music runs on, and on a book while ambient plays. A timer
 * that stops with ambient playing turns it off, the level back only after. */
void sleep_ended(void);
/* The person moved the place: a skip, a jump in the queue, a seek or a new
 * queue sent. For a few seconds a change of track is theirs, not the queue
 * wrapping past its end. */
void sleep_moved(void);
/* A key: in a minutes timer's last minute it extends it (true) and toasts; the key still does its own job. */
bool sleep_key(key_action_t a);
/* The app quits: the timer stops, the volume back at the user's. */
void sleep_shutdown(void);

/* Called by book.c. */
/* The book stops being the queue: an end-of-chapter timer stops (the level
 * back); the others run on. */
void sleep_book_left(void);
/* A move in the book to this chapter: an end-of-chapter timer follows it
 * there (the level back), then the timer ticks. */
void sleep_book_moved(size_t chapter);
/* The place did not move, but its chapter's number did (a show queue's order changed): an end-of-chapter timer's
 * chapter is this now, its fade as it was. */
void sleep_book_renumbered(size_t chapter);
bool sleep_on(void); /* a timer runs (Now Playing's moon) */

/* ui_actions_t's sleep entries (player.c's table). sleep_choose: 0 off, 15,
 * 30, 45 or 60 minutes, -1 the end of what is queued (the chapter playing for
 * a book, the queue for music or a book without a chapter list). -1 with
 * ambient on and no music playing is refused with a toast, changing nothing:
 * that end would never come. */
void sleep_choose(int choice);
void sleep_state(ui_sleep_t *out);
/* A button's Sleep timer (keyact.c): sleep_step_minutes from what a minutes timer has left, in place of an end of a
 * chapter or the queue. The minutes set, 0 for off. */
int sleep_step(void);

#endif
