#include "src/device/volume.h"

/* The stock R1 low-gain curve (the "MDB" gains in the stock firmware's
 * /usr/resource/ot_devices.json), written as the bands it is made of rather
 * than as a table: fine steps at the top of the scale, coarse at the bottom.
 * Raw is attenuation in 0.5 dB units.
 *
 *   100 .. 45   0.5 dB a step   raw 12 .. 67   (-6 dB at 100)
 *    44 .. 10   1 dB a step     raw 68 .. 136
 *     9 .. 5    2 dB a step     raw 138 .. 154
 *     4 .. 1    5 dB a step     raw 158 .. 188 (-94 dB at 1)
 *     0         mute            raw 255
 *
 * The curve itself is pure and lives apart from volume_set so the unit tests
 * link it without alsa-lib. */
int volume_to_raw(int percent) {
	if (percent <= 0) return 255;
	if (percent > 100) percent = 100;
	if (percent >= 45) return 12 + (100 - percent);
	if (percent >= 10) return 68 + (44 - percent) * 2;
	if (percent >= 5) return 138 + (9 - percent) * 4;
	return 158 + (4 - percent) * 10;
}

/* Stock's HDB gains are its MDB gains 12 raw less (0 at 100, the least
 * attenuation the controls have), so the curve is the same bands raised. */
int volume_to_raw_gain(int percent, bool high) {
	int raw = volume_to_raw(percent);
	if (!high || raw == 255) return raw;
	return raw > 12 ? raw - 12 : 0;
}

/* Whether offset_db is one of DSD gain compensation's steps, 0 to -12 dB. */
static bool dsd_step(int offset_db) {
	return offset_db <= 0 && offset_db >= -12 && offset_db % 2 == 0;
}

/* raw with the DSD offset: more attenuation, at most 254; mute stays mute. */
static int with_offset(int raw, int offset_db) {
	if (raw == 255 || !dsd_step(offset_db)) return raw;
	raw -= 2 * offset_db;
	return raw > 254 ? 254 : raw;
}

int volume_to_raw_offset(int percent, int offset_db) {
	return with_offset(volume_to_raw(percent), offset_db);
}

static int dsd_offset; /* the app's thread only */

void volume_set_dsd_offset(int offset_db) {
	dsd_offset = dsd_step(offset_db) ? offset_db : 0;
}

int volume_dsd_offset(void) {
	return dsd_offset;
}

static bool high_gain; /* the app's thread only */

void volume_set_high_gain(bool on) {
	high_gain = on;
}

bool volume_high_gain(void) {
	return high_gain;
}

static int fade; /* the app's thread only */

void volume_set_fade(int hdb) {
	fade = hdb > 0 ? hdb : 0;
}

int volume_lifted(int raw, int boost, int to, bool high) {
	int h = raw;
	if (boost > 0 && h != 255) h -= boost;
	if (to >= 0 && to < h) h = to;
	int top = volume_to_raw_gain(100, high);
	if (h < top) h = raw < top ? raw : top; /* never louder than the curve's top, nor than raw when that is louder */
	return h;
}

static int lift_boost, lift_to = 255; /* the app's thread only */

void volume_set_lift(int boost, int to) {
	lift_boost = boost > 0 ? boost : 0;
	lift_to = to >= 0 && to < 255 ? to : 255;
}

/* percent's raw: the curve, the DSD offset, ambient's lift, then the fade, at most 254; mute stays mute. */
static int raw_of(int percent) {
	int raw = volume_lifted(with_offset(volume_to_raw_gain(percent, high_gain), dsd_offset), lift_boost, lift_to,
							high_gain);
	if (raw == 255 || !fade) return raw;
	raw += fade;
	return raw > 254 ? 254 : raw;
}

static int level = -1; /* the last volume_set's; the app's thread only */
static void (*listener)(void); /* the app's thread only */

void volume_on_change(void (*fn)(void)) {
	listener = fn;
}

int volume_raw_for(int percent) {
	level = percent;
	int raw = raw_of(percent);
	if (listener) listener();
	return raw;
}

int volume_raw_again(void) {
	if (level < 0) return -1;
	int raw = raw_of(level);
	if (listener) listener();
	return raw;
}

int volume_raw_music(void) {
	return level < 0 ? -1 : with_offset(volume_to_raw_gain(level, high_gain), dsd_offset);
}

int volume_level(void) {
	return level;
}
