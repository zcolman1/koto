#ifndef R1_UI_SCR_FILEPICK_H
#define R1_UI_SCR_FILEPICK_H

/* Builds and registers the Equalizer's file picker (SCR_FILEPICK and SCR_FILEPICK2, title "Import"), opened with
 * nav_go(SCR_FILEPICK, 0) at the card root. Folders first, then the ".txt" files; a folder tap opens
 * it, a file tap calls ui_actions()->eq_import: on an id, back and a toast "Imported <name>"; on -1
 * the reason as a toast and the picker stays. A success pops every picker level to the page that opened it (nav_back_past). Two roots alternate between adjacent levels, as the
 * Folders page does, so the back swipe previews the level below. */
void filepick_create(void);
/* The folders-only mode (LocalSend's "Save to"): opens the picker at start_abs (absolute; the card root when it is
 * not a folder). Every level shows only folders, with "Save here" and "New folder". on_chosen is called once with
 * the folder's absolute path, or NULL when the person goes back without choosing; the picker's levels are popped
 * first. */
void filepick_open_folder(const char *start_abs, void (*on_chosen)(const char *abs_or_null));
/* Like filepick_open_folder, with a custom header title and primary button label (NULL uses defaults). */
void filepick_open_folder_ex(const char *start_abs, const char *title, const char *confirm_label,
	void (*on_chosen)(const char *abs_or_null));
/* Pops the picker's levels if it is open in folder mode; on_chosen is not called. */
void filepick_folder_abort(void);

#endif
