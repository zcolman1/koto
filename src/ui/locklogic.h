/* The lock screen's pure logic (spec 6c): its prefs, the clock and date text. No LVGL. */
#ifndef R1_UI_LOCKLOGIC_H
#define R1_UI_LOCKLOGIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* COVER: the clock over the cover. FULL: the cover to the screen's edges, the clock under it. CLOCK: the hours
 * over the minutes, big, and a small cover beside the track's lines. */
typedef enum { LOCK_LAYOUT_COVER, LOCK_LAYOUT_FULL, LOCK_LAYOUT_CLOCK, LOCK_LAYOUT_COUNT } lock_layout_t;
typedef enum { LOCK_FONT_BOLD, LOCK_FONT_SERIF, LOCK_FONT_ROUNDED, LOCK_FONT_TALL, LOCK_FONT_COUNT } lock_font_t;
typedef enum { LOCK_DATE_LONG, LOCK_DATE_SHORT, LOCK_DATE_NONE, LOCK_DATE_COUNT } lock_date_t;
typedef enum { LOCK_COLOUR_TINT, LOCK_COLOUR_WHITE, LOCK_COLOUR_ACCENT, LOCK_COLOUR_COUNT } lock_colour_t;
typedef struct {
	bool on;
	lock_layout_t layout;
	lock_font_t font;
	lock_date_t date;
	lock_colour_t colour;
	int blur; /* FULL's reflection: 0 .. 100 */
} lock_prefs_t;
#define LOCK_BLUR_DEF 40

void lock_prefs_read(lock_prefs_t *out);      /* from prefs_get, defaults for unknown values */
void lock_prefs_write(const lock_prefs_t *p); /* the changed keys only */
void lock_time_text(int hour, int minute, bool h24, char *hm, size_t n, char *ampm, size_t an); /* "9:41" + "PM" */
/* The big clock's two lines: "09" and "41", or "9" and "41". */
void lock_big_text(int hour, int minute, bool h24, char *h, size_t hn, char *m, size_t mn);
void lock_date_text(lock_date_t f, int month, int day, int wday, char *buf, size_t n);
/* The layout that shows: the big clock where there is no cover to show (nothing loaded, or a track without one), and
 * where there is one but no time (clock), not the big clock without its digits. */
lock_layout_t lock_layout_shown(lock_layout_t chosen, bool cover, bool clock);

#endif
