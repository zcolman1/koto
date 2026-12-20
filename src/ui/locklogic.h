/* The lock screen's pure logic (spec 6c): its prefs, the clock and date text. No LVGL. */
#ifndef R1_UI_LOCKLOGIC_H
#define R1_UI_LOCKLOGIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum { LOCK_FONT_LIGHT, LOCK_FONT_REGULAR, LOCK_FONT_BOLD, LOCK_FONT_MONO, LOCK_FONT_SERIF } lock_font_t;
typedef enum { LOCK_POS_LEFT, LOCK_POS_CENTRE, LOCK_POS_RIGHT } lock_pos_t;
typedef enum { LOCK_DATE_LONG, LOCK_DATE_SHORT, LOCK_DATE_NUMERIC, LOCK_DATE_NONE } lock_date_t;
typedef enum { LOCK_COLOUR_TINT, LOCK_COLOUR_WHITE, LOCK_COLOUR_ACCENT } lock_colour_t;
typedef struct {
	bool on;
	lock_font_t font;
	lock_pos_t pos;
	lock_date_t date;
	lock_colour_t colour;
} lock_prefs_t;

void lock_prefs_read(lock_prefs_t *out);      /* from prefs_get, defaults for unknown values */
void lock_prefs_write(const lock_prefs_t *p); /* the changed keys only */
void lock_time_text(int hour, int minute, bool h24, char *hm, size_t n, char *ampm, size_t an); /* "9:41" + "PM" */
void lock_date_text(lock_date_t f, int year, int month, int day, int wday, char *buf, size_t n);
int32_t lock_block_x(lock_pos_t p, int32_t block_w); /* KIT_MARGIN, centred, or right-aligned */

#endif
