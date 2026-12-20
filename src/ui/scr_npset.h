#ifndef R1_UI_SCR_NPSET_H
#define R1_UI_SCR_NPSET_H

/* Builds and registers the Now Playing page (SCR_NPSET), opened from Settings › Display: Background (a choice sheet
 * of the styles) and the selected one's settings (np_sets: choice sheets); then over the background the Reflection switch,
 * its Position, Strength, Fade and Length (choice sheets, dim and inert while it is off); then the
 * Lyrics button switch (np.lyrics_button, not part of a profile); then the profiles (npprof): each saved one (a sheet:
 * Use or Delete; the one the look is now in the accent, ticked, as a sheet's choice in force) and Save as profile (the namer, SCR_NPPROF_NAME). Each change saves at once and Now Playing repaints
 * (nowplaying_background_changed). */
void npset_page_create(void);
/* The look changed from elsewhere (a hold on Now Playing's format badge): the page, if it is the one under Now Playing,
 * shows it. */
void npset_page_changed(void);

#endif
