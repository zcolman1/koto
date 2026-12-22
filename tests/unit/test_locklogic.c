#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "src/core/lang.h"
#include "src/core/prefs.h"
#include "src/ui/locklogic.h"
#include "tests/unit/test.h"

static void test_lock_date_translated(void) {
	char b[64];
	CHECK(lang_set("xx"));
	lock_date_text(LOCK_DATE_LONG, 1, 4, 0, b, sizeof b);
	CHECK(strstr(b, "W1") != NULL && strstr(b, "M1") != NULL && strstr(b, "Sunday") == NULL);
	lock_date_text(LOCK_DATE_SHORT, 1, 4, 0, b, sizeof b);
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
	CHECK(p.on && p.layout == LOCK_LAYOUT_COVER && p.font == LOCK_FONT_BOLD && p.date == LOCK_DATE_LONG &&
	      p.colour == LOCK_COLOUR_TINT && p.blur == LOCK_BLUR_DEF);
	/* junk reads as the default; only "0" is off */
	CHECK(prefs_set("lock.on", "yes") && prefs_set("lock.clock_style", "") &&
	      prefs_set("lock.layout", "Full") && prefs_set("lock.date_fmt", "x") && prefs_set("lock.colour", "red") &&
	      prefs_set("lock.full_blur", "101"));
	lock_prefs_read(&p);
	CHECK(p.on && p.layout == LOCK_LAYOUT_COVER && p.font == LOCK_FONT_BOLD && p.date == LOCK_DATE_LONG &&
	      p.colour == LOCK_COLOUR_TINT && p.blur == LOCK_BLUR_DEF);
	/* what older versions saved and is no more */
	const char *const gone[] = {"light", "regular", "mono"};
	for (int i = 0; i < 3; i++) {
		CHECK(prefs_set("lock.clock_style", gone[i]) && prefs_set("lock.date_fmt", "numeric"));
		lock_prefs_read(&p);
		CHECK(p.font == LOCK_FONT_BOLD && p.date == LOCK_DATE_LONG);
	}
	CHECK(prefs_set("lock.on", "0"));
	lock_prefs_read(&p);
	CHECK(!p.on);
	/* write, then read: every value */
	lock_prefs_t w = {.on = true, .layout = LOCK_LAYOUT_FULL, .font = LOCK_FONT_SERIF,
	                  .date = LOCK_DATE_SHORT, .colour = LOCK_COLOUR_ACCENT, .blur = 0};
	lock_prefs_write(&w);
	lock_prefs_read(&p);
	CHECK(p.on && p.layout == LOCK_LAYOUT_FULL && p.font == LOCK_FONT_SERIF && p.date == LOCK_DATE_SHORT &&
	      p.colour == LOCK_COLOUR_ACCENT && p.blur == 0);
	CHECK(strcmp(prefs_get("lock.clock_style", ""), "serif") == 0);
	w = (lock_prefs_t){.on = false, .layout = LOCK_LAYOUT_CLOCK, .font = LOCK_FONT_TALL, .date = LOCK_DATE_NONE,
	                   .colour = LOCK_COLOUR_WHITE, .blur = 100};
	lock_prefs_write(&w);
	lock_prefs_read(&p);
	CHECK(!p.on && p.layout == LOCK_LAYOUT_CLOCK && p.font == LOCK_FONT_TALL && p.date == LOCK_DATE_NONE &&
	      p.colour == LOCK_COLOUR_WHITE && p.blur == 100);
	char cmd[96];
	snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir);
	CHECK(system(cmd) == 0);
}

static void test_lock_big_text(void) {
	char h[8], m[8];
	lock_big_text(9, 5, true, h, sizeof h, m, sizeof m);
	CHECK(strcmp(h, "09") == 0 && strcmp(m, "05") == 0);
	lock_big_text(21, 41, false, h, sizeof h, m, sizeof m);
	CHECK(strcmp(h, "9") == 0 && strcmp(m, "41") == 0);
	lock_big_text(0, 0, false, h, sizeof h, m, sizeof m);
	CHECK(strcmp(h, "12") == 0 && strcmp(m, "00") == 0);
	lock_big_text(0, 0, true, h, sizeof h, m, sizeof m);
	CHECK(strcmp(h, "00") == 0);
}

static void test_lock_layout_shown(void) {
	for (int l = 0; l < LOCK_LAYOUT_COUNT; l++) {
		CHECK(lock_layout_shown((lock_layout_t)l, true, true) == (lock_layout_t)l);
		CHECK(lock_layout_shown((lock_layout_t)l, false, true) == LOCK_LAYOUT_CLOCK);
		CHECK(lock_layout_shown((lock_layout_t)l, true, false) != LOCK_LAYOUT_CLOCK);
	}
	CHECK(lock_layout_shown(LOCK_LAYOUT_FULL, true, false) == LOCK_LAYOUT_FULL);
}

void run_locklogic_tests(void) {
	RUN(test_lock_big_text);
	RUN(test_lock_layout_shown);
	RUN(test_lock_date_translated);
	RUN(test_lock_prefs_defaults);
}
