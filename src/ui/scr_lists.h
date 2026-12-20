#ifndef R1_UI_SCR_LISTS_H
#define R1_UI_SCR_LISTS_H

/* Builds and registers the Lists and gestures page (SCR_LISTS), opened from Settings: Fade on album
 * covers, the scroll bar's look and the swipe switches. The A-Z strip and the
 * scroll bar cannot be turned off. Each switch saves at once; a page in the history shows the new
 * setting when it comes back. The header's Back and its long press for Home do not depend on the swipes. */
void lists_page_create(void);

#endif
