/* Where a queue came from: the nav route of the page that started it, as text kept with the queue
 * ("Playing from" on Now Playing opens it). */
#ifndef R1_UI_ORIGIN_H
#define R1_UI_ORIGIN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "src/ui/nav.h"

/* "<name> <arg> <state>": the route of the page on top, when it is one a queue can come from
 * (album, artist, tracks, playlist, folders, search, sp_list); "" otherwise. */
void origin_now(char *out, size_t cap);
/* The origin of a page not on show, as it would be there; "" for one that has none. */
void origin_of(char *out, size_t cap, screen_id_t id, intptr_t arg, const char *state);
/* Parses an origin; false for "" or an unknown name. folders maps to SCR_FOLDERS. state points
 * into text. */
bool origin_parse(const char *text, screen_id_t *id, intptr_t *arg, const char **state);
/* Whether text names this page: arg is its route's, key its state's part before any \x1f (a service's list: the list's
 * key), NULL where the arg alone tells the page. */
bool origin_is(const char *text, screen_id_t page, intptr_t arg, const char *key);
/* Opens it: false when it has none or its screen's available() says no. */
bool origin_open(const char *text);

#endif
