/* Preferences: <dir>/settings.ini, one "key=value" per line. A line that is
 * not a known key is kept as it is, in place; a key that is set is updated in
 * place, or appended. Written like the state file: a temp file in the same
 * directory, fsynced, then renamed over the old one. */
#ifndef R1_CORE_PREFS_H
#define R1_CORE_PREFS_H

#include <stdbool.h>

/* Reads <dir>/settings.ini (dir is copied). A missing file is just the
 * defaults (true); false when the file exists but cannot be read. May be
 * called again: what was loaded before is dropped. */
bool prefs_load(const char *dir);
/* Seed missing or empty files with NULL-terminated key=value lines in memory.
 * The first settings change saves them along with the user's choice. */
bool prefs_load_with_defaults(const char *dir, const char *const *defaults);
/* The value of key, or def when it is not set. The pointer is valid until the
 * next prefs_set or prefs_load. */
const char *prefs_get(const char *key, const char *def);
/* Sets key: prefs_get has it at once, and the file is written at once too, or soon after by another thread
 * (prefs_defer). The value it has already writes nothing. False (logged) when the key is empty or has a '=' or a
 * newline, the value has a newline, settings.ini could not be read, or it cannot be written (deferred, that is only
 * logged: prefs_flush tells); the value then still holds for this run unless it was rejected. prefs_load, prefs_get,
 * prefs_set and prefs_defer are one thread's (the UI's). */
bool prefs_set(const char *key, const char *value);
/* From now on a set only marks the file as behind and calls changed, which has another thread call prefs_flush a
 * moment later (state.c's writer: a tap never waits for the flash, and a run of sets is one write). NULL: a set
 * writes again by itself, and what waited is written now; the shutdown starts with that. */
bool prefs_defer(void (*changed)(void));
/* Writes what the file does not have yet, if anything, from any thread; true when the file has everything. */
bool prefs_flush(void);

#endif
