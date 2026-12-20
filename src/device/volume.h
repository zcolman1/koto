#ifndef R1_DEVICE_VOLUME_H
#define R1_DEVICE_VOLUME_H

#include <stdbool.h>

/* Hardware volume. The card's "Left/Right Playback Volume" controls take an
 * integer 0-255 that is attenuation in 0.5 dB steps (0 = 0 dB, 255 = mute). */

/* Volume level 0-100 to raw attenuation, following the stock R1 low-gain
 * curve: 0.5 dB a step from 100 (-6 dB) down to 45, 1 dB to 10, 2 dB to 5,
 * 5 dB to 1 (-94 dB), and 0 is mute (255). Clamped to 0-100. Pure (volume.c). */
int volume_to_raw(int percent);

/* volume_to_raw, or with high the stock high-gain curve (the "HDB" gains):
 * the same bands 12 raw (6 dB) louder, never below 0, so level 100 is raw 0
 * (0 dB) and 15 is raw 114; 0 stays mute (255). Pure (volume.c). */
int volume_to_raw_gain(int percent, bool high);

/* volume_to_raw with a DSD track's extra attenuation of offset_db (0, -2 ...
 * -12; any other value counts as 0): raw 2 x offset_db more, at most 254, so
 * it only ever attenuates and never mutes a level that is not 0, which stays
 * mute (255). Pure (volume.c). */
int volume_to_raw_offset(int percent, int offset_db);

/* The offset volume_set applies (volume.c state, 0 at start): the app sets
 * R1_DSD_GAIN's while a DSD track plays and 0 otherwise, then applies it with
 * volume_reapply. A value outside 0, -2 ... -12 stores 0. */
void volume_set_dsd_offset(int offset_db);
int volume_dsd_offset(void);

/* The curve volume_set uses (volume.c state, off at start): high gain's while
 * on. The app sets it from audio.high_gain (off while a DAC mode owns the
 * DAC, which keeps the stock curve), then applies it with volume_reapply. */
void volume_set_high_gain(bool on);
bool volume_high_gain(void);

/* A sleep fade's extra attenuation, in half dB (volume.c state, 0 at start; a negative value counts as 0):
 * volume_raw_for and volume_raw_again add it after the DSD offset, at most 254 in all; mute stays mute. The
 * app sets it, then applies it with volume_reapply. */
void volume_set_fade(int hdb);

/* What volume_set and volume_reapply write (volume.c state, pure):
 * volume_raw_for keeps percent as the level in force and returns its raw on
 * the curve, with the offset; volume_raw_again returns the raw of the level
 * in force on the curve and with the offset as they are now, or -1 before
 * any level was set. volume_level is that level, or -1. */
int volume_raw_for(int percent);
int volume_raw_again(void);
int volume_level(void);

/* The raw of the level in force on the curve and with the DSD offset as they are now, without a sleep fade's
 * attenuation: the music's volume as ambient's Independent volume measures it (a fade still fades ambient). -1 before
 * any level was set. */
int volume_raw_music(void);

/* Ambient's lift (spec 2026-11-09): the music's raw (raw, with the DSD offset) made louder for ambient that is louder
 * than the music. boost: half dB less attenuation (Synchronised's level above 0; mute stays mute); to: a raw it is
 * raised to when quieter than that (Independent's step; 255 or less than 0: none; it lifts mute too). Never louder
 * than the curve's level 100 on high's curve (nor than raw, should raw be louder than that). Pure (volume.c). */
int volume_lifted(int raw, int boost, int to, bool high);
/* The lift volume_raw_for and volume_raw_again apply, before the fade (volume.c state; none at start: 0, 255). The
 * app sets it, then applies it with volume_reapply. volume_raw_music is without it. */
void volume_set_lift(int boost, int to);

/* fn (NULL: none) is called each time volume_raw_for or volume_raw_again works out a raw, so after each volume_set and
 * volume_reapply: whatever changed of the level, the curve, the offset or the fade, written or not. */
void volume_on_change(void (*fn)(void));

/* Writes volume_raw_for(percent) to both controls on mixer card "hw:0"
 * (volume_alsa.c, needs alsa-lib). False if the card or either control is
 * missing or the write fails. */
bool volume_set(int percent);

/* Writes the level last given to volume_set again, with the curve and the
 * offset as they are now (volume_raw_again): after a change of either, the
 * level in force stays, whoever set it (a sleep fade's lower level, say).
 * True, writing nothing, before any volume_set. */
bool volume_reapply(void);

/* Writes value (the CS43131's Digital Filter, 0-4) to the "Digital Filter"
 * control on "hw:0" (volume_alsa.c). False, logged, when the card or the
 * control is missing or the write fails. The host records it and writes
 * nothing. dac_filter_last: the last value written (recorded), -1 for none. */
bool dac_filter_set(int value);
int dac_filter_last(void);

#endif
