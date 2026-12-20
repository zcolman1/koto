#include "src/app/amblogic.h"
#include "src/device/volume.h"
#include "src/engine/ambient.h"
#include "test.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static char **names_of(const char *const *list, size_t n) {
	char **v = malloc(n * sizeof *v);
	for (size_t i = 0; i < n; i++) v[i] = strdup(list[i]);
	return v;
}

static void free_names(char **v, size_t n) {
	for (size_t i = 0; i < n; i++) free(v[i]);
	free(v);
}

static void test_amb_files_pick(void) {
	static const char *const list[] = {"b.flac", "A.mp3", ".hidden.wav", "x.dsf", "notes.txt", "c.opus", "y.DFF"};
	char **v = names_of(list, 7);
	size_t k = amb_files_pick(v, 7);
	CHECK(k == 3);
	CHECK(k == 3 && strcmp(v[0], "A.mp3") == 0 && strcmp(v[1], "b.flac") == 0 && strcmp(v[2], "c.opus") == 0);
	free_names(v, k); /* the rest were freed */
	CHECK(amb_files_pick(NULL, 0) == 0);
}

static void test_amb_files_pick_cap(void) {
	char **v = malloc(60 * sizeof *v);
	for (int i = 0; i < 60; i++) { /* backwards, and in mixed case */
		char b[32];
		snprintf(b, sizeof b, "%s%02d.flac", i % 2 ? "S" : "s", 59 - i);
		v[i] = strdup(b);
	}
	size_t k = amb_files_pick(v, 60);
	CHECK(k == AMB_MAX_FILES);
	bool sorted = true, first = true;
	for (size_t i = 0; i < k; i++) {
		char want[32];
		snprintf(want, sizeof want, "s%02zu.flac", i);
		if (strcasecmp(v[i], want) != 0) first = false;
		if (i && strcasecmp(v[i - 1], v[i]) > 0) sorted = false;
	}
	CHECK(sorted && first);
	free_names(v, k);
}

static void test_amb_level_parse(void) {
	CHECK(amb_level_parse("-18") == -18);
	CHECK(amb_level_parse("-41") == -40);
	CHECK(amb_level_parse("5") == 5);
	CHECK(amb_level_parse("20") == 12);
	CHECK(amb_level_parse("x") == -18);
	CHECK(amb_level_parse(NULL) == -18);
	CHECK(amb_level_parse("") == -18);
	CHECK(amb_level_parse("-21") == -21);
	CHECK(amb_level_parse("-3x") == -18);
}

static void test_amb_volume_parse(void) {
	CHECK(amb_volume_parse("12", 30) == 12);
	CHECK(amb_volume_parse("0", 30) == 0);
	CHECK(amb_volume_parse("100", 30) == 100);
	CHECK(amb_volume_parse("140", 30) == 100);
	CHECK(amb_volume_parse("-3", 30) == 0);
	CHECK(amb_volume_parse("x", 30) == 30);
	CHECK(amb_volume_parse("12x", 30) == 30);
	CHECK(amb_volume_parse("", 30) == 30);
	CHECK(amb_volume_parse(NULL, 30) == 30);
}

/* Raw is half dB: a gain is a difference in tenths. Ambient louder than the music lifts the hardware to it and turns
 * the music down by as much (spec 2026-11-09). */
static void test_amb_plan(void) {
	amb_plan_t p;
	/* Independent, quieter than the music: no lift, ambient down. */
	amb_plan(40, true, 0, 60, false, true, &p);
	CHECK(p.hw == 40 && p.to == 60 && p.boost == 0 && p.music_db10 == 0 && p.amb_db10 == -100);
	amb_plan(41, true, 0, 60, false, true, &p);
	CHECK(p.hw == 41 && p.music_db10 == 0 && p.amb_db10 == -95);
	/* Independent, louder: the hardware at ambient's, the music down. */
	amb_plan(60, true, 0, 40, false, true, &p);
	CHECK(p.hw == 40 && p.music_db10 == -100 && p.amb_db10 == 0);
	/* The music muted: ambient alone at its step. */
	amb_plan(255, true, 0, 60, false, true, &p);
	CHECK(p.hw == 60 && p.music_db10 == AMB_GAIN_MIN_DB * 10 && p.amb_db10 == 0);
	/* Step 0: silent, no lift. */
	amb_plan(40, true, 0, 255, false, true, &p);
	CHECK(p.hw == 40 && p.music_db10 == 0 && p.amb_db10 == AMB_GAIN_MIN_DB * 10);
	/* Never louder than the curve's top: 12 low gain, 0 high gain. */
	amb_plan(60, true, 0, 0, false, true, &p);
	CHECK(p.hw == 12 && p.music_db10 == -240 && p.amb_db10 == 0);
	amb_plan(60, true, 0, 0, true, true, &p);
	CHECK(p.hw == 0 && p.music_db10 == -300 && p.amb_db10 == 0);
	/* Synchronised under the music: as before. */
	amb_plan(62, false, -18, 0, false, true, &p);
	CHECK(p.hw == 62 && p.boost == 0 && p.to == 255 && p.music_db10 == 0 && p.amb_db10 == -180);
	/* Synchronised above it: the hardware up by the level, the music down by it. */
	amb_plan(62, false, 6, 0, false, true, &p);
	CHECK(p.hw == 50 && p.boost == 12 && p.music_db10 == -60 && p.amb_db10 == 0);
	amb_plan(20, false, 12, 0, false, true, &p); /* the top holds it: 4 dB of 12 */
	CHECK(p.hw == 12 && p.music_db10 == -40 && p.amb_db10 == 0);
	amb_plan(255, false, 6, 0, false, true, &p); /* the music muted: ambient too */
	CHECK(p.hw == 255 && p.amb_db10 == AMB_GAIN_MIN_DB * 10);
	/* No lift (Bluetooth): held at the music's level. */
	amb_plan(60, true, 0, 40, false, false, &p);
	CHECK(p.hw == 60 && p.to == 255 && p.music_db10 == 0 && p.amb_db10 == 0);
	amb_plan(62, false, 6, 0, false, false, &p);
	CHECK(p.hw == 62 && p.boost == 0 && p.music_db10 == 0 && p.amb_db10 == 0);
	/* The music's volume not known. */
	amb_plan(-1, false, -18, 0, false, true, &p);
	CHECK(p.hw == -1 && p.music_db10 == 0 && p.amb_db10 == -180);
}

static void test_volume_lifted(void) {
	CHECK(volume_lifted(62, 0, 255, false) == 62);
	CHECK(volume_lifted(62, 12, 255, false) == 50);
	CHECK(volume_lifted(62, 0, 40, false) == 40);
	CHECK(volume_lifted(62, 0, 80, false) == 62);
	CHECK(volume_lifted(255, 12, 255, false) == 255); /* mute stays mute under a boost */
	CHECK(volume_lifted(255, 0, 40, false) == 40);    /* but not under a step */
	CHECK(volume_lifted(20, 40, 255, false) == 12);
	CHECK(volume_lifted(20, 40, 255, true) == 0);
	CHECK(volume_lifted(5, 0, 0, false) == 5); /* never louder than raw that is past the top already */
}

/* The music at 50 (raw 62; high gain's 50) and the default -18 dB: raw 98, step 29 on either curve. */
static void test_amb_step_for(void) {
	CHECK(volume_to_raw_gain(29, false) == 98);
	CHECK(amb_step_for(62, -18, false) == 29);
	CHECK(amb_step_for(50, -18, true) == 29);
	CHECK(amb_step_for(62, 0, false) == 50);
	CHECK(amb_step_for(12, -40, false) == 32);  /* 68 + 12 x 2 = 92 */
	CHECK(amb_step_for(0, 0, true) == 100);
	CHECK(amb_step_for(97, 0, false) == 30);    /* between 30 (96) and 29 (98): the louder */
	CHECK(amb_step_for(188, -18, false) == 1);  /* past the curve's end: 1, not mute */
	CHECK(amb_step_for(255, -18, false) == 1);
}

static void test_amb_level_for(void) {
	CHECK(amb_level_for(62, 29, false) == -18);
	CHECK(amb_level_for(50, 29, true) == -18);
	CHECK(amb_level_for(62, 30, false) == -17);
	CHECK(amb_level_for(63, 29, false) == -18); /* -17.5: the quieter */
	CHECK(amb_level_for(62, 60, false) == 5);   /* louder than the music: above 0 */
	CHECK(amb_level_for(62, 61, false) == 5);   /* 5.5: the quieter */
	CHECK(amb_level_for(255, 60, false) == 12); /* the music muted: clamped */
	CHECK(amb_level_for(12, 1, false) == -40);  /* -88: clamped */
	CHECK(amb_level_for(62, 0, false) == -40);  /* mute */
}

/* Level to step and back is within one step's dB, for every music level on either curve, wherever the target lies
 * on the curve; step to level and back is within one step, wherever the level is not clamped. */
static void test_amb_round_trip(void) {
	bool there = true, back = true;
	for (int h = 0; h < 2; h++)
		for (int m = 1; m <= 100; m++) {
			int raw = volume_to_raw_gain(m, h);
			for (int db = AMB_LEVEL_MIN; db <= AMB_LEVEL_MAX; db++) {
				if (raw - 2 * db > volume_to_raw_gain(1, h)) continue; /* past the curve's quiet end */
				if (raw - 2 * db < volume_to_raw_gain(100, h)) continue; /* past its loud end */
				int step = amb_step_for(raw, db, h), again = amb_level_for(raw, step, h);
				int span = step > 1 ? volume_to_raw_gain(step - 1, h) - volume_to_raw_gain(step, h) : 10;
				if (step < 100 && volume_to_raw_gain(step, h) - volume_to_raw_gain(step + 1, h) > span)
					span = volume_to_raw_gain(step, h) - volume_to_raw_gain(step + 1, h);
				if (2 * abs(again - db) > span + 1) {
					if (there) fprintf(stderr, "music %d%s, %d dB: step %d, %d dB\n", m, h ? " high" : "", db, step,
							again);
					there = false;
				}
			}
			for (int step = 1; step <= 100; step++) {
				int d = raw - volume_to_raw_gain(step, h);
				if (d > 2 * AMB_LEVEL_MAX || d < 2 * AMB_LEVEL_MIN) continue; /* clamped */
				int again = amb_step_for(raw, amb_level_for(raw, step, h), h);
				if (abs(again - step) > 1) {
					if (back) fprintf(stderr, "music %d%s, step %d: step %d\n", m, h ? " high" : "", step, again);
					back = false;
				}
			}
		}
	CHECK(there);
	CHECK(back);
}

void run_amblogic_tests(void) {
	RUN(test_amb_files_pick);
	RUN(test_amb_files_pick_cap);
	RUN(test_amb_level_parse);
	RUN(test_amb_volume_parse);
	RUN(test_amb_plan);
	RUN(test_volume_lifted);
	RUN(test_amb_step_for);
	RUN(test_amb_level_for);
	RUN(test_amb_round_trip);
}
