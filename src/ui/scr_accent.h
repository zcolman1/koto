#ifndef R1_UI_SCR_ACCENT_H
#define R1_UI_SCR_ACCENT_H

/* Builds and registers the Accent page (SCR_ACCENT_ON), opened from Settings. The colour: a ring of
 * hues with a knob and the hue's fill in its centre; a press on the ring drags the knob and the hue
 * applies and saves on the release (ui_set_accent); a "Blue (default)" row goes back to
 * ACCENT_DEFAULT. Below, a switch for each group that can go without the accent (Row icons, Row icon
 * boxes, Header buttons, Controls), each applied and saved at once (ui_set_accent_on). The playing
 * track, the chosen item, shuffle and repeat and the status marks keep the accent whatever the
 * switches say. */
void accent_page_create(void);

#endif
