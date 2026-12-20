#ifndef R1_APP_FOLDER_H
#define R1_APP_FOLDER_H

#include <stddef.h>

/* Full paths of the audio files directly in dir (not recursive), as
 * media_kind_of tells them (src/decoders/tags.h), sorted by strcasecmp on the
 * file name; hidden files and directories are skipped. *paths is set to a
 * malloc'd array (NULL when the result is empty or dir cannot be read).
 * Returns the count; free with folder_free. */
size_t folder_list(const char *dir, char ***paths);
void folder_free(char **paths, size_t n);

#endif
