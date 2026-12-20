#ifndef R1_UI_SCR_FILENAME_H
#define R1_UI_SCR_FILENAME_H

/* Builds and registers Files' Rename page (SCR_FILE_NAME): the field, the rule line, the message line and the
 * keyboard, whose action key is Save. */
void filename_create(void);
/* Opens it for the file or folder at abs: the field holds its name. Save is live for a usable name not taken in the
 * folder (a change of case alone is allowed); it renames through the file_move action, then goes back. */
void filename_open(const char *abs);

#endif
