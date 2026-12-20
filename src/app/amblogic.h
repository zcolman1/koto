/* The pure rules of ambient sounds (ambient.c uses them), apart from it so that the unit tests can link them. */
#ifndef R1_AMBLOGIC_H
#define R1_AMBLOGIC_H

#include <stdbool.h>
#include <stddef.h>

#define AMB_DIR "Ambient" /* the card's folder of sounds, at its root */
#define AMB_MAX_FILES 50
#define AMB_LEVEL_MIN (-40)
#define AMB_LEVEL_MAX 12 /* above 0, ambient is louder than the music: the volume is lifted (spec 2026-11-09) */
#define AMB_LEVEL_DEFAULT (-18)

/* Keeps the names a sound may come from (decoder_supported_path, not .dsf/.dff, not starting with '.'), sorted with
 * strcasecmp, at most AMB_MAX_FILES; frees the rest; returns how many are kept (names[0..k)). */
size_t amb_files_pick(char **names, size_t n);
/* A file's name without its extension: "Rain on a tent.flac" -> "Rain on a tent". NULL gives "". */
void amb_display_name(const char *file, char *out, size_t n);
/* The level pref in dB, clamped to [-40, 12]; NULL or junk: -18. */
int amb_level_parse(const char *pref);

/* Ambient's volume (spec 2026-11-02 section 5, the lift: spec 2026-11-09). Synchronised: the volume keys move music
 * and ambient together, and the level is ambient's loudness next to the music. Independent: ambient has its own step,
 * 0-100 on the volume's curve, and the volume keys move only the music. A raw is a level's attenuation on the curve in
 * half dB (volume_to_raw_gain; 255 mute). Ambient louder than the music lifts the hardware volume to it and turns the
 * music down by as much, digitally, so that no digital gain is above 0 dB. */
#define AMB_STEP_FALLBACK 10 /* ambient.volume when it is junk and the music's volume is not known */

/* ambient.volume_mode: true for "independent"; anything else (NULL, junk, "synced") is Synchronised. */
bool amb_mode_parse(const char *pref);
/* ambient.volume, clamped to 0-100; NULL or junk: fallback. */
int amb_volume_parse(const char *pref, int fallback);
/* What plays for ambient under the music at music_raw (-1: not known): the hardware raw (hw, sleep fade aside;
 * volume_lifted of music_raw with boost and to), the lift that gives it (volume_set_lift's boost and to), and the
 * digital gains in tenths of a dB, each at most 0 (AMB_GAIN_MIN_DB x 10: silent). Synchronised: ambient at
 * music_raw - 2 x level_db, silent with the music muted, boost 2 x level_db above 0. Independent: ambient at
 * step_raw (255: silent), to step_raw. lift false (Bluetooth): none, ambient held at the music's level. With
 * music_raw not known: no lift, the music at 0 dB and ambient at the level (at most 0 dB). */
typedef struct {
	int hw, boost, to;
	int music_db10, amb_db10;
} amb_plan_t;
void amb_plan(int music_raw, bool independent, int level_db, int step_raw, bool high, bool lift, amb_plan_t *out);
/* The step (1-100, on the curve high gives) whose raw is nearest music_raw - 2 x level_db: a level as a step. Ties go
 * to the louder; never 0, which would mute. */
int amb_step_for(int music_raw, int level_db, bool high);
/* The level that sounds as step does next to the music at music_raw: (music_raw - the step's raw) / 2 dB, halves to
 * the quieter, clamped to [-40, 12]. */
int amb_level_for(int music_raw, int step, bool high);

#endif
