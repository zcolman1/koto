#ifndef R1_UI_SCR_EQEDIT_H
#define R1_UI_SCR_EQEDIT_H

/* The equalizer's editor (SCR_EQ_EDIT, arg a setting's id), opened from the Equalizer page: one page, which never
 * scrolls, for both kinds. From the top: the response curve with the headroom and the EQ's switch; the ten bands (a
 * graphic one's, or a parametric one's filters by frequency) as two rows of cells, a tap on one picks it; and the
 * control of the band picked: its value between a minus and a plus over a scale to drag (eqtape.h), and over them, for a
 * filter, the four things it has (type, frequency, gain, Q), a tap on one picks what the control moves. A tap on the
 * value types it on a number pad. The bar's three dots: Rename, Duplicate, Reset to flat (graphic) and Delete.
 * Every change shows at once, is heard within EQ_SEND_MS and saved 1 s later. */
void eqedit_create(void);
/* The EQ was turned on or off, or another setting made active, from outside the page. */
void eqedit_state_changed(void);

#endif
