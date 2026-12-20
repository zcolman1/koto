/* The Folders screen's directory levels. Level 0 is the card root. A navigation entry holds the
 * level it opened (its arg); while the navigation stack has room each level is an entry of its
 * own, and past that deeper levels are entered in place and left by folderpath_up, so back
 * walks every level whatever the depth. Pure. */
#ifndef R1_UI_FOLDERPATH_H
#define R1_UI_FOLDERPATH_H

#include <stdbool.h>
#include <stddef.h>

#define FOLDERPATH_LEVELS 32
#define FOLDERPATH_MAX 511 /* bytes, as dirlist's limit */

typedef struct {
	char path[FOLDERPATH_LEVELS][FOLDERPATH_MAX + 1];
	int level; /* shown now */
	int base; /* the level of the navigation entry that is shown; levels above are in place */
} folderpath_t;

void folderpath_init(folderpath_t *, const char *root);
/* The path of the entry `name` in the current folder, without a doubled slash (a root of
 * "/" gives "/name"); false when it does not fit cap. */
bool folderpath_file(const folderpath_t *, const char *name, char *out, size_t cap);
/* Writes the path of the folder `name` below the current level, as the level above it, and
 * returns that level without changing the current one. -1 when it is too deep or too long. */
int folderpath_child(folderpath_t *, const char *name);
/* Shows a level. entry: a navigation entry opened it (it becomes the base). */
void folderpath_enter(folderpath_t *, int level, bool entry);
/* One level up when the current one was entered in place; false when the navigation stack
 * has to pop. */
bool folderpath_up(folderpath_t *);
const char *folderpath_get(const folderpath_t *);
/* The folder's name, or "Folders" at the root. */
const char *folderpath_name(const folderpath_t *);

#endif
