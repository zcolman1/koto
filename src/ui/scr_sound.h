#ifndef R1_UI_SCR_SOUND_H
#define R1_UI_SCR_SOUND_H

/* Builds and registers the Sound page (SCR_SOUND), opened from Settings: Processing (Equalizer,
 * ReplayGain, Preamp, Balance) and Output (Digital filter, High gain, Max volume). The values come from
 * sound_get on each show; every choice or step goes to sound_set at once. While an EQ and Auto preamp are on, the
 * preamp heard is lowered to the cut that EQ needs, the Preamp value staying as set (sound_eq_set); the Preamp sheet
 * notes that cut while an EQ is on. The preamp alone cuts (the EQ's headroom never overrides it). It steps in tenths of a dB (a held minus or
 * plus speeds up, and a value can be typed). */
void sound_page_create(void);

#endif
