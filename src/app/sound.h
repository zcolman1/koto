/* The Sound settings (step 6b-ii): the audio.* prefs and volume.max, and the
 * DSP settings sent to the engine. */
#ifndef R1_APP_SOUND_H
#define R1_APP_SOUND_H

#include "src/engine/engine.h"
#include "src/ui/ui.h"

/* Takes the engine the DSP settings are sent to (NULL: none, as in a unit test); before the first send. */
void sound_init(engine_t *engine);
/* The settings in force: the last sound_set's, else the prefs; an unknown or out-of-range value is its default. */
void sound_get(ui_sound_t *out);
/* Clamps (an out-of-range value to its default) and holds at once (sound_get); the prefs are written
 * SOUND_SAVE_MS after the last call, one write for a run of them. A change to ReplayGain, Preamp or
 * Balance is sent to the engine at the speed last sent. The output's side (the filter, high gain,
 * the cap) is the caller's: player.c's sound_set action. */
void sound_set(const ui_sound_t *in);
/* The DSP settings at this speed (the queue's: a book's, else 100), sent and logged in canonical form:
 * R1_DSP's when set (as before the Sound page), else the prefs' with the EQ: the active setting's filters
 * with the master on while eq.on, else the master off. Before anything plays, and again for each change
 * of speed. The DAC modes' relays get the same at 1x, without ReplayGain (dacpump_set_dsp). */
void sound_send_dsp(int speed_x100);
/* A pending write now (at shutdown, before a restart or a power-off), the equalizer store's too; nothing
 * pending, nothing written. */
void sound_flush(void);

/* The equalizer (step 6b-iii): eq.on (only "1" is on) and eq.active (a setting's id) over eqstore. */
/* The DSP settings sent again at the speed last sent (after a change to the EQ prefs or the active setting). */
void sound_eq_changed(void);
/* eq.active when it names a setting that exists, else -1. */
int sound_eq_active(void);
/* What is heard: on only while eq.on and the active setting exists; its id and name, else -1 and "". */
void sound_eq_state(ui_eq_state_t *out);
/* eq.on, and eq.active unless active is -1; sent at once. While eq.auto_preamp is on (the default; only "0" is
 * off) and an EQ is on, the preamp sent is lowered to the cut that setting needs when it is above it (never raised):
 * the Preamp slider (audio.preamp_tdb) keeps its value, so turning the EQ or Auto preamp off goes back to it. */
void sound_eq_set(bool on, int active);
/* eq.auto_preamp; sent at once. */
void sound_eq_auto_preamp(bool on);
/* The cut setting id needs (<= 0, tenths of a dB, at least -120): its headroom (dsp_eq_headroom_db at SOUND_EQ_RATE)
 * as the EQ editor shows it; 0 for none. */
int sound_eq_cut_tdb(int id);
#define SOUND_EQ_RATE 44100.0 /* as the EQ editor's curve (EQCURVE_RATE) */
/* eqstore_set_eq; sent at once when it is the active setting. */
void sound_eq_edit(int id, const dsp_eq_settings_t *eq);
/* eqstore_delete; the active one also turns the EQ off and clears eq.active, sent at once. False: not deleted. */
bool sound_eq_delete(int id);
int sound_max_volume(void);   /* volume.max, 1..100 */
/* audio.crossfade in force (0 off, 1..12 s; out of range is off), in ms: CMD_SET_CROSSFADE's value. The queue's
 * part (none for a book or Spotify) is the caller's: player.c's crossfade_sync. */
int sound_crossfade_ms(void);
/* audio.require_output in force: disable playback when neither wired headphones nor Bluetooth audio is connected. */
bool sound_require_output(void);
/* The output is the jack again (start-up, leaving Bluetooth or a DAC mode): audio.dac_filter written to
 * the DAC. Never while a DAC mode owns the card: the caller's to know. */
void sound_output_jack(void);

#define SOUND_SAVE_MS 1000

/* The unit tests' seams (NULL: the app's own): send in place of engine_set_dsp, and arm in place of
 * the save's LVGL one-shot (true: start the wait again, false: cancel it; the wait's end is not
 * simulated, sound_flush stands in for it). NULL hooks put the app's back. */
typedef struct {
	bool (*send)(const dsp_settings_t *s);
	void (*arm)(bool on);
} sound_hooks_t;
void sound_set_hooks(const sound_hooks_t *h);

#endif
