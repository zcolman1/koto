#ifndef R1_ENGINE_DSP_H
#define R1_ENGINE_DSP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "src/decoders/tags.h"

/* DSP settings: ReplayGain, preamp, a ten-slot parametric EQ, balance and
 * speed, with their validation, text form and presets. */

#define DSP_EQ_BANDS 10

/* Maximum input frames per call when the speed stage is enabled. */
#define DSP_MAX_FRAMES 4096

typedef enum { DSP_EQ_PEAK, DSP_EQ_LOW_SHELF, DSP_EQ_HIGH_SHELF } dsp_eq_type_t;

/* hz 20..20000, gain_tdb -120..+120 (tenths of a dB), q_x100 10..1000
 * (hundredths). A disabled slot keeps valid parameters, so enabling it again
 * always works. */
typedef struct {
	bool enabled;
	dsp_eq_type_t type;
	uint16_t hz;
	int16_t gain_tdb;
	uint16_t q_x100;
} dsp_eq_band_t;

typedef struct {
	bool enabled; /* the master switch; the slots keep their values when off */
	dsp_eq_band_t bands[DSP_EQ_BANDS];
} dsp_eq_settings_t;

/* Master off, every slot disabled: peak, 0 dB, Q 1.41, at 31 62 125 250 500
 * 1000 2000 4000 8000 16000 Hz (editable defaults). */
dsp_eq_settings_t dsp_eq_neutral(void);

typedef enum { RG_OFF, RG_TRACK, RG_ALBUM } rg_mode_t;

typedef struct {
	rg_mode_t rg;
	int16_t preamp_tdb;    /* -120..+120, tenths of a dB: a boost on top of a track's ReplayGain, a cut for every track */
	dsp_eq_settings_t eq;
	int8_t balance_db;     /* -20..+20 */
	uint16_t speed_x100;   /* 50..300, multiples of 5 */
	bool eq_headroom;      /* true: the EQ stage cuts by the EQ's headroom where that cuts more than the preamp; false
							* (the app's, 2026-11-14): by the preamp's cut alone, so an EQ that boosts can clip */
} dsp_settings_t;

/* ReplayGain off, preamp and balance 0, speed 100, neutral EQ, the EQ's headroom on. */
dsp_settings_t dsp_settings_neutral(void);

/* Whether every field is in range (disabled slots too). Does not modify s. */
bool dsp_settings_valid(const dsp_settings_t *s);

/* Parses the text form: separated by spaces, tabs or newlines, in any order,
 * each key at most once,
 *   rg=off|track|album  preamp=<dB, one decimal>  balance=<int>
 *   speed=<x.xx>  eq=off|custom|<preset>  peq=<filter>;<filter>...  headroom=on|off
 * where a filter is enabled:type:hz:gain_db:Q (enabled 0|1, type peak|ls|hs,
 * no whitespace, decimal points whatever the locale, gain to 0.1 dB, Q to
 * 0.01). One to ten filters fill slots from 0; the rest stay neutral. peq
 * alone means eq=custom; custom needs peq; eq=off with peq keeps the filters
 * with the master off; a preset name with peq is an error. Keys not given
 * stay neutral. False, with *s untouched, on anything else. */
bool dsp_settings_parse(const char *text, dsp_settings_t *s);

/* Writes the canonical text form of s. Returns the length needed without the
 * NUL (as snprintf), NUL-terminates when n > 0, and returns -1 for invalid
 * settings. A preset is named only when every field matches it; otherwise the
 * EQ is eq=custom (or eq=off when bypassed) with all ten slots, and neutral
 * EQ is eq=off; headroom=off comes last, and only when off. Round-trips through dsp_settings_parse. */
int dsp_settings_format(const dsp_settings_t *s, char *buf, size_t n);

/* The ten filters of eq as peq= text ("1:peak:105:5.5:0.70;..."); snprintf's contract; -1 if invalid. */
int dsp_eq_format_filters(const dsp_eq_settings_t *eq, char *buf, size_t n);
/* Parses that text (one to ten filters, the rest neutral) into eq's bands; eq->enabled untouched; false: eq untouched. */
bool dsp_eq_parse_filters(const char *text, dsp_eq_settings_t *eq);
/* The response of eq's effective filters (as the engine runs them at rate) at each of hz[0..n), in dB, before headroom.
 * The master is taken as given: off, or nothing effective, is 0 dB everywhere; so are settings, or a rate (rounded to
 * whole Hz), that dsp_configure refuses. The engine's own coefficients, not a copy. */
void dsp_eq_response(const dsp_eq_settings_t *eq, double rate, const double *hz, double *db_out, size_t n);
/* The engine's automatic headroom for eq at rate, in dB (<= 0), as dsp_gain_db adds it (in double, not float); 0 when
 * nothing is effective, and for what dsp_configure refuses. */
double dsp_eq_headroom_db(const dsp_eq_settings_t *eq, double rate);

typedef struct {
	const char *name;
	dsp_eq_settings_t eq;
} dsp_preset_t;

extern const dsp_preset_t dsp_presets[];
extern const size_t dsp_preset_count;

/* --- the chain ---------------------------------------------------------- */

/* Stereo, left-justified int32 in and out. Per frame: s32 -> float (/2^31),
 * ReplayGain and the preamp's boost times balance (one gain per channel), the
 * EQ with its automatic headroom or the preamp's cut, [speed], float -> s32
 * (saturating, no dither: pcm_quantize does that).
 *
 * The preamp: a boost (> 0) is ReplayGain's, for a tagged track with
 * ReplayGain on only, before the peak's cap. A cut (< 0) applies to every
 * track, ReplayGain or not, in the EQ's place: the EQ stage's gain is the
 * EQ's headroom or the cut, whichever cuts more, never both. A cut at
 * least as deep as an EQ's headroom keeps the gain the same with that EQ,
 * another one under the cut, or none; an EQ that needs more still gets it.
 *
 * The EQ: RBJ cookbook biquads (Q-based alpha for all three types), double
 * coefficients and Direct Form 1 state per channel, in slot order, each
 * filter run over the block in turn. A slot is
 * effective when the master and the slot are on, its gain is not 0 and its
 * frequency is below 0.45 x the rate; only effective slots run or count
 * towards the headroom, -(peak + 0.1) dB of the combined response's estimated
 * maximum when that is above 0 dB. A change of the preamp's cut is an EQ
 * change (it fades), a change of its boost a gain change (it ramps).
 *
 * EQ changes at an unchanged rate crossfade linearly over ceil(0.020 x rate)
 * frames between the old and new EQ outputs, each with its own headroom. A
 * slot of the new EQ keeps its filter history when it is effective before and
 * after with the same type; others start from silence. A change arriving
 * during a fade waits until that fade ends (only the newest is kept). The
 * first configuration, a rate change and dsp_reset install the latest EQ
 * directly.
 *
 * ReplayGain, preamp and balance changes at an unchanged rate ramp the
 * per-channel gain (ReplayGain times balance) linearly over the same
 * ceil(0.020 x rate) frames, from the next dsp_process; a change during a
 * ramp starts a new one from the gain reached. The first configuration, a
 * rate change, dsp_set_gain (a new track's tags) and dsp_reset install the
 * target directly.
 *
 * Speed (at any speed but 1): sonic (vendored), quality 0, pitch preserved,
 * the last stage before s32. sonic works in 16 bits inside, so a speed other
 * than 1 has 16-bit resolution, and samples beyond full scale are clipped
 * before it. It holds input back (under 2 x rate / 65 frames), so output
 * lags input; a change of speed or rate drops what it holds and starts a
 * new stage, while the EQ runs on. */
typedef struct dsp dsp_t;

/* Neutral until configured. NULL when out of memory. */
dsp_t *dsp_create(void);
void dsp_destroy(dsp_t *d);

/* Validates, then computes coefficients and headroom (never per sample),
 * and at a new speed or rate sets up the speed stage (it allocates here, so
 * that dsp_process, dsp_flush and dsp_reset never do). False, with the old
 * configuration and state intact, on invalid settings, a zero rate, a filter
 * whose normalized coefficients are not finite or not stable, or no memory.
 * Speed != 1 requires rate >= 8000: below that sonic can round a pitch
 * operation to zero frames and stop consuming input.
 * The same rate and settings change nothing: call it at every track load. */
bool dsp_configure(dsp_t *d, uint32_t rate, const dsp_settings_t *s);

/* The track's ReplayGain tags; NULL for an untagged track. A gain they change
 * is installed at once, with no ramp (a running one, should they change
 * nothing, goes on). */
void dsp_set_gain(dsp_t *d, const media_gain_t *g);

/* False when the whole chain is the identity for this track and no EQ fade or
 * gain ramp is running or waiting: dsp_process would copy its input, so the
 * caller can keep the samples bit-perfect. True through a fade to a neutral
 * EQ or a ramp to unity gain, and always at a speed other than 1. */
bool dsp_active(const dsp_t *d);

/* The configured target's ReplayGain + the preamp's boost (after clipping
 * prevention, at most +24 dB) plus the EQ stage's gain (the EQ's headroom or
 * the preamp's cut, whichever cuts more), in dB. During a fade or a ramp, the target's. */
float dsp_gain_db(const dsp_t *d);

/* The most frames dsp_process writes for in_frames frames in: in_frames at
 * speed 1, else ceil(in_frames / speed) plus the most the speed stage can add
 * from what it holds back (dsp_max_out(d, 0)). Returns -1 for negative input,
 * more than DSP_MAX_FRAMES at speed != 1, or a reported sonic failure. */
long dsp_max_out(const dsp_t *d, long in_frames);

/* dsp_max_out's largest value for in_frames at any speed and rate (sonic's
 * clamped maximum rate at 0.5x), so that a caller can size its buffers once,
 * before any rate is known; with 0, it bounds dsp_flush. -1 for negative
 * input or more than DSP_MAX_FRAMES. */
long dsp_max_out_any(long in_frames);

/* Input frames the speed stage holds that it has made no output from yet:
 * 0 at speed 1, after dsp_flush or dsp_reset, and at a new speed. The frames
 * fed less this is where the input behind the output made so far ends (sonic
 * maps output to input a pitch period at a time, so only to within one or
 * two of its periods, rate / 65 frames each). After a sonic failure it is
 * what the stage last held. */
long dsp_pending(const dsp_t *d);

/* Processes frames stereo frames. in == out is allowed at speed 1 only; at
 * any other speed frames must be <= DSP_MAX_FRAMES (split larger blocks).
 * Returns the frames written (at a speed other than 1, from 0 to
 * dsp_max_out). Returns -1, with the state unchanged, for negative frames,
 * too many frames, in == out at speed != 1, or cap < dsp_max_out(d, frames).
 * Also returns -1 once sonic has reported a failure (state may have changed);
 * dsp_process and dsp_flush then keep returning -1 until a successful
 * dsp_configure. sonic can swallow its own allocation errors, so the speed
 * stage preallocates and its calls are bounded, instead of recovering. */
long dsp_process(dsp_t *d, const int32_t *in, long frames, int32_t *out, long cap);

/* Writes what the chain still holds at the end of a stream (none at speed
 * 1), leaving the speed stage empty. Returns the frames written. Returns -1,
 * with nothing lost, when cap < dsp_max_out(d, 0), and -1 after a sonic
 * failure, as dsp_process does. */
long dsp_flush(dsp_t *d, int32_t *out, long cap);

/* Forgets the filter (and speed) state and installs the latest EQ and gain
 * without a fade or ramp: for a seek, a pause or a non-gapless track change.
 * It cannot report an error, so after a sonic failure the stage stays failed
 * until dsp_configure. */
void dsp_reset(dsp_t *d);

#endif
