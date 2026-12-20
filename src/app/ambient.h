/* Ambient sounds (spec 2026-11-02 section 5): the glue between the engine and the UI, on the UI thread. It keeps
 * whether ambient is on, the sounds (the three noises, then the card's Ambient folder: top level only, audio the
 * decoders open but DSD, read each time the page opens) and the prefs: ambient.sound ("white", "pink", "brown" or a
 * path relative to the card root, "Ambient/Rain.flac") and ambient.volume_mode ("synced", the default, or
 * "independent"), written at once; ambient.level (dB, -40 to 0, default -18) and ambient.volume (Independent's step,
 * 0-100; junk or none: the level's step at the volume then), written 600 ms after their last change (ambient_flush at
 * shutdown). On or off is never saved: ambient is off after a restart. In a DAC mode it cannot be turned on. A chosen
 * file that is gone falls back to White noise with the toast "Sound not found": saved when the card lacks it, for the
 * run only when there is no card. Each change is logged ("ambient: on <name>", "ambient: off[ <reason>]", "ambient:
 * volume independent|synchronised, ...") and reaches the UI (ui_ambient_changed, ui_status_ambient).
 *
 * The engine plays it (engine_set_ambient: the sound, the card file's absolute path, the gain: the level in
 * Synchronised, in Independent what holds ambient at its step whatever the music's volume); each EV_AMBIENT is
 * logged ("ambient: engine on|off[ <reason>]"). An off the engine makes on its own turns the switch off, with a toast
 * for "card file gone" ("Sound not found") and "too short to loop" ("Too short to loop"), none for "released" and
 * "device gone". While ambient plays, standby counts as busy (duties_ambient): no suspend. */
#ifndef R1_APP_AMBIENT_H
#define R1_APP_AMBIENT_H

#include <stdbool.h>
#include <stddef.h>

#include "src/engine/engine.h"
#include "src/ui/ui.h"

/* Reads the prefs; off. engine NULL: no audio (as in a unit test). */
void ambient_init(engine_t *engine);
bool ambient_on(void);

/* The ui_actions_t entries (ui.h's amb_*). */
void ambient_ui_state(ui_amb_state_t *out);
int ambient_ui_refresh(void);
bool ambient_ui_name(int i, char *buf, size_t n);
void ambient_ui_choose(int i);
void ambient_ui_set_on(bool on);
void ambient_ui_set_level(int db);
void ambient_ui_set_volume_mode(bool independent);
void ambient_ui_set_volume(int step);
/* The music's volume changed (its level, curve or DSD offset; on Bluetooth the device's step, or the output moved),
 * or ambient went off: the gains and the lift follow (spec 2026-11-09). volume.c calls it for each level written (set
 * by ambient_init); bt.c and player_output for Bluetooth's. */
void ambient_volume_changed(void);
/* On, or an off asked of the engine not yet heard back (a fade out, or an off at once whose drop is still to come). */
bool ambient_playing(void);
/* Off with no fade, what the output holds of it dropped (the sleep timer's fire, an unplug, a lost Bluetooth device, a
 * DAC mode). */
void ambient_off_now(void);
/* The wired headphones were unplugged: off now, unless the output is Bluetooth. */
void ambient_jack_out(void);
/* player.c's, for each EV_AMBIENT. While the voice is lent, recapsound_event's instead (no toast, the switch kept). */
void ambient_event(const engine_event_t *ev);
/* EV_GAINS: the engine's answer to a new lift (spec 2026-11-09); a louder volume is applied once its gains are heard. */
void ambient_gains(const engine_event_t *ev);
/* The recap's stories borrow the voice (recapsound.c): until ambient_return, nothing is sent to the engine (a change
 * of the switch, the level, the volume or the sound is kept, saved and shown, not sent), an off at once or a jack out
 * changes only the switch, and EV_AMBIENT goes to recapsound_event. What the engine plays meanwhile is the recap's. */
void ambient_lend(void);
/* The voice back. With the switch on (and not in a DAC mode) Ambient's own sound is sent again with a 1 s fade (a
 * switch: what plays fades out, then it fades in), and true; else nothing is sent, and false. */
bool ambient_return(void);
/* The level's pending save now (at shutdown, before a restart or a power-off); nothing pending, nothing written. */
void ambient_flush(void);

#endif
