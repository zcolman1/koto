#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "src/core/lang.h"
#include "src/core/prefs.h"
#include "src/ui/kit.h"
#include "src/ui/locklogic.h"
#include "tests/unit/test.h"

static void test_lock_date_translated(void) {
	char b[64];
	CHECK(lang_set("xx"));
	lock_date_text(LOCK_DATE_LONG, 2026, 1, 4, 0, b, sizeof b);
	CHECK(strstr(b, "W1") != NULL && strstr(b, "M1") != NULL && strstr(b, "Sunday") == NULL);
	lock_date_text(LOCK_DATE_SHORT, 2026, 1, 4, 0, b, sizeof b);
	CHECK(strstr(b, "w1.") != NULL && strstr(b, "m1.") != NULL && strstr(b, "Jan") == NULL);
	CHECK(lang_set("en"));
}

static void make_dir(char *dir) {
	strcpy(dir, "/tmp/r1lockXXXXXX");
	CHECK(mkdtemp(dir) != NULL);
}

static void test_lock_prefs_defaults(void) {
	char dir[64];
	make_dir(dir);
	CHECK(prefs_load(dir));
	lock_prefs_t p;
	lock_prefs_read(&p);
	CHECK(p.on && p.font == LOCK_FONT_LIGHT && p.pos == LOCK_POS_CENTRE && p.date == LOCK_DATE_LONG &&
	      p.colour == LOCK_COLOUR_TINT);
	/* junk reads as the default; only "0" is off */
	CHECK(prefs_set("lock.on", "yes") && prefs_set("lock.clock_style", "") &&
	      prefs_set("lock.clock_pos", "Left") && prefs_set("lock.date_fmt", "x") && prefs_set("lock.colour", "red"));
	lock_prefs_read(&p);
	CHECK(p.on && p.font == LOCK_FONT_LIGHT && p.pos == LOCK_POS_CENTRE && p.date == LOCK_DATE_LONG &&
	      p.colour == LOCK_COLOUR_TINT);
	CHECK(prefs_set("lock.on", "0"));
	lock_prefs_read(&p);
	CHECK(!p.on);
	/* write, then read: every value */
	lock_prefs_t w = {.on = true, .font = LOCK_FONT_SERIF, .pos = LOCK_POS_RIGHT,
	                  .date = LOCK_DATE_NUMERIC, .colour = LOCK_COLOUR_ACCENT};
	lock_prefs_write(&w);
	lock_prefs_read(&p);
	CHECK(p.on && p.font == LOCK_FONT_SERIF && p.pos == LOCK_POS_RIGHT && p.date == LOCK_DATE_NUMERIC &&
	      p.colour == LOCK_COLOUR_ACCENT);
	CHECK(strcmp(prefs_get("lock.clock_style", ""), "serif") == 0);
	w = (lock_prefs_t){.on = false, .font = LOCK_FONT_MONO, .pos = LOCK_POS_LEFT, .date = LOCK_DATE_NONE,
	                   .colour = LOCK_COLOUR_WHITE};
	lock_prefs_write(&w);
	lock_prefs_read(&p);
	CHECK(!p.on && p.font == LOCK_FONT_MONO && p.pos == LOCK_POS_LEFT && p.date == LOCK_DATE_NONE &&
	      p.colour == LOCK_COLOUR_WHITE);
	char cmd[96];
	snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir);
	CHECK(system(cmd) == 0);
}

void run_locklogic_tests(void) {
	RUN(test_lock_date_translated);
	RUN(test_lock_prefs_defaults);
}
