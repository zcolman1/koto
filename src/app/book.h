/* The book glue: a book queue's chapter list, its moves and its speed,
 * between the pure modules (chapters, bookspeed) and the player (player.h's
 * book calls); the sleep timer (sleep.c) reads the chapter playing from it.
 * Everything runs on the UI thread. */
#ifndef R1_APP_BOOK_H
#define R1_APP_BOOK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "src/ui/ui.h"

/* Called by player.c. */
/* A book became the queue (a play, or a restore at start-up): the chapter
 * list is built from its files, book.speed read and sent (a show queue's: one
 * chapter an episode, its title and length, at its show's speed, book.speed
 * when that is 0). */
void book_queued(void);
/* The episode playing changed within the show queue (the key followed it):
 * its bookmarks are read; the chapters stay, and the speed too unless the
 * episode is another show's (Play next / Add to queue mix shows): that
 * show's speed then. */
void book_episode_changed(void);
/* Files were added to the show queue (an episode's Play next / Add to
 * queue): the chapters are built again, one more per file. */
void book_files_added(void);
/* A show queue's file loaded with its length from the engine (EV_TRACK's
 * duration_ms; 0 not known): its chapter's length is that, in place of its
 * row's. */
void book_track_length(size_t file, uint64_t ms);
/* The book stops being the queue: the list freed, an end-of-chapter timer
 * off (sleep_book_left: the volume back at the user's), speed 100 sent. */
void book_left(void);
/* The app quits: the sleep timer stops (sleep_shutdown), the volume back at
 * the user's. */
void book_shutdown(void);
/* After each state, track and position event of the book (before
 * sleep_event): the place read afresh, and Now Playing is shown again when
 * the chapter changed. */
void book_position(void);
/* The place now: player_place's, carried on by the clock while playing (at the
 * speed) when no event has moved it since; false when no book is the queue. */
bool book_place_now(size_t *file, uint64_t *ms);
/* The chapter fields of np (chapter, chapters, chapter_title, chapter_ms,
 * chapter_dur_ms, book_left_ms, speed_x100, sleeping), for a book queue;
 * untouched otherwise. chapter_title is borrowed until the list changes. */
void book_now_playing(ui_np_t *np);

/* ui_actions_t's book entries (player.c's table). */
void book_skip(int delta_ms);
void book_chapter(int dir);
void book_goto_chapter(size_t i);
size_t book_chapter_count(void);
bool book_chapter_get(size_t i, ui_chapter_t *out);
void book_set_speed(int x100, bool save);
int book_speed(void);
ui_bookmark_result_t book_bookmark_add(uint64_t *chapter_ms);
size_t book_bookmark_count(void);
bool book_bookmark_get(size_t i, ui_bookmark_t *out);
void book_bookmark_goto(size_t i);
bool book_bookmark_delete(size_t i);

/* For sleep.c. */
bool book_active(void); /* a book is the queue */
/* The chapter playing at the place now (followed from the clock between
 * events, at the speed) and its time left (UINT64_MAX: its length is not
 * known); a show queue's chapter is its episode's position in the play
 * order. False when no book is the queue or it has no chapters. */
bool book_sleep_place(size_t *chapter, uint64_t *left_ms);

#endif
