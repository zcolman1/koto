#ifndef R1_UI_SCR_MORE_H
#define R1_UI_SCR_MORE_H

#include <stddef.h>

/* Builds and registers the More page (SCR_MORE): the large title and rows, LocalSend, which opens
 * SCR_LOCALSEND (off without a library, as it needs the card's folder), its line "Receiving <i> of <n>" while
 * LocalSend runs a session, and Ambient, which opens SCR_AMBIENT, its line the sound playing. */
void more_create(void);
/* ui_ls_changed, ui_ambient_changed: the lines are read again while the page shows. */
void more_changed(void);
/* The rows' lines, for Home's More row too: LocalSend's "Receiving <i> of <n>" while a session receives, and the
 * ambient sound playing ("Pink noise"); "" for none. */
void more_ls_line(char *buf, size_t n);
void more_amb_line(char *buf, size_t n);

#endif
