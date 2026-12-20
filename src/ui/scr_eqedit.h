#ifndef R1_UI_SCR_EQEDIT_H
#define R1_UI_SCR_EQEDIT_H

/* The equalizer's editors (spec 3), opened from the Equalizer page (SCR_EQ). Builds and registers:
 *   - SCR_EQ_EDIT, arg a setting's id: the graphic editor (ten bands, a slider sheet each, "Reset to
 *     flat") or the parametric one (ten filter rows, dim when off, each opening the filter page), as
 *     eq_list gives its kind; the response curve on top; the title the name; the bar's ⋯ opens Rename
 *     (the keyboard over the page), Duplicate (the copy's editor) and Delete (a confirm, then back);
 *   - SCR_EQ_FILTER, arg EQEDIT_FILTER_ARG(id, slot): "Filter <n>" with On, Type, Frequency, Gain and
 *     Q under the setting's curve.
 * Every change goes to eq_edit at once (sent if active, saved 1 s later) and redraws the curve. */
#define EQEDIT_FILTER_ARG(id, slot) ((id) * 16 + (slot))

void eqedit_create(void);

#endif
