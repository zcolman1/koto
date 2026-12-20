#ifndef R1_UI_SCR_EQ_H
#define R1_UI_SCR_EQ_H

/* Builds and registers the Equalizer page (SCR_EQ), opened from the Sound page's Equalizer row and the
 * Control Panel's tile: a switch (dim and inert while no setting exists), MY SETTINGS (newest first: name,
 * kind, a tick on the active one, a trailing edit button that makes it active and opens its editor) and
 * ADD (New graphic, New parametric, Import from card...). A row's tap makes it active with the EQ on. At
 * UI_EQ_MAX settings the Add rows are dim and toast "Equalizer list full". The list is read
 * again on each show. */
void eq_page_create(void);

#endif
