#include "src/device/volume.h"
#include "tests/unit/test.h"

/* The stock R1 low-gain ("MDB") curve: 0.5 dB a step from 100 down to 45,
 * 1 dB to 10, 2 dB to 5, 5 dB to 1, and 0 is mute. Raw is attenuation in
 * 0.5 dB units. */
static void test_volume_key_points_match_stock(void) {
	CHECK(volume_to_raw(0) == 255);
	CHECK(volume_to_raw(1) == 188);
	CHECK(volume_to_raw(4) == 158);
	CHECK(volume_to_raw(5) == 154);
	CHECK(volume_to_raw(9) == 138);
	CHECK(volume_to_raw(10) == 136);
	CHECK(volume_to_raw(20) == 116);
	CHECK(volume_to_raw(44) == 68);
	CHECK(volume_to_raw(45) == 67);
	CHECK(volume_to_raw(100) == 12);
}

static int step_at(int p) { return volume_to_raw(p - 1) - volume_to_raw(p); }

static void test_volume_step_sizes_per_band(void) {
	for (int p = 2; p <= 4; p++) CHECK(step_at(p) == 10); /* 5 dB */
	for (int p = 5; p <= 9; p++) CHECK(step_at(p) == 4);  /* 2 dB */
	for (int p = 10; p <= 44; p++) CHECK(step_at(p) == 2); /* 1 dB */
	for (int p = 45; p <= 100; p++) CHECK(step_at(p) == 1); /* 0.5 dB */
}

static void test_volume_clamps_out_of_range(void) {
	CHECK(volume_to_raw(-5) == 255);
	CHECK(volume_to_raw(101) == 12);
	CHECK(volume_to_raw(1000) == 12);
}

/* DSD gain compensation (D13): 2 raw steps a dB more attenuation, at most
 * 254, so it never mutes a level and never unmutes level 0 (Review Focus 5). */
static void test_volume_dsd_offset(void) {
	CHECK(volume_to_raw_offset(15, -6) == 138);
	CHECK(volume_to_raw_offset(1, -12) == 212);
	CHECK(volume_to_raw_offset(0, -12) == 255);
	CHECK(volume_to_raw_offset(15, 0) == 126);
	for (int p = 0; p <= 100; p++)
		for (int db = 0; db >= -12; db -= 2) {
			int raw = volume_to_raw_offset(p, db);
			CHECK(p == 0 ? raw == 255 : raw >= volume_to_raw(p) && raw <= 254);
		}
	/* Outside the steps: no offset, and never a boost. */
	CHECK(volume_to_raw_offset(15, 6) == 126);
	CHECK(volume_to_raw_offset(15, -3) == 126);
	CHECK(volume_to_raw_offset(15, -14) == 126);
}

/* What volume_set writes: the level with the stored offset. */
static void test_volume_set_applies_dsd_offset(void) {
	CHECK(volume_dsd_offset() == 0);
	volume_set_dsd_offset(-6);
	CHECK(volume_dsd_offset() == -6);
	CHECK(volume_to_raw_offset(15, volume_dsd_offset()) == 138);
	volume_set_dsd_offset(-7);
	CHECK(volume_dsd_offset() == 0);
	volume_set_dsd_offset(-12);
	CHECK(volume_dsd_offset() == -12);
	volume_set_dsd_offset(0);
	CHECK(volume_dsd_offset() == 0);
}

/* R10: a change of offset re-applies the level in force, not the user's: a
 * sleep fade has lowered it to 5 (raw 154) under a level of 15. */
static void test_volume_reapply_keeps_level_in_force(void) {
	volume_set_dsd_offset(0);
	CHECK(volume_raw_again() == -1 && volume_level() == -1); /* nothing set yet: nothing to write again */
	CHECK(volume_raw_for(15) == 126 && volume_level() == 15);
	CHECK(volume_raw_for(5) == 154);
	volume_set_dsd_offset(-6);
	CHECK(volume_raw_again() == 166);
	volume_set_dsd_offset(0);
	CHECK(volume_raw_again() == 154);
	CHECK(volume_raw_for(0) == 255);
	volume_set_dsd_offset(-12);
	CHECK(volume_raw_again() == 255); /* mute stays mute */
	volume_set_dsd_offset(0);
}

/* High gain: stock's HDB curve, the MDB curve 12 raw (6 dB) louder, never
 * below 0; mute stays mute, and the DSD offset adds on top. */
static void test_volume_high_gain_curve(void) {
	CHECK(volume_to_raw_gain(100, false) == 12 && volume_to_raw_gain(100, true) == 0);
	CHECK(volume_to_raw_gain(15, false) == 126 && volume_to_raw_gain(15, true) == 114);
	CHECK(volume_to_raw_gain(0, true) == 255 && volume_to_raw_gain(-3, true) == 255);
	CHECK(volume_to_raw_gain(1000, true) == 0);
	for (int p = 1; p <= 100; p++) CHECK(volume_to_raw_gain(p, true) == volume_to_raw(p) - 12);
	volume_set_high_gain(true);
	CHECK(volume_raw_for(15) == 114);
	volume_set_dsd_offset(-6);
	CHECK(volume_raw_again() == 126);
	CHECK(volume_raw_for(100) == 12);
	CHECK(volume_raw_for(0) == 255);
	volume_set_dsd_offset(0);
	CHECK(volume_raw_for(15) == 114);
	volume_set_high_gain(false);
	CHECK(volume_raw_again() == 126);
}

/* A sleep fade's attenuation goes on top of the curve and the DSD offset, at most 254; mute stays mute. */
static void test_volume_fade(void) {
	volume_set_fade(20);
	CHECK(volume_raw_for(15) == 146);
	volume_set_dsd_offset(-6);
	CHECK(volume_raw_again() == 158);
	volume_set_dsd_offset(0);
	volume_set_fade(200);
	CHECK(volume_raw_for(15) == 254);
	CHECK(volume_raw_for(0) == 255);
	volume_set_fade(-5);
	CHECK(volume_raw_for(15) == 126);
	volume_set_fade(0);
}

static int heard;
static void hear(void) {
	heard++;
}

/* The music's raw as ambient's Independent volume needs it: the level in force on the curve with the DSD offset, no
 * fade. Each raw worked out (so each volume_set and volume_reapply) calls the listener. */
static void test_volume_raw_music(void) {
	volume_on_change(hear);
	heard = 0;
	CHECK(volume_raw_for(15) == 126 && heard == 1);
	volume_set_fade(20);
	volume_set_dsd_offset(-6);
	CHECK(volume_raw_again() == 158 && heard == 2);
	CHECK(volume_raw_music() == 138);
	volume_set_high_gain(true);
	CHECK(volume_high_gain() && volume_raw_music() == 126);
	volume_set_high_gain(false);
	volume_set_dsd_offset(0);
	volume_set_fade(0);
	CHECK(volume_raw_music() == 126);
	volume_on_change(NULL);
	volume_raw_again();
	CHECK(heard == 2);
}

void run_volume_tests(void) {
	RUN(test_volume_key_points_match_stock);
	RUN(test_volume_step_sizes_per_band);
	RUN(test_volume_clamps_out_of_range);
	RUN(test_volume_dsd_offset);
	RUN(test_volume_set_applies_dsd_offset);
	RUN(test_volume_reapply_keeps_level_in_force);
	RUN(test_volume_high_gain_curve);
	RUN(test_volume_fade);
	RUN(test_volume_raw_music);
}
