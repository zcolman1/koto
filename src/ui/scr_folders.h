#ifndef R1_UI_SCR_FOLDERS_H
#define R1_UI_SCR_FOLDERS_H

/* Builds and registers the Folders screen, as two copies (SCR_FOLDERS, SCR_FOLDERS2: see scr_folders.c).
 * The nav arg is the level in the shared folder path (src/ui/folderpath.h); Home opens it at 0,
 * the card root. */
void folders_create(void);
/* A delete finished: both copies read their folder again (the visible one keeps its place). */
void folders_refresh(void);
/* Builds and registers the Files page, a second mode of the same code: two more copies (SCR_FILES, SCR_FILES2). */
void files_create(void);
/* Show hidden changed, or a move or copy finished: the Files copies read their folder again. */
void files_reload(void);
/* The Files page's copy line at the path line's right: text, or NULL to hide it. A tap on it calls
 * files_status_tapped (files.c). */
void files_set_status(const char *text);

#endif
