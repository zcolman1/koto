#ifndef R1_UI_SCR_NPSET_H
#define R1_UI_SCR_NPSET_H

/* Builds and registers the Now Playing page (SCR_NPSET), opened from Settings: Customise (npcustom: the look, set over Now
 * Playing itself; dim, with a line under it that says why, while nothing is loaded); the Mini player's style and
 * transition; the Lyrics button switch (np.lyrics_button, not part of a profile); then the profiles (npprof): each saved
 * one (a sheet: Use or Delete; the one the look is now in the accent, ticked, as a sheet's choice in force) and Save as
 * profile (the namer, SCR_NPPROF_NAME). */
void npset_page_create(void);
/* The look changed from elsewhere (Customise's Done, a hold on Now Playing's format badge), or whether something is loaded:
 * the page, if it is the one under Now Playing, shows it. */
void npset_page_changed(void);

#endif
